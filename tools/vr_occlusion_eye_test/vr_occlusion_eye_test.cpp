// VR right-eye occlusion slot test rig (vr_occlusion_eye_core.h + vr_occlusion_eye_hook.cpp).
// Pure core tests (C1-C4) compile cleanly on any C++17 host. When built with EDVR_VR_OCCLUSION_EYE_TEST on Windows
// (build.bat :rig_vr_occlusion_eye_test), also runs C5 (live CodeHook + inline patches inside a synthetic build-337337
// module actually executing the emitted x64 stubs) and C6 (source-wiring checks).
//
// Usage:
//   vr_occlusion_eye_test --dry-run
//   vr_occlusion_eye_test --self-test [repo-root]

#include "vr_occlusion_eye_core.h"

#ifdef EDVR_VR_OCCLUSION_EYE_TEST
#include "vr_occlusion_eye_hook.h"
#include <windows.h>
namespace edvr {
void breadcrumb(const char*) {}
}  // namespace edvr
#endif

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

namespace vo = edvr::vr_occ_eye;

static int g_checks = 0;
static int g_failures = 0;

static void check(bool ok, const char* msg) {
    ++g_checks;
    if (!ok) {
        ++g_failures;
        std::fprintf(stderr, "FAIL: %s\n", msg);
    }
}

static void caseSelectionAndTagging() {
    constexpr uint64_t kLeftBit = 0x0000000000000001ull;
    constexpr uint64_t kRightBit = 0x0000000000000002ull;
    constexpr uint64_t kShadowBit = 0x0000000000000004ull;
    constexpr uint64_t kStereoMask = kLeftBit | kRightBit | kShadowBit;

    // Live stereo frame: VR active, slot 1 ready, rightBit in occActiveMask, distinct from leftBit.
    check(vo::selectLiveRightEyeBit(true, 1u, kStereoMask, kLeftBit, kRightBit) == kRightBit,
          "C1 live VR stereo frame publishes right-eye viewBit");
    // Inactive / safety gates -> 0.
    check(vo::selectLiveRightEyeBit(false, 1u, kStereoMask, kLeftBit, kRightBit) == 0u,
          "C1 flat profile returns 0");
    check(vo::selectLiveRightEyeBit(true, 0u, kStereoMask, kLeftBit, kRightBit) == 0u,
          "C1 slot1Ready == 0 returns 0");
    check(vo::selectLiveRightEyeBit(true, 1u, kLeftBit, kLeftBit, kRightBit) == 0u,
          "C1 rightBit missing from occActiveMask returns 0");
    check(vo::selectLiveRightEyeBit(true, 1u, kStereoMask, kLeftBit, kLeftBit) == 0u,
          "C1 identical left/right viewBit returns 0");
    check(vo::selectLiveRightEyeBit(true, 1u, kStereoMask, kLeftBit, 0u) == 0u,
          "C1 zero rightBit returns 0");

    // Tagging decision on copyCullView.
    check(vo::shouldTagRightEye(true, kRightBit, kRightBit, 0x00000001u),
          "C1 right-eye main view (flags=0x1) is tagged");
    check(vo::shouldTagRightEye(true, kRightBit, kRightBit, 0x00000002u),
          "C1 right-eye main view (flags=0x2) is tagged");
    check(!vo::shouldTagRightEye(true, kRightBit, kLeftBit, 0x00000001u),
          "C1 left-eye main view is never tagged");
    check(!vo::shouldTagRightEye(true, kRightBit, kRightBit, 0x00000010u),
          "C1 shadow cascade view (flags=0x10) is never tagged");
    check(!vo::shouldTagRightEye(true, kRightBit, kRightBit, 0x00000011u),
          "C1 combined main+shadow flags stays untagged");
    check(!vo::shouldTagRightEye(false, kRightBit, kRightBit, 0x00000001u),
          "C1 flat profile never tags");
    check(!vo::shouldTagRightEye(true, 0u, kRightBit, 0x00000001u),
          "C1 zero liveRightEyeBit never tags");
    check(vo::tagRightEyeFlags(0x00000001u) == 0x80000001u,
          "C1 tagRightEyeFlags sets bit 31 while preserving existing flags");

    // Config toggle parsing (fix.vr_right_eye_occlusion = on | off, default on).
    check(vo::parseEnabled(nullptr) && vo::parseEnabled("") && vo::parseEnabled("on") && vo::parseEnabled("1"),
          "C1 parseEnabled defaults on for empty, on, and 1");
    check(!vo::parseEnabled("off") && !vo::parseEnabled("0") && !vo::parseEnabled("false"),
          "C1 parseEnabled disables for off, 0, and false");

    // Heartbeat line stays plain ASCII (no em-dash or non-ASCII bytes).
    char hb[384] = {};
    vo::formatHeartbeat(hb, sizeof(hb), 120u, 240u, true, true, true, true, true);
    bool asciiOnly = true;
    for (const char* p = hb; *p; ++p) {
        if (static_cast<unsigned char>(*p) >= 0x80u) asciiOnly = false;
    }
    check(asciiOnly && std::strstr(hb, "MinMax=1, Box=1, AABB=1") != nullptr &&
              std::strstr(hb, "Site1=1, Site2=1") != nullptr,
          "C1 heartbeat log line is plain ASCII and prints Proj8 and per-view TestSphere flags");
}

static void caseSlotAndProjection() {
    // Left eye (untagged main view) -> slot 0 -> perspective Proj8.
    check(vo::resolveOccSlot(0x00000001u) == 0u, "C2 left-eye main view maps to slot 0");
    check(vo::isPerspectiveSlot(0u), "C2 slot 0 uses perspective Proj8");

    // Right eye (bit-31-tagged main view) -> slot 1 -> perspective Proj8.
    check(vo::resolveOccSlot(vo::tagRightEyeFlags(0x00000001u)) == 1u,
          "C2 right-eye tagged main view maps to slot 1");
    check(vo::resolveOccSlot(vo::tagRightEyeFlags(0x00000002u)) == 1u,
          "C2 right-eye tagged bit-1 main view maps to slot 1");
    check(vo::isPerspectiveSlot(1u), "C2 slot 1 uses perspective Proj8");

    // Shadow cascades -> slots 2..9 -> orthographic Proj8_nonzero.
    for (uint32_t i = 0; i < 8u; ++i) {
        const uint32_t slot = vo::resolveOccSlot(0x10u << i);
        check(slot == 2u + i, "C2 shadow mask maps to slots 2..9");
        check(!vo::isPerspectiveSlot(slot), "C2 shadow slots use orthographic Proj8_nonzero");
    }
    check(vo::resolveOccSlot(0u) == 0xFFFFFFFFu, "C2 zero view mask maps to invalid slot");
    check(!vo::isPerspectiveSlot(0xFFFFFFFFu), "C2 invalid slot is not perspective");

    // Per-view literal-slot-0 TestSphere callers (Site 1 and Site 2) map bit-31 tagged flags -> slot 1, else 0.
    check(vo::resolveLiteralSiteSlot(0x00000001u) == 0u, "C2 untagged flags map to slot 0 at Site 1/2");
    check(vo::resolveLiteralSiteSlot(vo::tagRightEyeFlags(0x00000001u)) == 1u,
          "C2 right-eye tagged flags map to slot 1 at Site 1/2");
    check(vo::resolveLiteralSiteSlot(0u) == 0u, "C2 zero flags map to slot 0 at Site 1/2");
}

