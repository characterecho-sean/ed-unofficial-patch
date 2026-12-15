#include "fsr_fg_backend.h"

#include <cstdio>

#ifndef EDVR_HAVE_FSR4
#define EDVR_HAVE_FSR4 0
#endif

#if EDVR_HAVE_FSR4
#include "fidelityfx_runtime.h"
#include "../common/log.h"

#include <atomic>
#include <cfloat>
#include <cmath>
#include <cstdint>
#include <mutex>
#include <utility>
#include <wrl/client.h>

#pragma warning(push, 0)
#include <FidelityFX/framegeneration/include/ffx_framegeneration.h>
#include <FidelityFX/framegeneration/include/dx12/ffx_api_framegeneration_dx12.h>
#pragma warning(pop)
#endif

namespace edvr {
namespace {

bool refuse(char* why, size_t size, const char* text) {
    std::snprintf(why, size, "%s", text);
    return false;
}

class FsrFgBackend final : public IFgBackend {
public:
    ~FsrFgBackend() override { Shutdown(); }
    bool Prepare(ID3D12Device*, uint32_t, uint32_t, DXGI_FORMAT, char*, size_t) override;
    bool CreatePresenter(HWND, const DXGI_SWAP_CHAIN_DESC1&, ID3D12CommandQueue*, IDXGIFactory2*,
                         IDXGISwapChain4**, char*, size_t) override;
    bool BeginPresentation(char*, size_t) override;
    void Shutdown() override;
    uint32_t MaxGeneratedFrames() const override { return maximum_; }
    bool HudlessMode() const override { return true; }
    // Configure registers HUDLessColor only, so AMD's SDK finds the UI by comparing it with the back buffer.
    bool HudCanFollow() const override { return false; }
    bool TagRenderInputs(const FgRenderInputs&) override;
    const char* LastInputRefusal() const override { return lastInputRefusal_; }
    FgPresentationTags TagPresentation(const FgPresentationInputs&) override;
    void StartFrame(uint32_t) override {}
    void EndRenderSubmit(uint32_t) override {}
    void SetEnabled(bool on, uint32_t frameId, const char* reason) override;
    bool SetGeneratedFrames(uint32_t count) override { return count > 0 && maximum_ == 1; }
    void BeforePresent(bool stopped) override { if (stopped) Pause(); }
    void BeginPresent(uint32_t, bool) override;
    FgPresentStatus EndPresent(uint32_t, bool) override;
    bool Failed() const;
    void Pause();

private:
    static constexpr size_t kSlots = 3;
    uint32_t maximum_ = 0;
    bool wanted_ = false;
    const char* lastInputRefusal_ = "no-sdk";   // TagRenderInputs: the check that refused the last frame, "" once accepted
#if EDVR_HAVE_FSR4
    struct TextureCopy;
    struct Slot;
    struct State;
    std::unique_ptr<State> state_;
    bool MakeContext(uint32_t, uint32_t, DXGI_FORMAT, char*, size_t);
    bool Configure(uint32_t, bool, ID3D12Resource*);
    bool WaitForPresents();
    bool WaitFence(uint64_t, const char*);
    bool DrainQueue(const char*);
    bool Drain();
    Slot* FindSlot(uint32_t, size_t* = nullptr);
    Slot* AcquireSlot(uint32_t);
    void ClearSlots(bool);
    void Fail(const char*, uint32_t, const char* = nullptr);
    static bool EnsureTexture(ID3D12Device*, TextureCopy&, uint32_t, uint32_t, DXGI_FORMAT);
    static ffxReturnCode_t Generate(ffxDispatchDescFrameGeneration*, void*);
#endif
};

#if EDVR_HAVE_FSR4
using Microsoft::WRL::ComPtr;

struct FsrFgBackend::TextureCopy {
    ComPtr<ID3D12Resource> resource;
    uint32_t width = 0;
    uint32_t height = 0;
    DXGI_FORMAT format = DXGI_FORMAT_UNKNOWN;
    void Reset() {
        resource.Reset();
        width = 0;
        height = 0;
        format = DXGI_FORMAT_UNKNOWN;
    }
};

struct FsrFgBackend::Slot {
    ComPtr<ID3D12CommandAllocator> allocator;
    ComPtr<ID3D12GraphicsCommandList> list;
    TextureCopy motion;
    TextureCopy depth;
    TextureCopy hudless;
    uint64_t fenceValue = 0;
    uint32_t renderId = 0;
    uint32_t presentationId = 0;
    bool hasHudless = false;
    bool touched = false;
    bool armed = false;
    bool callbackPending = false;
    bool needsPresentWait = false;
    FgRenderInputs render{};
    FgPresentationInputs presentation{};
};

struct FsrFgBackend::State {
    FidelityFxApi api;
    ComPtr<ID3D12Device> device;
    ComPtr<ID3D12CommandQueue> queue;
    ComPtr<IDXGIFactory2> factory;
    Slot slots[kSlots];
    size_t nextSlot = 0;
    size_t activeSlot = kSlots;
    ComPtr<ID3D12Fence> fence;
    HANDLE event = nullptr;
    uint64_t fenceValue = 0;
    bool submitted = false;
    bool enabled = false;
    bool drainFailed = false;
    bool oversizedRenderNoted = false;
    std::atomic<bool> failed{false};
    // Generate runs inside the SDK's Present path. The render thread owns all
    // other calls; the mutex also protects context and slot state accessed by
    // that callback.
    std::recursive_mutex mutex;
    ffxContext context = nullptr, swapContext = nullptr;
    IDXGISwapChain4* swap = nullptr;  // strong reference, survives host rollback
    // AMD requires all pointers in creation descriptors to stay live until
    // context destruction. Keep the entire chains and pointees here.
    ffxCreateContextDescFrameGeneration create{};
    ffxCreateContextDescFrameGenerationVersion version{};
    ffxCreateBackendDX12Desc backend{};
    ffxOverrideVersion provider{};
    ffxCreateContextDescFrameGenerationSwapChainForHwndDX12 swapCreate{};
    ffxCreateContextDescFrameGenerationSwapChainVersionDX12 swapVersion{};
    DXGI_SWAP_CHAIN_DESC1 swapDesc{};
    uint32_t currentId = 0;
    uint64_t providerId = 0;
    DWORD renderThreadId = 0;
    ~State() { if (event) CloseHandle(event); }
};

void transition(ID3D12GraphicsCommandList* list, ID3D12Resource* resource,
                D3D12_RESOURCE_STATES from, D3D12_RESOURCE_STATES to) {
    if (!resource || from == to) return;
    D3D12_RESOURCE_BARRIER barrier{};
    barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    barrier.Transition = {resource, D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES, from, to};
    list->ResourceBarrier(1, &barrier);
}

bool FsrFgBackend::EnsureTexture(ID3D12Device* device, TextureCopy& copy,
                                 uint32_t width, uint32_t height, DXGI_FORMAT format) {
    if (copy.resource && copy.width == width && copy.height == height && copy.format == format) return true;
    copy.Reset();
    D3D12_HEAP_PROPERTIES heap{};
    heap.Type = D3D12_HEAP_TYPE_DEFAULT;
    D3D12_RESOURCE_DESC rd{};
    rd.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    rd.Width = width;
    rd.Height = height;
    rd.DepthOrArraySize = 1;
    rd.MipLevels = 1;
    rd.Format = format;
    rd.SampleDesc.Count = 1;
    rd.Flags = D3D12_RESOURCE_FLAG_NONE;
    ComPtr<ID3D12Resource> created;
    if (FAILED(device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &rd,
                                               D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE,
                                               nullptr, IID_PPV_ARGS(created.GetAddressOf()))))
        return false;
    copy.resource = std::move(created);
    copy.width = width;
    copy.height = height;
    copy.format = format;
    return true;
}

void FsrFgBackend::SetEnabled(bool on, uint32_t frameId, const char* reason) {
    if (wanted_ != on) {
        wanted_ = on;
        Log::get().note("fsr-fg: frame generation %s at frame %u: %s",
                        on ? "enabled" : "disabled", frameId,
                        (reason && reason[0]) ? reason : "unspecified");
    }
}

void FsrFgBackend::Fail(const char* what, uint32_t code, const char* why) {
    if (state_ && !state_->failed.exchange(true)) {
        if (why)
            Log::get().note("fsr-fg: %s failed: %s; returning to rendered presentation", what, why);
        else
            Log::get().note("fsr-fg: %s failed (%u); returning to rendered presentation", what, code);
    }
}

bool FsrFgBackend::MakeContext(uint32_t width, uint32_t height, DXGI_FORMAT format, char* why, size_t size) {
    State& s = *state_;
    s.create = {};
    s.create.header.type = FFX_API_CREATE_CONTEXT_DESC_TYPE_FRAMEGENERATION;
    s.create.header.pNext = &s.version.header;
    s.create.flags = FFX_FRAMEGENERATION_ENABLE_DEPTH_INVERTED | FFX_FRAMEGENERATION_ENABLE_DEPTH_INFINITE;
    s.create.displaySize = s.create.maxRenderSize = {width, height};
    s.create.backBufferFormat = ffxApiGetSurfaceFormatDX12(format);
    s.version.header.type = FFX_API_CREATE_CONTEXT_DESC_TYPE_FRAMEGENERATION_VERSION;
    s.version.header.pNext = &s.backend.header;
    s.version.version = FFX_FRAMEGENERATION_VERSION;
    s.backend.header.type = FFX_API_CREATE_CONTEXT_DESC_TYPE_BACKEND_DX12;
    s.backend.header.pNext = &s.provider.header;
    s.backend.device = s.device.Get();
    s.provider.header.type = FFX_API_DESC_TYPE_OVERRIDE_VERSION;
    s.provider.versionId = s.providerId;
    const auto result = s.api.create(&s.context, &s.create.header, nullptr);
    if (result != FFX_API_RETURN_OK || !s.context) {
        std::snprintf(why, size, "AMD's frame generation context was refused (rc=%u)", unsigned(result));
        return false;
    }
    ffxQueryGetProviderVersion actual{};
    actual.header.type = FFX_API_QUERY_DESC_TYPE_GET_PROVIDER_VERSION;
    if (s.api.query(&s.context, &actual.header) != FFX_API_RETURN_OK || actual.versionId != s.providerId) {
        return refuse(why, size, "AMD's frame generation context did not confirm its offered provider");
    }
    Log::get().note("fsr-fg: runtime provider %s (id=0x%llX), one interpolated frame per rendered frame",
                    actual.versionName ? actual.versionName : "unnamed", static_cast<unsigned long long>(actual.versionId));
    return true;
}

bool FsrFgBackend::Prepare(ID3D12Device* device, uint32_t width, uint32_t height, DXGI_FORMAT format,
                           char* why, size_t size) {
    if (!device || !width || !height || width > D3D12_REQ_TEXTURE2D_U_OR_V_DIMENSION ||
        height > D3D12_REQ_TEXTURE2D_U_OR_V_DIMENSION)
        return refuse(why, size, "FSR frame generation requires a DX12 device and supported display size");
    // Only display-referred SDR formats whose transfer function the feeder
    // actually supplies. HDR metadata is not part of this presentation contract.
    if (format != DXGI_FORMAT_R8G8B8A8_UNORM && format != DXGI_FORMAT_B8G8R8A8_UNORM &&
        format != DXGI_FORMAT_R10G10B10A2_UNORM) return refuse(why, size, "FSR frame generation requires an SDR presenter format");
    state_ = std::make_unique<State>();
    State& s = *state_;
    s.device = device;
    if (!fidelityFxRequireFile(L"amd_fidelityfx_framegeneration_dx12.dll", why, size) ||
        !fidelityFxLoad(s.api, why, size)) return false;
    std::vector<FidelityFxProvider> offered;
    if (!fidelityFxProviders(s.api, device, FFX_API_CREATE_CONTEXT_DESC_TYPE_FRAMEGENERATION, offered, why, size)) return false;
    if (offered.empty()) return refuse(why, size, "AMD's runtime offers no frame generation provider for this device");
    for (const auto& provider : offered) {
        // Try only IDs offered for this device. A failed provider/context
        // never proves that another offered provider is unsupported.
        s.providerId = provider.id;
        if (MakeContext(width, height, format, why, size)) {
            maximum_ = 1;  // documented common API: one intermediate frame (2x total)
            return true;
        }
        if (s.context && s.api.destroy(&s.context, nullptr) != FFX_API_RETURN_OK) {
            s.drainFailed = true;
            return false;
        }
    }
    return false;
}

bool FsrFgBackend::CreatePresenter(HWND window, const DXGI_SWAP_CHAIN_DESC1& desc, ID3D12CommandQueue* queue,
                                   IDXGIFactory2* factory, IDXGISwapChain4** output, char* why, size_t size) {
    if (output) *output = nullptr;
    if (!state_ || !output || !queue || !factory || !window) return refuse(why, size, "FSR presenter arguments are incomplete");
    State& s = *state_;
    ComPtr<ID3D12Device> device;
    if (queue->GetDesc().Type != D3D12_COMMAND_LIST_TYPE_DIRECT ||
        FAILED(queue->GetDevice(IID_PPV_ARGS(device.GetAddressOf()))) || device.Get() != s.device.Get())
        return refuse(why, size, "FSR presenter requires the prepared device's direct queue");
    s.queue = queue;
    s.factory = factory;
    s.swapDesc = desc;
    s.swapCreate.header.type = FFX_API_CREATE_CONTEXT_DESC_TYPE_FRAMEGENERATIONSWAPCHAIN_FOR_HWND_DX12;
    s.swapCreate.header.pNext = &s.swapVersion.header;
    s.swapVersion.header.type = FFX_API_CREATE_CONTEXT_DESC_TYPE_FRAMEGENERATIONSWAPCHAIN_VERSION_DX12;
    s.swapVersion.version = FFX_FRAMEGENERATION_SWAPCHAIN_DX12_VERSION;
    s.swapCreate.swapchain = &s.swap;
    s.swapCreate.hwnd = window;
    s.swapCreate.desc = &s.swapDesc;
    s.swapCreate.dxgiFactory = factory;
    s.swapCreate.gameQueue = queue;
    const auto result = s.api.create(&s.swapContext, &s.swapCreate.header, nullptr);
    if (result != FFX_API_RETURN_OK || !s.swap || !s.swapContext) {
        std::snprintf(why, size, "AMD's frame generation swap chain was refused (rc=%u)", unsigned(result));
        return false;
    }
    s.swap->AddRef();
    *output = s.swap;
    return true;
}

bool FsrFgBackend::BeginPresentation(char* why, size_t size) {
    if (!state_ || !state_->swap) return refuse(why, size, "FSR presenter was not created");
    State& s = *state_;
    HRESULT hr = S_OK;
    for (auto& slot : s.slots) {
        if (SUCCEEDED(hr))
            hr = s.device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT,
                                                  IID_PPV_ARGS(slot.allocator.GetAddressOf()));
        if (SUCCEEDED(hr))
            hr = s.device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, slot.allocator.Get(), nullptr,
                                             IID_PPV_ARGS(slot.list.GetAddressOf()));
        if (SUCCEEDED(hr)) hr = slot.list->Close();
    }
    if (SUCCEEDED(hr)) hr = s.device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(s.fence.GetAddressOf()));
    s.event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    if (FAILED(hr) || !s.event) return refuse(why, size, "FSR preparation command resources could not be created");
    if (!Configure(0, false, nullptr)) return refuse(why, size, "AMD's initial frame generation configuration was refused");
    return true;
}

