#pragma once

#include "config.h"
#include "frame_generation_policy.h"

namespace edvr {

inline FgRequest configuredFrameGeneration(const Config& config) {
    return readFrameGeneration(
        config.getString("fix.frame_generation", kFgAbsent),
        [&config](bool def) { return config.getBool("fix.xess_frame_generation", def); },
        [&config](int def, int lo, int hi) { return config.getIntInRange("fix.xess_generated_frames", def, lo, hi); },
        [&config](int def, int lo, int hi) { return config.getIntInRange("fix.frame_generation_multiplier", def, lo, hi); });
}

}  // namespace edvr
