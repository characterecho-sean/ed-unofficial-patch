#pragma once

#include <array>
#include <cstdint>

namespace edvr {

enum class FgPresentRoute { Test, Plain, Frame };

class FgCopiedInputHistory {
public:
    bool NeedsReset(uint32_t frame) const { return !last_ || last_ + 1 != frame; }
    void Submitted(uint32_t frame, bool renderAccepted, bool presentationAccepted) {
        if (renderAccepted && presentationAccepted) last_ = frame;
    }
    void Clear() { last_ = 0; }

private:
    uint32_t last_ = 0;
};

// The textures are reused across frames. Only writes stamped with the current
// present id are eligible for tags, and the UI is meaningful only with the
// matching HUD-less color.
struct FgD3d11FrameSources {
    uint32_t temporalId = 0, hudlessId = 0, uiId = 0;
    bool HasTemporal(uint32_t frame) const { return temporalId == frame; }
    bool HasHudless(uint32_t frame) const { return hudlessId == frame; }
    bool HasUi(uint32_t frame) const { return uiId == frame; }
    bool ComposedUi(uint32_t frame) const { return HasHudless(frame) && HasUi(frame); }
};

class FgFeederPresentation {
public:
    bool Failed() const { return failed_; }
    bool FellBack() const { return fallback_; }
    bool Fault() {
        if (failed_) return false;
        failed_ = true;
        return true;
    }
    bool StartFallback() {
        if (fallback_) return false;
        fallback_ = true;
        return true;
    }
    FgPresentRoute Route(bool test) const {
        if (test) return FgPresentRoute::Test;
        return fallback_ ? FgPresentRoute::Plain : FgPresentRoute::Frame;
    }
    unsigned RecordCopy(bool copied) {
        drops_ = copied || failed_ ? 0 : drops_ + 1;
        return drops_;
    }
    bool DropLimitExceeded() const { return drops_ > 30; }

private:
    bool failed_ = false, fallback_ = false;
    unsigned drops_ = 0;
};

// True when a successful SetFullscreenState call may have changed exclusive
// fullscreen state or leaves an unsynced DXGI transition (e.g. Alt+Enter since
// the last Present). Only a proven no-op (cached and live DXGI states both
// already match the requested state, with no fullscreen target output) skips
// the forced ResizeBuffers and shared-texture rebuild.
inline bool fgFullscreenTransitionNeedsResize(bool cachedFullscreen, bool haveCurrentFullscreen,
                                              bool currentFullscreen, bool requestedFullscreen,
                                              bool hasTarget = false) {
    if (!haveCurrentFullscreen) return true;
    if (cachedFullscreen != requestedFullscreen || currentFullscreen != requestedFullscreen) return true;
    return requestedFullscreen && hasTarget;
}

// The D3D11 queue alone signals in. The D3D12 queue alone signals out,
// including drain signals. Only submitted copies publish a slot or lastOut.
class FgD3d11Handoff {
public:
    static constexpr unsigned kSlots = 3;

    uint64_t NextIn() { return ++in_; }
    uint64_t In() const { return in_; }
    uint64_t NextOut() { return ++out_; }
    uint64_t LastOut() const { return lastOut_; }
    unsigned NextSlot() { return nextSlot_++ % kSlots; }

    template <typename Wait>
    bool WaitToReuse(unsigned slot, Wait wait) const {
        return wait(slotFence_[slot]);
    }

    void Submitted(unsigned slot, uint64_t fence) {
        slotFence_[slot] = fence;
        lastOut_ = fence;
    }

private:
    uint64_t in_ = 0, out_ = 0, lastOut_ = 0;
    unsigned nextSlot_ = 0;
    std::array<uint64_t, kSlots> slotFence_{};
};

}  // namespace edvr
