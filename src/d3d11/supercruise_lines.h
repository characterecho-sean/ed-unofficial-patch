// The three supercruise draws fix.ui_quality takes into the HDR layer (docs/ui-layer-2026-09-23.md, "2026-10-07: orbit
// lines, supercruise bars and space dust in the layer"): their shader hashes, in one place, for the pure family rule
// (ui_layer_math.h), the draw hook (vscreen.cpp), the aux capture (object_probe.cpp) and the rigs.
//
//   ORBIT LINES: vs 922068CF3AB866A7 / ps 6EEF165A350DA30F. A triangle strip of 8194 vertices, a handful of instances
//   (the orange orbits, half-width 2.0 px of the render target; the cyan ring lines 1.5), drawn into the lit HDR scene
//   target with depth GEQUAL (no write) and stencil EQUAL (reference 1, read mask 0x81, no write). orbital_width.h holds
//   their width patch; the hashes there are the same numbers (static_assert in orbital_width.h).
//
//   SUPERCRUISE BARS: vs A47A3315FFF5E2E4 / ps 869FFF43E875906E. A line list of 140 vertices (70 segments), one
//   instance, vertex stride 32 (POSITION, NORMAL), into the same HDR target with depth and stencil off and the blend
//   SRC_ALPHA / INV_SRC_ALPHA. The vertex shader multiplies NORMAL by (5, 5, 5, 1) for the colour and transforms the
//   camera-relative POSITION with three rows of cb0 (x, y and w; z is 0); the pixel shader scales the colour by
//   cb1[90].y and takes alpha from the vertex. They are 1 px lines, with no width term. The vertex shader is seen with a
//   second pixel shader in the flat recipes (flat_projection_recipes.h): the pair is the key here, never the vertex
//   shader alone. WHAT THEY ARE is evidence, not yet proof: 1 px dim-yellow lines, no depth, the only line-topology
//   draw of the frame, drawn beside the supercruise HUD. The identity is proved by the next eye dump's vertex capture
//   (object_probe.cpp's aux capture now records this draw's 70 segments).
//
//   SPACE DUST: vs 72A645B0F8726E57 / ps DBF1725726018F52 (stock) or CB7AF179DF4E6A60 (EDHM SuperCruise Snow).
//   DrawInstanced of 1800 vertices, one instance, a triangle list of 300 ribbon quads
//   (the white particles that stream toward the ship in supercruise), into the same lit HDR scene target. Additive (ONE, ONE), depth
//   GEQUAL with no write, stencil ALWAYS with REPLACE on all three outcomes under mask 0x40 (reference 8 or 4): a write that clears a
//   bit no SceneZ stencil value has ever carried, which the layer keeps all the same (it re-issues a taken draw's stencil write
//   colourless into the game's own buffer). The vertex shader builds each ribbon's width itself (v1.y x cb2[0].y x cb2[8].x across the
//   streak, in world units), and the pixel shader reads no position, so the draw is taken with no change of shader. Evidence, from the
//   census of 2026-10-07 05:48 and the dump 054804: a streak moves about 51 render pixels a frame against its own 22, so successive
//   streaks never overlap and the upscaler has nothing to accumulate (it keeps 0.69 of the energy, the stars 0.96).
#pragma once

#include <cstdint>

namespace edvr {

constexpr uint64_t kUiVsOrbitLines = 0x922068CF3AB866A7ull;
constexpr uint64_t kUiPsOrbitLines = 0x6EEF165A350DA30Full;
constexpr uint64_t kUiVsSupercruiseBars = 0xA47A3315FFF5E2E4ull;
constexpr uint64_t kUiPsSupercruiseBars = 0x869FFF43E875906Eull;
constexpr uint64_t kUiVsSpaceDust = 0x72A645B0F8726E57ull;
constexpr uint64_t kUiPsSpaceDust = 0xDBF1725726018F52ull;

// NORMAL-SPACE DUST: CONFIRMED by the Steam flight of v0.19.0-38-g7f22b141, 2026-10-10 17:01 (toggling off withheld it,
// "normal space 1 draw(s)", and the specks went). vs E904D334BC8B11EA / ps 095030F27D2C362A. Census 2026-10-10 16:40:44:
// a non-indexed Draw of 3072 vertices (512 quads), one instance, triangle list, additive (SRC_ALPHA / ONE) into the lit
// HDR scene target, depth tested with no write. Used by spaceDustSkip (particle_fix.cpp) and, since 2026-11-03, by the UI-layer
// family rule (ui_layer_math.h, UiLayerFamily::kNormalSpaceDust): the specks are taken into the HDR layer as they are, in VR and in
// flat, so the upscaler's history cannot smear them.
constexpr uint64_t kVsNormalSpaceDust = 0xE904D334BC8B11EAull;
constexpr uint64_t kPsNormalSpaceDust = 0x095030F27D2C362Aull;

// EDHM 2DMigoto patches the dust shaders. The normal-space VS is replaced
// (colours and speck length come from its t120 constants) while its PS and the
// supercruise VS are unchanged. EDHM's 2e754bfb531333cf-ps patch changes the supercruise dust colour through t120
// and still writes colour alone to SV_Target0.
constexpr uint64_t kVsNormalSpaceDustEdhm = 0x7F894EB5B6BA82A1ull;
constexpr uint64_t kPsSpaceDustEdhm = 0xCB7AF179DF4E6A60ull;

}  // namespace edvr
