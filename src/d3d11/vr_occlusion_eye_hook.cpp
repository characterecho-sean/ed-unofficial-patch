#include "vr_occlusion_eye_hook.h"
#include "vr_occlusion_eye_core.h"
#include "../common/code_hook.h"
#include "../common/config.h"
#include "../common/log.h"
#ifndef EDVR_VR_OCCLUSION_EYE_TEST
#include "../common/runtime_profile.h"
#endif

#include <windows.h>
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstring>
#ifdef EDVR_VR_OCCLUSION_EYE_TEST
#include <mutex>
#include <string>
#include <vector>
#endif

// VR right-eye occlusion slot routing (vr_occlusion_eye_core.h explains the build-337337 defect and byte pins).
// Allocates a single two-page near-module block (Page 0: PAGE_EXECUTE_READ for the CodeHook relays/entry stub, the
// mapViewMaskToOccSlot stub, the 3 Proj8 dispatch stubs, and the 2 per-view TestSphere stubs; Page 1: PAGE_READWRITE
// for the 5 slot-1-seen telemetry flags so RIP-relative stores stay within 4 KiB and W^X holds strictly).

namespace edvr {
namespace {

constexpr size_t kRelayBytes = 44u;
constexpr size_t kOriginalLiteral = 36u;
constexpr uintptr_t kMinValidPtr = 0x10000u;

// Layout inside the 8 KiB near-module allocation (Page 0 = RX code, Page 1 = RW flags):
constexpr size_t kOffOccUpdateRelay = 0x000u;
constexpr size_t kOffCopyCullRelay = 0x040u;
constexpr size_t kOffMapSlotStub = 0x080u;
constexpr size_t kOffProjMinMaxStub = 0x0C0u;
constexpr size_t kOffProjBoxStub = 0x100u;
constexpr size_t kOffProjAabbStub = 0x140u;
constexpr size_t kOffSite1EntryStub = 0x180u;
constexpr size_t kOffSite1CallStub = 0x1C0u;
constexpr size_t kOffSite2CallStub = 0x200u;
constexpr size_t kOffFlagsPage = 0x1000u;

constexpr size_t kFlagOffMinMax = 0u;
constexpr size_t kFlagOffBox = 1u;
constexpr size_t kFlagOffAabb = 2u;
constexpr size_t kFlagOffSite1 = 3u;
constexpr size_t kFlagOffSite2 = 4u;

uint8_t* allocateNearTwoPages(uintptr_t target) noexcept {
    SYSTEM_INFO info{};
    GetSystemInfo(&info);
    const uintptr_t granularity = info.dwAllocationGranularity ? info.dwAllocationGranularity : 0x10000u;
    const uintptr_t floor = reinterpret_cast<uintptr_t>(info.lpMinimumApplicationAddress);
    const uintptr_t ceiling = reinterpret_cast<uintptr_t>(info.lpMaximumApplicationAddress);
    const uintptr_t distance = uintptr_t(INT32_MAX) - 0x2000000u;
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
            if (candidate < limit && candidate < end && end - candidate >= 8192u) {
                auto* p = static_cast<uint8_t*>(VirtualAlloc(reinterpret_cast<void*>(candidate), 8192u,
                                                             MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE));
                if (p) return p;
            }
        }
        if (end <= at) break;
        at = end;
    }
    return nullptr;
}

