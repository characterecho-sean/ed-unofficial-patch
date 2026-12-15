#include "dlss_fg_backend.h"
#include "fg_backend.h"

#include <cstdio>

#ifndef EDVR_HAVE_STREAMLINE
#define EDVR_HAVE_STREAMLINE 0
#endif

#if EDVR_HAVE_STREAMLINE
#include "../common/frame_generation_policy.h"
#include "../common/log.h"
#include "load_proc.h"

#include <array>
#include <atomic>
#include <mutex>
#include <string>
#include <wrl/client.h>

#include <sl.h>
#include <sl_dlss_g.h>
#include <sl_pcl.h>
#include <sl_reflex.h>
#include <sl_security.h>
#endif

namespace edvr {
namespace {

bool refuse(char* why, size_t size, const char* detail) {
    std::snprintf(why, size, "%s", detail);
    return false;
}

class DlssFgBackend final : public IFgBackend {
public:
    explicit DlssFgBackend(IDlssFgFrameSource* source) : source_(source) {}
#if defined(EDVR_FG_TEST) && EDVR_HAVE_STREAMLINE
    DlssFgBackend(IDlssFgFrameSource* source, const DlssFgTestApi& api) : source_(source) {
        leased_ = source_->AcquireFlatTiming();
        maximum_ = 3;
        token_ = api.token; sleep_ = api.sleep; marker_ = api.marker;
        setOptions_ = api.options; getState_ = api.state;
        reflexOptions_ = api.reflex; pclState_ = api.pcl;
        constants_ = api.constants; tag_ = api.tag;
    }
#endif

    bool Prepare(ID3D12Device*, uint32_t width, uint32_t height, DXGI_FORMAT, char*, size_t) override;
    bool CreatePresenter(HWND, const DXGI_SWAP_CHAIN_DESC1&, ID3D12CommandQueue*, IDXGIFactory2*,
                         IDXGISwapChain4**, char*, size_t) override;
    bool BeginPresentation(char*, size_t) override;
    void Shutdown() override;
    uint32_t MaxGeneratedFrames() const override { return maximum_; }
    bool HudlessMode() const override { return true; }
    // TagPresentation passes the UI texture (kBufferTypeUIColorAndAlpha) beside the HUD-less colour.
    bool HudCanFollow() const override { return true; }
    bool TagRenderInputs(const FgRenderInputs&) override;
    FgPresentationTags TagPresentation(const FgPresentationInputs&) override;
    // Simulation and render timing come from the actual engine boundaries.
    void StartFrame(uint32_t) override {}
    void EndRenderSubmit(uint32_t) override {}
    void SetEnabled(bool enabled, uint32_t, const char*) override { wanted_ = enabled; }
    bool SetGeneratedFrames(uint32_t count) override;
    void BeforePresent(bool stopped) override { if (stopped) Pause(); }
    void BeginPresent(uint32_t, bool) override;
    FgPresentStatus EndPresent(uint32_t, bool) override;
    bool Failed() const;
    void Pause();

private:
    IDlssFgFrameSource* const source_;
    uint32_t maximum_ = 0;
    bool wanted_ = false;

#if EDVR_HAVE_STREAMLINE
    template<class Fn>
    bool Feature(sl::Feature feature, const char* name, Fn*& function) {
        void* address = nullptr;
        if (featureFunction_(feature, name, address) != sl::Result::eOk || !address) return false;
        function = reinterpret_cast<Fn*>(address);
        return true;
    }

    bool Load(char*, size_t);
    bool Emit(uint32_t, DlssFgPhase) noexcept;
    sl::FrameToken* FindFrameToken(uint32_t);
    bool ApplyOptions(bool enabled);
    void Fail(const char*, unsigned);

