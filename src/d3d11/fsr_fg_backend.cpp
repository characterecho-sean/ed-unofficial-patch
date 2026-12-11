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
#include <mutex>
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
    bool TagRenderInputs(const FgRenderInputs&) override;
    FgPresentationTags TagPresentation(const FgPresentationInputs&) override;
    void StartFrame(uint32_t) override {}
    void EndRenderSubmit(uint32_t) override {}
    void SetEnabled(bool on, uint32_t, const char*) override { wanted_ = on; }
    bool SetGeneratedFrames(uint32_t count) override { return count > 0 && maximum_ == 1; }
    void BeforePresent(bool stopped) override { if (stopped) Pause(); }
    void BeginPresent(uint32_t, bool) override;
    FgPresentStatus EndPresent(uint32_t, bool) override;
    bool Failed() const;
    void Pause();

private:
    uint32_t maximum_ = 0;
    bool wanted_ = false;
#if EDVR_HAVE_FSR4
    struct State;
    std::unique_ptr<State> state_;
    bool MakeContext(uint32_t, uint32_t, DXGI_FORMAT, char*, size_t);
    bool Configure(uint32_t, bool, bool);
    bool Drain();
    void Fail(const char*, uint32_t, const char* = nullptr);
    static ffxReturnCode_t Generate(ffxDispatchDescFrameGeneration*, void*);
#endif
};

#if EDVR_HAVE_FSR4
using Microsoft::WRL::ComPtr;

struct FsrFgBackend::State {
    FidelityFxApi api;
    ComPtr<ID3D12Device> device;
    ComPtr<ID3D12CommandQueue> queue;
    ComPtr<IDXGIFactory2> factory;
    ComPtr<ID3D12CommandAllocator> allocator;
    ComPtr<ID3D12GraphicsCommandList> list;
    ComPtr<ID3D12Fence> fence;
    HANDLE event = nullptr;
    uint64_t fenceValue = 0;
    bool submitted = false;
    bool enabled = false;
    bool drainFailed = false;
    std::atomic<bool> failed{false};
    // Generate runs inside the SDK's Present path. The render thread owns all
    // other calls; the mutex also protects context access from that callback.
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
    FgRenderInputs render;
    FgPresentationInputs presentation;
    // Strong references also retain shared resources after a failed drain.
    ComPtr<ID3D12Resource> motion, depth, color, hudless, ui;
    uint32_t currentId = 0;
    uint64_t providerId = 0;
    ~State() { if (event) CloseHandle(event); }
};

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
    HRESULT hr = s.device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(s.allocator.GetAddressOf()));
    if (SUCCEEDED(hr)) hr = s.device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, s.allocator.Get(), nullptr,
                                                     IID_PPV_ARGS(s.list.GetAddressOf()));
    if (SUCCEEDED(hr)) hr = s.list->Close();
    if (SUCCEEDED(hr)) hr = s.device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(s.fence.GetAddressOf()));
    s.event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    if (FAILED(hr) || !s.event) return refuse(why, size, "FSR preparation command resources could not be created");
    if (!Configure(0, false, false)) return refuse(why, size, "AMD's initial frame generation configuration was refused");
    return true;
}

