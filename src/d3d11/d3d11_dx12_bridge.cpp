#include "d3d11_dx12_bridge.h"

#include <cstdio>
#include <d3d11_4.h>
#include <d3d12.h>
#include <dxgi1_2.h>
#include <wrl/client.h>

#include "load_proc.h"

using Microsoft::WRL::ComPtr;

namespace edvr {

bool d3d11Dx12OpenDevice(ID3D11Device* d11, HMODULE* module, ID3D12Device** d12, DXGI_ADAPTER_DESC* desc,
                         char* why, size_t whySize) {
    ComPtr<IDXGIDevice> dxgiDevice;
    HRESULT hr = d11->QueryInterface(IID_PPV_ARGS(dxgiDevice.GetAddressOf()));
    if (FAILED(hr)) {
        std::snprintf(why, whySize, "IDXGIDevice unavailable 0x%08X", unsigned(hr));
        return false;
    }
    ComPtr<IDXGIAdapter> adapter;
    hr = dxgiDevice->GetAdapter(adapter.GetAddressOf());
    if (FAILED(hr)) {
        std::snprintf(why, whySize, "D3D11 adapter query failed 0x%08X", unsigned(hr));
        return false;
    }
    hr = adapter->GetDesc(desc);
    if (FAILED(hr)) {
        std::snprintf(why, whySize, "D3D11 adapter description failed 0x%08X", unsigned(hr));
        return false;
    }
    *module = LoadLibraryExW(L"d3d12.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (!*module) {
        std::snprintf(why, whySize, "d3d12.dll unavailable (Win32=%lu)", GetLastError());
        return false;
    }
    using CreateDeviceFn = HRESULT (WINAPI*)(IUnknown*, D3D_FEATURE_LEVEL, REFIID, void**);
    CreateDeviceFn createDevice = nullptr;
    if (!loadProc(*module, "D3D12CreateDevice", createDevice)) {
        std::snprintf(why, whySize, "D3D12CreateDevice export unavailable");
        return false;
    }
    hr = createDevice(adapter.Get(), D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(d12));
    if (FAILED(hr)) {
        std::snprintf(why, whySize, "D3D12CreateDevice on D3D11 adapter failed 0x%08X", unsigned(hr));
        return false;
    }
    const LUID luid = (*d12)->GetAdapterLuid();
    if (luid.HighPart != desc->AdapterLuid.HighPart || luid.LowPart != desc->AdapterLuid.LowPart) {
        std::snprintf(why, whySize, "D3D11/D3D12 adapter LUID mismatch");
        return false;
    }
    return true;
}

bool d3d11Dx12MakeFence(ID3D11Device5* d11, ID3D12Device* d12, ID3D12Fence** fence12, ID3D11Fence** fence11,
                         HANDLE* keepHandle, char* why, size_t whySize) {
    ComPtr<ID3D12Fence> made12;
    HRESULT hr = d12->CreateFence(0, D3D12_FENCE_FLAG_SHARED, IID_PPV_ARGS(made12.GetAddressOf()));
    if (FAILED(hr)) {
        std::snprintf(why, whySize, "D3D12 shared fence failed 0x%08X", unsigned(hr));
        return false;
    }
    HANDLE handle = nullptr;
    hr = d12->CreateSharedHandle(made12.Get(), nullptr, GENERIC_ALL, nullptr, &handle);
    if (FAILED(hr) || !handle) {
        if (handle) CloseHandle(handle);
        std::snprintf(why, whySize, "D3D12 fence NT handle failed 0x%08X", unsigned(hr));
        return false;
    }
    ComPtr<ID3D11Fence> made11;
    hr = d11->OpenSharedFence(handle, IID_PPV_ARGS(made11.GetAddressOf()));
    if (SUCCEEDED(hr) && keepHandle) *keepHandle = handle;
    else CloseHandle(handle);
    if (FAILED(hr)) {
        std::snprintf(why, whySize, "D3D11 shared fence open failed 0x%08X", unsigned(hr));
        return false;
    }
    *fence12 = made12.Detach();
    *fence11 = made11.Detach();
    return true;
}

bool d3d11Dx12ShareTexture(ID3D11Device* d11, ID3D12Device* d12, uint32_t width, uint32_t height, DXGI_FORMAT format,
                            bool writable, const char* role, ID3D11Texture2D** tex11, IDXGIKeyedMutex** mutex,
                            ID3D12Resource** tex12, HANDLE* sharedHandle, char* why, size_t whySize) {
    D3D11_TEXTURE2D_DESC desc{};
    desc.Width = width;
    desc.Height = height;
    desc.MipLevels = desc.ArraySize = 1;
    desc.Format = format;
    desc.SampleDesc.Count = 1;
    desc.Usage = D3D11_USAGE_DEFAULT;
    desc.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET |
                    (writable ? D3D11_BIND_UNORDERED_ACCESS : 0);
    // Both flags are required for the NT handle path on DXVK/vkd3d-proton.
    desc.MiscFlags = D3D11_RESOURCE_MISC_SHARED_KEYEDMUTEX | D3D11_RESOURCE_MISC_SHARED_NTHANDLE;
    ComPtr<ID3D11Texture2D> texture;
    HRESULT hr = d11->CreateTexture2D(&desc, nullptr, texture.GetAddressOf());
    if (FAILED(hr)) {
        std::snprintf(why, whySize, "shared %s D3D11 texture %ux%u format=%u failed 0x%08X",
                      role, width, height, unsigned(format), unsigned(hr));
        return false;
    }

    // The native runtime drops D3D11 accesses without the mutex; DXVK does
    // not enforce it. A runtime that exposes no mutex can still share.
    ComPtr<IDXGIKeyedMutex> key;
    texture.As(&key);
    ComPtr<IDXGIResource1> resource;
    hr = texture.As(&resource);
    if (FAILED(hr)) {
        std::snprintf(why, whySize, "shared %s IDXGIResource1 unavailable 0x%08X", role, unsigned(hr));
        return false;
    }
    HANDLE handle = nullptr;
    hr = resource->CreateSharedHandle(nullptr, DXGI_SHARED_RESOURCE_READ | DXGI_SHARED_RESOURCE_WRITE, nullptr, &handle);
    if (FAILED(hr) || !handle) {
        if (handle) CloseHandle(handle);
        std::snprintf(why, whySize, "shared %s NT handle failed 0x%08X", role, unsigned(hr));
        return false;
    }
    ComPtr<ID3D12Resource> opened;
    hr = d12->OpenSharedHandle(handle, IID_PPV_ARGS(opened.GetAddressOf()));
    if (FAILED(hr)) {
        CloseHandle(handle);
        std::snprintf(why, whySize, "shared %s D3D12 open failed 0x%08X", role, unsigned(hr));
        return false;
    }
    *tex11 = texture.Detach();
    *mutex = key.Detach();
    *tex12 = opened.Detach();
    *sharedHandle = handle;
    return true;
}

HRESULT d3d11Dx12TakeKey(IDXGIKeyedMutex* key) {
    if (!key) return S_OK;
    const HRESULT hr = key->AcquireSync(0, 100);
    // AcquireSync returns WAIT_TIMEOUT and WAIT_ABANDONED as success HRESULTs.
    // Only S_OK accepts the contents. The abandoned key still needs releasing.
    if (hr == static_cast<HRESULT>(WAIT_ABANDONED)) key->ReleaseSync(0);
    return hr;
}

}  // namespace edvr
