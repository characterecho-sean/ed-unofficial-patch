#pragma once
// Fleet Carrier corridor bulkhead doorway occlusion-culling exemption (issue #343; always on in VR and flat, no key).
// Pure: identity, byte pins, doorway matcher, activation rule, decision logic, and log formatters, with no Windows headers,
// so unit tests drive every case directly. carrier_door_occlusion_hook.cpp is the glue that patches TestBox and TestSphere
// and scopes doorway records from kinematic_eval_hook.cpp.
//
// WHAT IS READ (build 337337, EliteDangerous64.exe; PE timestamp 1796740253, SizeOfImage 105758720):
//   Elite's RenderOcclusionSystem (Intel MaskedOcclusionCulling, quarter-resolution software Hi-Z, active in both VR and
//   flat) tests every scene record in the scene-record evaluator (exe+0x439C820: TestSphere at exe+0x439CA0C -> exe+0x28D2BB0,
//   TestBox at exe+0x439CAFD -> exe+0x28D2150) and every kinematic rig in the draw-item builder (exe+0x4341C20: TestSphere at
//   exe+0x4341DD3 -> exe+0x28D2BB0). Both main views (left/flat = slot 0, right = slot 1) are perspective slots (< 2);
//   shadow cascades use slots >= 2.
//
//   Aboard a Fleet Carrier on foot, the corridor bulkhead doorways (elevator bay and bridge: PS_Doorway_Wide_01,
//   PS_Doorway_Wide_Door_Left0/Right0, Narrow_Door_Left/Right; central service entrances: SA_Carrier_DoorFrame,
//   SA_Carrier_DoorA0..E0; surveyed in docs/concourse-cull-2026-11-05.md) sit recessed inside the corridor bulkhead occluder.
//   At grazing angles or distance, quarter-resolution conservative occlusion classifies those doorway bounds as occluded and
//   drops the door frame and leaves even with fix.optimized_stations = off and fix.skip_rooms_behind_doors = off.
//
// THE RULE:
//   While on foot aboard a Fleet Carrier (journal_station::atCarrier + Status.json Flags2 on-foot bit + live gameplay, in
//   either VR or flat), doorway records matching the Fleet Carrier doorway prefix list are exempted from perspective main-view
//   occlusion culls (slot < 2) in TestBox and TestSphere. Shadow slots (>= 2), non-doorway records, and every non-carrier
//   context pass straight through unmodified. The native test still runs on exempted records so prevented culls are counted
//   and logged with exact record name, call site, test kind, and slot.

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>

#include "concourse_cull_core.h"
#include "journal_station.h"

