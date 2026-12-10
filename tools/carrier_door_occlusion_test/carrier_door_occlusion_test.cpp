// Fleet Carrier bulkhead doorway occlusion-culling exemption test rig
// (src/d3d11/carrier_door_occlusion_core.h and carrier_door_occlusion_hook.cpp; issue #343).
//
//   C1  doorway name matching: all surveyed Fleet Carrier bulkhead and service doorway names match; non-doorway carrier,
//       station, UI, and prop names do not
//   C2  activation gate: active only on foot aboard a Fleet Carrier during live gameplay (by journal kind or Status.json
//       carrier signature); off in ships, menus, orbital stations, and surface ports
//   C3  occlusion decision: exempted doorway records force visibility (1) and flag preventedCull when native returns 0 on
//       perspective main-view slots (0 and 1); shadow slots (>= 2), invalid slots, and non-doorway scopes pass through
//   C4  locate() on synthetic PE32+ images: build 337337 identity + both prologues + all 3 call sites pass; wrong build
//       stamp/size, mutated prologue, or mutated call site refuses cleanly
//   C5  (Windows/EDVR_CARRIER_DOOR_OCCLUSION_TEST) production hook with real CodeHook on a synthetic module: relays pass
//       straight through when idle, exempt doorway records when active in Eval and BucketBuild scopes, count and log
//       prevented culls once per unique (name, site, test, slot), and leave shadows and non-doorway records untouched
//   C6  (Windows/EDVR_CARRIER_DOOR_OCCLUSION_TEST) source wiring checks in device_hook.cpp, kinematic_eval_hook.cpp,
//       build.bat, and edup.ini (no toggle key)
//
//   carrier_door_occlusion_test --self-test [<repo root>] | --dry-run

#include "../../src/d3d11/carrier_door_occlusion_core.h"

#ifdef EDVR_CARRIER_DOOR_OCCLUSION_TEST
#include "../../src/d3d11/carrier_door_occlusion_hook.h"
#include <windows.h>
#endif

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

namespace cd = edvr::carrier_door;
namespace js = edvr::journal_station;

#ifdef EDVR_CARRIER_DOOR_OCCLUSION_TEST
namespace edvr {
void breadcrumb(const char*) {}
}
#endif

static unsigned g_checks = 0;
static void check(bool ok, const char* what) {
    ++g_checks;
    if (!ok) {
        std::printf("FAIL: %s\n", what);
        std::exit(1);
    }
}

static void caseNames() {
    const char* shouldMatch[] = {
        "PS_Doorway_Wide_01",
        "PS_Doorway_Wide_Door_Left0",
        "PS_Doorway_Wide_Door_Right0",
        "Narrow_Door_Left",
        "Narrow_Door_Right",
        "Narrow_Door_Left_Tech",
        "SA_Carrier_DoorFrame",
        "SA_Carrier_DoorA0",
        "SA_Carrier_DoorB0",
        "SA_Carrier_DoorC0",
        "SA_Carrier_DoorD0",
        "SA_Carrier_DoorE0",
    };
    for (const char* name : shouldMatch) {
        check(cd::isExemptDoorwayName(name), name);
    }

    const char* shouldNotMatch[] = {
        nullptr,
        "",
        "SA_Carrier_01",
        "SA_Carrier_01_Bar",
        "SA_Carrier_01_Bridge",
        "SA_Carrier_01_BlankingPlate",
        "PS_FUI_STAT_BigScreen_Carrier_01",
        "PS_Doorway_Narrow_01",
        "narrow_door_left",
        "Standard_SocialArea",
        "PROP_Chair_01",
        "TurboLift_01",
        "Arm_Base0",
    };
    for (const char* name : shouldNotMatch) {
        check(!cd::isExemptDoorwayName(name), name ? name : "(null)");
    }

    // ASCII and UTF-16LE node name decoding (matching optimized_station_core.h::textName).
    char decoded[48] = {};
    const char* asciiDoor = "PS_Doorway_Wide_01";
    check(cd::decodeExemptDoorwayName(reinterpret_cast<const uint8_t*>(asciiDoor), 48, decoded, sizeof(decoded)) &&
              std::strcmp(decoded, asciiDoor) == 0,
          "C1 decodeExemptDoorwayName matches ASCII doorway name");
    uint8_t wideDoor[40] = {};
    const char* wideSrc = "Narrow_Door_Right";
    for (size_t i = 0; wideSrc[i] != '\0'; ++i) {
        wideDoor[i * 2] = static_cast<uint8_t>(wideSrc[i]);
        wideDoor[i * 2 + 1] = 0u;
    }
    check(cd::decodeExemptDoorwayName(wideDoor, sizeof(wideDoor), decoded, sizeof(decoded)) &&
              std::strcmp(decoded, wideSrc) == 0,
          "C1 decodeExemptDoorwayName matches UTF-16LE doorway name");
    const uint8_t badWide[8] = {'P', 0u, 'S', 0x01u, '_', 0u, 0u, 0u};
    check(!cd::decodeExemptDoorwayName(badWide, sizeof(badWide), decoded, sizeof(decoded)),
          "C1 decodeExemptDoorwayName rejects non-ASCII UTF-16 code units");
}