void buildRelay(uint8_t* code, const void* gate, void* callback) noexcept {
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

uint8_t* g_page = nullptr;
RelaySlot g_occUpdateSlot;
RelaySlot g_copyCullSlot;
RelaySlot g_site1EntrySlot;
alignas(8) std::atomic<uintptr_t> g_relayGate{0};
static_assert(decltype(g_relayGate)::is_always_lock_free, "The x64 relay reads the aligned atomic gate directly.");

// Saved patch sites and original bytes for atomic rollback / test reset.
uintptr_t g_mapSlotTarget = 0;
uint8_t g_mapSlotOrig[8] = {};
bool g_mapSlotPatched = false;

struct CallRelPatch {
    uintptr_t target = 0;
    int32_t origRel = 0;
    bool patched = false;
};
CallRelPatch g_callPatches[5] = {};

std::atomic<bool> g_attempted{false};
std::atomic<bool> g_installed{false};
std::atomic<bool> g_enabled{true};
std::atomic<uint64_t> g_liveRightBit{0};
std::atomic<bool> g_loggedFirstRouted{false};
std::atomic<uint64_t> g_stereoFrames{0};
std::atomic<uint64_t> g_rightTagged{0};

// Poll-thread state (Present thread only).
bool g_pollStarted = false;
uint64_t g_windowStartMs = 0;

#ifdef EDVR_VR_OCCLUSION_EYE_TEST
const uint8_t* g_testBase = nullptr;
std::atomic<bool> g_testVrProfile{true};
std::atomic<int> g_testEnabledOverride{-1};   // -1 = read Config, 0 = off, 1 = on
std::mutex g_testMutex;
std::vector<std::string> g_testLines;
#endif

bool isVrProfileActive() noexcept {
#ifdef EDVR_VR_OCCLUSION_EYE_TEST
    return g_testVrProfile.load(std::memory_order_relaxed);
#else
    return runtimeVrProfile();
#endif
}

void say(const char* line) {
    Log::get().note("%s", line);
#ifdef EDVR_VR_OCCLUSION_EYE_TEST
    std::lock_guard<std::mutex> lock(g_testMutex);
    g_testLines.emplace_back(line);
#endif
}

void sayInert(const char* why) {
    char line[420];
    vr_occ_eye::formatInert(line, sizeof(line), why);
    say(line);
}

bool readSettingEnabled() noexcept {
#ifdef EDVR_VR_OCCLUSION_EYE_TEST
    const int ov = g_testEnabledOverride.load(std::memory_order_acquire);
    if (ov >= 0) return ov != 0;
#endif
    const std::string text = Config::get().getString("fix.vr_right_eye_occlusion", "on");
    return vr_occ_eye::parseEnabled(text.c_str());
}

void applySettingEnabled(bool want, bool logOnChange) {
    const bool prev = g_enabled.exchange(want, std::memory_order_acq_rel);
    if (want) {
        if (g_installed.load(std::memory_order_acquire)) {
            g_relayGate.store(1u, std::memory_order_release);
        }
    } else {
        g_relayGate.store(0u, std::memory_order_release);
        g_liveRightBit.store(0u, std::memory_order_release);
    }
    if (logOnChange && want != prev) {
        char line[256];
        vr_occ_eye::formatSettingChange(line, sizeof(line), want);
        say(line);
    }
}

// Writes the trampoline address into the relay while Page 0 is executable-writable during install (sealed RX below).
bool prepareRelayOnPage(void* trampoline, void* ctx) noexcept {
    auto* slot = static_cast<RelaySlot*>(ctx);
    const uintptr_t address = reinterpret_cast<uintptr_t>(trampoline);
    std::memcpy(slot->relay + kOriginalLiteral, &address, 8);
    if (!FlushInstructionCache(GetCurrentProcess(), slot->relay, kRelayBytes)) return false;
    slot->forward.store(address, std::memory_order_release);
    return true;
}

bool prepareSite1EntryOnPage(void* trampoline, void* ctx) noexcept {
    auto* slot = static_cast<RelaySlot*>(ctx);
    const uintptr_t address = reinterpret_cast<uintptr_t>(trampoline);
    std::memcpy(slot->relay + vr_occ_eye::kSite1EntryTrampolineOff, &address, 8);
    if (!FlushInstructionCache(GetCurrentProcess(), slot->relay, vr_occ_eye::kSite1EntryStubBytes)) return false;
    slot->forward.store(address, std::memory_order_release);
    return true;
}

void rollbackCodeHooks() noexcept {
    g_site1EntrySlot.hook.uninstall();
    g_copyCullSlot.hook.uninstall();
    g_occUpdateSlot.hook.uninstall();
    g_site1EntrySlot.forward.store(0, std::memory_order_relaxed);
    g_copyCullSlot.forward.store(0, std::memory_order_relaxed);
    g_occUpdateSlot.forward.store(0, std::memory_order_relaxed);
}

bool patchAligned8(uintptr_t target, const uint8_t bytes[8], uint8_t saved[8]) noexcept {
    if ((target & 7u) != 0u) return false;
    DWORD oldProt = 0;
    if (!VirtualProtect(reinterpret_cast<void*>(target), 8u, PAGE_EXECUTE_READWRITE, &oldProt)) return false;
    std::memcpy(saved, reinterpret_cast<const void*>(target), 8u);
    int64_t val = 0;
    std::memcpy(&val, bytes, 8u);
    InterlockedExchange64(reinterpret_cast<volatile LONG64*>(target), val);
    DWORD unused = 0;
    VirtualProtect(reinterpret_cast<void*>(target), 8u, oldProt, &unused);
    FlushInstructionCache(GetCurrentProcess(), reinterpret_cast<void*>(target), 8u);
    return true;
}

bool patchRel32(uintptr_t target, int32_t newRel, int32_t* savedRel) noexcept {
    DWORD oldProt = 0;
    if (!VirtualProtect(reinterpret_cast<void*>(target), 4u, PAGE_EXECUTE_READWRITE, &oldProt)) return false;
    std::memcpy(savedRel, reinterpret_cast<const void*>(target), 4u);
    InterlockedExchange(reinterpret_cast<volatile LONG*>(target), static_cast<LONG>(newRel));
    DWORD unused = 0;
    VirtualProtect(reinterpret_cast<void*>(target), 4u, oldProt, &unused);
    FlushInstructionCache(GetCurrentProcess(), reinterpret_cast<void*>(target), 4u);
    return true;
}

void restoreInlinePatches() noexcept {
    if (g_mapSlotPatched && g_mapSlotTarget) {
        uint8_t dummy[8] = {};
        patchAligned8(g_mapSlotTarget, g_mapSlotOrig, dummy);
        g_mapSlotPatched = false;
    }
    for (auto& p : g_callPatches) {
        if (p.patched && p.target) {
            int32_t dummy = 0;
            patchRel32(p.target, p.origRel, &dummy);
            p.patched = false;
        }
    }
}

// --- SEH-isolated readers/writers (no C++ objects with destructors in scope) -----------------------------------------------------
__declspec(noinline) bool guardedLocate(const uint8_t* base, vr_occ_eye::Located* out) noexcept {
    __try {
        return vr_occ_eye::locate(base, 0, out);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        *out = vr_occ_eye::Located{};
        std::snprintf(out->why, sizeof(out->why), "a read of the game's module faulted while verifying occlusion sites");
        return false;
    }
}

__declspec(noinline) uint64_t readLiveRightEyeBitGuarded(uintptr_t renderer, bool vrActive) noexcept {
    if (!vrActive || renderer < kMinValidPtr) return 0u;
    __try {
        uintptr_t scene = 0;
        std::memcpy(&scene, reinterpret_cast<const void*>(renderer + vr_occ_eye::kRendererSceneOff), sizeof(scene));
        if (scene < kMinValidPtr) return 0u;

        uintptr_t occSys = 0;
        std::memcpy(&occSys, reinterpret_cast<const void*>(scene + vr_occ_eye::kSceneOccSysOff), sizeof(occSys));
        if (occSys < kMinValidPtr) return 0u;

        uintptr_t backend = 0;
        uint64_t activeMask = 0;
        std::memcpy(&backend, reinterpret_cast<const void*>(occSys + vr_occ_eye::kOccSysBackendOff), sizeof(backend));
        std::memcpy(&activeMask, reinterpret_cast<const void*>(occSys + vr_occ_eye::kOccSysActiveMaskOff), sizeof(activeMask));
        if (backend < kMinValidPtr || activeMask == 0u) return 0u;

        uint8_t slot1Ready = 0;
        std::memcpy(&slot1Ready, reinterpret_cast<const void*>(backend + vr_occ_eye::kBackendSlot1ReadyOff), sizeof(slot1Ready));
        if (slot1Ready != 1u) return 0u;

        uintptr_t viewMgr = 0;
        std::memcpy(&viewMgr, reinterpret_cast<const void*>(scene + vr_occ_eye::kSceneViewMgrOff), sizeof(viewMgr));
        if (viewMgr < kMinValidPtr) return 0u;

        uintptr_t leftWrap = 0, rightWrap = 0;
        std::memcpy(&leftWrap, reinterpret_cast<const void*>(viewMgr + vr_occ_eye::kViewMgrLeftWrapOff), sizeof(leftWrap));
        std::memcpy(&rightWrap, reinterpret_cast<const void*>(viewMgr + vr_occ_eye::kViewMgrRightWrapOff), sizeof(rightWrap));
        if (leftWrap < kMinValidPtr || rightWrap < kMinValidPtr) return 0u;

        uintptr_t leftRv = 0, rightRv = 0;
        std::memcpy(&leftRv, reinterpret_cast<const void*>(leftWrap + vr_occ_eye::kWrapRenderViewOff), sizeof(leftRv));
        std::memcpy(&rightRv, reinterpret_cast<const void*>(rightWrap + vr_occ_eye::kWrapRenderViewOff), sizeof(rightRv));
        if (leftRv < kMinValidPtr || rightRv < kMinValidPtr) return 0u;

        uint64_t leftBit = 0, rightBit = 0;
        std::memcpy(&leftBit, reinterpret_cast<const void*>(leftRv + vr_occ_eye::kRenderViewBitOff), sizeof(leftBit));
        std::memcpy(&rightBit, reinterpret_cast<const void*>(rightRv + vr_occ_eye::kRenderViewBitOff), sizeof(rightBit));
        return vr_occ_eye::selectLiveRightEyeBit(vrActive, slot1Ready, activeMask, leftBit, rightBit);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return 0u;
    }
}

__declspec(noinline) bool tagCullViewIfRightEyeGuarded(uintptr_t cullView, bool vrActive, uint64_t liveRightBit) noexcept {
    if (!vrActive || liveRightBit == 0u || cullView < kMinValidPtr) return false;
    __try {
        uint64_t viewBit = 0;
        uint32_t flags = 0;
        std::memcpy(&viewBit, reinterpret_cast<const void*>(cullView + vr_occ_eye::kCullViewBitOff), sizeof(viewBit));
        std::memcpy(&flags, reinterpret_cast<const void*>(cullView + vr_occ_eye::kCullViewTypeFlagsOff), sizeof(flags));
        if (!vr_occ_eye::shouldTagRightEye(vrActive, liveRightBit, viewBit, flags)) return false;
        const uint32_t tagged = vr_occ_eye::tagRightEyeFlags(flags);
        std::memcpy(reinterpret_cast<void*>(cullView + vr_occ_eye::kCullViewTypeFlagsOff), &tagged, sizeof(tagged));
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

// --- Detours ---------------------------------------------------------------------------------------------------------------------
using OccUpdateFn = void (__fastcall*)(uintptr_t renderer);
using CopyCullViewFn = void (__fastcall*)(uintptr_t cullView, uintptr_t viewDesc, uintptr_t a3, uintptr_t a4);

__declspec(noinline) void __fastcall occUpdateDetour(uintptr_t renderer) noexcept {
    const auto forward = reinterpret_cast<OccUpdateFn>(g_occUpdateSlot.forward.load(std::memory_order_acquire));
    if (forward) forward(renderer);
    if (!g_enabled.load(std::memory_order_acquire)) {
        g_liveRightBit.store(0u, std::memory_order_release);
        return;
    }
    const bool vrActive = isVrProfileActive();
    const uint64_t rightBit = readLiveRightEyeBitGuarded(renderer, vrActive);
    g_liveRightBit.store(rightBit, std::memory_order_release);
    if (rightBit != 0u) {
        g_stereoFrames.fetch_add(1u, std::memory_order_relaxed);
    }
}

__declspec(noinline) void __fastcall copyCullViewDetour(uintptr_t cullView, uintptr_t viewDesc,
                                                        uintptr_t a3, uintptr_t a4) noexcept {
    const auto forward = reinterpret_cast<CopyCullViewFn>(g_copyCullSlot.forward.load(std::memory_order_acquire));
    if (forward) forward(cullView, viewDesc, a3, a4);
    if (!g_enabled.load(std::memory_order_acquire)) return;
    const uint64_t rightBit = g_liveRightBit.load(std::memory_order_acquire);
    if (rightBit == 0u) return;
    if (tagCullViewIfRightEyeGuarded(cullView, isVrProfileActive(), rightBit)) {
        g_rightTagged.fetch_add(1u, std::memory_order_relaxed);
        if (!g_loggedFirstRouted.exchange(true, std::memory_order_relaxed)) {
            char line[220];
            vr_occ_eye::formatFirstRouted(line, sizeof(line), rightBit);
            say(line);
        }
    }
}

bool computeRel32(uintptr_t fromNext, uintptr_t to, int32_t* out) noexcept {
    const intptr_t d = static_cast<intptr_t>(to) - static_cast<intptr_t>(fromNext);
    if (d < INT32_MIN || d > INT32_MAX) return false;
    *out = static_cast<int32_t>(d);
    return true;
}

}  // namespace

void vrOcclusionEyeInstall(bool noVrScope) {
    bool expected = false;
    if (!g_attempted.compare_exchange_strong(expected, true)) return;
    if (noVrScope) {
        sayInert("install scope has no VR profile");
        return;
    }
    const uint8_t* base = nullptr;
#ifdef EDVR_VR_OCCLUSION_EYE_TEST
    base = g_testBase;
#endif
    if (!base) base = reinterpret_cast<const uint8_t*>(GetModuleHandleW(nullptr));
    vr_occ_eye::Located found;
    if (!guardedLocate(base, &found)) {
        sayInert(found.why[0] ? found.why : "occlusion sites were not verified");
        return;
    }

    const uintptr_t baseAddr = reinterpret_cast<uintptr_t>(base);
    g_page = allocateNearTwoPages(baseAddr + vr_occ_eye::kMapViewMaskToOccSlotRva);
    if (!g_page) {
        sayInert("could not allocate near-module code/flag pages within +/-2 GiB");
        return;
    }
    std::memset(g_page, 0xCC, 4096u);
    std::memset(g_page + kOffFlagsPage, 0, 4096u);

    // 1. Build CodeHook relays/entry stub and all 6 x64 stubs on Page 0 (still RW).
    g_occUpdateSlot.relay = g_page + kOffOccUpdateRelay;
    g_copyCullSlot.relay = g_page + kOffCopyCullRelay;
    g_site1EntrySlot.relay = g_page + kOffSite1EntryStub;
    buildRelay(g_occUpdateSlot.relay, &g_relayGate, reinterpret_cast<void*>(&occUpdateDetour));
    buildRelay(g_copyCullSlot.relay, &g_relayGate, reinterpret_cast<void*>(&copyCullViewDetour));

    const uintptr_t occUpdateTarget = baseAddr + vr_occ_eye::kOccUpdateRva;
    const uintptr_t copyCullTarget = baseAddr + vr_occ_eye::kCopyCullViewRva;
    const uintptr_t site1EntryTarget = baseAddr + vr_occ_eye::kSite1Rva;
    const uintptr_t mapSlotTarget = baseAddr + vr_occ_eye::kMapViewMaskToOccSlotRva;
    const uintptr_t testSphereAddr = baseAddr + vr_occ_eye::kTestSphereRva;
    const uintptr_t proj8Addr = baseAddr + vr_occ_eye::kProj8Rva;
    const uintptr_t proj8NonzeroAddr = baseAddr + vr_occ_eye::kProj8NonzeroRva;

    const uintptr_t mapStubAddr = reinterpret_cast<uintptr_t>(g_page + kOffMapSlotStub);
    const uintptr_t callStubAddrs[5] = {
        reinterpret_cast<uintptr_t>(g_page + kOffProjMinMaxStub),
        reinterpret_cast<uintptr_t>(g_page + kOffProjBoxStub),
        reinterpret_cast<uintptr_t>(g_page + kOffProjAabbStub),
        reinterpret_cast<uintptr_t>(g_page + kOffSite1CallStub),
        reinterpret_cast<uintptr_t>(g_page + kOffSite2CallStub),
    };
    const vr_occ_eye::SlotReg projRegs[3] = {
        vr_occ_eye::SlotReg::Ebx,
        vr_occ_eye::SlotReg::Ebx,
        vr_occ_eye::SlotReg::Edi,
    };
    const uintptr_t callRelTargets[5] = {
        baseAddr + vr_occ_eye::kTestMinMaxCallRelRva,
        baseAddr + vr_occ_eye::kTestBoxCallRelRva,
        baseAddr + vr_occ_eye::kTestAabbCallRelRva,
        baseAddr + vr_occ_eye::kSite1CallRelRva,
        baseAddr + vr_occ_eye::kSite2CallRelRva,
    };

    bool encodedOk = vr_occ_eye::encodeMapSlotStub(g_page + kOffMapSlotStub, 64u, mapSlotTarget + 8u) != 0u;
    encodedOk = encodedOk && (vr_occ_eye::encodeSite1EntryStub(g_site1EntrySlot.relay, 64u) != 0u);
    for (int i = 0; i < 3 && encodedOk; ++i) {
        const uintptr_t seenAddr = reinterpret_cast<uintptr_t>(g_page + kOffFlagsPage + static_cast<size_t>(i));
        encodedOk = vr_occ_eye::encodeProjDispatchStub(reinterpret_cast<uint8_t*>(callStubAddrs[i]), 64u, projRegs[i],
                                                       callStubAddrs[i], seenAddr, proj8Addr, proj8NonzeroAddr) != 0u;
    }
    if (encodedOk) {
        const uintptr_t seenSite1Addr = reinterpret_cast<uintptr_t>(g_page + kOffFlagsPage + kFlagOffSite1);
        const uintptr_t seenSite2Addr = reinterpret_cast<uintptr_t>(g_page + kOffFlagsPage + kFlagOffSite2);
        encodedOk = vr_occ_eye::encodeSite1CallStub(reinterpret_cast<uint8_t*>(callStubAddrs[3]), 64u,
                                                    callStubAddrs[3], seenSite1Addr, testSphereAddr) != 0u &&
                    vr_occ_eye::encodeSite2CallStub(reinterpret_cast<uint8_t*>(callStubAddrs[4]), 64u,
                                                    callStubAddrs[4], seenSite2Addr, testSphereAddr) != 0u;
    }

    int32_t mapJumpRel = 0;
    int32_t callRels[5] = {};
    int32_t hookReachDummy = 0;
    bool relsOk = encodedOk &&
                  computeRel32(occUpdateTarget + 5u, reinterpret_cast<uintptr_t>(g_occUpdateSlot.relay), &hookReachDummy) &&
                  computeRel32(copyCullTarget + 5u, reinterpret_cast<uintptr_t>(g_copyCullSlot.relay), &hookReachDummy) &&
                  computeRel32(site1EntryTarget + 5u, reinterpret_cast<uintptr_t>(g_site1EntrySlot.relay), &hookReachDummy) &&
                  computeRel32(mapSlotTarget + 5u, mapStubAddr, &mapJumpRel);
    for (int i = 0; i < 5 && relsOk; ++i) {
        relsOk = computeRel32(callRelTargets[i] + 4u, callStubAddrs[i], &callRels[i]);
    }
    if (!relsOk) {
        VirtualFree(g_page, 0, MEM_RELEASE);
        g_page = nullptr;
        g_occUpdateSlot.relay = nullptr;
        g_copyCullSlot.relay = nullptr;
        g_site1EntrySlot.relay = nullptr;
        sayInert("near-module stub displacements out of 32-bit range");
        return;
    }

    // Briefly make Page 0 RWX while CodeHook installs the three entry relays (never removes execute while patched), then seal RX.
    DWORD oldProt = 0;
    if (!VirtualProtect(g_page, 4096u, PAGE_EXECUTE_READWRITE, &oldProt) ||
        !FlushInstructionCache(GetCurrentProcess(), g_page, 4096u)) {
        VirtualFree(g_page, 0, MEM_RELEASE);
        g_page = nullptr;
        g_occUpdateSlot.relay = nullptr;
        g_copyCullSlot.relay = nullptr;
        g_site1EntrySlot.relay = nullptr;
        sayInert("could not prepare stub page for relay install");
        return;
    }

    // 2. Install CodeHook relays on occ_update, copyCullView, and Site 1 entry (g_relayGate stays 0 until every patch is sealed).
    if (!g_occUpdateSlot.hook.install(reinterpret_cast<void*>(occUpdateTarget),
                                      g_occUpdateSlot.relay, nullptr, "vr-occ-eye-update",
                                      &prepareRelayOnPage, &g_occUpdateSlot)) {
        VirtualFree(g_page, 0, MEM_RELEASE);
        g_page = nullptr;
        g_occUpdateSlot.relay = nullptr;
        g_copyCullSlot.relay = nullptr;
        g_site1EntrySlot.relay = nullptr;
        sayInert("could not place occ_update hook (see CodeHook line above)");
        return;
    }
    if (!g_copyCullSlot.hook.install(reinterpret_cast<void*>(copyCullTarget),
                                     g_copyCullSlot.relay, nullptr, "vr-occ-eye-copy-cullview",
                                     &prepareRelayOnPage, &g_copyCullSlot)) {
        rollbackCodeHooks();
        DWORD sealProt = 0;
        VirtualProtect(g_page, 4096u, PAGE_EXECUTE_READ, &sealProt);
        sayInert("could not place copyCullView hook (see CodeHook line above); occ_update rolled back");
        return;
    }
    if (!g_site1EntrySlot.hook.install(reinterpret_cast<void*>(site1EntryTarget),
                                       g_site1EntrySlot.relay, nullptr, "vr-occ-eye-site1-entry",
                                       &prepareSite1EntryOnPage, &g_site1EntrySlot)) {
        rollbackCodeHooks();
        DWORD sealProt = 0;
        VirtualProtect(g_page, 4096u, PAGE_EXECUTE_READ, &sealProt);
        sayInert("could not place Site 1 entry hook (see CodeHook line above); hooks rolled back");
        return;
    }

    // Seal Page 0 strictly PAGE_EXECUTE_READ (Page 1 remains PAGE_READWRITE for telemetry flags).
    if (!VirtualProtect(g_page, 4096u, PAGE_EXECUTE_READ, &oldProt) ||
        !FlushInstructionCache(GetCurrentProcess(), g_page, 4096u)) {
        rollbackCodeHooks();
        sayInert("could not seal stub page execute-read; hooks rolled back");
        return;
    }

    // 3. Patch the three call Proj8_nonzero rel32 operands and the two per-view call TestSphere rel32 operands
    //    (g_relayGate is still 0 so bit 31 is not yet set anywhere).
    for (int i = 0; i < 5; ++i) {
        g_callPatches[i].target = callRelTargets[i];
        if (!patchRel32(callRelTargets[i], callRels[i], &g_callPatches[i].origRel)) {
            restoreInlinePatches();
            rollbackCodeHooks();
            sayInert("could not patch occlusion call-site displacement; rolled back");
            return;
        }
        g_callPatches[i].patched = true;
    }

    // 4. Patch mapViewMaskToOccSlot entry (aligned 8-byte atomic store: jmp mapStub; nop; nop; nop).
    uint8_t mapPatch[8] = {0xE9, 0, 0, 0, 0, 0x90, 0x90, 0x90};
    std::memcpy(mapPatch + 1, &mapJumpRel, 4u);
    g_mapSlotTarget = mapSlotTarget;
    if (!patchAligned8(mapSlotTarget, mapPatch, g_mapSlotOrig)) {
        restoreInlinePatches();
        rollbackCodeHooks();
        sayInert("could not patch mapViewMaskToOccSlot entry; rolled back");
        return;
    }
    g_mapSlotPatched = true;

    const bool initialEnabled = readSettingEnabled();
    g_installed.store(true, std::memory_order_release);
    applySettingEnabled(initialEnabled, false);
    char line[512];
    vr_occ_eye::formatLive(line, sizeof(line), found.how, initialEnabled);
    say(line);
}

void vrOcclusionEyePoll(uint64_t nowMs) {
    if (!g_installed.load(std::memory_order_acquire)) return;
    applySettingEnabled(readSettingEnabled(), true);
    if (!g_pollStarted) {
        g_pollStarted = true;
        g_windowStartMs = nowMs;
        return;
    }
    if (nowMs < g_windowStartMs || nowMs - g_windowStartMs < vr_occ_eye::kHeartbeatMs) return;
    g_windowStartMs = nowMs;
    const uint64_t frames = g_stereoFrames.exchange(0u, std::memory_order_relaxed);
    const uint64_t tagged = g_rightTagged.exchange(0u, std::memory_order_relaxed);
    if (frames > 0u || tagged > 0u || (isVrProfileActive() && g_enabled.load(std::memory_order_acquire))) {
        const bool seen0 = g_page && g_page[kOffFlagsPage + kFlagOffMinMax] != 0u;
        const bool seen1 = g_page && g_page[kOffFlagsPage + kFlagOffBox] != 0u;
        const bool seen2 = g_page && g_page[kOffFlagsPage + kFlagOffAabb] != 0u;
        const bool seen3 = g_page && g_page[kOffFlagsPage + kFlagOffSite1] != 0u;
        const bool seen4 = g_page && g_page[kOffFlagsPage + kFlagOffSite2] != 0u;
        char line[384];
        vr_occ_eye::formatHeartbeat(line, sizeof(line), frames, tagged, seen0, seen1, seen2, seen3, seen4);
        say(line);
    }
}

#ifdef EDVR_VR_OCCLUSION_EYE_TEST
void vrOcclusionEyeTestSetImage(const uint8_t* base) { g_testBase = base; }
void vrOcclusionEyeTestSetVrProfile(bool vrProfile) { g_testVrProfile.store(vrProfile, std::memory_order_release); }
void vrOcclusionEyeTestSetEnabled(bool enabled) {
    g_testEnabledOverride.store(enabled ? 1 : 0, std::memory_order_release);
    if (g_installed.load(std::memory_order_acquire)) {
        applySettingEnabled(enabled, true);
    }
}
void vrOcclusionEyeTestReset() {
    g_relayGate.store(0u, std::memory_order_release);
    rollbackCodeHooks();
    g_occUpdateSlot.relay = nullptr;
    g_copyCullSlot.relay = nullptr;
    g_site1EntrySlot.relay = nullptr;
    restoreInlinePatches();
    if (g_page) {
        VirtualFree(g_page, 0, MEM_RELEASE);
        g_page = nullptr;
    }
    g_mapSlotTarget = 0;
    std::memset(g_mapSlotOrig, 0, sizeof(g_mapSlotOrig));
    std::memset(g_callPatches, 0, sizeof(g_callPatches));
    g_installed.store(false);
    g_attempted.store(false);
    g_enabled.store(true);
    g_testEnabledOverride.store(-1);
    g_liveRightBit.store(0);
    g_loggedFirstRouted.store(false);
    g_stereoFrames.store(0);
    g_rightTagged.store(0);
    g_pollStarted = false;
    g_windowStartMs = 0;
    std::lock_guard<std::mutex> lock(g_testMutex);
    g_testLines.clear();
}
VrOccEyeTestState vrOcclusionEyeTestState() {
    VrOccEyeTestState s;
    s.installed = g_installed.load(std::memory_order_acquire);
    s.enabled = g_enabled.load(std::memory_order_acquire);
    s.liveRightBit = g_liveRightBit.load(std::memory_order_acquire);
    s.stereoFrames = g_stereoFrames.load(std::memory_order_relaxed);
    s.rightTagged = g_rightTagged.load(std::memory_order_relaxed);
    if (g_page) {
        s.seenMinMax = g_page[kOffFlagsPage + kFlagOffMinMax] != 0u;
        s.seenBox = g_page[kOffFlagsPage + kFlagOffBox] != 0u;
        s.seenAabb = g_page[kOffFlagsPage + kFlagOffAabb] != 0u;
        s.seenSite1 = g_page[kOffFlagsPage + kFlagOffSite1] != 0u;
        s.seenSite2 = g_page[kOffFlagsPage + kFlagOffSite2] != 0u;
    }
    return s;
}
size_t vrOcclusionEyeTestLineCount() {
    std::lock_guard<std::mutex> lock(g_testMutex);
    return g_testLines.size();
}
const char* vrOcclusionEyeTestLine(size_t i) {
    std::lock_guard<std::mutex> lock(g_testMutex);
    return i < g_testLines.size() ? g_testLines[i].c_str() : "";
}
#endif

}  // namespace edvr