namespace edvr {
namespace carrier_door {

// ---- identity: build 337337 -----------------------------------------------------------------------------------------------------
constexpr uint32_t kExpectedTimestamp = 1796740253u;
constexpr uint32_t kExpectedImageSize = 105758720u;

constexpr uint32_t kTestBoxRva = 0x28D2150u;
constexpr uint32_t kTestSphereRva = 0x28D2BB0u;
constexpr uint32_t kEvalTestSphereCallRva = 0x439CA0Cu;
constexpr uint32_t kEvalTestBoxCallRva = 0x439CAFDu;
constexpr uint32_t kBucketTestSphereCallRva = 0x4341DD3u;

// Record layout offsets read through SEH in carrier_door_occlusion_hook.cpp (shared with optimized_station.cpp / kinematic_eval_hook.cpp):
//   eval (0x439C820) param1: *(descriptor + 0x10) = scene record.
//   bucketBuild (0x4341C20) param4 (nibbles): record = nibbles - 0x210.
//   scene record: *(rec + 0x18) = node; *(node + 0) = NUL-terminated asset name string.
constexpr uintptr_t kEvalDescRecordOff = 0x10u;
constexpr uintptr_t kBucketNibblesOff = 0x210u;
constexpr uintptr_t kRecordNodeOff = 0x18u;

// Perspective main-view occlusion slots: 0 (left eye / flat), 1 (right eye in VR). Slots >= 2 are shadow cascades.
constexpr uint32_t kMainViewSlotCount = 2u;

// Verified prologues and call sites on build 337337.
// TestBox (0x28D2150): mov rax,rsp; mov [rax+18h],rbx; mov [rax+20h],rsi; push rbp; push rdi; push r14; lea rbp,[rax-118h]; sub ...
// CodeHook steals the first two instructions (7 bytes, zero RIP-relative).
constexpr size_t kTestBoxHeadBytes = 24;
constexpr uint8_t kTestBoxHead[kTestBoxHeadBytes] = {
    0x48, 0x8B, 0xC4, 0x48, 0x89, 0x58, 0x18, 0x48, 0x89, 0x70, 0x20, 0x55,
    0x57, 0x41, 0x56, 0x48, 0x8D, 0xA8, 0xE8, 0xFE, 0xFF, 0xFF, 0x48, 0x81,
};

// TestSphere (0x28D2BB0): sub rsp,38h; movups xmm0,[r9]; lea r9,[rsp+20h]; shufps xmm0,xmm0,0; movaps [rsp+20h],xmm0; call TestAABB
// CodeHook steals the first two instructions (8 bytes, zero RIP-relative).
constexpr size_t kTestSphereHeadBytes = 24;
constexpr uint8_t kTestSphereHead[kTestSphereHeadBytes] = {
    0x48, 0x83, 0xEC, 0x38, 0x41, 0x0F, 0x10, 0x01, 0x4C, 0x8D, 0x4C, 0x24,
    0x20, 0x0F, 0xC6, 0xC0, 0x00, 0x0F, 0x29, 0x44, 0x24, 0x20, 0xE8, 0xD5,
};

constexpr uint8_t kEvalTestSphereCall[5] = {0xE8, 0x9F, 0x61, 0x53, 0xFE};
constexpr uint8_t kEvalTestBoxCall[5] = {0xE8, 0x4E, 0x56, 0x53, 0xFE};
constexpr uint8_t kBucketTestSphereCall[5] = {0xE8, 0xD8, 0x0D, 0x59, 0xFE};

inline uint16_t load16(const uint8_t* p) noexcept { uint16_t v; std::memcpy(&v, p, 2); return v; }
inline uint32_t load32(const uint8_t* p) noexcept { uint32_t v; std::memcpy(&v, p, 4); return v; }
inline int32_t load32s(const uint8_t* p) noexcept { int32_t v; std::memcpy(&v, p, 4); return v; }

struct Image {
    const uint8_t* base = nullptr;
    size_t size = 0;
    bool has(uint64_t rva, size_t n) const noexcept { return base && rva <= size && n <= size - rva; }
    const uint8_t* at(uint64_t rva) const noexcept { return base + rva; }
};

inline bool callMatches(const Image& img, uint32_t callRva, const uint8_t expected[5], uint32_t expectedTargetRva) noexcept {
    if (!img.has(callRva, 5)) return false;
    const uint8_t* p = img.at(callRva);
    if (std::memcmp(p, expected, 5) != 0) return false;
    const int64_t target = int64_t(callRva) + 5 + int64_t(load32s(p + 1));
    return target == int64_t(expectedTargetRva);
}

struct Located {
    uint32_t testBoxRva = 0;
    uint32_t testSphereRva = 0;
    uint32_t stamp = 0;
    uint32_t sizeOfImage = 0;
    char how[320] = {};
    char why[320] = {};
};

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
    if (!img.has(kTestBoxRva, kTestBoxHeadBytes) || std::memcmp(img.at(kTestBoxRva), kTestBoxHead, kTestBoxHeadBytes) != 0) {
        std::snprintf(out->why, sizeof(out->why), "prologue mismatch at TestBox exe+0x%X", kTestBoxRva);
        return false;
    }
    if (!img.has(kTestSphereRva, kTestSphereHeadBytes) || std::memcmp(img.at(kTestSphereRva), kTestSphereHead, kTestSphereHeadBytes) != 0) {
        std::snprintf(out->why, sizeof(out->why), "prologue mismatch at TestSphere exe+0x%X", kTestSphereRva);
        return false;
    }
    if (!callMatches(img, kEvalTestSphereCallRva, kEvalTestSphereCall, kTestSphereRva)) {
        std::snprintf(out->why, sizeof(out->why), "call-site mismatch at eval->TestSphere exe+0x%X", kEvalTestSphereCallRva);
        return false;
    }
    if (!callMatches(img, kEvalTestBoxCallRva, kEvalTestBoxCall, kTestBoxRva)) {
        std::snprintf(out->why, sizeof(out->why), "call-site mismatch at eval->TestBox exe+0x%X", kEvalTestBoxCallRva);
        return false;
    }
    if (!callMatches(img, kBucketTestSphereCallRva, kBucketTestSphereCall, kTestSphereRva)) {
        std::snprintf(out->why, sizeof(out->why), "call-site mismatch at bucketBuild->TestSphere exe+0x%X", kBucketTestSphereCallRva);
        return false;
    }
    out->testBoxRva = kTestBoxRva;
    out->testSphereRva = kTestSphereRva;
    std::snprintf(out->how, sizeof(out->how),
                  "build 337337 (PE stamp %u, image size %u); TestBox/TestSphere prologues and all 3 call sites verified",
                  out->stamp, out->sizeOfImage);
    return true;
}

// ---- Fleet Carrier doorway name matcher -----------------------------------------------------------------------------------------
// Surveyed Fleet Carrier corridor bulkhead and service doorway assets (docs/concourse-cull-2026-11-05.md):
//   Corridor bulkheads (elevator bay and bridge): PS_Doorway_Wide_01, PS_Doorway_Wide_Door_Left0/Right0, Narrow_Door_Left/Right
//   Central service entrances: SA_Carrier_DoorFrame, SA_Carrier_DoorA0..E0
constexpr const char* kExemptPrefixes[] = {
    "PS_Doorway_Wide",
    "Narrow_Door_",
    "SA_Carrier_Door",
};

inline bool fastDoorwayLeadChar(char c) noexcept { return c == 'P' || c == 'N' || c == 'S'; }

inline bool isExemptDoorwayName(const char* name) noexcept {
    if (!name || !fastDoorwayLeadChar(name[0])) return false;
    for (const char* prefix : kExemptPrefixes) {
        const size_t n = std::strlen(prefix);
        if (std::strncmp(name, prefix, n) == 0) return true;
    }
    return false;
}

// Decodes a NUL-terminated ASCII or UTF-16LE (ASCII code units) node name from game memory (matching
// optimized_station_core.h's textName convention) without reading past the terminator. Returns true iff
// the decoded name matches an exempt Fleet Carrier doorway prefix.
inline bool decodeExemptDoorwayName(const uint8_t* src, size_t maxBytes, char* out, size_t outCap) noexcept {
    if (!src || !out || outCap < 2u || maxBytes < 2u) return false;
    const char c0 = static_cast<char>(src[0]);
    if (!fastDoorwayLeadChar(c0)) return false;
    const bool wide = (src[1] == 0u);
    const size_t step = wide ? 2u : 1u;
    size_t len = 0;
    for (size_t off = 0; off + step <= maxBytes && len + 1u < outCap; off += step) {
        const uint8_t lo = src[off];
        if (wide && src[off + 1u] != 0u) return false;
        if (lo == 0u) break;
        out[len++] = static_cast<char>(lo);
    }
    out[len] = '\0';
    return isExemptDoorwayName(out);
}

// ---- activation rule ------------------------------------------------------------------------------------------------------------
// Active only while live gameplay is running, on foot (Status.json Flags2 bit 0), aboard a Fleet Carrier (journal_station::atCarrier).
// Works identically in both VR and flat profiles, regardless of fix.optimized_stations or fix.skip_rooms_behind_doors.
inline bool shouldActivate(bool gameplay, journal_station::Kind stationKind, uint32_t statusFlags, uint32_t statusFlags2) noexcept {
    if (!gameplay) return false;
    if ((statusFlags2 & concourse::kFlags2OnFoot) == 0u) return false;
    return journal_station::atCarrier(stationKind, statusFlags, statusFlags2);
}

// ---- occlusion decision ---------------------------------------------------------------------------------------------------------
enum class Site : uint8_t { Eval = 0, BucketBuild = 1 };
enum class TestKind : uint8_t { Box = 0, Sphere = 1 };

inline const char* siteName(Site s) noexcept { return s == Site::Eval ? "eval" : "bucketBuild"; }
inline const char* testKindName(TestKind t) noexcept { return t == TestKind::Box ? "TestBox" : "TestSphere"; }

struct Decision {
    uint8_t resultVisible = 1;
    bool preventedCull = false;
};

// While an exempt Fleet Carrier doorway record is on this thread's stack, force visibility on perspective main views
// (slot 0 = left/flat, slot 1 = right VR) and report when native MOC would have culled it. Shadow slots (>= 2),
// invalid slots, and non-doorway records pass through untouched.
inline Decision decide(bool scopeActive, uint32_t slot, uint8_t nativeVisible) noexcept {
    if (!scopeActive || slot >= kMainViewSlotCount) {
        return Decision{nativeVisible, false};
    }
    return Decision{1u, nativeVisible == 0u};
}

// ---- telemetry & log formats ----------------------------------------------------------------------------------------------------
constexpr uint64_t kHeartbeatMs = 600000ull;   // 10 minutes while active (matches terrain_cull_cover)
constexpr size_t kUniqueReportCap = 8u;

inline uint64_t hashRecordEvent(const char* name, Site site, TestKind test, uint32_t slot) noexcept {
    uint64_t h = 14695981039346656037ull;
    if (name) {
        for (const char* p = name; *p; ++p) {
            h ^= static_cast<uint8_t>(*p);
            h *= 1099511628211ull;
        }
    }
    h ^= static_cast<uint64_t>(static_cast<uint8_t>(site) + 1u);
    h *= 1099511628211ull;
    h ^= static_cast<uint64_t>(static_cast<uint8_t>(test) + 1u);
    h *= 1099511628211ull;
    h ^= static_cast<uint64_t>(slot + 1u);
    h *= 1099511628211ull;
    return h ? h : 1ull;
}

inline int formatLive(char* out, size_t cap, uint32_t boxRva, uint32_t sphereRva, const char* how) noexcept {
    return std::snprintf(out, cap,
                         "carrier door occlusion: hooks installed at TestBox exe+0x%X and TestSphere exe+0x%X (%s); "
                         "idle until on foot aboard a Fleet Carrier",
                         boxRva, sphereRva, how ? how : "");
}

inline int formatInert(char* out, size_t cap, const char* why) noexcept {
    return std::snprintf(out, cap, "carrier door occlusion: stood down (%s)", why ? why : "");
}

inline int formatActiveChange(char* out, size_t cap, bool active, const char* reason) noexcept {
    return std::snprintf(out, cap, "carrier door occlusion: %s (%s)", active ? "active" : "idle", reason ? reason : "");
}

inline int formatPrevented(char* out, size_t cap, const char* name, Site site, TestKind test, uint32_t slot) noexcept {
    return std::snprintf(out, cap,
                         "carrier door occlusion: prevented cull of %s (%s/%s, slot %u)",
                         (name && *name) ? name : "?", siteName(site), testKindName(test), slot);
}

inline int formatHeartbeat(char* out, size_t cap, uint64_t prevented, uint64_t checked,
                           uint64_t preventedEval, uint64_t preventedBucket,
                           uint64_t preventedBox, uint64_t preventedSphere) noexcept {
    return std::snprintf(out, cap,
                         "carrier door occlusion: armed; prevented %llu of %llu doorway tests "
                         "(eval=%llu bucketBuild=%llu, TestBox=%llu TestSphere=%llu)",
                         static_cast<unsigned long long>(prevented),
                         static_cast<unsigned long long>(checked),
                         static_cast<unsigned long long>(preventedEval),
                         static_cast<unsigned long long>(preventedBucket),
                         static_cast<unsigned long long>(preventedBox),
                         static_cast<unsigned long long>(preventedSphere));
}

}  // namespace carrier_door
}  // namespace edvr