    HMODULE runtime_ = nullptr;
    bool leased_ = false;
    bool initAttempted_ = false;
    bool attached_ = false;
    bool enabled_ = false;
    std::atomic<bool> failed_{false};
    ID3D12Device* device_ = nullptr;   // FgHost owns the native device
    std::mutex timingMutex_;
    DlssFgFrameOrder timing_;
    struct TokenSlot {
        uint32_t id = 0;
        sl::FrameToken* token = nullptr;
    };
    std::array<TokenSlot, sl::MAX_FRAMES_IN_FLIGHT> tokens_{};
    size_t nextToken_ = 0;
    uint32_t sleepingFrame_ = 0;
    uint32_t renderFrame_ = 0, renderEngineFrame_ = 0;
    uint32_t presentationFrame_ = 0, presentMarkerFrame_ = 0;
    uint32_t desiredFrames_ = 1, appliedFrames_ = 1;
    const sl::ViewportHandle viewport_{0};
    PFun_slInit* init_ = nullptr;
    PFun_slShutdown* shutdown_ = nullptr;
    PFun_slSetD3DDevice* setDevice_ = nullptr;
    PFun_slIsFeatureSupported* supported_ = nullptr;
    PFun_slUpgradeInterface* upgrade_ = nullptr;
    PFun_slGetNativeInterface* native_ = nullptr;
    PFun_slGetFeatureFunction* featureFunction_ = nullptr;
    PFun_slGetNewFrameToken* token_ = nullptr;
    PFun_slSetConstants* constants_ = nullptr;
    PFun_slSetTagForFrame* tag_ = nullptr;
    PFun_slDLSSGSetOptions* setOptions_ = nullptr;
    PFun_slDLSSGGetState* getState_ = nullptr;
    PFun_slReflexSetOptions* reflexOptions_ = nullptr;
    PFun_slReflexSleep* sleep_ = nullptr;
    PFun_slPCLSetMarker* marker_ = nullptr;
    PFun_slPCLGetState* pclState_ = nullptr;
#endif
};

#if EDVR_HAVE_STREAMLINE

using Microsoft::WRL::ComPtr;

constexpr wchar_t kInterposer[] = L"sl.interposer.dll";

std::wstring runtimeFolder() {
    HMODULE self = nullptr;
    if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                            reinterpret_cast<LPCWSTR>(&makeDlssFgBackend), &self)) return {};
    wchar_t path[MAX_PATH]{};
    const DWORD len = GetModuleFileNameW(self, path, MAX_PATH);
    const wchar_t* slash = len && len < MAX_PATH ? wcsrchr(path, L'\\') : nullptr;
    return slash ? std::wstring(path, static_cast<size_t>(slash + 1 - path)) + L"streamline\\" : std::wstring();
}

void logStreamline(sl::LogType type, const char* message) {
    if (message && type != sl::LogType::eInfo) Log::get().note("dlss-fg: Streamline: %s", message);
}

