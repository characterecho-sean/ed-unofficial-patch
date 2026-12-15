#include "fg_d3d11_feeder.h"

#include <windows.h>
#include <d3d11.h>
#include <dxgi1_2.h>
#include <cstdio>
#include <atomic>

#include "../common/config.h"
#include "../common/frame_generation_config.h"
#include "../common/log.h"
#include "../common/runtime_profile.h"
#include "../common/temporal_mode.h"
#include "xess_fg.h"
#include "xess_fg_backend.h"

#ifndef EDVR_HAVE_XESS
#define EDVR_HAVE_XESS 0
#endif
#ifndef EDVR_HAVE_STREAMLINE
#define EDVR_HAVE_STREAMLINE 0
#endif
#ifndef EDVR_HAVE_FSR4
#define EDVR_HAVE_FSR4 0
#endif

#if EDVR_HAVE_XESS || EDVR_HAVE_STREAMLINE || EDVR_HAVE_FSR4
#include <array>
#include <cmath>
#include <cstdarg>
#include <cstring>
#include <utility>
#include <d3d11_4.h>
#include <wrl/client.h>
#include "d3d11_dx12_bridge.h"
#include "fg_host.h"
#include "fg_camera_parameters.h"
#include "fg_com_identity.h"
#include "fg_frame_time.h"
#include "fg_backend_factory.h"
#include "fg_d3d11_handoff.h"
#include "flat_compute_readback.h"
#include "flat_cpu_trace.h"
#include "xess_engine.h"

using Microsoft::WRL::ComPtr;
#endif

namespace edvr {
namespace {

std::atomic<FgSessionBackend> g_sessionBackend{FgSessionBackend{}};

#if EDVR_HAVE_XESS || EDVR_HAVE_STREAMLINE || EDVR_HAVE_FSR4

constexpr UINT kPlainBuffers = 2;
constexpr DWORD kGpuWaitMs = 5000;

// Re-read only when the configuration changes (Config::generation()). The render thread's.
struct FgSettings {
    uint32_t generation = ~0u;
    FgRequest request;
    bool temporal = false;
    double hudThresholdDeg = hudmotion::kDefaultThresholdDeg;   // advanced.xess_fg_hud_motion_threshold
};
FgSettings g_settings;

const FgSettings& settings() {
    Config& cfg = Config::get();
    const uint32_t generation = cfg.generation();   // read before the values (config.h)
    if (generation != g_settings.generation) {
        g_settings.generation = generation;
        g_settings.request = configuredFrameGeneration(cfg);
        g_settings.temporal = temporalModeEnabled(cfg.requestedTemporalMode());
        const float threshold = cfg.getFloat("advanced.xess_fg_hud_motion_threshold", float(hudmotion::kDefaultThresholdDeg));
        g_settings.hudThresholdDeg = std::isfinite(threshold) && threshold >= 0.f ? double(threshold) : hudmotion::kDefaultThresholdDeg;
    }
    return g_settings;
}

struct CommandSlot {
    ComPtr<ID3D12CommandAllocator> allocator;
    ComPtr<ID3D12GraphicsCommandList> list;
};

struct SharedRenderTexture {
    ComPtr<ID3D11Texture2D> d11;
    ComPtr<IDXGIKeyedMutex> key;
    ComPtr<ID3D12Resource> d12;
};

struct SharedRenderInputs {
    SharedRenderTexture motion, depth;
    uint32_t width = 0, height = 0;
    FgJitter jitter;
    bool reset = false;
};

struct Bridge {
    explicit Bridge(FgChoice selected, FgBackendInstance instance)
        : choice(selected), backend(instance.backend.get()), backendFailed(instance.failed), backendPause(instance.pause),
          host(std::move(instance.backend), instance.logTag, "no render inputs were submitted for this frame",
               instance.statusName) {}