static void caseActivation() {
    constexpr uint32_t kOnFoot = edvr::concourse::kFlags2OnFoot;
    constexpr uint32_t kCarrierFlags = 0x00000005u;          // Docked
    constexpr uint32_t kCarrierFlags2 = 0x00014001u;         // OnFoot + SocialSpace + Breathable, neither station(bit3) nor planet(bit4)
    constexpr uint32_t kCarrierHangarFlags2 = 0x00016001u;   // OnFoot + Hangar + SocialSpace
    constexpr uint32_t kOrbitalFlags2 = 0x00014009u;         // bit 3 (OnFootInStation)
    constexpr uint32_t kPlanetFlags2 = 0x00014011u;          // bit 4 (OnFootOnPlanet)

    // Active on foot at a Fleet Carrier (journal kind known, or Status.json carrier fallback on cold load).
    check(cd::shouldActivate(true, js::Kind::kFleetCarrier, 0u, kOnFoot), "C2 known FleetCarrier + on foot activates");
    check(cd::shouldActivate(true, js::Kind::kUnknown, kCarrierFlags, kCarrierFlags2), "C2 unknown kind + Status carrier concourse activates");
    check(cd::shouldActivate(true, js::Kind::kUnknown, kCarrierFlags, kCarrierHangarFlags2), "C2 unknown kind + Status carrier hangar activates");

    // Inactive in menus, ships, orbital stations, and planets.
    check(!cd::shouldActivate(false, js::Kind::kFleetCarrier, kCarrierFlags, kCarrierFlags2), "C2 main menu (no gameplay) stays idle");
    check(!cd::shouldActivate(true, js::Kind::kFleetCarrier, kCarrierFlags, 0u), "C2 seated in ship on carrier stays idle");
    check(!cd::shouldActivate(true, js::Kind::kOrbis, kCarrierFlags, kOrbitalFlags2), "C2 Orbis concourse stays idle");
    check(!cd::shouldActivate(true, js::Kind::kCoriolis, kCarrierFlags, kOrbitalFlags2), "C2 Coriolis concourse stays idle");
    check(!cd::shouldActivate(true, js::Kind::kUnknown, kCarrierFlags, kOrbitalFlags2), "C2 unknown orbital station stays idle");
    check(!cd::shouldActivate(true, js::Kind::kUnknown, kCarrierFlags, kPlanetFlags2), "C2 unknown planetary port stays idle");
}

