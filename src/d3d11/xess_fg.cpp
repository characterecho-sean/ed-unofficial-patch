#include "xess_fg.h"
#include "xess_fg_backend.h"

#include <atomic>
#include <cstdio>
#include <windows.h>

#include "../common/config.h"
#include "../common/log.h"
#include "fg_host.h"
#include "xess_fg_debug_view.h"

#ifndef EDVR_HAVE_XESS
#define EDVR_HAVE_XESS 0
#endif

#if EDVR_HAVE_XESS
#include <cmath>
#include <cstring>
#include <cwchar>
#include <utility>
#include <wrl/client.h>
#include <dxgi.h>
#include <xess_fg/xefg_swapchain_d3d12.h>
#include <xess_fg/xefg_swapchain_debug.h>
#include <xell/xell_d3d12.h>
#include "flat_cpu_trace.h"
#include "load_proc.h"
using Microsoft::WRL::ComPtr;
#endif

namespace edvr {
namespace {

std::atomic<uint32_t> g_maxFrames{0};
// The first reason frame generation did not start or stopped, for the panel. Written once, then published.
std::atomic<int> g_problemState{0};   // 0 none, 1 being written, 2 readable
char g_problem[240] = "";

void noteProblem(const char* text) {
    int expected = 0;
    if (!g_problemState.compare_exchange_strong(expected, 1, std::memory_order_acq_rel)) return;
    std::snprintf(g_problem, sizeof(g_problem), "%s", text ? text : "unknown");
    g_problemState.store(2, std::memory_order_release);
}

// advanced.xess_fg_debug_view (docs\xess-fg-artifacts-2026-11-28.md): XeSS-FG's own debug features, so a screen recording shows which
// frames are generated and keeps a generation artifact on screen. Its F8 Debug row is menu.cpp's, its rig tools\xess_fg_debug_test. The
// values and what to send when are xess_fg_debug_view.h's. The key is
// re-read only when the configuration changes (Config::generation()). The render thread's.
struct DebugViewSetting {
    uint32_t generation = ~0u;
    fgdebug::View view = fgdebug::View::Off;
    bool known = true;   // the text was one of the four values
    char raw[48] = "";   // the text, for the line that names an unknown one
};
DebugViewSetting g_debugSetting;
fgdebug::Tracker g_debugTracker;   // outlives any one bridge, so a context made again is told the view again

const DebugViewSetting& debugViewSetting() {
    Config& cfg = Config::get();
    const uint32_t generation = cfg.generation();   // read before the value (config.h)
    if (generation != g_debugSetting.generation) {
        g_debugSetting.generation = generation;
        const std::string raw = cfg.getString("advanced.xess_fg_debug_view", "off");
        g_debugSetting.known = fgdebug::parseView(raw.c_str(), &g_debugSetting.view);
        std::snprintf(g_debugSetting.raw, sizeof(g_debugSetting.raw), "%s", raw.c_str());
    }
    return g_debugSetting;
}

// A step's one line, when it has one. `results[f]`: that feature call's answer, null for a call not made.
void debugViewLog(const fgdebug::Step& st, const DebugViewSetting& s, const char* const results[fgdebug::kFeatureCount]) {
    if (!st.log) return;
    char line[640];
    fgdebug::formatLine(line, sizeof(line), st, s.raw, results);
    Log::get().note("%s", line);
}

#if EDVR_HAVE_XESS

struct FgApi {
    decltype(&xefgSwapChainGetVersion) getVersion = nullptr;
    decltype(&xefgSwapChainD3D12CreateContext) createContext = nullptr;
    decltype(&xefgSwapChainD3D12BuildPipelines) buildPipelines = nullptr;
    decltype(&xefgSwapChainD3D12GetProperties) getProperties = nullptr;
    decltype(&xefgSwapChainD3D12InitFromSwapChainDesc) initFromDesc = nullptr;
    decltype(&xefgSwapChainD3D12GetSwapChainPtr) getSwapChainPtr = nullptr;
    decltype(&xefgSwapChainD3D12GetInitializationParameters) getInitParams = nullptr;
    decltype(&xefgSwapChainD3D12TagFrameResource) tagResource = nullptr;
    decltype(&xefgSwapChainTagFrameConstants) tagConstants = nullptr;
    decltype(&xefgSwapChainSetEnabled) setEnabled = nullptr;
    decltype(&xefgSwapChainSetPresentId) setPresentId = nullptr;
    decltype(&xefgSwapChainGetLastPresentStatus) lastStatus = nullptr;
    decltype(&xefgSwapChainSetLoggingCallback) setLogging = nullptr;
    decltype(&xefgSwapChainDestroy) destroy = nullptr;
    decltype(&xefgSwapChainSetLatencyReduction) setLatency = nullptr;
    decltype(&xefgSwapChainSetNumInterpolatedFrames) setFrames = nullptr;
    // advanced.xess_fg_debug_view: optional; null when the library lacks it, and the debug view says so.
    decltype(&xefgSwapChainEnableDebugFeature) enableDebug = nullptr;
    // The HUD-less picture: optional, null when the library lacks it (the bridge then runs with no UI mode, as before).
    decltype(&xefgSwapChainSetUiCompositionState) setUiComposition = nullptr;
};
static_assert(static_cast<uint32_t>(XEFG_SWAPCHAIN_DEBUG_FEATURE_SHOW_ONLY_INTERPOLATION) == fgdebug::kFeatureShowOnlyInterpolation &&
                  static_cast<uint32_t>(XEFG_SWAPCHAIN_DEBUG_FEATURE_TAG_INTERPOLATED_FRAMES) == fgdebug::kFeatureTagInterpolatedFrames &&
                  static_cast<uint32_t>(XEFG_SWAPCHAIN_DEBUG_FEATURE_PRESENT_FAILED_INTERPOLATION) == fgdebug::kFeaturePresentFailedInterpolation &&
                  static_cast<int>(XEFG_SWAPCHAIN_DEBUG_FEATURE_RES_COUNT) == fgdebug::kFeatureCount,
              "xess_fg_debug_view.h's feature numbers are xefg_swapchain_debug.h's");

struct LlApi {
    decltype(&xellD3D12CreateContext) createContext = nullptr;
    decltype(&xellDestroyContext) destroy = nullptr;
    decltype(&xellSetSleepMode) setSleepMode = nullptr;
    decltype(&xellSleep) sleep = nullptr;
    decltype(&xellAddMarkerData) marker = nullptr;
    decltype(&xellGetVersion) getVersion = nullptr;
    decltype(&xellSetLoggingCallback) setLogging = nullptr;
};

class XessFgBackend final : public IFgBackend {
public:
    bool Prepare(ID3D12Device*, uint32_t width, uint32_t height, DXGI_FORMAT, char* why, size_t whySize) override;
    bool CreatePresenter(HWND, const DXGI_SWAP_CHAIN_DESC1&, ID3D12CommandQueue*, IDXGIFactory2*, IDXGISwapChain4**,
                         char* why, size_t whySize) override;
    bool BeginPresentation(char* why, size_t whySize) override;
    void Shutdown() override;
    uint32_t MaxGeneratedFrames() const override { return xessFgMaxGeneratedFrames(); }
    bool HudlessMode() const override { return hudlessMode; }
    // BACKBUFFER_HUDLESS_UITEXTURE: the UI texture carries the HUD apart from the HUD-less picture.
    bool HudCanFollow() const override { return true; }
    bool TagRenderInputs(const FgRenderInputs&) override;
    FgPresentationTags TagPresentation(const FgPresentationInputs&) override;
    void StartFrame(uint32_t id) override;
    void EndRenderSubmit(uint32_t id) override { Marker(id, XELL_RENDERSUBMIT_END); }
    void SetEnabled(bool enabled, uint32_t id, const char* reason) override;
    bool SetGeneratedFrames(uint32_t frames) override;
    void BeforePresent(bool stopped) override { debugViewStep(this, stopped); }
    void BeginPresent(uint32_t id, bool hasFrame) override;
    FgPresentStatus EndPresent(uint32_t id, bool hasFrame) override;

private:
    friend void debugViewStep(XessFgBackend*, bool);
    bool LoadLibraries(char* why, size_t whySize);
    void Marker(uint32_t id, xell_latency_marker_type_t);
    xefg_swapchain_result_t TagTexture(ID3D12GraphicsCommandList*, uint32_t frameId, uint32_t width, uint32_t height,
                                       FgResource, xefg_swapchain_resource_type_t);

