#pragma once

#include "../../src/d3d11/visor_census_idle.h"

template <class Check>
void idleCopyChecks(Check check) {
    using edvr::visorcensus::CopyIdlePolicy;

    CopyIdlePolicy idle;
    idle.begin();
    check(!idle.frameBoundary(), "idle copy: the frame with censusBegin retains copies");
    bool releasedEarly = false;
    for (unsigned frame = 0; frame < 119; ++frame) releasedEarly |= idle.frameBoundary();
    check(!releasedEarly, "idle copy: 119 idle frames retain copies");
    check(idle.frameBoundary(), "idle copy: the 120th idle frame releases copies");

    bool stayedExpired = true;
    for (unsigned frame = 0; frame < 1024; ++frame) stayedExpired &= idle.frameBoundary();
    check(stayedExpired, "idle copy: long inactivity stays expired without counter wrap");

    CopyIdlePolicy active;
    bool releasedActive = false;
    for (unsigned frame = 0; frame < 300; ++frame) {
        active.begin();
        active.begin();   // both eyes may begin in one frame
        releasedActive |= active.frameBoundary();
    }
    check(!releasedActive, "idle copy: continuous censusBegin calls retain copies");

    for (unsigned frame = 0; frame < 119; ++frame) active.frameBoundary();
    active.begin();
    check(!active.frameBoundary(), "idle copy: resuming before expiry retains copies");
    releasedEarly = false;
    for (unsigned frame = 0; frame < 119; ++frame) releasedEarly |= active.frameBoundary();
    check(!releasedEarly && active.frameBoundary(), "idle copy: resuming restarts the full 120-frame grace period");

    active.begin();
    check(!active.frameBoundary(), "idle copy: resuming after expiry permits new copies");
    releasedEarly = false;
    for (unsigned frame = 0; frame < 119; ++frame) releasedEarly |= active.frameBoundary();
    bool releasedPending = false;
    for (unsigned frame = 0; frame < 130; ++frame) releasedPending |= active.frameBoundary(true);
    check(!releasedEarly && !releasedPending, "idle copy: a pending sample protects copies past the idle limit");
    releasedEarly = false;
    for (unsigned frame = 0; frame < 119; ++frame) releasedEarly |= active.frameBoundary();
    check(!releasedEarly && active.frameBoundary(), "idle copy: the full grace period follows the last pending frame");

    active = CopyIdlePolicy{};
    releasedEarly = false;
    for (unsigned frame = 0; frame < 119; ++frame) releasedEarly |= active.frameBoundary();
    check(!releasedEarly && active.frameBoundary(), "idle copy: reset forgets the previous expiry");
}
