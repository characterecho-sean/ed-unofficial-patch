// Runtime IDXGIAdapter::GetDesc* workaround for DXVK's built-in
// EliteDangerous64.exe vendor spoof (advanced.amd_vendor_fix).
//
// Stock DXVK sets dxgi.customVendorId = 10de for EliteDangerous64.exe because
// of a 2018 Mesa/RADV shader compiler hang (doitsujin/dxvk commit 3d2e5a7cde,
// issue #36). On Linux/Proton AMD GPUs, DXVK's dxgi.dll reports
// VendorId = 0x10DE from IDXGIAdapter::GetDesc / GetDesc1 / GetDesc2 /
// GetDesc3. AMD's FSR 4 runtime (amdxcffx64.dll) checks VendorId == 0x1002 and
// silently falls back to FSR 3 even while reporting a 4.1.x provider.
//
// This module patches DXVK's shared DxgiAdapter vtable in-place for the four
// GetDesc* slots that the adapter's linear COM vtable exposes, rewriting
// 0x10DE -> 0x1002 only for adapters identified as AMD under Wine/Proton
// (leaving genuine NVIDIA/Intel adapters on hybrid systems untouched).
//
// Ordering with game_vram_hook: dxgiVendorFixInstall runs BEFORE
// gameVramInstall in d3d11_proxy.cpp. game_vram_hook therefore chains on TOP of
// slot 8 (GetDesc), keeping _ReturnAddress() inside EliteDangerous64.exe for
// game_vram_hook while both game_vram_hook and the rest of the process see the
// real AMD vendor ID 0x1002.
#include <windows.h>
#include <d3d11.h>
#include <dxgi1_6.h>

#include <atomic>
#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

#include "dxgi_vendor_fix_hook.h"
#include "../common/config.h"
#include "../common/dxgi_vendor_fix.h"
#include "../common/game_build.h"
#include "../common/guard.h"
#include "../common/log.h"
#include "../common/runtime_profile.h"
#include "../common/vtable_hook.h"

