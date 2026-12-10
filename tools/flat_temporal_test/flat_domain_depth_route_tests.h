#pragma once
#include "../../src/d3d11/flat_domain_depth_route.h"
#include <cstdio>

inline int flatDomainDepthRouteTests() {
    using namespace edvr;
    int failures=0;
    auto check=[&](bool pass,const char* message){if(!pass){std::printf("FAIL: flat depth route %s\n",message);++failures;}};
    FlatDomainDepthRoute<4> route;
    int unrelated=0,scene=0,another=0,fourth=0,overflow=0;
    route.noteUnknownMutation(50914);
    check(route.unknownMutation(50914) && route.count(50914)==0,
          "unknown mutation before any candidate is retained for H refusal");
    check(!route.unknownMutation(50915),"unknown mutation cannot bleed into another frame");
    FlatDomainDepthRoute<2> unknownBefore;
    unknownBefore.noteUnknownMutation(50915);unknownBefore.observe(&scene,50915);
    check(unknownBefore.selected(&scene,50915)>=0 && unknownBefore.unknownMutation(50915),
          "later scene selection still sees the pre-candidate unknown mutation");
    const auto first=route.observe(&unrelated,50915);
    check(first.slot>=0 && first.created,"q1 native-sized pass is retained provisionally");
    const auto actual=route.observe(&scene,50915);
    check(actual.slot>=0 && actual.slot!=first.slot && route.selected(&scene,50915)==actual.slot,
          "later scene DSV selects its own slot without inheriting first pass");
    const char* failuresBySlot[4]{};
    failuresBySlot[first.slot]="foreground-original-camera-unavailable";
    check(!failuresBySlot[route.selected(&scene,50915)],
          "unrelated q1 camera failure cannot poison selected H");
    failuresBySlot[actual.slot]="foreground-original-shader-unavailable";
    check(failuresBySlot[route.selected(&scene,50915)]==failuresBySlot[actual.slot],
          "unknown writer on selected scene remains a refusal");
    check(route.count(50915)==2 && route.selected(&unrelated,50916)<0,
          "H selection requires an observation in its own frame");
    route.observe(&another,50915);route.observe(&fourth,50915);
    route.pin(&scene);
    check(route.observe(&overflow,50915).slot<0 && route.overflowed(50915) &&
          route.selected(&overflow,50915)<0,"bounded overflow cannot fabricate a selected candidate");
    route.beginFrame(50916);
    const auto kept=route.observe(&scene,50916);
    check(kept.slot==actual.slot && !kept.created && !route.overflowed(50916),
          "consecutive selected DSV retains its history slot");
    const auto recycled=route.observe(&overflow,50916);
    check(recycled.slot>=0 && recycled.created && recycled.slot!=kept.slot,
          "an inactive candidate can be recycled without losing selected history");
    FlatDomainDepthRoute<2> pinned;
    pinned.observe(&unrelated,600);const auto oldScene=pinned.observe(&scene,600);
    pinned.pin(&scene);pinned.beginFrame(601);
    pinned.observe(&another,601);
    check(pinned.observe(&scene,601).slot==oldScene.slot,
          "an early unrelated DSV cannot evict the prior selected depth before it appears");

    // Issue #331: shared eviction policy (idle age > 120 frames, or size mismatch past the 4-frame grace window
    // against active scene depth, with the current native output extent exempt from size-mismatch churn).
    check(flatDepthSlotEvictReason(200, 200, 3840, 2160, 2560, 1440, 2560, 1440) == FlatDepthEvictReason::None,
          "a slot touched in the current frame is never evicted even on size mismatch");
    check(flatDepthSlotEvictReason(220, 100, 2560, 1440, 2560, 1440, 2560, 1440) == FlatDepthEvictReason::None,
          "a slot at exactly 120 frames idle is retained (matches kSourceIdleFrames)");
    check(flatDepthSlotEvictReason(221, 100, 2560, 1440, 2560, 1440, 2560, 1440) == FlatDepthEvictReason::Idle,
          "a slot untouched past 120 frames is evicted as idle");
    check(flatDepthSlotEvictReason(100 + kFlatDepthSlotSizeMismatchGraceFrames, 100, 3840, 2160, 2560, 1440, 2560, 1440) ==
              FlatDepthEvictReason::None,
          "an untouched old-resolution slot is retained through the size-mismatch grace window");
    check(flatDepthSlotEvictReason(101 + kFlatDepthSlotSizeMismatchGraceFrames, 100, 3840, 2160, 2560, 1440, 2560, 1440) ==
              FlatDepthEvictReason::SizeMismatch,
          "an untouched non-output old-resolution slot is evicted as size-mismatch past the grace window");
    check(flatDepthSlotEvictReason(110, 100, 2560, 1440, 1280, 720, 2560, 1440) == FlatDepthEvictReason::None,
          "a native-output-sized slot at SS != 1.0x is exempt from size-mismatch eviction past the grace window");
    check(flatDepthSlotEvictReason(221, 100, 2560, 1440, 1280, 720, 2560, 1440) == FlatDepthEvictReason::Idle,
          "a native-output-sized slot still evicts as idle once untouched past 120 frames");
    check(flatDepthSlotEvictReason(110, 100, 3840, 2160, 0, 0, 2560, 1440) == FlatDepthEvictReason::None,
          "with no active scene size known, a recent slot is not evicted on size mismatch");

    {
        FlatDomainDepthRoute<4> ss;
        int d15 = 0, d10 = 0, d05 = 0, dNative = 0;
        const uint32_t outW = 2560, outH = 1440;
        const auto s15 = ss.observe(&d15, 10, 3840, 2160);
        ss.pin(&d15);
        // Frames 11..14: supersampling switches from 1.5x (3840x2160) to 1.0x (2560x1440); d15 stays within grace.
        unsigned evicted = 0;
        FlatDepthEvictReason reason = FlatDepthEvictReason::None;
        const void* evictedDepth = nullptr;
        int s10Slot = -1;
        for (uint64_t f = 11; f <= 10 + kFlatDepthSlotSizeMismatchGraceFrames; ++f) {
            s10Slot = ss.observe(&d10, f, 2560, 1440).slot;
            ss.evict(f, 2560, 1440, outW, outH, [&](const FlatDomainDepthRoute<4>::Evicted&) { ++evicted; });
        }
        check(evicted == 0 && ss.depth(s15.slot) == &d15 && ss.depth(s10Slot) == &d10,
              "old SS slot survives through the 4-frame size-mismatch grace window");
        // Frame 15 (age 5 > 4): old 1.5x slot (even though pinned) is evicted as size-mismatch.
        ss.observe(&d10, 15, 2560, 1440);
        ss.evict(15, 2560, 1440, outW, outH, [&](const FlatDomainDepthRoute<4>::Evicted& ev) {
            ++evicted; reason = ev.reason; evictedDepth = ev.depth;
        });
        check(evicted == 1 && reason == FlatDepthEvictReason::SizeMismatch && evictedDepth == &d15 &&
                  ss.depth(s15.slot) == nullptr && ss.depth(s10Slot) == &d10,
              "SS switch evicts untouched old-resolution slot (even if pinned) once past grace and keeps active slot");
        // Frame 16: switch to 0.5x (1280x720) while a native-output-sized (2560x1440) pass touches dNative intermittently.
        const auto s05 = ss.observe(&d05, 16, 1280, 720);
        const auto sNat = ss.observe(&dNative, 16, outW, outH);
        evicted = 0;
        // Frames 17..26 (10 untouched frames for dNative and d10): both match output size, so neither churns on size-mismatch.
        for (uint64_t f = 17; f <= 26; ++f) {
            ss.observe(&d05, f, 1280, 720);
            ss.evict(f, 1280, 720, outW, outH, [&](const FlatDomainDepthRoute<4>::Evicted&) { ++evicted; });
        }
        check(evicted == 0 && ss.depth(s05.slot) == &d05 && ss.depth(sNat.slot) == &dNative && ss.depth(s10Slot) == &d10,
              "native-output-sized depths are exempt from size-mismatch churn past the grace window at SS != 1.0x");
        // Frame 136 (d10 age 121 > 120, dNative age 120): d10 ages out as idle while dNative is retained at 120.
        ss.observe(&d05, 136, 1280, 720);
        evicted = 0;
        ss.evict(136, 1280, 720, outW, outH, [&](const FlatDomainDepthRoute<4>::Evicted& ev) {
            ++evicted; evictedDepth = ev.depth; reason = ev.reason;
        });
        check(evicted == 1 && evictedDepth == &d10 && reason == FlatDepthEvictReason::Idle &&
                  ss.depth(s10Slot) == nullptr && ss.depth(sNat.slot) == &dNative,
              "old 1.0x output-sized depth ages out as idle past 120 frames while active-age-120 native depth stays");
        // Frame 137 (dNative age 121 > 120): dNative ages out as idle too.
        ss.observe(&d05, 137, 1280, 720);
        evicted = 0;
        ss.evict(137, 1280, 720, outW, outH, [&](const FlatDomainDepthRoute<4>::Evicted& ev) {
            ++evicted; evictedDepth = ev.depth; reason = ev.reason;
        });
        check(evicted == 1 && evictedDepth == &dNative && reason == FlatDepthEvictReason::Idle &&
                  ss.depth(sNat.slot) == nullptr && ss.depth(s05.slot) == &d05,
              "untouched native-output depth is evicted as idle past 120 frames");
        // Idle eviction past 120 frames with no active scene (e.g. menu): frame 137 + 120 kept, 137 + 121 evicted.
        ss.pin(&d05);
        evicted = 0;
        ss.evict(257, 0, 0, outW, outH, [&](const FlatDomainDepthRoute<4>::Evicted&) { ++evicted; });
        check(evicted == 0 && ss.depth(s05.slot) == &d05, "pinned slot at 120 idle frames is still retained");
        ss.evict(258, 0, 0, outW, outH, [&](const FlatDomainDepthRoute<4>::Evicted& ev) {
            ++evicted; reason = ev.reason; evictedDepth = ev.depth;
        });
        check(evicted == 1 && reason == FlatDepthEvictReason::Idle && evictedDepth == &d05 && ss.depth(s05.slot) == nullptr,
              "pinned slot past 120 idle frames is evicted as idle");
    }

    if(!failures)std::puts("flat depth route: premature latch, selected unknown writer, cap, history and eviction PASS");
    return failures;
}
