#pragma once
// VR right-eye occlusion slot fix (Elite build 337337; fix.vr_right_eye_occlusion = on | off, default on in VR).
// Pure: build identity, byte pins, config parsing, right-eye tagging logic, slot/projection rules, x64 stub encoders,
// and log formatters, with no Windows headers so unit tests exercise every branch directly. vr_occlusion_eye_hook.cpp
// installs the hooks and patches and stands down on unknown builds or flat-only installs.
//
// WHAT HAPPENS IN STOCK BUILD 337337 (EliteDangerous64.exe; PE timestamp 1796740253, SizeOfImage 105758720):
//   In VR stereo, occ_update (exe+0x285FD00) already allocates, clears, and rasterizes Intel MaskedOcclusionCulling
//   buffers for BOTH eyes: slot 0 for MainView_Primary (left eye, viewMgr+0x90) and slot 1 for MainView_Secondary
//   (right eye, viewMgr+0x98), and the inspected BeginView/occ_update paths treat slots < 2 as perspective
//   main views. However, two query-side defects leave slot 1 unused on every VR frame:
//     1. mapViewMaskToOccSlot (exe+0x288A770) returns 0 for any main-view mask
//        with (edx & 3) != 0, with no return path for slot 1. Every right-eye culling query tests against the left eye's
//        occlusion buffer (slot 0), causing stereo-disparity false occlusion culls in the right eye.
//     2. All three occlusion test routines (TestMinMaxAABB exe+0x28D1E40, TestBox exe+0x28D2150, TestAABB exe+0x28D28A0)
//        branch on (slot == 0) instead of (slot < 2) when choosing perspective Proj8 (exe+0x28D9AD0) vs orthographic
//        Proj8_nonzero (exe+0x28D9E80). Querying slot 1 without fixing those three branches would project through the
//        orthographic shadow path.
//     3. Two per-view TestSphere (exe+0x28D2BB0) wrappers bypass mapViewMaskToOccSlot and pass a literal slot 0
//        (xor edx, edx): Site 1 (exe+0x3640A30, called from 14 per-view sites with r8d = [cullView + 0x688]) and
//        Site 2 (exe+0x3648240, called from 8 worker job bodies whose JobBuilder exe+0x361958E copies
//        [cullView + 0x688] into [jobCtx + 0x34]). Three remaining literal-slot-0 callers have no cullView flags in
//        scope and remain documented known gaps (docs/vr-occlusion-right-eye.md, docs/build-337337.md).
//
// THE FIX:
//   1. After occ_update (exe+0x285FD00) runs in VR, verify that slot 1 is marked ready on the MOC backend
//      (backend + 0x160 == 1) and that MainView_Secondary's unique 64-bit viewBit ([rv + 0x8E0]) is present in
//      occSys's active-view bitmask ([occSys + 0x68]) and distinct from MainView_Primary's viewBit. Publish that
//      right-eye viewBit (or 0 whenever stereo/slot 1 is inactive).
//   2. After copyCullView (exe+0x28621B0) copies [viewDesc+0x558] -> [cullView+0x688] and [viewDesc+0x560] ->
//      [cullView+0x570], if [cullView+0x570] matches the live right-eye viewBit and [cullView+0x688] is a main view
//      ((flags & 0x3) != 0 && (flags & 0x7FF0) == 0), set tag bit 31 (0x80000000) on [cullView+0x688].
//   3. Patch mapViewMaskToOccSlot (exe+0x288A770) to return 1 when (edx & 0x3) != 0 && (edx & 0x80000000) != 0,
//      0 when (edx & 0x3) != 0 without bit 31, and fall through to exe+0x288A778 for all shadow/other masks.
//   4. Redirect the three `call Proj8_nonzero` rel32 operands (exe+0x28D1FA6, exe+0x28D23D1, exe+0x28D2A60) through
//      tiny stubs that dispatch slot == 1 to perspective Proj8 (exe+0x28D9AD0) and all slots >= 2 to Proj8_nonzero.
//   5. Route both per-view literal-slot-0 TestSphere callers:
//      - Site 1 (exe+0x3640A30): spill entry r8d ([cullView + 0x688]) into the function's unused x64 ABI r8 home slot
//        ([rsp + 0x18] at entry), and redirect `call TestSphere` (exe+0x3640A84) to load edx = [rsp + 0x78] >> 31.
//      - Site 2 (exe+0x3648240): redirect `call TestSphere` (exe+0x3648297) to load edx = [rbx + 0x34] >> 31
//        (the [cullView + 0x688] dword copied into all 8 worker job contexts at JobBuilder exe+0x361958E).
//      Both stubs jump to TestSphere entry (exe+0x28D2BB0), composing cleanly with any CodeHook at TestSphere entry.

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>

