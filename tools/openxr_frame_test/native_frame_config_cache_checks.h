#pragma once

#include "../../src/d3d11/native_frame_config_cache.h"

namespace native_frame_config_cache_test {

template<class Check>
void run(Check check) {
    using Cache = edvr::NativeFrameConfigCache<31>;
    const char runtime[31] = "oculus";
    const char system[31] = "meta-quest-3";
    const std::string trims[3] = {"oculus:3", "oculus/meta-quest-3:7", ""};

    Cache cache;
    check(cache.needsRead(0), "native config: first read is needed even at generation zero");
    cache.update(0, trims, true, false);
    check(!cache.needsRead(0), "native config: same generation skips settings reads");
    check(cache.trimValues[0] == "oculus:3" && cache.trimValues[1] == "oculus/meta-quest-3:7" &&
              cache.trimValues[2].empty() && cache.weaponStability && !cache.turboMode,
          "native config: caches all three trim values and both pacing settings");
    check(cache.needsRead(1), "native config: a new generation needs settings reads");
    cache.update(1, trims, false, true);
    check(!cache.needsRead(1) && !cache.weaponStability && cache.turboMode,
          "native config: refreshed pacing settings replace the previous values");
    cache.update(UINT32_MAX, trims, true, false);
    check(cache.needsRead(0), "native config: wraparound to zero needs settings reads");
    cache.update(0, trims, false, true);
    check(!cache.needsRead(0) && !cache.weaponStability && cache.turboMode,
          "native config: wrapped generation can be cached");

    check(cache.needsTrimResolution(true, runtime, system), "native trim: first headset needs resolution");
    cache.finishTrimResolution();
    check(!cache.needsTrimResolution(true, runtime, system), "native trim: same labels reuse resolved trim");
    cache.update(1, trims, true, false);
    check(!cache.needsTrimResolution(true, runtime, system), "native trim: pacing-only changes reuse resolved trim");
    for (std::size_t i = 0; i < 3; ++i) {
        std::string changed[3] = {trims[0], trims[1], trims[2]};
        changed[i] = "oculus:9";
        cache.update(static_cast<uint32_t>(2 + i), changed, true, false);
        check(cache.needsTrimResolution(true, runtime, system), "native trim: each trim value change needs resolution");
        cache.finishTrimResolution();
        cache.update(static_cast<uint32_t>(5 + i), trims, true, false);
        cache.finishTrimResolution();
    }

    const char otherRuntime[31] = "virtualdesktopxr";
    check(cache.needsTrimResolution(true, otherRuntime, system), "native trim: runtime label change needs resolution");
    cache.finishTrimResolution();
    const char otherSystem[31] = "meta-quest-pro";
    check(cache.needsTrimResolution(true, otherRuntime, otherSystem), "native trim: system label change needs resolution");
    cache.finishTrimResolution();
    check(cache.needsTrimResolution(false, otherRuntime, otherSystem) && !cache.headset &&
              cache.runtimeToken[0] == '\0' && cache.systemToken[0] == '\0',
          "native trim: losing the headset clears its labels and needs resolution");
    cache.finishTrimResolution();
    check(!cache.needsTrimResolution(false, runtime, system), "native trim: no headset ignores unpublished labels");
    check(cache.needsTrimResolution(true, otherRuntime, otherSystem), "native trim: returning headset needs resolution");
    cache.finishTrimResolution();

    const char maximal[31] = "123456789012345678901234567890";
    const char lastDifferent[31] = "123456789012345678901234567891";
    check(cache.needsTrimResolution(true, maximal, maximal), "native trim: maximal tokens need resolution");
    cache.finishTrimResolution();
    check(!cache.needsTrimResolution(true, maximal, maximal) &&
              std::strcmp(cache.runtimeToken, maximal) == 0 && std::strcmp(cache.systemToken, maximal) == 0,
          "native trim: maximal tokens remain complete and reusable");
    check(cache.needsTrimResolution(true, maximal, lastDifferent), "native trim: final system token byte distinguishes headsets");
    cache.finishTrimResolution();
    check(cache.needsTrimResolution(true, lastDifferent, lastDifferent), "native trim: final runtime token byte distinguishes runtimes");
    cache.finishTrimResolution();

    char unterminated[31];
    std::memset(unterminated, 'x', sizeof(unterminated));
    const char truncated[31] = "xxxxxxxxxxxxxxxxxxxxxxxxxxxxxx";
    check(cache.needsTrimResolution(true, unterminated, unterminated), "native trim: bounded label copy accepts a full buffer");
    cache.finishTrimResolution();
    check(!cache.needsTrimResolution(true, truncated, truncated) && cache.runtimeToken[30] == '\0' && cache.systemToken[30] == '\0',
          "native trim: bounded labels terminate and compare consistently");

    cache.reset();
    check(cache.needsRead(7) && !cache.hasTrim(), "native config: reset invalidates settings and resolved trim");
    check(cache.needsTrimResolution(true, truncated, truncated), "native trim: reset re-resolves unchanged labels");
}

} // namespace native_frame_config_cache_test
