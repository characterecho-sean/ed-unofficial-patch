#pragma once
// Runtime workaround for DXVK's built-in EliteDangerous64.exe vendor spoof
// (advanced.amd_vendor_fix).
//
// Stock DXVK carries a 2018 app profile for EliteDangerous64.exe that sets
// dxgi.customVendorId = 10de (NVIDIA) for an old Mesa/RADV terrain compute
// shader compiler hang (doitsujin/dxvk commit 3d2e5a7cde, issue #36). Under
// Wine/Proton on an AMD GPU, DXVK's dxgi.dll reports VendorId = 0x10DE from
// IDXGIAdapter::GetDesc/GetDesc1/GetDesc2/GetDesc3. AMD's FSR 4 runtime
// (amdxcffx64.dll) checks VendorId == 0x1002 and silently falls back to its
// bundled FSR 3 upscaler even while reporting a 4.1.x provider.
//
// This pure header owns the vendor-spoof predicate, the unspoof rewrite, the
// IDXGIAdapter* vtable slot constants, and the residual warning text so both
// the runtime hook (src\d3d11\dxgi_vendor_fix_hook.cpp), the FSR 4 probe
// (src\d3d11\fsr4_engine.cpp), and the test rig share one owner.
#include <cstddef>
#include <cstdint>
#include <string>

#include "temporal_mode.h"  // temporalGpuFromAdapter: AMD detection even under DXVK vendor spoofing

namespace edvr {

constexpr uint32_t kDxgiVendorAmd = 0x1002u;
constexpr uint32_t kDxgiVendorAmdLegacy = 0x1022u;
constexpr uint32_t kDxgiVendorNvidia = 0x10DEu;

// Linear COM vtable slots verified against Windows SDK 10.0.26100.0
// (dxgi.h, dxgi1_2.h, dxgi1_6.h):
//   IDXGIAdapter  (10 methods): [8]  GetDesc
//   IDXGIAdapter1 (11 methods): [10] GetDesc1
//   IDXGIAdapter2 (12 methods): [11] GetDesc2
//   IDXGIAdapter4 (19 methods): [18] GetDesc3
constexpr size_t kDxgiAdapterGetDescSlot = 8;
constexpr size_t kDxgiAdapterGetDesc1Slot = 10;
constexpr size_t kDxgiAdapterGetDesc2Slot = 11;
constexpr size_t kDxgiAdapterGetDesc3Slot = 18;

constexpr uint32_t kDxgiVendorSlotBitGetDesc = 1u << 0;
constexpr uint32_t kDxgiVendorSlotBitGetDesc1 = 1u << 1;
constexpr uint32_t kDxgiVendorSlotBitGetDesc2 = 1u << 2;
constexpr uint32_t kDxgiVendorSlotBitGetDesc3 = 1u << 3;
constexpr uint32_t kDxgiVendorSlotMaskAll = kDxgiVendorSlotBitGetDesc | kDxgiVendorSlotBitGetDesc1 |
                                            kDxgiVendorSlotBitGetDesc2 | kDxgiVendorSlotBitGetDesc3;

// Safely copies up to 128 wide characters from a DXGI adapter Description
// buffer into a NUL-terminated buffer of 129 elements.
template <size_t N>
inline void dxgiVendorCopyDescription(const wchar_t (&src)[N], wchar_t (&dst)[129]) {
    const size_t limit = N < 128 ? N : 128;
    size_t i = 0;
    for (; i < limit && src[i] != L'\0'; ++i) dst[i] = src[i];
    dst[i] = L'\0';
}

// True under Wine/Proton when an AMD GPU is reporting NVIDIA's PCI vendor ID
// (0x10DE) because of DXVK's built-in EliteDangerous64.exe profile.
inline bool dxgiVendorIsSpoofedAmd(uint32_t vendorId, uint32_t deviceId,
                                   const wchar_t* description, bool wine) {
    return wine && vendorId == kDxgiVendorNvidia &&
           temporalGpuFromAdapter(vendorId, deviceId, description, wine) == TemporalGpu::Amd;
}

// True when this adapter already reports an authentic AMD PCI vendor ID.
inline bool dxgiVendorIsRealAmd(uint32_t vendorId) {
    return vendorId == kDxgiVendorAmd || vendorId == kDxgiVendorAmdLegacy;
}

// Rewrites a spoofed 0x10DE vendor ID back to AMD's 0x1002 when enabled under
// Wine/Proton. Genuine NVIDIA/Intel adapters, native Windows, and already-real
// AMD adapters are left untouched. Returns true iff vendorId was changed.
inline bool dxgiVendorUnspoof(uint32_t& vendorId, uint32_t deviceId,
                              const wchar_t* description, bool wine, bool enabled) {
    if (!enabled || !dxgiVendorIsSpoofedAmd(vendorId, deviceId, description, wine)) return false;
    vendorId = kDxgiVendorAmd;
    return true;
}

// Applies dxgiVendorUnspoof to any DXGI_ADAPTER_DESC{,1,2,3} struct, with
// bounded NUL-termination of Description.
template <typename Desc>
inline bool dxgiVendorUnspoofDesc(Desc& desc, bool wine, bool enabled) {
    wchar_t safeDesc[129] = {};
    dxgiVendorCopyDescription(desc.Description, safeDesc);
    uint32_t vendorId = static_cast<uint32_t>(desc.VendorId);
    if (!dxgiVendorUnspoof(vendorId, static_cast<uint32_t>(desc.DeviceId), safeDesc, wine, enabled)) {
        return false;
    }
    desc.VendorId = vendorId;
    return true;
}

// Formats a comma-separated list of patched GetDesc* slot names for log lines.
inline std::string dxgiVendorFormatSlotMask(uint32_t mask) {
    std::string out;
    const auto add = [&](uint32_t bit, const char* name) {
        if ((mask & bit) == 0) return;
        if (!out.empty()) out += ", ";
        out += name;
    };
    add(kDxgiVendorSlotBitGetDesc, "GetDesc(8)");
    add(kDxgiVendorSlotBitGetDesc1, "GetDesc1(10)");
    add(kDxgiVendorSlotBitGetDesc2, "GetDesc2(11)");
    add(kDxgiVendorSlotBitGetDesc3, "GetDesc3(18)");
    return out.empty() ? std::string("none") : out;
}

// Diagnostic warning text when DXVK's 0x10DE spoof is still observed on an AMD
// GPU under Wine/Proton (for example when advanced.amd_vendor_fix = off), or
// empty when no spoof is active.
inline std::string dxgiVendorSpoofWarning(uint32_t vendorId, uint32_t deviceId,
                                          const wchar_t* description, bool wine) {
    if (!dxgiVendorIsSpoofedAmd(vendorId, deviceId, description, wine)) return std::string();
    return "DXVK's built-in EliteDangerous64.exe profile is spoofing vendor=0x10DE (NVIDIA) on this AMD GPU; "
           "amdxcffx64.dll checks VendorId == 0x1002 and may silently fall back to FSR 3 despite reporting a 4.1.x "
           "provider. Keep advanced.amd_vendor_fix = on in your settings file (or override dxgi.customVendorId in "
           "dxvk.conf) so FSR 4 sees the real AMD GPU.";
}

}  // namespace edvr