namespace edvr {
namespace {

using GetDescFn = HRESULT(STDMETHODCALLTYPE*)(IDXGIAdapter*, DXGI_ADAPTER_DESC*);
using GetDesc1Fn = HRESULT(STDMETHODCALLTYPE*)(IDXGIAdapter1*, DXGI_ADAPTER_DESC1*);
using GetDesc2Fn = HRESULT(STDMETHODCALLTYPE*)(IDXGIAdapter2*, DXGI_ADAPTER_DESC2*);
using GetDesc3Fn = HRESULT(STDMETHODCALLTYPE*)(IDXGIAdapter4*, DXGI_ADAPTER_DESC3*);

constexpr UINT kMaxProbedAdapters = 16;

SRWLOCK g_lock = SRWLOCK_INIT;

struct ExclusiveLock {
    ExclusiveLock() { AcquireSRWLockExclusive(&g_lock); }
    ~ExclusiveLock() { ReleaseSRWLockExclusive(&g_lock); }
    ExclusiveLock(const ExclusiveLock&) = delete;
    ExclusiveLock& operator=(const ExclusiveLock&) = delete;
};

// Leaked on purpose in production (matches game_vram_hook.cpp: the vtable patch
// lives for the process lifetime). dxgiVendorFixResetForTest() uninstalls and
// deletes it cleanly between unit test cases.
VTableHook* g_hook = nullptr;
uint32_t g_slotMask = 0;

// Written by VTableHook::replace() before VTableHook::commit() publishes our
// thunks into the vtable. Read lock-free from the GetDesc* thunks.
void* g_realGetDesc = nullptr;
void* g_realGetDesc1 = nullptr;
void* g_realGetDesc2 = nullptr;
void* g_realGetDesc3 = nullptr;

bool g_installAttempted = false;
bool g_stoodDown = false;
std::atomic<bool> g_noteDone{false};
std::atomic<bool> g_firstRewriteLogged{false};

std::string adapterNameUtf8(const wchar_t (&description)[128]) {
    wchar_t safe[129] = {};
    dxgiVendorCopyDescription(description, safe);
    char buf[400] = {};
    const int n = WideCharToMultiByte(CP_UTF8, 0, safe, -1, buf, static_cast<int>(sizeof(buf) - 1),
                                      nullptr, nullptr);
    if (n <= 0) return "(unreadable)";
    for (char* c = buf; *c; ++c) {
        if (static_cast<unsigned char>(*c) < 0x20 || *c == '"') *c = '?';
    }
    return std::string(buf);
}

void noteRewrittenOnce(uint32_t deviceId, const wchar_t (&description)[128], const char* method) {
    if (g_firstRewriteLogged.exchange(true, std::memory_order_relaxed)) return;
    const std::string name = adapterNameUtf8(description);
    Log::get().note("amd vendor fix: first %s rewrite applied for \"%s\" (device=0x%04X): "
                    "vendor 0x10DE -> 0x1002.",
                    method, name.c_str(), static_cast<unsigned>(deviceId & 0xFFFFu));
}

HRESULT STDMETHODCALLTYPE hookedGetDesc(IDXGIAdapter* self, DXGI_ADAPTER_DESC* desc) {
    const auto real = reinterpret_cast<GetDescFn>(g_realGetDesc);
    if (!real) return E_FAIL;
    const HRESULT hr = real(self, desc);
    if (SUCCEEDED(hr) && desc && dxgiVendorUnspoofDesc(*desc, /*wine=*/true, /*enabled=*/true)) {
        noteRewrittenOnce(desc->DeviceId, desc->Description, "GetDesc");
    }
    return hr;
}

HRESULT STDMETHODCALLTYPE hookedGetDesc1(IDXGIAdapter1* self, DXGI_ADAPTER_DESC1* desc) {
    const auto real = reinterpret_cast<GetDesc1Fn>(g_realGetDesc1);
    if (!real) return E_FAIL;
    const HRESULT hr = real(self, desc);
    if (SUCCEEDED(hr) && desc && dxgiVendorUnspoofDesc(*desc, /*wine=*/true, /*enabled=*/true)) {
        noteRewrittenOnce(desc->DeviceId, desc->Description, "GetDesc1");
    }
    return hr;
}

HRESULT STDMETHODCALLTYPE hookedGetDesc2(IDXGIAdapter2* self, DXGI_ADAPTER_DESC2* desc) {
    const auto real = reinterpret_cast<GetDesc2Fn>(g_realGetDesc2);
    if (!real) return E_FAIL;
    const HRESULT hr = real(self, desc);
    if (SUCCEEDED(hr) && desc && dxgiVendorUnspoofDesc(*desc, /*wine=*/true, /*enabled=*/true)) {
        noteRewrittenOnce(desc->DeviceId, desc->Description, "GetDesc2");
    }
    return hr;
}

HRESULT STDMETHODCALLTYPE hookedGetDesc3(IDXGIAdapter4* self, DXGI_ADAPTER_DESC3* desc) {
    const auto real = reinterpret_cast<GetDesc3Fn>(g_realGetDesc3);
    if (!real) return E_FAIL;
    const HRESULT hr = real(self, desc);
    if (SUCCEEDED(hr) && desc && dxgiVendorUnspoofDesc(*desc, /*wine=*/true, /*enabled=*/true)) {
        noteRewrittenOnce(desc->DeviceId, desc->Description, "GetDesc3");
    }
    return hr;
}

bool supportsLinearInterface(IDXGIAdapter* obj, REFIID iid) {
    void* iface = nullptr;
    if (FAILED(obj->QueryInterface(iid, &iface)) || !iface) return false;
    const bool sameThis = (iface == static_cast<void*>(obj));
    static_cast<IUnknown*>(iface)->Release();
    return sameThis;
}

bool readAdapterVTable(IDXGIAdapter* obj, void*** outVTable) {
    if (!obj || !outVTable) return false;
    void** vt = nullptr;
    if (!guarded("dxgiVendorFix/read-vptr", [&] { vt = *reinterpret_cast<void***>(obj); })) {
        return false;
    }
    *outVTable = vt;
    return vt != nullptr;
}

bool pointerInSelfModule(void* p) {
    if (!p) return false;
    HMODULE self = nullptr;
    if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                                GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                            reinterpret_cast<LPCWSTR>(&pointerInSelfModule), &self) ||
        !self) {
        return false;
    }
    MEMORY_BASIC_INFORMATION mbi{};
    if (VirtualQuery(p, &mbi, sizeof(mbi)) != sizeof(mbi)) return false;
    return mbi.AllocationBase == static_cast<void*>(self);
}

