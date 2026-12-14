// The "may want" byte: one byte per vertex shader, computed once when the shader is bound (hookedVSSetShader) and stored beside its
// content hash in the binding shadow (bindingVsMayWant), so a draw reads it with one load. A set bit means the subscriber may want the
// draw and runs exactly as before; a clear bit means the subscriber's own pure predicate rejects this vertex shader with every pixel
// shader, so the call is skipped. Hash 0 (a shader EDVR never hashed) is "may want" for every subscriber.
//
// The byte holds shader-hash terms only. Every runtime term (live and failed flags, sourceFrame == frame, native on foot, scope-mark
// arming, stand-downs, target kind) is still tested per draw after a set bit, so the byte cannot go stale and needs no invalidation.
// Not in it, on purpose: engine velocity (its miss path restores the game's shaders), the temporal rigid draw (already an inline hash
// test), UI depth's eye classifier, uiLayerNoteOther, star glow, target sharp and the marker tee (per-draw resets, counters and the draw
// serial). The hologram depth pass is in it (kVsMayHoloDepth): its two first declines read the vertex shader's hash and constexpr lists only.
// That bit is built from the constexpr lists (kHoloWorldMarkers, kHoloPanel, kHoloFamiliesBuiltIn), a superset of the runtime list
// (ui_depth.cpp g_holoFamilies) at every moment, with no exclusion term, so the byte stays correct for a shader never invalidated.
#pragma once

#include <cstdint>

#include "../common/celestial_math.h"
#include "concourse_cull_core.h"
#include "flat_star_glow_math.h"
#include "fss_panel.h"
#include "galaxy_map_vs.h"
#include "holo_families.h"
#include "intro_curve.h"
#include "motion_vs.h"
#include "native_on_foot_f157.h"
#include "night_vision.h"
#include "optimized_station.h"
#include "particle_fix.h"
#include "remlok_fix.h"
#include "srv_turret_math.h"
#include "ui_depth_vs.h"
#include "ui_layer_math.h"

namespace edvr {

enum VsMayWantBit : uint8_t {
    kVsMayScreenUi = 1,         // screenMotionUiDraw
    kVsMayScreenRecognize = 2,  // screenMotionDraw (through screenMotionRecognize)
    kVsMayWeaponMotion = 4,     // weaponMotionWants, offscreen draws
    kVsMayUiFamily = 8,         // uiLayerFamilyOf on the HDR target (kind 1) only
    kVsMayHoloDepth = 0x10,     // uiDepthHologramOnEyeDraw: the hash is a world marker, kHoloPanel or a built-in hologram family
};
constexpr uint8_t kVsMayWantAll = 0x1F;

// True when `vs` is in the constexpr lists the hologram depth pass classifies from. Hash 0 is handled by the caller (vsMayWantByte).
inline bool holoDepthVsMayWant(uint64_t vs) {
    if (vs == kHoloPanel) return true;
    for (uint64_t m : kHoloWorldMarkers) if (vs == m) return true;
    for (uint64_t f : kHoloFamiliesBuiltIn) if (vs == f) return true;
    return false;
}

inline uint8_t vsMayWantByte(uint64_t vs) {
    if (!vs) return kVsMayWantAll;
    uint8_t m = 0;
    if (screenMotionUiPairVs(vs)) m |= kVsMayScreenUi;
    if (vs == kScreenMotionRecognizePair.vs) m |= kVsMayScreenRecognize;
    if (weaponMotionFamilyHash(vs)) m |= kVsMayWeaponMotion;
    if (uiLayerFamilyHdrVsMayWant(vs)) m |= kVsMayUiFamily;
    if (holoDepthVsMayWant(vs)) m |= kVsMayHoloDepth;
    return m;
}

// True when the subscriber behind `bit` would reject this draw on the vertex shader alone.
inline bool vsMaySkip(uint8_t mayWant, uint8_t bit) { return (mayWant & bit) == 0; }

// Extra bit stored in the binding shadow's may-want byte (outside kVsMayWantAll = 0x1F so
// existing callers and hologram_depth_test's 0x1F check stay unchanged): set for any vertex
// shader matched by a VR eye-draw subscriber outside the four eye-draw bits above.
constexpr uint8_t kVsMayBlocksWorldBypass = 0x20;
constexpr uint8_t kVsMayWantAllWithBypass = kVsMayWantAll | kVsMayBlocksWorldBypass;  // 0x3F
// Mask tested by the DLSS-ON world-mesh bypass: kVsMayWeaponMotion is omitted on purpose
// because weapon motion is offscreen-only (!rtv0Eye) and shares VS B2652AC4 with rigid world meshes.
constexpr uint8_t kVsMayWorldBypassMask =
    kVsMayScreenUi | kVsMayScreenRecognize | kVsMayUiFamily | kVsMayHoloDepth | kVsMayBlocksWorldBypass;

// Single-owner registry built strictly from each feature's own exported VS constants/matchers
// (no duplicated hex literals here; pinned by aa_off_test's static scan across src/d3d11).
inline bool vsBlocksWorldBypassExtra(uint64_t vs) {
    for (uint64_t h : detail::kBillboardVs) {
        if (vs == h) return true;
    }
    if (vs == kNightVisionVs) return true;
    if (vs == kRemlokOnFootVisorVs) return true;
    if (vs == kOptimizedStationSunVs) return true;
    if (vs == nofoot::f157::kCoatPackVs) return true;
    if (vs == kIntroCompositeVsHash) return true;
    if (vs == kFssPanelColorVs || vs == kFssPanelPrepassVs) return true;
    if (vs == kCelestialPatchVs) return true;
    if (uiDepthDirectVsMayWant(vs)) return true;
    if (srv_turret::matchesAnyVs(vs)) return true;
    if (mapui::isPanelVs(vs)) return true;
    if (vs == concourse::kPaneFamilyVs) return true;
    if (flatStarVsMayWant(vs)) return true;
    return false;
}

// Full per-VS flags byte stored in ShaderMemo and binding shadow at hookedVSSetShader.
// Preserves bits 0..4 of vsMayWantByte(vs) identically and adds bit 5 (kVsMayBlocksWorldBypass).
inline uint8_t vsDrawFlagsByte(uint64_t vs) {
    if (!vs) return kVsMayWantAllWithBypass;
    uint8_t m = vsMayWantByte(vs);
    if (vsBlocksWorldBypassExtra(vs)) m |= kVsMayBlocksWorldBypass;
    return m;
}

// True when this bound vertex shader has no eye-draw subscriber bit and is eligible for the
// DLSS-ON world-mesh bypass (subject to draw count and runtime state checks in draw_fast_path.h).
inline bool vsMayBypassWorld(uint8_t drawFlags) {
    return (drawFlags & kVsMayWorldBypassMask) == 0;
}

}  // namespace edvr
