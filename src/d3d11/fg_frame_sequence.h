#pragma once

#include <cstdint>

namespace edvr {

struct FgFrameEnable {
    bool enabled;
    bool changed;
    bool inputsTagged;
};

// One rendered-frame sequence. TEST Presents do not enter this sequence.
// Recording tags reports only a candidate until the producer submits its list.
class FgFrameSequence {
public:
    uint32_t Id() const { return frameId_; }
    bool InputsTagged() const { return taggedId_ == frameId_; }
    bool InputsFailed() const { return failedId_ == frameId_; }
    void TagFailed() { failedId_ = frameId_; }
    void TagRecorded() { pendingId_ = frameId_; }
    uint32_t CommitInputs(bool submitted) {
        const uint32_t id = pendingId_;
        pendingId_ = 0;
        if (!id) return 0;
        if (submitted) {
            taggedId_ = id;
            return 0;
        }
        failedId_ = id;
        return id;
    }

    FgFrameEnable Evaluate(bool allowed) {
        evaluated_ = true;
        const bool inputs = InputsTagged();
        taggedRun_ = inputs ? taggedRun_ + 1 : 0;
        const bool enabled = allowed && inputs && (enabled_ == 1 || taggedRun_ >= 2);
        const bool changed = int(enabled) != enabled_;
        enabled_ = int(enabled);
        return {enabled, changed, inputs};
    }

    void InvalidateEnable() { enabled_ = -1; }
    void Advance() {
        // DropFrame advances without a Present. Its inputs, even if tagged,
        // cannot extend the presenter's consecutive-frame history.
        if (!evaluated_) {
            taggedRun_ = 0;
            enabled_ = -1;
        }
        evaluated_ = false;
        if (!++frameId_) frameId_ = 1;
    }

private:
    uint32_t frameId_ = 1, pendingId_ = 0, taggedId_ = 0, failedId_ = 0;
    unsigned taggedRun_ = 0;
    int enabled_ = -1;
    bool evaluated_ = false;
};

}  // namespace edvr
