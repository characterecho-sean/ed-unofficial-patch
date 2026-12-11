#pragma once

#include <array>
#include <memory>
#include <utility>

namespace edvr::openxr {

class NoticeIdlePolicy {
 public:
  // Count stereo render calls, independently of the headset's refresh rate.
  // Each use restarts the grace period; retirement fires once per interval.
  bool frame(bool notice) {
    if (notice) { idleFrames_ = 0; return false; }
    if (idleFrames_ == kIdleFrames) return false;
    return ++idleFrames_ == kIdleFrames;
  }
  void reset() { idleFrames_ = kIdleFrames; }

 private:
  static constexpr unsigned kIdleFrames = 120;
  unsigned idleFrames_ = kIdleFrames;
};

// Texture and View own references; Transfer owns the cross-device handoff.
template<class Texture, class View, class Transfer, class Color>
class SkyboxResources {
 public:
  struct Face {
    Texture copy;
    Color color{};
    mutable View view;
  };
  using Snapshot = std::array<Face, 6>;
  using Bank = std::array<std::unique_ptr<Transfer>, 6>;

  bool ready() const { return complete_; }
  const Face& face(unsigned index) const { return faces_[index]; }
  Bank& bank(unsigned index) { return banks_[index]; }
  unsigned inactiveBank() const { return committedBank_ == 0 ? 1 : 0; }

  void commit(Snapshot next, int bank = -1) {
    faces_ = std::move(next);
    committedBank_ = bank;
    complete_ = true;
    if (bank >= 0) {
      // Publication owns the new private textures before any handoff retires.
      retire(banks_[1 - bank]);
    }
  }

  void clear() {
    faces_ = {};
    complete_ = false;
    committedBank_ = -1;
    // Include unpublished handoffs left by a failed replacement. Shutdown
    // drains pending GPU work before releasing either shared or private data.
    for (auto& bank : banks_) retire(bank);
  }

  template<class Create>
  View shaderView(unsigned index, Create create) const {
    if (!complete_ || index >= faces_.size()) return {};
    const auto& captured = faces_[index];
    if (!captured.view) captured.view = create(captured.copy, captured.color);
    return captured.view;
  }

 private:
  static void retire(Bank& bank) {
    // A failed drain must keep its initialized transfer alive for retry.
    for (auto& transfer : bank) {
      if (transfer && transfer->shutdown() == 0) transfer.reset();
    }
  }

  Snapshot faces_{};
  Bank banks_[2];
  int committedBank_ = -1;
  bool complete_ = false;
};

}  // namespace edvr::openxr