static void caseDecision() {
    // Exempt doorway record occluded on main views (slot 0 = left/flat, slot 1 = right VR) must be saved.
    for (uint32_t slot : {0u, 1u}) {
        const cd::Decision saved = cd::decide(true, slot, 0u);
        check(saved.resultVisible == 1u && saved.preventedCull, "C3 doorway occluded on main view is kept visible and counted");
        const cd::Decision alreadyVis = cd::decide(true, slot, 1u);
        check(alreadyVis.resultVisible == 1u && !alreadyVis.preventedCull, "C3 doorway already visible stays visible and is not counted as prevented");
    }

    // Shadow cascades (>= 2) and invalid slot (-1) pass through untouched.
    for (uint32_t slot : {2u, 3u, 9u, 0xFFFFFFFFu}) {
        const cd::Decision shadOcc = cd::decide(true, slot, 0u);
        check(shadOcc.resultVisible == 0u && !shadOcc.preventedCull, "C3 shadow/invalid slot occluded result passes through");
        const cd::Decision shadVis = cd::decide(true, slot, 1u);
        check(shadVis.resultVisible == 1u && !shadVis.preventedCull, "C3 shadow/invalid slot visible result passes through");
    }

    // Non-doorway scope passes through untouched on every slot.
    for (uint32_t slot : {0u, 1u, 2u}) {
        const cd::Decision nonDoorOcc = cd::decide(false, slot, 0u);
        check(nonDoorOcc.resultVisible == 0u && !nonDoorOcc.preventedCull, "C3 non-doorway occluded passes through");
        const cd::Decision nonDoorVis = cd::decide(false, slot, 1u);
        check(nonDoorVis.resultVisible == 1u && !nonDoorVis.preventedCull, "C3 non-doorway visible passes through");
    }
}

struct SyntheticPe {
    std::vector<uint8_t> buf;
    SyntheticPe() {
        // Need enough space to cover kEvalTestBoxCallRva + 5 (around 0x439CB02 -> ~71 MiB? No: use compact image only when testing failure,
        // or allocate exact kExpectedImageSize = 104,906,752 bytes lazily on virtual memory / vector).
        buf.assign(cd::kExpectedImageSize, 0u);
        const uint32_t peOff = 0x100u;
        std::memcpy(buf.data() + 0x3C, &peOff, 4);
        std::memcpy(buf.data() + peOff, "PE\0\0", 4);
        const uint16_t magic = 0x20Bu;
        std::memcpy(buf.data() + peOff + 24, &magic, 2);
        setStamp(cd::kExpectedTimestamp);
        setImageSize(cd::kExpectedImageSize);
        std::memcpy(buf.data() + cd::kTestBoxRva, cd::kTestBoxHead, cd::kTestBoxHeadBytes);
        std::memcpy(buf.data() + cd::kTestSphereRva, cd::kTestSphereHead, cd::kTestSphereHeadBytes);
        std::memcpy(buf.data() + cd::kEvalTestSphereCallRva, cd::kEvalTestSphereCall, 5);
        std::memcpy(buf.data() + cd::kEvalTestBoxCallRva, cd::kEvalTestBoxCall, 5);
        std::memcpy(buf.data() + cd::kBucketTestSphereCallRva, cd::kBucketTestSphereCall, 5);
    }
    void setStamp(uint32_t ts) { std::memcpy(buf.data() + 0x100u + 8u, &ts, 4); }
    void setImageSize(uint32_t sz) { std::memcpy(buf.data() + 0x100u + 0x50u, &sz, 4); }
};