bool FsrFgBackend::Configure(uint32_t id, bool enabled, ID3D12Resource* hudless) {
    State& s = *state_;
    ffxConfigureDescFrameGeneration config{};
    config.header.type = FFX_API_CONFIGURE_DESC_TYPE_FRAMEGENERATION;
    config.swapChain = s.swap;
    config.frameGenerationEnabled = enabled;
    config.frameGenerationCallback = enabled ? &Generate : nullptr;
    config.frameGenerationCallbackUserContext = enabled ? &s : nullptr;
    config.frameID = id;
    config.generationRect = {0, 0, static_cast<int32_t>(s.create.displaySize.width),
                                   static_cast<int32_t>(s.create.displaySize.height)};
    if (hudless) config.HUDLessColor = ffxApiGetResourceDX12(hudless, FFX_API_RESOURCE_STATE_COMPUTE_READ);
    // HUDLessColor is the SDK's extraction alternative to UiTexture mode.
    // The backbuffer already contains the HUD and menus; registering the UI
    // texture too would composite them twice. HOLD/FOLLOW is in that source.
    const auto result = s.api.configure(&s.context, &config.header);
    if (result != FFX_API_RETURN_OK) {
        Fail("configure", result);
        if (enabled) {
            // A rejected update must not leave the previous frame enabled.
            // The feeder will tear this presenter down after this Present.
            config.frameGenerationEnabled = false;
            config.frameGenerationCallback = nullptr;
            config.frameGenerationCallbackUserContext = nullptr;
            config.HUDLessColor = {};
            s.api.configure(&s.context, &config.header);
        }
        s.enabled = false;
        return false;
    }
    s.enabled = enabled;
    return true;
}