struct SyntheticPe {
    std::vector<uint8_t> buf;
    SyntheticPe() {
        buf.assign(vo::kExpectedImageSize, 0u);
        const uint32_t peOff = 0x100u;
        std::memcpy(buf.data() + 0x3C, &peOff, 4);
        std::memcpy(buf.data() + peOff, "PE\0\0", 4);
        const uint16_t magic = 0x20Bu;
        std::memcpy(buf.data() + peOff + 24, &magic, 2);
        setStamp(vo::kExpectedTimestamp);
        setImageSize(vo::kExpectedImageSize);
        std::memcpy(buf.data() + vo::kOccUpdateRva, vo::kOccUpdateHead, sizeof(vo::kOccUpdateHead));
        std::memcpy(buf.data() + vo::kCopyCullViewRva, vo::kCopyCullViewHead, sizeof(vo::kCopyCullViewHead));
        std::memcpy(buf.data() + vo::kCopyCullViewCopyBlockRva, vo::kCopyCullViewBlock, sizeof(vo::kCopyCullViewBlock));
        std::memcpy(buf.data() + vo::kMapViewMaskToOccSlotRva, vo::kMapSlotHead, sizeof(vo::kMapSlotHead));
        std::memcpy(buf.data() + vo::kTestMinMaxBranchRva, vo::kTestMinMaxBranch, sizeof(vo::kTestMinMaxBranch));
        std::memcpy(buf.data() + vo::kTestBoxBranchRva, vo::kTestBoxBranch, sizeof(vo::kTestBoxBranch));
        std::memcpy(buf.data() + vo::kTestAabbBranchRva, vo::kTestAabbBranch, sizeof(vo::kTestAabbBranch));
        std::memcpy(buf.data() + vo::kProj8Rva, vo::kProj8Head, sizeof(vo::kProj8Head));
        std::memcpy(buf.data() + vo::kProj8NonzeroRva, vo::kProj8NonzeroHead, sizeof(vo::kProj8NonzeroHead));
        std::memcpy(buf.data() + vo::kJobBuilderCopyFlagsRva, vo::kJobBuilderCopyFlags, sizeof(vo::kJobBuilderCopyFlags));
        std::memcpy(buf.data() + vo::kSite1Rva, vo::kSite1Head, sizeof(vo::kSite1Head));
        std::memcpy(buf.data() + vo::kSite1CallBlockRva, vo::kSite1Call, sizeof(vo::kSite1Call));
        std::memcpy(buf.data() + vo::kSite2Rva, vo::kSite2Head, sizeof(vo::kSite2Head));
        std::memcpy(buf.data() + vo::kSite2CallBlockRva, vo::kSite2Call, sizeof(vo::kSite2Call));
    }
    void setStamp(uint32_t ts) { std::memcpy(buf.data() + 0x100u + 8u, &ts, 4); }
    void setImageSize(uint32_t sz) { std::memcpy(buf.data() + 0x100u + 0x50u, &sz, 4); }
};

static void caseLocate() {
    SyntheticPe pe;
    vo::Located loc;
    check(vo::locate(pe.buf.data(), pe.buf.size(), &loc), "C3 valid build 337337 image passes all 14 pins");

    // TestSphere entry bytes are intentionally not pinned so PR #355 install order stays independent.
    pe.buf[vo::kTestSphereRva] = 0xE9u;
    check(vo::locate(pe.buf.data(), pe.buf.size(), &loc), "C3 TestSphere entry hook does not break locate");
    pe.buf[vo::kTestSphereRva] = 0u;

    pe.setStamp(vo::kExpectedTimestamp + 1u);
    check(!vo::locate(pe.buf.data(), pe.buf.size(), &loc), "C3 wrong PE timestamp stands down");
    pe.setStamp(vo::kExpectedTimestamp);

    pe.setImageSize(vo::kExpectedImageSize - 4096u);
    check(!vo::locate(pe.buf.data(), pe.buf.size(), &loc), "C3 wrong SizeOfImage stands down");
    pe.setImageSize(vo::kExpectedImageSize);

    const uint32_t pinRvas[] = {
        vo::kOccUpdateRva, vo::kCopyCullViewRva, vo::kCopyCullViewCopyBlockRva,
        vo::kMapViewMaskToOccSlotRva, vo::kTestMinMaxBranchRva, vo::kTestBoxBranchRva,
        vo::kTestAabbBranchRva, vo::kProj8Rva, vo::kProj8NonzeroRva,
        vo::kJobBuilderCopyFlagsRva, vo::kSite1Rva, vo::kSite1CallBlockRva,
        vo::kSite2Rva, vo::kSite2CallBlockRva,
    };
    for (uint32_t rva : pinRvas) {
        pe.buf[rva] ^= 0xFFu;
        check(!vo::locate(pe.buf.data(), pe.buf.size(), &loc), "C3 mutating any byte pin stands down");
        pe.buf[rva] ^= 0xFFu;
    }
}