static void caseLocate() {
    SyntheticPe pe;
    cd::Located loc;
    check(cd::locate(pe.buf.data(), pe.buf.size(), &loc) && loc.testBoxRva == cd::kTestBoxRva && loc.testSphereRva == cd::kTestSphereRva,
          "C4 valid build 337337 image locates TestBox and TestSphere");

    // Wrong timestamp refuses cleanly.
    pe.setStamp(cd::kExpectedTimestamp + 1u);
    check(!cd::locate(pe.buf.data(), pe.buf.size(), &loc) && std::strstr(loc.why, "337337") != nullptr,
          "C4 wrong PE timestamp stands down");
    pe.setStamp(cd::kExpectedTimestamp);

    // Wrong SizeOfImage refuses cleanly.
    pe.setImageSize(cd::kExpectedImageSize - 4096u);
    check(!cd::locate(pe.buf.data(), pe.buf.size(), &loc), "C4 wrong image size stands down");
    pe.setImageSize(cd::kExpectedImageSize);

    // Mutated TestBox prologue refuses cleanly.
    pe.buf[cd::kTestBoxRva] ^= 0xFFu;
    check(!cd::locate(pe.buf.data(), pe.buf.size(), &loc) && std::strstr(loc.why, "TestBox") != nullptr,
          "C4 mutated TestBox prologue stands down");
    pe.buf[cd::kTestBoxRva] ^= 0xFFu;

    // Mutated TestSphere prologue refuses cleanly.
    pe.buf[cd::kTestSphereRva] ^= 0xFFu;
    check(!cd::locate(pe.buf.data(), pe.buf.size(), &loc) && std::strstr(loc.why, "TestSphere") != nullptr,
          "C4 mutated TestSphere prologue stands down");
    pe.buf[cd::kTestSphereRva] ^= 0xFFu;

    // Mutated call sites refuse cleanly.
    for (uint32_t callRva : {cd::kEvalTestSphereCallRva, cd::kEvalTestBoxCallRva, cd::kBucketTestSphereCallRva}) {
        pe.buf[callRva + 1] ^= 0x01u;
        check(!cd::locate(pe.buf.data(), pe.buf.size(), &loc) && std::strstr(loc.why, "call-site") != nullptr,
              "C4 mutated call site stands down");
        pe.buf[callRva + 1] ^= 0x01u;
    }

    // Check log formatting helpers produce non-empty readable lines.
    char line[360];
    check(cd::formatLive(line, sizeof(line), cd::kTestBoxRva, cd::kTestSphereRva, "verified") > 0 && std::strstr(line, "0x28D2150") != nullptr,
          "C4 formatLive includes TestBox RVA");
    check(cd::formatPrevented(line, sizeof(line), "PS_Doorway_Wide_01", cd::Site::Eval, cd::TestKind::Box, 0u) > 0 &&
              std::strstr(line, "PS_Doorway_Wide_01") != nullptr && std::strstr(line, "eval/TestBox") != nullptr,
          "C4 formatPrevented includes record name and site/test");
    check(cd::hashRecordEvent("PS_Doorway_Wide_01", cd::Site::Eval, cd::TestKind::Box, 0u) !=
              cd::hashRecordEvent("PS_Doorway_Wide_01", cd::Site::Eval, cd::TestKind::Sphere, 0u),
          "C4 hashRecordEvent distinguishes Box vs Sphere");
}

#ifdef EDVR_CARRIER_DOOR_OCCLUSION_TEST
static std::string slurp(const std::string& path) {
    std::ifstream f(path, std::ios::binary);
    std::ostringstream ss;
    ss << f.rdbuf();
    return ss.str();
}

static size_t occurrences(const std::string& text, const char* needle) {
    size_t n = 0, pos = 0;
    const size_t len = std::strlen(needle);
    while ((pos = text.find(needle, pos)) != std::string::npos) {
        ++n;
        pos += len;
    }
    return n;
}

static bool has(const std::string& text, const char* needle) { return text.find(needle) != std::string::npos; }

