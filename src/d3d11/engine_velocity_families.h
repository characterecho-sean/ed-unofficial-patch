// Pure shader-family declarations shared by the motion producer and its
// metadata tests. A declared pair is not proof that a runtime patch succeeded.
#pragma once
#include <cstdint>

namespace edvr {
namespace engine_velocity_family {
struct Family {
    uint64_t vs;
    const char* name;
    uint64_t ps[8];
    bool flatOnly = false;
    uint64_t flatPs = 0;
    bool vrOnly = false;   // keyed in the VR profiles alone (no family since 2026-12-05, when 8B58 and the eyes were keyed on flat)
    // F2 (dxbc_skin_clone.h): the vertex shader has the game's skinning chain and takes the second skin, in VR and flat alike; the
    // pairs that also export E to target 7 are kSkinPairs below.
    bool skinned = false;
    // The register the second skin's E travels in, for a pair whose pixel shader already reads it: the vertex and pixel stages must agree on the
    // register (a pixel-side remap gives wrong E on WARP, skin_clone_test K4b), and the vertex shader's own next free one (one past its last
    // output) is a system value's input register in the hair's pixel shader. 0 = the vertex shader's next free register.
    uint32_t skinRegister = 0;
    // Keyed for the motion producer, but not a flat scene source. An NPC body draws the world camera's depth with its own rows, and counting
    // it as a source makes every concourse frame source-camera-or-depth-not-unique (Epic edvr_gfx_20261120_095243).
    bool flatSource = true;
};
constexpr Family kFamilies[] = {
    // 054658: both additional PSs draw certified moving station records;
    // the real corpus preserves their G-buffer/depth and exports exact MRT6.
    // Not E06E61AE, DCCCEDD6 or AD6196D0 (keyed and removed 2026-11-20): the census showed them on this vertex shader, but
    // each writes EDVR's o6 marker, so they are this family's generated substitutes (kSelfMarking's note), not game materials.
    {0x2778CA603B194DB9ull, "vs_2778CA603B194DB9", {0xBDF925F20369FAA1ull, 0x43A738A9467F9CB6ull, 0x4237767EC21C819Full, 0x03D864AE0E759465ull, 0xAC7319C2ADC03F66ull}},
    {0x28D1B2FD91879AA8ull, "vs_28D1B2FD91879AA8", {0x4375B72964F386CDull, 0, 0, 0}},
    {0x4B621C3D293A069Cull, "vs_4B621C3D293A069C", {0x2CB80C50F6800E89ull, 0, 0, 0}},
    // PS91 needs a separate rasterizer-position input beside SV_IsFrontFace.
    // The captured pair is draw-qualified on WARP; VR remains unqualified.
    // 054658: 03B17 draws the station's moving rig; its survivors and discard
    // branch are qualified against the original on WARP.
    // 2026-11-08 (a flat report of DLSS dropping on a planet once the SRV left the view; Sean's Frontier 11:03 trace):
    // 60D69AB6 is a stock G-buffer material of this family (four targets, normal-mapped PBR), the only stock draw of the
    // refused frames, with the HDR world camera's exact bytes and its depth. Unkeyed, a view holding it and no keyed draw
    // was refused no-supported-motion-source-pair. Both profiles. Hash recomputed from the dumped bytecode (log.cpp
    // fnv1a64); passes the corpus harness whole on WARP. E364F563 (the reporter's) stays a candidate in the harness.
    // 2026-11-20 (Epic bar, docs/fsr-upscaler-design-2026-09-16.md journal "plants and lights named"): A6070F9D is this family's
    // alpha-cutout material (a discard), the station's plants. Unkeyed, it overdrew keyed surfaces with no slot of its own, so its
    // pixels were stale slots the depth check refused on alternate jitter phases and the raw frame showed: the plants shimmered.
    // Passes the corpus harness whole on WARP (survivors and discard). Both profiles. 430AF34F and 3AF0C44D, seen beside it in
    // the census, write EDVR's own o6 marker: they are this family's generated substitutes (kSelfMarking's note), not game variants.
    {0x01BC4D64051EFDEFull, "vs_01BC4D64051EFDEF", {0x3505920C4AF897A7ull, 0x8777A914179151A3ull, 0x4C0B48DA485FD229ull, 0x416EFA7992C6D7CAull,
        0x57FE400BE913432Bull, 0}, false, 0x5DB94CE9F5F9596Full},
    // 2026-11-20 (Epic bar, docs/fsr-upscaler-design-2026-09-16.md journal): the light strips under the bar, 6-index quads into the
    // G-buffer with depth write on. The same instance-record inputs as DE54 (INSTANCEANDMODELDATAINDEX at v0) and a pixel shader
    // with the record id at v0, four targets and no discard. Unkeyed, the strips overdrew keyed surfaces with no slot of their own and
    // shimmered as the plants did. Both profiles.
    {0xA0857BBD1D4191AAull, "vs_A0857BBD1D4191AA", {0xB96F0248A2C17B85ull, 0}},
    // 2026-11-16 (issue #230, a flat report with EDHM): CAD1F585 is EDHM's build of CF534B32 (it adds a t120 parameter strip). With EDHM
    // every draw of this vertex shader uses it, world objects and the held tool alike, so unkeyed it left an on-foot view with no ship in
    // sight without a supported draw, and the tool's glow pass was refused hdr-camera-changed on the copy route. Patched, reflected,
    // created and identical in o0..o3 and depth on WARP with a 1D dummy at t120. Both profiles.
    {0xB2652AC486875E77ull, "vs_B2652AC486875E77", {0xBE4D858CA791CEC9ull, 0x19F93A94D2792964ull, 0, 0}},
    // 2026-09-29, the Krait's main-menu F10 capture: 235567BE is the stock pixel
    // shader of the hull PLATING (5 draws, ~70k vertices). Unkeyed, its draws wrote
    // depth over pool records without writing a slot, so 22.5% of the frame had a
    // stale slot, engineBefore returned "reject", and finish() showed the raw
    // jittered colour there: the panel lines crawled. It is the family's third
    // keyed pixel shader, structurally its sibling 864F1F94 (four targets, no
    // discard, no depth output); the real-corpus harness passes it whole (patched,
    // reflected, created, o0..o3 and depth bit-identical on WARP). Flat-only
    // (flatPs): VR never keyed it and stays as it was. Left for later, not keyed:
    // BBE58E40/7311054A (an SV_Position input); the flat census names it when it
    // draws. (AACFDCF2/CAD1F585, EDHM's build, was keyed 2026-11-16, above.)
    {0xA89938EF767C26BEull, "vs_A89938EF767C26BE", {0x4C6ECE5D2FCDA820ull, 0xA67821C901672FE2ull, 0, 0}, false, 0x61A9C0A713B726A2ull},
    {0xFABC4C3582ECC7D8ull, "vs_FABC4C3582ECC7D8", {0x4351BB298DD54DB0ull, 0x46B412B3CF0A542Bull, 0x3EC912B4E2509CC2ull, 0}, false, 0, false, true},
    {0x6879A569958A0AB7ull, "vs_6879A569958A0AB7", {0xCE275087FB9FAA53ull, 0x51EE1F922FD220B0ull, 0, 0}},
    {0xE2DA11C67C3A1DE1ull, "vs_E2DA11C67C3A1DE1", {0x867C016BF07CFF5Full, 0x47AB9706D0F817FAull, 0xD058BF44A4CAFD22ull, 0}},
    // Epic flat cockpit shell: the real shader corpus proves the exported
    // t33 slot and byte-identical G-buffer/depth after the MRT6 patch.
    {0x1393C4A69E90B3F7ull, "vs_1393C4A69E90B3F7", {0x0082491602416C98ull, 0, 0, 0}, true},
    // 2026-10-08, F10 (6f47ea53, Explorer Cam, a walking settlement NPC; the F10 entries of
    // docs/kinematic-motion-injection-2026-09-19.md). The NPC is a rigid body (17 base-0 records, read by 15 draws of
    // 8B58 and 2 of 7B0D, certified joined, one rigid body to 0.2-0.8 mm) plus a skinned body (20 base != 0 records
    // read by 7B0D, 114A and D99A draws, no previous pose by design). None of these pairs wrote MRT6, so 38.7% of the NPC's pixels
    // (D3) kept a background slot under them (kind 4, stale, refused by the world route) and the rigid body had no
    // motion. Keyed, the rigid records join (kind 1) and a skinned record lands in kind 3 (the camera term stands,
    // no refusal): the emit leaves base != 0 records native, so they carry no marker. Each hash was recomputed
    // (FNV-1a 64, log.cpp fnv1a64) from the dumped bytecode and each pair passed the corpus_identity harness on
    // WARP: patched, created, reflected, o0..o3 and depth bit-identical, MRT6 = 2 slot + 1.
    // 7B0D, 114A and D99A are keyed on flat too (Epic concourse edvr_gfx_20261120_082441).
    // 7B0D and 114A are also weapon vertex shaders; flat's foreground candidate ignores a draw that shares the world camera,
    // so an NPC body is not captured as the gun.
    // 8B58 (weapon_motion's first-person family) is keyed on flat too, motion-only (flatSource false, 2026-12-05), as the other
    // character families. As a scene source it named the suit loadout page's frames with its own constants (about 40 draws a frame of
    // the commander's suit, census 2026-12-05 08:48:00), so every frame was declined producer-source-identity-mismatch.
    {0x67AE6A496923EFE7ull, "vs_67AE6A496923EFE7", {0xA63F538442BEB4F0ull, 0, 0, 0}, false, 0, false, true, 0, false},
    {0xB959D660CFF69FDFull, "vs_B959D660CFF69FDF", {0x634A942BBE49F2BDull, 0, 0, 0}, false, 0, false, true, 0, false},
    {0x9431170286419DBAull, "vs_9431170286419DBA", {0x249A9F129BD0A4E9ull, 0, 0, 0}, false, 0, false, true, 0, false},
    {0x3A1F9455F5460BC6ull, "vs_3A1F9455F5460BC6", {0xBDEC75BB5FD84820ull, 0, 0, 0}, false, 0, false, true, 0, false},
    // 2026-11-01, an NPC's hair (Frontier 15:43 flight, eye runs 154737-154858; docs/kinematic-motion-injection-2026-09-19.md, "NPC hair"). Its
    // pixels carried no slot and no E while the face beside them did, so a turning head moved the face and left the hair at the camera term
    // (about 5 px a frame of error). The hair is drawn by an alpha-tested depth prepass (vs 3186/ps 4EBA, depth only) and then this forward
    // pass: the skinning chain of D99A and its siblings, one colour output, blending off, depth write on. The pixel shader
    // reads SV_IsFrontFace at v7, the register the vertex shader's E would take, so E travels in v8 for this family (skinRegister).
    // Flat draws a different pixel shader (ED91F94E, Epic concourse 2026-11-20); that companion is flatPs. The VR shader was 1AE6.
    // Game build 337337 changed 1AE6's hash to 4757, and flat draws 4757 there (concourse, 2026-12-10): unkeyed, the hair smeared.
    {0x2046C2F60892FFB1ull, "vs_2046C2F60892FFB1", {0x4757660E153ACDE9ull, 0, 0, 0}, false, 0x159BB11A8C0FBC9Bull, false, true, 8, false},
    // 2026-11-05, the commander's suit, helmet, headset and collar on the Holo-Me screen (Frontier 12:48, eye run 125144765001, the ship stopped;
    // docs/vr-holo-me-head-flick-2026-11-05.md). No slot and no E, so these pixels took the head path while the face beside them had E: their motion
    // error follows the head's own motion (r 0.985), up to 1.75 input px a frame, and the helmet's thin lines shimmer. The same class as the hair above.
    // Keyed on flat as well (the same pixel shader, Epic concourse 2026-11-20).
    {0xBE0937494FCBFB31ull, "vs_BE0937494FCBFB31", {0x6F6C07795D7C8ACCull, 0, 0, 0}, false, 0, false, true, 0, false},
    // 2026-11-05, an NPC's eyes (Frontier 14:37, eye run 143722980001, a bartender; docs/vr-npc-eye-motion-2026-11-05.md). No slot and no E, so these
    // pixels took the world path while the face round them had E: 2.8 to 7.7 native px a frame apart while the head moved. Drawn by a depth prepass
    // (vs F516/ps B40B, depth only) and then this forward pass, the shape of the hair above. Its 432- and 168-index meshes are not identified.
    // Keyed on flat too (2026-12-05): unkeyed, its 2 draws a frame were a stock family draw and vetoed every frame of the near-empty shop preview
    // at Pioneer Supplies (no-supported-motion-source-pair). Motion-only (flatSource false), as the hair and the suit: never a scene source.
    // Game build 337337 changed 7AA0's hash to 98B1, and flat draws 98B1 there, in the preview and on the concourse (2026-12-10). On 334925 the
    // preview drew another pixel shader, 6B8C26FA, and 04E1 is its hash in 337337's own shader archive: the flatPs. 6B8C has 7AA0's inputs (v0..v5,
    // SV_Position last, nothing after it) and the same discard (t11's alpha against max(v2.w, cb2[4].x)). No 337337 flight has drawn 04E1 yet.
    {0xDB14AF2F2F33D220ull, "vs_DB14AF2F2F33D220", {0x98B178C1002F5CBCull, 0, 0, 0}, false, 0x04E1EB5F97868490ull, false, true, 0, false},
};
constexpr int kFamilyCount = static_cast<int>(sizeof(kFamilies) / sizeof(kFamilies[0]));
// F2: the measured skinned pairs (the NPC's shading pairs, 2026-10-08 F10/F11, and the ones below): the pixel shader exports the vertex shader's E to
// target 7. A skinned family's keyed pixel shader not listed here keeps its slot export and writes "no history" to target 7.
// 2026-11-14 (flat flight 23:20, an NPC shifting its weight): 61AE with FC43 and 4504 were 40-68% of the skinned binds (the documented coverage gap,
// docs/kinematic-motion-injection-2026-09-19.md) and, writing no history, their pixels kept no history at all: aliased under FSR. Both export E.
// K9 passed 61AE+FC43 earlier. On 2026-12-11, 337337's FABC+3EC9 (61AE+4504) passed all 63 K9 checks on software rendering.
struct SkinPair { uint64_t vs, ps; };
constexpr SkinPair kSkinPairs[] = {
    {0x3A1F9455F5460BC6ull, 0xBDEC75BB5FD84820ull},
    {0xFABC4C3582ECC7D8ull, 0x46B412B3CF0A542Bull},
    {0xFABC4C3582ECC7D8ull, 0x4351BB298DD54DB0ull},
    {0xFABC4C3582ECC7D8ull, 0x3EC912B4E2509CC2ull},
    {0x9431170286419DBAull, 0x249A9F129BD0A4E9ull},
    {0xB959D660CFF69FDFull, 0x634A942BBE49F2BDull},
    {0x67AE6A496923EFE7ull, 0xA63F538442BEB4F0ull},
    {0x2046C2F60892FFB1ull, 0x4757660E153ACDE9ull},
    {0xBE0937494FCBFB31ull, 0x6F6C07795D7C8ACCull},
    {0xDB14AF2F2F33D220ull, 0x98B178C1002F5CBCull},
};
// Flat hair PS 159B and eye PS 04E1 stay keyed in kFamilies but write no history until their actual bytecode passes K9.
// Both software attempts timed out without a pixel-comparison result; matching declared inputs alone does not qualify an E export.
constexpr bool skinPair(uint64_t vs, uint64_t ps) noexcept {
    for (const SkinPair& p : kSkinPairs)
        if (p.vs == vs && p.ps == ps) return true;
    return false;
}
// Historical marker-bearing pairs retained for compatibility. PROVENANCE
// CORRECTION, 2026-09-28: every PS below is EDVR's generated substitution,
// not a native game shader. Re-running engineVelocityPatchPs on the captured
// originals reproduces these exact creation-byte hashes:
//   51EE1F922FD220B0 -> BCF75CEA37060EAE
//   D058BF44A4CAFD22 -> 27FAD72AF3E0A191
//   2CB80C50F6800E89 -> 54A18153C0018AF1
//   BE4D858CA791CEC9 -> C2CF2B4AFEF9C352
//   4351BB298DD54DB0 -> 321C0CDC195E77CF
// The device's creation hook dumps/registers EDVR shaders too. A census
// reading these hashes live while the PS hook sees zero binds is expected
// substitution, not evidence of a bypass. Do not key them as game variants.
// See docs/kinematic-motion-injection-2026-09-19.md, 2026-09-28 investigation.
struct SelfMarking {
    uint64_t vs, ps;
};
constexpr SelfMarking kSelfMarking[] = {
    {0x6879A569958A0AB7ull, 0xBCF75CEA37060EAEull},
    {0xE2DA11C67C3A1DE1ull, 0x27FAD72AF3E0A191ull},
    // The 15:46 session's marker-bearing draws: these are also EDVR's
    // generated shaders, as the exact lineage above proves.
    {0x4B621C3D293A069Cull, 0x54A18153C0018AF1ull},
    {0xB2652AC486875E77ull, 0xC2CF2B4AFEF9C352ull},
    {0xFABC4C3582ECC7D8ull, 0x321C0CDC195E77CFull},
};
constexpr bool selfMarkingPair(uint64_t vs, uint64_t ps) noexcept {
    for (const SelfMarking& p : kSelfMarking)
        if (p.vs == vs && p.ps == ps) return true;
    return false;
}
// Any keyed or self-marking pixel shader hash: the draw path's probe gate.
constexpr bool anyFamilyPs(uint64_t ps) noexcept {
    for (const Family& f : kFamilies)
        for (uint64_t h : f.ps)
            if (h == ps) return true;
    for (const SelfMarking& p : kSelfMarking)
        if (p.ps == ps) return true;
    return false;
}
// The PS half alone: the shader hook's census of their binds (the draw path
// never saw 095337's seam draws; the bind count separates "never bound through
// the hook" from "bound but never drawn through it" in one flight).
constexpr bool selfMarkingPs(uint64_t ps) noexcept {
    for (const SelfMarking& p : kSelfMarking)
        if (p.ps == ps) return true;
    return false;
}
inline int familyOfVs(uint64_t hash) noexcept {
    for (int i = 0; i < kFamilyCount; ++i) if (kFamilies[i].vs == hash) return i;
    return -1;
}
inline int familyForProfile(uint64_t hash, bool flat) noexcept {
    const int family = familyOfVs(hash);
    return family >= 0 && (!kFamilies[family].flatOnly || flat) && (!kFamilies[family].vrOnly || !flat) ? family : -1;
}
inline bool keyedPs(int family, uint64_t hash, bool flat = false) noexcept {
    if (family < 0 || family >= kFamilyCount || !hash) return false;
    if (flat && kFamilies[family].vrOnly) return false;
    for (uint64_t h : kFamilies[family].ps) if (h == hash) return true;
    return flat && kFamilies[family].flatPs == hash;
}
// A flat scene source. Motion-only families (flatSource false) stay keyed for the producer and are not one.
inline bool flatSceneSource(int family) noexcept {
    return family >= 0 && family < kFamilyCount && kFamilies[family].flatSource;
}
inline bool supportedPair(uint64_t vs, uint64_t ps) noexcept {
    // Flat recipe/metadata consumers include pairs qualified only for flat.
    const int family = familyOfVs(vs);
    return keyedPs(family, ps, true) && flatSceneSource(family);
}
}  // namespace engine_velocity_family
}  // namespace edvr