static void caseStubEncoders() {
    uint8_t mapBuf[64] = {};
    const uintptr_t fallthrough = 0x14288A778ull;
    const size_t mapLen = vo::encodeMapSlotStub(mapBuf, sizeof(mapBuf), fallthrough);
    check(mapLen == vo::kMapSlotStubBytes, "C4 mapViewMaskToOccSlot stub has expected 31-byte length");
    check(mapBuf[3] == 0x74u && mapBuf[4] == 0x0Cu && mapBuf[16] == 0xC3u && mapBuf[17] == 0xFFu && mapBuf[18] == 0x25u,
          "C4 mapViewMaskToOccSlot stub je displacement lands on shadows jmp");
    uintptr_t encodedFallthrough = 0;
    std::memcpy(&encodedFallthrough, mapBuf + 23, 8);
    check(encodedFallthrough == fallthrough, "C4 mapViewMaskToOccSlot stub embeds fallthrough address");

    uint8_t projBuf[64] = {};
    const uintptr_t stubAddr = 0x1420000C0ull;
    const uintptr_t seenAddr = 0x142001000ull;
    const uintptr_t p8 = 0x1428D9AD0ull;
    const uintptr_t p8nz = 0x1428D9E80ull;
    const size_t pLen = vo::encodeProjDispatchStub(projBuf, sizeof(projBuf), vo::SlotReg::Edi, stubAddr, seenAddr, p8, p8nz);
    check(pLen == vo::kProjDispatchStubBytes, "C4 Proj8 dispatch stub has expected 40-byte length");
    check(projBuf[0] == 0x83u && projBuf[1] == 0xFFu && projBuf[2] == 0x01u && projBuf[3] == 0x74u && projBuf[4] == 0x0Eu,
          "C4 Proj8 dispatch stub cmp edi,1 / je +0x0E lands on mov [rip+disp],1");
    int32_t disp = 0;
    std::memcpy(&disp, projBuf + 21, 4);
    check(stubAddr + 0x1Au + static_cast<intptr_t>(disp) == seenAddr, "C4 Proj8 dispatch stub RIP-relative flag address exact");

    uint8_t s1Entry[64] = {};
    const size_t s1eLen = vo::encodeSite1EntryStub(s1Entry, sizeof(s1Entry));
    check(s1eLen == vo::kSite1EntryStubBytes && s1Entry[0] == 0x44u && s1Entry[1] == 0x89u &&
              s1Entry[2] == 0x44u && s1Entry[3] == 0x24u && s1Entry[4] == 0x18u &&
              s1Entry[5] == 0xFFu && s1Entry[6] == 0x25u,
          "C4 Site 1 entry stub encodes mov [rsp+0x18], r8d + jmp [rip+0]");

    uint8_t s1Call[64] = {};
    const uintptr_t s1StubAddr = 0x1420001C0ull;
    const uintptr_t s1SeenAddr = 0x142001003ull;
    const uintptr_t tsAddr = 0x1428D2BB0ull;
    const size_t s1cLen = vo::encodeSite1CallStub(s1Call, sizeof(s1Call), s1StubAddr, s1SeenAddr, tsAddr);
    int32_t s1Disp = 0;
    uintptr_t s1Target = 0;
    std::memcpy(&s1Disp, s1Call + 13, 4);
    std::memcpy(&s1Target, s1Call + 24, 8);
    check(s1cLen == vo::kSite1CallStubBytes && s1Call[0] == 0x8Bu && s1Call[3] == 0x78u &&
              s1StubAddr + 0x12u + static_cast<intptr_t>(s1Disp) == s1SeenAddr && s1Target == tsAddr,
          "C4 Site 1 call stub reads [rsp+0x78], updates seenSite1 RIP-relative, and jumps to TestSphere");

    uint8_t s2Call[64] = {};
    const uintptr_t s2StubAddr = 0x142000200ull;
    const uintptr_t s2SeenAddr = 0x142001004ull;
    const size_t s2cLen = vo::encodeSite2CallStub(s2Call, sizeof(s2Call), s2StubAddr, s2SeenAddr, tsAddr);
    int32_t s2Disp = 0;
    uintptr_t s2Target = 0;
    std::memcpy(&s2Disp, s2Call + 12, 4);
    std::memcpy(&s2Target, s2Call + 23, 8);
    check(s2cLen == vo::kSite2CallStubBytes && s2Call[0] == 0x8Bu && s2Call[1] == 0x53u && s2Call[2] == 0x34u &&
              s2StubAddr + 0x11u + static_cast<intptr_t>(s2Disp) == s2SeenAddr && s2Target == tsAddr,
          "C4 Site 2 call stub reads [rbx+0x34], updates seenSite2 RIP-relative, and jumps to TestSphere");
}

#ifdef EDVR_VR_OCCLUSION_EYE_TEST
static std::string slurp(const std::string& path) {
    std::ifstream in(path, std::ios::binary);
    if (!in) return {};
    std::ostringstream ss;
    ss << in.rdbuf();
    return ss.str();
}

static bool has(const std::string& text, const char* needle) { return text.find(needle) != std::string::npos; }

static size_t occurrences(const std::string& text, const char* needle) {
    size_t n = 0, pos = 0;
    const size_t len = std::strlen(needle);
    while ((pos = text.find(needle, pos)) != std::string::npos) { ++n; pos += len; }
    return n;
}