    // Released after the host, device and queue. The host keeps COM references
    // until its destructor, including after StopPresentation.
    struct RuntimeModule {
        HMODULE handle = nullptr;
        ~RuntimeModule() { if (handle) FreeLibrary(handle); }
    } d12Module;
    ComPtr<ID3D11Device> d11;
    ComPtr<ID3D11DeviceContext> context;
    ComPtr<ID3D11DeviceContext4> ctx4;
    ComPtr<ID3D12Device> d12;
    ComPtr<ID3D12CommandQueue> queue;
    bool sharedXessQueue = false;
    // The bridge's own fences, each signalled by one queue only, so neither value can go backwards: `in` by D3D11
    // (Elite's frame is in the shared texture), `out` by D3D12 (the copy into the proxy finished; D3D11 and the CPU
    // wait on it). XeSS-SR's fence and counter are never touched.
    ComPtr<ID3D12Fence> in12, out12;
    ComPtr<ID3D11Fence> in11, out11;
    FgD3d11Handoff handoff;
    uint64_t waitedOut = 0;
    HANDLE outEvent = nullptr;
    // After a fault: a plain D3D11 flip swap chain on the real window, which Elite's frame is copied into instead.
    ComPtr<IDXGISwapChain1> plain;
    FgFeederPresentation routes;
    bool presenterFullscreen = false;
    HWND hidden = nullptr, real = nullptr;
    bool keepHiddenWindow = false;   // the old swap chain may still live on it (xessFgRelease)
    IDXGISwapChain* hiddenSwap = nullptr;   // Elite's; not owned
    // Elite's back buffer, copied each Present into this texture both APIs see.
    ComPtr<ID3D11Texture2D> shared11;
    ComPtr<IDXGIKeyedMutex> sharedKey;
    ComPtr<ID3D12Resource> shared12;
    SharedRenderInputs renderInputs;
    FgD3d11FrameSources sources;
    uint32_t nativeCandidateId = 0, nativeInputsId = 0;
    FgCopiedInputHistory copiedHistory;
    // The HUD-less picture: the game's output copy without the HUD layer and before the menus (xessFgNoteHudless).
    ComPtr<ID3D11Texture2D> hudless11;
    ComPtr<IDXGIKeyedMutex> hudlessKey;
    ComPtr<ID3D12Resource> hudless12;
    uint64_t hudlessFromCopy = 0, hudlessFromBackBuffer = 0, hudlessRefused = 0, hudlessTagFailed = 0;
    uint64_t hudHold = 0, hudFollow = 0;   // of hudlessFromCopy: the cockpit HUD left out (HOLD) or in (FOLLOW, fg_hud_motion.h)
    // Render inputs, counted with the hud-less line: what fgD3d11PublishTemporalInputs did, and whether the backend took the tags.
    uint64_t inputsPublished = 0, inputsNoTextures = 0, inputsSetupFailed = 0, inputsCopyFailed = 0, inputsCameraUnusable = 0;
    uint64_t renderTagsAccepted = 0, renderTagsRefused = 0;
    uint64_t resolvesSeen = 0, resolvesSkipped = 0;          // fgD3d11NoteResolveForInputs
    const char* resolveSkipWhy = "";
    uint64_t publishWrongContext = 0, publishNotWanted = 0, publishNoCamera = 0, publishNativeXess = 0;
    uint64_t publishWrongContextTotal = 0;   // never reset: the context mismatch is described once a session
    int64_t lastPublishTicks = 0;            // QueryPerformanceCounter at the last camera note (fgFrameTimeMs)
    const char* inputsCameraWhy = "";        // fgCameraParameters' refusal on the last unusable camera
    const char* renderTagWhy = "";           // FgHost::LastInputRefusal after the last refused tag
    uint64_t hudlessReportMs = 0;
    bool hudlessRefusalNoted = false;
    // The UI texture (mode BACKBUFFER_HUDLESS_UITEXTURE): what the HUD-less picture lacks, with its alpha, for XeSS-FG to lay over.
    ComPtr<ID3D11Texture2D> uiScratch;            // RGBA8, premultiplied colour and alpha, written by uiLayerFlatUiTexture
    ComPtr<ID3D11UnorderedAccessView> uiScratchUav;
    ComPtr<ID3D11RenderTargetView> uiScratchRtv;  // the on-foot HUD replay: the game's HUD draws are issued into it once more
    uint32_t onFootFrameId = 0;                   // the frame the on-foot counters last counted a frame for
    uint64_t onFootFrames = 0, onFootDraws = 0, onFootReplayed = 0, onFootSizeMismatch = 0, onFootNoRtv = 0, onFootNoBlend = 0;
    bool onFootPairNoted = false;
    ComPtr<ID3D11Texture2D> ui11;                 // the shared copy
    ComPtr<IDXGIKeyedMutex> uiKey;
    ComPtr<ID3D12Resource> ui12;
    uint64_t uiFromLayer = 0, uiCleared = 0, uiFailed = 0, uiTagFailed = 0;
    UINT width = 0, height = 0;
    DXGI_FORMAT format = DXGI_FORMAT_UNKNOWN;   // the proxy's (an sRGB request mapped to its UNORM twin)
    std::array<CommandSlot, FgD3d11Handoff::kSlots> ring;
    bool queueStuck = false;         // a wait on the D3D12 queue timed out: its work may still be running
    UINT hiddenFlags = 0;            // Elite's swap chain flags, logged at bridge ready
    // The bridge's state is not locked: every call on Elite's swap chain must come from the thread that presents.
    // The first call from another thread is logged (threadCheck).
    DWORD presentThread = 0;
    bool threadNoted = false;
    const FgChoice choice;
    IFgBackend* const backend;
    bool (*const backendFailed)(const IFgBackend&);
    void (*const backendPause)(IFgBackend&);
    FgHost host;
    // The shared textures, all released together: makeShared, syncProxy, fallBack and the destructor.
    void releaseShared() {
        shared12.Reset(); sharedKey.Reset(); shared11.Reset();
        renderInputs = {};
        sources = {};
        nativeCandidateId = nativeInputsId = 0;
        copiedHistory.Clear();
        hudless12.Reset(); hudlessKey.Reset(); hudless11.Reset();
        ui12.Reset(); uiKey.Reset(); ui11.Reset(); uiScratchRtv.Reset(); uiScratchUav.Reset(); uiScratch.Reset();
    }
    ~Bridge() {
        host.StopPresentation();
        plain.Reset();
        for (CommandSlot& slot : ring) { slot.list.Reset(); slot.allocator.Reset(); }
        releaseShared();
        in11.Reset(); out11.Reset(); in12.Reset(); out12.Reset();
        queue.Reset(); d12.Reset(); ctx4.Reset(); context.Reset(); d11.Reset();
        if (outEvent) CloseHandle(outEvent);
        if (hidden && !keepHiddenWindow) DestroyWindow(hidden);
    }
};

// Render-thread owner. A static destructor would release graphics objects
// under the loader lock during process exit.
Bridge* g_bridge = nullptr;

// The module that owns a COM object's vtable: names who implements it (Windows' d3d11.dll, or a wrapper in a chained DLL).
void vtableOwner(IUnknown* object, char* out, size_t outSize) {
    std::snprintf(out, outSize, "none");
    if (!object) return;
    HMODULE module = nullptr;
    const void* vtable = *reinterpret_cast<void* const*>(object);
    if (!GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                            static_cast<const char*>(vtable), &module) || !module) {
        std::snprintf(out, outSize, "no module (%p)", vtable);
        return;
    }
    char path[MAX_PATH] = {};
    GetModuleFileNameA(module, path, MAX_PATH);
    const char* name = std::strrchr(path, '\\');
    std::snprintf(out, outSize, "%s", name ? name + 1 : path);
}

// One line for the first publication from a context other than the bridge's: both contexts, their COM identities, their
// devices, and which module implements each, so a wrapper in the chain shows by name.
void describeContextMismatch(Bridge& b, ID3D11DeviceContext* ctx) {
    ComPtr<IUnknown> ctxId, bridgeId;
    if (ctx) ctx->QueryInterface(IID_PPV_ARGS(ctxId.GetAddressOf()));
    if (b.context) b.context->QueryInterface(IID_PPV_ARGS(bridgeId.GetAddressOf()));
    ComPtr<ID3D11Device> ctxDevice;
    if (ctx) ctx->GetDevice(ctxDevice.GetAddressOf());
    ComPtr<ID3D11DeviceContext> ctxDeviceImmediate;
    if (ctxDevice) ctxDevice->GetImmediateContext(ctxDeviceImmediate.GetAddressOf());
    char ctxOwner[MAX_PATH], bridgeOwner[MAX_PATH], ctxDevOwner[MAX_PATH], bridgeDevOwner[MAX_PATH];
    vtableOwner(ctx, ctxOwner, sizeof(ctxOwner));
    vtableOwner(b.context.Get(), bridgeOwner, sizeof(bridgeOwner));
    vtableOwner(ctxDevice.Get(), ctxDevOwner, sizeof(ctxDevOwner));
    vtableOwner(b.d11.Get(), bridgeDevOwner, sizeof(bridgeDevOwner));
    Log::get().note("%s: render inputs come from another context: resolve context %p (identity %p, vtable in %s, device %p in %s, "
                    "its immediate context %p); bridge context %p (identity %p, vtable in %s, device %p in %s); same identity=%d "
                    "same device=%d",
                    b.host.Tag(), static_cast<void*>(ctx), static_cast<void*>(ctxId.Get()), ctxOwner,
                    static_cast<void*>(ctxDevice.Get()), ctxDevOwner, static_cast<void*>(ctxDeviceImmediate.Get()),
                    static_cast<void*>(b.context.Get()), static_cast<void*>(bridgeId.Get()), bridgeOwner,
                    static_cast<void*>(b.d11.Get()), bridgeDevOwner, ctxId && ctxId == bridgeId ? 1 : 0,
                    ctxDevice && ctxDevice.Get() == b.d11.Get() ? 1 : 0);
}
bool g_vendorSessionFailed = false;

IDXGISwapChain* presenter(const Bridge& b) {
    if (b.plain) return b.plain.Get();
    return !b.routes.FellBack() ? b.host.Presenter() : nullptr;
}

// A fault while the bridge runs: logged once, and the next step falls back to the plain swap chain (fallBack).
void fault(Bridge& b, const char* format, ...) {
    if (!b.routes.Fault()) return;
    char text[240];
    va_list args;
    va_start(args, format);
    std::vsnprintf(text, sizeof(text), format, args);
    va_end(args);
    Log::get().note("%s: %s; frame generation stops for this session, and Elite's frame goes to the window "
                    "through a plain D3D11 swap chain", b.host.Tag(), text);
    char problem[240];
    std::snprintf(problem, sizeof(problem), "stopped: %s", text);
    xessFgNoteProblem(problem);
}

void checkBackend(Bridge& b) {
    if (!b.backendFailed || !b.backendFailed(*b.backend)) return;
    g_vendorSessionFailed = true;
    fault(b, "%s runtime failed", frameGenerationName(b.choice));
}

void pauseBackend(Bridge& b) {
    if (b.backendPause) b.backendPause(*b.backend);
    checkBackend(b);
}

FgAdapterVendor adapterVendorFor(IUnknown* device) {
    if (!device) return FgAdapterVendor::Unknown;
    ComPtr<IDXGIDevice> dxgi;
    ComPtr<IDXGIAdapter> adapter;
    DXGI_ADAPTER_DESC desc{};
    if (FAILED(device->QueryInterface(IID_PPV_ARGS(dxgi.GetAddressOf()))) ||
        FAILED(dxgi->GetAdapter(adapter.GetAddressOf())) ||
        FAILED(adapter->GetDesc(&desc)))
        return FgAdapterVendor::Unknown;
    return fgAdapterVendorFromId(desc.VendorId);
}

// Share the XeSS-SR queue when it is selected at launch. The independent
// queue needs only the game's adapter and the frame generation SDK.
bool openD3D12(Bridge& b, IUnknown* device, bool xessSr, char* why, size_t whySize) {
    if (!device || FAILED(device->QueryInterface(IID_PPV_ARGS(b.d11.GetAddressOf())))) {
        std::snprintf(why, whySize, "the swap chain's device is not a D3D11 device");
        return false;
    }
    b.d11->GetImmediateContext(b.context.GetAddressOf());
    // A wrapper in the chain (EDHM's d3d11_edhm.dll) gave the game its own device and context; the game's draws and the flat
    // resolve reach the runtime's, and publish on that context. Work on the runtime's context and its device.
    if (b.context) {
        ComPtr<ID3D11DeviceContext> runtime;
        runtime.Attach(fgRuntimeObject(b.context.Get()));
        if (runtime && runtime.Get() != b.context.Get()) {
            ComPtr<ID3D11Device> runtimeDevice;
            runtime->GetDevice(runtimeDevice.GetAddressOf());
            if (runtimeDevice) {
                char contextOwner[MAX_PATH], runtimeOwner[MAX_PATH];
                vtableOwner(b.context.Get(), contextOwner, sizeof(contextOwner));
                vtableOwner(runtimeDevice.Get(), runtimeOwner, sizeof(runtimeOwner));
                Log::get().note("%s: the swap chain's device is wrapped (context vtable in %s); using the context and device "
                                "behind it (device vtable in %s)", b.host.Tag(), contextOwner, runtimeOwner);
                b.context = runtime;
                b.d11 = runtimeDevice;
            }
        }
    }
    if (!b.context || FAILED(b.context.As(&b.ctx4))) {
        std::snprintf(why, whySize, "the D3D11 context has no ID3D11DeviceContext4");
        return false;
    }
    XessD3D12Bridge shared{};
    const char* reason = nullptr;
    if (xessSr && xessBorrowDx12Queue(b.d11.Get(), &shared, &reason)) {
        b.d12.Attach(shared.d12);
        b.queue.Attach(shared.queue);
        b.sharedXessQueue = true;
    } else {
        if (reason) Log::get().note("%s: XeSS-SR queue unavailable (%s); opening the frame generation queue", b.host.Tag(), reason);
        DXGI_ADAPTER_DESC adapter{};
        if (!d3d11Dx12OpenDevice(b.d11.Get(), &b.d12Module.handle, b.d12.GetAddressOf(), &adapter, why, whySize)) return false;
        D3D12_COMMAND_QUEUE_DESC desc{};
        desc.Type = D3D12_COMMAND_LIST_TYPE_DIRECT;
        const HRESULT hr = b.d12->CreateCommandQueue(&desc, IID_PPV_ARGS(b.queue.GetAddressOf()));
        if (FAILED(hr)) {
            std::snprintf(why, whySize, "frame generation command queue failed 0x%08X", unsigned(hr));
            return false;
        }
    }
    ComPtr<ID3D11Device5> device5;
    const HRESULT query = b.d11.As(&device5);
    if (FAILED(query)) {
        std::snprintf(why, whySize, "bridge fence: ID3D11Device5 unavailable 0x%08X", unsigned(query));
        return false;
    }
    char fenceWhy[192] = "";
    if (!d3d11Dx12MakeFence(device5.Get(), b.d12.Get(), b.in12.GetAddressOf(), b.in11.GetAddressOf(),
                            nullptr, fenceWhy, sizeof(fenceWhy)) ||
        !d3d11Dx12MakeFence(device5.Get(), b.d12.Get(), b.out12.GetAddressOf(), b.out11.GetAddressOf(),
                            nullptr, fenceWhy, sizeof(fenceWhy))) {
        std::snprintf(why, whySize, "bridge fence: %s", fenceWhy);
        return false;
    }
    b.outEvent = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    if (!b.outEvent) {
        std::snprintf(why, whySize, "bridge fence event failed (Win32=%lu)", GetLastError());
        return false;
    }
    return true;
}

// Blocks (bounded) until the out fence reaches `value`. Fills `why` on a timeout or a removed device.
bool waitOut(Bridge& b, uint64_t value, char* why, size_t whySize) {
    if (!value) return true;
    uint64_t completed = b.out12->GetCompletedValue();
    if (completed == UINT64_MAX) {
        std::snprintf(why, whySize, "D3D12 device removed (reason 0x%08X)", unsigned(b.d12->GetDeviceRemovedReason()));
        return false;
    }
    if (completed >= value) return true;
    ResetEvent(b.outEvent);
    const HRESULT hr = b.out12->SetEventOnCompletion(value, b.outEvent);
    if (FAILED(hr)) {
        std::snprintf(why, whySize, "SetEventOnCompletion failed 0x%08X", unsigned(hr));
        return false;
    }
    const DWORD result = WaitForSingleObject(b.outEvent, kGpuWaitMs);
    completed = b.out12->GetCompletedValue();
    if (result != WAIT_OBJECT_0 || completed < value || completed == UINT64_MAX) {
        b.queueStuck = completed != UINT64_MAX;   // still running (not removed): its resources may be in use
        std::snprintf(why, whySize, "the D3D12 queue did not reach %llu within %lu ms (completed %llu)",
                      static_cast<unsigned long long>(value), static_cast<unsigned long>(kGpuWaitMs),
                      static_cast<unsigned long long>(completed));
        return false;
    }
    return true;
}

// Waits until the queue has finished everything submitted so far (resize, fallback, teardown). Fails at once once a
// wait has timed out (queueStuck): a second 5 s wait on a queue that missed one only delays the fallback.
bool drainQueue(Bridge& b, char* why, size_t whySize) {
    if (!b.queue || !b.out12) return true;
    if (b.queueStuck) {
        std::snprintf(why, whySize, "an earlier wait on the D3D12 queue timed out");
        return false;
    }
    const uint64_t value = b.handoff.NextOut();
    const HRESULT hr = b.queue->Signal(b.out12.Get(), value);
    if (FAILED(hr)) {
        std::snprintf(why, whySize, "queue Signal failed 0x%08X", unsigned(hr));
        return false;
    }
    return waitOut(b, value, why, whySize);
}

bool drainQueue(Bridge& b) {
    char why[200] = "";
    if (drainQueue(b, why, sizeof(why))) return true;
    Log::get().note("%s: queue drain failed: %s", b.host.Tag(), why);
    return false;
}

// The queue did not drain: the copy lists, their allocators and the shared texture may still be in use on the GPU, so
// they are moved out of the bridge and never released (a few MB, once per session at most). The bridge's own resets
// and destructor then find nothing of them to free.
void keepQueueResources(Bridge& b) {
    struct Kept {
        std::array<CommandSlot, FgD3d11Handoff::kSlots> ring;
        ComPtr<ID3D12Resource> shared12;
        ComPtr<IDXGIKeyedMutex> sharedKey;
        ComPtr<ID3D11Texture2D> shared11;
        ComPtr<ID3D12Resource> hudless12, ui12;
        ComPtr<IDXGIKeyedMutex> hudlessKey, uiKey;
        ComPtr<ID3D11Texture2D> hudless11, ui11, uiScratch;
        ComPtr<ID3D12Fence> in12, out12;
        ComPtr<ID3D12CommandQueue> queue;
        SharedRenderInputs renderInputs;
        HMODULE d12Module;
    };
    Kept* kept = new Kept();   // never deleted, on purpose
    kept->ring = std::move(b.ring);
    kept->shared12 = std::move(b.shared12);
    kept->sharedKey = std::move(b.sharedKey);
    kept->shared11 = std::move(b.shared11);
    kept->hudless12 = std::move(b.hudless12);
    kept->ui12 = std::move(b.ui12);
    kept->hudlessKey = std::move(b.hudlessKey);
    kept->hudless11 = std::move(b.hudless11);
    kept->uiKey = std::move(b.uiKey);
    kept->ui11 = std::move(b.ui11);
    kept->uiScratch = std::move(b.uiScratch);
    kept->in12 = b.in12;
    kept->out12 = b.out12;
    kept->queue = b.queue;
    kept->renderInputs = std::move(b.renderInputs);
    kept->d12Module = std::exchange(b.d12Module.handle, nullptr);
    Log::get().note("%s: the D3D12 queue did not finish; the bridge's copy lists and shared texture are kept, "
                    "not released, in case the GPU still uses them", b.host.Tag());
}

DXGI_FORMAT proxyFormatFor(UINT format) {
    switch (static_cast<DXGI_FORMAT>(format)) {
    case DXGI_FORMAT_R8G8B8A8_UNORM:
    case DXGI_FORMAT_R8G8B8A8_UNORM_SRGB: return DXGI_FORMAT_R8G8B8A8_UNORM;
    case DXGI_FORMAT_B8G8R8A8_UNORM:
    case DXGI_FORMAT_B8G8R8A8_UNORM_SRGB: return DXGI_FORMAT_B8G8R8A8_UNORM;
    case DXGI_FORMAT_R10G10B10A2_UNORM: return DXGI_FORMAT_R10G10B10A2_UNORM;
    default: return DXGI_FORMAT_UNKNOWN;   // FP16 scRGB and anything else: XeSS-FG takes none of them
    }
}

// The plain fallback swap chain's format for Elite's back buffer: what a flip-model swap chain accepts, in the
// same copy family. FP16 is fine here; it is only XeSS-FG that refuses it.
DXGI_FORMAT plainFormatFor(UINT format) {
    switch (static_cast<DXGI_FORMAT>(format)) {
    case DXGI_FORMAT_R16G16B16A16_FLOAT: return DXGI_FORMAT_R16G16B16A16_FLOAT;
    default: return proxyFormatFor(format);
    }
}

void clientSize(HWND window, UINT* width, UINT* height) {
    RECT rect{};
    if (window && GetClientRect(window, &rect)) {
        if (width && !*width) *width = static_cast<UINT>(rect.right - rect.left);
        if (height && !*height) *height = static_cast<UINT>(rect.bottom - rect.top);
    }
    if (width && !*width) *width = 8;
    if (height && !*height) *height = 8;
}

HWND makeHiddenWindow() {
    static ATOM atom = 0;
    HINSTANCE instance = nullptr;
    GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                       reinterpret_cast<LPCWSTR>(&xessFgBridged), &instance);
    if (!atom) {
        WNDCLASSEXW wc{};
        wc.cbSize = sizeof(wc);
        wc.lpfnWndProc = DefWindowProcW;
        wc.hInstance = instance;
        wc.lpszClassName = L"EDVR.XeSSFG.Hidden";
        atom = RegisterClassExW(&wc);
        if (!atom) return nullptr;
    }
    // Never shown: Elite's D3D11 swap chain lives on it and is never presented.
    return CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE, MAKEINTATOM(atom), L"ED-UP XeSS-FG", WS_POPUP,
                           0, 0, 8, 8, nullptr, nullptr, instance, nullptr);
}