    // The modules stay loaded so late callbacks can still find their code.
    HMODULE fgModule = nullptr, llModule = nullptr;
    FgApi fg;
    LlApi ll;
    xefg_swapchain_handle_t fgContext = nullptr;
    xell_context_handle_t llContext = nullptr;
    uint32_t initFlags = 0;
    uint64_t debugContext = 0;
    uint64_t statusFailures = 0;
    bool hudlessMode = false;
};

uint64_t g_debugContextSerial = 0;
std::atomic<bool> g_debugExport{false};
std::atomic<int> g_debugBlocked{-1};

const char* fgResultName(xefg_swapchain_result_t r) {
    switch (r) {
    case XEFG_SWAPCHAIN_RESULT_SUCCESS: return "success";
    case XEFG_SWAPCHAIN_RESULT_WARNING_OLD_DRIVER: return "warning-old-driver";
    case XEFG_SWAPCHAIN_RESULT_WARNING_TOO_FEW_FRAMES: return "warning-too-few-frames";
    case XEFG_SWAPCHAIN_RESULT_WARNING_FRAMES_ID_MISMATCH: return "warning-frame-id-mismatch";
    case XEFG_SWAPCHAIN_RESULT_WARNING_MISSING_PRESENT_STATUS: return "warning-missing-present-status";
    case XEFG_SWAPCHAIN_RESULT_WARNING_RESOURCE_SIZES_MISMATCH: return "warning-resource-sizes-mismatch";
    case XEFG_SWAPCHAIN_RESULT_ERROR_UNSUPPORTED_DEVICE: return "unsupported-device";
    case XEFG_SWAPCHAIN_RESULT_ERROR_UNSUPPORTED_DRIVER: return "unsupported-driver";
    case XEFG_SWAPCHAIN_RESULT_ERROR_INVALID_ARGUMENT: return "invalid-argument";
    case XEFG_SWAPCHAIN_RESULT_ERROR_DEVICE_OUT_OF_MEMORY: return "out-of-memory";
    case XEFG_SWAPCHAIN_RESULT_ERROR_UNSUPPORTED: return "unsupported";
    case XEFG_SWAPCHAIN_RESULT_ERROR_MISMATCH_INPUT_RESOURCES: return "mismatch-input-resources";
    case XEFG_SWAPCHAIN_RESULT_ERROR_INCORRECT_INPUT_RESOURCES: return "incorrect-input-resources";
    case XEFG_SWAPCHAIN_RESULT_ERROR_LATENCY_REDUCTION_UNSUPPORTED: return "latency-reduction-unsupported";
    case XEFG_SWAPCHAIN_RESULT_ERROR_DXGI_INVALID_CALL: return "dxgi-invalid-call";
    case XEFG_SWAPCHAIN_RESULT_ERROR_WRONG_CALL_ORDER: return "wrong-call-order";
    default: return "error";
    }
}

void fgLog(const char* message, xefg_swapchain_logging_level_t level, void*) {
    static std::atomic<unsigned> lines{0};
    if (lines.fetch_add(1, std::memory_order_relaxed) >= 400) return;   // a chatty failure must not fill the log
    Log::get().note("xess-fg: library %s: %s", level >= XEFG_SWAPCHAIN_LOGGING_LEVEL_ERROR ? "error" :
                    level == XEFG_SWAPCHAIN_LOGGING_LEVEL_WARNING ? "warning" : "info", message ? message : "");
}

void llLog(const char* message, xell_logging_level_t level) {
    static std::atomic<unsigned> lines{0};
    if (lines.fetch_add(1, std::memory_order_relaxed) >= 200) return;
    Log::get().note("xess-fg: XeLL %s: %s", level >= XELL_LOGGING_LEVEL_ERROR ? "error" :
                    level == XELL_LOGGING_LEVEL_WARNING ? "warning" : level == XELL_LOGGING_LEVEL_INFO ? "info" : "debug",
                    message ? message : "");
}

void debugViewStep(XessFgBackend* b, bool stopped) {
    const DebugViewSetting& s = debugViewSetting();
    uint64_t context = 0;
    fgdebug::Blocked blocked = fgdebug::Blocked::None;
    if (!b)
        blocked = fgHostBridgedThisSession() ? fgdebug::Blocked::Released : fgdebug::Blocked::NoBridge;
    else if (!b->fgContext || stopped)
        blocked = fgdebug::Blocked::Stopped;
    else if (!b->fg.enableDebug)
        blocked = fgdebug::Blocked::NoExport;
    else
        context = b->debugContext;
    const fgdebug::Step st = fgdebug::step(g_debugTracker, s.view, s.known, context, blocked);
    if (b) g_debugBlocked.store(static_cast<int>(st.blocked), std::memory_order_relaxed);
    const char* results[fgdebug::kFeatureCount] = {nullptr, nullptr, nullptr};
    // step sends only with blocked None, which needs a bridge with the debug export.
    for (int f = 0; st.send && f < fgdebug::kFeatureCount; ++f) {
        const xefg_swapchain_result_t r = b->fg.enableDebug(b->fgContext, static_cast<xefg_swapchain_debug_feature_t>(f), st.enable[f], nullptr);
        results[f] = r == XEFG_SWAPCHAIN_RESULT_SUCCESS ? "ok" : fgResultName(r);
    }
    debugViewLog(st, s, results);
}

// A library beside this module, never one found on the search path or already loaded from elsewhere.
HMODULE loadBeside(const wchar_t* name, char* why, size_t whySize) {
    HMODULE self = nullptr;
    if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                            reinterpret_cast<LPCWSTR>(&xessFgBridged), &self) || !self) {
        std::snprintf(why, whySize, "ED-UP module could not be located (Win32=%lu)", GetLastError());
        return nullptr;
    }
    wchar_t path[MAX_PATH]{};
    const DWORD length = GetModuleFileNameW(self, path, MAX_PATH);
    wchar_t* const slash = length && length < MAX_PATH ? wcsrchr(path, L'\\') : nullptr;
    if (!slash || size_t(slash + 1 - path) + wcslen(name) + 1 > MAX_PATH) {
        std::snprintf(why, whySize, "ED-UP module path could not be read");
        return nullptr;
    }
    wcscpy_s(slash + 1, MAX_PATH - size_t(slash + 1 - path), name);
    if (GetFileAttributesW(path) == INVALID_FILE_ATTRIBUTES) {
        std::snprintf(why, whySize, "%ls is missing beside ED-UP", name);
        return nullptr;
    }
    HMODULE module = LoadLibraryExW(path, nullptr, LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_DEFAULT_DIRS);
    if (!module) {
        std::snprintf(why, whySize, "%ls beside ED-UP failed to load (Win32=%lu)", name, GetLastError());
        return nullptr;
    }
    wchar_t loaded[MAX_PATH]{};
    const DWORD loadedLength = GetModuleFileNameW(module, loaded, MAX_PATH);
    if (!loadedLength || loadedLength >= MAX_PATH || _wcsicmp(loaded, path) != 0) {
        std::snprintf(why, whySize, "%ls resolved to another module", name);
        return nullptr;   // left loaded: another copy owns it
    }
    return module;
}

