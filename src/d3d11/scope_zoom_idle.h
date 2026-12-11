#pragma once

#include <cstdint>

namespace edvr {
namespace scopezoom {

constexpr uint32_t kLensIdleFrames = 300;

// Used by either eye; only the right door ends a frame. Duplicate composites
// of one sequence must not age the textures more than once.
class LensIdlePolicy {
public:
    void used(uint64_t sequence) noexcept {
        retained_ = true;
        sequence_ = sequence;
        idleFrames_ = 0;
    }
    bool endFrame(uint64_t sequence) noexcept {
        if (!retained_ || sequence == sequence_) return false;
        sequence_ = sequence;
        if (++idleFrames_ == kLensIdleFrames) {
            *this = LensIdlePolicy{};
            return true;
        }
        return false;
    }

private:
    bool retained_ = false;
    uint64_t sequence_ = 0;
    uint32_t idleFrames_ = 0;
};

}  // namespace scopezoom
}  // namespace edvr