bool makeRing(Bridge& b, char* why, size_t whySize) {
    for (CommandSlot& slot : b.ring) {
        HRESULT hr = b.d12->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(slot.allocator.GetAddressOf()));
        if (SUCCEEDED(hr))
            hr = b.d12->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, slot.allocator.Get(), nullptr,
                                          IID_PPV_ARGS(slot.list.GetAddressOf()));
        if (SUCCEEDED(hr)) hr = slot.list->Close();
        if (FAILED(hr)) {
            std::snprintf(why, whySize, "D3D12 command list failed 0x%08X", unsigned(hr));
            return false;
        }
    }
    return true;
}

bool shareTexture(Bridge& b, UINT width, UINT height, DXGI_FORMAT format, const char* role,
                  ComPtr<ID3D11Texture2D>& tex11, ComPtr<IDXGIKeyedMutex>& key, ComPtr<ID3D12Resource>& tex12,
                  char* why, size_t whySize) {
    HANDLE handle = nullptr;
    const bool opened = d3d11Dx12ShareTexture(b.d11.Get(), b.d12.Get(), width, height, format, false,
                                              role, tex11.GetAddressOf(), key.GetAddressOf(), tex12.GetAddressOf(),
                                              &handle, why, whySize);
    if (handle) CloseHandle(handle);   // both opened objects keep the resource
    if (opened)
        Log::get().note("%s: shared %s %ux%u format=%u D3D11->D3D12 open ok", b.host.Tag(), role, width, height, unsigned(format));
    else
        Log::get().note("%s: refused: %s", b.host.Tag(), why);
    return opened;
}

bool makeRenderInputs(Bridge& b, UINT width, UINT height) {
    auto& inputs = b.renderInputs;
    if (width == inputs.width && height == inputs.height) return inputs.motion.d12 && inputs.depth.d12;
    if (inputs.motion.d12 && !drainQueue(b)) {
        fault(b, "queue drain before changing the render input size to %ux%u failed", width, height);
        return false;
    }
    inputs = {};
    b.copiedHistory.Clear();
    inputs.width = width;
    inputs.height = height;
    char why[192] = "";
    auto share = [&](SharedRenderTexture& tex, DXGI_FORMAT format, const char* role) {
        return shareTexture(b, width, height, format, role, tex.d11, tex.key, tex.d12, why, sizeof(why));
    };
    if (share(inputs.motion, DXGI_FORMAT_R16G16_FLOAT, "frame-generation motion") &&
        share(inputs.depth, DXGI_FORMAT_R32_FLOAT, "frame-generation depth")) return true;
    // Keep the failed size so an unsupported share does not retry every frame.
    inputs.motion = {};
    inputs.depth = {};
    return false;
}

bool makeShared(Bridge& b, char* why, size_t whySize) {
    b.releaseShared();
    char reason[192] = "";
    if (!shareTexture(b, b.width, b.height, b.format, "frame-generation back buffer",
                      b.shared11, b.sharedKey, b.shared12, reason, sizeof(reason))) {
        std::snprintf(why, whySize, "shared back buffer: %s", reason[0] ? reason : "unknown");
        return false;
    }
    if (!b.host.HudlessMode()) return true;   // nothing tags a HUD-less picture or a UI texture
    // The HUD-less picture is not fatal: without it, every frame is tagged from the back buffer (submitToProxy).
    reason[0] = '\0';
    if (!shareTexture(b, b.width, b.height, b.format, "HUD-less color",
                      b.hudless11, b.hudlessKey, b.hudless12, reason, sizeof(reason))) {
        b.hudless12.Reset(); b.hudlessKey.Reset(); b.hudless11.Reset();   // a half-made share is not used
        Log::get().note("%s: hud-less picture not made: %s; the frames are tagged from the back buffer",
                        b.host.Tag(), reason[0] ? reason : "unknown");
    }
    {
        D3D11_TEXTURE2D_DESC desc{};
        desc.Width = b.width;
        desc.Height = b.height;
        desc.MipLevels = desc.ArraySize = 1;
        desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        desc.SampleDesc.Count = 1;
        desc.BindFlags = D3D11_BIND_UNORDERED_ACCESS | D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET;
        reason[0] = '\0';
        if (FAILED(b.d11->CreateTexture2D(&desc, nullptr, b.uiScratch.GetAddressOf())) ||
            FAILED(b.d11->CreateUnorderedAccessView(b.uiScratch.Get(), nullptr, b.uiScratchUav.GetAddressOf())) ||
            FAILED(b.d11->CreateRenderTargetView(b.uiScratch.Get(), nullptr, b.uiScratchRtv.GetAddressOf())) ||
            !shareTexture(b, b.width, b.height, DXGI_FORMAT_R8G8B8A8_UNORM, "UI texture",
                          b.ui11, b.uiKey, b.ui12, reason, sizeof(reason))) {
            std::snprintf(why, whySize, "UI texture: %s", reason[0] ? reason : "the scratch texture was refused");
            return false;
        }
    }
    return true;
}

