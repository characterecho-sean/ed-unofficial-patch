#include "fg_d3d11_feeder.h"

#include <windows.h>
#include <d3d11.h>
#include <dxgi1_2.h>
#include <cstdio>

#include "../common/config.h"
#include "../common/log.h"
#include "../common/runtime_profile.h"
#include "xess_fg.h"
#include "xess_fg_backend.h"

#ifndef EDVR_HAVE_XESS
#define EDVR_HAVE_XESS 0
#endif

#if EDVR_HAVE_XESS
#include <array>
#include <cmath>
#include <cstdarg>
#include <cstring>
#include <utility>
#include <d3d11_4.h>
#include <wrl/client.h>
#include "d3d11_dx12_bridge.h"
#include "fg_host.h"
#include "fg_d3d11_handoff.h"
#include "flat_compute_readback.h"
#include "flat_cpu_trace.h"
#include "xess_engine.h"
#include "xess_fg_presented.h"

using Microsoft::WRL::ComPtr;
#endif

namespace edvr {
namespace {

bool wantedByConfig() { return Config::get().getBool("fix.xess_frame_generation", false); }

#if EDVR_HAVE_XESS

constexpr UINT kPlainBuffers = 2;
constexpr DWORD kGpuWaitMs = 5000;

// The two settings, re-read only when the configuration changes (Config::generation()), not on every Present.
// The render thread's: Present, the resolver's xessFgWanted.
struct FgSettings {
    uint32_t generation = ~0u;
    bool wanted = false;
    uint32_t frames = 1;
    double hudThresholdDeg = hudmotion::kDefaultThresholdDeg;   // advanced.xess_fg_hud_motion_threshold
};
FgSettings g_settings;

const FgSettings& settings() {
    Config& cfg = Config::get();
    const uint32_t generation = cfg.generation();   // read before the values (config.h)
    if (generation != g_settings.generation) {
        g_settings.generation = generation;
        g_settings.wanted = cfg.getBool("fix.xess_frame_generation", false);
        g_settings.frames = static_cast<uint32_t>(cfg.getIntInRange("fix.xess_generated_frames", 1, 1, 3));
        const float threshold = cfg.getFloat("advanced.xess_fg_hud_motion_threshold", float(hudmotion::kDefaultThresholdDeg));
        g_settings.hudThresholdDeg = std::isfinite(threshold) && threshold >= 0.f ? double(threshold) : hudmotion::kDefaultThresholdDeg;
    }
    return g_settings;
}

struct CommandSlot {
    ComPtr<ID3D12CommandAllocator> allocator;
    ComPtr<ID3D12GraphicsCommandList> list;
};

struct Bridge {
    ComPtr<ID3D11Device> d11;
    ComPtr<ID3D11DeviceContext> context;
    ComPtr<ID3D11DeviceContext4> ctx4;
    ComPtr<ID3D12Device> d12;
    ComPtr<ID3D12CommandQueue> queue;
    // The bridge's own fences, each signalled by one queue only, so neither value can go backwards: `in` by D3D11
    // (Elite's frame is in the shared texture), `out` by D3D12 (the copy into the proxy finished; D3D11 and the CPU
    // wait on it). XeSS-SR's fence and counter are never touched.
    ComPtr<ID3D12Fence> in12, out12;
    ComPtr<ID3D11Fence> in11, out11;
    FgD3d11Handoff handoff;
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
    // The HUD-less picture: the game's output copy without the HUD layer and before the menus (xessFgNoteHudless).
    ComPtr<ID3D11Texture2D> hudless11;
    ComPtr<IDXGIKeyedMutex> hudlessKey;
    ComPtr<ID3D12Resource> hudless12;
    uint32_t hudlessId = 0;          // the frame id hudless11 was last written for
    uint64_t hudlessFromCopy = 0, hudlessFromBackBuffer = 0, hudlessRefused = 0, hudlessTagFailed = 0;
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
    uint32_t uiId = 0;                            // the frame id uiScratch was last written from the layer for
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
    FgHost host{makeXessFgBackend(), "xess-fg", "no XeSS-SR resolve tagged this frame (another AA mode, or a menu)",
                fgpresented::kXessStatusName};
    // The shared textures, all released together: makeShared, syncProxy, fallBack and the destructor.
    void releaseShared() {
        shared12.Reset(); sharedKey.Reset(); shared11.Reset();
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

// The XeSS-SR D3D12 device and queue, and the bridge's own fences and CPU event on them.
bool openD3D12(Bridge& b, IUnknown* device, char* why, size_t whySize) {
    if (!device || FAILED(device->QueryInterface(IID_PPV_ARGS(b.d11.GetAddressOf())))) {
        std::snprintf(why, whySize, "the swap chain's device is not a D3D11 device");
        return false;
    }
    b.d11->GetImmediateContext(b.context.GetAddressOf());
    if (!b.context || FAILED(b.context.As(&b.ctx4))) {
        std::snprintf(why, whySize, "the D3D11 context has no ID3D11DeviceContext4");
        return false;
    }
    XessD3D12Bridge shared;
    const char* reason = nullptr;
    if (!xessBorrowDx12Queue(b.d11.Get(), &shared, &reason)) {
        std::snprintf(why, whySize, "XeSS D3D12 bridge unavailable: %s", reason ? reason : "unknown");
        return false;
    }
    b.d12.Attach(shared.d12);
    b.queue.Attach(shared.queue);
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

bool shareTexture(Bridge& b, DXGI_FORMAT format, ComPtr<ID3D11Texture2D>& tex11, ComPtr<IDXGIKeyedMutex>& key,
                  ComPtr<ID3D12Resource>& tex12, char* why, size_t whySize) {
    HANDLE handle = nullptr;
    const bool opened = d3d11Dx12ShareTexture(b.d11.Get(), b.d12.Get(), b.width, b.height, format, false,
                                              "frame-generation back buffer", tex11.GetAddressOf(), key.GetAddressOf(), tex12.GetAddressOf(),
                                              &handle, why, whySize);
    if (handle) CloseHandle(handle);   // both opened objects keep the resource
    if (opened)
        Log::get().note("xess: slot=0 shared frame-generation back buffer %ux%u format=%u D3D11->D3D12 open ok",
                        b.width, b.height, unsigned(format));
    else
        Log::get().note("xess: refused: %s", why);
    return opened;
}

bool makeShared(Bridge& b, char* why, size_t whySize) {
    b.releaseShared();
    b.hudlessId = 0;
    b.uiId = 0;
    char reason[192] = "";
    if (!shareTexture(b, b.format, b.shared11, b.sharedKey, b.shared12, reason, sizeof(reason))) {
        std::snprintf(why, whySize, "shared back buffer: %s", reason[0] ? reason : "unknown");
        return false;
    }
    if (!b.host.HudlessMode()) return true;   // nothing tags a HUD-less picture or a UI texture
    // The HUD-less picture is not fatal: without it, every frame is tagged from the back buffer (submitToProxy).
    reason[0] = '\0';
    if (!shareTexture(b, b.format, b.hudless11, b.hudlessKey, b.hudless12, reason, sizeof(reason))) {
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
            !shareTexture(b, DXGI_FORMAT_R8G8B8A8_UNORM, b.ui11, b.uiKey, b.ui12, reason, sizeof(reason))) {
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
    if (!b || b->routes.Failed() || b->routes.FellBack() || !runtimeFlatProfile()) return;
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
    if (g_bridge) g_bridge->host.CommitRenderInputs(submitted);
}

// Drops the bridge. `keepWindow`: the hidden window stays, because the swap chain made on it may still be alive.
void teardown(bool keepWindow) {
    xessSetInputTagger(nullptr, nullptr);
    Bridge* b = g_bridge;
    g_bridge = nullptr;
    fgHostSetBridged(false);
    if (!b) return;
    if (IDXGISwapChain* shown = presenter(*b)) {
        if (b->presenterFullscreen) shown->SetFullscreenState(FALSE, nullptr);
    }
    if (!drainQueue(*b)) keepQueueResources(*b);
    // The old swap chain may still live on the hidden window, so it is not destroyed. At most one per session: once
    // Elite has a swap chain, device_hook.cpp makes no other bridged (it hooks only the first swap chain, H7).
    b->keepHiddenWindow = keepWindow;
    delete b;
}

// This frame's UI texture into the shared copy. It is the layer's only when the layer was written for this
// frame and the HUD-less picture is this frame's too (a frame tagged from the back buffer already holds the HUD). Else it is empty:
// FOLLOW, no HUD, or no HUD-less picture. False when the key was not taken in time: the shared copy still holds an
// earlier frame's HUD, so copyIn drops the frame rather than tag that HUD as this frame's.
bool copyUi(Bridge& b) {
    if (!b.ui11 || !b.uiScratch) return true;
    const bool fromLayer = b.uiId == b.host.FrameId() && b.hudlessId == b.host.FrameId();
    if (!fromLayer) {
        const FLOAT zero[4] = {0.f, 0.f, 0.f, 0.f};
        b.context->ClearUnorderedAccessViewFloat(b.uiScratchUav.Get(), zero);
    }
    if (d3d11Dx12TakeKey(b.uiKey.Get()) != S_OK) {
        ++b.uiFailed;
        return false;
    }
    b.context->CopyResource(b.ui11.Get(), b.uiScratch.Get());
    if (b.uiKey) b.uiKey->ReleaseSync(0);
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
    const HRESULT key = d3d11Dx12TakeKey(b.sharedKey.Get());
    if (key != S_OK) {
        *skipReason = key == static_cast<HRESULT>(WAIT_TIMEOUT) ? "keyed mutex timeout" :
                      key == static_cast<HRESULT>(WAIT_ABANDONED) ? "keyed mutex abandoned" : "keyed mutex refused";
        return false;
    }
    // The last copy's D3D12 read of the shared texture must finish before this write. A GPU wait here, not after
    // that read was submitted, so Elite's own rendering of this frame never waited on the D3D12 queue.
    HRESULT hr = b.handoff.LastOut() ? b.ctx4->Wait(b.out11.Get(), b.handoff.LastOut()) : S_OK;
    if (SUCCEEDED(hr) && !copyUi(b)) {   // true without the HUD-less mode's UI texture
        if (b.sharedKey) b.sharedKey->ReleaseSync(0);
        *skipReason = "UI texture keyed mutex not taken";
        return false;
    }
    if (SUCCEEDED(hr)) b.context->CopyResource(b.shared11.Get(), back);
    if (b.sharedKey) b.sharedKey->ReleaseSync(0);
    if (SUCCEEDED(hr)) hr = b.ctx4->Signal(b.in11.Get(), b.handoff.NextIn());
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
    if (d3d11Dx12TakeKey(b.hudlessKey.Get()) != S_OK) return false;
    // The last copy's D3D12 read of the shared texture must finish before this write (as in copyIn).
    HRESULT hr = b.handoff.LastOut() ? b.ctx4->Wait(b.out11.Get(), b.handoff.LastOut()) : S_OK;
    if (SUCCEEDED(hr)) b.context->CopyResource(b.hudless11.Get(), output);
    if (b.hudlessKey) b.hudlessKey->ReleaseSync(0);
    return SUCCEEDED(hr);
}

// Tag the current picture and UI only after recording the proxy copy. The
// backend reads these resources in the states supplied by the feeder.
void tagPresentation(Bridge& b, ID3D12GraphicsCommandList* list) {
    const bool fresh = b.hudlessId == b.host.FrameId() && b.hudless12;
    FgPresentationInputs frame;
    frame.list = list;
    frame.color = {b.shared12.Get(), D3D12_RESOURCE_STATE_COMMON};
    frame.hudless = {fresh ? b.hudless12.Get() : nullptr, D3D12_RESOURCE_STATE_COMMON};
    frame.uiTexture = {b.ui12.Get(), D3D12_RESOURCE_STATE_COMMON};
    frame.width = b.width;
    frame.height = b.height;
    const FgPresentationTags tags = b.host.TagPresentation(frame);
    if (!b.host.HudlessMode()) return;
    if (fresh) ++b.hudlessFromCopy;
    else ++b.hudlessFromBackBuffer;
    if (!tags.hudlessAccepted) ++b.hudlessTagFailed;
    if (!tags.uiAccepted) ++b.uiTagFailed;
    const uint64_t now = GetTickCount64();
    if (!b.hudlessReportMs) b.hudlessReportMs = now;
    if (now - b.hudlessReportMs >= 30000) {
        Log::get().note("%s: hud-less 30s: from-output-copy=%llu back-buffer=%llu refused=%llu tag-failed=%llu",
                        b.host.Tag(),
                        static_cast<unsigned long long>(b.hudlessFromCopy), static_cast<unsigned long long>(b.hudlessFromBackBuffer),
                        static_cast<unsigned long long>(b.hudlessRefused), static_cast<unsigned long long>(b.hudlessTagFailed));
        b.hudlessFromCopy = b.hudlessFromBackBuffer = b.hudlessRefused = b.hudlessTagFailed = 0;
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
        tagPresentation(b, slot.list.Get());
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
}

#endif  // EDVR_HAVE_XESS

}  // namespace

#if !EDVR_HAVE_XESS

bool fgD3d11HasFeeder() { return false; }
const char* fgD3d11LogTag() { return "fg"; }
bool xessFgWanted() { return false; }
HWND xessFgBeginCreate(IUnknown*, HWND, UINT*, UINT*, UINT) {
    if (runtimeLaunchProfile() == RuntimeProfile::Flat && wantedByConfig()) {
        Log::get().note("xess-fg: not started: this build has no XeSS SDK (EDVR_HAVE_XESS=0)");
        xessFgNoteProblem("this build has no XeSS SDK");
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

bool xessFgWanted() {
    const Bridge* b = g_bridge;
    return b && !b->routes.Failed() && !b->routes.FellBack() && settings().wanted;
}

HWND xessFgBeginCreate(IUnknown* device, HWND realWindow, UINT* width, UINT* height, UINT format) {
    if (runtimeLaunchProfile() != RuntimeProfile::Flat) return nullptr;
    xessFgNoteVendor(device);
    if (!wantedByConfig() || g_bridge || !realWindow) return nullptr;
    // Frames are generated only under the flat XeSS-SR resolve: with another AA mode at launch the bridge would copy
    // and present every frame through the proxy for nothing. Choosing XeSS later takes effect at the next launch.
    const std::string mode = Config::get().requestedTemporalMode();
    if (_stricmp(mode.c_str(), "xess") != 0) {
        Log::get().note("xess-fg: not started: the flat anti-aliasing mode is %s, not xess; the swap chain is made the "
                        "usual way", mode.c_str());
        return nullptr;
    }
    char why[320] = "";
    auto b = new Bridge();
    b->real = realWindow;
    b->format = proxyFormatFor(format);
    bool ok = true;
    if (b->format == DXGI_FORMAT_UNKNOWN) {
        std::snprintf(why, sizeof(why), "swap chain format %u is not one frame generation presents (RGBA8, BGRA8, RGB10A2)", format);
        ok = false;
    }
    ok = ok && openD3D12(*b, device, why, sizeof(why));
    if (ok) {
        UINT queryWidth = *width, queryHeight = *height;
        clientSize(realWindow, &queryWidth, &queryHeight);
        ok = b->host.Prepare(b->d12.Get(), b->queue.Get(), queryWidth, queryHeight, b->format, why, sizeof(why));
    }
    if (ok) {
        b->hidden = makeHiddenWindow();
        if (!b->hidden) {
            std::snprintf(why, sizeof(why), "hidden window could not be made (Win32=%lu)", GetLastError());
            ok = false;
        }
    }
    if (!ok) {
        Log::get().note("%s: not started: %s; the swap chain is made the usual way", b->host.Tag(), why);
        xessFgNoteProblem(why);
        drainQueue(*b);
        delete b;
        return nullptr;
    }
    clientSize(realWindow, width, height);
    b->width = *width;
    b->height = *height;
    g_bridge = b;
    Log::get().note("%s: Elite's swap chain goes on hidden window %p; the proxy will own window %p (%ux%u format=%u, "
                    "GPU maximum %u generated frames)", b->host.Tag(), static_cast<void*>(b->hidden), static_cast<void*>(realWindow),
                    *width, *height, format, xessFgMaxGeneratedFrames());
    return b->hidden;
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
    xessSetInputTagger(&tagInputs, &commitInputs);
    fgHostSetBridged(true);
    Log::get().note("%s: bridge ready: proxy %ux%u format=%u buffers=%u tearing=%u; Elite's swap chain flags=0x%X%s; "
                    "XeLL low latency on; GPU maximum %u generated frames; frame generation runs while "
                    "fix.xess_frame_generation is on and the flat XeSS-SR resolve runs", b->host.Tag(), b->width, b->height,
                    unsigned(b->format), FgHost::kProxyBuffers, b->host.Tearing() ? 1u : 0u, b->hiddenFlags,
                    (b->hiddenFlags & DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT)
                        ? " (frame-latency waitable: the hidden swap chain is never presented, so a wait on its object would not end)"
                        : "", xessFgMaxGeneratedFrames());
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
    // A frame that cannot be copied is dropped (below), but one that never can again would freeze the window on the
    // last good image while the game runs on: after 30 in a row, the plain swap chain takes over.
    const unsigned droppedRun = b->routes.RecordCopy(copied);
    if (b->routes.DropLimitExceeded())
        fault(*b, "%u frames in a row could not be copied to the proxy (last: %s)", droppedRun, skipReason);
    if (b->routes.Failed()) {
        fallBack(*b);
        return plainPresentCounted(*b, hidden, syncInterval, flags);
    }
    if (!copied) {
        b->host.DropFrame(skipReason);
        return S_OK;
    }

    const FgSettings& s = settings();
    return b->host.Present(syncInterval, flags, {s.wanted, runtimeFlatProfile(), s.frames, "fix.xess_frame_generation is off"});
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
    return shown ? shown->ResizeTarget(mode) : DXGI_ERROR_INVALID_CALL;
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

bool xessFgHudFollows(const XessFgShipPose& ship) {
    if (!xessFgWantsHudless()) return false;
    return g_bridge->host.HudDecision(ship, settings().hudThresholdDeg).motion == FgHudMotion::Follow;
}

bool xessFgWantsHudless() {
    const Bridge* b = g_bridge;
    return b && b->host.Presenter() && !b->routes.Failed() && !b->routes.FellBack() && b->host.HudlessMode() && b->hudless11 && runtimeFlatProfile() && settings().wanted;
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
    b->hudlessId = b->host.FrameId();
}

ID3D11UnorderedAccessView* xessFgUiTarget(uint32_t* width, uint32_t* height) {
    const Bridge* b = g_bridge;
    if (!xessFgWantsHudless() || !b->uiScratchUav || !width || !height) return nullptr;
    *width = b->width;
    *height = b->height;
    return b->uiScratchUav.Get();
}

void xessFgNoteUiTexture() {
    if (g_bridge) g_bridge->uiId = g_bridge->host.FrameId();
}

// The on-foot HUD replay: the UI texture is empty for this frame (alpha 0), so the replayed HUD draws land on a clean texture.
void xessFgClearUiTexture() {
    Bridge* b = g_bridge;
    if (!b || !b->uiScratchRtv || !b->context || b->uiId == b->host.FrameId()) return;   // already this frame's: the layer's, or cleared
    FlatComputeInternalScope internal;
    const FLOAT zero[4] = {0.f, 0.f, 0.f, 0.f};
    b->context->ClearRenderTargetView(b->uiScratchRtv.Get(), zero);
    b->uiId = b->host.FrameId();
}

// On foot, the HUD-less picture was taken this frame (HOLD), and the UI texture exists: the game's HUD draws into the display picture are replayed.
bool xessFgOnFootHudWanted() {
    const Bridge* b = g_bridge;
    return xessFgWantsHudless() && b->host.HudDecision().onFoot && b->hudlessId == b->host.FrameId() && b->uiScratchRtv;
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

#endif  // EDVR_HAVE_XESS

}  // namespace edvr