namespace edvr {
namespace vr_occ_eye {

// ---- identity: build 337337 -----------------------------------------------------------------------------------------------------
constexpr uint32_t kExpectedTimestamp = 1796740253u;
constexpr uint32_t kExpectedImageSize = 105758720u;

// Hook & patch RVAs on build 337337.
constexpr uint32_t kOccUpdateRva = 0x285FD00u;
constexpr uint32_t kCopyCullViewRva = 0x28621B0u;
constexpr uint32_t kCopyCullViewCopyBlockRva = 0x2862297u;
constexpr uint32_t kMapViewMaskToOccSlotRva = 0x288A770u;
constexpr uint32_t kTestMinMaxBranchRva = 0x28D1FA1u;
constexpr uint32_t kTestMinMaxCallRelRva = 0x28D1FA6u;
constexpr uint32_t kTestBoxBranchRva = 0x28D23CCu;
constexpr uint32_t kTestBoxCallRelRva = 0x28D23D1u;
constexpr uint32_t kTestAabbBranchRva = 0x28D2A5Bu;
constexpr uint32_t kTestAabbCallRelRva = 0x28D2A60u;
constexpr uint32_t kTestSphereRva = 0x28D2BB0u;           // Jump target only (not prologue-pinned; PR #355 hooks entry).
constexpr uint32_t kProj8Rva = 0x28D9AD0u;
constexpr uint32_t kProj8NonzeroRva = 0x28D9E80u;
constexpr uint32_t kJobBuilderCopyFlagsRva = 0x361958Eu;  // Copies [cullView + 0x688] -> [rbp + 0x1E4] ([jobCtx + 0x34]).
constexpr uint32_t kSite1Rva = 0x3640A30u;                // Per-view TestSphere wrapper (r8d = [cullView + 0x688]).
constexpr uint32_t kSite1CallBlockRva = 0x3640A7Au;
constexpr uint32_t kSite1CallRelRva = 0x3640A85u;
constexpr uint32_t kSite2Rva = 0x3648240u;                // Worker-job TestSphere wrapper ([rcx + 0x34] = copied flags).
constexpr uint32_t kSite2CallBlockRva = 0x3648290u;
constexpr uint32_t kSite2CallRelRva = 0x3648298u;

// Verified struct offsets on build 337337 (from occ_update and the copyCullView field-copy block).
constexpr uintptr_t kRendererSceneOff = 0x1180u;
constexpr uintptr_t kSceneOccSysOff = 0xC8u;
constexpr uintptr_t kSceneViewMgrOff = 0x2CB8u;
constexpr uintptr_t kOccSysBackendOff = 0x60u;
constexpr uintptr_t kOccSysActiveMaskOff = 0x68u;
constexpr uintptr_t kBackendSlot0ReadyOff = 0xC0u;
constexpr uintptr_t kBackendSlotStride = 0xA0u;
constexpr uintptr_t kBackendSlot1ReadyOff = kBackendSlot0ReadyOff + kBackendSlotStride;   // 0x160
constexpr uintptr_t kViewMgrLeftWrapOff = 0x90u;
constexpr uintptr_t kViewMgrRightWrapOff = 0x98u;
constexpr uintptr_t kWrapRenderViewOff = 0x48u;
constexpr uintptr_t kRenderViewBitOff = 0x8E0u;
constexpr uintptr_t kCullViewBitOff = 0x570u;
constexpr uintptr_t kCullViewTypeFlagsOff = 0x688u;
constexpr uintptr_t kJobCtxViewFlagsOff = 0x34u;          // Copy of [cullView + 0x688] in all 8 Site-2 worker job contexts.

// View-type bit masks on [cullView + 0x688]. Direct +0x688 readers inspected on build 337337 use bits
// 0-1, 3, 4-14, 19, and 20-23 (0xF00000); alias-complete safety of reserving bit 31 is not statically proved
// (docs/vr-occlusion-right-eye.md).
constexpr uint32_t kMainViewFlagsMask = 0x00000003u;
constexpr uint32_t kShadowViewFlagsMask = 0x00007FF0u;
constexpr uint32_t kRightEyeTagBit = 0x80000000u;

// Verified byte pins on build 337337.
constexpr uint8_t kOccUpdateHead[16] = {
    0x48, 0x89, 0x5C, 0x24, 0x18, 0x48, 0x89, 0x74, 0x24, 0x20, 0x55, 0x57, 0x41, 0x54, 0x41, 0x56,
};
constexpr uint8_t kCopyCullViewHead[16] = {
    0x48, 0x89, 0x5C, 0x24, 0x08, 0x48, 0x89, 0x6C, 0x24, 0x10, 0x48, 0x89, 0x74, 0x24, 0x18, 0x57,
};
constexpr uint8_t kCopyCullViewBlock[26] = {
    0x8B, 0x86, 0x58, 0x05, 0x00, 0x00, 0x89, 0x83, 0x88, 0x06, 0x00, 0x00, 0x48,
    0x8B, 0x86, 0x60, 0x05, 0x00, 0x00, 0x48, 0x89, 0x83, 0x70, 0x05, 0x00, 0x00,
};
constexpr uint8_t kMapSlotHead[16] = {
    0xF6, 0xC2, 0x03, 0x74, 0x03, 0x33, 0xC0, 0xC3, 0xF6, 0xC2, 0x10, 0x74, 0x06, 0xB8, 0x02, 0x00,
};
constexpr uint8_t kTestMinMaxBranch[16] = {
    0x85, 0xDB, 0x74, 0x07, 0xE8, 0xD6, 0x7E, 0x00, 0x00, 0xEB, 0x05, 0xE8, 0x1F, 0x7B, 0x00, 0x00,
};
constexpr uint8_t kTestBoxBranch[16] = {
    0x85, 0xDB, 0x74, 0x07, 0xE8, 0xAB, 0x7A, 0x00, 0x00, 0xEB, 0x05, 0xE8, 0xF4, 0x76, 0x00, 0x00,
};
constexpr uint8_t kTestAabbBranch[16] = {
    0x85, 0xFF, 0x74, 0x07, 0xE8, 0x1C, 0x74, 0x00, 0x00, 0xEB, 0x05, 0xE8, 0x65, 0x70, 0x00, 0x00,
};
constexpr uint8_t kProj8Head[10] = {
    0x48, 0x8B, 0xC4, 0x48, 0x81, 0xEC, 0xD8, 0x00, 0x00, 0x00,
};
constexpr uint8_t kProj8NonzeroHead[10] = {
    0x48, 0x8B, 0xC4, 0x48, 0x81, 0xEC, 0xD8, 0x00, 0x00, 0x00,
};
constexpr uint8_t kJobBuilderCopyFlags[12] = {
    0x8B, 0x83, 0x88, 0x06, 0x00, 0x00, 0x89, 0x85, 0xE4, 0x01, 0x00, 0x00,
};
constexpr uint8_t kSite1Head[16] = {
    0x40, 0x53, 0x48, 0x83, 0xEC, 0x50, 0x80, 0x3D, 0xAA, 0x03, 0x91, 0x02, 0x00, 0x4C, 0x8B, 0xCA,
};
constexpr uint8_t kSite1Call[15] = {
    0x33, 0xD2, 0x0F, 0x29, 0x44, 0x24, 0x30, 0x48, 0x8B, 0xCB, 0xE8, 0x27, 0x21, 0x29, 0xFF,
};
constexpr uint8_t kSite2Head[16] = {
    0x40, 0x53, 0x48, 0x83, 0xEC, 0x50, 0x80, 0x79, 0x30, 0x00, 0x4C, 0x8B, 0xC2, 0x48, 0x8B, 0xD9,
};
constexpr uint8_t kSite2Call[12] = {
    0x33, 0xD2, 0x0F, 0x29, 0x44, 0x24, 0x30, 0xE8, 0x14, 0xA9, 0x28, 0xFF,
};

inline uint16_t load16(const uint8_t* p) noexcept { uint16_t v; std::memcpy(&v, p, 2); return v; }
inline uint32_t load32(const uint8_t* p) noexcept { uint32_t v; std::memcpy(&v, p, 4); return v; }
inline int32_t load32s(const uint8_t* p) noexcept { int32_t v; std::memcpy(&v, p, 4); return v; }

struct Image {
    const uint8_t* base = nullptr;
    size_t size = 0;
    bool has(uint64_t rva, size_t n) const noexcept { return base && rva <= size && n <= size - rva; }
    const uint8_t* at(uint64_t rva) const noexcept { return base + rva; }
};

struct Located {
    uint32_t stamp = 0;
    uint32_t sizeOfImage = 0;
    char how[320] = {};
    char why[320] = {};
};

inline bool pinMatches(const Image& img, uint32_t rva, const uint8_t* expected, size_t len) noexcept {
    return img.has(rva, len) && std::memcmp(img.at(rva), expected, len) == 0;
}

inline bool locate(const uint8_t* base, size_t knownSize, Located* out) noexcept {
    *out = Located{};
    if (!base) {
        std::snprintf(out->why, sizeof(out->why), "the game's module could not be resolved");
        return false;
    }
    const size_t minHdr = 0x400;
    if (knownSize && knownSize < minHdr) {
        std::snprintf(out->why, sizeof(out->why), "the module header is truncated");
        return false;
    }
    const uint32_t peOff = load32(base + 0x3C);
    if (peOff < 0x40u || peOff > 0x300u) {
        std::snprintf(out->why, sizeof(out->why), "the PE header offset is implausible");
        return false;
    }
    if (std::memcmp(base + peOff, "PE\0\0", 4) != 0 || load16(base + peOff + 24) != 0x20Bu) {
        std::snprintf(out->why, sizeof(out->why), "the module is not a PE32+ image");
        return false;
    }
    out->stamp = load32(base + peOff + 8);
    out->sizeOfImage = load32(base + peOff + 0x50);
    if (out->stamp != kExpectedTimestamp || out->sizeOfImage != kExpectedImageSize) {
        std::snprintf(out->why, sizeof(out->why),
                      "PE stamp %u and image size %u are not build 337337's (%u / %u); standing down",
                      out->stamp, out->sizeOfImage, kExpectedTimestamp, kExpectedImageSize);
        return false;
    }
    Image img;
    img.base = base;
    img.size = knownSize ? knownSize : out->sizeOfImage;
    if (!pinMatches(img, kOccUpdateRva, kOccUpdateHead, sizeof(kOccUpdateHead))) {
        std::snprintf(out->why, sizeof(out->why), "prologue mismatch at occ_update exe+0x%X", kOccUpdateRva);
        return false;
    }
    if (!pinMatches(img, kCopyCullViewRva, kCopyCullViewHead, sizeof(kCopyCullViewHead))) {
        std::snprintf(out->why, sizeof(out->why), "prologue mismatch at copyCullView exe+0x%X", kCopyCullViewRva);
        return false;
    }
    if (!pinMatches(img, kCopyCullViewCopyBlockRva, kCopyCullViewBlock, sizeof(kCopyCullViewBlock))) {
        std::snprintf(out->why, sizeof(out->why), "field-copy mismatch at copyCullView exe+0x%X", kCopyCullViewCopyBlockRva);
        return false;
    }
    if (!pinMatches(img, kMapViewMaskToOccSlotRva, kMapSlotHead, sizeof(kMapSlotHead))) {
        std::snprintf(out->why, sizeof(out->why), "entry mismatch at mapViewMaskToOccSlot exe+0x%X", kMapViewMaskToOccSlotRva);
        return false;
    }
    if (!pinMatches(img, kTestMinMaxBranchRva, kTestMinMaxBranch, sizeof(kTestMinMaxBranch))) {
        std::snprintf(out->why, sizeof(out->why), "slot-branch mismatch at TestMinMaxAABB exe+0x%X", kTestMinMaxBranchRva);
        return false;
    }
    if (!pinMatches(img, kTestBoxBranchRva, kTestBoxBranch, sizeof(kTestBoxBranch))) {
        std::snprintf(out->why, sizeof(out->why), "slot-branch mismatch at TestBox exe+0x%X", kTestBoxBranchRva);
        return false;
    }
    if (!pinMatches(img, kTestAabbBranchRva, kTestAabbBranch, sizeof(kTestAabbBranch))) {
        std::snprintf(out->why, sizeof(out->why), "slot-branch mismatch at TestAABB exe+0x%X", kTestAabbBranchRva);
        return false;
    }
    if (!pinMatches(img, kProj8Rva, kProj8Head, sizeof(kProj8Head))) {
        std::snprintf(out->why, sizeof(out->why), "prologue mismatch at Proj8 exe+0x%X", kProj8Rva);
        return false;
    }
    if (!pinMatches(img, kProj8NonzeroRva, kProj8NonzeroHead, sizeof(kProj8NonzeroHead))) {
        std::snprintf(out->why, sizeof(out->why), "prologue mismatch at Proj8_nonzero exe+0x%X", kProj8NonzeroRva);
        return false;
    }
    if (!pinMatches(img, kJobBuilderCopyFlagsRva, kJobBuilderCopyFlags, sizeof(kJobBuilderCopyFlags))) {
        std::snprintf(out->why, sizeof(out->why), "flags-copy mismatch at JobBuilder exe+0x%X", kJobBuilderCopyFlagsRva);
        return false;
    }
    if (!pinMatches(img, kSite1Rva, kSite1Head, sizeof(kSite1Head))) {
        std::snprintf(out->why, sizeof(out->why), "prologue mismatch at Site 1 TestSphere wrapper exe+0x%X", kSite1Rva);
        return false;
    }
    if (!pinMatches(img, kSite1CallBlockRva, kSite1Call, sizeof(kSite1Call))) {
        std::snprintf(out->why, sizeof(out->why), "call-site mismatch at Site 1 exe+0x%X", kSite1CallBlockRva);
        return false;
    }
    if (!pinMatches(img, kSite2Rva, kSite2Head, sizeof(kSite2Head))) {
        std::snprintf(out->why, sizeof(out->why), "prologue mismatch at Site 2 TestSphere wrapper exe+0x%X", kSite2Rva);
        return false;
    }
    if (!pinMatches(img, kSite2CallBlockRva, kSite2Call, sizeof(kSite2Call))) {
        std::snprintf(out->why, sizeof(out->why), "call-site mismatch at Site 2 exe+0x%X", kSite2CallBlockRva);
        return false;
    }
    const int64_t site1Target = static_cast<int64_t>(kSite1CallRelRva) + 4 + load32s(img.at(kSite1CallRelRva));
    const int64_t site2Target = static_cast<int64_t>(kSite2CallRelRva) + 4 + load32s(img.at(kSite2CallRelRva));
    if (site1Target != static_cast<int64_t>(kTestSphereRva) || site2Target != static_cast<int64_t>(kTestSphereRva)) {
        std::snprintf(out->why, sizeof(out->why), "Site 1/2 call targets do not resolve to TestSphere exe+0x%X", kTestSphereRva);
        return false;
    }
    std::snprintf(out->how, sizeof(out->how),
                  "build 337337 (PE stamp %u, image size %u); all 14 occlusion-slot pins verified",
                  out->stamp, out->sizeOfImage);
    return true;
}

// ---- pure stereo right-eye selection, slot resolution, and projection rules -----------------------------------------------------

// Parses fix.vr_right_eye_occlusion (default on; "off", "0", or "false" disables routing).
inline bool parseEnabled(const char* value) noexcept {
    if (!value || !*value) return true;
    return std::strcmp(value, "off") != 0 && std::strcmp(value, "0") != 0 && std::strcmp(value, "false") != 0;
}

// Returns the right-eye viewBit to tag on this frame, or 0 whenever stereo slot 1 is not live.
inline uint64_t selectLiveRightEyeBit(bool vrActive, uint8_t slot1Ready, uint64_t occActiveMask,
                                      uint64_t leftBit, uint64_t rightBit) noexcept {
    if (!vrActive || slot1Ready != 1u || rightBit == 0u || rightBit == leftBit) return 0u;
    if ((occActiveMask & rightBit) == 0u) return 0u;
    return rightBit;
}

// True iff copyCullView should mark [cullView + 0x688] with kRightEyeTagBit.
inline bool shouldTagRightEye(bool vrActive, uint64_t liveRightEyeBit, uint64_t cullViewBit, uint32_t viewTypeFlags) noexcept {
    if (!vrActive || liveRightEyeBit == 0u || cullViewBit != liveRightEyeBit) return false;
    if ((viewTypeFlags & kMainViewFlagsMask) == 0u) return false;
    if ((viewTypeFlags & kShadowViewFlagsMask) != 0u) return false;
    return true;
}

inline uint32_t tagRightEyeFlags(uint32_t viewTypeFlags) noexcept {
    return viewTypeFlags | kRightEyeTagBit;
}

// Mirrors patched mapViewMaskToOccSlot (exe+0x288A770):
// main views with kRightEyeTagBit map to slot 1 (right eye); untagged main views map to slot 0 (left/flat);
// shadow masks map to slots 2..9.
inline uint32_t resolveOccSlot(uint32_t viewTypeFlags) noexcept {
    if ((viewTypeFlags & kMainViewFlagsMask) != 0u) {
        return (viewTypeFlags & kRightEyeTagBit) != 0u ? 1u : 0u;
    }
    for (uint32_t i = 0; i < 8u; ++i) {
        if ((viewTypeFlags & (0x10u << i)) != 0u) return 2u + i;
    }
    return 0xFFFFFFFFu;
}

// Mirrors patched Proj8 (perspective) vs Proj8_nonzero (orthographic) dispatch in TestMinMaxAABB/TestBox/TestAABB:
// both perspective main-view slots (0 = left/flat, 1 = right VR) use Proj8; shadow slots (>= 2) use Proj8_nonzero.
inline bool isPerspectiveSlot(uint32_t slot) noexcept {
    return slot < 2u;
}

// Mirrors the Site 1 and Site 2 per-view TestSphere stubs: bit 31 tagged -> slot 1, otherwise stock slot 0.
inline uint32_t resolveLiteralSiteSlot(uint32_t viewTypeFlags) noexcept {
    return (viewTypeFlags & kRightEyeTagBit) != 0u ? 1u : 0u;
}

// ---- x64 stub encoders ----------------------------------------------------------------------------------------------------------
constexpr size_t kMapSlotStubBytes = 31u;
constexpr size_t kProjDispatchStubBytes = 40u;
constexpr size_t kSite1EntryStubBytes = 19u;
constexpr size_t kSite1EntryTrampolineOff = 11u;
constexpr size_t kSite1CallStubBytes = 32u;
constexpr size_t kSite2CallStubBytes = 31u;

// Encodes the mapViewMaskToOccSlot entry stub (31 bytes):
//   test dl, 3; je .shadows; xor eax, eax; test edx, 0x80000000; setne al; ret; .shadows: jmp [rip+0] -> fallthroughAddr
inline size_t encodeMapSlotStub(uint8_t* out, size_t cap, uintptr_t fallthroughAddr) noexcept {
    if (!out || cap < kMapSlotStubBytes) return 0u;
    const uint8_t code[kMapSlotStubBytes] = {
        0xF6, 0xC2, 0x03,                         // test dl, 3
        0x74, 0x0C,                               // je +0x0C -> 0x11 (.shadows)
        0x33, 0xC0,                               // xor eax, eax
        0xF7, 0xC2, 0x00, 0x00, 0x00, 0x80,       // test edx, 0x80000000
        0x0F, 0x95, 0xC0,                         // setne al
        0xC3,                                     // ret
        0xFF, 0x25, 0x00, 0x00, 0x00, 0x00,       // jmp qword ptr [rip+0]
        0, 0, 0, 0, 0, 0, 0, 0,                   // fallthroughAddr (exe+0x288A778)
    };
    std::memcpy(out, code, sizeof(code));
    std::memcpy(out + 23, &fallthroughAddr, 8);
    return kMapSlotStubBytes;
}

enum class SlotReg : uint8_t { Ebx = 0xFBu, Edi = 0xFFu };

// Encodes a Proj8_nonzero call-site dispatch stub (40 bytes):
//   cmp <ebx|edi>, 1; je .persp; jmp [rip+0] -> proj8NonzeroAddr;
//   .persp: mov byte ptr [rip+seenDisp32], 1; jmp [rip+0] -> proj8Addr.
// Preserves every register (including rcx, rdx, r8, r9, xmm*, rsp, and nonvolatiles).
inline size_t encodeProjDispatchStub(uint8_t* out, size_t cap, SlotReg reg, uintptr_t stubRuntimeAddr,
                                     uintptr_t seenFlagAddr, uintptr_t proj8Addr, uintptr_t proj8NonzeroAddr) noexcept {
    if (!out || cap < kProjDispatchStubBytes) return 0u;
    const intptr_t disp = static_cast<intptr_t>(seenFlagAddr) - static_cast<intptr_t>(stubRuntimeAddr + 0x1Au);
    if (disp < INT32_MIN || disp > INT32_MAX) return 0u;
    const int32_t disp32 = static_cast<int32_t>(disp);
    uint8_t code[kProjDispatchStubBytes] = {
        0x83, static_cast<uint8_t>(reg), 0x01,    // cmp <ebx|edi>, 1
        0x74, 0x0E,                               // je +0x0E -> 0x13 (.persp)
        0xFF, 0x25, 0x00, 0x00, 0x00, 0x00,       // jmp qword ptr [rip+0]
        0, 0, 0, 0, 0, 0, 0, 0,                   // proj8NonzeroAddr
        0xC6, 0x05, 0, 0, 0, 0, 0x01,             // mov byte ptr [rip+disp32], 1
        0xFF, 0x25, 0x00, 0x00, 0x00, 0x00,       // jmp qword ptr [rip+0]
        0, 0, 0, 0, 0, 0, 0, 0,                   // proj8Addr
    };
    std::memcpy(code + 11, &proj8NonzeroAddr, 8);
    std::memcpy(code + 21, &disp32, 4);
    std::memcpy(code + 32, &proj8Addr, 8);
    std::memcpy(out, code, sizeof(code));
    return kProjDispatchStubBytes;
}

// Encodes Site 1's CodeHook entry stub (19 bytes):
//   mov dword ptr [rsp + 0x18], r8d; jmp qword ptr [rip + 0] -> trampoline (patched at +11 during CodeHook::install).
// Spills r8d ([cullView + 0x688]) into Site 1's own unused x64 ABI home slot without touching any register or flag.
inline size_t encodeSite1EntryStub(uint8_t* out, size_t cap) noexcept {
    if (!out || cap < kSite1EntryStubBytes) return 0u;
    const uint8_t code[kSite1EntryStubBytes] = {
        0x44, 0x89, 0x44, 0x24, 0x18,             // mov dword ptr [rsp + 0x18], r8d
        0xFF, 0x25, 0x00, 0x00, 0x00, 0x00,       // jmp qword ptr [rip + 0]
        0, 0, 0, 0, 0, 0, 0, 0,                   // trampoline address (written at kSite1EntryTrampolineOff)
    };
    std::memcpy(out, code, sizeof(code));
    return kSite1EntryStubBytes;
}

// Encodes Site 1's call TestSphere stub (32 bytes):
//   mov edx, dword ptr [rsp + 0x78]; shr edx, 31; test edx, edx; je +7;
//   mov byte ptr [rip + seenDisp32], 1; jmp qword ptr [rip + 0] -> testSphereAddr.
// Stack offset at call Site1CallStub: push rbx (-8) + sub rsp, 0x50 (-0x50) + call ret (-8) = -0x60; entry +0x18 => +0x78.
inline size_t encodeSite1CallStub(uint8_t* out, size_t cap, uintptr_t stubRuntimeAddr,
                                  uintptr_t seenFlagAddr, uintptr_t testSphereAddr) noexcept {
    if (!out || cap < kSite1CallStubBytes) return 0u;
    const intptr_t disp = static_cast<intptr_t>(seenFlagAddr) - static_cast<intptr_t>(stubRuntimeAddr + 0x12u);
    if (disp < INT32_MIN || disp > INT32_MAX) return 0u;
    const int32_t disp32 = static_cast<int32_t>(disp);
    uint8_t code[kSite1CallStubBytes] = {
        0x8B, 0x54, 0x24, 0x78,                   // mov edx, dword ptr [rsp + 0x78]
        0xC1, 0xEA, 0x1F,                         // shr edx, 31
        0x85, 0xD2,                               // test edx, edx
        0x74, 0x07,                               // je +7 -> 0x12 (jmp TestSphere)
        0xC6, 0x05, 0, 0, 0, 0, 0x01,             // mov byte ptr [rip + disp32], 1
        0xFF, 0x25, 0x00, 0x00, 0x00, 0x00,       // jmp qword ptr [rip + 0]
        0, 0, 0, 0, 0, 0, 0, 0,                   // testSphereAddr (exe+0x28D2BB0)
    };
    std::memcpy(code + 13, &disp32, 4);
    std::memcpy(code + 24, &testSphereAddr, 8);
    std::memcpy(out, code, sizeof(code));
    return kSite1CallStubBytes;
}

// Encodes Site 2's call TestSphere stub (31 bytes):
//   mov edx, dword ptr [rbx + 0x34]; shr edx, 31; test edx, edx; je +7;
//   mov byte ptr [rip + seenDisp32], 1; jmp qword ptr [rip + 0] -> testSphereAddr.
// In Site 2, rbx holds jobCtx (saved from rcx at entry); [rbx + 0x34] is the [cullView + 0x688] copy from JobBuilder.
inline size_t encodeSite2CallStub(uint8_t* out, size_t cap, uintptr_t stubRuntimeAddr,
                                  uintptr_t seenFlagAddr, uintptr_t testSphereAddr) noexcept {
    if (!out || cap < kSite2CallStubBytes) return 0u;
    const intptr_t disp = static_cast<intptr_t>(seenFlagAddr) - static_cast<intptr_t>(stubRuntimeAddr + 0x11u);
    if (disp < INT32_MIN || disp > INT32_MAX) return 0u;
    const int32_t disp32 = static_cast<int32_t>(disp);
    uint8_t code[kSite2CallStubBytes] = {
        0x8B, 0x53, 0x34,                         // mov edx, dword ptr [rbx + 0x34]
        0xC1, 0xEA, 0x1F,                         // shr edx, 31
        0x85, 0xD2,                               // test edx, edx
        0x74, 0x07,                               // je +7 -> 0x11 (jmp TestSphere)
        0xC6, 0x05, 0, 0, 0, 0, 0x01,             // mov byte ptr [rip + disp32], 1
        0xFF, 0x25, 0x00, 0x00, 0x00, 0x00,       // jmp qword ptr [rip + 0]
        0, 0, 0, 0, 0, 0, 0, 0,                   // testSphereAddr (exe+0x28D2BB0)
    };
    std::memcpy(code + 12, &disp32, 4);
    std::memcpy(code + 23, &testSphereAddr, 8);
    std::memcpy(out, code, sizeof(code));
    return kSite2CallStubBytes;
}

// ---- telemetry & log formats ----------------------------------------------------------------------------------------------------
constexpr uint64_t kHeartbeatMs = 600000ull;   // 10 minutes (matches terrain_cull_cover)

inline int formatLive(char* out, size_t cap, const char* how, bool enabled) noexcept {
    return std::snprintf(out, cap,
                         "vr occlusion eye: installed (%s); fix.vr_right_eye_occlusion = %s (%s)",
                         how ? how : "", enabled ? "on" : "off",
                         enabled ? "routing MainView_Secondary to MOC slot 1 with perspective Proj8"
                                 : "paused; using stock left-eye occlusion queries");
}

inline int formatSettingChange(char* out, size_t cap, bool enabled) noexcept {
    return std::snprintf(out, cap,
                         "vr occlusion eye: fix.vr_right_eye_occlusion = %s (%s)",
                         enabled ? "on" : "off",
                         enabled ? "routing MainView_Secondary to MOC slot 1 with perspective Proj8"
                                 : "paused; using stock left-eye occlusion queries");
}

inline int formatInert(char* out, size_t cap, const char* why) noexcept {
    return std::snprintf(out, cap, "vr occlusion eye: stood down (%s)", why ? why : "");
}

inline int formatFirstRouted(char* out, size_t cap, uint64_t rightEyeBit) noexcept {
    return std::snprintf(out, cap,
                         "vr occlusion eye: first VR stereo frame routed right eye (viewBit 0x%llX) to MOC slot 1",
                         static_cast<unsigned long long>(rightEyeBit));
}

inline int formatHeartbeat(char* out, size_t cap, uint64_t occFrames, uint64_t rightTagged,
                           bool seenMinMax, bool seenBox, bool seenAabb,
                           bool seenSite1 = false, bool seenSite2 = false) noexcept {
    return std::snprintf(out, cap,
                         "vr occlusion eye: 10m heartbeat - stereo frames=%llu, right-eye cull views tagged=%llu, "
                         "slot-1 perspective Proj8 reached (MinMax=%u, Box=%u, AABB=%u), "
                         "per-view TestSphere routed (Site1=%u, Site2=%u)",
                         static_cast<unsigned long long>(occFrames), static_cast<unsigned long long>(rightTagged),
                         seenMinMax ? 1u : 0u, seenBox ? 1u : 0u, seenAabb ? 1u : 0u,
                         seenSite1 ? 1u : 0u, seenSite2 ? 1u : 0u);
}

}  // namespace vr_occ_eye
}  // namespace edvr
