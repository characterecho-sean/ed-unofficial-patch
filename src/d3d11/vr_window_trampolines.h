// The game-code trampolines (docs/vr-supersampling-gate-2026-10-10.md). Installed with EDVR's CodeHook (src/common/code_hook.h) through a
// near relay, each forwards every call to the original with all its arguments, and changes nothing else except as stated:
//
//   0x7ECC30  the mode request (rcx = the window object, rdx = the request: kind [request+0x20], mode-table index [request+0x18]). While
//             VR is inactive, a non-windowed request is remembered. While VR is active, a windowed request (kind 0) is rewritten to the
//             remembered kind and mode index before the original runs, so the display mode the user had is kept at 3D on (the
//             maintainer's decision; H6). The rewrite is logged, capped.
//   0x2864310 the settings copy W (rcx = the first argument whose +0x1180 is the render context). After the copy, the hold
//             (vrSsaaHoldAfterCopy) applies the VR 1.0 hold or the selected flat render scale.
//
// The DisplayConfig save (0x7FCDE0) is NOT held: its object's field layout is not proven (see the doc, "The save corruption").
//
// Build-gated: the caller first checks that the PE header reads and that the signature resolver (src\common\game_build.h) finds both
// entries and the field witnesses of the fields they touch (vrSsaaGateStartup, vrWindowTrampolinesFound): build 337337's own addresses,
// or an unknown build's found by signature. Each target's first bytes must then be build 337337's (on an unknown build, outside the
// fields the signature masks), and CodeHook refuses any prologue it cannot relocate. A refusal is one line and the entry is not patched.
#pragma once

#include <cstdint>

namespace edvr {

bool vrWindowTrampolinesFound(bool includesVr, uint32_t* firstMissing);

// Installs the settings copy once after the build check. The window request
// is hooked only if the install scope includes VR.
void vrWindowTrampolinesInstall(bool includesVr);

}  // namespace edvr