// Loads both libraries and resolves every export used. Fills `why` and returns false on any miss.
bool XessFgBackend::LoadLibraries(char* why, size_t whySize) {
    if (!fgModule) fgModule = loadBeside(L"libxess_fg.dll", why, whySize);
    if (!fgModule) return false;
    if (!llModule) llModule = loadBeside(L"libxell.dll", why, whySize);
    if (!llModule) return false;
    FgApi& f = fg;
    if (!loadProc(fgModule, "xefgSwapChainGetVersion", f.getVersion) ||
        !loadProc(fgModule, "xefgSwapChainD3D12CreateContext", f.createContext) ||
        !loadProc(fgModule, "xefgSwapChainD3D12BuildPipelines", f.buildPipelines) ||
        !loadProc(fgModule, "xefgSwapChainD3D12GetProperties", f.getProperties) ||
        !loadProc(fgModule, "xefgSwapChainD3D12InitFromSwapChainDesc", f.initFromDesc) ||
        !loadProc(fgModule, "xefgSwapChainD3D12GetSwapChainPtr", f.getSwapChainPtr) ||
        !loadProc(fgModule, "xefgSwapChainD3D12GetInitializationParameters", f.getInitParams) ||
        !loadProc(fgModule, "xefgSwapChainD3D12TagFrameResource", f.tagResource) ||
        !loadProc(fgModule, "xefgSwapChainTagFrameConstants", f.tagConstants) ||
        !loadProc(fgModule, "xefgSwapChainSetEnabled", f.setEnabled) ||
        !loadProc(fgModule, "xefgSwapChainSetPresentId", f.setPresentId) ||
        !loadProc(fgModule, "xefgSwapChainGetLastPresentStatus", f.lastStatus) ||
        !loadProc(fgModule, "xefgSwapChainSetLoggingCallback", f.setLogging) ||
        !loadProc(fgModule, "xefgSwapChainDestroy", f.destroy) ||
        !loadProc(fgModule, "xefgSwapChainSetLatencyReduction", f.setLatency) ||
        !loadProc(fgModule, "xefgSwapChainSetNumInterpolatedFrames", f.setFrames)) {
        std::snprintf(why, whySize, "libxess_fg.dll lacks a required export");
        return false;
    }
    // advanced.xess_fg_debug_view: optional. A library without it runs as before, and the debug view says it is unavailable.
    loadProc(fgModule, "xefgSwapChainEnableDebugFeature", f.enableDebug);
    loadProc(fgModule, "xefgSwapChainSetUiCompositionState", f.setUiComposition);
    g_debugExport.store(f.enableDebug != nullptr, std::memory_order_relaxed);
    if (!f.enableDebug)
        Log::get().note("xess-fg: libxess_fg.dll does not export xefgSwapChainEnableDebugFeature; the debug view "
                        "(advanced.xess_fg_debug_view) is unavailable");
    LlApi& l = ll;
    if (!loadProc(llModule, "xellD3D12CreateContext", l.createContext) ||
        !loadProc(llModule, "xellDestroyContext", l.destroy) ||
        !loadProc(llModule, "xellSetSleepMode", l.setSleepMode) ||
        !loadProc(llModule, "xellSleep", l.sleep) ||
        !loadProc(llModule, "xellAddMarkerData", l.marker) ||
        !loadProc(llModule, "xellGetVersion", l.getVersion) ||
        !loadProc(llModule, "xellSetLoggingCallback", l.setLogging)) {
        std::snprintf(why, whySize, "libxell.dll lacks a required export");
        return false;
    }
    xefg_swapchain_version_t fv{};
    xell_version_t lv{};
    if (f.getVersion(&fv) != XEFG_SWAPCHAIN_RESULT_SUCCESS || fv.major != 1 || fv.minor < 3) {
        std::snprintf(why, whySize, "libxess_fg.dll version %u.%u.%u is not 1.3 or later 1.x", fv.major, fv.minor, fv.patch);
        return false;
    }
    if (l.getVersion(&lv) != XELL_RESULT_SUCCESS || lv.major != 1 || lv.minor < 3) {
        std::snprintf(why, whySize, "libxell.dll version %u.%u.%u is not 1.3 or later 1.x", lv.major, lv.minor, lv.patch);
        return false;
    }
    Log::get().note("xess-fg: libraries loaded: XeSS-FG %u.%u.%u, XeLL %u.%u.%u", fv.major, fv.minor, fv.patch,
                    lv.major, lv.minor, lv.patch);
    return true;
}

