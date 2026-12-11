// Rig for advanced.amd_vendor_fix (src\common\dxgi_vendor_fix.h,
// src\d3d11\dxgi_vendor_fix_hook.{h,cpp}):
//
//   D1  Pure decision helpers: dxgiVendorIsSpoofedAmd, dxgiVendorIsRealAmd,
//       dxgiVendorUnspoof, dxgiVendorUnspoofDesc, bounded Description copy,
//       slot-mask formatting, and residual spoof warning text.
//   D2  Real COM vtable patching on linear IDXGIAdapter4 (slots 8, 10, 11, 18):
//       pre-hook baseline returns 0x10DE, hook rewrites spoofed AMD and 0x1586
//       to 0x1002 while leaving shared-vtable NVIDIA 0x10DE and real AMD
//       0x1002 intact, handles null output pointers, is idempotent on double
//       attach, refuses a second distinct vtable, and restores cleanly.
//   D3  Partial-interface (IDXGIAdapter1-only) and non-linear tear-off QI
//       safety: never patches slots past the supported interface or onto a
//       different subobject's vtable.
//   D4  Slot-8 stacking with game_vram_hook: installing dxgiVendorFix before a
//       simulated game_vram_hook preserves the caller's _ReturnAddress() in
//       the upper hook while letting both hooks transform the description.
//   D5  Policy gates (native Windows, Passthrough/Invalid profiles, non-game
//       process, advanced.amd_vendor_fix = off, flat and VR profiles, real AMD,
//       NVIDIA, and noteAdapter fallback with allowSlot8 = false).
//
//   dxgi_vendor_fix_test.exe --dry-run    touches nothing
//   dxgi_vendor_fix_test.exe --self-test  runs D1..D5
#include <windows.h>
#include <dxgi1_6.h>
#include <intrin.h>

#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <cwchar>
#include <string>

#include "../../src/common/config.h"
#include "../../src/common/dxgi_vendor_fix.h"
#include "../../src/common/game_build.h"
#include "../../src/common/runtime_profile.h"
#include "../../src/common/vtable_hook.h"
#include "../../src/d3d11/dxgi_vendor_fix_hook.h"

namespace {

bool g_stubGameKnown = true;
bool g_stubGameUnknown = false;

}  // namespace

// Controlled game_build.h stubs so this rig can test both game and non-game
// process gates without linking game_signatures.inc.
namespace edvr {
bool gameBuildKnown() noexcept { return g_stubGameKnown; }
bool gameBuildUnknown() noexcept { return g_stubGameUnknown; }
const char* gameBuildText() noexcept {
    if (g_stubGameKnown) return "build 337337";
    if (g_stubGameUnknown) return "unknown build";
    return "not the game (the process is dxgi_vendor_fix_test.exe)";
}
}  // namespace edvr

namespace {

unsigned g_checks = 0;
unsigned g_failures = 0;

void check(bool ok, const char* label) {
    ++g_checks;
    if (!ok) {
        ++g_failures;
        std::printf("FAIL: %s\n", label);
    }
}

DXGI_ADAPTER_DESC3 makeDesc3(uint32_t vendorId, uint32_t deviceId, const wchar_t* name,
                             uint64_t dedicatedVram, LONG luidHigh, DWORD luidLow) {
    DXGI_ADAPTER_DESC3 d{};
    if (name) {
        wcsncpy_s(d.Description, name, _TRUNCATE);
    }
    d.VendorId = vendorId;
    d.DeviceId = deviceId;
    d.SubSysId = 0x12345678u;
    d.Revision = 0xC1u;
    d.DedicatedVideoMemory = static_cast<SIZE_T>(dedicatedVram);
    d.DedicatedSystemMemory = 0;
    d.SharedSystemMemory = static_cast<SIZE_T>(8ull * 1024ull * 1024ull * 1024ull);
    d.AdapterLuid.HighPart = luidHigh;
    d.AdapterLuid.LowPart = luidLow;
    d.Flags = DXGI_ADAPTER_FLAG3_SUPPORT_MONITORED_FENCES;
    d.GraphicsPreemptionGranularity = DXGI_GRAPHICS_PREEMPTION_PRIMITIVE_BOUNDARY;
    d.ComputePreemptionGranularity = DXGI_COMPUTE_PREEMPTION_DISPATCH_BOUNDARY;
    return d;
}

// Synthetic linear IDXGIAdapter4 implementation mirroring DXVK's DxgiAdapter:
// all four GetDesc* methods read directly from m_desc, and QueryInterface
// returns `this` for IDXGIAdapter..IDXGIAdapter4.
class FakeDxgiAdapter4 : public IDXGIAdapter4 {
public:
    explicit FakeDxgiAdapter4(const DXGI_ADAPTER_DESC3& d) : m_desc(d) {}
    virtual ~FakeDxgiAdapter4() = default;

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) override {
        if (!ppv) return E_POINTER;
        *ppv = nullptr;
        if (riid == __uuidof(IUnknown) || riid == __uuidof(IDXGIObject) ||
            riid == __uuidof(IDXGIAdapter) || riid == __uuidof(IDXGIAdapter1) ||
            riid == __uuidof(IDXGIAdapter2) || riid == __uuidof(IDXGIAdapter3) ||
            riid == __uuidof(IDXGIAdapter4)) {
            AddRef();
            *ppv = static_cast<IDXGIAdapter4*>(this);
            return S_OK;
        }
        return E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return ++m_refs; }
    ULONG STDMETHODCALLTYPE Release() override { return --m_refs; }