DxgiVendorFixAttachResult attachAdapterLocked(IDXGIAdapter* obj, bool allowSlot8) {
    DxgiVendorFixAttachResult res;
    if (!obj) {
        res.failedStep = "adapter";
        return res;
    }
    void** vt = nullptr;
    if (!readAdapterVTable(obj, &vt)) {
        res.failedStep = "vptr";
        return res;
    }
    if (g_hook) {
        if (g_hook->originalVTable() == vt) {
            res.installed = true;
            res.alreadyInstalled = true;
            res.slotMask = g_slotMask;
            return res;
        }
        res.failedStep = "different-vtable";
        return res;
    }

    const bool hasDesc1 = supportsLinearInterface(obj, __uuidof(IDXGIAdapter1));
    const bool hasDesc2 = supportsLinearInterface(obj, __uuidof(IDXGIAdapter2));
    const bool hasDesc3 = supportsLinearInterface(obj, __uuidof(IDXGIAdapter4));

    auto* hook = new VTableHook();
    if (!hook->attach(obj, 64)) {
        delete hook;
        res.failedStep = "attach";
        return res;
    }

    uint32_t mask = 0;
    const auto stage = [&](size_t slot, void* replacement, void** origOut, uint32_t bit) -> bool {
        if (slot >= hook->executablePrefix()) return true;
        if (!hook->replace(slot, replacement, origOut)) return false;
        mask |= bit;
        return true;
    };

    bool staged = true;
    if (allowSlot8) {
        staged = staged && stage(kDxgiAdapterGetDescSlot, reinterpret_cast<void*>(&hookedGetDesc),
                                 &g_realGetDesc, kDxgiVendorSlotBitGetDesc);
    }
    if (hasDesc1) {
        staged = staged && stage(kDxgiAdapterGetDesc1Slot, reinterpret_cast<void*>(&hookedGetDesc1),
                                 &g_realGetDesc1, kDxgiVendorSlotBitGetDesc1);
    }
    if (hasDesc2) {
        staged = staged && stage(kDxgiAdapterGetDesc2Slot, reinterpret_cast<void*>(&hookedGetDesc2),
                                 &g_realGetDesc2, kDxgiVendorSlotBitGetDesc2);
    }
    if (hasDesc3) {
        staged = staged && stage(kDxgiAdapterGetDesc3Slot, reinterpret_cast<void*>(&hookedGetDesc3),
                                 &g_realGetDesc3, kDxgiVendorSlotBitGetDesc3);
    }

    if (!staged || mask == 0) {
        delete hook;
        res.failedStep = mask == 0 ? "no-slots" : "replace";
        return res;
    }
    if (!hook->commit()) {
        delete hook;
        res.failedStep = "commit";
        return res;
    }

    g_hook = hook;
    g_slotMask = mask;
    res.installed = true;
    res.slotMask = mask;
    return res;
}