// Build a synthetic executable module backed by VirtualAlloc so CodeHook can really patch
// TestBox and TestSphere inside it and execute them!
// Synthetic TestBox (0x28D2150): matches the 24-byte prologue prefix up to stolen bytes, returns
// *(const uint8_t*)r8 (so the caller controls whether native MOC says 0=occluded or 1=visible!).
// Wait: locate() checks all 24 bytes of kTestBoxHead and kTestSphereHead! So we place the
// exact 24 bytes... wait: kTestBoxHead ends with `48 81` (sub rsp, imm32), and kTestSphereHead
// ends with `E8 D5 ...` (call TestAABB). To make both executable AND pass locate()'s 24-byte
// check, we emit a valid instruction completion right after the 24 verified bytes!
//   TestBox:
//     [0..21]: mov rax,rsp; mov [rax+18h],rbx; mov [rax+20h],rsi; push rbp; push rdi; push r14; lea rbp,[rax-118h]
//     [22..28]: 48 81 EC 00 02 00 00  (sub rsp, 0x200) -> starts with 48 81!
//     body: movzx eax, byte ptr [r8]  (41 0F B6 00)
//     epilogue: add rsp, 0x200; pop r14; pop rdi; pop rbp; mov rbx,[rsp+18h]; mov rsi,[rsp+20h]; ret
//   TestSphere:
//     [0..21]: sub rsp,38h; movups xmm0,[r9]; lea r9,[rsp+20h]; shufps xmm0,xmm0,0; movaps [rsp+20h],xmm0
//     [22..26]: E8 D5 FC FF FF  -> calls (0x28D2BB0 + 27 + (-811)) = 0x28D28A0!
//     [27..31]: add rsp, 38h; ret
//     And at 0x28D28A0 (synthetic TestAABB): movzx eax, byte ptr [r8]; ret!
struct SyntheticExecImage {
    uint8_t* base = nullptr;
    SyntheticExecImage() {
        base = static_cast<uint8_t*>(VirtualAlloc(nullptr, cd::kExpectedImageSize, MEM_RESERVE, PAGE_NOACCESS));
        check(base != nullptr, "C5 VirtualAlloc reserve 100 MB synthetic module");
        auto commit = [&](uint32_t rva, size_t len, DWORD prot) {
            const uintptr_t p0 = (reinterpret_cast<uintptr_t>(base) + rva) & ~uintptr_t(0xFFFu);
            const uintptr_t p1 = (reinterpret_cast<uintptr_t>(base) + rva + len + 0xFFFu) & ~uintptr_t(0xFFFu);
            check(VirtualAlloc(reinterpret_cast<void*>(p0), p1 - p0, MEM_COMMIT, prot) != nullptr, "C5 VirtualAlloc commit page");
        };
        commit(0, 0x1000, PAGE_READWRITE);
        commit(0x28D2000u, 0x2000u, PAGE_EXECUTE_READWRITE);
        commit(0x4341000u, 0x1000u, PAGE_READWRITE);
        commit(0x439C000u, 0x2000u, PAGE_READWRITE);

        // PE32+ header
        const uint32_t peOff = 0x100u;
        std::memcpy(base + 0x3C, &peOff, 4);
        std::memcpy(base + peOff, "PE\0\0", 4);
        const uint16_t magic = 0x20Bu;
        std::memcpy(base + peOff + 24, &magic, 2);
        std::memcpy(base + peOff + 8, &cd::kExpectedTimestamp, 4);
        std::memcpy(base + peOff + 0x50, &cd::kExpectedImageSize, 4);

        // Synthetic TestBox at kTestBoxRva
        {
            uint8_t* p = base + cd::kTestBoxRva;
            std::memcpy(p, cd::kTestBoxHead, cd::kTestBoxHeadBytes);
            const uint8_t tail[] = {
                0xEC, 0x00, 0x02, 0x00, 0x00,             // (48 81) EC 00 02 00 00 -> sub rsp, 0x200
                0x41, 0x0F, 0xB6, 0x00,                   // movzx eax, byte ptr [r8]
                0x48, 0x81, 0xC4, 0x00, 0x02, 0x00, 0x00, // add rsp, 0x200
                0x41, 0x5E, 0x5F, 0x5D,                   // pop r14; pop rdi; pop rbp
                0x48, 0x8B, 0x5C, 0x24, 0x18,             // mov rbx, [rsp+18h]
                0x48, 0x8B, 0x74, 0x24, 0x20,             // mov rsi, [rsp+20h]
                0xC3,                                     // ret
            };
            std::memcpy(p + cd::kTestBoxHeadBytes, tail, sizeof(tail));
        }
        // Synthetic TestSphere at kTestSphereRva + synthetic TestAABB at 0x28D28A0
        {
            uint8_t* p = base + cd::kTestSphereRva;
            std::memcpy(p, cd::kTestSphereHead, cd::kTestSphereHeadBytes);
            const uint8_t tail[] = {
                0xFC, 0xFF, 0xFF,                         // (E8 D5) FC FF FF -> call 0x28D28A0
                0x48, 0x83, 0xC4, 0x38,                   // add rsp, 0x38
                0xC3,                                     // ret
            };
            std::memcpy(p + cd::kTestSphereHeadBytes, tail, sizeof(tail));

            uint8_t* aabb = base + 0x28D28A0u;
            const uint8_t aabbCode[] = {0x41, 0x0F, 0xB6, 0x00, 0xC3};   // movzx eax, byte ptr [r8]; ret
            std::memcpy(aabb, aabbCode, sizeof(aabbCode));
        }
        // Verified call-site bytes
        std::memcpy(base + cd::kEvalTestSphereCallRva, cd::kEvalTestSphereCall, 5);
        std::memcpy(base + cd::kEvalTestBoxCallRva, cd::kEvalTestBoxCall, 5);
        std::memcpy(base + cd::kBucketTestSphereCallRva, cd::kBucketTestSphereCall, 5);
        FlushInstructionCache(GetCurrentProcess(), base + 0x28D2000u, 0x2000u);
    }
    ~SyntheticExecImage() {
        if (base) VirtualFree(base, 0, MEM_RELEASE);
    }
};