bool XessFgBackend::Prepare(ID3D12Device* device, uint32_t width, uint32_t height, DXGI_FORMAT format,
                            char* why, size_t whySize) {
    bool ok = LoadLibraries(why, whySize);
    if (ok) {
        const xell_result_t lr = ll.createContext(device, &llContext);
        if (lr != XELL_RESULT_SUCCESS) {
            std::snprintf(why, whySize, "xellD3D12CreateContext returned %d", int(lr));
            llContext = nullptr;
            ok = false;
        } else {
            ll.setLogging(llContext, XELL_LOGGING_LEVEL_WARNING, &llLog);
        }
    }
    if (ok) {
        const xefg_swapchain_result_t fr = fg.createContext(device, &fgContext);
        if (fr != XEFG_SWAPCHAIN_RESULT_SUCCESS) {
            std::snprintf(why, whySize, "xefgSwapChainD3D12CreateContext returned %s (%d)", fgResultName(fr), int(fr));
            fgContext = nullptr;
            ok = false;
        }
    }
    if (ok) {
        debugContext = ++g_debugContextSerial;   // advanced.xess_fg_debug_view
        fg.setLogging(fgContext, XEFG_SWAPCHAIN_LOGGING_LEVEL_WARNING, &fgLog, nullptr);
        initFlags = XEFG_SWAPCHAIN_INIT_FLAG_INVERTED_DEPTH;
        xefg_swapchain_d3d12_init_params_t params{};
        params.initFlags = initFlags;
        params.maxInterpolatedFrames = XEFG_SWAPCHAIN_USE_MAX_SUPPORTED_INTERPOLATED_FRAMES;
        // The swap chain's real size and format: XeSS-FG logs "Back buffer width is zero" for a 0x0 query (flight
        // 20261113_012553).
        xefg_swapchain_properties_t props{};
        if (fg.getProperties(fgContext, &params, width, height, format, &props) >= 0 &&
            props.maxSupportedInterpolations)
            g_maxFrames.store(props.maxSupportedInterpolations, std::memory_order_relaxed);
        const xefg_swapchain_result_t lr = fg.setLatency(fgContext, llContext);
        if (lr < 0) {
            std::snprintf(why, whySize, "xefgSwapChainSetLatencyReduction returned %s", fgResultName(lr));
            ok = false;
        }
    }
    if (ok) {
        // Compiles in the background while Elite finishes starting; initialization waits for it.
        const xefg_swapchain_result_t pr = fg.buildPipelines(fgContext, nullptr, 0, initFlags);
        if (pr < 0) Log::get().note("xess-fg: pipeline build did not start: %s", fgResultName(pr));
    }
    return ok;
}

