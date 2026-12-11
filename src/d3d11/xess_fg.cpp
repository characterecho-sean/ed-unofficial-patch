#include "xess_fg.h"

#include <windows.h>
#include <d3d11.h>
#include <dxgi1_2.h>
#include <atomic>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <cwchar>
#include <utility>

#include "../common/config.h"
#include "../common/log.h"
#include "../common/runtime_profile.h"
#include "flat_compute_readback.h"   // FlatComputeInternalScope: bridge D3D11 copies and clears step past vscreen's hooks
#include "flat_cpu_trace.h"   // the flat profile's XeSS-FG and XeLL spans (0x201-0x207)
#include "xess_fg_presented.h"
#include "xess_fg_debug_view.h"   // advanced.xess_fg_debug_view: the XeSS-FG debug view's pure logic
#include "xess_fg_hud_motion.h"   // HOLD or FOLLOW the cockpit HUD in the HUD-less picture

#ifndef EDVR_HAVE_XESS
#define EDVR_HAVE_XESS 0
#endif

#if EDVR_HAVE_XESS
#include <algorithm>
#include <array>
#include <cmath>
#include <d3d11_4.h>
#include <d3d12.h>
#include <dxgi1_6.h>
#include <wrl/client.h>
#include <xess_fg/xefg_swapchain_d3d12.h>
#include <xess_fg/xefg_swapchain_debug.h>
#include <xell/xell_d3d12.h>
#include "load_proc.h"
#include "xess_engine.h"
using Microsoft::WRL::ComPtr;
#endif

