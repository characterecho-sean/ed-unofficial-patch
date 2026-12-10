#include "carrier_door_occlusion_hook.h"
#include "carrier_door_occlusion_core.h"
#include "../common/code_hook.h"
#include "../common/log.h"
#ifndef EDVR_CARRIER_DOOR_OCCLUSION_TEST
#include "journal_watch.h"
#include "kinematic_eval_hook.h"
#endif

#include <windows.h>
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstring>
#ifdef EDVR_CARRIER_DOOR_OCCLUSION_TEST
#include <mutex>
#include <string>
#include <vector>
#endif

// Fleet Carrier corridor bulkhead doorway occlusion-culling exemption (carrier_door_occlusion_core.h explains the
// mechanism and build-337337 pins). This file places two CodeHooks through 44-byte relays on TestBox (exe+0x28D2150)
// and TestSphere (exe+0x28D2BB0), both sharing g_relayGate (0 outside Fleet Carriers on foot -> zero detour overhead).
// While on foot aboard a Fleet Carrier, kinematic_eval_hook scopes matching doorway records on each worker thread so
// main-view (slot < 2) occlusion tests return visible and count/log any prevented native culls.

namespace edvr {
namespace {

constexpr size_t kRelayBytes = 44;
constexpr size_t kOriginalLiteral = 36;
constexpr uintptr_t kMinValidPtr = 0x10000u;

uint8_t* allocateRelay(uintptr_t target) noexcept {
    SYSTEM_INFO info{};
    GetSystemInfo(&info);
    const uintptr_t granularity = info.dwAllocationGranularity ? info.dwAllocationGranularity : 0x10000u;
    const uintptr_t floor = reinterpret_cast<uintptr_t>(info.lpMinimumApplicationAddress);
    const uintptr_t ceiling = reinterpret_cast<uintptr_t>(info.lpMaximumApplicationAddress);
    const uintptr_t distance = uintptr_t(INT32_MAX) - 0x10000u;
    uintptr_t at = target > distance ? target - distance : floor;
    if (at < floor) at = floor;
    const uintptr_t limit = target > ceiling - distance ? ceiling : target + distance;
    while (at < limit) {
        MEMORY_BASIC_INFORMATION region{};
        if (!VirtualQuery(reinterpret_cast<void*>(at), &region, sizeof(region))) break;
        const uintptr_t start = reinterpret_cast<uintptr_t>(region.BaseAddress);
        if (region.RegionSize > UINTPTR_MAX - start) break;
        const uintptr_t end = start + region.RegionSize;
        if (region.State == MEM_FREE) {
            uintptr_t candidate = at > start ? at : start;
            if (candidate > UINTPTR_MAX - (granularity - 1u)) break;
            candidate = (candidate + granularity - 1u) & ~(granularity - 1u);
            if (candidate < limit && candidate < end && end - candidate >= 4096u) {
                auto* p = static_cast<uint8_t*>(VirtualAlloc(reinterpret_cast<void*>(candidate), 4096, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE));
                if (p) return p;
            }
        }
        if (end <= at) break;
        at = end;
    }
    return nullptr;
}

void buildRelay(uint8_t* code, const void* gate, void* callback) noexcept {
    // mov rax, &gate; cmp qword ptr [rax], 0; je original; jmp [callback]; original: jmp [trampoline].
    // Neither TestBox (starts mov rax,rsp) nor TestSphere (starts sub rsp,38h; movups xmm0,[r9]) reads RAX or flags.
    const uint8_t body[kRelayBytes] = {
        0x48, 0xB8, 0, 0, 0, 0, 0, 0, 0, 0, 0x48, 0x83, 0x38, 0,
        0x74, 0x0E, 0xFF, 0x25, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
        0xFF, 0x25, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
    };
    std::memcpy(code, body, sizeof(body));
    const uintptr_t gateAddress = reinterpret_cast<uintptr_t>(gate);
    const uintptr_t callbackAddress = reinterpret_cast<uintptr_t>(callback);
    std::memcpy(code + 2, &gateAddress, 8);
    std::memcpy(code + 22, &callbackAddress, 8);
}

struct RelaySlot {
    uint8_t* relay = nullptr;
    std::atomic<uintptr_t> forward{0};
    CodeHook hook;
};

RelaySlot g_boxSlot;
RelaySlot g_sphereSlot;
alignas(8) std::atomic<uintptr_t> g_relayGate{0};
static_assert(decltype(g_relayGate)::is_always_lock_free, "The x64 relay reads the aligned atomic gate directly.");

bool prepareRelay(void* trampoline, void* ctx) noexcept {
    auto* slot = static_cast<RelaySlot*>(ctx);
    const uintptr_t address = reinterpret_cast<uintptr_t>(trampoline);
    std::memcpy(slot->relay + kOriginalLiteral, &address, 8);
    DWORD oldProtect = 0;
    if (!VirtualProtect(slot->relay, 4096, PAGE_EXECUTE_READ, &oldProtect) ||
        !FlushInstructionCache(GetCurrentProcess(), slot->relay, kRelayBytes)) {
        return false;
    }
    slot->forward.store(address, std::memory_order_release);
    return true;
}

// --- State and per-thread doorway scope ------------------------------------------------------------------------------------------
std::atomic<bool> g_attempted{false};
std::atomic<bool> g_installed{false};
std::atomic<bool> g_active{false};
std::atomic<bool> g_kinematicAttachFailed{false};

std::atomic<uint64_t> g_checked{0};
std::atomic<uint64_t> g_prevented{0};
std::atomic<uint64_t> g_preventedEval{0};
std::atomic<uint64_t> g_preventedBucket{0};
std::atomic<uint64_t> g_preventedBox{0};
std::atomic<uint64_t> g_preventedSphere{0};

std::atomic<uint64_t> g_seenHashes[carrier_door::kUniqueReportCap]{};

// Poll-thread state (Present thread only).
bool g_pollStarted = false;
uint64_t g_windowStartMs = 0;

constexpr size_t kScopeNameCap = 48u;
constexpr size_t kScopeStackCap = 4u;
struct DoorScopeEntry {
    uint8_t site = 0;
    char name[kScopeNameCap] = {};
};
thread_local DoorScopeEntry t_scopeStack[kScopeStackCap] = {};
thread_local uint32_t t_scopeDepth = 0;

#ifdef EDVR_CARRIER_DOOR_OCCLUSION_TEST
const uint8_t* g_testBase = nullptr;
std::mutex g_testMutex;
std::vector<std::string> g_testLines;
#endif

void say(const char* line) {
    Log::get().note("%s", line);
#ifdef EDVR_CARRIER_DOOR_OCCLUSION_TEST
    std::lock_guard<std::mutex> lock(g_testMutex);
    g_testLines.emplace_back(line);
#endif
}

// Claim a slot in the lock-free unique-event table so each distinct (name, site, test, slot) logs once.
bool claimUniqueReport(uint64_t h) noexcept {
    for (auto& slot : g_seenHashes) {
        uint64_t cur = slot.load(std::memory_order_relaxed);
        if (cur == h) return false;
        if (cur == 0u) {
            uint64_t expected = 0u;
            if (slot.compare_exchange_strong(expected, h, std::memory_order_acq_rel, std::memory_order_relaxed)) {
                return true;
            }
            if (expected == h) return false;
        }
    }
    return false;
}

// --- SEH-isolated readers (no C++ objects with destructors in scope) -------------------------------------------------------------
__declspec(noinline) bool guardedLocate(const uint8_t* base, carrier_door::Located* out) noexcept {
    __try {
        return carrier_door::locate(base, 0, out);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        *out = carrier_door::Located{};
        std::snprintf(out->why, sizeof(out->why), "a read of the game's module faulted while verifying occlusion hook targets");
        return false;
    }
}

__declspec(noinline) bool readDoorwayNameGuarded(uintptr_t arg, uint8_t site, char* outBuf, size_t outCap) noexcept {
    if (!arg || !outBuf || outCap < 2u) return false;
    __try {
        uintptr_t rec = 0;
        if (site == static_cast<uint8_t>(carrier_door::Site::Eval)) {
            if (arg < kMinValidPtr) return false;
            std::memcpy(&rec, reinterpret_cast<const void*>(arg + carrier_door::kEvalDescRecordOff), sizeof(rec));
        } else {
            if (arg < kMinValidPtr + carrier_door::kBucketNibblesOff) return false;
            rec = arg - carrier_door::kBucketNibblesOff;
        }
        if (rec < kMinValidPtr) return false;
        uintptr_t node = 0;
        std::memcpy(&node, reinterpret_cast<const void*>(rec + carrier_door::kRecordNodeOff), sizeof(node));
        if (node < kMinValidPtr) return false;
        uintptr_t strPtr = 0;
        std::memcpy(&strPtr, reinterpret_cast<const void*>(node), sizeof(strPtr));
        if (strPtr < kMinValidPtr) return false;
        const auto* src = reinterpret_cast<const uint8_t*>(strPtr);
        return carrier_door::decodeExemptDoorwayName(src, outCap * 2u, outBuf, outCap);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

// --- Scope callbacks driven by kinematic_eval_hook (worker threads) --------------------------------------------------------------
bool scopeEnter(uintptr_t arg, uint8_t site) noexcept {
    if (!g_active.load(std::memory_order_relaxed)) return false;
    if (t_scopeDepth >= kScopeStackCap) return false;
    char buf[kScopeNameCap];
    if (!readDoorwayNameGuarded(arg, site, buf, sizeof(buf))) return false;
    DoorScopeEntry& entry = t_scopeStack[t_scopeDepth++];
    entry.site = site;
    std::memcpy(entry.name, buf, sizeof(entry.name));
    return true;
}

void scopeLeave() noexcept {
    if (t_scopeDepth > 0u) --t_scopeDepth;
}

// --- Occlusion test detours (worker threads) -------------------------------------------------------------------------------------
using OccTestFn = uint8_t (__fastcall*)(uintptr_t occSys, uint32_t slot, uintptr_t a3, uintptr_t a4);

uint8_t handleOcclusionTest(const RelaySlot& rslot, carrier_door::TestKind kind,
                            uintptr_t occSys, uint32_t slot, uintptr_t a3, uintptr_t a4) noexcept {
    const auto forward = reinterpret_cast<OccTestFn>(rslot.forward.load(std::memory_order_acquire));
    if (!forward) return 1u;
    if (t_scopeDepth == 0u || slot >= carrier_door::kMainViewSlotCount) {
        return forward(occSys, slot, a3, a4);
    }
    const uint8_t nativeVisible = forward(occSys, slot, a3, a4);
    const carrier_door::Decision dec = carrier_door::decide(true, slot, nativeVisible);
    g_checked.fetch_add(1u, std::memory_order_relaxed);
    if (dec.preventedCull) {
        const DoorScopeEntry& entry = t_scopeStack[t_scopeDepth - 1u];
        const auto site = static_cast<carrier_door::Site>(entry.site);
        g_prevented.fetch_add(1u, std::memory_order_relaxed);
        if (site == carrier_door::Site::Eval) g_preventedEval.fetch_add(1u, std::memory_order_relaxed);
        else g_preventedBucket.fetch_add(1u, std::memory_order_relaxed);
        if (kind == carrier_door::TestKind::Box) g_preventedBox.fetch_add(1u, std::memory_order_relaxed);
        else g_preventedSphere.fetch_add(1u, std::memory_order_relaxed);
        const uint64_t h = carrier_door::hashRecordEvent(entry.name, site, kind, slot);
        if (claimUniqueReport(h)) {
            char line[256];
            carrier_door::formatPrevented(line, sizeof(line), entry.name, site, kind, slot);
            say(line);
        }
    }
    return dec.resultVisible;
}

__declspec(noinline) uint8_t __fastcall testBoxDetour(uintptr_t occSys, uint32_t slot, uintptr_t obb, uintptr_t extents) noexcept {
    return handleOcclusionTest(g_boxSlot, carrier_door::TestKind::Box, occSys, slot, obb, extents);
}

__declspec(noinline) uint8_t __fastcall testSphereDetour(uintptr_t occSys, uint32_t slot, uintptr_t center, uintptr_t radius) noexcept {
    return handleOcclusionTest(g_sphereSlot, carrier_door::TestKind::Sphere, occSys, slot, center, radius);
}

void sayInert(const char* why) {
    char line[420];
    carrier_door::formatInert(line, sizeof(line), why);
    say(line);
}

bool installOne(RelaySlot& rslot, uintptr_t target, void* callback, const char* tag) {
    rslot.relay = allocateRelay(target);
    if (!rslot.relay) return false;
    buildRelay(rslot.relay, &g_relayGate, callback);
    if (!rslot.hook.install(reinterpret_cast<void*>(target), rslot.relay, nullptr, tag, &prepareRelay, &rslot)) {
        VirtualFree(rslot.relay, 0, MEM_RELEASE);
        rslot.relay = nullptr;
        rslot.forward.store(0, std::memory_order_relaxed);
        return false;
    }
    return true;
}

void setActiveState(bool want, const char* reason) {
    const bool was = g_active.load(std::memory_order_acquire);
    if (want == was) return;
    if (want) {
#ifndef EDVR_CARRIER_DOOR_OCCLUSION_TEST
        if (g_kinematicAttachFailed.load(std::memory_order_relaxed)) return;
        kinematicEvalSetCarrierDoorScope(&scopeEnter, &scopeLeave);
        const char* status = kinematicEvalCarrierDoorAttach();
        if (!status || std::strcmp(status, "installed") != 0) {
            if (!g_kinematicAttachFailed.exchange(true, std::memory_order_relaxed)) {
                char line[256];
                std::snprintf(line, sizeof(line), "carrier door occlusion: kinematic scope attach refused (%s); staying idle",
                              status ? status : "unknown");
                say(line);
            }
            return;
        }
#endif
        g_active.store(true, std::memory_order_release);
        g_relayGate.store(1u, std::memory_order_release);
    } else {
        g_relayGate.store(0u, std::memory_order_release);
        g_active.store(false, std::memory_order_release);
#ifndef EDVR_CARRIER_DOOR_OCCLUSION_TEST
        kinematicEvalCarrierDoorDetach();
#endif
    }
    char line[256];
    carrier_door::formatActiveChange(line, sizeof(line), want, reason);
    say(line);
}

}  // namespace

void carrierDoorOcclusionInstall() {
    bool expected = false;
    if (!g_attempted.compare_exchange_strong(expected, true)) return;
    const uint8_t* base = nullptr;
#ifdef EDVR_CARRIER_DOOR_OCCLUSION_TEST
    base = g_testBase;
#endif
    if (!base) base = reinterpret_cast<const uint8_t*>(GetModuleHandleW(nullptr));
    carrier_door::Located found;
    if (!guardedLocate(base, &found)) {
        sayInert(found.why[0] ? found.why : "occlusion hook targets were not verified");
        return;
    }
    const uintptr_t boxTarget = reinterpret_cast<uintptr_t>(base) + found.testBoxRva;
    const uintptr_t sphereTarget = reinterpret_cast<uintptr_t>(base) + found.testSphereRva;
    if (!installOne(g_boxSlot, boxTarget, reinterpret_cast<void*>(&testBoxDetour), "carrier-door-testbox")) {
        sayInert("could not place TestBox hook (see CodeHook line above)");
        return;
    }
    if (!installOne(g_sphereSlot, sphereTarget, reinterpret_cast<void*>(&testSphereDetour), "carrier-door-testsphere")) {
        g_boxSlot.hook.uninstall();
        g_boxSlot.forward.store(0, std::memory_order_relaxed);
#ifdef EDVR_CARRIER_DOOR_OCCLUSION_TEST
        if (g_boxSlot.relay) {
            VirtualFree(g_boxSlot.relay, 0, MEM_RELEASE);
            g_boxSlot.relay = nullptr;
        }
#endif
        sayInert("could not place TestSphere hook (see CodeHook line above); TestBox rolled back");
        return;
    }
    g_installed.store(true, std::memory_order_release);
    char line[512];
    carrier_door::formatLive(line, sizeof(line), found.testBoxRva, found.testSphereRva, found.how);
    say(line);
}

void carrierDoorOcclusionPoll(uint64_t nowMs) {
    if (!g_installed.load(std::memory_order_acquire)) return;
#ifndef EDVR_CARRIER_DOOR_OCCLUSION_TEST
    const JournalRawStatus raw = journalRawStatus();
    const journal_station::Kind kind = journalStationKind();
    const uint32_t flags = journalStatusFlags();
    const uint32_t flags2 = journalStatusFlags2();
    const bool want = carrier_door::shouldActivate(raw.gameplay, kind, flags, flags2);
    if (want != g_active.load(std::memory_order_relaxed)) {
        const char* why = want
            ? (kind == journal_station::Kind::kFleetCarrier
                   ? "on foot aboard a FleetCarrier (journal)"
                   : "on foot aboard a FleetCarrier (Status.json)")
            : "left FleetCarrier on-foot session";
        setActiveState(want, why);
    }
#endif
    if (!g_pollStarted) {
        g_pollStarted = true;
        g_windowStartMs = nowMs;
        return;
    }
    if (nowMs < g_windowStartMs || nowMs - g_windowStartMs < carrier_door::kHeartbeatMs) return;
    g_windowStartMs = nowMs;
    const uint64_t checked = g_checked.exchange(0u, std::memory_order_relaxed);
    const uint64_t prevented = g_prevented.exchange(0u, std::memory_order_relaxed);
    const uint64_t pEval = g_preventedEval.exchange(0u, std::memory_order_relaxed);
    const uint64_t pBucket = g_preventedBucket.exchange(0u, std::memory_order_relaxed);
    const uint64_t pBox = g_preventedBox.exchange(0u, std::memory_order_relaxed);
    const uint64_t pSphere = g_preventedSphere.exchange(0u, std::memory_order_relaxed);
    if (checked > 0u || g_active.load(std::memory_order_relaxed)) {
        char line[320];
        carrier_door::formatHeartbeat(line, sizeof(line), prevented, checked, pEval, pBucket, pBox, pSphere);
        say(line);
    }
}

#ifdef EDVR_CARRIER_DOOR_OCCLUSION_TEST
void carrierDoorOcclusionTestSetImage(const uint8_t* base) { g_testBase = base; }
void carrierDoorOcclusionTestReset() {
    g_relayGate.store(0u, std::memory_order_release);
    g_active.store(false, std::memory_order_release);
    g_boxSlot.hook.uninstall();
    g_sphereSlot.hook.uninstall();
    if (g_boxSlot.relay) { VirtualFree(g_boxSlot.relay, 0, MEM_RELEASE); g_boxSlot.relay = nullptr; }
    if (g_sphereSlot.relay) { VirtualFree(g_sphereSlot.relay, 0, MEM_RELEASE); g_sphereSlot.relay = nullptr; }
    g_boxSlot.forward.store(0);
    g_sphereSlot.forward.store(0);
    g_installed.store(false);
    g_attempted.store(false);
    g_kinematicAttachFailed.store(false);
    g_checked.store(0);
    g_prevented.store(0);
    g_preventedEval.store(0);
    g_preventedBucket.store(0);
    g_preventedBox.store(0);
    g_preventedSphere.store(0);
    for (auto& h : g_seenHashes) h.store(0);
    t_scopeDepth = 0;
    g_pollStarted = false;
    g_windowStartMs = 0;
    std::lock_guard<std::mutex> lock(g_testMutex);
    g_testLines.clear();
}
void carrierDoorOcclusionTestSetActive(bool active) {
    setActiveState(active, active ? "test" : "test off");
}
bool carrierDoorOcclusionTestEnterScope(uintptr_t arg, uint8_t site) { return scopeEnter(arg, site); }
void carrierDoorOcclusionTestLeaveScope() { scopeLeave(); }
CarrierDoorTestState carrierDoorOcclusionTestState() {
    CarrierDoorTestState s;
    s.installed = g_installed.load(std::memory_order_acquire);
    s.active = g_active.load(std::memory_order_acquire);
    s.checked = g_checked.load(std::memory_order_relaxed);
    s.prevented = g_prevented.load(std::memory_order_relaxed);
    s.preventedEval = g_preventedEval.load(std::memory_order_relaxed);
    s.preventedBucket = g_preventedBucket.load(std::memory_order_relaxed);
    s.preventedBox = g_preventedBox.load(std::memory_order_relaxed);
    s.preventedSphere = g_preventedSphere.load(std::memory_order_relaxed);
    return s;
}
size_t carrierDoorOcclusionTestLineCount() {
    std::lock_guard<std::mutex> lock(g_testMutex);
    return g_testLines.size();
}
const char* carrierDoorOcclusionTestLine(size_t i) {
    std::lock_guard<std::mutex> lock(g_testMutex);
    return i < g_testLines.size() ? g_testLines[i].c_str() : "";
}
#endif

}  // namespace edvr