bool XessFgBackend::CreatePresenter(HWND realWindow, const DXGI_SWAP_CHAIN_DESC1& desc,
                                    ID3D12CommandQueue* queue, IDXGIFactory2* factory, IDXGISwapChain4** proxy,
                                    char* why, size_t whySize) {
    bool ok = true;
    xefg_swapchain_d3d12_init_params_t params{};
    params.initFlags = initFlags;
    params.maxInterpolatedFrames = XEFG_SWAPCHAIN_USE_MAX_SUPPORTED_INTERPOLATED_FRAMES;
    // The HUD-less picture (xessFgNoteHudless) needs the HUDLESS mode and UI composition on; without the export, the HUD is interpolated.
    const bool hudlessAvailable = fg.setUiComposition != nullptr;
    params.uiMode = hudlessAvailable ? XEFG_SWAPCHAIN_UI_MODE_BACKBUFFER_HUDLESS_UITEXTURE : XEFG_SWAPCHAIN_UI_MODE_NONE;
    const xefg_swapchain_result_t ir =
        fg.initFromDesc(fgContext, realWindow, &desc, nullptr, queue, factory, &params);
    if (ir < 0) {
        std::snprintf(why, whySize, "xefgSwapChainD3D12InitFromSwapChainDesc returned %s (%d)", fgResultName(ir), int(ir));
        ok = false;
    } else if (fg.getSwapChainPtr(fgContext, IID_PPV_ARGS(proxy)) < 0 || !*proxy) {
        std::snprintf(why, whySize, "the proxy swap chain pointer was refused");
        ok = false;
    }
    if (ok) {
        xefg_swapchain_d3d12_init_params_t applied{};
        if (fg.getInitParams(fgContext, &applied) >= 0 && applied.maxInterpolatedFrames)
            g_maxFrames.store(applied.maxInterpolatedFrames, std::memory_order_relaxed);
    }
    if (ok && !hudlessAvailable)
        Log::get().note("xess-fg: hud-less picture off: libxess_fg.dll lacks xefgSwapChainSetUiCompositionState; the UI is "
                        "interpolated with the scene");
    if (ok && hudlessAvailable) {
        const xefg_swapchain_result_t cr = fg.setUiComposition(fgContext, XEFG_SWAPCHAIN_UI_COMPOSITION_STATE_ENABLED);
        hudlessMode = cr >= 0;
        if (hudlessMode) {
            Log::get().note("xess-fg: hud-less picture on: UI mode BACKBUFFER_HUDLESS_UITEXTURE, UI composition on");
        } else {
            // The context was made for BACKBUFFER_HUDLESS_UITEXTURE, which expects the HUD-less and UI inputs. Without
            // UI composition those are never tagged, so the bridge does not start and the plain swap chain presents.
            std::snprintf(why, whySize, "xefgSwapChainSetUiCompositionState returned %s (%d)", fgResultName(cr), int(cr));
            ok = false;
        }
    }
    return ok;
}