// Elite's back buffer and its description. The hidden swap chain is never presented, so buffer 0 is always the one
// Elite drew into, whatever its swap effect.
bool sourceBuffer(IDXGISwapChain* hidden, ComPtr<ID3D11Texture2D>& back, D3D11_TEXTURE2D_DESC* desc) {
    if (!hidden || FAILED(hidden->GetBuffer(0, IID_PPV_ARGS(back.ReleaseAndGetAddressOf()))) || !back) return false;
    back->GetDesc(desc);
    return true;
}

// The proxy and the shared texture follow Elite's back buffer: after each resize, and at Present if a resize was
// missed, or at an unchanged size when `force` (syncPresenter). A format XeSS-FG cannot present is a fault (the plain swap
// chain takes FP16).
void syncProxy(Bridge& b, UINT width, UINT height, UINT sourceFormat, bool force = false) {
    if (b.routes.Failed() || !b.host.Presenter()) return;
    const DXGI_FORMAT format = proxyFormatFor(sourceFormat);
    if (format == DXGI_FORMAT_UNKNOWN) {
        fault(b, "Elite's back buffer is now format %u, which frame generation does not present (RGBA8, BGRA8, RGB10A2)", sourceFormat);
        return;
    }
    if (!force && width == b.width && height == b.height && format == b.format && b.shared11) return;
    pauseBackend(b);
    if (b.routes.Failed()) return;
    char why[240] = "";
    // The proxy's back buffers are referenced by submitted copies; XeSS-FG asks for those to finish first.
    if (!drainQueue(b, why, sizeof(why))) {
        fault(b, "queue drain before the resize to %ux%u failed: %s", width, height, why);
        return;
    }
    b.releaseShared();
    const HRESULT hr = b.host.Resize(width, height, format);
    if (FAILED(hr)) {
        fault(b, "the proxy refused the resize to %ux%u format=%u (0x%08X)", width, height, unsigned(format), unsigned(hr));
        return;
    }
    b.width = width;
    b.height = height;
    b.format = format;
    if (!makeShared(b, why, sizeof(why))) {
        fault(b, "resize to %ux%u: %s", width, height, why);
        return;
    }
    b.host.InvalidateEnableState();   // re-assert after the size change; frame generation resets its history across it
    Log::get().note("%s: resized to %ux%u format=%u", b.host.Tag(), width, height, unsigned(format));
}

// The plain swap chain follows Elite's back buffer the same way.
bool syncPlain(Bridge& b, UINT width, UINT height, UINT sourceFormat, bool force = false) {
    if (!b.plain) return false;
    const DXGI_FORMAT format = plainFormatFor(sourceFormat);
    DXGI_SWAP_CHAIN_DESC1 desc{};
    if (FAILED(b.plain->GetDesc1(&desc)) || format == DXGI_FORMAT_UNKNOWN) {
        if (force)
            Log::get().note("%s: plain swap chain not resized after the fullscreen switch: its description is unreadable, or "
                            "Elite's back buffer format %u has no flip-model format", b.host.Tag(), sourceFormat);
        return false;
    }
    if (!force && desc.Width == width && desc.Height == height && desc.Format == format) return true;
    const HRESULT hr = b.plain->ResizeBuffers(0, width, height, format, desc.Flags);
    static unsigned lines = 0;
    if (force || lines++ < 8)   // a fullscreen switch's resize always, since its absence is the black screen
        Log::get().note("%s: plain swap chain resized to %ux%u format=%u (0x%08X)", b.host.Tag(), width, height, unsigned(format), unsigned(hr));
    return SUCCEEDED(hr);
}

// The presenting swap chain follows Elite's back buffer. `force` resizes it at an unchanged size too, as each switch
// between exclusive fullscreen and windowed needs: a flip-model swap chain's next Present fails with
// DXGI_ERROR_INVALID_CALL until ResizeBuffers follows the switch (IDXGISwapChain::ResizeBuffers, remarks).
void syncPresenter(Bridge& b, bool force) {
    ComPtr<ID3D11Texture2D> back;
    D3D11_TEXTURE2D_DESC source{};
    if (!sourceBuffer(b.hiddenSwap, back, &source)) {
        if (force) Log::get().note("%s: not resized after the fullscreen switch: Elite's back buffer is unreadable", b.host.Tag());
        return;
    }
    back.Reset();
    if (b.routes.FellBack()) syncPlain(b, source.Width, source.Height, source.Format, force);
    else syncProxy(b, source.Width, source.Height, source.Format, force);
}

// After a fault: frame generation, XeLL and the proxy go; a plain D3D11 flip swap chain on the real window takes
// Elite's frame from here. Runs once.
void fallBack(Bridge& b) {
    if (!b.routes.StartFallback()) return;
    pauseBackend(b);
    b.host.UseFallback();
    xessSetInputTagger(nullptr, nullptr);
    if (b.host.Presenter() && b.presenterFullscreen) b.host.Presenter()->SetFullscreenState(FALSE, nullptr);
    b.presenterFullscreen = false;
    b.host.SetExclusiveFullscreen(false);
    // A queue that already missed one 5 s wait is not waited on again; what it may still use is kept, not released.
    if (!drainQueue(b)) keepQueueResources(b);
    for (CommandSlot& slot : b.ring) { slot.list.Reset(); slot.allocator.Reset(); }
    b.releaseShared();
    b.host.StopPresentation();
    ComPtr<ID3D11Texture2D> back;
    D3D11_TEXTURE2D_DESC source{};
    const bool haveSource = sourceBuffer(b.hiddenSwap, back, &source);
    back.Reset();
    DXGI_SWAP_CHAIN_DESC1 desc{};
    desc.Width = haveSource ? source.Width : b.width;
    desc.Height = haveSource ? source.Height : b.height;
    desc.Format = plainFormatFor(haveSource ? static_cast<UINT>(source.Format) : static_cast<UINT>(b.format));
    desc.SampleDesc.Count = 1;
    desc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    desc.BufferCount = kPlainBuffers;
    desc.Scaling = DXGI_SCALING_STRETCH;
    desc.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
    desc.AlphaMode = DXGI_ALPHA_MODE_UNSPECIFIED;
    desc.Flags = b.host.Tearing() ? DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING : 0;
    // The bridge's own factory, not the game's: device_hook.cpp's creation hook forwards it untouched.
    const HRESULT hr = b.host.Factory() && desc.Format != DXGI_FORMAT_UNKNOWN
        ? b.host.Factory()->CreateSwapChainForHwnd(b.d11.Get(), b.real, &desc, nullptr, nullptr, b.plain.GetAddressOf())
        : E_FAIL;
    if (FAILED(hr)) b.plain.Reset();
    Log::get().note("%s: plain D3D11 swap chain on window %p %ux%u format=%u: 0x%08X%s", b.host.Tag(), static_cast<void*>(b.real),
                    desc.Width, desc.Height, unsigned(desc.Format), unsigned(hr),
                    FAILED(hr) ? "; nothing can reach the window now" : "");
}

HRESULT plainPresent(Bridge& b, IDXGISwapChain* hidden, UINT syncInterval, UINT flags) {
    if (!b.plain) return S_OK;   // fallBack logged that nothing can reach the window
    ComPtr<ID3D11Texture2D> back, target;
    D3D11_TEXTURE2D_DESC source{};
    if (sourceBuffer(hidden, back, &source) && syncPlain(b, source.Width, source.Height, source.Format) &&
        SUCCEEDED(b.plain->GetBuffer(0, IID_PPV_ARGS(target.GetAddressOf())))) {
        FlatComputeInternalScope internal;
        b.context->CopyResource(target.Get(), back.Get());
    }
    target.Reset();
    back.Reset();
    return b.plain->Present(syncInterval, b.host.PresentFlags(syncInterval, flags));
}

// The plain swap chain's Present stays in the same presented-frame tally.
HRESULT plainPresentCounted(Bridge& b, IDXGISwapChain* hidden, UINT syncInterval, UINT flags) {
    HRESULT hr;
    {
        openxr::NativeCpuTraceSpan span(EdvrCpuFgPlainPresent, flatCpuTraceOn());
        hr = span.finish(plainPresent(b, hidden, syncInterval, flags));
    }
    b.host.CountPlainPresent(b.plain.Get(), hr);
    return hr;
}

// A call on Elite's swap chain from a thread other than the one that presents: logged once, since the bridge's state
// assumes one thread.
void threadCheck(Bridge& b, const char* call) {
    const DWORD thread = GetCurrentThreadId();
    if (!b.presentThread || thread == b.presentThread || b.threadNoted) return;
    b.threadNoted = true;
    Log::get().note("%s: %s came from thread %lu, but Present runs on thread %lu; the bridge's state is not locked",
                    b.host.Tag(), call, static_cast<unsigned long>(thread), static_cast<unsigned long>(b.presentThread));
}

// DXGI's own Alt+Enter handling can change the presenting swap chain's exclusive fullscreen without a call through
// xessFgSetFullscreenState (the proxy's factory is the bridge's, not Elite's, so Elite's window association does not
// cover it). Read back each Present, so presenterFullscreen never goes stale.
void refreshFullscreen(Bridge& b) {
    IDXGISwapChain* shown = presenter(b);
    BOOL fullscreen = FALSE;
    if (!shown || FAILED(shown->GetFullscreenState(&fullscreen, nullptr)) || (fullscreen != FALSE) == b.presenterFullscreen) return;
    b.presenterFullscreen = fullscreen != FALSE;
    b.host.SetExclusiveFullscreen(b.presenterFullscreen);
    b.host.InvalidateEnableState();
    Log::get().note("%s: exclusive fullscreen is now %s without a call from Elite (DXGI's Alt+Enter?)",
                    b.host.Tag(), fullscreen ? "on" : "off");
    syncPresenter(b, true);
}

