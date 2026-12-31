#pragma once
// Runtime IDXGIAdapter::GetDesc* hook restoring AMD's real PCI vendor ID
// (0x1002) when stock DXVK spoofs 0x10DE for EliteDangerous64.exe under
// Wine/Proton (advanced.amd_vendor_fix).
#include <cstdint>

struct IDXGIAdapter;
struct ID3D11Device;

namespace edvr {

// True under Wine, Proton included (ntdll exports wine_get_version).
// Shared by the vendor fix and the d3d11 proxy's missing-export log line.
bool underWine();

struct DxgiVendorFixAttachResult {
    bool installed = false;
    bool alreadyInstalled = false;
    uint32_t slotMask = 0;
    const char* failedStep = nullptr;
};

// Install the GetDesc* vendor unspoof hook once per process, before
// gameVramInstall and D3D11CreateDevice. No-op on native Windows, outside the
// game, in forwarding-only profiles, when advanced.amd_vendor_fix = off, or
// when no spoofed AMD adapter is present.
void dxgiVendorFixInstall(IDXGIAdapter* adapter);

// After D3D11CreateDevice returns. Verifies the created device's adapter uses
// the patched vtable, or installs if pre-create probing could not reach DXGI.
void dxgiVendorFixNoteDevice(ID3D11Device* device);

// Testable entry points running the exact production policy and vtable hook
// code without requiring Wine or a real DXVK adapter.
void dxgiVendorFixInstallForHost(IDXGIAdapter* adapter, bool wine);
void dxgiVendorFixNoteAdapterForHost(IDXGIAdapter* adapter, bool wine, bool allowSlot8 = true);
DxgiVendorFixAttachResult dxgiVendorFixAttachAdapter(IDXGIAdapter* adapter, bool allowSlot8 = true);
void dxgiVendorFixResetForTest();

}  // namespace edvr