bool XessFgBackend::BeginPresentation(char* why, size_t whySize) {
    xell_sleep_params_t sleep{};
    sleep.bLowLatencyMode = 1;
    const xell_result_t sr = ll.setSleepMode(llContext, &sleep);
    if (sr == XELL_RESULT_SUCCESS) return true;
    std::snprintf(why, whySize, "xellSetSleepMode returned %d", int(sr));
    return false;
}

void XessFgBackend::Shutdown() {
    // The host has released the proxy. XeSS-FG must go before XeLL.
    if (fgContext) fg.destroy(fgContext);
    if (llContext) ll.destroy(llContext);
    fgContext = nullptr;
    llContext = nullptr;
    hudlessMode = false;
}

void XessFgBackend::Marker(uint32_t id, xell_latency_marker_type_t marker) {
    if (!llContext) return;
    openxr::NativeCpuTraceSpan span(EdvrCpuXellMarker, flatCpuTraceOn());
    ll.marker(llContext, id, marker);
    span.finishVoid(static_cast<int64_t>(marker));
}

void XessFgBackend::StartFrame(uint32_t id) {
    if (!llContext) return;
    {
        openxr::NativeCpuTraceSpan span(EdvrCpuXellSleep, flatCpuTraceOn());
        span.finish(ll.sleep(llContext, id));
    }
    Marker(id, XELL_SIMULATION_START);
    Marker(id, XELL_SIMULATION_END);
    Marker(id, XELL_RENDERSUBMIT_START);
}

// The camera, split into the view and projection XeSS-FG asks for (row-vector, as DirectXMath stores them).
// The resolver's rows are clip = [p,1] * M with a symmetric reversed infinite projection: columns 0 and 1 are
// the right and up axes scaled by the projection's x and y scales, column 3 is the forward axis (w = view z),
// and column 2 is the near plane alone. So M = V * P with V = [right | up | forward] and P that diagonal.
void cameraMatrices(const FgCamera& camera, float view[16], float projection[16]) {
    std::memset(view, 0, 16 * sizeof(float));
    std::memset(projection, 0, 16 * sizeof(float));
    const float (*m)[4] = camera.rows;
    const float sx = std::sqrt(m[0][0] * m[0][0] + m[1][0] * m[1][0] + m[2][0] * m[2][0]);
    const float sy = std::sqrt(m[0][1] * m[0][1] + m[1][1] * m[1][1] + m[2][1] * m[2][1]);
    if (!camera.valid || !(sx > 0.f) || !(sy > 0.f) || !std::isfinite(sx) || !std::isfinite(sy)) {
        view[0] = view[5] = view[10] = view[15] = 1.f;
        projection[0] = projection[5] = projection[10] = projection[15] = 1.f;
        return;
    }
    for (int k = 0; k < 4; ++k) {
        view[k * 4 + 0] = m[k][0] / sx;
        view[k * 4 + 1] = m[k][1] / sy;
        view[k * 4 + 2] = m[k][3];
        view[k * 4 + 3] = k == 3 ? 1.f : 0.f;
    }
    projection[0] = sx;
    projection[5] = sy;
    projection[11] = 1.f;          // w = view z
    projection[14] = m[3][2];      // z = near: reversed infinite depth near / z
}

