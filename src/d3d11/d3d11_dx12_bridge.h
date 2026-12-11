#pragma once

#include <cstddef>
#include <cstdint>
#include <windows.h>
#include <dxgi.h>

struct ID3D11Device;
struct ID3D11Device5;
struct ID3D11Fence;
struct ID3D11Texture2D;
struct ID3D12Device;
struct ID3D12Fence;
struct ID3D12Resource;

namespace edvr {

// Loads the system runtime and opens a device on the D3D11 adapter. The
// caller releases the COM object before unloading the returned module.
bool d3d11Dx12OpenDevice(ID3D11Device*, HMODULE* module, ID3D12Device**, DXGI_ADAPTER_DESC*,
                         char* why, size_t whySize);
// Both APIs retain the fence. When keepHandle is given, ownership of the
// NT handle passes to the caller; otherwise it is closed here.
bool d3d11Dx12MakeFence(ID3D11Device5*, ID3D12Device*, ID3D12Fence**, ID3D11Fence**, HANDLE* keepHandle,
                         char* why, size_t whySize);
// D3D11 writes hold key zero when a mutex is exposed. D3D12 orders accesses
// through the shared fences. The caller closes the returned NT handle.
bool d3d11Dx12ShareTexture(ID3D11Device*, ID3D12Device*, uint32_t width, uint32_t height, DXGI_FORMAT,
                            bool writable, const char* role, ID3D11Texture2D**, IDXGIKeyedMutex**, ID3D12Resource**,
                            HANDLE*, char* why, size_t whySize);
HRESULT d3d11Dx12TakeKey(IDXGIKeyedMutex* key);

}  // namespace edvr