    HRESULT STDMETHODCALLTYPE SetPrivateData(REFGUID, UINT, const void*) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE SetPrivateDataInterface(REFGUID, const IUnknown*) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE GetPrivateData(REFGUID, UINT*, void*) override { return DXGI_ERROR_NOT_FOUND; }
    HRESULT STDMETHODCALLTYPE GetParent(REFIID, void**) override { return E_NOINTERFACE; }
    HRESULT STDMETHODCALLTYPE EnumOutputs(UINT, IDXGIOutput**) override { return DXGI_ERROR_NOT_FOUND; }

    HRESULT STDMETHODCALLTYPE GetDesc(DXGI_ADAPTER_DESC* pDesc) override {
        if (!pDesc) return E_INVALIDARG;
        std::memcpy(pDesc->Description, m_desc.Description, sizeof(pDesc->Description));
        pDesc->VendorId = m_desc.VendorId;
        pDesc->DeviceId = m_desc.DeviceId;
        pDesc->SubSysId = m_desc.SubSysId;
        pDesc->Revision = m_desc.Revision;
        pDesc->DedicatedVideoMemory = m_desc.DedicatedVideoMemory;
        pDesc->DedicatedSystemMemory = m_desc.DedicatedSystemMemory;
        pDesc->SharedSystemMemory = m_desc.SharedSystemMemory;
        pDesc->AdapterLuid = m_desc.AdapterLuid;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE CheckInterfaceSupport(REFGUID, LARGE_INTEGER*) override {
        return DXGI_ERROR_UNSUPPORTED;
    }
    HRESULT STDMETHODCALLTYPE GetDesc1(DXGI_ADAPTER_DESC1* pDesc) override {
        if (!pDesc) return E_INVALIDARG;
        std::memcpy(pDesc->Description, m_desc.Description, sizeof(pDesc->Description));
        pDesc->VendorId = m_desc.VendorId;
        pDesc->DeviceId = m_desc.DeviceId;
        pDesc->SubSysId = m_desc.SubSysId;
        pDesc->Revision = m_desc.Revision;
        pDesc->DedicatedVideoMemory = m_desc.DedicatedVideoMemory;
        pDesc->DedicatedSystemMemory = m_desc.DedicatedSystemMemory;
        pDesc->SharedSystemMemory = m_desc.SharedSystemMemory;
        pDesc->AdapterLuid = m_desc.AdapterLuid;
        pDesc->Flags = static_cast<UINT>(m_desc.Flags);
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE GetDesc2(DXGI_ADAPTER_DESC2* pDesc) override {
        if (!pDesc) return E_INVALIDARG;
        std::memcpy(pDesc->Description, m_desc.Description, sizeof(pDesc->Description));
        pDesc->VendorId = m_desc.VendorId;
        pDesc->DeviceId = m_desc.DeviceId;
        pDesc->SubSysId = m_desc.SubSysId;
        pDesc->Revision = m_desc.Revision;
        pDesc->DedicatedVideoMemory = m_desc.DedicatedVideoMemory;
        pDesc->DedicatedSystemMemory = m_desc.DedicatedSystemMemory;
        pDesc->SharedSystemMemory = m_desc.SharedSystemMemory;
        pDesc->AdapterLuid = m_desc.AdapterLuid;
        pDesc->Flags = static_cast<UINT>(m_desc.Flags);
        pDesc->GraphicsPreemptionGranularity = m_desc.GraphicsPreemptionGranularity;
        pDesc->ComputePreemptionGranularity = m_desc.ComputePreemptionGranularity;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE RegisterHardwareContentProtectionTeardownStatusEvent(HANDLE, DWORD*) override {
        return E_NOTIMPL;
    }
    void STDMETHODCALLTYPE UnregisterHardwareContentProtectionTeardownStatus(DWORD) override {}
    HRESULT STDMETHODCALLTYPE QueryVideoMemoryInfo(UINT, DXGI_MEMORY_SEGMENT_GROUP,
                                                   DXGI_QUERY_VIDEO_MEMORY_INFO*) override {
        return E_NOTIMPL;
    }
    HRESULT STDMETHODCALLTYPE SetVideoMemoryReservation(UINT, DXGI_MEMORY_SEGMENT_GROUP, UINT64) override {
        return E_NOTIMPL;
    }
    HRESULT STDMETHODCALLTYPE RegisterVideoMemoryBudgetChangeNotificationEvent(HANDLE, DWORD*) override {
        return E_NOTIMPL;
    }
    void STDMETHODCALLTYPE UnregisterVideoMemoryBudgetChangeNotification(DWORD) override {}
    HRESULT STDMETHODCALLTYPE GetDesc3(DXGI_ADAPTER_DESC3* pDesc) override {
        if (!pDesc) return E_INVALIDARG;
        *pDesc = m_desc;
        return S_OK;
    }

private:
    DXGI_ADAPTER_DESC3 m_desc;
    std::atomic<ULONG> m_refs{1};
};

// Older IDXGIAdapter1-only adapter (11 COM methods; QI for IDXGIAdapter2/4 fails).
class FakeDxgiAdapter1Only : public IDXGIAdapter1 {
public:
    explicit FakeDxgiAdapter1Only(const DXGI_ADAPTER_DESC3& d) : m_desc(d) {}
    virtual ~FakeDxgiAdapter1Only() = default;

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) override {
        if (!ppv) return E_POINTER;
        *ppv = nullptr;
        if (riid == __uuidof(IUnknown) || riid == __uuidof(IDXGIObject) ||
            riid == __uuidof(IDXGIAdapter) || riid == __uuidof(IDXGIAdapter1)) {
            AddRef();
            *ppv = static_cast<IDXGIAdapter1*>(this);
            return S_OK;
        }
        return E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return ++m_refs; }
    ULONG STDMETHODCALLTYPE Release() override { return --m_refs; }
    HRESULT STDMETHODCALLTYPE SetPrivateData(REFGUID, UINT, const void*) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE SetPrivateDataInterface(REFGUID, const IUnknown*) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE GetPrivateData(REFGUID, UINT*, void*) override { return DXGI_ERROR_NOT_FOUND; }
    HRESULT STDMETHODCALLTYPE GetParent(REFIID, void**) override { return E_NOINTERFACE; }
    HRESULT STDMETHODCALLTYPE EnumOutputs(UINT, IDXGIOutput**) override { return DXGI_ERROR_NOT_FOUND; }
    HRESULT STDMETHODCALLTYPE GetDesc(DXGI_ADAPTER_DESC* pDesc) override {
        if (!pDesc) return E_INVALIDARG;
        std::memcpy(pDesc->Description, m_desc.Description, sizeof(pDesc->Description));
        pDesc->VendorId = m_desc.VendorId;
        pDesc->DeviceId = m_desc.DeviceId;
        pDesc->AdapterLuid = m_desc.AdapterLuid;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE CheckInterfaceSupport(REFGUID, LARGE_INTEGER*) override {
        return DXGI_ERROR_UNSUPPORTED;
    }
    HRESULT STDMETHODCALLTYPE GetDesc1(DXGI_ADAPTER_DESC1* pDesc) override {
        if (!pDesc) return E_INVALIDARG;
        std::memcpy(pDesc->Description, m_desc.Description, sizeof(pDesc->Description));
        pDesc->VendorId = m_desc.VendorId;
        pDesc->DeviceId = m_desc.DeviceId;
        pDesc->AdapterLuid = m_desc.AdapterLuid;
        pDesc->Flags = static_cast<UINT>(m_desc.Flags);
        return S_OK;
    }

private:
    DXGI_ADAPTER_DESC3 m_desc;
    std::atomic<ULONG> m_refs{1};
};

// Tear-off adapter where QueryInterface(IDXGIAdapter1) returns a separate
// subobject pointer (iface != obj). The hook must only patch slot 8 on `obj`.
class FakeTearOffAdapter : public IDXGIAdapter {
public:
    explicit FakeTearOffAdapter(const DXGI_ADAPTER_DESC3& d) : m_desc(d), m_sub(d) {}
    virtual ~FakeTearOffAdapter() = default;

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) override {
        if (!ppv) return E_POINTER;
        *ppv = nullptr;
        if (riid == __uuidof(IUnknown) || riid == __uuidof(IDXGIObject) || riid == __uuidof(IDXGIAdapter)) {
            AddRef();
            *ppv = static_cast<IDXGIAdapter*>(this);
            return S_OK;
        }
        if (riid == __uuidof(IDXGIAdapter1)) {
            m_sub.AddRef();
            *ppv = static_cast<IDXGIAdapter1*>(&m_sub);
            return S_OK;
        }
        return E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return ++m_refs; }
    ULONG STDMETHODCALLTYPE Release() override { return --m_refs; }
    HRESULT STDMETHODCALLTYPE SetPrivateData(REFGUID, UINT, const void*) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE SetPrivateDataInterface(REFGUID, const IUnknown*) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE GetPrivateData(REFGUID, UINT*, void*) override { return DXGI_ERROR_NOT_FOUND; }
    HRESULT STDMETHODCALLTYPE GetParent(REFIID, void**) override { return E_NOINTERFACE; }
    HRESULT STDMETHODCALLTYPE EnumOutputs(UINT, IDXGIOutput**) override { return DXGI_ERROR_NOT_FOUND; }
    HRESULT STDMETHODCALLTYPE GetDesc(DXGI_ADAPTER_DESC* pDesc) override {
        if (!pDesc) return E_INVALIDARG;
        std::memcpy(pDesc->Description, m_desc.Description, sizeof(pDesc->Description));
        pDesc->VendorId = m_desc.VendorId;
        pDesc->DeviceId = m_desc.DeviceId;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE CheckInterfaceSupport(REFGUID, LARGE_INTEGER*) override {
        return DXGI_ERROR_UNSUPPORTED;
    }

private:
    DXGI_ADAPTER_DESC3 m_desc;
    FakeDxgiAdapter1Only m_sub;
    std::atomic<ULONG> m_refs{1};
};

// ---- D1: Pure decision helpers ----

void pureCases() {
    check(edvr::dxgiVendorIsSpoofedAmd(0x10DEu, 0x7550u, L"AMD Radeon RX 9070 XT", true),
          "D1 Wine + 0x10DE + Radeon RX 9070 XT is spoofed AMD");
    check(edvr::dxgiVendorIsSpoofedAmd(0x10DEu, 0x744Cu, L"Radeon RX 7900 XTX", true),
          "D1 Wine + 0x10DE + Radeon RX 7900 XTX is spoofed AMD");
    check(edvr::dxgiVendorIsSpoofedAmd(0x10DEu, 0x1586u, L"NVIDIA GeForce RTX 4090", true),
          "D1 Wine + 0x10DE + 0x1586 (Radeon 8060S) is spoofed AMD even with NVIDIA description");
    check(!edvr::dxgiVendorIsSpoofedAmd(0x10DEu, 0x7550u, L"AMD Radeon RX 9070 XT", false),
          "D1 native Windows is never treated as DXVK spoofed");
    check(!edvr::dxgiVendorIsSpoofedAmd(0x10DEu, 0x2684u, L"NVIDIA GeForce RTX 4090", true),
          "D1 genuine NVIDIA under Wine is not spoofed AMD");
    check(!edvr::dxgiVendorIsSpoofedAmd(0x10DEu, 0x1234u, nullptr, true),
          "D1 null description with 0x10DE is not spoofed AMD");
    check(!edvr::dxgiVendorIsSpoofedAmd(0x8086u, 0x56A0u, L"Intel(R) Arc(TM) A770 Graphics", true),
          "D1 Intel under Wine is not spoofed AMD");
    check(!edvr::dxgiVendorIsSpoofedAmd(0x1002u, 0x7550u, L"AMD Radeon RX 9070 XT", true),
          "D1 AMD already reporting 0x1002 is not spoofed");
    check(!edvr::dxgiVendorIsSpoofedAmd(0x1022u, 0x7550u, L"AMD Radeon RX 9070 XT", true),
          "D1 AMD reporting legacy 0x1022 is not spoofed");
    check(edvr::dxgiVendorIsRealAmd(0x1002u) && edvr::dxgiVendorIsRealAmd(0x1022u) &&
              !edvr::dxgiVendorIsRealAmd(0x10DEu),
          "D1 dxgiVendorIsRealAmd recognises 0x1002 and 0x1022 only");

    uint32_t v = 0x10DEu;
    check(edvr::dxgiVendorUnspoof(v, 0x7550u, L"AMD Radeon RX 9070 XT", true, true) && v == 0x1002u,
          "D1 unspoof rewrites 0x10DE -> 0x1002 when enabled under Wine");
    v = 0x10DEu;
    check(!edvr::dxgiVendorUnspoof(v, 0x7550u, L"AMD Radeon RX 9070 XT", true, false) && v == 0x10DEu,
          "D1 unspoof leaves 0x10DE untouched when disabled");
    v = 0x10DEu;
    check(!edvr::dxgiVendorUnspoof(v, 0x2684u, L"NVIDIA GeForce RTX 4090", true, true) && v == 0x10DEu,
          "D1 unspoof leaves genuine NVIDIA untouched");

    // Non-NUL-terminated 128-wchar Description must copy safely without overread.
    DXGI_ADAPTER_DESC raw{};
    for (size_t i = 0; i < 128; ++i) raw.Description[i] = L'x';
    raw.Description[0] = L'A';
    raw.Description[1] = L'M';
    raw.Description[2] = L'D';
    raw.VendorId = 0x10DEu;
    raw.DeviceId = 0x7550u;
    check(edvr::dxgiVendorUnspoofDesc(raw, true, true) && raw.VendorId == 0x1002u,
          "D1 dxgiVendorUnspoofDesc safely handles non-NUL-terminated Description[128]");

    check(edvr::dxgiVendorFormatSlotMask(edvr::kDxgiVendorSlotMaskAll) ==
              "GetDesc(8), GetDesc1(10), GetDesc2(11), GetDesc3(18)",
          "D1 slot mask formatting names all four slots");
    check(edvr::dxgiVendorFormatSlotMask(0) == "none", "D1 zero slot mask formats as none");

    const std::string warn = edvr::dxgiVendorSpoofWarning(0x10DEu, 0x7550u, L"AMD Radeon RX 9070 XT", true);
    check(!warn.empty() && warn.find("advanced.amd_vendor_fix") != std::string::npos &&
              warn.find("0x1002") != std::string::npos,
          "D1 spoof warning names advanced.amd_vendor_fix and 0x1002");
    check(edvr::dxgiVendorSpoofWarning(0x1002u, 0x7550u, L"AMD Radeon RX 9070 XT", true).empty(),
          "D1 spoof warning is empty once vendor is 0x1002");
    check(edvr::dxgiVendorSpoofWarning(0x10DEu, 0x7550u, L"AMD Radeon RX 9070 XT", false).empty(),
          "D1 spoof warning is empty on native Windows");
}

// ---- D2: Linear IDXGIAdapter4 COM vtable hook ----

// Non-inlined COM interface dispatch helpers so MSVC /O2 always goes through
// the object's vtable rather than devirtualizing calls on local concrete types.
__declspec(noinline) HRESULT callGetDesc(IDXGIAdapter* adapter, DXGI_ADAPTER_DESC* d) {
    return adapter->GetDesc(d);
}
__declspec(noinline) HRESULT callGetDesc1(IDXGIAdapter1* adapter, DXGI_ADAPTER_DESC1* d) {
    return adapter->GetDesc1(d);
}
__declspec(noinline) HRESULT callGetDesc2(IDXGIAdapter2* adapter, DXGI_ADAPTER_DESC2* d) {
    return adapter->GetDesc2(d);
}
__declspec(noinline) HRESULT callGetDesc3(IDXGIAdapter4* adapter, DXGI_ADAPTER_DESC3* d) {
    return adapter->GetDesc3(d);
}

void verifyAllFourVendor(IDXGIAdapter4* adapter, uint32_t expectVendor, const char* tag) {
    DXGI_ADAPTER_DESC d0{};
    DXGI_ADAPTER_DESC1 d1{};
    DXGI_ADAPTER_DESC2 d2{};
    DXGI_ADAPTER_DESC3 d3{};
    const bool ok = SUCCEEDED(callGetDesc(adapter, &d0)) && SUCCEEDED(callGetDesc1(adapter, &d1)) &&
                    SUCCEEDED(callGetDesc2(adapter, &d2)) && SUCCEEDED(callGetDesc3(adapter, &d3)) &&
                    d0.VendorId == expectVendor && d1.VendorId == expectVendor &&
                    d2.VendorId == expectVendor && d3.VendorId == expectVendor;
    check(ok, tag);
}

void vtableHookCases() {
    edvr::dxgiVendorFixResetForTest();

    constexpr uint64_t kVram16G = 16ull * 1024ull * 1024ull * 1024ull;
    FakeDxgiAdapter4 amdSpoofed(makeDesc3(0x10DEu, 0x7550u, L"AMD Radeon RX 9070 XT", kVram16G, 0, 0x1111u));
    FakeDxgiAdapter4 nvidiaReal(makeDesc3(0x10DEu, 0x2684u, L"NVIDIA GeForce RTX 4090", kVram16G, 0, 0x2222u));
    FakeDxgiAdapter4 radeon8060(makeDesc3(0x10DEu, 0x1586u, L"NVIDIA GeForce RTX 4090", kVram16G, 0, 0x3333u));
    FakeDxgiAdapter4 amdReal(makeDesc3(0x1002u, 0x744Cu, L"AMD Radeon RX 7900 XTX", kVram16G, 0, 0x4444u));

    // Pre-hook baseline: all four methods report DXVK's spoofed 0x10DE.
    verifyAllFourVendor(&amdSpoofed, 0x10DEu, "D2 pre-hook spoofed AMD returns 0x10DE on GetDesc..GetDesc3");
    verifyAllFourVendor(&radeon8060, 0x10DEu, "D2 pre-hook spoofed 0x1586 returns 0x10DE on GetDesc..GetDesc3");

    const edvr::DxgiVendorFixAttachResult first = edvr::dxgiVendorFixAttachAdapter(&amdSpoofed);
    check(first.installed && !first.alreadyInstalled && first.slotMask == edvr::kDxgiVendorSlotMaskAll,
          "D2 attach patches all four slots (8, 10, 11, 18) on linear IDXGIAdapter4");

    verifyAllFourVendor(&amdSpoofed, 0x1002u, "D2 hooked spoofed AMD returns 0x1002 on GetDesc..GetDesc3");
    verifyAllFourVendor(&nvidiaReal, 0x10DEu, "D2 shared-vtable genuine NVIDIA stays 0x10DE on GetDesc..GetDesc3");
    verifyAllFourVendor(&radeon8060, 0x1002u, "D2 shared-vtable spoofed 0x1586 returns 0x1002 on GetDesc..GetDesc3");
    verifyAllFourVendor(&amdReal, 0x1002u, "D2 shared-vtable real AMD stays 0x1002 on GetDesc..GetDesc3");

    // Non-VendorId fields must stay intact byte-for-byte across GetDesc3.
    DXGI_ADAPTER_DESC3 d3{};
    check(SUCCEEDED(callGetDesc3(&amdSpoofed, &d3)) && d3.VendorId == 0x1002u && d3.DeviceId == 0x7550u &&
              d3.SubSysId == 0x12345678u && d3.Revision == 0xC1u &&
              d3.DedicatedVideoMemory == static_cast<SIZE_T>(kVram16G) &&
              d3.AdapterLuid.LowPart == 0x1111u &&
              d3.Flags == DXGI_ADAPTER_FLAG3_SUPPORT_MONITORED_FENCES &&
              d3.GraphicsPreemptionGranularity == DXGI_GRAPHICS_PREEMPTION_PRIMITIVE_BOUNDARY &&
              d3.ComputePreemptionGranularity == DXGI_COMPUTE_PREEMPTION_DISPATCH_BOUNDARY &&
              std::wcscmp(d3.Description, L"AMD Radeon RX 9070 XT") == 0,
          "D2 hooked GetDesc3 preserves all non-VendorId fields");

    // Null output pointers forward error cleanly.
    check(callGetDesc(&amdSpoofed, nullptr) == E_INVALIDARG &&
              callGetDesc1(&amdSpoofed, nullptr) == E_INVALIDARG &&
              callGetDesc2(&amdSpoofed, nullptr) == E_INVALIDARG &&
              callGetDesc3(&amdSpoofed, nullptr) == E_INVALIDARG,
          "D2 null output pointers pass through E_INVALIDARG");

    // Double attach on the same vtable is idempotent.
    const edvr::DxgiVendorFixAttachResult again = edvr::dxgiVendorFixAttachAdapter(&nvidiaReal);
    check(again.installed && again.alreadyInstalled && again.slotMask == edvr::kDxgiVendorSlotMaskAll,
          "D2 second attach on same vtable is idempotent");
    verifyAllFourVendor(&amdSpoofed, 0x1002u, "D2 idempotent re-attach keeps GetDesc..GetDesc3 working");

    // A second distinct COM class / vtable while already attached must refuse cleanly.
    FakeDxgiAdapter1Only otherClass(makeDesc3(0x10DEu, 0x7550u, L"AMD Radeon RX 9070 XT", kVram16G, 0, 0x5555u));
    const edvr::DxgiVendorFixAttachResult diff = edvr::dxgiVendorFixAttachAdapter(&otherClass);
    check(!diff.installed && diff.failedStep != nullptr && std::strcmp(diff.failedStep, "different-vtable") == 0,
          "D2 attach refuses a second distinct vtable instead of overwriting shared trampolines");
    verifyAllFourVendor(&amdSpoofed, 0x1002u, "D2 refused second vtable leaves active hook intact");

    // Reset restores all four slots cleanly.
    edvr::dxgiVendorFixResetForTest();
    verifyAllFourVendor(&amdSpoofed, 0x10DEu, "D2 reset restores original vtable slots back to 0x10DE");
}

// ---- D3: Partial-interface and tear-off QI safety ----

void interfaceSafetyCases() {
    edvr::dxgiVendorFixResetForTest();

    FakeDxgiAdapter1Only a1(makeDesc3(0x10DEu, 0x7550u, L"AMD Radeon RX 9070 XT", 8ull << 30, 0, 1u));
    const edvr::DxgiVendorFixAttachResult r1 = edvr::dxgiVendorFixAttachAdapter(&a1);
    const uint32_t expect1 = edvr::kDxgiVendorSlotBitGetDesc | edvr::kDxgiVendorSlotBitGetDesc1;
    check(r1.installed && r1.slotMask == expect1,
          "D3 IDXGIAdapter1-only adapter patches only slots 8 and 10");
    DXGI_ADAPTER_DESC d0{};
    DXGI_ADAPTER_DESC1 d1{};
    check(SUCCEEDED(callGetDesc(&a1, &d0)) && d0.VendorId == 0x1002u &&
              SUCCEEDED(callGetDesc1(&a1, &d1)) && d1.VendorId == 0x1002u,
          "D3 IDXGIAdapter1-only adapter rewrites GetDesc and GetDesc1 to 0x1002");
    edvr::dxgiVendorFixResetForTest();
    check(SUCCEEDED(callGetDesc(&a1, &d0)) && d0.VendorId == 0x10DEu &&
              SUCCEEDED(callGetDesc1(&a1, &d1)) && d1.VendorId == 0x10DEu,
          "D3 IDXGIAdapter1-only reset restores both slots");

    FakeTearOffAdapter tearOff(makeDesc3(0x10DEu, 0x7550u, L"AMD Radeon RX 9070 XT", 8ull << 30, 0, 2u));
    const edvr::DxgiVendorFixAttachResult rt = edvr::dxgiVendorFixAttachAdapter(&tearOff);
    check(rt.installed && rt.slotMask == edvr::kDxgiVendorSlotBitGetDesc,
          "D3 tear-off IDXGIAdapter1 (QI != this) patches slot 8 only");
    check(SUCCEEDED(callGetDesc(&tearOff, &d0)) && d0.VendorId == 0x1002u,
          "D3 tear-off adapter rewrites GetDesc to 0x1002");
    edvr::dxgiVendorFixResetForTest();
}

// ---- D4: Slot-8 stacking under game_vram_hook preserving _ReturnAddress() ----

using GetDescFn = HRESULT(STDMETHODCALLTYPE*)(IDXGIAdapter*, DXGI_ADAPTER_DESC*);
void* g_mockVramRealGetDesc = nullptr;
uintptr_t g_mockVramCapturedCaller = 0;
uint32_t g_mockVramObservedVendor = 0;
constexpr SIZE_T kMockClampedVram = static_cast<SIZE_T>(10ull * 1024ull * 1024ull * 1024ull);

HRESULT STDMETHODCALLTYPE mockGameVramGetDesc(IDXGIAdapter* self, DXGI_ADAPTER_DESC* desc) {
    g_mockVramCapturedCaller = reinterpret_cast<uintptr_t>(_ReturnAddress());
    const HRESULT hr = reinterpret_cast<GetDescFn>(g_mockVramRealGetDesc)(self, desc);
    if (SUCCEEDED(hr) && desc) {
        g_mockVramObservedVendor = desc->VendorId;
        desc->DedicatedVideoMemory = kMockClampedVram;
    }
    return hr;
}

__declspec(noinline) HRESULT callGetDescFromSite(IDXGIAdapter* adapter, DXGI_ADAPTER_DESC* desc,
                                                 uintptr_t* siteLow, uintptr_t* siteHigh) {
    *siteLow = reinterpret_cast<uintptr_t>(&callGetDescFromSite);
    const HRESULT hr = adapter->GetDesc(desc);
    *siteHigh = *siteLow + 256u;
    return hr;
}

void gameVramStackingCase() {
    edvr::dxgiVendorFixResetForTest();
    g_mockVramRealGetDesc = nullptr;
    g_mockVramCapturedCaller = 0;
    g_mockVramObservedVendor = 0;

    FakeDxgiAdapter4 amd(makeDesc3(0x10DEu, 0x7550u, L"AMD Radeon RX 9070 XT", 16ull << 30, 0, 9u));
    const edvr::DxgiVendorFixAttachResult lower = edvr::dxgiVendorFixAttachAdapter(&amd);
    check(lower.installed && (lower.slotMask & edvr::kDxgiVendorSlotBitGetDesc) != 0,
          "D4 dxgiVendorFix installs on slot 8 first");

    edvr::VTableHook upperVramHook;
    const bool upperOk = upperVramHook.attach(&amd, 64) &&
                         upperVramHook.replace(edvr::kDxgiAdapterGetDescSlot,
                                               reinterpret_cast<void*>(&mockGameVramGetDesc),
                                               &g_mockVramRealGetDesc) &&
                         upperVramHook.commit();
    check(upperOk, "D4 simulated game_vram_hook stacks on top of slot 8");

    DXGI_ADAPTER_DESC desc{};
    uintptr_t lo = 0, hi = 0;
    const HRESULT hr = callGetDescFromSite(&amd, &desc, &lo, &hi);
    check(SUCCEEDED(hr) && desc.VendorId == 0x1002u && desc.DedicatedVideoMemory == kMockClampedVram,
          "D4 stacked GetDesc returns both unspoofed 0x1002 and clamped DedicatedVideoMemory");
    check(g_mockVramObservedVendor == 0x1002u,
          "D4 game_vram_hook sees the unspoofed 0x1002 vendor ID from the lower hook");
    check(g_mockVramCapturedCaller >= lo && g_mockVramCapturedCaller < hi,
          "D4 game_vram_hook preserves caller _ReturnAddress() (not displaced by dxgiVendorFix)");

    upperVramHook.uninstall();
    edvr::dxgiVendorFixResetForTest();
    check(SUCCEEDED(callGetDesc(&amd, &desc)) && desc.VendorId == 0x10DEu &&
              desc.DedicatedVideoMemory == static_cast<SIZE_T>(16ull << 30),
          "D4 unwinding upper then lower hook restores original GetDesc cleanly");
}

// ---- D5: Policy gates ----

void policyGateCases() {
    auto resetEnv = [&](edvr::RuntimeProfile profile, bool known, bool unknown, const char* keyVal) {
        edvr::dxgiVendorFixResetForTest();
        edvr::runtimeProfileSet(profile);
        g_stubGameKnown = known;
        g_stubGameUnknown = unknown;
        edvr::Config::get().set("advanced.amd_vendor_fix", keyVal);
    };

    FakeDxgiAdapter4 amdSpoofed(makeDesc3(0x10DEu, 0x7550u, L"AMD Radeon RX 9070 XT", 16ull << 30, 0, 1u));
    FakeDxgiAdapter4 nvidiaReal(makeDesc3(0x10DEu, 0x2684u, L"NVIDIA GeForce RTX 4090", 16ull << 30, 0, 2u));
    FakeDxgiAdapter4 amdReal(makeDesc3(0x1002u, 0x744Cu, L"AMD Radeon RX 7900 XTX", 16ull << 30, 0, 3u));

    // Native Windows stands down completely.
    resetEnv(edvr::RuntimeProfile::Vr, true, false, "on");
    edvr::dxgiVendorFixInstallForHost(&amdSpoofed, /*wine=*/false);
    verifyAllFourVendor(&amdSpoofed, 0x10DEu, "D5 native Windows does not install hook");

    // Passthrough and Invalid profiles stand down.
    resetEnv(edvr::RuntimeProfile::Passthrough, true, false, "on");
    edvr::dxgiVendorFixInstallForHost(&amdSpoofed, /*wine=*/true);
    verifyAllFourVendor(&amdSpoofed, 0x10DEu, "D5 Passthrough profile stands down");

    resetEnv(edvr::RuntimeProfile::Invalid, true, false, "on");
    edvr::dxgiVendorFixInstallForHost(&amdSpoofed, /*wine=*/true);
    verifyAllFourVendor(&amdSpoofed, 0x10DEu, "D5 Invalid profile stands down");

    // Non-game process stands down.
    resetEnv(edvr::RuntimeProfile::Vr, false, false, "on");
    edvr::dxgiVendorFixInstallForHost(&amdSpoofed, /*wine=*/true);
    verifyAllFourVendor(&amdSpoofed, 0x10DEu, "D5 non-game process stands down");

    // Explicit opt-out via advanced.amd_vendor_fix = off stands down (both install and noteAdapter).
    resetEnv(edvr::RuntimeProfile::Vr, true, false, "off");
    edvr::dxgiVendorFixInstallForHost(&amdSpoofed, /*wine=*/true);
    edvr::dxgiVendorFixNoteAdapterForHost(&amdSpoofed, /*wine=*/true, /*allowSlot8=*/true);
    verifyAllFourVendor(&amdSpoofed, 0x10DEu, "D5 advanced.amd_vendor_fix = off stands down on VR profile");

    resetEnv(edvr::RuntimeProfile::Flat, true, false, "off");
    edvr::dxgiVendorFixInstallForHost(&amdSpoofed, /*wine=*/true);
    edvr::dxgiVendorFixNoteAdapterForHost(&amdSpoofed, /*wine=*/true, /*allowSlot8=*/true);
    verifyAllFourVendor(&amdSpoofed, 0x10DEu, "D5 advanced.amd_vendor_fix = off stands down on Flat profile");

    // Flat profile with default/on installs and unspoofs.
    resetEnv(edvr::RuntimeProfile::Flat, true, false, "on");
    edvr::dxgiVendorFixInstallForHost(&amdSpoofed, /*wine=*/true);
    verifyAllFourVendor(&amdSpoofed, 0x1002u, "D5 Flat profile with advanced.amd_vendor_fix = on unspoofs AMD");
    verifyAllFourVendor(&nvidiaReal, 0x10DEu, "D5 Flat profile leaves shared-vtable NVIDIA untouched");

    // Unknown game build (future EliteDangerous64.exe update) still installs.
    resetEnv(edvr::RuntimeProfile::Vr, false, true, "on");
    edvr::dxgiVendorFixInstallForHost(&amdSpoofed, /*wine=*/true);
    verifyAllFourVendor(&amdSpoofed, 0x1002u, "D5 unknown EliteDangerous64.exe build still unspoofs AMD");

    // Genuine NVIDIA or already-0x1002 AMD installs no hook at all.
    resetEnv(edvr::RuntimeProfile::Vr, true, false, "on");
    edvr::dxgiVendorFixInstallForHost(&nvidiaReal, /*wine=*/true);
    verifyAllFourVendor(&amdSpoofed, 0x10DEu, "D5 genuine NVIDIA adapter does not patch the vtable");

    resetEnv(edvr::RuntimeProfile::Vr, true, false, "on");
    edvr::dxgiVendorFixInstallForHost(&amdReal, /*wine=*/true);
    verifyAllFourVendor(&amdSpoofed, 0x10DEu, "D5 already-0x1002 AMD adapter does not patch the vtable");

    // noteAdapter fallback when pre-create saw a non-spoofed adapter and device adapter is spoofed,
    // with allowSlot8 = false (protecting game_vram_hook): slots 10/11/18 patched, slot 8 untouched.
    resetEnv(edvr::RuntimeProfile::Vr, true, false, "on");
    edvr::dxgiVendorFixInstallForHost(&nvidiaReal, /*wine=*/true);
    edvr::dxgiVendorFixNoteAdapterForHost(&amdSpoofed, /*wine=*/true, /*allowSlot8=*/false);
    DXGI_ADAPTER_DESC d0{};
    DXGI_ADAPTER_DESC1 d1{};
    DXGI_ADAPTER_DESC2 d2{};
    DXGI_ADAPTER_DESC3 d3{};
    check(SUCCEEDED(callGetDesc(&amdSpoofed, &d0)) && d0.VendorId == 0x10DEu &&
              SUCCEEDED(callGetDesc1(&amdSpoofed, &d1)) && d1.VendorId == 0x1002u &&
              SUCCEEDED(callGetDesc2(&amdSpoofed, &d2)) && d2.VendorId == 0x1002u &&
              SUCCEEDED(callGetDesc3(&amdSpoofed, &d3)) && d3.VendorId == 0x1002u,
          "D5 noteAdapter with allowSlot8=false patches GetDesc1..GetDesc3 without displacing slot 8");

    edvr::dxgiVendorFixResetForTest();
}

const char* const kCells[] = {
    "D1 pure spoof detection, unspoof rewrite, bounded Description copy, slot-mask formatting, warning text",
    "D2 real COM vtable patching of IDXGIAdapter4 GetDesc..GetDesc3 (AMD vs NVIDIA, idempotency, second-vtable refusal, clean restore)",
    "D3 partial-interface (IDXGIAdapter1-only) and tear-off QI safety",
    "D4 slot-8 stacking order under simulated game_vram_hook preserving caller _ReturnAddress()",
    "D5 policy gates (native Windows, Passthrough/Invalid, non-game, advanced.amd_vendor_fix = off, flat/VR profiles, noteAdapter allowSlot8=false)",
};

}  // namespace

int main(int argc, char** argv) {
    bool selfTest = false;
    bool dryRun = false;
    for (int i = 1; i < argc; ++i) {
        const std::string a = argv[i];
        if (a == "--self-test") selfTest = true;
        else if (a == "--dry-run") dryRun = true;
    }
    if (dryRun) {
        std::printf("[dxgi_vendor_fix_test] dry-run: touches nothing (no log, no file, no process)\n");
        for (const char* cell : kCells) std::printf("  %s\n", cell);
        return 0;
    }
    if (!selfTest) {
        std::printf("usage: dxgi_vendor_fix_test.exe --dry-run | --self-test\n");
        return 2;
    }

    pureCases();
    vtableHookCases();
    interfaceSafetyCases();
    gameVramStackingCase();
    policyGateCases();

    std::printf("[dxgi_vendor_fix_test] %u checks, %u failures\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
