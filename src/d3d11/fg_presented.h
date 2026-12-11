#pragma once
// Count the frames that reached the screen from the backend's per-Present
// status. If the status never works, use DXGI's cumulative PresentCount
// instead. A disjoint result starts a new baseline, and a switch to a plain
// swap chain keeps the total and starts counting its own statistics.
// The host publishes the tally for readers. The math has no graphics dependency.
#include <cstdint>
#include <cstdio>

namespace edvr {
namespace fgpresented {

enum class Source : int { None = 0, StatusFrames = 1, FrameStatistics = 2 };

inline const char* sourceName(Source s, const char* statusName) {
  switch (s) {
    case Source::StatusFrames: return statusName;
    case Source::FrameStatistics: return "DXGI frame statistics (PresentCount)";
    default: return "none";
  }
}

// A present status above this is not a count of frames for one Present.
constexpr uint32_t kMaxFramesPerPresent = 8;
// Calls a source gets to show it works before the next is tried (status), or before it is called unavailable (frame statistics).
constexpr unsigned kProbePresents = 30;
// A PresentCount step larger than this between two samples is a restart of the counter, not frames.
constexpr uint32_t kMaxStatsStep = 1000;

class PresentedTally {
 public:
  explicit PresentedTally(const char* statusName) : statusName_(statusName) {}

  // After the backend reported how many frames reached the screen for one Present.
  void onStatus(bool statusOk, uint32_t framesPresented, int64_t nowQpc) {
    if (!statusUsable_) return;
    if (statusOk && framesPresented >= 1 && framesPresented <= kMaxFramesPerPresent) {
      total_ += framesPresented;
      qpc_ = nowQpc;
      statusCounted_ = true;
      badRun_ = 0;
      setSource(Source::StatusFrames);
      return;
    }
    if (statusCounted_) {   // one odd sample in a status that has worked is dropped, not a verdict, but it is counted
      ++dropped_;
      return;
    }
    if (++badRun_ >= kProbePresents) {
      statusUsable_ = false;
      statusWhy_ = statusOk ? "the present status never reports a frame presented" : "the present status call fails";
    }
  }

  // Whether the caller should read frame statistics for this Present: the status is given up on, or the proxy is gone.
  bool wantsStats() const { return !statusUsable_; }

  // After GetFrameStatistics on the presenting swap chain. `ok` is the call's success, `disjoint` the DXGI_ERROR_FRAME_STATISTICS_DISJOINT result.
  void onStats(bool ok, bool disjoint, uint32_t presentCount, int64_t syncQpc, int64_t nowQpc) {
    if (statusUsable_) return;
    if (disjoint) {
      // Cannot be compared with the sample before: a new baseline. A chain that only ever says DISJOINT counts toward the same
      // failure run as a failing call, so it ends in "unavailable" rather than "measuring" forever.
      havePrev_ = false;
      if (!statsAdvanced_ && ++statsBad_ >= kProbePresents) markUnavailable("frame statistics are not available on this swap chain");
      return;
    }
    if (!ok) {
      if (!statsAdvanced_ && ++statsBad_ >= kProbePresents) markUnavailable("frame statistics are not available on this swap chain");
      return;
    }
    if (!havePrev_) {
      prev_ = presentCount;
      havePrev_ = true;
      return;
    }
    const uint32_t step = presentCount - prev_;   // modulo 2^32: a wrap is a small step
    prev_ = presentCount;
    if (step > kMaxStatsStep) return;             // a restarted counter: the baseline is now this one
    if (step) {
      statsAdvanced_ = true;
      total_ += step;
      qpc_ = syncQpc > 0 ? syncQpc : nowQpc;
      statsFlat_ = 0;
      setSource(Source::FrameStatistics);
    } else if (!statsAdvanced_ && ++statsFlat_ >= 4 * kProbePresents) {
      markUnavailable("frame statistics never advance");
    }
  }

  // The proxy is gone (the bridge fell back to the plain swap chain): the status source ends, the count carries on from frame statistics of the new chain.
  void onSwapChainChanged() {
    statusUsable_ = false;
    statusWhy_ = "the bridge fell back to a plain swap chain";
    havePrev_ = false;
    statsBad_ = 0;
    statsFlat_ = 0;
    statsAdvanced_ = false;
    unavailable_ = false;
    unavailableWhy_ = nullptr;
  }

  // The last good sample: the cumulative count and its time. False until a source has said anything, and when unavailable.
  bool get(uint64_t* total, int64_t* qpc, Source* source) const {
    if (unavailable_ || source_ == Source::None) return false;
    if (total) *total = total_;
    if (qpc) *qpc = qpc_;
    if (source) *source = source_;
    return true;
  }
  // Presents whose status said nothing usable after the status had worked: dropped from the count.
  uint64_t droppedStatuses() const { return dropped_; }
  // One log line when the drop count first becomes non-zero and again at each sixteen-fold step (1, 16, 256, ...), false otherwise. Never per frame.
  bool takeDropNote(char* buf, int len) {
    if (!buf || len <= 0 || dropped_ < nextDropNote_) return false;
    nextDropNote_ *= 16;
    std::snprintf(buf, static_cast<size_t>(len), "perf: presented frames: %llu present status result(s) reported no usable frame count and were dropped",
                  static_cast<unsigned long long>(dropped_));
    return true;
  }
  bool unavailable() const { return unavailable_; }
  const char* unavailableWhy() const { return unavailableWhy_ ? unavailableWhy_ : ""; }
  // Why the status source was given up on, or null while it is in use.
  const char* statusWhy() const { return statusUsable_ ? nullptr : statusWhy_; }

  // One log line per change of verdict (the first source, a switch of source, unavailable), false when there is nothing new to say.
  bool takeNote(char* buf, int len) {
    if (!buf || len <= 0 || !dirty_) return false;
    dirty_ = false;
    if (unavailable_) std::snprintf(buf, static_cast<size_t>(len), "perf: presented frames unavailable (%s)", unavailableWhy_ ? unavailableWhy_ : "unknown");
    else std::snprintf(buf, static_cast<size_t>(len), "perf: presented frames from %s", sourceName(source_, statusName_));
    return true;
  }

 private:
  const char* statusName_;

  void setSource(Source s) {
    if (s == source_ && !unavailable_) return;
    source_ = s;
    unavailable_ = false;
    dirty_ = true;
  }
  void markUnavailable(const char* why) {
    if (unavailable_) return;
    unavailable_ = true;
    unavailableWhy_ = why;
    dirty_ = true;
  }

  bool statusUsable_ = true;
  bool statusCounted_ = false;
  unsigned badRun_ = 0;
  uint64_t dropped_ = 0, nextDropNote_ = 1;
  const char* statusWhy_ = nullptr;
  bool havePrev_ = false;
  uint32_t prev_ = 0;
  unsigned statsBad_ = 0, statsFlat_ = 0;
  bool statsAdvanced_ = false;
  bool unavailable_ = false;
  const char* unavailableWhy_ = nullptr;
  Source source_ = Source::None;
  bool dirty_ = false;
  uint64_t total_ = 0;
  int64_t qpc_ = 0;
};

}  // namespace fgpresented
}  // namespace edvr