bool XessFgBackend::TagRenderInputs(const FgRenderInputs& frame) {
    const uint32_t id = frame.frameId;
    const auto rm = TagTexture(frame.list, id, frame.width, frame.height, frame.motion, XEFG_SWAPCHAIN_RES_MOTION_VECTOR);
    const auto rd = TagTexture(frame.list, id, frame.width, frame.height, frame.depth, XEFG_SWAPCHAIN_RES_DEPTH);
    xefg_swapchain_frame_constant_data_t constants{};
    cameraMatrices(frame.camera, constants.viewMatrix, constants.projectionMatrix);
    constants.jitterOffsetX = frame.jitter.x;   // render pixels, positive right/down, as XeSS-SR takes them
    constants.jitterOffsetY = frame.jitter.y;
    constants.motionVectorScaleX = 1.f;  // current -> previous, in render pixels
    constants.motionVectorScaleY = 1.f;
    constants.resetHistory = frame.reset.history ? 1u : 0u;
    constants.frameRenderTime = frame.camera.frameMs;
    const xefg_swapchain_result_t rc = fg.tagConstants(fgContext, id, &constants);
    if (rm < 0 || rd < 0 || rc < 0) {
        static unsigned lines = 0;
        if (lines++ < 8)
            Log::get().note("xess-fg: tagging frame %u failed: motion=%s depth=%s constants=%s", id, fgResultName(rm),
                            fgResultName(rd), fgResultName(rc));
        return false;
    }
    return true;
}

// XeSS-FG records its own copy on this list before the producer reuses the
// texture. Restore the incoming state before handing it back to the producer.
xefg_swapchain_result_t XessFgBackend::TagTexture(ID3D12GraphicsCommandList* list, uint32_t id, uint32_t width,
                                                 uint32_t height, FgResource source, xefg_swapchain_resource_type_t type) {
    D3D12_RESOURCE_BARRIER barrier{};
    barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    barrier.Transition.pResource = source.resource;
    barrier.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
    barrier.Transition.StateBefore = source.state;
    barrier.Transition.StateAfter = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
    const bool transition = barrier.Transition.StateBefore != barrier.Transition.StateAfter;
    if (transition) list->ResourceBarrier(1, &barrier);
    xefg_swapchain_d3d12_resource_data_t data{};
    data.type = type;
    data.validity = XEFG_SWAPCHAIN_RV_ONLY_NOW;
    data.resourceBase = {0, 0};
    data.resourceSize = {width, height};
    data.pResource = source.resource;
    data.incomingState = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
    const xefg_swapchain_result_t r = fg.tagResource(fgContext, list, id, &data);
    if (transition) {
        std::swap(barrier.Transition.StateBefore, barrier.Transition.StateAfter);
        list->ResourceBarrier(1, &barrier);
    }
    return r;
}

FgPresentationTags XessFgBackend::TagPresentation(const FgPresentationInputs& frame) {
    FgPresentationTags tags;
    if (!hudlessMode) return tags;
    if (frame.uiTexture.resource) {
        const auto r = TagTexture(frame.list, frame.frameId, frame.width, frame.height, frame.uiTexture, XEFG_SWAPCHAIN_RES_UI);
        tags.uiAccepted = r >= 0;
        static unsigned lines = 0;
        if (!tags.uiAccepted && lines++ < 8)
            Log::get().note("xess-fg: frame %u: tagging the UI texture failed: %s", frame.frameId, fgResultName(r));
    }
    const FgResource hudless = frame.hudless.resource ? frame.hudless : frame.color;
    if (hudless.resource) {
        const auto r = TagTexture(frame.list, frame.frameId, frame.width, frame.height, hudless, XEFG_SWAPCHAIN_RES_HUDLESS_COLOR);
        tags.hudlessAccepted = r >= 0;
        static unsigned lines = 0;
        if (!tags.hudlessAccepted && lines++ < 8)
            Log::get().note("xess-fg: frame %u: tagging the hud-less colour failed: %s", frame.frameId, fgResultName(r));
    }
    return tags;
}

void XessFgBackend::SetEnabled(bool enabled, uint32_t id, const char* reason) {
    const auto r = fg.setEnabled(fgContext, enabled ? 1u : 0u);
    Log::get().note("xess-fg: frame generation %s at frame %u: %s (%s)", enabled ? "enabled" : "disabled", id,
                    reason, r < 0 ? fgResultName(r) : "ok");
}

bool XessFgBackend::SetGeneratedFrames(uint32_t frames) {
    const auto r = fg.setFrames(fgContext, frames);
    Log::get().note("xess-fg: generated frames per rendered frame = %u (%s)", frames, r < 0 ? fgResultName(r) : "ok");
    return r >= 0;
}