namespace edvr {
namespace {

std::atomic<bool> g_bridged{false};
std::atomic<uint32_t> g_maxFrames{0};
std::atomic<bool> g_exclusiveFullscreen{false};   // the presenting swap chain's, for the settings panel
std::atomic<bool> g_everBridged{false};            // a bridge was ready at some point this session
std::atomic<uint32_t> g_activeFrames{0};           // generated frames per rendered frame, right now (0: off or stopped)

// The presented-frame count (xess_fg_presented.h), published by the render thread after each Present and read by any thread under a sequence number:
// an odd sequence is a write in progress.
std::atomic<uint32_t> g_presentSeq{0};
std::atomic<int> g_presentState{0};   // 0 not sampled yet, 1 counting, 2 unavailable
std::atomic<uint64_t> g_presentTotal{0};
std::atomic<int64_t> g_presentQpc{0};
std::atomic<int> g_presentSource{0};
std::atomic<const char*> g_presentWhy{nullptr};

// The first reason frame generation did not start or stopped, for the panel. Written once, then published.
std::atomic<int> g_problemState{0};   // 0 none, 1 being written, 2 readable
char g_problem[240] = "";

void noteProblem(const char* text) {
    int expected = 0;
    if (!g_problemState.compare_exchange_strong(expected, 1, std::memory_order_acq_rel)) return;
    std::snprintf(g_problem, sizeof(g_problem), "%s", text ? text : "unknown");
    g_problemState.store(2, std::memory_order_release);
}

bool wantedByConfig() { return Config::get().getBool("fix.xess_frame_generation", false); }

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

constexpr unsigned kRing = 3;
constexpr UINT kProxyBuffers = 3;
constexpr UINT kPlainBuffers = 2;
constexpr DWORD kGpuWaitMs = 5000;
constexpr DWORD kKeyWaitMs = 100;
constexpr unsigned kMaxDroppedRun = 30;   // consecutive frames not presented before the bridge gives up (xessFgPresent)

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

struct CommandSlot {
    ComPtr<ID3D12CommandAllocator> allocator;
    ComPtr<ID3D12GraphicsCommandList> list;
    uint64_t doneValue = 0;   // the out fence's value once this slot's last submission finished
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
    uint64_t inValue = 0, outValue = 0;
    uint64_t lastOut = 0;            // the out value of the last copy that reads the shared texture
    HANDLE outEvent = nullptr;
    HMODULE fgModule = nullptr, llModule = nullptr, dxgiModule = nullptr;
    FgApi fg;
    LlApi ll;
    xefg_swapchain_handle_t fgContext = nullptr;
    xell_context_handle_t llContext = nullptr;
    uint32_t initFlags = 0;
    ComPtr<IDXGIFactory2> factory;
    ComPtr<IDXGISwapChain4> proxy;
    // After a fault: a plain D3D11 flip swap chain on the real window, which Elite's frame is copied into instead.
    ComPtr<IDXGISwapChain1> plain;
    bool fellBack = false;
    bool tearing = false;
    bool presenterFullscreen = false;
    HWND hidden = nullptr, real = nullptr;
    bool keepHiddenWindow = false;   // the old swap chain may still live on it (xessFgRelease)
    IDXGISwapChain* hiddenSwap = nullptr;   // Elite's; not owned
    // Elite's back buffer, copied each Present into this texture both APIs see.
    ComPtr<ID3D11Texture2D> shared11;
    ComPtr<IDXGIKeyedMutex> sharedKey;
    ComPtr<ID3D12Resource> shared12;
    // The HUD-less picture: the game's output copy without the HUD layer and before the menus (xessFgNoteHudless).
    bool hudlessMode = false;        // the proxy was made for BACKBUFFER_HUDLESS and UI composition is on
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
    bool hudOnFoot = false;                       // the journal's on-foot state, as xessFgHudFollows last read it
    uint32_t onFootFrameId = 0;                   // the frame the on-foot counters last counted a frame for
    uint64_t onFootFrames = 0, onFootDraws = 0, onFootReplayed = 0, onFootSizeMismatch = 0, onFootNoRtv = 0, onFootNoBlend = 0;
    bool onFootPairNoted = false;
    ComPtr<ID3D11Texture2D> ui11;                 // the shared copy
    ComPtr<IDXGIKeyedMutex> uiKey;
    ComPtr<ID3D12Resource> ui12;
    uint32_t uiId = 0;                            // the frame id uiScratch was last written from the layer for
    uint64_t uiFromLayer = 0, uiCleared = 0, uiFailed = 0, uiTagFailed = 0;
    // The cockpit HUD's HOLD or FOLLOW (xessFgHudFollows, xess_fg_hud_motion.h).
    uint32_t rowsFrameId = 0;        // the frame rows was noted for
    hudmotion::Meter hudMeter;
    hudmotion::Tracker hudTracker;
    uint32_t hudDecidedId = 0;
    bool hudDecidedFollow = false;
    UINT width = 0, height = 0;
    DXGI_FORMAT format = DXGI_FORMAT_UNKNOWN;   // the proxy's (an sRGB request mapped to its UNORM twin)
    std::array<CommandSlot, kRing> ring;
    unsigned nextSlot = 0;
    // XeLL frame ids and XeSS-FG present ids are the same counter.
    uint32_t frameId = 1;
    uint32_t startedId = 0;          // the id xellSleep last ran for
    uint32_t pendingId = 0;          // tagged on XeSS-SR's list, which is not submitted yet (commitInputs)
    uint32_t taggedId = 0;           // the id motion and depth were last tagged for, on a list that was submitted
    uint32_t tagFailedId = 0;        // the id whose tagging was refused, or whose list never ran
    unsigned taggedRun = 0;          // consecutive presents that had inputs
    unsigned droppedRun = 0;         // consecutive frames not presented (copyIn or Elite's back buffer failed)
    bool queueStuck = false;         // a wait on the D3D12 queue timed out: its work may still be running
    UINT hiddenFlags = 0;            // Elite's swap chain flags, logged at bridge ready
    // The bridge's state is not locked: every call on Elite's swap chain must come from the thread that presents.
    // The first call from another thread is logged (threadCheck).
    DWORD presentThread = 0;
    bool threadNoted = false;
    int enabledState = -1;           // what xefgSwapChainSetEnabled was last told; -1 unknown
    uint32_t framesState = 0;        // what xefgSwapChainSetNumInterpolatedFrames was last told
    uint64_t debugContext = 0;       // advanced.xess_fg_debug_view: this XeSS-FG context's serial (g_debugContextSerial); 0 before it is made
    // The camera the resolver noted for this frame.
    float rows[4][4] = {};
    bool haveRows = false;
    float frameMs = 0.f;
    uint64_t presents = 0, statusFailures = 0, skipped = 0;
    bool flagsNoted = false, deviceNoted = false;
    bool failed = false;   // a fault: frame generation stops and the plain swap chain takes the window
    fgpresented::Tally tally;   // the frames that reached the screen, from XeSS-FG's present status or DXGI's frame statistics
    // The shared textures, all released together: makeShared, syncProxy, fallBack and the destructor.
    void releaseShared() {
        shared12.Reset(); sharedKey.Reset(); shared11.Reset();
        hudless12.Reset(); hudlessKey.Reset(); hudless11.Reset();
        ui12.Reset(); uiKey.Reset(); ui11.Reset(); uiScratchRtv.Reset(); uiScratchUav.Reset(); uiScratch.Reset();
    }
    ~Bridge() {
        // Order matters: the proxy before XeSS-FG's context, XeSS-FG before XeLL (the guide's shutdown order).
        proxy.Reset();
        if (fgContext && fg.destroy) fg.destroy(fgContext);
        if (llContext && ll.destroy) ll.destroy(llContext);
        plain.Reset();
        for (CommandSlot& slot : ring) { slot.list.Reset(); slot.allocator.Reset(); }
        releaseShared();
        factory.Reset();
        in11.Reset(); out11.Reset(); in12.Reset(); out12.Reset();
        queue.Reset(); d12.Reset(); ctx4.Reset(); context.Reset(); d11.Reset();
        if (outEvent) CloseHandle(outEvent);
        if (hidden && !keepHiddenWindow) DestroyWindow(hidden);
        // The modules stay loaded: a late callback from either library must still find its code.
    }
};

// A raw owner, as xess_engine.cpp's State: no static destructor runs D3D12 teardown under the loader lock at exit.
Bridge* g_bridge = nullptr;
// advanced.xess_fg_debug_view: a serial for each XeSS-FG context made, never reused, so a context made again (even at the old
// address) is told the view again. And whether the loaded library exports the debug call, for the panel (xessFgDebugViewUnavailable).
uint64_t g_debugContextSerial = 0;
std::atomic<bool> g_debugExport{false};
// The refusal the last bridged Present computed (fgdebug::Blocked), for the panel; -1 before one ran.
std::atomic<int> g_debugBlocked{-1};
IDXGISwapChain* presenter(const Bridge& b) {
    if (b.plain) return b.plain.Get();
    if (b.proxy && !b.fellBack) return b.proxy.Get();
    return nullptr;
}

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

// advanced.xess_fg_debug_view: one Present's debug view. `b` is the bridge, or null when there is none
// (xessFgDebugViewUnbridged). Calls XeSS-FG only when xess_fg_debug_view.h's step says so, and writes at most its one line.
void debugViewStep(Bridge* b) {
    const DebugViewSetting& s = debugViewSetting();
    uint64_t context = 0;
    fgdebug::Blocked blocked = fgdebug::Blocked::None;
    if (!b)
        blocked = g_everBridged.load(std::memory_order_relaxed) ? fgdebug::Blocked::Released : fgdebug::Blocked::NoBridge;
    else if (!b->fgContext || b->failed || b->fellBack)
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

// A fault while the bridge runs: logged once, and the next step falls back to the plain swap chain (fallBack).
void fault(Bridge& b, const char* format, ...) {
    if (b.failed) return;
    b.failed = true;
    char text[240];
    va_list args;
    va_start(args, format);
    std::vsnprintf(text, sizeof(text), format, args);
    va_end(args);
    Log::get().note("xess-fg: %s; frame generation stops for this session, and Elite's frame goes to the window "
                    "through a plain D3D11 swap chain", text);
    char problem[240];
    std::snprintf(problem, sizeof(problem), "stopped: %s", text);
    noteProblem(problem);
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
bool loadLibraries(Bridge& b, char* why, size_t whySize) {
    if (!b.fgModule) b.fgModule = loadBeside(L"libxess_fg.dll", why, whySize);
    if (!b.fgModule) return false;
    if (!b.llModule) b.llModule = loadBeside(L"libxell.dll", why, whySize);
    if (!b.llModule) return false;
    FgApi& f = b.fg;
    if (!loadProc(b.fgModule, "xefgSwapChainGetVersion", f.getVersion) ||
        !loadProc(b.fgModule, "xefgSwapChainD3D12CreateContext", f.createContext) ||
        !loadProc(b.fgModule, "xefgSwapChainD3D12BuildPipelines", f.buildPipelines) ||
        !loadProc(b.fgModule, "xefgSwapChainD3D12GetProperties", f.getProperties) ||
        !loadProc(b.fgModule, "xefgSwapChainD3D12InitFromSwapChainDesc", f.initFromDesc) ||
        !loadProc(b.fgModule, "xefgSwapChainD3D12GetSwapChainPtr", f.getSwapChainPtr) ||
        !loadProc(b.fgModule, "xefgSwapChainD3D12GetInitializationParameters", f.getInitParams) ||
        !loadProc(b.fgModule, "xefgSwapChainD3D12TagFrameResource", f.tagResource) ||
        !loadProc(b.fgModule, "xefgSwapChainTagFrameConstants", f.tagConstants) ||
        !loadProc(b.fgModule, "xefgSwapChainSetEnabled", f.setEnabled) ||
        !loadProc(b.fgModule, "xefgSwapChainSetPresentId", f.setPresentId) ||
        !loadProc(b.fgModule, "xefgSwapChainGetLastPresentStatus", f.lastStatus) ||
        !loadProc(b.fgModule, "xefgSwapChainSetLoggingCallback", f.setLogging) ||
        !loadProc(b.fgModule, "xefgSwapChainDestroy", f.destroy) ||
        !loadProc(b.fgModule, "xefgSwapChainSetLatencyReduction", f.setLatency) ||
        !loadProc(b.fgModule, "xefgSwapChainSetNumInterpolatedFrames", f.setFrames)) {
        std::snprintf(why, whySize, "libxess_fg.dll lacks a required export");
        return false;
    }
    // advanced.xess_fg_debug_view: optional. A library without it runs as before, and the debug view says it is unavailable.
    loadProc(b.fgModule, "xefgSwapChainEnableDebugFeature", f.enableDebug);
    loadProc(b.fgModule, "xefgSwapChainSetUiCompositionState", f.setUiComposition);
    g_debugExport.store(f.enableDebug != nullptr, std::memory_order_relaxed);
    if (!f.enableDebug)
        Log::get().note("xess-fg: libxess_fg.dll does not export xefgSwapChainEnableDebugFeature; the debug view "
                        "(advanced.xess_fg_debug_view) is unavailable");
    LlApi& l = b.ll;
    if (!loadProc(b.llModule, "xellD3D12CreateContext", l.createContext) ||
        !loadProc(b.llModule, "xellDestroyContext", l.destroy) ||
        !loadProc(b.llModule, "xellSetSleepMode", l.setSleepMode) ||
        !loadProc(b.llModule, "xellSleep", l.sleep) ||
        !loadProc(b.llModule, "xellAddMarkerData", l.marker) ||
        !loadProc(b.llModule, "xellGetVersion", l.getVersion) ||
        !loadProc(b.llModule, "xellSetLoggingCallback", l.setLogging)) {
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
    if (!xessBridgeOpen(b.d11.Get(), &shared, &reason)) {
        std::snprintf(why, whySize, "XeSS D3D12 bridge unavailable: %s", reason ? reason : "unknown");
        return false;
    }
    b.d12.Attach(shared.d12);
    b.queue.Attach(shared.queue);
    if (!xessBridgeMakeFence(b.d11.Get(), b.d12.Get(), b.in12.GetAddressOf(), b.in11.GetAddressOf(), &reason) ||
        !xessBridgeMakeFence(b.d11.Get(), b.d12.Get(), b.out12.GetAddressOf(), b.out11.GetAddressOf(), &reason)) {
        std::snprintf(why, whySize, "bridge fence: %s", reason ? reason : "unknown");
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
    const uint64_t value = ++b.outValue;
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
    Log::get().note("xess-fg: queue drain failed: %s", why);
    return false;
}

// The queue did not drain: the copy lists, their allocators and the shared texture may still be in use on the GPU, so
// they are moved out of the bridge and never released (a few MB, once per session at most). The bridge's own resets
// and destructor then find nothing of them to free.
void keepQueueResources(Bridge& b) {
    struct Kept {
        std::array<CommandSlot, kRing> ring;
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
    Log::get().note("xess-fg: the D3D12 queue did not finish; the bridge's copy lists and shared texture are kept, "
                    "not released, in case the GPU still uses them");
}

uint32_t clampFrames(uint32_t wanted) {
    const uint32_t max = g_maxFrames.load(std::memory_order_relaxed);
    if (wanted < 1) wanted = 1;
    if (max && wanted > max) wanted = max;
    return wanted;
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

// Elite's flags for a flip-model swap chain: DO_NOT_SEQUENCE is the blt model's alone (a flip-model Present with it
// returns DXGI_ERROR_INVALID_CALL), so it is dropped; tearing is allowed for an unsynchronised windowed present.
UINT presentFlagsFor(Bridge& b, UINT syncInterval, UINT flags) {
    if (flags & DXGI_PRESENT_DO_NOT_SEQUENCE) {
        flags &= ~static_cast<UINT>(DXGI_PRESENT_DO_NOT_SEQUENCE);
        if (!b.flagsNoted) {
            b.flagsNoted = true;
            Log::get().note("xess-fg: Elite's Present asked for DXGI_PRESENT_DO_NOT_SEQUENCE, which a flip-model swap "
                            "chain refuses; dropped");
        }
    }
    if (syncInterval == 0 && b.tearing && !b.presenterFullscreen) flags |= DXGI_PRESENT_ALLOW_TEARING;
    return flags;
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

bool makeShared(Bridge& b, char* why, size_t whySize) {
    b.releaseShared();
    b.hudlessId = 0;
    b.uiId = 0;
    const char* reason = nullptr;
    if (!xessBridgeShareTexture(b.d11.Get(), b.d12.Get(), b.width, b.height, static_cast<unsigned>(b.format),
                                b.shared11.GetAddressOf(), b.sharedKey.GetAddressOf(), b.shared12.GetAddressOf(), &reason)) {
        std::snprintf(why, whySize, "shared back buffer: %s", reason ? reason : "unknown");
        return false;
    }
    if (!b.hudlessMode) return true;   // nothing tags a HUD-less picture or a UI texture
    // The HUD-less picture is not fatal: without it, every frame is tagged from the back buffer (submitToProxy).
    reason = nullptr;
    if (!xessBridgeShareTexture(b.d11.Get(), b.d12.Get(), b.width, b.height, static_cast<unsigned>(b.format),
                                b.hudless11.GetAddressOf(), b.hudlessKey.GetAddressOf(), b.hudless12.GetAddressOf(), &reason)) {
        b.hudless12.Reset(); b.hudlessKey.Reset(); b.hudless11.Reset();   // a half-made share is not used
        Log::get().note("xess-fg: hud-less picture not made: %s; the frames are tagged from the back buffer", reason ? reason : "unknown");
    }
    {
        D3D11_TEXTURE2D_DESC desc{};
        desc.Width = b.width;
        desc.Height = b.height;
        desc.MipLevels = desc.ArraySize = 1;
        desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        desc.SampleDesc.Count = 1;
        desc.BindFlags = D3D11_BIND_UNORDERED_ACCESS | D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET;
        reason = nullptr;
        if (FAILED(b.d11->CreateTexture2D(&desc, nullptr, b.uiScratch.GetAddressOf())) ||
            FAILED(b.d11->CreateUnorderedAccessView(b.uiScratch.Get(), nullptr, b.uiScratchUav.GetAddressOf())) ||
            FAILED(b.d11->CreateRenderTargetView(b.uiScratch.Get(), nullptr, b.uiScratchRtv.GetAddressOf())) ||
            !xessBridgeShareTexture(b.d11.Get(), b.d12.Get(), b.width, b.height, static_cast<unsigned>(DXGI_FORMAT_R8G8B8A8_UNORM),
                                    b.ui11.GetAddressOf(), b.uiKey.GetAddressOf(), b.ui12.GetAddressOf(), &reason)) {
            std::snprintf(why, whySize, "UI texture: %s", reason ? reason : "the scratch texture was refused");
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
    if (b.failed || !b.proxy) return;
    const DXGI_FORMAT format = proxyFormatFor(sourceFormat);
    if (format == DXGI_FORMAT_UNKNOWN) {
        fault(b, "Elite's back buffer is now format %u, which XeSS-FG does not present (RGBA8, BGRA8, RGB10A2)", sourceFormat);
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
    const HRESULT hr = b.proxy->ResizeBuffers(0, width, height, format, b.tearing ? DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING : 0);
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
    b.enabledState = -1;   // re-assert after the size change; XeSS-FG resets its history across it
    Log::get().note("xess-fg: resized to %ux%u format=%u", width, height, unsigned(format));
}

// The plain swap chain follows Elite's back buffer the same way.
bool syncPlain(Bridge& b, UINT width, UINT height, UINT sourceFormat, bool force = false) {
    if (!b.plain) return false;
    const DXGI_FORMAT format = plainFormatFor(sourceFormat);
    DXGI_SWAP_CHAIN_DESC1 desc{};
    if (FAILED(b.plain->GetDesc1(&desc)) || format == DXGI_FORMAT_UNKNOWN) {
        if (force)
            Log::get().note("xess-fg: plain swap chain not resized after the fullscreen switch: its description is unreadable, or "
                            "Elite's back buffer format %u has no flip-model format", sourceFormat);
        return false;
    }
    if (!force && desc.Width == width && desc.Height == height && desc.Format == format) return true;
    const HRESULT hr = b.plain->ResizeBuffers(0, width, height, format, desc.Flags);
    static unsigned lines = 0;
    if (force || lines++ < 8)   // a fullscreen switch's resize always, since its absence is the black screen
        Log::get().note("xess-fg: plain swap chain resized to %ux%u format=%u (0x%08X)", width, height, unsigned(format), unsigned(hr));
    return SUCCEEDED(hr);
}

// The presenting swap chain follows Elite's back buffer. `force` resizes it at an unchanged size too, as each switch
// between exclusive fullscreen and windowed needs: a flip-model swap chain's next Present fails with
// DXGI_ERROR_INVALID_CALL until ResizeBuffers follows the switch (IDXGISwapChain::ResizeBuffers, remarks).
void syncPresenter(Bridge& b, bool force) {
    ComPtr<ID3D11Texture2D> back;
    D3D11_TEXTURE2D_DESC source{};
    if (!sourceBuffer(b.hiddenSwap, back, &source)) {
        if (force) Log::get().note("xess-fg: not resized after the fullscreen switch: Elite's back buffer is unreadable");
        return;
    }
    back.Reset();
    if (b.fellBack) syncPlain(b, source.Width, source.Height, source.Format, force);
    else syncProxy(b, source.Width, source.Height, source.Format, force);
}

// The first 8 failed Presents, of either swap chain.
void notePresentFailure(const Bridge& b, const char* which, HRESULT hr) {
    static unsigned lines = 0;
    if (SUCCEEDED(hr) || lines >= 8) return;
    ++lines;
    Log::get().note("xess-fg: %s Present failed 0x%08X (exclusive fullscreen %s)", which, unsigned(hr),
                    b.presenterFullscreen ? "on" : "off");
}

// After a fault: frame generation, XeLL and the proxy go; a plain D3D11 flip swap chain on the real window takes
// Elite's frame from here. Runs once.
void fallBack(Bridge& b) {
    if (b.fellBack) return;
    b.fellBack = true;
    g_activeFrames.store(0, std::memory_order_relaxed);
    b.tally.onSwapChainChanged();   // the presented count carries on from the plain swap chain's frame statistics
    xessSetInputTagger(nullptr, nullptr);
    if (b.proxy && b.presenterFullscreen) b.proxy->SetFullscreenState(FALSE, nullptr);
    b.presenterFullscreen = false;
    g_exclusiveFullscreen.store(false, std::memory_order_relaxed);
    // A queue that already missed one 5 s wait is not waited on again; what it may still use is kept, not released.
    if (!drainQueue(b)) keepQueueResources(b);
    for (CommandSlot& slot : b.ring) { slot.list.Reset(); slot.allocator.Reset(); slot.doneValue = 0; }
    b.releaseShared();
    b.proxy.Reset();
    if (b.fgContext) { b.fg.destroy(b.fgContext); b.fgContext = nullptr; }
    if (b.llContext) { b.ll.destroy(b.llContext); b.llContext = nullptr; }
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
    desc.Flags = b.tearing ? DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING : 0;
    // The bridge's own factory, not the game's: device_hook.cpp's creation hook forwards it untouched.
    const HRESULT hr = b.factory && desc.Format != DXGI_FORMAT_UNKNOWN
        ? b.factory->CreateSwapChainForHwnd(b.d11.Get(), b.real, &desc, nullptr, nullptr, b.plain.GetAddressOf())
        : E_FAIL;
    if (FAILED(hr)) b.plain.Reset();
    Log::get().note("xess-fg: plain D3D11 swap chain on window %p %ux%u format=%u: 0x%08X%s", static_cast<void*>(b.real),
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
    return b.plain->Present(syncInterval, presentFlagsFor(b, syncInterval, flags));
}

// The presented-frame count after a Present, published for the readers (xessFgPresentStats). Logs the source once, and again if it changes.
void publishPresented(Bridge& b) {
    uint64_t total = 0;
    int64_t qpc = 0;
    fgpresented::Source source = fgpresented::Source::None;
    const bool have = b.tally.get(&total, &qpc, &source);
    const uint32_t seq = g_presentSeq.load(std::memory_order_relaxed);
    g_presentSeq.store(seq + 1, std::memory_order_relaxed);
    std::atomic_thread_fence(std::memory_order_release);
    g_presentState.store(have ? 1 : b.tally.unavailable() ? 2 : 0, std::memory_order_relaxed);
    g_presentTotal.store(have ? total : 0, std::memory_order_relaxed);
    g_presentQpc.store(have ? qpc : 0, std::memory_order_relaxed);
    g_presentSource.store(static_cast<int>(source), std::memory_order_relaxed);
    g_presentWhy.store(b.tally.unavailable() ? b.tally.unavailableWhy() : nullptr, std::memory_order_relaxed);
    g_presentSeq.store(seq + 2, std::memory_order_release);
    char note[200];
    if (b.tally.takeNote(note, static_cast<int>(sizeof(note)))) Log::get().note("%s", note);
    if (b.tally.takeDropNote(note, static_cast<int>(sizeof(note)))) Log::get().note("%s", note);
}

// IDXGISwapChain::GetFrameStatistics on the swap chain that shows the frames, for the tally.
void sampleFrameStatistics(Bridge& b) {
    LARGE_INTEGER now;
    QueryPerformanceCounter(&now);
    IDXGISwapChain* shown = presenter(b);
    DXGI_FRAME_STATISTICS stats{};
    const HRESULT hr = shown ? shown->GetFrameStatistics(&stats) : DXGI_ERROR_INVALID_CALL;
    b.tally.onStats(SUCCEEDED(hr), hr == DXGI_ERROR_FRAME_STATISTICS_DISJOINT, stats.PresentCount, stats.SyncQPCTime.QuadPart, now.QuadPart);
}

// The plain swap chain's Present, counted: after a fall back every Present puts one frame on the screen, and DXGI's own count says so.
HRESULT plainPresentCounted(Bridge& b, IDXGISwapChain* hidden, UINT syncInterval, UINT flags) {
    HRESULT hr = S_OK;
    {
        openxr::NativeCpuTraceSpan span(EdvrCpuFgPlainPresent, flatCpuTraceOn());
        hr = span.finish(plainPresent(b, hidden, syncInterval, flags));
    }
    notePresentFailure(b, "the plain swap chain's", hr);
    if (SUCCEEDED(hr) && b.plain) {
        sampleFrameStatistics(b);
        publishPresented(b);
    }
    return hr;
}

// A call on Elite's swap chain from a thread other than the one that presents: logged once, since the bridge's state
// assumes one thread.
void threadCheck(Bridge& b, const char* call) {
    const DWORD thread = GetCurrentThreadId();
    if (!b.presentThread || thread == b.presentThread || b.threadNoted) return;
    b.threadNoted = true;
    Log::get().note("xess-fg: %s came from thread %lu, but Present runs on thread %lu; the bridge's state is not locked",
                    call, static_cast<unsigned long>(thread), static_cast<unsigned long>(b.presentThread));
}

// DXGI's own Alt+Enter handling can change the presenting swap chain's exclusive fullscreen without a call through
// xessFgSetFullscreenState (the proxy's factory is the bridge's, not Elite's, so Elite's window association does not
// cover it). Read back each Present, so presenterFullscreen never goes stale.
void refreshFullscreen(Bridge& b) {
    IDXGISwapChain* shown = presenter(b);
    BOOL fullscreen = FALSE;
    if (!shown || FAILED(shown->GetFullscreenState(&fullscreen, nullptr)) || (fullscreen != FALSE) == b.presenterFullscreen) return;
    b.presenterFullscreen = fullscreen != FALSE;
    g_exclusiveFullscreen.store(b.presenterFullscreen, std::memory_order_relaxed);
    b.enabledState = -1;
    Log::get().note("xess-fg: exclusive fullscreen is now %s without a call from Elite (DXGI's Alt+Enter?)",
                    fullscreen ? "on" : "off");
    syncPresenter(b, true);
}

void llMarker(Bridge& b, uint32_t id, xell_latency_marker_type_t marker) {
    if (!b.llContext) return;
    openxr::NativeCpuTraceSpan span(EdvrCpuXellMarker, flatCpuTraceOn());
    b.ll.marker(b.llContext, id, marker);
    span.finishVoid(static_cast<int64_t>(marker));
}

// XeLL wants, per frame id: sleep, then the simulation, render submit and present markers in order. Elite's
// simulation and render submission interleave on one thread, so the whole CPU frame is reported as both.
void startFrame(Bridge& b) {
    if (!b.llContext || b.startedId == b.frameId) return;
    b.startedId = b.frameId;
    {
        openxr::NativeCpuTraceSpan span(EdvrCpuXellSleep, flatCpuTraceOn());
        span.finish(b.ll.sleep(b.llContext, b.frameId));
    }
    llMarker(b, b.frameId, XELL_SIMULATION_START);
    llMarker(b, b.frameId, XELL_SIMULATION_END);
    llMarker(b, b.frameId, XELL_RENDERSUBMIT_START);
}

// The camera, split into the view and projection XeSS-FG asks for (row-vector, as DirectXMath stores them).
// The resolver's rows are clip = [p,1] * M with a symmetric reversed infinite projection: columns 0 and 1 are
// the right and up axes scaled by the projection's x and y scales, column 3 is the forward axis (w = view z),
// and column 2 is the near plane alone. So M = V * P with V = [right | up | forward] and P that diagonal.
void cameraMatrices(const Bridge& b, float view[16], float projection[16]) {
    std::memset(view, 0, 16 * sizeof(float));
    std::memset(projection, 0, 16 * sizeof(float));
    const float (*m)[4] = b.rows;
    const float sx = std::sqrt(m[0][0] * m[0][0] + m[1][0] * m[1][0] + m[2][0] * m[2][0]);
    const float sy = std::sqrt(m[0][1] * m[0][1] + m[1][1] * m[1][1] + m[2][1] * m[2][1]);
    if (!b.haveRows || !(sx > 0.f) || !(sy > 0.f) || !std::isfinite(sx) || !std::isfinite(sy)) {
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

void tagInputs(ID3D12GraphicsCommandList* list, ID3D12Resource* motion, ID3D12Resource* depth,
               uint32_t width, uint32_t height, float jitterX, float jitterY, bool reset) {
    Bridge* b = g_bridge;
    if (!b || !b->proxy || b->failed || b->fellBack || !runtimeFlatProfile() || !list || !motion || !depth) return;
    // XeSS-SR may have been restarted on another D3D12 device (xessShutdown on a device change); XeSS-FG's context
    // belongs to the one the bridge opened, so a list from any other device is not tagged.
    ComPtr<ID3D12Device> listDevice;
    if (FAILED(list->GetDevice(IID_PPV_ARGS(listDevice.GetAddressOf()))) || listDevice.Get() != b->d12.Get()) {
        if (!b->deviceNoted) {
            b->deviceNoted = true;
            Log::get().note("xess-fg: XeSS-SR now runs on another D3D12 device; frame generation gets no inputs from it");
        }
        return;
    }
    const uint32_t id = b->frameId;
    xefg_swapchain_d3d12_resource_data_t data{};
    data.validity = XEFG_SWAPCHAIN_RV_ONLY_NOW;   // XeSS-SR's next evaluate overwrites both; XeSS-FG copies them on this list
    data.resourceBase = {0, 0};
    data.resourceSize = {width, height};
    data.incomingState = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
    data.type = XEFG_SWAPCHAIN_RES_MOTION_VECTOR;
    data.pResource = motion;
    const xefg_swapchain_result_t rm = b->fg.tagResource(b->fgContext, list, id, &data);
    data.type = XEFG_SWAPCHAIN_RES_DEPTH;
    data.pResource = depth;
    const xefg_swapchain_result_t rd = b->fg.tagResource(b->fgContext, list, id, &data);
    xefg_swapchain_frame_constant_data_t constants{};
    cameraMatrices(*b, constants.viewMatrix, constants.projectionMatrix);
    constants.jitterOffsetX = jitterX;   // render pixels, positive right/down, as XeSS-SR takes them
    constants.jitterOffsetY = jitterY;
    constants.motionVectorScaleX = 1.f;  // current -> previous, in render pixels
    constants.motionVectorScaleY = 1.f;
    constants.resetHistory = reset || !b->haveRows ? 1u : 0u;
    constants.frameRenderTime = b->frameMs;
    const xefg_swapchain_result_t rc = b->fg.tagConstants(b->fgContext, id, &constants);
    if (rm < 0 || rd < 0 || rc < 0) {
        static unsigned lines = 0;
        if (lines++ < 8)
            Log::get().note("xess-fg: tagging frame %u failed: motion=%s depth=%s constants=%s", id, fgResultName(rm),
                            fgResultName(rd), fgResultName(rc));
        b->tagFailedId = id;
        return;
    }
    b->pendingId = id;     // counts once the list is submitted (commitInputs)
    b->haveRows = false;   // a frame whose resolver noted no camera resets rather than reuse this one
}

// After the list tagInputs recorded on was closed: submitted, the frame has inputs; closed with an error, it has none.
void commitInputs(bool submitted) {
    Bridge* b = g_bridge;
    if (!b || !b->pendingId) return;
    if (submitted) {
        b->taggedId = b->pendingId;
    } else {
        b->tagFailedId = b->pendingId;
        Log::get().note("xess-fg: frame %u: XeSS-SR's command list did not close; its tags are dropped", b->pendingId);
    }
    b->pendingId = 0;
}

// Drops the bridge. `keepWindow`: the hidden window stays, because the swap chain made on it may still be alive.
void teardown(bool keepWindow) {
    xessSetInputTagger(nullptr, nullptr);
    Bridge* b = g_bridge;
    g_bridge = nullptr;
    g_bridged.store(false, std::memory_order_relaxed);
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

// Takes `key` (none: nothing to take) for a D3D11 write. AcquireSync reports WAIT_TIMEOUT and WAIT_ABANDONED as success HRESULTs:
// only S_OK means the key is held. An abandoned key is held too and is given back, as xess_engine.cpp's takeKeys does.
HRESULT takeKey(IDXGIKeyedMutex* key) {
    if (!key) return S_OK;
    const HRESULT r = key->AcquireSync(0, kKeyWaitMs);
    if (r == static_cast<HRESULT>(WAIT_ABANDONED)) key->ReleaseSync(0);
    return r;
}

// Tags `resource` as XeSS-FG's `type` for frame b.frameId on `list`, for this frame only.
xefg_swapchain_result_t tagShared(Bridge& b, ID3D12GraphicsCommandList* list, ID3D12Resource* resource,
                                  xefg_swapchain_resource_type_t type) {
    D3D12_RESOURCE_BARRIER barrier{};
    barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    barrier.Transition.pResource = resource;
    barrier.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
    barrier.Transition.StateBefore = D3D12_RESOURCE_STATE_COMMON;
    barrier.Transition.StateAfter = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
    list->ResourceBarrier(1, &barrier);
    xefg_swapchain_d3d12_resource_data_t data{};
    data.type = type;
    data.validity = XEFG_SWAPCHAIN_RV_ONLY_NOW;
    data.resourceBase = {0, 0};
    data.resourceSize = {b.width, b.height};
    data.pResource = resource;
    data.incomingState = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
    const xefg_swapchain_result_t r = b.fg.tagResource(b.fgContext, list, b.frameId, &data);
    std::swap(barrier.Transition.StateBefore, barrier.Transition.StateAfter);
    list->ResourceBarrier(1, &barrier);
    return r;
}

// This frame's UI texture into the shared copy. It is the layer's only when the layer was written for this
// frame and the HUD-less picture is this frame's too (a frame tagged from the back buffer already holds the HUD). Else it is empty:
// FOLLOW, no HUD, or no HUD-less picture. False when the key was not taken in time: the shared copy still holds an
// earlier frame's HUD, so copyIn drops the frame rather than tag that HUD as this frame's.
bool copyUi(Bridge& b) {
    if (!b.ui11 || !b.uiScratch) return true;
    const bool fromLayer = b.uiId == b.frameId && b.hudlessId == b.frameId;
    if (!fromLayer) {
        const FLOAT zero[4] = {0.f, 0.f, 0.f, 0.f};
        b.context->ClearUnorderedAccessViewFloat(b.uiScratchUav.Get(), zero);
    }
    if (takeKey(b.uiKey.Get()) != S_OK) {
        ++b.uiFailed;
        return false;
    }
    b.context->CopyResource(b.ui11.Get(), b.uiScratch.Get());
    if (b.uiKey) b.uiKey->ReleaseSync(0);
    if (fromLayer) ++b.uiFromLayer;
    else ++b.uiCleared;
    return true;
}

// Tags the UI texture for frame b.frameId on `list`.
void tagUi(Bridge& b, ID3D12GraphicsCommandList* list) {
    if (!b.ui12) return;
    const xefg_swapchain_result_t r = tagShared(b, list, b.ui12.Get(), XEFG_SWAPCHAIN_RES_UI);
    if (r < 0) {
        static unsigned lines = 0;
        ++b.uiTagFailed;
        if (lines++ < 8) Log::get().note("xess-fg: frame %u: tagging the UI texture failed: %s", b.frameId, fgResultName(r));
    }
}

// The copy of Elite's back buffer into the shared texture, on the D3D11 queue. False when this frame has no copy:
// a fault (b.failed set) or a key not taken in time (the frame is then not presented, so the window never shows a
// proxy buffer from an earlier frame).
bool copyIn(Bridge& b, ID3D11Texture2D* back, const char** skipReason) {
    if (!b.shared11) { *skipReason = "no shared texture"; return false; }
    FlatComputeInternalScope internal;
    const HRESULT key = takeKey(b.sharedKey.Get());
    if (key != S_OK) {
        *skipReason = key == static_cast<HRESULT>(WAIT_TIMEOUT) ? "keyed mutex timeout" :
                      key == static_cast<HRESULT>(WAIT_ABANDONED) ? "keyed mutex abandoned" : "keyed mutex refused";
        return false;
    }
    // The last copy's D3D12 read of the shared texture must finish before this write. A GPU wait here, not after
    // that read was submitted, so Elite's own rendering of this frame never waited on the D3D12 queue.
    HRESULT hr = b.lastOut ? b.ctx4->Wait(b.out11.Get(), b.lastOut) : S_OK;
    if (SUCCEEDED(hr) && !copyUi(b)) {   // true without the HUD-less mode's UI texture
        if (b.sharedKey) b.sharedKey->ReleaseSync(0);
        *skipReason = "UI texture keyed mutex not taken";
        return false;
    }
    if (SUCCEEDED(hr)) b.context->CopyResource(b.shared11.Get(), back);
    if (b.sharedKey) b.sharedKey->ReleaseSync(0);
    if (SUCCEEDED(hr)) hr = b.ctx4->Signal(b.in11.Get(), ++b.inValue);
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
    if (takeKey(b.hudlessKey.Get()) != S_OK) return false;
    // The last copy's D3D12 read of the shared texture must finish before this write (as in copyIn).
    HRESULT hr = b.lastOut ? b.ctx4->Wait(b.out11.Get(), b.lastOut) : S_OK;
    if (SUCCEEDED(hr)) b.context->CopyResource(b.hudless11.Get(), output);
    if (b.hudlessKey) b.hudlessKey->ReleaseSync(0);
    return SUCCEEDED(hr);
}

// Tags XeSS-FG's HUD-less colour for frame b.frameId on `list`, after the copy into the proxy. A frame with no HUD-less
// picture is tagged from the back buffer instead: XeSS-FG then finds no UI and still generates.
void tagHudless(Bridge& b, ID3D12GraphicsCommandList* list) {
    const bool fresh = b.hudlessId == b.frameId && b.hudless12;
    ID3D12Resource* source = fresh ? b.hudless12.Get() : b.shared12.Get();
    if (fresh) ++b.hudlessFromCopy;
    else ++b.hudlessFromBackBuffer;
    const xefg_swapchain_result_t r = tagShared(b, list, source, XEFG_SWAPCHAIN_RES_HUDLESS_COLOR);
    if (r < 0) {
        static unsigned lines = 0;
        ++b.hudlessTagFailed;
        if (lines++ < 8) Log::get().note("xess-fg: frame %u: tagging the hud-less colour failed: %s", b.frameId, fgResultName(r));
    }
    const uint64_t now = GetTickCount64();
    if (!b.hudlessReportMs) b.hudlessReportMs = now;
    if (now - b.hudlessReportMs >= 30000) {
        Log::get().note("xess-fg: hud-less 30s: from-output-copy=%llu back-buffer=%llu refused=%llu tag-failed=%llu",
                        static_cast<unsigned long long>(b.hudlessFromCopy), static_cast<unsigned long long>(b.hudlessFromBackBuffer),
                        static_cast<unsigned long long>(b.hudlessRefused), static_cast<unsigned long long>(b.hudlessTagFailed));
        b.hudlessFromCopy = b.hudlessFromBackBuffer = b.hudlessRefused = b.hudlessTagFailed = 0;
        {
            Log::get().note("xess-fg: ui texture 30s: from-layer=%llu empty=%llu copy-failed=%llu tag-failed=%llu",
                            static_cast<unsigned long long>(b.uiFromLayer), static_cast<unsigned long long>(b.uiCleared),
                            static_cast<unsigned long long>(b.uiFailed), static_cast<unsigned long long>(b.uiTagFailed));
            b.uiFromLayer = b.uiCleared = b.uiFailed = b.uiTagFailed = 0;
            if (b.onFootFrames || b.onFootDraws) {
                Log::get().note("xess-fg: on-foot hud 30s: frames=%llu draws=%llu replayed=%llu size-mismatch=%llu no-rtv=%llu no-blend=%llu",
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
    CommandSlot& slot = b.ring[b.nextSlot++ % kRing];
    char why[240] = "";
    if (!waitOut(b, slot.doneValue, why, sizeof(why))) {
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
    hr = b.proxy->GetBuffer(b.proxy->GetCurrentBackBufferIndex(), IID_PPV_ARGS(target.GetAddressOf()));
    if (SUCCEEDED(hr)) hr = b.queue->Wait(b.in12.Get(), b.inValue);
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
        if (b.hudlessMode) tagUi(b, slot.list.Get());   // before tagHudless, which writes the 30 s lines
        if (b.hudlessMode) tagHudless(b, slot.list.Get());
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
    const uint64_t done = ++b.outValue;
    hr = b.queue->Signal(b.out12.Get(), done);
    if (FAILED(hr)) {
        fault(b, "the copy's queue Signal failed 0x%08X", unsigned(hr));
        return;
    }
    slot.doneValue = done;
    b.lastOut = done;   // the next frame's D3D11 copy into the shared texture waits for this
}

#endif  // EDVR_HAVE_XESS

}  // namespace

bool xessFgBridged() { return g_bridged.load(std::memory_order_relaxed); }
bool xessFgExclusiveFullscreen() {
    return g_bridged.load(std::memory_order_relaxed) && g_exclusiveFullscreen.load(std::memory_order_relaxed);
}
uint32_t xessFgMaxGeneratedFrames() { return g_maxFrames.load(std::memory_order_relaxed); }
const char* xessFgProblem() { return g_problemState.load(std::memory_order_acquire) == 2 ? g_problem : nullptr; }
bool xessFgBridgeThisSession() { return g_everBridged.load(std::memory_order_relaxed); }
uint32_t xessFgActiveGeneratedFrames() { return g_activeFrames.load(std::memory_order_relaxed); }
bool xessFgPresentStats(uint64_t* presented, uint64_t* qpc, const char** source) {
    for (int attempt = 0; attempt < 4; ++attempt) {
        const uint32_t before = g_presentSeq.load(std::memory_order_acquire);
        if (before & 1u) continue;
        const int state = g_presentState.load(std::memory_order_relaxed);
        const uint64_t total = g_presentTotal.load(std::memory_order_relaxed);
        const int64_t at = g_presentQpc.load(std::memory_order_relaxed);
        const int src = g_presentSource.load(std::memory_order_relaxed);
        std::atomic_thread_fence(std::memory_order_acquire);
        if (g_presentSeq.load(std::memory_order_relaxed) != before) continue;
        if (state != 1) return false;
        if (presented) *presented = total;
        if (qpc) *qpc = static_cast<uint64_t>(at);
        if (source) *source = fgpresented::sourceName(static_cast<fgpresented::Source>(src));
        return true;
    }
    return false;
}
const char* xessFgPresentUnavailableWhy() {
    if (g_presentState.load(std::memory_order_relaxed) != 2) return "";
    const char* why = g_presentWhy.load(std::memory_order_relaxed);
    return why ? why : "";
}

#if !EDVR_HAVE_XESS

bool xessFgWanted() { return false; }
HWND xessFgBeginCreate(IUnknown*, HWND, UINT*, UINT*, UINT) {
    if (runtimeLaunchProfile() == RuntimeProfile::Flat && wantedByConfig()) {
        Log::get().note("xess-fg: not started: this build has no XeSS SDK (EDVR_HAVE_XESS=0)");
        noteProblem("this build has no XeSS SDK");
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
// advanced.xess_fg_debug_view: no SDK, so the view never acts; the log says so once per change of the key.
void xessFgDebugViewUnbridged() {
    const DebugViewSetting& s = debugViewSetting();
    const fgdebug::Step st = fgdebug::step(g_debugTracker, s.view, s.known, 0, fgdebug::Blocked::NoSdk);
    debugViewLog(st, s, nullptr);
}
const char* xessFgDebugViewUnavailable() { return fgdebug::blockedShort(fgdebug::Blocked::NoSdk); }

#else

bool xessFgWanted() {
    const Bridge* b = g_bridge;
    return b && !b->failed && !b->fellBack && settings().wanted;
}

// The panel's frame cap before any bridge exists: XeSS-FG makes more than one generated frame only on Intel GPUs, so
// any other vendor's maximum is 1 without asking XeSS-FG. An Intel GPU's stays unknown (0) until a bridge asks it.
void noteVendor(IUnknown* device) {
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

HWND xessFgBeginCreate(IUnknown* device, HWND realWindow, UINT* width, UINT* height, UINT format) {
    if (runtimeLaunchProfile() != RuntimeProfile::Flat) return nullptr;
    noteVendor(device);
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
        std::snprintf(why, sizeof(why), "swap chain format %u is not one XeSS-FG presents (RGBA8, BGRA8, RGB10A2)", format);
        ok = false;
    }
    ok = ok && openD3D12(*b, device, why, sizeof(why)) && loadLibraries(*b, why, sizeof(why));
    if (ok) {
        const xell_result_t lr = b->ll.createContext(b->d12.Get(), &b->llContext);
        if (lr != XELL_RESULT_SUCCESS) {
            std::snprintf(why, sizeof(why), "xellD3D12CreateContext returned %d", int(lr));
            b->llContext = nullptr;
            ok = false;
        } else {
            b->ll.setLogging(b->llContext, XELL_LOGGING_LEVEL_WARNING, &llLog);
        }
    }
    if (ok) {
        const xefg_swapchain_result_t fr = b->fg.createContext(b->d12.Get(), &b->fgContext);
        if (fr != XEFG_SWAPCHAIN_RESULT_SUCCESS) {
            std::snprintf(why, sizeof(why), "xefgSwapChainD3D12CreateContext returned %s (%d)", fgResultName(fr), int(fr));
            b->fgContext = nullptr;
            ok = false;
        }
    }
    if (ok) {
        b->debugContext = ++g_debugContextSerial;   // advanced.xess_fg_debug_view
        b->fg.setLogging(b->fgContext, XEFG_SWAPCHAIN_LOGGING_LEVEL_WARNING, &fgLog, nullptr);
        b->initFlags = XEFG_SWAPCHAIN_INIT_FLAG_INVERTED_DEPTH;
        xefg_swapchain_d3d12_init_params_t params{};
        params.initFlags = b->initFlags;
        params.maxInterpolatedFrames = XEFG_SWAPCHAIN_USE_MAX_SUPPORTED_INTERPOLATED_FRAMES;
        // The swap chain's real size and format: XeSS-FG logs "Back buffer width is zero" for a 0x0 query (flight
        // 20261113_012553).
        UINT queryWidth = *width, queryHeight = *height;
        clientSize(realWindow, &queryWidth, &queryHeight);
        xefg_swapchain_properties_t props{};
        if (b->fg.getProperties(b->fgContext, &params, queryWidth, queryHeight, b->format, &props) >= 0 &&
            props.maxSupportedInterpolations)
            g_maxFrames.store(props.maxSupportedInterpolations, std::memory_order_relaxed);
        const xefg_swapchain_result_t lr = b->fg.setLatency(b->fgContext, b->llContext);
        if (lr < 0) {
            std::snprintf(why, sizeof(why), "xefgSwapChainSetLatencyReduction returned %s", fgResultName(lr));
            ok = false;
        }
    }
    if (ok) {
        // Compiles in the background while Elite finishes starting; initialization waits for it.
        const xefg_swapchain_result_t pr = b->fg.buildPipelines(b->fgContext, nullptr, 0, b->initFlags);
        if (pr < 0) Log::get().note("xess-fg: pipeline build did not start: %s", fgResultName(pr));
        b->hidden = makeHiddenWindow();
        if (!b->hidden) {
            std::snprintf(why, sizeof(why), "hidden window could not be made (Win32=%lu)", GetLastError());
            ok = false;
        }
    }
    if (!ok) {
        Log::get().note("xess-fg: not started: %s; the swap chain is made the usual way", why);
        noteProblem(why);
        drainQueue(*b);
        delete b;
        return nullptr;
    }
    clientSize(realWindow, width, height);
    b->width = *width;
    b->height = *height;
    g_bridge = b;
    Log::get().note("xess-fg: Elite's swap chain goes on hidden window %p; the proxy will own window %p (%ux%u format=%u, "
                    "GPU maximum %u generated frames)", static_cast<void*>(b->hidden), static_cast<void*>(realWindow),
                    *width, *height, format, g_maxFrames.load(std::memory_order_relaxed));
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
        b->dxgiModule = LoadLibraryExW(L"dxgi.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
        using CreateFactory2Fn = HRESULT (WINAPI*)(UINT, REFIID, void**);
        CreateFactory2Fn createFactory = nullptr;
        if (!b->dxgiModule || !loadProc(b->dxgiModule, "CreateDXGIFactory2", createFactory) ||
            FAILED(createFactory(0, IID_PPV_ARGS(b->factory.GetAddressOf())))) {
            std::snprintf(why, sizeof(why), "a DXGI factory for the proxy could not be made");
            ok = false;
        }
    }
    if (ok) {
        ComPtr<IDXGIFactory5> factory5;
        BOOL allow = FALSE;
        if (SUCCEEDED(b->factory.As(&factory5)) &&
            SUCCEEDED(factory5->CheckFeatureSupport(DXGI_FEATURE_PRESENT_ALLOW_TEARING, &allow, sizeof(allow))))
            b->tearing = allow != FALSE;
        DXGI_SWAP_CHAIN_DESC1 desc{};
        desc.Width = b->width;
        desc.Height = b->height;
        desc.Format = b->format;
        desc.SampleDesc.Count = 1;
        desc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
        desc.BufferCount = kProxyBuffers;
        desc.Scaling = DXGI_SCALING_STRETCH;
        desc.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
        desc.AlphaMode = DXGI_ALPHA_MODE_UNSPECIFIED;
        desc.Flags = b->tearing ? DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING : 0;
        xefg_swapchain_d3d12_init_params_t params{};
        params.initFlags = b->initFlags;
        params.maxInterpolatedFrames = XEFG_SWAPCHAIN_USE_MAX_SUPPORTED_INTERPOLATED_FRAMES;
        // The HUD-less picture (xessFgNoteHudless) needs the HUDLESS mode and UI composition on; without the export, the HUD is interpolated.
        const bool hudlessAvailable = b->fg.setUiComposition != nullptr;
        params.uiMode = hudlessAvailable ? XEFG_SWAPCHAIN_UI_MODE_BACKBUFFER_HUDLESS_UITEXTURE : XEFG_SWAPCHAIN_UI_MODE_NONE;
        const xefg_swapchain_result_t ir =
            b->fg.initFromDesc(b->fgContext, realWindow, &desc, nullptr, b->queue.Get(), b->factory.Get(), &params);
        if (ir < 0) {
            std::snprintf(why, sizeof(why), "xefgSwapChainD3D12InitFromSwapChainDesc returned %s (%d)", fgResultName(ir), int(ir));
            ok = false;
        } else if (b->fg.getSwapChainPtr(b->fgContext, IID_PPV_ARGS(b->proxy.GetAddressOf())) < 0 || !b->proxy) {
            std::snprintf(why, sizeof(why), "the proxy swap chain pointer was refused");
            ok = false;
        }
        if (ok) {
            xefg_swapchain_d3d12_init_params_t applied{};
            if (b->fg.getInitParams(b->fgContext, &applied) >= 0 && applied.maxInterpolatedFrames)
                g_maxFrames.store(applied.maxInterpolatedFrames, std::memory_order_relaxed);
        }
        if (ok && !hudlessAvailable)
            Log::get().note("xess-fg: hud-less picture off: libxess_fg.dll lacks xefgSwapChainSetUiCompositionState; the UI is "
                            "interpolated with the scene");
        if (ok && hudlessAvailable) {
            const xefg_swapchain_result_t cr = b->fg.setUiComposition(b->fgContext, XEFG_SWAPCHAIN_UI_COMPOSITION_STATE_ENABLED);
            b->hudlessMode = cr >= 0;
            if (b->hudlessMode) {
                Log::get().note("xess-fg: hud-less picture on: UI mode BACKBUFFER_HUDLESS_UITEXTURE, UI composition on");
            } else {
                // The context was made for BACKBUFFER_HUDLESS_UITEXTURE, which expects the HUD-less and UI inputs. Without
                // UI composition those are never tagged, so the bridge does not start and the plain swap chain presents.
                std::snprintf(why, sizeof(why), "xefgSwapChainSetUiCompositionState returned %s (%d)", fgResultName(cr), int(cr));
                ok = false;
            }
        }
    }
    ok = ok && makeShared(*b, why, sizeof(why)) && makeRing(*b, why, sizeof(why));
    if (ok) {
        xell_sleep_params_t sleep{};
        sleep.bLowLatencyMode = 1;
        const xell_result_t sr = b->ll.setSleepMode(b->llContext, &sleep);
        if (sr != XELL_RESULT_SUCCESS) {
            std::snprintf(why, sizeof(why), "xellSetSleepMode returned %d", int(sr));
            ok = false;
        }
    }
    if (!ok) {
        // The caller releases the hidden swap chain, then calls xessFgAbandon to take the window down after it.
        Log::get().note("xess-fg: not started: %s; the swap chain is remade on the game window", why);
        noteProblem(why);
        return false;
    }
    b->hiddenSwap = hidden;
    xessSetInputTagger(&tagInputs, &commitInputs);
    g_bridged.store(true, std::memory_order_relaxed);
    g_everBridged.store(true, std::memory_order_relaxed);
    Log::get().note("xess-fg: bridge ready: proxy %ux%u format=%u buffers=%u tearing=%u; Elite's swap chain flags=0x%X%s; "
                    "XeLL low latency on; GPU maximum %u generated frames; frame generation runs while "
                    "fix.xess_frame_generation is on and the flat XeSS-SR resolve runs", b->width, b->height,
                    unsigned(b->format), kProxyBuffers, b->tearing ? 1u : 0u, b->hiddenFlags,
                    (b->hiddenFlags & DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT)
                        ? " (frame-latency waitable: the hidden swap chain is never presented, so a wait on its object would not end)"
                        : "", g_maxFrames.load(std::memory_order_relaxed));
    return true;
}

void xessFgAbandon() { teardown(false); }

void xessFgRelease() {
    if (!g_bridge) return;
    Log::get().note("xess-fg: Elite is making another swap chain on window %p; the bridge lets go of it",
                    static_cast<void*>(g_bridge->real));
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
    if (b->failed) fallBack(*b);
    refreshFullscreen(*b);
    if (b->failed) fallBack(*b);   // the resize after a fullscreen switch DXGI made alone can fault
    debugViewStep(b);   // advanced.xess_fg_debug_view: before every route below, so a fallen-back Present says its refusal too
    if (flags & DXGI_PRESENT_TEST) {
        IDXGISwapChain* shown = presenter(*b);
        return shown ? shown->Present(syncInterval, presentFlagsFor(*b, syncInterval, flags)) : S_OK;
    }
    if (b->fellBack) return plainPresentCounted(*b, hidden, syncInterval, flags);

    startFrame(*b);   // the first frame only: every later one started at the end of the last Present hook
    const uint32_t id = b->frameId;
    llMarker(*b, id, XELL_RENDERSUBMIT_END);

    // Elite's back buffer: the proxy follows its size and format (a missed resize is caught here), then it goes into
    // the shared texture on the D3D11 queue and, after a GPU-side handoff, into the proxy on the D3D12 queue.
    ComPtr<ID3D11Texture2D> back;
    D3D11_TEXTURE2D_DESC source{};
    const char* skipReason = "Elite's back buffer unreadable";
    bool copied = false;
    if (sourceBuffer(hidden, back, &source)) {
        syncProxy(*b, source.Width, source.Height, source.Format);
        openxr::NativeCpuTraceSpan span(EdvrCpuFgCopyIn, flatCpuTraceOn());
        copied = !b->failed && copyIn(*b, back.Get(), &skipReason);
        span.finishVoid(copied ? 1 : 0);
    }
    back.Reset();
    if (copied) {
        openxr::NativeCpuTraceSpan span(EdvrCpuFgSubmitToProxy, flatCpuTraceOn());
        submitToProxy(*b);
        span.finishVoid(0);
    }
    // A frame that cannot be copied is dropped (below), but one that never can again would freeze the window on the
    // last good image while the game runs on: past kMaxDroppedRun in a row, the plain swap chain takes over.
    b->droppedRun = copied || b->failed ? 0 : b->droppedRun + 1;
    if (b->droppedRun > kMaxDroppedRun)
        fault(*b, "%u frames in a row could not be copied to the proxy (last: %s)", b->droppedRun, skipReason);
    if (b->failed) {
        fallBack(*b);
        return plainPresentCounted(*b, hidden, syncInterval, flags);
    }
    if (!copied) {
        // Presenting now would show a proxy buffer last written frames ago (and generate frames from it): the frame
        // is dropped instead, and the window keeps the last good image.
        if (b->skipped++ < 16)
            Log::get().note("xess-fg: frame %u not presented: %s", id, skipReason);
        llMarker(*b, id, XELL_PRESENT_START);
        llMarker(*b, id, XELL_PRESENT_END);
        ++b->frameId;
        if (!b->frameId) b->frameId = 1;
        return S_OK;
    }

    // Frame generation runs while it is wanted and the flat XeSS-SR resolve tagged this frame's inputs. Two frames
    // with inputs before it starts, so one stray resolve in a menu does not flap it (each disable drops its history).
    const FgSettings& s = settings();
    const bool inputs = b->taggedId == id;
    b->taggedRun = inputs ? b->taggedRun + 1 : 0;
    const bool want = s.wanted && runtimeFlatProfile() && !b->presenterFullscreen && inputs &&
                      (b->enabledState == 1 || b->taggedRun >= 2);
    if (int(want) != b->enabledState) {
        const xefg_swapchain_result_t er = b->fg.setEnabled(b->fgContext, want ? 1u : 0u);
        // Why, so the log tells a setting turned off from inputs that never came or a tag that failed.
        const char* reason = want ? "inputs tagged on 2 frames in a row"
                           : !s.wanted ? "fix.xess_frame_generation is off"
                           : !runtimeFlatProfile() ? "not the flat profile"
                           : b->presenterFullscreen ? "exclusive fullscreen"
                           : inputs ? "waiting for a second frame with inputs"
                           : b->tagFailedId == id ? "tagging this frame's inputs failed"
                           : "no XeSS-SR resolve tagged this frame (another AA mode, or a menu)";
        Log::get().note("xess-fg: frame generation %s at frame %u: %s (%s)", want ? "enabled" : "disabled", id, reason,
                        er < 0 ? fgResultName(er) : "ok");
        b->enabledState = want ? 1 : 0;
    }
    if (want) {
        const UINT frames = clampFrames(s.frames);
        if (frames != b->framesState) {
            const xefg_swapchain_result_t nr = b->fg.setFrames(b->fgContext, frames);
            Log::get().note("xess-fg: generated frames per rendered frame = %u (%s)", frames, nr < 0 ? fgResultName(nr) : "ok");
            if (nr >= 0) b->framesState = frames;
        }
    }

    const UINT presentFlags = presentFlagsFor(*b, syncInterval, flags);
    llMarker(*b, id, XELL_PRESENT_START);
    b->fg.setPresentId(b->fgContext, id);
    HRESULT hr = S_OK;
    {
        openxr::NativeCpuTraceSpan span(EdvrCpuFgProxyPresent, flatCpuTraceOn());
        hr = span.finish(b->proxy->Present(syncInterval, presentFlags));
    }
    notePresentFailure(*b, "the proxy's", hr);
    llMarker(*b, id, XELL_PRESENT_END);

    xefg_swapchain_present_status_t status{};
    xefg_swapchain_result_t st{};
    // Frames that reached the screen: XeSS-FG's own count for this Present, else DXGI's frame statistics (xess_fg_presented.h).
    {
        openxr::NativeCpuTraceSpan span(EdvrCpuFgPresentStatus, flatCpuTraceOn());
        st = b->fg.lastStatus(b->fgContext, &status);
        span.finishVoid(static_cast<int64_t>(st));
        LARGE_INTEGER presentedAt;
        QueryPerformanceCounter(&presentedAt);
        b->tally.onStatus(st >= 0, st >= 0 ? status.framesPresented : 0u, presentedAt.QuadPart);
        if (b->tally.wantsStats()) sampleFrameStatistics(*b);
        publishPresented(*b);
        g_activeFrames.store(b->enabledState == 1 ? (b->framesState ? b->framesState : 1u) : 0u, std::memory_order_relaxed);
    }
    if (st >= 0 && status.frameGenResult < 0 && b->statusFailures++ < 16)
        Log::get().note("xess-fg: frame %u: interpolation result %s (%d)", id, fgResultName(status.frameGenResult),
                        int(status.frameGenResult));
    if (++b->presents == 1)
        Log::get().note("xess-fg: first present hr=0x%08X", unsigned(hr));
    ++b->frameId;
    if (!b->frameId) b->frameId = 1;
    return hr;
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
    const HRESULT hr = shown->SetFullscreenState(fullscreen, target);
    // DXGI_STATUS_MODE_CHANGE_IN_PROGRESS is a success code for a call that switched nothing; the next Present reads
    // the state back (refreshFullscreen) either way.
    if (SUCCEEDED(hr) && hr != DXGI_STATUS_MODE_CHANGE_IN_PROGRESS) {
        b->presenterFullscreen = fullscreen != FALSE;
        g_exclusiveFullscreen.store(b->presenterFullscreen, std::memory_order_relaxed);
        syncPresenter(*b, true);
    }
    b->enabledState = -1;   // XeSS-FG needs enabling again after exclusive fullscreen
    Log::get().note("xess-fg: exclusive fullscreen %s (0x%08X)%s", fullscreen ? "on" : "off", unsigned(hr),
                    fullscreen && !b->fellBack && !b->failed ? "; XeSS-FG presents without generating frames in exclusive fullscreen" : "");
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
    if (Bridge* b = g_bridge) startFrame(*b);
}

void xessFgNoteCamera(const float rows[4][4], float frameMs) {
    Bridge* b = g_bridge;
    if (!b || !rows) return;
    std::memcpy(b->rows, rows, sizeof(b->rows));
    b->haveRows = true;
    b->rowsFrameId = b->frameId;
    b->frameMs = frameMs > 0.f && std::isfinite(frameMs) ? frameMs : 0.f;
}

bool xessFgHudFollows(const XessFgShipPose& ship) {
    Bridge* b = g_bridge;
    if (!xessFgWantsHudless()) return false;
    if (b->hudDecidedId == b->frameId) return b->hudDecidedFollow;
    // The camera is this frame's when the resolve noted it for this frame (tagInputs clears haveRows, so that flag is not asked here).
    const bool cameraNow = b->rowsFrameId == b->frameId;
    const hudmotion::Sample sample = b->hudMeter.measure(b->frameId, cameraNow ? b->rows : nullptr, ship.valid ? ship.quatNow : nullptr,
                                                         ship.valid ? ship.quatPrev : nullptr);
    b->hudDecidedId = b->frameId;
    b->hudOnFoot = ship.onFoot;   // for the on-foot HUD replay (xessFgOnFootHudWanted)
    b->hudDecidedFollow = b->hudTracker.step(sample, settings().hudThresholdDeg, ship.onFoot);
    return b->hudDecidedFollow;
}

bool xessFgWantsHudless() {
    const Bridge* b = g_bridge;
    return b && b->proxy && !b->failed && !b->fellBack && b->hudlessMode && b->hudless11 && runtimeFlatProfile() && settings().wanted;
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
            Log::get().note("xess-fg: hud-less picture refused: the output is %ux%u format=%u samples=%u, the proxy is %ux%u format=%u",
                            desc.Width, desc.Height, unsigned(desc.Format), desc.SampleDesc.Count, b->width, b->height, unsigned(b->format));
        }
        return;
    }
    b->hudlessId = b->frameId;
}

ID3D11UnorderedAccessView* xessFgUiTarget(uint32_t* width, uint32_t* height) {
    const Bridge* b = g_bridge;
    if (!xessFgWantsHudless() || !b->uiScratchUav || !width || !height) return nullptr;
    *width = b->width;
    *height = b->height;
    return b->uiScratchUav.Get();
}

void xessFgNoteUiTexture() {
    if (g_bridge) g_bridge->uiId = g_bridge->frameId;
}

// The on-foot HUD replay: the UI texture is empty for this frame (alpha 0), so the replayed HUD draws land on a clean texture.
void xessFgClearUiTexture() {
    Bridge* b = g_bridge;
    if (!b || !b->uiScratchRtv || !b->context || b->uiId == b->frameId) return;   // already this frame's: the layer's, or cleared
    FlatComputeInternalScope internal;
    const FLOAT zero[4] = {0.f, 0.f, 0.f, 0.f};
    b->context->ClearRenderTargetView(b->uiScratchRtv.Get(), zero);
    b->uiId = b->frameId;
}

// On foot, the HUD-less picture was taken this frame (HOLD), and the UI texture exists: the game's HUD draws into the display picture are replayed.
bool xessFgOnFootHudWanted() {
    const Bridge* b = g_bridge;
    return xessFgWantsHudless() && b->hudOnFoot && b->hudlessId == b->frameId && b->uiScratchRtv;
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
        if (b->onFootFrameId != b->frameId) {
            b->onFootFrameId = b->frameId;
            ++b->onFootFrames;
        }
        break;
    case XessFgOnFootHud::Replayed:
        ++b->onFootReplayed;
        if (!b->onFootPairNoted && pair) {
            b->onFootPairNoted = true;
            Log::get().note("xess-fg: on-foot hud: the first replayed draw into the UI texture is %s", pair);
        }
        break;
    case XessFgOnFootHud::SizeMismatch: ++b->onFootSizeMismatch; break;
    case XessFgOnFootHud::NoRenderTarget: ++b->onFootNoRtv; break;
    case XessFgOnFootHud::NoBlend: ++b->onFootNoBlend; break;
    }
}

// advanced.xess_fg_debug_view: a Present with no bridge says, once per change of the key, why the view does nothing.
void xessFgDebugViewUnbridged() {
    if (g_bridge) return;   // the bridged Present applies the view itself (xessFgPresent)
    debugViewStep(nullptr);
}

const char* xessFgDebugViewUnavailable() {
    if (!g_bridged.load(std::memory_order_relaxed))
        return fgdebug::blockedShort(g_everBridged.load(std::memory_order_relaxed) ? fgdebug::Blocked::Released : fgdebug::Blocked::NoBridge);
    // The live bridge's own answer (debugViewStep), not g_problemState: that keeps the session's first problem, which can be an
    // earlier bridge attempt that failed before this one started.
    const int last = g_debugBlocked.load(std::memory_order_relaxed);
    if (last == static_cast<int>(fgdebug::Blocked::Stopped) || last == static_cast<int>(fgdebug::Blocked::NoExport))
        return fgdebug::blockedShort(static_cast<fgdebug::Blocked>(last));
    if (!g_debugExport.load(std::memory_order_relaxed)) return fgdebug::blockedShort(fgdebug::Blocked::NoExport);
    return nullptr;
}

#endif  // EDVR_HAVE_XESS

}  // namespace edvr