// The only producer in this patch is the flat XeSS-SR resolve. It tags on
// its own open command list and commits only once that list actually ran.
void tagInputs(ID3D12GraphicsCommandList* list, ID3D12Resource* motion, ID3D12Resource* depth,
               uint32_t width, uint32_t height, float jitterX, float jitterY, bool reset) {
    Bridge* b = g_bridge;
    if (!b || !fgD3d11WantsTemporalInputs()) return;
    FgRenderInputs inputs;
    inputs.list = list;
    inputs.motion = {motion, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE};
    inputs.depth = {depth, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE};
    inputs.width = width;
    inputs.height = height;
    inputs.jitter = {jitterX, jitterY};
    inputs.reset.history = reset;
    b->host.TagRenderInputs(inputs);
}

void commitInputs(bool submitted) {
    if (Bridge* b = g_bridge) {
        b->nativeCandidateId = submitted ? b->host.FrameId() : 0;
        if (!submitted) b->host.CommitRenderInputs(false);
    }
}

// Drops the bridge. `keepWindow`: the hidden window stays, because the swap chain made on it may still be alive.
void teardown(bool keepWindow) {
    xessSetInputTagger(nullptr, nullptr);
    Bridge* b = g_bridge;
    g_bridge = nullptr;
    fgHostSetBridged(false);
    if (!b) return;
    pauseBackend(*b);
    if (IDXGISwapChain* shown = presenter(*b)) {
        if (b->presenterFullscreen) shown->SetFullscreenState(FALSE, nullptr);
    }
    if (!drainQueue(*b)) keepQueueResources(*b);
    // The old swap chain may still live on the hidden window, so it is not destroyed. At most one per session: once
    // Elite has a swap chain, device_hook.cpp makes no other bridged (it hooks only the first swap chain, H7).
    b->keepHiddenWindow = keepWindow;
    delete b;
}

HRESULT waitForSharedWrites(Bridge& b) {
    const uint64_t last = b.handoff.LastOut();
    if (last == b.waitedOut) return S_OK;
    const HRESULT hr = b.ctx4->Wait(b.out11.Get(), last);
    if (FAILED(hr)) fault(b, "the D3D11 wait for frame generation failed 0x%08X", unsigned(hr));
    else b.waitedOut = last;
    return hr;
}

HRESULT copyShared(Bridge& b, ID3D11Texture2D* target, IDXGIKeyedMutex* key, ID3D11Texture2D* source) {
    const HRESULT acquired = d3d11Dx12TakeKey(key);
    if (acquired != S_OK) return acquired;
    b.context->CopyResource(target, source);
    return key ? key->ReleaseSync(0) : S_OK;
}

// Copy the layer only if its matching HUD-less picture is current. A frame
// tagged from the back buffer already holds the HUD. A refused copy drops
// this present so the previous frame's HUD cannot be tagged again.
bool copyUi(Bridge& b) {
    if (!b.ui11 || !b.uiScratch) return true;
    const bool fromLayer = b.sources.ComposedUi(b.host.FrameId());
    if (!fromLayer) {
        const FLOAT zero[4] = {0.f, 0.f, 0.f, 0.f};
        b.context->ClearUnorderedAccessViewFloat(b.uiScratchUav.Get(), zero);
    }
    if (copyShared(b, b.ui11.Get(), b.uiKey.Get(), b.uiScratch.Get()) != S_OK) {
        ++b.uiFailed;
        return false;
    }
    if (fromLayer) ++b.uiFromLayer;
    else ++b.uiCleared;
    return true;
}

// The copy of Elite's back buffer into the shared texture, on the D3D11 queue. False when this frame has no copy:
// a fault (b.routes.Failed() set) or a key not taken in time (the frame is then not presented, so the window never shows a
// proxy buffer from an earlier frame).
bool copyIn(Bridge& b, ID3D11Texture2D* back, const char** skipReason) {
    if (!b.shared11) { *skipReason = "no shared texture"; return false; }
    FlatComputeInternalScope internal;
    // One GPU wait on the preceding D3D12 read covers every shared write on
    // this immediate context, including the earlier depth, motion and HUD.
    if (FAILED(waitForSharedWrites(b))) return false;
    if (!copyUi(b)) {
        *skipReason = "UI texture copy refused";
        return false;
    }
    const HRESULT key = copyShared(b, b.shared11.Get(), b.sharedKey.Get(), back);
    if (key != S_OK) {
        *skipReason = key == static_cast<HRESULT>(WAIT_TIMEOUT) ? "keyed mutex timeout" :
                      key == static_cast<HRESULT>(WAIT_ABANDONED) ? "keyed mutex abandoned" : "keyed mutex refused";
        return false;
    }
    const HRESULT hr = b.ctx4->Signal(b.in11.Get(), b.handoff.NextIn());
    if (FAILED(hr)) {
        fault(b, "the D3D11 side of the handoff failed 0x%08X", unsigned(hr));
        return false;
    }
    b.context->Flush();
    return true;
}

// The HUD-less picture's copy, on the D3D11 queue, as copyIn does it. Nothing is signalled or flushed here: copyIn signals
// `in11` later in the same frame, after this copy. False when this frame gets no picture.
bool copyHudless(Bridge& b, ID3D11Texture2D* output) {
    FlatComputeInternalScope internal;
    return SUCCEEDED(waitForSharedWrites(b)) && copyShared(b, b.hudless11.Get(), b.hudlessKey.Get(), output) == S_OK;
}

// Tag the current picture and UI only after recording the proxy copy. The
// backend reads these resources in the states supplied by the feeder.
bool tagPresentation(Bridge& b, ID3D12GraphicsCommandList* list) {
    const bool fresh = b.sources.HasHudless(b.host.FrameId()) && b.hudless12;
    FgPresentationInputs frame;
    frame.list = list;
    frame.color = {b.shared12.Get(), D3D12_RESOURCE_STATE_COMMON};
    frame.hudless = {fresh ? b.hudless12.Get() : nullptr, D3D12_RESOURCE_STATE_COMMON};
    frame.uiTexture = {b.ui12.Get(), D3D12_RESOURCE_STATE_COMMON};
    frame.width = b.width;
    frame.height = b.height;
    const FgPresentationTags tags = b.host.TagPresentation(frame);
    if (!b.host.HudlessMode()) return true;
    if (fresh) {
        ++b.hudlessFromCopy;
        if (b.host.HudDecision().motion == FgHudMotion::Follow) ++b.hudFollow;
        else ++b.hudHold;
    } else {
        ++b.hudlessFromBackBuffer;
    }
    if (!tags.hudlessAccepted) ++b.hudlessTagFailed;
    if (!tags.uiAccepted) ++b.uiTagFailed;
    const uint64_t now = GetTickCount64();
    if (!b.hudlessReportMs) b.hudlessReportMs = now;
    if (now - b.hudlessReportMs >= 30000) {
        Log::get().note("%s: hud-less 30s: from-output-copy=%llu (hud hold=%llu follow=%llu%s) back-buffer=%llu refused=%llu tag-failed=%llu",
                        b.host.Tag(),
                        static_cast<unsigned long long>(b.hudlessFromCopy), static_cast<unsigned long long>(b.hudHold),
                        static_cast<unsigned long long>(b.hudFollow), b.host.HudCanFollow() ? "" : ", follow off for this backend",
                        static_cast<unsigned long long>(b.hudlessFromBackBuffer),
                        static_cast<unsigned long long>(b.hudlessRefused), static_cast<unsigned long long>(b.hudlessTagFailed));
        b.hudlessFromCopy = b.hudlessFromBackBuffer = b.hudlessRefused = b.hudlessTagFailed = 0;
        b.hudHold = b.hudFollow = 0;
        Log::get().note("%s: render inputs 30s: resolves=%llu skipped=%llu (last: %s); publish calls dropped: wrong-context=%llu "
                        "not-wanted=%llu no-camera=%llu native-xess=%llu",
                        b.host.Tag(),
                        static_cast<unsigned long long>(b.resolvesSeen), static_cast<unsigned long long>(b.resolvesSkipped),
                        b.resolveSkipWhy[0] ? b.resolveSkipWhy : "none",
                        static_cast<unsigned long long>(b.publishWrongContext), static_cast<unsigned long long>(b.publishNotWanted),
                        static_cast<unsigned long long>(b.publishNoCamera), static_cast<unsigned long long>(b.publishNativeXess));
        b.resolvesSeen = b.resolvesSkipped = b.publishWrongContext = b.publishNotWanted = b.publishNoCamera = b.publishNativeXess = 0;
        b.resolveSkipWhy = "";
        Log::get().note("%s: render inputs 30s: published=%llu camera-unusable=%llu (last: %s) no-textures=%llu setup-failed=%llu "
                        "copy-failed=%llu; tags accepted=%llu refused=%llu (last: %s)",
                        b.host.Tag(),
                        static_cast<unsigned long long>(b.inputsPublished), static_cast<unsigned long long>(b.inputsCameraUnusable),
                        b.inputsCameraWhy[0] ? b.inputsCameraWhy : "none",
                        static_cast<unsigned long long>(b.inputsNoTextures), static_cast<unsigned long long>(b.inputsSetupFailed),
                        static_cast<unsigned long long>(b.inputsCopyFailed),
                        static_cast<unsigned long long>(b.renderTagsAccepted), static_cast<unsigned long long>(b.renderTagsRefused),
                        b.renderTagWhy[0] ? b.renderTagWhy : "none");
        b.inputsPublished = b.inputsNoTextures = b.inputsSetupFailed = b.inputsCopyFailed = b.inputsCameraUnusable = 0;
        b.renderTagsAccepted = b.renderTagsRefused = 0;
        b.inputsCameraWhy = b.renderTagWhy = "";
        {
            Log::get().note("%s: ui texture 30s: from-layer=%llu empty=%llu copy-failed=%llu tag-failed=%llu",
                            b.host.Tag(),
                            static_cast<unsigned long long>(b.uiFromLayer), static_cast<unsigned long long>(b.uiCleared),
                            static_cast<unsigned long long>(b.uiFailed), static_cast<unsigned long long>(b.uiTagFailed));
            b.uiFromLayer = b.uiCleared = b.uiFailed = b.uiTagFailed = 0;
            if (b.onFootFrames || b.onFootDraws) {
                Log::get().note("%s: on-foot hud 30s: frames=%llu draws=%llu replayed=%llu size-mismatch=%llu no-rtv=%llu no-blend=%llu",
                                b.host.Tag(),
                                static_cast<unsigned long long>(b.onFootFrames), static_cast<unsigned long long>(b.onFootDraws),
                                static_cast<unsigned long long>(b.onFootReplayed), static_cast<unsigned long long>(b.onFootSizeMismatch),
                                static_cast<unsigned long long>(b.onFootNoRtv), static_cast<unsigned long long>(b.onFootNoBlend));
                b.onFootFrames = b.onFootDraws = b.onFootReplayed = b.onFootSizeMismatch = b.onFootNoRtv = b.onFootNoBlend = 0;
            }
        }
        b.hudlessReportMs = now;
    }
    return tags.hudlessAccepted && tags.uiAccepted;
}

