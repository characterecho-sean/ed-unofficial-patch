#pragma once

#include <cstdint>

namespace edvr {

// Keep the map's scratch images through brief interruptions, as the flat depth-of-field blur does.
constexpr uint64_t kFlatMapAaIdleFrames = 450;

struct FlatMapAaIdle {
    uint64_t lastUse = 0;
    bool valid = false;

    void noteUse(uint64_t frame) noexcept {
        lastUse = frame;
        valid = true;
    }

    bool releaseDue(uint64_t frame) const noexcept {
        return !valid || frame < lastUse || frame - lastUse > kFlatMapAaIdleFrames;
    }
};

} // namespace edvr