bool DlssFgBackend::Load(char* why, size_t size) {
    const std::wstring folder = runtimeFolder();
    if (folder.empty()) return refuse(why, size, "ED-UP's Streamline folder could not be located");
    if (GetModuleHandleW(kInterposer)) return refuse(why, size, "a Streamline interposer is already loaded");
    const wchar_t* required[] = {kInterposer, L"sl.common.dll", L"sl.dlss_g.dll", L"sl.pcl.dll",
                                 L"sl.reflex.dll", L"nvngx_dlssg.dll"};
    for (const wchar_t* name : required) {
        const std::wstring path = folder + name;
        const DWORD attrs = GetFileAttributesW(path.c_str());
        if (attrs == INVALID_FILE_ATTRIBUTES || (attrs & FILE_ATTRIBUTE_DIRECTORY)) {
            std::snprintf(why, size, "%ls is missing from ED-UP's Streamline folder", name);
            return false;
        }
    }
    const std::wstring path = folder + kInterposer;
    if (!sl::security::verifyEmbeddedSignature(path.c_str()))
        return refuse(why, size, "the Streamline interposer's NVIDIA signature could not be verified");
    runtime_ = LoadLibraryExW(path.c_str(), nullptr, LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (!runtime_) return refuse(why, size, "the Streamline interposer could not be loaded");
    wchar_t loaded[MAX_PATH]{};
    const DWORD len = GetModuleFileNameW(runtime_, loaded, MAX_PATH);
    if (!len || len >= MAX_PATH || _wcsicmp(loaded, path.c_str()) != 0)
        return refuse(why, size, "the loader returned a different Streamline interposer");
    if (!loadProc(runtime_, "slInit", init_) || !loadProc(runtime_, "slShutdown", shutdown_) ||
        !loadProc(runtime_, "slSetD3DDevice", setDevice_) || !loadProc(runtime_, "slIsFeatureSupported", supported_) ||
        !loadProc(runtime_, "slUpgradeInterface", upgrade_) || !loadProc(runtime_, "slGetNativeInterface", native_) ||
        !loadProc(runtime_, "slGetFeatureFunction", featureFunction_) || !loadProc(runtime_, "slGetNewFrameToken", token_) ||
        !loadProc(runtime_, "slSetConstants", constants_) || !loadProc(runtime_, "slSetTagForFrame", tag_))
        return refuse(why, size, "the Streamline interposer lacks a required API");

    const sl::Feature features[] = {sl::kFeatureDLSS_G, sl::kFeatureReflex, sl::kFeaturePCL};
    const wchar_t* pluginFolder = folder.c_str();
    sl::Preferences preferences;
    preferences.flags = sl::PreferenceFlags::eUseManualHooking | sl::PreferenceFlags::eUseDXGIFactoryProxy |
                        sl::PreferenceFlags::eDisableCLStateTracking | sl::PreferenceFlags::eUseFrameBasedResourceTagging;
    preferences.renderAPI = sl::RenderAPI::eD3D12;
    preferences.featuresToLoad = features;
    preferences.numFeaturesToLoad = 3;
    preferences.pathsToPlugins = &pluginFolder;
    preferences.numPathsToPlugins = 1;
    preferences.logMessageCallback = &logStreamline;
    preferences.engine = sl::EngineType::eCustom;
    preferences.engineVersion = "Odyssey";
    preferences.projectId = "6f2c7c6e-3d5a-4b91-8e0d-2a9f4c1b7e33";  // ED-UP's NGX identity, also used by dlaa.cpp
    initAttempted_ = true;
    const auto result = init_(preferences, sl::kSDKVersion);
    if (result == sl::Result::eOk) return true;
    std::snprintf(why, size, "Streamline manual initialization failed (%u)", unsigned(result));
    return false;
}

bool DlssFgBackend::Prepare(ID3D12Device* device, uint32_t width, uint32_t height, DXGI_FORMAT, char* why, size_t size) {
    if (const char* unavailable = dlssFgUnavailableReason(source_)) return refuse(why, size, unavailable);
    if (!source_->AcquireFlatTiming()) return refuse(why, size, "flat timing admission was refused");
    leased_ = true;
    if (!device || !width || !height) return refuse(why, size, "an isolated DX12 device and output size are required");
    if (!Load(why, size)) return false;
    device_ = device;
    LUID luid = device->GetAdapterLuid();
    sl::AdapterInfo adapter;
    adapter.deviceLUID = reinterpret_cast<uint8_t*>(&luid);
    adapter.deviceLUIDSizeInBytes = sizeof(luid);
    for (sl::Feature feature : {sl::kFeatureDLSS_G, sl::kFeatureReflex, sl::kFeaturePCL}) {
        const auto result = supported_(feature, adapter);
        if (result == sl::Result::eOk) continue;
        std::snprintf(why, size, "Streamline does not support feature %u on the presenter adapter (%u)",
                      unsigned(feature), unsigned(result));
        return false;
    }
    if (setDevice_(device) != sl::Result::eOk) return refuse(why, size, "Streamline refused the isolated DX12 device");
    if (!Feature(sl::kFeatureDLSS_G, "slDLSSGSetOptions", setOptions_) ||
        !Feature(sl::kFeatureDLSS_G, "slDLSSGGetState", getState_) ||
        !Feature(sl::kFeatureReflex, "slReflexSetOptions", reflexOptions_) ||
        !Feature(sl::kFeatureReflex, "slReflexSleep", sleep_) ||
        !Feature(sl::kFeaturePCL, "slPCLSetMarker", marker_) ||
        !Feature(sl::kFeaturePCL, "slPCLGetState", pclState_))
        return refuse(why, size, "a required DLSS-G, Reflex or PCL entry point is unavailable");

    sl::DLSSGState state;
    if (getState_(viewport_, state, nullptr) != sl::Result::eOk || !state.numFramesToGenerateMax)
        return refuse(why, size, "Streamline reported no generated frames on the presenter adapter");
    if (width < state.minWidthOrHeight || height < state.minWidthOrHeight)
        return refuse(why, size, "the presenter size is below Streamline's reported minimum");
    maximum_ = clampGeneratedFrames(3, state.numFramesToGenerateMax);
    return true;
}

bool DlssFgBackend::CreatePresenter(HWND window, const DXGI_SWAP_CHAIN_DESC1& desc, ID3D12CommandQueue* queue,
                                    IDXGIFactory2* factory, IDXGISwapChain4** output, char* why, size_t size) {
    ComPtr<ID3D12Device> actualDevice;
    if (!factory || !queue || FAILED(queue->GetDevice(IID_PPV_ARGS(actualDevice.GetAddressOf()))) ||
        actualDevice.Get() != device_)
        return refuse(why, size, "the presenter queue is not on the isolated DX12 device");
    // In v2.14.16 slUpgradeInterface creates an owning DXGIFactory proxy
    // and keeps the native factory intact. Only the private factory reaches it.
    void* upgraded = factory;
    if (upgrade_(&upgraded) != sl::Result::eOk || !upgraded || upgraded == factory)
        return refuse(why, size, "Streamline did not wrap the isolated presenter factory");
    ComPtr<IDXGIFactory> proxyBase;
    proxyBase.Attach(static_cast<IDXGIFactory*>(upgraded));
    ComPtr<IDXGIFactory2> proxyFactory;
    ComPtr<IDXGISwapChain1> swap;
    if (FAILED(proxyBase.As(&proxyFactory)) ||
        FAILED(proxyFactory->CreateSwapChainForHwnd(queue, window, &desc, nullptr, nullptr, swap.GetAddressOf())) || !swap)
        return refuse(why, size, "Streamline could not create the isolated DX12 swap chain");
    ComPtr<IDXGISwapChain4> presenter;
    if (FAILED(swap.As(&presenter))) return refuse(why, size, "the isolated swap chain does not support IDXGISwapChain4");
    void* base = nullptr;
    if (native_(presenter.Get(), &base) != sl::Result::eOk || !base)
        return refuse(why, size, "the native DX12 swap-chain interface is unavailable");
    ComPtr<IUnknown> nativeSwap;
    nativeSwap.Attach(static_cast<IUnknown*>(base));
    ComPtr<IUnknown> presenterIdentity, nativeIdentity;
    if (FAILED(presenter.As(&presenterIdentity)) || FAILED(nativeSwap.As(&nativeIdentity)) ||
        presenterIdentity.Get() == nativeIdentity.Get())
        return refuse(why, size, "Streamline returned an unwrapped presenter");
    *output = presenter.Detach();
    return true;
}

bool DlssFgBackend::BeginPresentation(char* why, size_t size) {
    sl::ReflexOptions reflex;
    reflex.mode = sl::ReflexMode::eLowLatency;
    sl::PCLState pcl;
    if (reflexOptions_(reflex) != sl::Result::eOk || pclState_(pcl) != sl::Result::eOk || !pcl.statsWindowMessage)
        return refuse(why, size, "Streamline Reflex/PCL could not start");
    if (!ApplyOptions(false)) return refuse(why, size, "Streamline refused the initial DLSS-G options");
    attached_ = source_->Attach(this, [](void* context, uint32_t id, DlssFgPhase phase) noexcept {
        // The producer can issue simulation/input/render events. Only the
        // actual isolated Present supplies the last two timing markers.
        if (phase == DlssFgPhase::PresentStart || phase == DlssFgPhase::PresentEnd) return false;
        return static_cast<DlssFgBackend*>(context)->Emit(id, phase);
    }, pcl.statsWindowMessage);
    return attached_ || refuse(why, size, "the flat engine stopped admitting timing callbacks");
}

void DlssFgBackend::Shutdown() {
    if (attached_) source_->Detach();
    attached_ = false;
    bool stopped = true;
    if (initAttempted_) {
        const auto result = shutdown_();
        stopped = result == sl::Result::eOk || result == sl::Result::eErrorNotInitialized;
        if (!stopped) Fail("shutdown", unsigned(result));
        initAttempted_ = false;
    }
    if (runtime_ && stopped) FreeLibrary(runtime_);
    runtime_ = nullptr;
    if (leased_) source_->Release(stopped);
    leased_ = false;
}

void DlssFgBackend::Fail(const char* operation, unsigned result) {
    if (!failed_.exchange(true)) Log::get().note("dlss-fg: %s failed (%u)", operation, result);
}

bool DlssFgBackend::Failed() const { return failed_.load(); }

sl::FrameToken* DlssFgBackend::FindFrameToken(uint32_t id) {
    for (const auto& slot : tokens_) {
        if (slot.id == id && slot.token && uint32_t(*slot.token) == id) return slot.token;
    }
    return nullptr;
}

bool DlssFgBackend::Emit(uint32_t id, DlssFgPhase phase) noexcept {
    std::unique_lock lock(timingMutex_);
    if (Failed() || (sleepingFrame_ && (phase == DlssFgPhase::SimulationStart || sleepingFrame_ == id)) ||
        !timing_.Accept(id, phase)) return false;
    sl::FrameToken* frame = nullptr;
    if (phase == DlssFgPhase::SimulationStart) {
        const auto tokenResult = token_(frame, &id);
        if (tokenResult != sl::Result::eOk || !frame) {
            Fail("frame token", unsigned(tokenResult));
            return false;
        }
        tokens_[nextToken_] = {id, frame};
        nextToken_ = (nextToken_ + 1) % tokens_.size();
        // No new token can be allocated while the simulation thread paces.
        // Rendering and presentation of earlier frames remain free to finish.
        sleepingFrame_ = id;
        lock.unlock();
        const auto result = sleep_(*frame);
        lock.lock();
        sleepingFrame_ = 0;
        if (Failed()) return false;
        if (result != sl::Result::eOk) {
            Fail("Reflex Sleep", unsigned(result));
            return false;
        }
    } else {
        frame = FindFrameToken(id);
        if (!frame) return false;
    }
    constexpr sl::PCLMarker markers[] = {
        sl::PCLMarker::eSimulationStart, sl::PCLMarker::ePCLatencyPing, sl::PCLMarker::eSimulationEnd,
        sl::PCLMarker::eRenderSubmitStart, sl::PCLMarker::eRenderSubmitEnd, sl::PCLMarker::ePresentStart,
        sl::PCLMarker::ePresentEnd};
    const auto result = marker_(markers[static_cast<unsigned>(phase)], *frame);
    if (result == sl::Result::eOk) return true;
    Fail("PCL marker", unsigned(result));
    return false;
}

sl::float4x4 matrix(const float (&rows)[4][4]) {
    sl::float4x4 out;
    for (unsigned i = 0; i < 4; ++i) out.row[i] = {rows[i][0], rows[i][1], rows[i][2], rows[i][3]};
    return out;
}

sl::float3 vector(const float (&v)[3]) { return {v[0], v[1], v[2]}; }

sl::Resource resource(const FgResource& value) {
    return {sl::ResourceType::eTex2d, value.resource, static_cast<uint32_t>(value.state)};
}

constexpr auto kCopyWhileValid = sl::ResourceLifecycle::eOnlyValidNow;

bool DlssFgBackend::TagRenderInputs(const FgRenderInputs& inputs) {
    DlssFgFrame frame;
    if (!attached_ || Failed() || !inputs.list || !inputs.motion.resource || !inputs.depth.resource ||
        !inputs.width || !inputs.height || !inputs.camera.valid ||
        !source_->Frame(inputs.frameId, frame) || !frame.engineFrame || !frame.cameraValid) return false;
    sl::Constants constants;
    constants.cameraViewToClip = matrix(frame.viewToClip);
    constants.clipToCameraView = matrix(frame.clipToView);
    constants.clipToPrevClip = matrix(frame.clipToPreviousClip);
    constants.prevClipToClip = matrix(frame.previousClipToClip);
    constants.cameraPos = vector(frame.position);
    constants.cameraUp = vector(frame.up);
    constants.cameraRight = vector(frame.right);
    constants.cameraFwd = vector(frame.forward);
    constants.cameraNear = frame.nearPlane;
    constants.cameraFar = frame.farPlane;
    constants.cameraFOV = frame.fovRadians;
    constants.cameraAspectRatio = frame.aspect;
    constants.depthInverted = frame.depthInverted ? sl::eTrue : sl::eFalse;
    constants.motionVectorsDilated = frame.motionDilated ? sl::eTrue : sl::eFalse;
    constants.motionVectorsJittered = frame.motionJittered ? sl::eTrue : sl::eFalse;
    constants.cameraMotionIncluded = sl::eTrue;
    constants.motionVectors3D = sl::eFalse;
    constants.reset = inputs.reset.history ? sl::eTrue : sl::eFalse;
    constants.jitterOffset = {inputs.jitter.x, inputs.jitter.y};
    constants.mvecScale = {1.f / float(inputs.width), 1.f / float(inputs.height)};
    // slGetNewFrameToken returns a borrowed slot in an SDK ring. Keep this
    // use in the same critical section as the engine marker calls.
    std::lock_guard lock(timingMutex_);
    sl::FrameToken* token = FindFrameToken(frame.engineFrame);
    if (!token) return false;
    auto result = constants_(constants, *token, viewport_);
    if (result != sl::Result::eOk) {
        Fail("set frame constants", unsigned(result));
        return false;
    }
    const sl::Extent extent{0, 0, inputs.width, inputs.height};
    sl::Resource motion = resource(inputs.motion), depth = resource(inputs.depth);
    const sl::ResourceTag tags[] = {{&motion, sl::kBufferTypeMotionVectors, kCopyWhileValid, &extent},
                                    {&depth, sl::kBufferTypeDepth, kCopyWhileValid, &extent}};
    result = tag_(*token, viewport_, tags, 2, inputs.list);
    if (result != sl::Result::eOk) {
        Fail("tag motion and depth", unsigned(result));
        return false;
    }
    renderFrame_ = inputs.frameId;
    renderEngineFrame_ = frame.engineFrame;
    return true;
}

FgPresentationTags DlssFgBackend::TagPresentation(const FgPresentationInputs& inputs) {
    if (Failed() || !inputs.list || inputs.frameId != renderFrame_) return {false, false};
    std::lock_guard lock(timingMutex_);
    sl::FrameToken* token = FindFrameToken(renderEngineFrame_);
    if (!token) return {false, false};
    const sl::Extent extent{0, 0, inputs.width, inputs.height};
    sl::Resource hud = resource(inputs.hudless), ui = resource(inputs.uiTexture);
    // Both feeder textures can be reused by D3D11 after this list's fence.
    // Streamline records its own copies here, before that fence is signalled.
    const sl::ResourceTag tags[] = {
        {inputs.hudless.resource ? &hud : nullptr, sl::kBufferTypeHUDLessColor, kCopyWhileValid, &extent},
        {inputs.hudless.resource && inputs.uiTexture.resource ? &ui : nullptr,
         sl::kBufferTypeUIColorAndAlpha, kCopyWhileValid, &extent}};
    const auto result = tag_(*token, viewport_, tags, 2, inputs.list);
    if (result != sl::Result::eOk) {
        Fail("tag HUD-less color and UI", unsigned(result));
        return {false, false};
    }
    presentationFrame_ = inputs.frameId;
    return {};
}

bool DlssFgBackend::ApplyOptions(bool enabled) {
    sl::DLSSGOptions options;
    options.mode = enabled ? sl::DLSSGMode::eOn : sl::DLSSGMode::eOff;
    options.numFramesToGenerate = desiredFrames_;
    const auto result = setOptions_(viewport_, options);
    if (result != sl::Result::eOk) {
        Fail(enabled ? "enable generation" : "disable generation", unsigned(result));
        return false;
    }
    enabled_ = enabled;
    appliedFrames_ = desiredFrames_;
    return true;
}

bool DlssFgBackend::SetGeneratedFrames(uint32_t count) {
    desiredFrames_ = clampGeneratedFrames(count, maximum_);
    return desiredFrames_ != 0;
}

void DlssFgBackend::Pause() {
    wanted_ = false;
    if (enabled_) ApplyOptions(false);
}

void DlssFgBackend::BeginPresent(uint32_t hostFrame, bool hasFrame) {
    DlssFgFrame frame;
    presentMarkerFrame_ = 0;
    if (attached_ && hasFrame && source_->Frame(hostFrame, frame) && Emit(frame.engineFrame, DlssFgPhase::PresentStart))
        presentMarkerFrame_ = frame.engineFrame;
    const bool complete = presentMarkerFrame_ && renderFrame_ == hostFrame &&
                          renderEngineFrame_ == presentMarkerFrame_ && presentationFrame_ == hostFrame;
    // A menu/loading frame may have no matching simulation or render inputs.
    // Disable just this Present; SDK failures still fault the session.
    const bool enable = wanted_ && complete && !Failed();
    if (enable != enabled_ || (enable && desiredFrames_ != appliedFrames_)) ApplyOptions(enable);
}

FgPresentStatus DlssFgBackend::EndPresent(uint32_t, bool hasFrame) {
    if (presentMarkerFrame_) Emit(presentMarkerFrame_, DlssFgPhase::PresentEnd);
    presentMarkerFrame_ = 0;
    if (!hasFrame || Failed()) return {};
    sl::DLSSGState state;
    const auto result = getState_(viewport_, state, nullptr);
    if (result != sl::Result::eOk || (enabled_ && state.status != sl::DLSSGStatus::eOk)) {
        Fail("present status", result == sl::Result::eOk ? unsigned(state.status) : unsigned(result));
        return {};
    }
    LARGE_INTEGER time{};
    QueryPerformanceCounter(&time);
    return {true, state.numFramesActuallyPresented, time.QuadPart};
}

#else

bool DlssFgBackend::Prepare(ID3D12Device*, uint32_t, uint32_t, DXGI_FORMAT, char* why, size_t size) {
    return refuse(why, size, "this build has no Streamline SDK");
}
bool DlssFgBackend::CreatePresenter(HWND, const DXGI_SWAP_CHAIN_DESC1&, ID3D12CommandQueue*, IDXGIFactory2*,
                                    IDXGISwapChain4**, char* why, size_t size) {
    return refuse(why, size, "this build has no Streamline SDK");
}
bool DlssFgBackend::BeginPresentation(char* why, size_t size) { return refuse(why, size, "this build has no Streamline SDK"); }
void DlssFgBackend::Shutdown() {}
bool DlssFgBackend::TagRenderInputs(const FgRenderInputs&) { return false; }
FgPresentationTags DlssFgBackend::TagPresentation(const FgPresentationInputs&) { return {false, false}; }
bool DlssFgBackend::SetGeneratedFrames(uint32_t) { return false; }
void DlssFgBackend::BeginPresent(uint32_t, bool) {}
FgPresentStatus DlssFgBackend::EndPresent(uint32_t, bool) { return {}; }
bool DlssFgBackend::Failed() const { return false; }
void DlssFgBackend::Pause() {}

#endif

}  // namespace

std::unique_ptr<IFgBackend> makeDlssFgBackend(IDlssFgFrameSource* source) {
    return std::make_unique<DlssFgBackend>(source);
}

#if defined(EDVR_FG_TEST) && EDVR_HAVE_STREAMLINE
std::unique_ptr<IFgBackend> makeDlssFgBackendForTest(IDlssFgFrameSource* source, const DlssFgTestApi& api) {
    return std::make_unique<DlssFgBackend>(source, api);
}
#endif

const char* dlssFgUnavailableReason(const IDlssFgFrameSource* source) {
#if EDVR_HAVE_STREAMLINE
    return source ? nullptr : "a correlated flat engine timing source is unavailable";
#else
    (void)source;
    return "this build has no Streamline SDK";
#endif
}

bool dlssFgBackendFailed(const IFgBackend& backend) { return static_cast<const DlssFgBackend&>(backend).Failed(); }
void dlssFgBackendPause(IFgBackend& backend) { static_cast<DlssFgBackend&>(backend).Pause(); }

}  // namespace edvr