// The copy from the shared texture into the proxy's current back buffer, on the D3D12 queue after the D3D11 copy.
void submitToProxy(Bridge& b) {
    const unsigned slotIndex = b.handoff.NextSlot();
    CommandSlot& slot = b.ring[slotIndex];
    char why[240] = "";
    if (!b.handoff.WaitToReuse(slotIndex, [&](uint64_t fence) { return waitOut(b, fence, why, sizeof(why)); })) {
        fault(b, "the copy slot did not come free: %s", why);
        return;
    }
    ComPtr<ID3D12Resource> target;
    bool tagsAccepted = false, renderAccepted = false;
    const uint32_t id = b.host.FrameId();
    const bool native = b.nativeInputsId == id;
    const bool copied = b.sources.HasTemporal(id);
    if (!native) b.host.CommitRenderInputs(false);
    HRESULT hr = slot.allocator->Reset();
    if (SUCCEEDED(hr)) hr = slot.list->Reset(slot.allocator.Get(), nullptr);
    if (FAILED(hr)) {
        fault(b, "the copy list could not be reset 0x%08X", unsigned(hr));
        return;
    }
    hr = b.host.Presenter()->GetBuffer(b.host.Presenter()->GetCurrentBackBufferIndex(), IID_PPV_ARGS(target.GetAddressOf()));
    if (SUCCEEDED(hr)) hr = b.queue->Wait(b.in12.Get(), b.handoff.In());
    if (SUCCEEDED(hr)) {
        D3D12_RESOURCE_BARRIER barriers[2]{};
        barriers[0].Type = barriers[1].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        barriers[0].Transition.pResource = b.shared12.Get();
        barriers[0].Transition.StateBefore = D3D12_RESOURCE_STATE_COMMON;
        barriers[0].Transition.StateAfter = D3D12_RESOURCE_STATE_COPY_SOURCE;
        barriers[1].Transition.pResource = target.Get();
        barriers[1].Transition.StateBefore = D3D12_RESOURCE_STATE_PRESENT;
        barriers[1].Transition.StateAfter = D3D12_RESOURCE_STATE_COPY_DEST;
        barriers[0].Transition.Subresource = barriers[1].Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
        slot.list->ResourceBarrier(2, barriers);
        slot.list->CopyResource(target.Get(), b.shared12.Get());
        std::swap(barriers[0].Transition.StateBefore, barriers[0].Transition.StateAfter);
        std::swap(barriers[1].Transition.StateBefore, barriers[1].Transition.StateAfter);
        slot.list->ResourceBarrier(2, barriers);
        if (copied) {
            const auto& shared = b.renderInputs;
            FgRenderInputs render;
            render.list = slot.list.Get();
            render.motion = {shared.motion.d12.Get(), D3D12_RESOURCE_STATE_COMMON};
            render.depth = {shared.depth.d12.Get(), D3D12_RESOURCE_STATE_COMMON};
            render.width = shared.width;
            render.height = shared.height;
            render.jitter = shared.jitter;
            render.reset.history = shared.reset;
            renderAccepted = b.host.TagRenderInputs(render);
            if (renderAccepted) {
                ++b.renderTagsAccepted;
            } else {
                ++b.renderTagsRefused;
                b.renderTagWhy = b.host.LastInputRefusal();
            }
        }
        tagsAccepted = tagPresentation(b, slot.list.Get());
        hr = slot.list->Close();
    } else {
        slot.list->Close();
    }
    if (FAILED(hr)) {
        fault(b, "the copy into the proxy failed 0x%08X", unsigned(hr));
        return;
    }
    ID3D12CommandList* lists[] = {slot.list.Get()};
    b.queue->ExecuteCommandLists(1, lists);
    const uint64_t done = b.handoff.NextOut();
    hr = b.queue->Signal(b.out12.Get(), done);
    if (FAILED(hr)) {
        fault(b, "the copy's queue Signal failed 0x%08X", unsigned(hr));
        return;
    }
    b.handoff.Submitted(slotIndex, done);
    b.host.CommitRenderInputs(tagsAccepted);
    if (copied) b.copiedHistory.Submitted(id, renderAccepted, tagsAccepted);
}

#endif  // EDVR_HAVE_XESS || EDVR_HAVE_STREAMLINE || EDVR_HAVE_FSR4

}  // namespace

FgSessionBackend fgD3d11SessionBackend() { return g_sessionBackend.load(std::memory_order_relaxed); }

#if !EDVR_HAVE_XESS && !EDVR_HAVE_STREAMLINE && !EDVR_HAVE_FSR4

bool fgD3d11HasFeeder() { return false; }
const char* fgD3d11LogTag() { return "fg"; }
bool fgD3d11WantsTemporalInputs() { return false; }
void fgD3d11NoteResolveForInputs(const char*) {}
HWND xessFgBeginCreate(IUnknown*, HWND, UINT*, UINT*, UINT) {
    if (runtimeLaunchProfile() == RuntimeProfile::Flat &&
        configuredFrameGeneration(Config::get()).choice != FgChoice::Off) {
        Log::get().note("frame generation: not started: this build has no frame generation SDK");
        xessFgNoteProblem("this build has no frame generation SDK");
    }
    return nullptr;
}
bool xessFgFinishCreate(IDXGISwapChain*, HWND) { return false; }
void xessFgAbandon() {}
void xessFgRelease() {}
bool xessFgOwns(const void*) { return false; }
HRESULT xessFgPresent(IDXGISwapChain*, UINT, UINT) { return E_FAIL; }
void xessFgBeforeResize(UINT*, UINT*) {}
HRESULT xessFgAfterResize(HRESULT hr) { return hr; }
HWND xessFgWindow() { return nullptr; }
HRESULT xessFgSetFullscreenState(BOOL, IDXGIOutput*) { return E_FAIL; }
HRESULT xessFgGetFullscreenState(BOOL*, IDXGIOutput**) { return E_FAIL; }
HRESULT xessFgResizeTarget(const DXGI_MODE_DESC*) { return E_FAIL; }
HRESULT xessFgGetContainingOutput(IDXGIOutput**) { return E_FAIL; }
HRESULT xessFgGetFrameStatistics(DXGI_FRAME_STATISTICS*) { return E_FAIL; }
HRESULT xessFgGetLastPresentCount(UINT*) { return E_FAIL; }
void xessFgFrameStart() {}
void xessFgNoteCamera(const float[4][4], float) {}
void fgD3d11PublishTemporalInputs(ID3D11DeviceContext*, const FgD3d11TemporalInputs&) {}
bool xessFgWantsHudless() { return false; }
void xessFgNoteHudless(ID3D11Resource*) {}
bool xessFgHudFollows(const XessFgShipPose&) { return false; }
ID3D11UnorderedAccessView* xessFgUiTarget(uint32_t*, uint32_t*) { return nullptr; }
void xessFgNoteUiTexture() {}
void xessFgClearUiTexture() {}
bool xessFgOnFootHudWanted() { return false; }
ID3D11RenderTargetView* xessFgUiRenderTarget(uint32_t*, uint32_t*) { return nullptr; }
void xessFgOnFootHudCount(XessFgOnFootHud, const char*) {}
#else

bool fgD3d11HasFeeder() { return g_bridge != nullptr; }
const char* fgD3d11LogTag() { return g_bridge ? g_bridge->host.Tag() : "fg"; }

bool fgD3d11WantsTemporalInputs() {
    const Bridge* b = g_bridge;
    return b && b->host.Presenter() && !b->routes.Failed() && !b->routes.FellBack() &&
           settings().temporal &&
           frameGenerationSessionLifecycle(runtimeFlatProfile(), settings().request, b->choice) ==
               FgSessionLifecycle::Active;
}

void fgD3d11NoteResolveForInputs(const char* skipped) {
    Bridge* b = g_bridge;
    if (!b) return;
    ++b->resolvesSeen;
    if (skipped) {
        ++b->resolvesSkipped;
        b->resolveSkipWhy = skipped;
    }
}

HWND xessFgBeginCreate(IUnknown* device, HWND realWindow, UINT* width, UINT* height, UINT format) {
    if (runtimeLaunchProfile() != RuntimeProfile::Flat) return nullptr;
    xessFgNoteVendor(device);
    if (g_bridge || g_vendorSessionFailed || !realWindow) return nullptr;
    const FgRequest request = configuredFrameGeneration(Config::get());
    if (request.choice == FgChoice::Off) return nullptr;
    const std::string mode = Config::get().requestedTemporalMode();
    if (!temporalModeEnabled(mode)) {
        Log::get().note("frame generation: not started: the flat anti-aliasing mode %s provides no temporal inputs", mode.c_str());
        return nullptr;
    }
    FgCandidates candidates{EDVR_HAVE_XESS != 0, true, EDVR_HAVE_FSR4 != 0};
    char why[320] = "the requested frame generation backend is unavailable";
    const DXGI_FORMAT presenterFormat = proxyFormatFor(format);
    if (presenterFormat == DXGI_FORMAT_UNKNOWN) {
        std::snprintf(why, sizeof(why), "unsupported frame generation swap-chain format %u", format);
        xessFgNoteProblem(why);
        return nullptr;
    }
    std::unique_ptr<Bridge> b;
    UINT queryWidth = *width, queryHeight = *height;
    clientSize(realWindow, &queryWidth, &queryHeight);
    const FgAdapterVendor vendor = adapterVendorFor(device);
    for (FgChoice selected = selectFrameGeneration(request, candidates, vendor); selected != FgChoice::Off;
         selected = selectFrameGeneration(request, candidates, vendor)) {
        if (selected == FgChoice::Dlss) candidates.dlss = false;
        else if (selected == FgChoice::Fsr) candidates.fsr = false;
        else candidates.xess = false;
        // No production engine source currently correlates the flat simulation
        // iteration to the resolved frame and its isolated Present.
        auto backend = makeFrameGenerationBackend(selected, nullptr);
        if (!backend.backend || backend.unavailable) {
            std::snprintf(why, sizeof(why), "%s", backend.unavailable ? backend.unavailable : "backend is unavailable");
            Log::get().note("%s frame generation unavailable: %s", frameGenerationName(selected), why);
            continue;
        }
        b = std::make_unique<Bridge>(selected, std::move(backend));
        b->real = realWindow;
        b->format = presenterFormat;
        const bool shareXess = selected == FgChoice::Xess && temporalEngineFor(mode) == TemporalEngine::Intel;
        if (openD3D12(*b, device, shareXess, why, sizeof(why)) &&
            b->host.Prepare(b->d12.Get(), b->queue.Get(), queryWidth, queryHeight, b->format, why, sizeof(why))) break;
        Log::get().note("%s frame generation unavailable: %s", frameGenerationName(selected), why);
        drainQueue(*b);
        b.reset();
    }
    if (!b) {
        Log::get().note("frame generation: not started: %s; the swap chain is made the usual way", why);
        xessFgNoteProblem(why);
        return nullptr;
    }
    b->hidden = makeHiddenWindow();
    if (!b->hidden) {
        std::snprintf(why, sizeof(why), "hidden window could not be made (Win32=%lu)", GetLastError());
        Log::get().note("%s: not started: %s; the swap chain is made the usual way", b->host.Tag(), why);
        xessFgNoteProblem(why);
        drainQueue(*b);
        return nullptr;
    }
    clientSize(realWindow, width, height);
    b->width = *width;
    b->height = *height;
    g_bridge = b.release();
    Log::get().note("%s: Elite's swap chain goes on hidden window %p; the proxy will own window %p "
                    "(%ux%u format=%u, GPU maximum %u generated frames)", g_bridge->host.Tag(),
                    static_cast<void*>(g_bridge->hidden), static_cast<void*>(realWindow),
                    *width, *height, format, g_bridge->backend->MaxGeneratedFrames());
    return g_bridge->hidden;
}