FsrFgBackend::Slot* FsrFgBackend::FindSlot(uint32_t id, size_t* indexOut) {
    if (!state_ || !id) return nullptr;
    State& s = *state_;
    for (size_t i = 0; i < kSlots; ++i) {
        if (s.slots[i].renderId == id || s.slots[i].presentationId == id) {
            if (indexOut) *indexOut = i;
            return &s.slots[i];
        }
    }
    return nullptr;
}

FsrFgBackend::Slot* FsrFgBackend::AcquireSlot(uint32_t frameId) {
    if (!state_ || !frameId || Failed()) return nullptr;
    if (Slot* existing = FindSlot(frameId)) return existing;
    State& s = *state_;
    Slot& slot = s.slots[s.nextSlot];
    bool waitPresents = false;
    {
        std::lock_guard<std::recursive_mutex> lock(s.mutex);
        waitPresents = slot.callbackPending || slot.needsPresentWait;
    }
    // Wait without s.mutex: an async SDK callback may need it to finish.
    if (waitPresents && !WaitForPresents()) return nullptr;
    if (slot.fenceValue) {
        if (!WaitFence(slot.fenceValue, "slot reuse fence wait")) return nullptr;
    } else if (slot.touched) {
        if (!DrainQueue("slot reuse queue drain")) return nullptr;
    }
    {
        std::lock_guard<std::recursive_mutex> lock(s.mutex);
        slot.armed = false;
        slot.callbackPending = false;
        slot.needsPresentWait = false;
        slot.renderId = 0;
        slot.presentationId = 0;
        slot.hasHudless = false;
        slot.touched = false;
        slot.fenceValue = 0;
        slot.render = {};
        slot.presentation = {};
    }
    s.nextSlot = (s.nextSlot + 1) % kSlots;
    return &slot;
}