// Synthetic executable build-337337 module that executes real occ_update, copyCullView, mapViewMaskToOccSlot,
// and all three TestMinMaxAABB/TestBox/TestAABB Proj8/Proj8_nonzero dispatch branches!
struct SyntheticExecImage {
    uint8_t* base = nullptr;
    SyntheticExecImage() {
        base = static_cast<uint8_t*>(VirtualAlloc(nullptr, vo::kExpectedImageSize, MEM_RESERVE, PAGE_NOACCESS));
        check(base != nullptr, "C5 VirtualAlloc reserve 100 MB synthetic module");
        auto commit = [&](uint32_t rva, size_t len, DWORD prot) {
            const uintptr_t p0 = (reinterpret_cast<uintptr_t>(base) + rva) & ~uintptr_t(0xFFFu);
            const uintptr_t p1 = (reinterpret_cast<uintptr_t>(base) + rva + len + 0xFFFu) & ~uintptr_t(0xFFFu);
            check(VirtualAlloc(reinterpret_cast<void*>(p0), p1 - p0, MEM_COMMIT, prot) != nullptr, "C5 VirtualAlloc commit page");
        };
        commit(0, 0x1000u, PAGE_READWRITE);
        commit(0x285F000u, 0x4000u, PAGE_EXECUTE_READWRITE);   // occ_update + copyCullView
        commit(0x288A000u, 0x1000u, PAGE_EXECUTE_READWRITE);   // mapViewMaskToOccSlot
        commit(0x28D1000u, 0x3000u, PAGE_EXECUTE_READWRITE);   // TestMinMaxAABB + TestBox + TestAABB + TestSphere
        commit(0x28D9000u, 0x1000u, PAGE_EXECUTE_READWRITE);   // Proj8 + Proj8_nonzero
        commit(0x3619000u, 0x1000u, PAGE_EXECUTE_READWRITE);   // JobBuilder flags-copy pin
        commit(0x3640000u, 0x1000u, PAGE_EXECUTE_READWRITE);   // Site 1 per-view TestSphere wrapper
        commit(0x3648000u, 0x1000u, PAGE_EXECUTE_READWRITE);   // Site 2 worker-job TestSphere wrapper
        commit(0x5F50000u, 0x1000u, PAGE_READWRITE);           // Site 1 enable global byte (exe+0x5F50DE7)
        base[0x5F50DE7u] = 1u;

        // PE32+ header
        const uint32_t peOff = 0x100u;
        std::memcpy(base + 0x3C, &peOff, 4);
        std::memcpy(base + peOff, "PE\0\0", 4);
        const uint16_t magic = 0x20Bu;
        std::memcpy(base + peOff + 24, &magic, 2);
        std::memcpy(base + peOff + 8, &vo::kExpectedTimestamp, 4);
        std::memcpy(base + peOff + 0x50, &vo::kExpectedImageSize, 4);

        // 1. Synthetic occ_update at kOccUpdateRva: pinned 16-byte prologue + balanced epilogue (no-op).
        {
            uint8_t* p = base + vo::kOccUpdateRva;
            std::memcpy(p, vo::kOccUpdateHead, sizeof(vo::kOccUpdateHead));
            const uint8_t epilogue[] = {
                0x41, 0x5E, 0x41, 0x5C, 0x5F, 0x5D,       // pop r14; pop r12; pop rdi; pop rbp
                0x48, 0x8B, 0x74, 0x24, 0x20,             // mov rsi, [rsp+20h]
                0x48, 0x8B, 0x5C, 0x24, 0x18,             // mov rbx, [rsp+18h]
                0xC3,                                     // ret
            };
            std::memcpy(p + sizeof(vo::kOccUpdateHead), epilogue, sizeof(epilogue));
        }

        // 2. Synthetic copyCullView at kCopyCullViewRva: pinned 16-byte prologue, copies [rdx+0x558]->[rcx+0x688] and
        //    [rdx+0x560]->[rcx+0x570] using the pinned block at kCopyCullViewCopyBlockRva, then returns!
        {
            uint8_t* p = base + vo::kCopyCullViewRva;
            std::memcpy(p, vo::kCopyCullViewHead, sizeof(vo::kCopyCullViewHead));
            const uint8_t setup[] = {
                0x48, 0x8B, 0xD9,                         // mov rbx, rcx (cullView)
                0x48, 0x8B, 0xF2,                         // mov rsi, rdx (viewDesc)
                0xE9, 0, 0, 0, 0,                         // jmp kCopyCullViewCopyBlockRva
            };
            std::memcpy(p + 16, setup, sizeof(setup));
            const int32_t jmpRel = static_cast<int32_t>(vo::kCopyCullViewCopyBlockRva - (vo::kCopyCullViewRva + 16u + sizeof(setup)));
            std::memcpy(p + 16 + 7, &jmpRel, 4);

            uint8_t* blk = base + vo::kCopyCullViewCopyBlockRva;
            std::memcpy(blk, vo::kCopyCullViewBlock, sizeof(vo::kCopyCullViewBlock));
            const uint8_t epilogue[] = {
                0x5F,                                     // pop rdi
                0x48, 0x8B, 0x74, 0x24, 0x18,             // mov rsi, [rsp+18h]
                0x48, 0x8B, 0x6C, 0x24, 0x10,             // mov rbp, [rsp+10h]
                0x48, 0x8B, 0x5C, 0x24, 0x08,             // mov rbx, [rsp+08h]
                0xC3,                                     // ret
            };
            std::memcpy(blk + sizeof(vo::kCopyCullViewBlock), epilogue, sizeof(epilogue));
        }

        // 3. Synthetic mapViewMaskToOccSlot at kMapViewMaskToOccSlotRva: pinned 16-byte head + rest of shadow decode.
        {
            uint8_t* p = base + vo::kMapViewMaskToOccSlotRva;
            std::memcpy(p, vo::kMapSlotHead, sizeof(vo::kMapSlotHead));
            const uint8_t tail[] = {
                0x00, 0x00, 0xC3,                         // completes mov eax, 2; ret
                0xB8, 0xFF, 0xFF, 0xFF, 0xFF, 0xC3,       // mov eax, -1; ret
            };
            std::memcpy(p + sizeof(vo::kMapSlotHead), tail, sizeof(tail));
        }

        // 4. Synthetic Proj8 (returns 10 = perspective) and Proj8_nonzero (returns 20 = orthographic).
        //    Each preserves the pinned 10-byte prologue: mov rax, rsp; sub rsp, 0xD8.
        {
            const uint8_t proj8Tail[] = {
                0xB8, 0x0A, 0x00, 0x00, 0x00,             // mov eax, 10 (perspective)
                0x48, 0x81, 0xC4, 0xD8, 0x00, 0x00, 0x00, // add rsp, 0xD8
                0xC3,                                     // ret
            };
            std::memcpy(base + vo::kProj8Rva, vo::kProj8Head, sizeof(vo::kProj8Head));
            std::memcpy(base + vo::kProj8Rva + sizeof(vo::kProj8Head), proj8Tail, sizeof(proj8Tail));

            const uint8_t proj8NzTail[] = {
                0xB8, 0x14, 0x00, 0x00, 0x00,             // mov eax, 20 (orthographic)
                0x48, 0x81, 0xC4, 0xD8, 0x00, 0x00, 0x00, // add rsp, 0xD8
                0xC3,                                     // ret
            };
            std::memcpy(base + vo::kProj8NonzeroRva, vo::kProj8NonzeroHead, sizeof(vo::kProj8NonzeroHead));
            std::memcpy(base + vo::kProj8NonzeroRva + sizeof(vo::kProj8NonzeroHead), proj8NzTail, sizeof(proj8NzTail));
        }

        // 5. Three synthetic branch wrappers executing the EXACT build-337337 16-byte branch sequences!
        //    Wrapper signature: uint32_t __fastcall testSite(uint32_t slot) -> returns 10 (Proj8) or 20 (Proj8_nonzero).
        auto emitBranchWrapper = [&](uint32_t branchRva, const uint8_t branchBytes[16], bool useEdi) {
            // Entry 16 bytes before branchRva: push rbx/rdi; sub rsp, 0x20; mov ebx/edi, ecx; [exact 16B branch]; add rsp, 0x20; pop rbx/rdi; ret.
            uint8_t* entry = base + branchRva - 7u;
            const uint8_t preEbx[7] = {0x53, 0x48, 0x83, 0xEC, 0x20, 0x8B, 0xD9};         // push rbx; sub rsp,20h; mov ebx,ecx
            const uint8_t preEdi[7] = {0x57, 0x48, 0x83, 0xEC, 0x20, 0x8B, 0xF9};         // push rdi; sub rsp,20h; mov edi,ecx
            const uint8_t postEbx[6] = {0x48, 0x83, 0xC4, 0x20, 0x5B, 0xC3};              // add rsp,20h; pop rbx; ret
            const uint8_t postEdi[6] = {0x48, 0x83, 0xC4, 0x20, 0x5F, 0xC3};              // add rsp,20h; pop rdi; ret
            std::memcpy(entry, useEdi ? preEdi : preEbx, 7u);
            std::memcpy(base + branchRva, branchBytes, 16u);
            std::memcpy(base + branchRva + 16u, useEdi ? postEdi : postEbx, 6u);
        };
        emitBranchWrapper(vo::kTestMinMaxBranchRva, vo::kTestMinMaxBranch, false);
        emitBranchWrapper(vo::kTestBoxBranchRva, vo::kTestBoxBranch, false);
        emitBranchWrapper(vo::kTestAabbBranchRva, vo::kTestAabbBranch, true);

        // 6. Synthetic TestSphere at kTestSphereRva: records received slot (edx) into *(uint32_t*)rcx and returns 1.
        {
            const uint8_t testSphereCode[] = {
                0x89, 0x11,                               // mov dword ptr [rcx], edx
                0xB0, 0x01,                               // mov al, 1
                0xC3,                                     // ret
            };
            std::memcpy(base + vo::kTestSphereRva, testSphereCode, sizeof(testSphereCode));
        }

        // 7. JobBuilder flags-copy pin at kJobBuilderCopyFlagsRva.
        std::memcpy(base + vo::kJobBuilderCopyFlagsRva, vo::kJobBuilderCopyFlags, sizeof(vo::kJobBuilderCopyFlags));

        // 8. Synthetic Site 1 at kSite1Rva (exact pinned head, stack depth, clobbered r8d, and exact pinned call block).
        {
            uint8_t* p = base + vo::kSite1Rva;
            std::memcpy(p, vo::kSite1Head, sizeof(vo::kSite1Head));
            const uint8_t body[] = {
                0x48, 0x8B, 0xD9,                         // mov rbx, rcx
                0x74, 0x4F,                               // je 0x3640A94
                0x41, 0xF6, 0xC0, 0x01,                   // test r8b, 1
                0x74, 0x49,                               // je 0x3640A94
                0x41, 0xB8, 0xEF, 0xBE, 0xAD, 0xDE,       // mov r8d, 0xDEADBEEF (proves stub reads spilled [rsp+0x78])
                0xEB, 0x27,                               // jmp 0x3640A7A (next RIP 0x3640A53 + 0x27 = 0x3640A7A)
            };
            std::memcpy(p + sizeof(vo::kSite1Head), body, sizeof(body));
            std::memcpy(base + vo::kSite1CallBlockRva, vo::kSite1Call, sizeof(vo::kSite1Call));
            const uint8_t epilogue[] = {
                0x84, 0xC0, 0x0F, 0x94, 0xC0,             // test al, al; sete al
                0x48, 0x83, 0xC4, 0x50, 0x5B, 0xC3,       // add rsp, 0x50; pop rbx; ret
                0x32, 0xC0,                               // xor al, al (0x3640A94)
                0x48, 0x83, 0xC4, 0x50, 0x5B, 0xC3,       // add rsp, 0x50; pop rbx; ret
            };
            std::memcpy(base + vo::kSite1CallBlockRva + sizeof(vo::kSite1Call), epilogue, sizeof(epilogue));
        }

        // 9. Synthetic Site 2 at kSite2Rva (exact pinned head, stack depth, rbx = jobCtx, and exact pinned call block).
        {
            uint8_t* p = base + vo::kSite2Rva;
            std::memcpy(p, vo::kSite2Head, sizeof(vo::kSite2Head));
            const uint8_t body[] = {
                0x75, 0x50,                               // jne 0x36482A2
                0x48, 0x8B, 0x0B,                         // mov rcx, qword ptr [rbx] (occSys)
                0xEB, 0x39,                               // jmp 0x3648290 (next RIP 0x3648257 + 0x39 = 0x3648290)
            };
            std::memcpy(p + sizeof(vo::kSite2Head), body, sizeof(body));
            std::memcpy(base + vo::kSite2CallBlockRva, vo::kSite2Call, sizeof(vo::kSite2Call));
            const uint8_t epilogue[] = {
                0x48, 0x83, 0xC4, 0x50, 0x5B, 0xC3,       // add rsp, 0x50; pop rbx; ret
                0xB0, 0x01,                               // mov al, 1 (0x36482A2)
                0x48, 0x83, 0xC4, 0x50, 0x5B, 0xC3,       // add rsp, 0x50; pop rbx; ret
            };
            std::memcpy(base + vo::kSite2CallBlockRva + sizeof(vo::kSite2Call), epilogue, sizeof(epilogue));
        }

        FlushInstructionCache(GetCurrentProcess(), base + 0x285F000u, 0x4000u);
        FlushInstructionCache(GetCurrentProcess(), base + 0x288A000u, 0x1000u);
        FlushInstructionCache(GetCurrentProcess(), base + 0x28D1000u, 0x3000u);
        FlushInstructionCache(GetCurrentProcess(), base + 0x28D9000u, 0x1000u);
        FlushInstructionCache(GetCurrentProcess(), base + 0x3619000u, 0x1000u);
        FlushInstructionCache(GetCurrentProcess(), base + 0x3640000u, 0x1000u);
        FlushInstructionCache(GetCurrentProcess(), base + 0x3648000u, 0x1000u);
    }
    ~SyntheticExecImage() {
        if (base) VirtualFree(base, 0, MEM_RELEASE);
    }
};

