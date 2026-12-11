#pragma once
#include <cstdint>

namespace edvr {

// Whether this draw needs the eye/source target's zero-valid baseline.
inline constexpr bool engineVelocitySkinClearNeeded(bool skinDraw, bool skinBound, bool targetAvailable,
                                                     uint32_t clearedFrame, uint32_t frame) {
    return skinDraw && skinBound && targetAvailable && clearedFrame != frame;
}

} // namespace edvr