static void caseLiveHook() {
    using OccTestFn = uint8_t (__fastcall*)(uintptr_t, uint32_t, const void*, const void*);
    SyntheticExecImage img;
    edvr::carrierDoorOcclusionTestReset();
    edvr::carrierDoorOcclusionTestSetImage(img.base);
    edvr::carrierDoorOcclusionInstall();
    check(edvr::carrierDoorOcclusionTestState().installed, "C5 production hook installs cleanly on build 337337 image");
    check(edvr::carrierDoorOcclusionTestLineCount() == 1, "C5 install logs one live line");

    const auto callBox = reinterpret_cast<OccTestFn>(img.base + cd::kTestBoxRva);
    const auto callSphere = reinterpret_cast<OccTestFn>(img.base + cd::kTestSphereRva);

    // Fake scene record + node + eval descriptor + bucketBuild nibbles pointer.
    struct FakeNode { const char* name; };
    struct FakeRecord {
        uint8_t pad0[0x18];
        FakeNode* node;
        uint8_t pad1[0x210 - 0x20];
        uint8_t nibbles[0x40];
    };
    struct FakeEvalDesc {
        uint8_t pad0[0x10];
        FakeRecord* rec;
    };

    FakeNode doorNode{"PS_Doorway_Wide_01"};
    FakeNode leafNode{"Narrow_Door_Left"};
    FakeNode roomNode{"SA_Carrier_01_Bar"};
    FakeRecord doorRec{}; doorRec.node = &doorNode;
    FakeRecord leafRec{}; leafRec.node = &leafNode;
    FakeRecord roomRec{}; roomRec.node = &roomNode;
    FakeEvalDesc doorDesc{}; doorDesc.rec = &doorRec;
    FakeEvalDesc roomDesc{}; roomDesc.rec = &roomRec;

    alignas(16) uint8_t nativeOccluded[16] = {0};
    alignas(16) uint8_t nativeVisible[16] = {1};
    alignas(16) float radius[4] = {1.5f, 1.5f, 1.5f, 1.5f};

    // While IDLE (not on foot at a carrier), relay gate is 0: native 0 passes straight through.
    check(callBox(0, 0, nativeOccluded, radius) == 0u, "C5 idle: TestBox returns native 0");
    check(callSphere(0, 0, nativeOccluded, radius) == 0u, "C5 idle: TestSphere returns native 0");

    // Activate (simulating on foot aboard a Fleet Carrier).
    edvr::carrierDoorOcclusionTestSetActive(true);
    check(edvr::carrierDoorOcclusionTestState().active, "C5 active state toggled on");

    // 1. Eval scope on PS_Doorway_Wide_01: TestBox and TestSphere occluded -> kept visible (1), prevented counted.
    {
        const bool entered = edvr::carrierDoorOcclusionTestEnterScope(reinterpret_cast<uintptr_t>(&doorDesc), static_cast<uint8_t>(cd::Site::Eval));
        check(entered, "C5 eval scope matches PS_Doorway_Wide_01");
        check(callBox(0, 0, nativeOccluded, radius) == 1u, "C5 eval/TestBox slot 0 saves PS_Doorway_Wide_01");
        check(callBox(0, 1, nativeOccluded, radius) == 1u, "C5 eval/TestBox slot 1 (right eye) saves PS_Doorway_Wide_01");
        check(callBox(0, 2, nativeOccluded, radius) == 0u, "C5 eval/TestBox slot 2 (shadow) passes through native 0");
        check(callSphere(0, 0, nativeOccluded, radius) == 1u, "C5 eval/TestSphere slot 0 saves PS_Doorway_Wide_01");
        check(callSphere(0, 0, nativeVisible, radius) == 1u, "C5 eval/TestSphere already visible stays 1");
        edvr::carrierDoorOcclusionTestLeaveScope();
    }

    // 2. BucketBuild scope on Narrow_Door_Left (nibbles = rec + 0x210): TestSphere occluded -> kept visible (1).
    {
        const uintptr_t nibbles = reinterpret_cast<uintptr_t>(&leafRec.nibbles[0]);
        const bool entered = edvr::carrierDoorOcclusionTestEnterScope(nibbles, static_cast<uint8_t>(cd::Site::BucketBuild));
        check(entered, "C5 bucketBuild scope matches Narrow_Door_Left via nibbles - 0x210");
        check(callSphere(0, 0, nativeOccluded, radius) == 1u, "C5 bucketBuild/TestSphere slot 0 saves Narrow_Door_Left");
        edvr::carrierDoorOcclusionTestLeaveScope();
    }

    // 3. Non-doorway record (SA_Carrier_01_Bar): never enters scope, native 0 passes through untouched.
    {
        const bool entered = edvr::carrierDoorOcclusionTestEnterScope(reinterpret_cast<uintptr_t>(&roomDesc), static_cast<uint8_t>(cd::Site::Eval));
        check(!entered, "C5 non-doorway SA_Carrier_01_Bar does not enter scope");
        check(callBox(0, 0, nativeOccluded, radius) == 0u, "C5 non-doorway TestBox passes through native 0");
        check(callSphere(0, 0, nativeOccluded, radius) == 0u, "C5 non-doorway TestSphere passes through native 0");
    }

    // Check counters: 4 prevented culls (eval/Box slot 0, eval/Box slot 1, eval/Sphere slot 0, bucketBuild/Sphere slot 0),
    // 5 checked (the 4 prevented + 1 already visible on slot 0).
    const auto st = edvr::carrierDoorOcclusionTestState();
    check(st.prevented == 4u && st.checked == 5u && st.preventedEval == 3u && st.preventedBucket == 1u &&
              st.preventedBox == 2u && st.preventedSphere == 2u,
          "C5 telemetry counts prevented culls by site and test kind");

    // Deactivate -> relay gate returns to 0 -> native 0 passes through again.
    edvr::carrierDoorOcclusionTestSetActive(false);
    check(callBox(0, 0, nativeOccluded, radius) == 0u, "C5 deactivated: TestBox passes through native 0 again");

    edvr::carrierDoorOcclusionTestReset();
}