static void caseLiveHooksAndStubs() {
    using OccUpdateFn = void (__fastcall*)(uintptr_t);
    using CopyCullViewFn = void (__fastcall*)(uintptr_t, uintptr_t, uintptr_t, uintptr_t);
    using MapSlotFn = uint32_t (__fastcall*)(uintptr_t, uint32_t);
    using SiteFn = uint32_t (__fastcall*)(uint32_t);
    using Site1Fn = uint8_t (__fastcall*)(uintptr_t, uintptr_t, uint32_t);
    using Site2Fn = uint8_t (__fastcall*)(uintptr_t, uintptr_t);

    SyntheticExecImage img;
    const auto callSite1 = reinterpret_cast<Site1Fn>(img.base + vo::kSite1Rva);
    const auto callSite2 = reinterpret_cast<Site2Fn>(img.base + vo::kSite2Rva);

    // 0. Unpatched baseline: both Site 1 and Site 2 pass hardcoded slot 0 even with bit 31 set.
    {
        uint32_t recordedSlot = 99u;
        uint8_t jobCtx[0x40] = {};
        const uintptr_t recPtr = reinterpret_cast<uintptr_t>(&recordedSlot);
        std::memcpy(jobCtx, &recPtr, sizeof(recPtr));
        const uint32_t tagged = vo::tagRightEyeFlags(0x00000001u);
        std::memcpy(jobCtx + vo::kJobCtxViewFlagsOff, &tagged, 4);
        callSite1(recPtr, 0, tagged);
        check(recordedSlot == 0u, "C5 unpatched Site 1 passes literal slot 0 even for right eye");
        recordedSlot = 99u;
        callSite2(reinterpret_cast<uintptr_t>(jobCtx), 0);
        check(recordedSlot == 0u, "C5 unpatched Site 2 passes literal slot 0 even for right eye");
    }

    // 1. Flat-only install stands down without touching a single byte.
    edvr::vrOcclusionEyeTestReset();
    edvr::vrOcclusionEyeTestSetImage(img.base);
    edvr::vrOcclusionEyeInstall(true);
    check(!edvr::vrOcclusionEyeTestState().installed, "C5 flat-only scope stands down");
    check(std::memcmp(img.base + vo::kMapViewMaskToOccSlotRva, vo::kMapSlotHead, sizeof(vo::kMapSlotHead)) == 0,
          "C5 flat-only scope leaves mapViewMaskToOccSlot untouched");

    // 1b. Starting with fix.vr_right_eye_occlusion = off installs paused (relay gate 0, stock slot 0).
    edvr::vrOcclusionEyeTestReset();
    edvr::vrOcclusionEyeTestSetImage(img.base);
    edvr::vrOcclusionEyeTestSetVrProfile(true);
    edvr::vrOcclusionEyeTestSetEnabled(false);
    edvr::vrOcclusionEyeInstall(false);
    check(edvr::vrOcclusionEyeTestState().installed && !edvr::vrOcclusionEyeTestState().enabled,
          "C5 startup with fix.vr_right_eye_occlusion = off installs paused");

    // 2. VR-scoped install with default on succeeds cleanly.
    edvr::vrOcclusionEyeTestReset();
    edvr::vrOcclusionEyeTestSetImage(img.base);
    edvr::vrOcclusionEyeTestSetVrProfile(true);
    edvr::vrOcclusionEyeTestSetEnabled(true);
    edvr::vrOcclusionEyeInstall(false);
    check(edvr::vrOcclusionEyeTestState().installed && edvr::vrOcclusionEyeTestState().enabled,
          "C5 VR-scoped install succeeds enabled on build 337337 image");
    check(edvr::vrOcclusionEyeTestLineCount() == 1, "C5 install logs one live line");

    const auto callOccUpdate = reinterpret_cast<OccUpdateFn>(img.base + vo::kOccUpdateRva);
    const auto callCopyCull = reinterpret_cast<CopyCullViewFn>(img.base + vo::kCopyCullViewRva);
    const auto callMapSlot = reinterpret_cast<MapSlotFn>(img.base + vo::kMapViewMaskToOccSlotRva);
    const auto callMinMax = reinterpret_cast<SiteFn>(img.base + vo::kTestMinMaxBranchRva - 7u);
    const auto callBox = reinterpret_cast<SiteFn>(img.base + vo::kTestBoxBranchRva - 7u);
    const auto callAabb = reinterpret_cast<SiteFn>(img.base + vo::kTestAabbBranchRva - 7u);

    // Build synthetic renderer -> scene -> {occSys -> backend, viewMgr -> {leftWrap, rightWrap}}.
    std::vector<uint8_t> renderer(0x1200u, 0u);
    std::vector<uint8_t> scene(0x2D00u, 0u);
    std::vector<uint8_t> occSys(0x100u, 0u);
    std::vector<uint8_t> backend(0x200u, 0u);
    std::vector<uint8_t> viewMgr(0x100u, 0u);
    std::vector<uint8_t> leftWrap(0x80u, 0u), rightWrap(0x80u, 0u);
    std::vector<uint8_t> leftRv(0x900u, 0u), rightRv(0x900u, 0u);

    auto putPtr = [](std::vector<uint8_t>& buf, size_t off, const void* ptr) {
        uintptr_t v = reinterpret_cast<uintptr_t>(ptr);
        std::memcpy(buf.data() + off, &v, sizeof(v));
    };
    putPtr(renderer, vo::kRendererSceneOff, scene.data());
    putPtr(scene, vo::kSceneOccSysOff, occSys.data());
    putPtr(scene, vo::kSceneViewMgrOff, viewMgr.data());
    putPtr(occSys, vo::kOccSysBackendOff, backend.data());
    putPtr(viewMgr, vo::kViewMgrLeftWrapOff, leftWrap.data());
    putPtr(viewMgr, vo::kViewMgrRightWrapOff, rightWrap.data());
    putPtr(leftWrap, vo::kWrapRenderViewOff, leftRv.data());
    putPtr(rightWrap, vo::kWrapRenderViewOff, rightRv.data());

    const uint64_t kLeftBit = 0x10ull;
    const uint64_t kRightBit = 0x20ull;
    const uint64_t kStereoMask = kLeftBit | kRightBit;
    std::memcpy(leftRv.data() + vo::kRenderViewBitOff, &kLeftBit, 8);
    std::memcpy(rightRv.data() + vo::kRenderViewBitOff, &kRightBit, 8);
    std::memcpy(occSys.data() + vo::kOccSysActiveMaskOff, &kStereoMask, 8);
    backend[vo::kBackendSlot1ReadyOff] = 1u;

    // Run hooked occ_update -> publishes liveRightBit = 0x20.
    callOccUpdate(reinterpret_cast<uintptr_t>(renderer.data()));
    check(edvr::vrOcclusionEyeTestState().liveRightBit == kRightBit, "C5 occ_update publishes live right-eye viewBit");

    // Run hooked copyCullView for Left Eye, Right Eye, and Shadow Cascade.
    auto runCopy = [&](uint64_t bit, uint32_t flags) -> uint32_t {
        std::vector<uint8_t> viewDesc(0x600u, 0u);
        std::vector<uint8_t> cullView(0x700u, 0u);
        std::memcpy(viewDesc.data() + 0x558u, &flags, 4);
        std::memcpy(viewDesc.data() + 0x560u, &bit, 8);
        callCopyCull(reinterpret_cast<uintptr_t>(cullView.data()), reinterpret_cast<uintptr_t>(viewDesc.data()), 0, 0);
        uint32_t outFlags = 0;
        std::memcpy(&outFlags, cullView.data() + vo::kCullViewTypeFlagsOff, 4);
        return outFlags;
    };

    const uint32_t leftFlags = runCopy(kLeftBit, 0x00000001u);
    const uint32_t rightFlags = runCopy(kRightBit, 0x00000001u);
    const uint32_t shadowFlags = runCopy(kRightBit, 0x00000010u);

    check(leftFlags == 0x00000001u, "C5 copyCullView leaves left-eye flags untagged");
    check(rightFlags == 0x80000001u, "C5 copyCullView tags right-eye main view with bit 31");
    check(shadowFlags == 0x00000010u, "C5 copyCullView leaves shadow cascade untagged");

    // Execute patched mapViewMaskToOccSlot stub!
    check(callMapSlot(0, leftFlags) == 0u, "C5 patched mapViewMaskToOccSlot maps left eye -> slot 0");
    check(callMapSlot(0, rightFlags) == 1u, "C5 patched mapViewMaskToOccSlot maps right eye -> slot 1");
    check(callMapSlot(0, shadowFlags) == 2u, "C5 patched mapViewMaskToOccSlot maps shadow mask -> slot 2 via fallthrough");
    check(callMapSlot(0, 0u) == 0xFFFFFFFFu, "C5 patched mapViewMaskToOccSlot maps 0 -> -1 via fallthrough");

    // Execute ALL THREE patched Proj8_nonzero call-site stubs! (10 = perspective Proj8, 20 = ortho Proj8_nonzero).
    check(callMinMax(0u) == 10u && callBox(0u) == 10u && callAabb(0u) == 10u,
          "C5 slot 0 calls perspective Proj8 across all three test functions");
    check(callMinMax(1u) == 10u && callBox(1u) == 10u && callAabb(1u) == 10u,
          "C5 slot 1 (right eye) calls perspective Proj8 across TestMinMaxAABB, TestBox, and TestAABB");
    check(callMinMax(2u) == 20u && callBox(2u) == 20u && callAabb(2u) == 20u,
          "C5 slot 2 (shadow cascade) still calls orthographic Proj8_nonzero across all three test functions");

    // Execute BOTH routed per-view TestSphere callers (Site 1 and Site 2) live!
    {
        uint32_t recordedSlot = 99u;
        const uintptr_t recPtr = reinterpret_cast<uintptr_t>(&recordedSlot);
        uint8_t jobCtx[0x40] = {};
        std::memcpy(jobCtx, &recPtr, sizeof(recPtr));

        // Left eye (untagged flags) -> slot 0, seenSite1/2 remain false.
        callSite1(recPtr, 0, leftFlags);
        check(recordedSlot == 0u && !edvr::vrOcclusionEyeTestState().seenSite1,
              "C5 routed Site 1 passes slot 0 for left-eye untagged flags");
        recordedSlot = 99u;
        std::memcpy(jobCtx + vo::kJobCtxViewFlagsOff, &leftFlags, 4);
        callSite2(reinterpret_cast<uintptr_t>(jobCtx), 0);
        check(recordedSlot == 0u && !edvr::vrOcclusionEyeTestState().seenSite2,
              "C5 routed Site 2 passes slot 0 for left-eye untagged flags");

        // Right eye (bit-31 tagged flags) -> slot 1, seenSite1/2 latch true!
        recordedSlot = 99u;
        callSite1(recPtr, 0, rightFlags);
        check(recordedSlot == 1u && edvr::vrOcclusionEyeTestState().seenSite1,
              "C5 routed Site 1 passes slot 1 for right-eye tagged flags and latches seenSite1");
        recordedSlot = 99u;
        std::memcpy(jobCtx + vo::kJobCtxViewFlagsOff, &rightFlags, 4);
        callSite2(reinterpret_cast<uintptr_t>(jobCtx), 0);
        check(recordedSlot == 1u && edvr::vrOcclusionEyeTestState().seenSite2,
              "C5 routed Site 2 passes slot 1 for right-eye tagged flags and latches seenSite2");
    }

    const auto st = edvr::vrOcclusionEyeTestState();
    check(st.seenMinMax && st.seenBox && st.seenAabb && st.seenSite1 && st.seenSite2,
          "C5 all three Proj8 stubs and both per-view TestSphere stubs recorded slot-1 hits");
    check(st.stereoFrames == 1u && st.rightTagged == 1u, "C5 telemetry counts stereo frame and right-eye tag");

    // Flat profile / slot1Ready == 0 disables tagging cleanly.
    backend[vo::kBackendSlot1ReadyOff] = 0u;
    callOccUpdate(reinterpret_cast<uintptr_t>(renderer.data()));
    check(edvr::vrOcclusionEyeTestState().liveRightBit == 0u, "C5 slot1Ready == 0 clears liveRightBit");
    check(runCopy(kRightBit, 0x00000001u) == 0x00000001u, "C5 with slot1Ready == 0 right eye is untagged");

    backend[vo::kBackendSlot1ReadyOff] = 1u;
    edvr::vrOcclusionEyeTestSetVrProfile(false);
    callOccUpdate(reinterpret_cast<uintptr_t>(renderer.data()));
    check(edvr::vrOcclusionEyeTestState().liveRightBit == 0u, "C5 flat profile clears liveRightBit");
    check(runCopy(kRightBit, 0x00000001u) == 0x00000001u, "C5 flat profile leaves right eye untagged");

    // Live off switch (fix.vr_right_eye_occlusion = off -> on): stops routing cleanly without restart.
    edvr::vrOcclusionEyeTestSetVrProfile(true);
    callOccUpdate(reinterpret_cast<uintptr_t>(renderer.data()));
    check(edvr::vrOcclusionEyeTestState().liveRightBit == kRightBit, "C5 VR profile restores liveRightBit");
    edvr::vrOcclusionEyeTestSetEnabled(false);
    check(!edvr::vrOcclusionEyeTestState().enabled && edvr::vrOcclusionEyeTestState().liveRightBit == 0u,
          "C5 live off switch clears enabled and liveRightBit immediately");
    callOccUpdate(reinterpret_cast<uintptr_t>(renderer.data()));
    check(edvr::vrOcclusionEyeTestState().liveRightBit == 0u, "C5 while off, occ_update bypasses detour and keeps liveRightBit 0");
    check(runCopy(kRightBit, 0x00000001u) == 0x00000001u, "C5 while off, right eye is untagged (stock slot 0 behavior)");
    check(callMapSlot(0, 0x00000001u) == 0u, "C5 while off, untagged right eye maps to stock slot 0");
    {
        uint32_t recordedSlot = 99u;
        const uintptr_t recPtr = reinterpret_cast<uintptr_t>(&recordedSlot);
        uint8_t jobCtx[0x40] = {};
        std::memcpy(jobCtx, &recPtr, sizeof(recPtr));
        const uint32_t offFlags = runCopy(kRightBit, 0x00000001u);
        std::memcpy(jobCtx + vo::kJobCtxViewFlagsOff, &offFlags, 4);
        callSite1(recPtr, 0, offFlags);
        check(recordedSlot == 0u, "C5 while off, Site 1 passes stock slot 0");
        recordedSlot = 99u;
        callSite2(reinterpret_cast<uintptr_t>(jobCtx), 0);
        check(recordedSlot == 0u, "C5 while off, Site 2 passes stock slot 0");
    }
    edvr::vrOcclusionEyeTestSetEnabled(true);
    callOccUpdate(reinterpret_cast<uintptr_t>(renderer.data()));
    check(edvr::vrOcclusionEyeTestState().enabled && edvr::vrOcclusionEyeTestState().liveRightBit == kRightBit,
          "C5 live on switch re-enables right-eye routing");
    check(runCopy(kRightBit, 0x00000001u) == 0x80000001u, "C5 after live re-enable, right eye is tagged again");

    // Clean reset restores every patched byte verbatim.
    edvr::vrOcclusionEyeTestReset();
    check(std::memcmp(img.base + vo::kMapViewMaskToOccSlotRva, vo::kMapSlotHead, sizeof(vo::kMapSlotHead)) == 0,
          "C5 reset restores mapViewMaskToOccSlot bytes verbatim");
    check(std::memcmp(img.base + vo::kTestMinMaxBranchRva, vo::kTestMinMaxBranch, sizeof(vo::kTestMinMaxBranch)) == 0 &&
              std::memcmp(img.base + vo::kTestBoxBranchRva, vo::kTestBoxBranch, sizeof(vo::kTestBoxBranch)) == 0 &&
              std::memcmp(img.base + vo::kTestAabbBranchRva, vo::kTestAabbBranch, sizeof(vo::kTestAabbBranch)) == 0,
          "C5 reset restores all three Proj8_nonzero call-site bytes verbatim");
    check(std::memcmp(img.base + vo::kSite1Rva, vo::kSite1Head, sizeof(vo::kSite1Head)) == 0 &&
              std::memcmp(img.base + vo::kSite1CallBlockRva, vo::kSite1Call, sizeof(vo::kSite1Call)) == 0 &&
              std::memcmp(img.base + vo::kSite2Rva, vo::kSite2Head, sizeof(vo::kSite2Head)) == 0 &&
              std::memcmp(img.base + vo::kSite2CallBlockRva, vo::kSite2Call, sizeof(vo::kSite2Call)) == 0,
          "C5 reset restores Site 1 entry, Site 1 call, and Site 2 call bytes verbatim");
}