bool readSpoofedDesc(IDXGIAdapter* adapter, bool wine, DXGI_ADAPTER_DESC& descOut, bool& isSpoofedOut,
                     bool& isRealAmdOut) {
    descOut = {};
    isSpoofedOut = false;
    isRealAmdOut = false;
    if (!adapter || FAILED(adapter->GetDesc(&descOut))) return false;
    wchar_t safe[129] = {};
    dxgiVendorCopyDescription(descOut.Description, safe);
    isSpoofedOut = dxgiVendorIsSpoofedAmd(descOut.VendorId, descOut.DeviceId, safe, wine);
    isRealAmdOut = dxgiVendorIsRealAmd(descOut.VendorId);
    return true;
}

void logInstalled(const DXGI_ADAPTER_DESC& desc, const char* source, uint32_t slotMask,
                  bool skippedSlot8) {
    char owner[MAX_PATH] = {};
    void* sampleOrig = nullptr;
    if (slotMask & kDxgiVendorSlotBitGetDesc) sampleOrig = g_realGetDesc;
    else if (slotMask & kDxgiVendorSlotBitGetDesc1) sampleOrig = g_realGetDesc1;
    else if (slotMask & kDxgiVendorSlotBitGetDesc2) sampleOrig = g_realGetDesc2;
    else if (slotMask & kDxgiVendorSlotBitGetDesc3) sampleOrig = g_realGetDesc3;
    const char* ownerName = sampleOrig ? vtableOwnerModuleName(sampleOrig, owner, sizeof(owner)) : "(none)";
    const std::string name = adapterNameUtf8(desc.Description);
    const std::string slots = dxgiVendorFormatSlotMask(slotMask);
    Log::get().note(
        "amd vendor fix: installed for \"%s\" (device=0x%04X, adapter=%s, slots=[%s], target=%s); "
        "restoring DXVK's spoofed vendor 0x10DE -> 0x1002 for AMD GPUs under Wine/Proton%s. "
        "Set advanced.amd_vendor_fix = off in %s if this causes shader issues.",
        name.c_str(), static_cast<unsigned>(desc.DeviceId & 0xFFFFu), source, slots.c_str(),
        ownerName, skippedSlot8 ? " (slot 8 kept for game_vram)" : "", Config::get().iniName());
}

}  // namespace

// Wine answers wine_get_version from ntdll; Windows does not export it.
bool underWine() {
    const HMODULE ntdll = GetModuleHandleW(L"ntdll.dll");
    return ntdll != nullptr && GetProcAddress(ntdll, "wine_get_version") != nullptr;
}

DxgiVendorFixAttachResult dxgiVendorFixAttachAdapter(IDXGIAdapter* adapter, bool allowSlot8) {
    ExclusiveLock lock;
    return attachAdapterLocked(adapter, allowSlot8);
}

void dxgiVendorFixResetForTest() {
    ExclusiveLock lock;
    if (g_hook) {
        g_hook->uninstall();
        delete g_hook;
        g_hook = nullptr;
    }
    g_slotMask = 0;
    g_realGetDesc = nullptr;
    g_realGetDesc1 = nullptr;
    g_realGetDesc2 = nullptr;
    g_realGetDesc3 = nullptr;
    g_installAttempted = false;
    g_stoodDown = false;
    g_noteDone.store(false, std::memory_order_release);
    g_firstRewriteLogged.store(false, std::memory_order_release);
}

