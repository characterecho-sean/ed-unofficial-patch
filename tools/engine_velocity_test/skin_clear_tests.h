#pragma once
#include "../../src/d3d11/engine_velocity_skin_clear.h"

namespace skin_clear_tests {

inline void run(void (*check)(bool, const char*)) {
    using edvr::engineVelocitySkinClearNeeded;

    check(!engineVelocitySkinClearNeeded(false, true, true, 40u, 41u),
          "skin clear: a rigid-only eye-frame does not clear target 7");
    check(!engineVelocitySkinClearNeeded(true, false, true, 40u, 41u),
          "skin clear: a skinned draw without target 7 bound does not clear it");
    check(!engineVelocitySkinClearNeeded(true, true, false, 40u, 41u),
          "skin clear: a missing target is not cleared");
    check(engineVelocitySkinClearNeeded(true, true, true, 40u, 41u),
          "skin clear: the first bound skinned draw clears target 7");
    check(!engineVelocitySkinClearNeeded(true, true, true, 41u, 41u),
          "skin clear: later skinned draws preserve this frame's earlier writes");
    check(engineVelocitySkinClearNeeded(true, true, true, 41u, 42u),
          "skin clear: the next frame's first skinned draw clears again");
    check(!engineVelocitySkinClearNeeded(false, true, true, 41u, 42u) &&
              engineVelocitySkinClearNeeded(true, true, true, 41u, 43u),
          "skin clear: an intervening rigid-only frame leaves the next skinned clear due");
    check(!engineVelocitySkinClearNeeded(true, true, true, 41u, 41u) &&
              engineVelocitySkinClearNeeded(true, true, true, 40u, 41u),
          "skin clear: one eye's clear does not satisfy another eye or the source");
    check(engineVelocitySkinClearNeeded(true, true, true, ~0u, 41u),
          "skin clear: a reset or recreated target needs a clear even within the same frame");
    check(engineVelocitySkinClearNeeded(true, true, true, ~0u, 0u),
          "skin clear: frame zero clears a newly created target");
}

} // namespace skin_clear_tests