static void caseWiring(const std::string& root) {
    const std::string device = slurp(root + "\\src\\d3d11\\device_hook.cpp");
    const std::string hook = slurp(root + "\\src\\d3d11\\vr_occlusion_eye_hook.cpp");
    const std::string build = slurp(root + "\\build.bat");
    const std::string ini = slurp(root + "\\edup.ini");
    check(occurrences(device, "vrOcclusionEyeInstall(!runtimeScopeIncludesVr());") == 1,
          "C6 device_hook.cpp installs vrOcclusionEye once with VR-scope gate");
    check(occurrences(device, "vrOcclusionEyePoll(stampMs());") == 1,
          "C6 device_hook.cpp polls vrOcclusionEye once a second");
    check(has(hook, "getString(\"fix.vr_right_eye_occlusion\", \"on\")") &&
              has(ini, "vr_right_eye_occlusion = on") &&
              has(ini, "# ui: Right-eye occlusion culling | choices on, off | recommended on | live | menu"),
          "C6 fix.vr_right_eye_occlusion defaults on in VR with live off switch in edup.ini and F8 Fixes menu");
    check(has(build, "\"src\\d3d11\\vr_occlusion_eye_hook.cpp\"") && occurrences(build, ":rig_vr_occlusion_eye_test") == 1,
          "C6 build.bat compiles the hook into d3d11.dll and registers this rig");
}
#endif

int main(int argc, char** argv) {
    bool dryRun = false;
    std::string root;
    for (int i = 1; i < argc; ++i) {
        if (std::strcmp(argv[i], "--dry-run") == 0) dryRun = true;
        else if (std::strcmp(argv[i], "--self-test") == 0) {
            if (i + 1 < argc && argv[i + 1][0] != '-') root = argv[++i];
        }
    }
    if (dryRun) {
        std::printf("vr_occlusion_eye_test: dry-run (no module patched, no file)\n");
        return 0;
    }
    caseSelectionAndTagging();
    caseSlotAndProjection();
    caseLocate();
    caseStubEncoders();
#ifdef EDVR_VR_OCCLUSION_EYE_TEST
    caseLiveHooksAndStubs();
    if (!root.empty()) caseWiring(root);
#endif
    std::printf("vr_occlusion_eye_test: %d checks, %d failures\n", g_checks, g_failures);
    return g_failures ? 1 : 0;
}