bool xessFgFinishCreate(IDXGISwapChain* hidden, HWND realWindow) {
    Bridge* b = g_bridge;
    if (!b || !hidden || realWindow != b->real) return false;
    char why[320] = "";
    bool ok = true;
    DXGI_SWAP_CHAIN_DESC hiddenDesc{};
    if (FAILED(hidden->GetDesc(&hiddenDesc))) {
        std::snprintf(why, sizeof(why), "hidden swap chain description unreadable");
        ok = false;
    }
    if (ok) {
        b->hiddenFlags = hiddenDesc.Flags;
        b->width = hiddenDesc.BufferDesc.Width;
        b->height = hiddenDesc.BufferDesc.Height;
        ok = b->host.CreatePresenter(realWindow, b->width, b->height, b->format, why, sizeof(why));
    }
    ok = ok && makeShared(*b, why, sizeof(why)) && makeRing(*b, why, sizeof(why)) &&
         b->host.BeginPresentation(why, sizeof(why));
    if (!ok) {
        // The caller releases the hidden swap chain, then calls xessFgAbandon to take the window down after it.
        Log::get().note("%s: not started: %s; the swap chain is remade on the game window", b->host.Tag(), why);
        xessFgNoteProblem(why);
        return false;
    }
    b->hiddenSwap = hidden;
    if (b->sharedXessQueue) xessSetInputTagger(&tagInputs, &commitInputs);
    fgHostSetBridged(true);
    g_sessionBackend.store({b->choice, b->backend->MaxGeneratedFrames()}, std::memory_order_relaxed);
    Log::get().note("%s: bridge ready: proxy %ux%u format=%u buffers=%u tearing=%u; "
                    "Elite's swap chain flags=0x%X%s; GPU maximum %u generated frames; %s D3D12 queue",
                    b->host.Tag(), b->width, b->height,
                    unsigned(b->format), FgHost::kProxyBuffers, b->host.Tearing() ? 1u : 0u, b->hiddenFlags,
                    (b->hiddenFlags & DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT)
                        ? " (frame-latency waitable: the hidden swap chain is never presented, so a wait on its object would not end)"
                        : "", b->backend->MaxGeneratedFrames(), b->sharedXessQueue ? "shared XeSS-SR" : "independent");
    return true;
}

void xessFgAbandon() { teardown(false); }

void xessFgRelease() {
    if (!g_bridge) return;
    Log::get().note("%s: Elite is making another swap chain on window %p; the bridge lets go of it",
                    g_bridge->host.Tag(), static_cast<void*>(g_bridge->real));
    teardown(true);
}

bool xessFgOwns(const void* swapChain) {
    const Bridge* b = g_bridge;
    return b && b->hiddenSwap && b->hiddenSwap == swapChain;
}

HRESULT xessFgPresent(IDXGISwapChain* hidden, UINT syncInterval, UINT flags) {
    Bridge* b = g_bridge;
    if (!b || hidden != b->hiddenSwap) return DXGI_ERROR_INVALID_CALL;
    if (!b->presentThread) b->presentThread = GetCurrentThreadId();
    threadCheck(*b, "Present");
    checkBackend(*b);
    if (b->backendPause && !b->routes.FellBack() && !(flags & DXGI_PRESENT_TEST) &&
        frameGenerationSessionLifecycle(runtimeFlatProfile(), settings().request, b->choice) ==
            FgSessionLifecycle::Retire)
        fault(*b, "%s no longer owns flat presentation", frameGenerationName(b->choice));
    if (b->routes.Failed()) fallBack(*b);
    refreshFullscreen(*b);
    if (b->routes.Failed()) fallBack(*b);   // the resize after a fullscreen switch DXGI made alone can fault
    b->host.BeforePresent(b->routes.Failed() || b->routes.FellBack());
    const FgPresentRoute route = b->routes.Route((flags & DXGI_PRESENT_TEST) != 0);
    if (route == FgPresentRoute::Test) return b->host.PresentTest(syncInterval, flags, presenter(*b));
    if (route == FgPresentRoute::Plain) return plainPresentCounted(*b, hidden, syncInterval, flags);

    b->host.StartFrame();   // later frames start at the end of the last Present hook
    b->host.EndRenderSubmit();

    // Elite's back buffer: the proxy follows its size and format (a missed resize is caught here), then it goes into
    // the shared texture on the D3D11 queue and, after a GPU-side handoff, into the proxy on the D3D12 queue.
    ComPtr<ID3D11Texture2D> back;
    D3D11_TEXTURE2D_DESC source{};
    const char* skipReason = "Elite's back buffer unreadable";
    bool copied = false;
    if (sourceBuffer(hidden, back, &source)) {
        syncProxy(*b, source.Width, source.Height, source.Format);
        openxr::NativeCpuTraceSpan span(EdvrCpuFgCopyIn, flatCpuTraceOn());
        copied = !b->routes.Failed() && copyIn(*b, back.Get(), &skipReason);
        span.finishVoid(copied ? 1 : 0);
    }
    back.Reset();
    if (copied) {
        openxr::NativeCpuTraceSpan span(EdvrCpuFgSubmitToProxy, flatCpuTraceOn());
        submitToProxy(*b);
        span.finishVoid(0);
    }
    checkBackend(*b);
    // A frame that cannot be copied is dropped (below), but one that never can again would freeze the window on the
    // last good image while the game runs on: after 30 in a row, the plain swap chain takes over.
    const unsigned droppedRun = b->routes.RecordCopy(copied);
    if (b->routes.DropLimitExceeded())
        fault(*b, "%u frames in a row could not be copied to the proxy (last: %s)", droppedRun, skipReason);
    if (b->routes.Failed()) {
        fallBack(*b);
        return plainPresentCounted(*b, hidden, syncInterval, flags);
    }
    b->sources = {};
    b->nativeCandidateId = b->nativeInputsId = 0;
    if (!copied) {
        b->host.CommitRenderInputs(false);
        b->host.DropFrame(skipReason);
        return S_OK;
    }

    const FgSettings& s = settings();
    const bool selected = keepFrameGeneration(s.request, b->choice);
    const HRESULT result = b->host.Present(syncInterval, flags,
        {selected && s.temporal, runtimeFlatProfile(), s.request.generatedFrames,
         selected ? "flat anti-aliasing is off" : "settings do not select the session's backend"});
    checkBackend(*b);
    if (b->backendFailed && FAILED(result) && result != DXGI_ERROR_WAS_STILL_DRAWING) {
        g_vendorSessionFailed = true;
        fault(*b, "%s Present failed (0x%08X)", frameGenerationName(b->choice), unsigned(result));
    }
    if (b->routes.Failed()) fallBack(*b);
    return result;
}

void xessFgBeforeResize(UINT* width, UINT* height) {
    if (Bridge* b = g_bridge) {
        threadCheck(*b, "ResizeBuffers");
        clientSize(b->real, width, height);
    }
}

HRESULT xessFgAfterResize(HRESULT hiddenResult) {
    Bridge* b = g_bridge;
    if (!b) return hiddenResult;
    syncPresenter(*b, false);
    return hiddenResult;
}

HWND xessFgWindow() { return g_bridge ? g_bridge->real : nullptr; }

HRESULT xessFgSetFullscreenState(BOOL fullscreen, IDXGIOutput* target) {
    Bridge* b = g_bridge;
    IDXGISwapChain* shown = b ? presenter(*b) : nullptr;
    if (!shown) return DXGI_ERROR_INVALID_CALL;
    threadCheck(*b, "SetFullscreenState");
    BOOL currentFullscreen = FALSE;
    const bool haveCurrent = SUCCEEDED(shown->GetFullscreenState(&currentFullscreen, nullptr));
    const bool requestedFullscreen = fullscreen != FALSE;
    const bool needsResize = fgFullscreenTransitionNeedsResize(
        b->presenterFullscreen, haveCurrent, currentFullscreen != FALSE, requestedFullscreen, target != nullptr);
    if (needsResize && !b->routes.FellBack()) pauseBackend(*b);
    if (b->routes.Failed() && !b->routes.FellBack()) {
        fallBack(*b);
        shown = presenter(*b);
        if (!shown) return DXGI_ERROR_INVALID_CALL;
    }
    const HRESULT hr = shown->SetFullscreenState(fullscreen, target);
    const bool switched = SUCCEEDED(hr) && hr != DXGI_STATUS_MODE_CHANGE_IN_PROGRESS;
    const bool noop = switched && !needsResize;
    // DXGI_STATUS_MODE_CHANGE_IN_PROGRESS is a success code for a call that switched nothing; the next Present reads
    // the state back (refreshFullscreen) either way.
    if (switched && needsResize) {
        b->presenterFullscreen = requestedFullscreen;
        b->host.SetExclusiveFullscreen(b->presenterFullscreen);
        syncPresenter(*b, true);
    }
    if (!noop) b->host.InvalidateEnableState();   // frame generation needs re-asserting after exclusive fullscreen
    Log::get().note("%s: exclusive fullscreen %s (0x%08X)%s%s", b->host.Tag(), fullscreen ? "on" : "off", unsigned(hr),
                    noop ? " (no change)" : "",
                    fullscreen && !b->routes.FellBack() && !b->routes.Failed()
                        ? "; frame generation presents without generating frames in exclusive fullscreen"
                        : "");
    return hr;
}

