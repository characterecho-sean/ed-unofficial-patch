#pragma once

#include "../../src/d3d11/flat_map_aa_idle.h"

// Shared by the Windows rig and a standalone host runner; no graphics API is needed.
template<class Check>
void flatMapAaIdleTests(Check&& check) {
    using edvr::FlatMapAaIdle;

    {
        FlatMapAaIdle idle;
        check(idle.releaseDue(0), "map AA: an allocation with no completed use can be released");
        idle.noteUse(0);
        check(!idle.releaseDue(0), "map AA: frame zero is a completed use");
        check(!idle.releaseDue(450), "map AA: frame-zero use retains images through 450 frames");
        check(idle.releaseDue(451), "map AA: frame-zero use expires on frame 451");
    }
    {
        FlatMapAaIdle idle;
        idle.noteUse(100);
        check(!idle.releaseDue(100), "map AA: retain images on the map frame");
        check(!idle.releaseDue(549), "map AA: retain images just before the idle limit");
        check(!idle.releaseDue(550), "map AA: retain images at the idle limit");
        check(idle.releaseDue(551), "map AA: release images just after the idle limit");
        check(idle.releaseDue(10000), "map AA: a gap past the limit still releases images");
    }
    {
        FlatMapAaIdle idle;
        idle.noteUse(100);
        idle.noteUse(500);
        check(!idle.releaseDue(551), "map AA: reopening the map refreshes the idle window");
        check(!idle.releaseDue(950), "map AA: retain images through the refreshed idle limit");
        check(idle.releaseDue(951), "map AA: the refreshed idle window eventually expires");
        idle = FlatMapAaIdle{};
        check(idle.releaseDue(500), "map AA: renderer reset forgets the previous use");
    }
    {
        FlatMapAaIdle idle;
        idle.noteUse(100);
        check(idle.releaseDue(99), "map AA: a backwards frame counter retires old images");
        idle.noteUse(99);
        check(!idle.releaseDue(99), "map AA: a new use after counter reset starts a fresh window");
    }
    {
        FlatMapAaIdle idle;
        idle.noteUse(UINT64_MAX - 1);
        check(!idle.releaseDue(UINT64_MAX), "map AA: a recent use near counter overflow remains live");
        check(idle.releaseDue(0), "map AA: counter wrap retires old images");
        idle.noteUse(UINT64_MAX - 451);
        check(idle.releaseDue(UINT64_MAX), "map AA: old images expire near counter overflow");
    }
}