void FsrFgBackend::ClearSlots(bool releaseAllTextures) {
    State& s = *state_;
    std::lock_guard<std::recursive_mutex> lock(s.mutex);
    for (auto& slot : s.slots) {
        slot.hudless.Reset();
        if (releaseAllTextures) {
            slot.motion.Reset();
            slot.depth.Reset();
        }
        slot.fenceValue = 0;
        slot.renderId = 0;
        slot.presentationId = 0;
        slot.hasHudless = false;
        slot.touched = false;
        slot.armed = false;
        slot.callbackPending = false;
        slot.needsPresentWait = false;
        slot.render = {};
        slot.presentation = {};
    }
    s.nextSlot = 0;
    s.activeSlot = kSlots;
}

bool FsrFgBackend::TagRenderInputs(const FgRenderInputs& inputs) {
    const auto refuse = [this](const char* reason) { lastInputRefusal_ = reason; return false; };
    if (!state_ || Failed()) return refuse("not-prepared-or-failed");
    if (!inputs.frameId || !inputs.list || !inputs.motion.resource || !inputs.depth.resource || !inputs.width ||
        !inputs.height) return refuse("no-inputs");
    if (!inputs.camera.valid) return refuse("no-camera-this-frame");
    if (!inputs.camera.parameters.valid) return refuse("camera-parameters");
    if (!std::isfinite(inputs.camera.frameMs) || inputs.camera.frameMs <= 0.f) return refuse("frame-time");
    State& s = *state_;
    const auto& camera = inputs.camera.parameters;
    if (!(camera.nearPlane > 0.f) || !std::isfinite(camera.nearPlane) || camera.farPlane != FLT_MAX ||
        !(camera.verticalFov > 0.f && camera.verticalFov < 3.14159265f) ||
        !(camera.viewSpaceToMeters > 0.f) || !std::isfinite(camera.viewSpaceToMeters)) return refuse("camera-planes");
    const auto depth = inputs.depth.resource->GetDesc(), motion = inputs.motion.resource->GetDesc();
    if (depth.Dimension != D3D12_RESOURCE_DIMENSION_TEXTURE2D || motion.Dimension != D3D12_RESOURCE_DIMENSION_TEXTURE2D ||
        depth.Width != inputs.width || motion.Width != inputs.width ||
        depth.Height != inputs.height || motion.Height != inputs.height ||
        depth.DepthOrArraySize != 1 || motion.DepthOrArraySize != 1 ||
        depth.MipLevels != 1 || motion.MipLevels != 1 ||
        depth.Format != DXGI_FORMAT_R32_FLOAT || motion.Format != DXGI_FORMAT_R16G16_FLOAT ||
        depth.SampleDesc.Count != 1 || motion.SampleDesc.Count != 1) return refuse("texture-shape");
    Slot* slot = AcquireSlot(inputs.frameId);
    if (!slot) return refuse("no-free-slot");
    if (!EnsureTexture(s.device.Get(), slot->motion, inputs.width, inputs.height, motion.Format) ||
        !EnsureTexture(s.device.Get(), slot->depth, inputs.width, inputs.height, depth.Format))
        return refuse("texture-allocation");
    lastInputRefusal_ = "";
    transition(inputs.list, inputs.motion.resource, inputs.motion.state, D3D12_RESOURCE_STATE_COPY_SOURCE);
    transition(inputs.list, inputs.depth.resource, inputs.depth.state, D3D12_RESOURCE_STATE_COPY_SOURCE);
    transition(inputs.list, slot->motion.resource.Get(),
               D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_COPY_DEST);
    transition(inputs.list, slot->depth.resource.Get(),
               D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_COPY_DEST);
    inputs.list->CopyResource(slot->motion.resource.Get(), inputs.motion.resource);
    inputs.list->CopyResource(slot->depth.resource.Get(), inputs.depth.resource);
    transition(inputs.list, inputs.motion.resource, D3D12_RESOURCE_STATE_COPY_SOURCE, inputs.motion.state);
    transition(inputs.list, inputs.depth.resource, D3D12_RESOURCE_STATE_COPY_SOURCE, inputs.depth.state);
    transition(inputs.list, slot->motion.resource.Get(),
               D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    transition(inputs.list, slot->depth.resource.Get(),
               D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    {
        std::lock_guard<std::recursive_mutex> lock(s.mutex);
        slot->render = inputs;
        slot->render.list = nullptr;
        slot->render.motion.resource = nullptr;
        slot->render.depth.resource = nullptr;
        slot->renderId = inputs.frameId;
        slot->touched = true;
    }
    s.submitted = true;
    return true;
}

FgPresentationTags FsrFgBackend::TagPresentation(const FgPresentationInputs& inputs) {
    if (!state_ || Failed() || !inputs.frameId || !inputs.list || !inputs.color.resource ||
        !inputs.hudless.resource || !inputs.uiTexture.resource || !inputs.width || !inputs.height)
        return {false, false};
    State& s = *state_;
    const auto hudlessDesc = inputs.hudless.resource->GetDesc();
    if (hudlessDesc.Dimension != D3D12_RESOURCE_DIMENSION_TEXTURE2D ||
        hudlessDesc.Width != inputs.width || hudlessDesc.Height != inputs.height ||
        hudlessDesc.DepthOrArraySize != 1 || hudlessDesc.MipLevels != 1 ||
        hudlessDesc.Format == DXGI_FORMAT_UNKNOWN || hudlessDesc.SampleDesc.Count != 1)
        return {false, false};
    Slot* slot = AcquireSlot(inputs.frameId);
    if (!slot) return {false, false};
    if (!EnsureTexture(s.device.Get(), slot->hudless, inputs.width, inputs.height, hudlessDesc.Format))
        return {false, false};
    transition(inputs.list, inputs.hudless.resource, inputs.hudless.state, D3D12_RESOURCE_STATE_COPY_SOURCE);
    transition(inputs.list, slot->hudless.resource.Get(),
               D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_COPY_DEST);
    inputs.list->CopyResource(slot->hudless.resource.Get(), inputs.hudless.resource);
    transition(inputs.list, inputs.hudless.resource, D3D12_RESOURCE_STATE_COPY_SOURCE, inputs.hudless.state);
    transition(inputs.list, slot->hudless.resource.Get(),
               D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    {
        std::lock_guard<std::recursive_mutex> lock(s.mutex);
        slot->presentation = inputs;
        slot->presentation.list = nullptr;
        slot->presentation.color.resource = nullptr;
        slot->presentation.hudless.resource = nullptr;
        slot->presentation.uiTexture.resource = nullptr;
        slot->presentationId = inputs.frameId;
        slot->hasHudless = true;
        slot->touched = true;
    }
    s.submitted = true;
    return {};
}

void FsrFgBackend::BeginPresent(uint32_t id, bool hasFrame) {
    if (!state_ || !state_->swap || Failed()) return;
    State& s = *state_;
    DXGI_SWAP_CHAIN_DESC1 desc{};
    if (FAILED(s.swap->GetDesc1(&desc))) { Fail("swap-chain description", 0); return; }
    if (desc.Width != s.create.displaySize.width || desc.Height != s.create.displaySize.height ||
        ffxApiGetSurfaceFormatDX12(desc.Format) != s.create.backBufferFormat) {
        char why[240]{};
        // Wait without the callback lock: a pending SDK callback may need it.
        if (!Drain() || !Configure(id, false, nullptr) || !Drain()) return;
        {
            std::lock_guard<std::recursive_mutex> lock(s.mutex);
            const auto result = s.api.destroy(&s.context, nullptr);
            if (result != FFX_API_RETURN_OK) {
                // Destruction may have partially changed SDK state. Retain
                // its descriptors/resources and never configure or retry it.
                s.drainFailed = true;
                Fail("resize context destruction", result); return;
            }
            if (!MakeContext(desc.Width, desc.Height, desc.Format, why, sizeof(why))) {
                Fail("resize context creation", 0, why); return;
            }
        }
        ClearSlots(false);
        s.oversizedRenderNoted = false;
    }
    size_t slotIndex = kSlots;
    Slot* slot = FindSlot(id, &slotIndex);
    const bool oversizedRender = slot && slot->renderId == id &&
                                 (slot->render.width > s.create.maxRenderSize.width ||
                                  slot->render.height > s.create.maxRenderSize.height);
    if (wanted_ && oversizedRender && !s.oversizedRenderNoted) {
        s.oversizedRenderNoted = true;
        Log::get().note("fsr-fg: render size %ux%u exceeds maxRenderSize %ux%u (display %ux%u); "
                        "interpolation disabled until render size fits display size",
                        slot->render.width, slot->render.height,
                        s.create.maxRenderSize.width, s.create.maxRenderSize.height,
                        desc.Width, desc.Height);
    }
    const bool complete = hasFrame && slot &&
                          slot->renderId == id && slot->presentationId == id &&
                          slot->render.width <= desc.Width && slot->render.height <= desc.Height &&
                          slot->presentation.width == desc.Width && slot->presentation.height == desc.Height &&
                          slot->hudless.resource && slot->hasHudless;
    const bool enabled = wanted_ && complete && !Failed();
    s.currentId = id;
    s.activeSlot = kSlots;
    if (!Configure(id, enabled, enabled ? slot->hudless.resource.Get() : nullptr)) return;
    if (!enabled) return;
    HRESULT hr = (slot->allocator && slot->list) ? slot->allocator->Reset() : E_UNEXPECTED;
    if (SUCCEEDED(hr)) hr = slot->list->Reset(slot->allocator.Get(), nullptr);
    if (FAILED(hr)) { Fail("prepare command reset", static_cast<uint32_t>(hr)); Configure(id, false, nullptr); return; }
    ffxDispatchDescFrameGenerationPrepareV2 prepare{};
    prepare.header.type = FFX_API_DISPATCH_DESC_TYPE_FRAMEGENERATION_PREPARE_V2;
    prepare.commandList = slot->list.Get();
    prepare.frameID = id;
    prepare.renderSize = {slot->render.width, slot->render.height};
    prepare.jitterOffset = {slot->render.jitter.x, slot->render.jitter.y};
    prepare.motionVectorScale = {1.f, 1.f};
    prepare.frameTimeDelta = slot->render.camera.frameMs;
    prepare.reset = slot->render.reset.history;
    const auto& camera = slot->render.camera.parameters;
    // AMD's inverted/infinite convention takes the far limit in cameraNear.
    prepare.cameraNear = camera.farPlane;
    prepare.cameraFar = camera.nearPlane;
    prepare.cameraFovAngleVertical = camera.verticalFov;
    prepare.viewSpaceToMetersFactor = camera.viewSpaceToMeters;
    for (unsigned i = 0; i < 3; ++i) {
        prepare.cameraPosition[i] = camera.position[i];
        prepare.cameraRight[i] = camera.right[i];
        prepare.cameraUp[i] = camera.up[i];
        prepare.cameraForward[i] = camera.forward[i];
    }
    prepare.depth = ffxApiGetResourceDX12(slot->depth.resource.Get(), FFX_API_RESOURCE_STATE_COMPUTE_READ);
    prepare.motionVectors = ffxApiGetResourceDX12(slot->motion.resource.Get(), FFX_API_RESOURCE_STATE_COMPUTE_READ);
    ffxReturnCode_t result;
    {
        std::lock_guard<std::recursive_mutex> lock(s.mutex);
        result = s.api.dispatch(&s.context, &prepare.header);
    }
    hr = slot->list->Close();
    if (result != FFX_API_RETURN_OK || FAILED(hr)) {
        Fail("prepare dispatch", result != FFX_API_RETURN_OK ? result : static_cast<uint32_t>(hr));
        Configure(id, false, nullptr);
        return;
    }
    ID3D12CommandList* lists[] = {slot->list.Get()};
    s.queue->ExecuteCommandLists(1, lists);
    {
        std::lock_guard<std::recursive_mutex> lock(s.mutex);
        s.renderThreadId = GetCurrentThreadId();
        slot->armed = true;
        slot->callbackPending = true;
        slot->needsPresentWait = false;
    }
    s.activeSlot = slotIndex;
    s.submitted = true;
}

ffxReturnCode_t FsrFgBackend::Generate(ffxDispatchDescFrameGeneration* params, void* user) {
    if (!user || !params || !params->commandList) return FFX_API_RETURN_ERROR_PARAMETER;
    State& s = *static_cast<State*>(user);
    std::lock_guard<std::recursive_mutex> lock(s.mutex);
    Slot* slot = nullptr;
    for (auto& candidate : s.slots) {
        if (candidate.armed && static_cast<uint64_t>(candidate.renderId) == params->frameID) {
            slot = &candidate;
            break;
        }
    }
    if (!slot || !slot->hudless.resource || params->numGeneratedFrames != 1 || s.failed.load()) {
        s.failed.store(true);
        return FFX_API_RETURN_ERROR_PARAMETER;
    }
    const auto result = s.api.dispatch(&s.context, &params->header);
    slot->callbackPending = false;
    if (GetCurrentThreadId() != s.renderThreadId) slot->needsPresentWait = true;
    if (result != FFX_API_RETURN_OK) s.failed.store(true);
    return result;
}

bool FsrFgBackend::WaitForPresents() {
    State& s = *state_;
    if (s.drainFailed) return false;
    if (!s.swapContext) return true;
    ffxDispatchDescFrameGenerationSwapChainWaitForPresentsDX12 wait{};
    wait.header.type = FFX_API_DISPATCH_DESC_TYPE_FRAMEGENERATIONSWAPCHAIN_WAIT_FOR_PRESENTS_DX12;
    const auto result = s.api.dispatch(&s.swapContext, &wait.header);
    if (result != FFX_API_RETURN_OK) {
        s.drainFailed = true;
        Fail("wait for SDK presents", result);
        return false;
    }
    return true;
}

bool FsrFgBackend::WaitFence(uint64_t target, const char* what) {
    State& s = *state_;
    if (s.drainFailed) return false;
    if (!target || !s.fence) return true;
    const uint64_t completed = s.fence->GetCompletedValue();
    if (completed == UINT64_MAX) {
        s.drainFailed = true;
        Fail(what, static_cast<uint32_t>(DXGI_ERROR_DEVICE_REMOVED));
        return false;
    }
    if (completed >= target) return true;
    const HRESULT hr = s.fence->SetEventOnCompletion(target, s.event);
    const DWORD waited = SUCCEEDED(hr) ? WaitForSingleObject(s.event, 5000) : WAIT_FAILED;
    if (FAILED(hr) || waited != WAIT_OBJECT_0) {
        s.drainFailed = true;
        Fail(what, FAILED(hr) ? static_cast<uint32_t>(hr) : waited);
        return false;
    }
    return true;
}

bool FsrFgBackend::DrainQueue(const char* what) {
    State& s = *state_;
    if (s.drainFailed) return false;
    if (!s.submitted || !s.queue || !s.fence) return true;
    const uint64_t done = ++s.fenceValue;
    const HRESULT hr = s.queue->Signal(s.fence.Get(), done);
    if (FAILED(hr)) {
        s.drainFailed = true;
        Fail(what, static_cast<uint32_t>(hr));
        return false;
    }
    if (!WaitFence(done, what)) return false;
    s.submitted = false;
    return true;
}

bool FsrFgBackend::Drain() {
    State& s = *state_;
    if (s.drainFailed) return false;
    if (!WaitForPresents()) return false;
    return DrainQueue("prepare queue drain");
}

FgPresentStatus FsrFgBackend::EndPresent(uint32_t id, bool) {
    FgPresentStatus status{};
    status.generationSuppressed = true;
    if (!state_) return status;
    State& s = *state_;
    if (s.drainFailed) return status;
    const size_t active = s.activeSlot;
    s.activeSlot = kSlots;
    Slot* slot = (active < kSlots && (s.slots[active].renderId == id || s.slots[active].presentationId == id))
                     ? &s.slots[active]
                     : FindSlot(id);
    if (!slot) return status;
    // Steady-state presentation records a GPU-only fence; never block the CPU here.
    if (s.queue && s.fence && (slot->armed || slot->touched)) {
        const uint64_t done = ++s.fenceValue;
        const HRESULT hr = s.queue->Signal(s.fence.Get(), done);
        if (SUCCEEDED(hr)) {
            slot->fenceValue = done;
            s.submitted = true;
        } else {
            s.drainFailed = true;
            Fail("present fence signal", static_cast<uint32_t>(hr));
        }
    }
    {
        std::lock_guard<std::recursive_mutex> lock(s.mutex);
        if (slot->callbackPending) slot->needsPresentWait = true;
    }
    status.generationSuppressed = active >= kSlots || !s.enabled || Failed();
    return status;
}

void FsrFgBackend::Pause() {
    wanted_ = false;
    if (!state_) return;
    State& s = *state_;
    // No render-thread Present can start during Pause. First finish SDK work
    // without holding the callback lock, then detach the callbacks. Configure
    // itself may wait for composition; it must also run outside that lock.
    if (!Drain()) return;
    if (s.context && s.swap) Configure(s.currentId, false, nullptr);
    if (!Drain()) return;
    if (!Failed()) ClearSlots(true);
}

bool FsrFgBackend::Failed() const { return state_ && state_->failed.load(); }

void FsrFgBackend::Shutdown() {
    wanted_ = false;
    maximum_ = 0;
    if (!state_) return;
    State& s = *state_;
    Pause();
    if (s.drainFailed) {
        // Context descriptors, callbacks and GPU resource references must
        // survive a failed drain. The process reclaims this retained state.
        Log::get().note("fsr-fg: retaining SDK state after failure until process exit");
        state_.release();
        return;
    }
    {
        // Pause detached callbacks and drained without this lock. Context
        // destruction now serializes with any last callback's return.
        std::lock_guard<std::recursive_mutex> lock(s.mutex);
        if (s.context && s.api.destroy(&s.context, nullptr) != FFX_API_RETURN_OK) {
            state_.release(); return;
        }
        if (s.swapContext && s.api.destroy(&s.swapContext, nullptr) != FFX_API_RETURN_OK) {
            state_.release(); return;
        }
        if (s.swap) s.swap->Release();
    }
    state_.reset();
}

#else
bool FsrFgBackend::Prepare(ID3D12Device*, uint32_t, uint32_t, DXGI_FORMAT, char* why, size_t size) {
    return refuse(why, size, "this build has no AMD FidelityFX SDK");
}
bool FsrFgBackend::CreatePresenter(HWND, const DXGI_SWAP_CHAIN_DESC1&, ID3D12CommandQueue*, IDXGIFactory2*,
                                  IDXGISwapChain4** out, char* why, size_t size) {
    if (out) *out = nullptr;
    return refuse(why, size, "this build has no AMD FidelityFX SDK");
}
bool FsrFgBackend::BeginPresentation(char* why, size_t size) { return refuse(why, size, "this build has no AMD FidelityFX SDK"); }
void FsrFgBackend::Shutdown() {}
bool FsrFgBackend::TagRenderInputs(const FgRenderInputs&) { return false; }
FgPresentationTags FsrFgBackend::TagPresentation(const FgPresentationInputs&) { return {false, false}; }
void FsrFgBackend::SetEnabled(bool on, uint32_t, const char*) { wanted_ = on; }
void FsrFgBackend::BeginPresent(uint32_t, bool) {}
FgPresentStatus FsrFgBackend::EndPresent(uint32_t, bool) { return {}; }
bool FsrFgBackend::Failed() const { return false; }
void FsrFgBackend::Pause() {}
#endif

}  // namespace

std::unique_ptr<IFgBackend> makeFsrFgBackend() { return std::make_unique<FsrFgBackend>(); }
bool fsrFgBackendFailed(const IFgBackend& backend) { return static_cast<const FsrFgBackend&>(backend).Failed(); }
void fsrFgBackendPause(IFgBackend& backend) { static_cast<FsrFgBackend&>(backend).Pause(); }

}  // namespace edvr