void XessFgBackend::BeginPresent(uint32_t id, bool hasFrame) {
    Marker(id, XELL_PRESENT_START);
    if (hasFrame) fg.setPresentId(fgContext, id);
}

FgPresentStatus XessFgBackend::EndPresent(uint32_t id, bool hasFrame) {
    Marker(id, XELL_PRESENT_END);
    if (!hasFrame) return {};
    xefg_swapchain_present_status_t status{};
    openxr::NativeCpuTraceSpan span(EdvrCpuFgPresentStatus, flatCpuTraceOn());
    const auto r = fg.lastStatus(fgContext, &status);
    span.finishVoid(static_cast<int64_t>(r));
    LARGE_INTEGER at;
    QueryPerformanceCounter(&at);
    if (r >= 0 && status.frameGenResult < 0 && statusFailures++ < 16)
        Log::get().note("xess-fg: frame %u: interpolation result %s (%d)", id, fgResultName(status.frameGenResult),
                        int(status.frameGenResult));
    return {r >= 0, r >= 0 ? status.framesPresented : 0u, at.QuadPart};
}

#endif  // EDVR_HAVE_XESS

}  // namespace

bool xessFgBridged() { return fgHostBridged(); }
bool xessFgExclusiveFullscreen() { return fgHostExclusiveFullscreen(); }
uint32_t xessFgMaxGeneratedFrames() { return g_maxFrames.load(std::memory_order_relaxed); }
const char* xessFgProblem() { return g_problemState.load(std::memory_order_acquire) == 2 ? g_problem : nullptr; }
bool xessFgBridgeThisSession() { return fgHostBridgedThisSession(); }
uint32_t xessFgActiveGeneratedFrames() { return fgHostActiveGeneratedFrames(); }
bool xessFgPresentStats(uint64_t* presented, uint64_t* qpc, const char** source) {
    return fgHostPresentStats(presented, qpc, source);
}
const char* xessFgPresentUnavailableWhy() { return fgHostPresentUnavailableWhy(); }
void xessFgNoteProblem(const char* why) { noteProblem(why); }

#if EDVR_HAVE_XESS

std::unique_ptr<IFgBackend> makeXessFgBackend() { return std::make_unique<XessFgBackend>(); }

// The panel's frame cap before any bridge exists: XeSS-FG makes more than one generated frame only on Intel GPUs, so
// any other vendor's maximum is 1 without asking XeSS-FG. An Intel GPU's stays unknown (0) until a bridge asks it.
void xessFgNoteVendor(IUnknown* device) {
    if (!device || g_maxFrames.load(std::memory_order_relaxed)) return;
    ComPtr<IDXGIDevice> dxgi;
    ComPtr<IDXGIAdapter> adapter;
    DXGI_ADAPTER_DESC desc{};
    if (FAILED(device->QueryInterface(IID_PPV_ARGS(dxgi.GetAddressOf()))) || FAILED(dxgi->GetAdapter(adapter.GetAddressOf())) ||
        FAILED(adapter->GetDesc(&desc)))
        return;
    if (desc.VendorId != 0x8086) {
        uint32_t unknown = 0;
        g_maxFrames.compare_exchange_strong(unknown, 1u, std::memory_order_relaxed);
    }
}

void xessFgDebugViewUnbridged() {
    if (fgD3d11HasFeeder()) return;
    debugViewStep(nullptr, false);
}

const char* xessFgDebugViewUnavailable() {
    if (!fgHostBridged())
        return fgdebug::blockedShort(fgHostBridgedThisSession() ? fgdebug::Blocked::Released : fgdebug::Blocked::NoBridge);
    // The live bridge's own answer (debugViewStep), not g_problemState: that keeps the session's first problem, which can be an
    // earlier bridge attempt that failed before this one started.
    const int last = g_debugBlocked.load(std::memory_order_relaxed);
    if (last == static_cast<int>(fgdebug::Blocked::Stopped) || last == static_cast<int>(fgdebug::Blocked::NoExport))
        return fgdebug::blockedShort(static_cast<fgdebug::Blocked>(last));
    if (!g_debugExport.load(std::memory_order_relaxed)) return fgdebug::blockedShort(fgdebug::Blocked::NoExport);
    return nullptr;
}

#else

std::unique_ptr<IFgBackend> makeXessFgBackend() { return {}; }
void xessFgNoteVendor(IUnknown*) {}

void xessFgDebugViewUnbridged() {
    const DebugViewSetting& s = debugViewSetting();
    const fgdebug::Step st = fgdebug::step(g_debugTracker, s.view, s.known, 0, fgdebug::Blocked::NoSdk);
    debugViewLog(st, s, nullptr);
}
const char* xessFgDebugViewUnavailable() { return fgdebug::blockedShort(fgdebug::Blocked::NoSdk); }

#endif  // EDVR_HAVE_XESS

}  // namespace edvr