static void caseWiring(const std::string& root) {
    const std::string device = slurp(root + "\\src\\d3d11\\device_hook.cpp");
    const std::string kine = slurp(root + "\\src\\d3d11\\kinematic_eval_hook.cpp");
    const std::string hook = slurp(root + "\\src\\d3d11\\carrier_door_occlusion_hook.cpp");
    const std::string build = slurp(root + "\\build.bat");
    const std::string ini = slurp(root + "\\edup.ini");
    check(occurrences(device, "carrierDoorOcclusionInstall();") == 1, "C6 device_hook.cpp installs carrierDoorOcclusion once");
    check(occurrences(device, "carrierDoorOcclusionPoll(stampMs());") == 1, "C6 device_hook.cpp polls carrierDoorOcclusion once a second");
    check(has(kine, "kinematicEvalCarrierDoorAttach") && has(kine, "kinematicEvalSetCarrierDoorScope"),
          "C6 kinematic_eval_hook.cpp exposes carrier door scope attach/detach");
    check(!has(hook, "Config::") && !has(hook, "getBool(") && !has(ini, "carrier_door_occlusion"),
          "C6 no toggle key: fix is always on when on foot at a Fleet Carrier");
    check(has(build, "\"src\\d3d11\\carrier_door_occlusion_hook.cpp\"") && occurrences(build, ":rig_carrier_door_occlusion_test") == 1,
          "C6 build.bat compiles the hook into d3d11.dll and registers this rig");
}
#endif

int main(int argc, char** argv) {
    if (argc >= 2 && std::strcmp(argv[1], "--dry-run") == 0) {
        std::puts("carrier_door_occlusion_test: dry-run (no module patched, no file)");
        return 0;
    }
    caseNames();
    caseActivation();
    caseDecision();
    caseLocate();
#ifdef EDVR_CARRIER_DOOR_OCCLUSION_TEST
    caseLiveHook();
    if (argc >= 3 && std::strcmp(argv[1], "--self-test") == 0) {
        caseWiring(argv[2]);
    }
#endif
    std::printf("carrier_door_occlusion_test: %u checks, 0 failures\n", g_checks);
    return 0;
}