HRESULT xessFgGetFullscreenState(BOOL* fullscreen, IDXGIOutput** target) {
    Bridge* b = g_bridge;
    IDXGISwapChain* shown = b ? presenter(*b) : nullptr;
    return shown ? shown->GetFullscreenState(fullscreen, target) : DXGI_ERROR_INVALID_CALL;
}

HRESULT xessFgResizeTarget(const DXGI_MODE_DESC* mode) {
    Bridge* b = g_bridge;
    IDXGISwapChain* shown = b ? presenter(*b) : nullptr;
    if (!shown) return DXGI_ERROR_INVALID_CALL;
    if (b->backendPause && !b->routes.FellBack()) {
        pauseBackend(*b);
        b->host.InvalidateEnableState();
        if (b->routes.Failed()) {
            fallBack(*b);
            shown = presenter(*b);
            if (!shown) return DXGI_ERROR_INVALID_CALL;
        }
    }
    return shown->ResizeTarget(mode);
}

HRESULT xessFgGetContainingOutput(IDXGIOutput** output) {
    Bridge* b = g_bridge;
    IDXGISwapChain* shown = b ? presenter(*b) : nullptr;
    return shown ? shown->GetContainingOutput(output) : DXGI_ERROR_INVALID_CALL;
}

HRESULT xessFgGetFrameStatistics(DXGI_FRAME_STATISTICS* stats) {
    Bridge* b = g_bridge;
    IDXGISwapChain* shown = b ? presenter(*b) : nullptr;
    return shown ? shown->GetFrameStatistics(stats) : DXGI_ERROR_INVALID_CALL;
}

HRESULT xessFgGetLastPresentCount(UINT* count) {
    Bridge* b = g_bridge;
    IDXGISwapChain* shown = b ? presenter(*b) : nullptr;
    return shown ? shown->GetLastPresentCount(count) : DXGI_ERROR_INVALID_CALL;
}

void xessFgFrameStart() {
    if (Bridge* b = g_bridge) b->host.StartFrame();
}

void xessFgNoteCamera(const float rows[4][4], float frameMs) {
    Bridge* b = g_bridge;
    if (!b || !rows) return;
    FgCamera camera;
    std::memcpy(camera.rows, rows, sizeof(camera.rows));
    camera.valid = true;
    camera.frameMs = frameMs;
    b->host.NoteCamera(camera);
}

void fgD3d11PublishTemporalInputs(ID3D11DeviceContext* ctx, const FgD3d11TemporalInputs& frame) {
    Bridge* b = g_bridge;
    if (!b) return;
    if (ctx != b->context.Get()) {
        if (b->publishWrongContextTotal++ == 0) describeContextMismatch(*b, ctx);
        ++b->publishWrongContext;
        return;
    }
    if (!fgD3d11WantsTemporalInputs()) { ++b->publishNotWanted; return; }
    if (!frame.camera) { ++b->publishNoCamera; return; }
    const uint32_t id = b->host.FrameId();
    b->sources.temporalId = b->nativeInputsId = 0;
    if (frame.xessSr && b->sharedXessQueue && b->nativeCandidateId == id) {
        b->nativeInputsId = id;
        ++b->publishNativeXess;
        return;
    }
    float rows[6][4];
    std::memcpy(rows, frame.camera, sizeof(rows));
    FgCamera camera;
    std::memcpy(camera.rows, rows, sizeof(camera.rows));
    LARGE_INTEGER ticks{}, frequency{};
    QueryPerformanceCounter(&ticks);
    QueryPerformanceFrequency(&frequency);
    camera.frameMs = fgFrameTimeMs(ticks.QuadPart, b->lastPublishTicks, frequency.QuadPart, frame.frameMs);
    b->lastPublishTicks = ticks.QuadPart;
    camera.valid = true;
    const char* cameraWhy = "";
    camera.parameters = fgCameraParameters(rows, &cameraWhy);
    if (!camera.parameters.valid) {
        ++b->inputsCameraUnusable;
        b->inputsCameraWhy = cameraWhy;
    }
    b->host.NoteCamera(camera);
    if (!frame.width || !frame.height || !frame.motion || !frame.depth) { ++b->inputsNoTextures; return; }
    FlatComputeInternalScope internal;
    if (!makeRenderInputs(*b, frame.width, frame.height) || FAILED(waitForSharedWrites(*b))) {
        ++b->inputsSetupFailed;
        return;
    }
    auto& inputs = b->renderInputs;
    const auto copy = [&](SharedRenderTexture& texture, ID3D11Texture2D* source) {
        const HRESULT hr = copyShared(*b, texture.d11.Get(), texture.key.Get(), source);
        static unsigned lines = 0;
        if (hr != S_OK && lines++ < 8)
            Log::get().note("%s: render input copy refused 0x%08X; presenting the game frame", b->host.Tag(), unsigned(hr));
        return hr == S_OK;
    };
    if (!copy(inputs.motion, frame.motion) || !copy(inputs.depth, frame.depth)) { ++b->inputsCopyFailed; return; }
    inputs.jitter = {frame.jitterX, frame.jitterY};
    inputs.reset = frame.reset || b->copiedHistory.NeedsReset(id);
    b->sources.temporalId = id;
    ++b->inputsPublished;
}

bool xessFgHudFollows(const XessFgShipPose& ship) {
    if (!xessFgWantsHudless()) return false;
    return g_bridge->host.HudDecision(ship, settings().hudThresholdDeg).motion == FgHudMotion::Follow;
}

bool xessFgWantsHudless() {
    const Bridge* b = g_bridge;
    return b && b->host.HudlessMode() && b->hudless11 && fgD3d11WantsTemporalInputs();
}

void xessFgNoteHudless(ID3D11Resource* output) {
    Bridge* b = g_bridge;
    if (!xessFgWantsHudless() || !output) return;
    ComPtr<ID3D11Texture2D> tex;
    const bool isTexture = SUCCEEDED(output->QueryInterface(IID_PPV_ARGS(tex.GetAddressOf())));
    D3D11_TEXTURE2D_DESC desc{};
    if (isTexture) tex->GetDesc(&desc);
    const bool fits = isTexture && desc.Width == b->width && desc.Height == b->height && desc.SampleDesc.Count == 1 &&
                      proxyFormatFor(desc.Format) == b->format;
    if (!fits || !copyHudless(*b, tex.Get())) {
        ++b->hudlessRefused;
        if (!fits && !b->hudlessRefusalNoted) {
            b->hudlessRefusalNoted = true;
            Log::get().note("%s: hud-less picture refused: the output is %ux%u format=%u samples=%u, the proxy is %ux%u format=%u",
                            b->host.Tag(), desc.Width, desc.Height, unsigned(desc.Format), desc.SampleDesc.Count, b->width, b->height, unsigned(b->format));
        }
        return;
    }
    b->sources.hudlessId = b->host.FrameId();
}

ID3D11UnorderedAccessView* xessFgUiTarget(uint32_t* width, uint32_t* height) {
    const Bridge* b = g_bridge;
    if (!xessFgWantsHudless() || !b->uiScratchUav || !width || !height) return nullptr;
    *width = b->width;
    *height = b->height;
    return b->uiScratchUav.Get();
}

void xessFgNoteUiTexture() {
    if (g_bridge) g_bridge->sources.uiId = g_bridge->host.FrameId();
}

// The on-foot HUD replay: the UI texture is empty for this frame (alpha 0), so the replayed HUD draws land on a clean texture.
void xessFgClearUiTexture() {
    Bridge* b = g_bridge;
    if (!b || !b->uiScratchRtv || !b->context || b->sources.HasUi(b->host.FrameId())) return;
    FlatComputeInternalScope internal;
    const FLOAT zero[4] = {0.f, 0.f, 0.f, 0.f};
    b->context->ClearRenderTargetView(b->uiScratchRtv.Get(), zero);
    b->sources.uiId = b->host.FrameId();
}

// On foot, the HUD-less picture was taken this frame (HOLD), and the UI texture exists: the game's HUD draws into the display picture are replayed.
bool xessFgOnFootHudWanted() {
    const Bridge* b = g_bridge;
    return xessFgWantsHudless() && b->host.HudDecision().onFoot && b->sources.HasHudless(b->host.FrameId()) && b->uiScratchRtv;
}

ID3D11RenderTargetView* xessFgUiRenderTarget(uint32_t* width, uint32_t* height) {
    const Bridge* b = g_bridge;
    if (!b || !b->uiScratchRtv || !width || !height) return nullptr;
    *width = b->width;
    *height = b->height;
    return b->uiScratchRtv.Get();
}

void xessFgOnFootHudCount(XessFgOnFootHud what, const char* pair) {
    Bridge* b = g_bridge;
    if (!b) return;
    switch (what) {
    case XessFgOnFootHud::Draw:
        ++b->onFootDraws;
        if (b->onFootFrameId != b->host.FrameId()) {
            b->onFootFrameId = b->host.FrameId();
            ++b->onFootFrames;
        }
        break;
    case XessFgOnFootHud::Replayed:
        ++b->onFootReplayed;
        if (!b->onFootPairNoted && pair) {
            b->onFootPairNoted = true;
            Log::get().note("%s: on-foot hud: the first replayed draw into the UI texture is %s", b->host.Tag(), pair);
        }
        break;
    case XessFgOnFootHud::SizeMismatch: ++b->onFootSizeMismatch; break;
    case XessFgOnFootHud::NoRenderTarget: ++b->onFootNoRtv; break;
    case XessFgOnFootHud::NoBlend: ++b->onFootNoBlend; break;
    }
}

#endif  // EDVR_HAVE_XESS || EDVR_HAVE_STREAMLINE || EDVR_HAVE_FSR4

}  // namespace edvr