void dxgiVendorFixInstallForHost(IDXGIAdapter* adapter, bool wine) {
    if (!wine) return;

    ExclusiveLock lock;
    if (g_installAttempted) return;
    g_installAttempted = true;

    if (!runtimeFeaturesAllowed()) {
        g_stoodDown = true;
        Log::get().note("amd vendor fix: not installed, the %s profile forwards only; "
                        "adapter vendor IDs stay untouched.",
                        runtimeProfileName());
        return;
    }
    if (!gameBuildKnown() && !gameBuildUnknown()) {
        g_stoodDown = true;
        Log::get().note("amd vendor fix: not installed, %s.", gameBuildText());
        return;
    }

    if (!Config::get().getBool("advanced.amd_vendor_fix", true)) {
        g_stoodDown = true;
        Log::get().note("amd vendor fix: off (advanced.amd_vendor_fix = off) -- "
                        "adapter vendor IDs stay as reported by DXVK.");
        return;
    }

    IDXGIFactory1* factory = nullptr;
    std::vector<IDXGIAdapter*> ownedAdapters;
    auto releaseOwned = [&] {
        for (IDXGIAdapter* a : ownedAdapters) {
            if (a) a->Release();
        }
        ownedAdapters.clear();
        if (factory) {
            factory->Release();
            factory = nullptr;
        }
    };

    const char* adapterSource = adapter ? "passed by the game" : "enumerated";
    IDXGIAdapter* spoofedAdapter = nullptr;
    DXGI_ADAPTER_DESC spoofedDesc{};
    bool sawRealAmd = false;
    DXGI_ADAPTER_DESC realAmdDesc{};
    const char* probeFailure = nullptr;

    if (adapter) {
        DXGI_ADAPTER_DESC d{};
        bool isSpoofed = false;
        bool isRealAmd = false;
        if (!readSpoofedDesc(adapter, wine, d, isSpoofed, isRealAmd)) {
            probeFailure = "GetDesc";
        } else if (isSpoofed) {
            spoofedAdapter = adapter;
            spoofedDesc = d;
        } else if (isRealAmd) {
            sawRealAmd = true;
            realAmdDesc = d;
        }
    } else {
        // Resolved at run time so d3d11.dll carries no static import on dxgi.dll (matches game_vram_hook.cpp).
        using CreateFactoryFn = HRESULT(WINAPI*)(REFIID, void**);
        HMODULE dxgi = GetModuleHandleW(L"dxgi.dll");
        if (!dxgi) dxgi = LoadLibraryW(L"dxgi.dll");
        const auto createFactory =
            dxgi ? reinterpret_cast<CreateFactoryFn>(GetProcAddress(dxgi, "CreateDXGIFactory1")) : nullptr;
        if (!createFactory ||
            FAILED(createFactory(__uuidof(IDXGIFactory1), reinterpret_cast<void**>(&factory))) || !factory) {
            probeFailure = "factory";
        } else {
            for (UINT i = 0; i < kMaxProbedAdapters; ++i) {
                IDXGIAdapter* probe = nullptr;
                if (FAILED(factory->EnumAdapters(i, &probe)) || !probe) break;
                ownedAdapters.push_back(probe);
                DXGI_ADAPTER_DESC d{};
                bool isSpoofed = false;
                bool isRealAmd = false;
                if (!readSpoofedDesc(probe, wine, d, isSpoofed, isRealAmd)) continue;
                if (isSpoofed && !spoofedAdapter) {
                    spoofedAdapter = probe;
                    spoofedDesc = d;
                } else if (isRealAmd && !sawRealAmd) {
                    sawRealAmd = true;
                    realAmdDesc = d;
                }
            }
            if (ownedAdapters.empty()) probeFailure = "adapter";
        }
    }

    if (spoofedAdapter) {
        const DxgiVendorFixAttachResult res = attachAdapterLocked(spoofedAdapter, /*allowSlot8=*/true);
        if (res.installed) {
            logInstalled(spoofedDesc, adapterSource, res.slotMask, /*skippedSlot8=*/false);
        } else {
            Log::get().note("amd vendor fix: failed to install (%s); adapter vendor IDs stay as reported by DXVK.",
                            res.failedStep ? res.failedStep : "unknown");
        }
        releaseOwned();
        return;
    }

    if (probeFailure) {
        Log::get().note("amd vendor fix: pre-device adapter probe failed (%s); will check the created device's adapter.",
                        probeFailure);
    } else if (sawRealAmd) {
        const std::string name = adapterNameUtf8(realAmdDesc.Description);
        Log::get().note("amd vendor fix: adapter \"%s\" already reports vendor=0x%04X (device=0x%04X); no hook needed.",
                        name.c_str(), static_cast<unsigned>(realAmdDesc.VendorId & 0xFFFFu),
                        static_cast<unsigned>(realAmdDesc.DeviceId & 0xFFFFu));
    }
    releaseOwned();
}

