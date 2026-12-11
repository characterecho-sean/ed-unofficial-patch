#pragma once

#include "../../src/d3d11/concourse_cull_core.h"

template <class Check>
void concourseCubeSizeTests(Check check) {
    namespace cc = edvr::concourse;
    struct SizeCase { uint32_t height, size; };
    check(cc::backdropCubeSizeFor(0) == 2048, "backdrop cube: unknown frame height retains the 2048 fallback");
    constexpr SizeCase sizes[] = {{1, 256}, {255, 256}, {256, 256}, {960, 960}, {1080, 1080}, {1440, 1440}, {2048, 2048}, {2160, 2048}, {UINT32_MAX, 2048}};
    for (const auto& c : sizes)
        check(cc::backdropCubeSizeFor(c.height) == c.size, "backdrop cube: frame height is clamped to 256..2048");

    struct LayoutCase { uint32_t size, mips, groups; };
    constexpr LayoutCase layouts[] = {{256, 9, 8}, {960, 10, 30}, {1023, 10, 32}, {1024, 11, 32}, {1080, 11, 34}, {1088, 11, 34}, {1089, 11, 35}, {1440, 11, 45}, {2048, 12, 64}};
    for (const auto& c : layouts) {
        check(cc::backdropCubeMipCount(c.size) == c.mips, "backdrop cube: mip chain reaches one texel for power-of-two and other sizes");
        check(cc::backdropCubeDispatchGroups(c.size) == c.groups, "backdrop cube: dispatch covers the last partial 32-texel group");
    }
}
