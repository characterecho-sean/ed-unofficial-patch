// Pure vertex-shader hash constants for UI depth's direct, surface, world-screen,
// smoke, ring, GUI, and null-PS exclusion matchers. Single owner read by ui_depth.cpp,
// planet_motion.h, world_screen_coverage.h, and vs_may_want.h (zero D3D11 includes).
#pragma once

#include <cstdint>

namespace edvr {

inline constexpr uint64_t kPlanetSurfaceVs      = 0x753E92EE407A5E9Aull;
inline constexpr uint64_t kSolarSurfaceVs       = 0x4D516EF05C68FFA5ull;
inline constexpr uint64_t kWorldScreenVs        = 0xE2DA11C67C3A1DE1ull;
inline constexpr uint64_t kUiDepthSmokeVs       = 0x3424B5F5874AD629ull;
inline constexpr uint64_t kUiDepthRingVs        = 0x2943865EDBA6E60Dull;
inline constexpr uint64_t kUiDepthNullPsMeshVs  = 0x96E5335E27592314ull;
inline constexpr uint64_t kUiDepthGuiVectorVs   = 0x666EF0C4C616F67Eull;
inline constexpr uint64_t kUiDepthGuiTextVs     = 0x1012E00B3CB44469ull;
inline constexpr uint64_t kUiDepthGuiIconsVs    = 0xA3E5D3FCBC1165F8ull;

inline bool uiDepthDirectVsMayWant(uint64_t vs) {
    switch (vs) {
        case kPlanetSurfaceVs:
        case kSolarSurfaceVs:
        case kWorldScreenVs:
        case kUiDepthSmokeVs:
        case kUiDepthRingVs:
        case kUiDepthNullPsMeshVs:
        case kUiDepthGuiVectorVs:
        case kUiDepthGuiTextVs:
        case kUiDepthGuiIconsVs:
            return true;
        default:
            return false;
    }
}

}  // namespace edvr