static void noteAdapterInternal(IDXGIAdapter* adapter, bool wine, bool allowSlot8, bool checkSelfSlot8) {
    if (!adapter || !wine) return;
    if (g_noteDone.load(std::memory_order_acquire)) return;

    ExclusiveLock lock;
    if (g_noteDone.load(std::memory_order_relaxed) || !g_installAttempted || g_stoodDown) return;
    g_noteDone.store(true, std::memory_order_release);

    void** vt = nullptr;
    if (!readAdapterVTable(adapter, &vt)) return;

    if (g_hook) {
        if (g_hook->originalVTable() == vt) return;
        DXGI_ADAPTER_DESC d{};
        bool isSpoofed = false;
        bool isRealAmd = false;
        if (readSpoofedDesc(adapter, wine, d, isSpoofed, isRealAmd) && isSpoofed) {
            const std::string name = adapterNameUtf8(d.Description);
            Log::get().note("amd vendor fix: device adapter \"%s\" (device=0x%04X) uses a different vtable than "
                            "the hooked adapter and still reports spoofed vendor=0x10DE.",
                            name.c_str(), static_cast<unsigned>(d.DeviceId & 0xFFFFu));
        }
        return;
    }

    DXGI_ADAPTER_DESC d{};
    bool isSpoofed = false;
    bool isRealAmd = false;
    if (!readSpoofedDesc(adapter, wine, d, isSpoofed, isRealAmd) || !isSpoofed) return;

    bool effectiveAllowSlot8 = allowSlot8;
    if (effectiveAllowSlot8 && checkSelfSlot8) {
        // Never stack above game_vram_hook on slot 8: game_vram_hook inspects
        // _ReturnAddress() to distinguish EliteDangerous64.exe from other callers.
        const size_t execLen = probeVTableLength(vt, 64);
        if (kDxgiAdapterGetDescSlot < execLen &&
            pointerInSelfModule(vt[kDxgiAdapterGetDescSlot])) {
            effectiveAllowSlot8 = false;
        }
    }

    const DxgiVendorFixAttachResult res = attachAdapterLocked(adapter, effectiveAllowSlot8);
    if (res.installed) {
        logInstalled(d, "device", res.slotMask, !effectiveAllowSlot8);
    } else {
        Log::get().note("amd vendor fix: failed to install on device adapter (%s).",
                        res.failedStep ? res.failedStep : "unknown");
    }
}

void dxgiVendorFixNoteAdapterForHost(IDXGIAdapter* adapter, bool wine, bool allowSlot8) {
    noteAdapterInternal(adapter, wine, allowSlot8, /*checkSelfSlot8=*/false);
}

void dxgiVendorFixInstall(IDXGIAdapter* adapter) {
    dxgiVendorFixInstallForHost(adapter, underWine());
}

void dxgiVendorFixNoteDevice(ID3D11Device* device) {
    if (!device || !underWine() || g_noteDone.load(std::memory_order_acquire)) return;
    IDXGIDevice* dxgi = nullptr;
    if (FAILED(device->QueryInterface(__uuidof(IDXGIDevice), reinterpret_cast<void**>(&dxgi))) || !dxgi) {
        return;
    }
    IDXGIAdapter* adapter = nullptr;
    if (SUCCEEDED(dxgi->GetAdapter(&adapter)) && adapter) {
        noteAdapterInternal(adapter, /*wine=*/true, /*allowSlot8=*/true, /*checkSelfSlot8=*/true);
        adapter->Release();
    }
    dxgi->Release();
}

}  // namespace edvr