bool FsrFgBackend::Configure(uint32_t id, bool enabled, bool withHud) {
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
    if (withHud) config.HUDLessColor = ffxApiGetResourceDX12(s.hudless.Get(), FFX_API_RESOURCE_STATE_COMPUTE_READ);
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

bool FsrFgBackend::TagRenderInputs(const FgRenderInputs& inputs) {
    if (!state_ || Failed() || !inputs.list || !inputs.motion.resource || !inputs.depth.resource ||
        !inputs.width || !inputs.height || !inputs.camera.valid || !inputs.camera.parameters.valid ||
        !std::isfinite(inputs.camera.frameMs) || inputs.camera.frameMs <= 0.f) return false;
    State& s = *state_;
    const auto& camera = inputs.camera.parameters;
    if (!(camera.nearPlane > 0.f) || !std::isfinite(camera.nearPlane) || camera.farPlane != FLT_MAX ||
        !(camera.verticalFov > 0.f && camera.verticalFov < 3.14159265f) ||
        !(camera.viewSpaceToMeters > 0.f) || !std::isfinite(camera.viewSpaceToMeters)) return false;
    const auto depth = inputs.depth.resource->GetDesc(), motion = inputs.motion.resource->GetDesc();
    if (depth.Dimension != D3D12_RESOURCE_DIMENSION_TEXTURE2D || motion.Dimension != D3D12_RESOURCE_DIMENSION_TEXTURE2D ||
        depth.Width != inputs.width || motion.Width != inputs.width ||
        depth.Height != inputs.height || motion.Height != inputs.height ||
        depth.Format != DXGI_FORMAT_R32_FLOAT || motion.Format != DXGI_FORMAT_R16G16_FLOAT ||
        depth.SampleDesc.Count != 1 || motion.SampleDesc.Count != 1) return false;
    s.render = inputs;
    s.motion = inputs.motion.resource;
    s.depth = inputs.depth.resource;
    return true;
}

FgPresentationTags FsrFgBackend::TagPresentation(const FgPresentationInputs& inputs) {
    if (!state_ || Failed() || !inputs.list || !inputs.color.resource || !inputs.hudless.resource ||
        !inputs.uiTexture.resource || !inputs.width || !inputs.height)
        return {false, false};
    State& s = *state_;
    s.presentation = inputs;
    s.color = inputs.color.resource;
    s.hudless = inputs.hudless.resource;
    s.ui = inputs.uiTexture.resource;
    return {};
}

void transition(ID3D12GraphicsCommandList* list, ID3D12Resource* resource,
                D3D12_RESOURCE_STATES from, D3D12_RESOURCE_STATES to) {
    if (!resource || from == to) return;
    D3D12_RESOURCE_BARRIER barrier{};
    barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    barrier.Transition = {resource, D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES, from, to};
    list->ResourceBarrier(1, &barrier);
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
        if (!Drain() || !Configure(id, false, false) || !Drain()) return;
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
    }
    const bool complete = hasFrame && s.render.frameId == id && s.presentation.frameId == id &&
                          s.render.width <= desc.Width && s.render.height <= desc.Height &&
                          s.presentation.width == desc.Width && s.presentation.height == desc.Height &&
                          s.hudless && s.ui;
    const bool enabled = wanted_ && complete && !Failed();
    s.currentId = id;
    if (!Configure(id, enabled, enabled)) return;
    if (!enabled) return;
    HRESULT hr = s.allocator->Reset();
    if (SUCCEEDED(hr)) hr = s.list->Reset(s.allocator.Get(), nullptr);
    if (FAILED(hr)) { Fail("prepare command reset", static_cast<uint32_t>(hr)); Configure(id, false, false); return; }
    transition(s.list.Get(), s.motion.Get(), s.render.motion.state, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    transition(s.list.Get(), s.depth.Get(), s.render.depth.state, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    ffxDispatchDescFrameGenerationPrepareV2 prepare{};
    prepare.header.type = FFX_API_DISPATCH_DESC_TYPE_FRAMEGENERATION_PREPARE_V2;
    prepare.commandList = s.list.Get();
    prepare.frameID = id;
    prepare.renderSize = {s.render.width, s.render.height};
    prepare.jitterOffset = {s.render.jitter.x, s.render.jitter.y};
    prepare.motionVectorScale = {1.f, 1.f};
    prepare.frameTimeDelta = s.render.camera.frameMs;
    prepare.reset = s.render.reset.history;
    const auto& camera = s.render.camera.parameters;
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
    prepare.depth = ffxApiGetResourceDX12(s.depth.Get(), FFX_API_RESOURCE_STATE_COMPUTE_READ);
    prepare.motionVectors = ffxApiGetResourceDX12(s.motion.Get(), FFX_API_RESOURCE_STATE_COMPUTE_READ);
    ffxReturnCode_t result;
    {
        std::lock_guard<std::recursive_mutex> lock(s.mutex);
        result = s.api.dispatch(&s.context, &prepare.header);
    }
    transition(s.list.Get(), s.depth.Get(), D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, s.render.depth.state);
    transition(s.list.Get(), s.motion.Get(), D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, s.render.motion.state);
    hr = s.list->Close();
    if (result != FFX_API_RETURN_OK || FAILED(hr)) {
        Fail("prepare dispatch", result != FFX_API_RETURN_OK ? result : static_cast<uint32_t>(hr));
        Configure(id, false, false);
        return;
    }
    ID3D12CommandList* lists[] = {s.list.Get()};
    s.queue->ExecuteCommandLists(1, lists);
    s.submitted = true;
}

ffxReturnCode_t FsrFgBackend::Generate(ffxDispatchDescFrameGeneration* params, void* user) {
    if (!user || !params || !params->commandList) return FFX_API_RETURN_ERROR_PARAMETER;
    State& s = *static_cast<State*>(user);
    std::lock_guard<std::recursive_mutex> lock(s.mutex);
    if (params->frameID != s.currentId || params->numGeneratedFrames != 1 || s.failed.load()) {
        s.failed.store(true);
        return FFX_API_RETURN_ERROR_PARAMETER;
    }
    auto* list = static_cast<ID3D12GraphicsCommandList*>(params->commandList);
    transition(list, s.hudless.Get(), s.presentation.hudless.state, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    const auto result = s.api.dispatch(&s.context, &params->header);
    transition(list, s.hudless.Get(), D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, s.presentation.hudless.state);
    if (result != FFX_API_RETURN_OK) s.failed.store(true);
    return result;
}

bool FsrFgBackend::Drain() {
    State& s = *state_;
    if (s.drainFailed) return false;
    if (s.swapContext) {
        ffxDispatchDescFrameGenerationSwapChainWaitForPresentsDX12 wait{};
        wait.header.type = FFX_API_DISPATCH_DESC_TYPE_FRAMEGENERATIONSWAPCHAIN_WAIT_FOR_PRESENTS_DX12;
        const auto result = s.api.dispatch(&s.swapContext, &wait.header);
        if (result != FFX_API_RETURN_OK) { s.drainFailed = true; Fail("wait for SDK presents", result); return false; }
    }
    if (!s.submitted) return true;
    const uint64_t done = ++s.fenceValue;
    HRESULT hr = s.queue->Signal(s.fence.Get(), done);
    if (SUCCEEDED(hr)) hr = s.fence->SetEventOnCompletion(done, s.event);
    const DWORD waited = SUCCEEDED(hr) ? WaitForSingleObject(s.event, 5000) : WAIT_FAILED;
    if (FAILED(hr) || waited != WAIT_OBJECT_0) {
        s.drainFailed = true;
        Fail("prepare queue drain", FAILED(hr) ? static_cast<uint32_t>(hr) : waited); return false;
    }
    s.submitted = false;
    return true;
}

FgPresentStatus FsrFgBackend::EndPresent(uint32_t, bool) {
    if (state_) {
        // The feeder has one set of shared inputs. Wait for SDK composition,
        // then the direct queue before the producer can overwrite that set.
        // No guessed multiplier is published as an actual presented count.
        Drain();
        state_->render.frameId = state_->presentation.frameId = 0;
    }
    return {};
}

void FsrFgBackend::Pause() {
    wanted_ = false;
    if (!state_) return;
    State& s = *state_;
    // No render-thread Present can start during Pause. First finish SDK work
    // without holding the callback lock, then detach the callbacks. Configure
    // itself may wait for composition; it must also run outside that lock.
    if (!Drain()) return;
    if (s.context && s.swap) Configure(s.currentId, false, false);
    if (!Drain()) return;
    if (!Failed()) {
        s.motion.Reset(); s.depth.Reset(); s.color.Reset(); s.hudless.Reset(); s.ui.Reset();
        s.render = {}; s.presentation = {};
    }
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
