// The flat game's native resolution under Windows scaling: the Windows calls. The decision and its words are
// src\common\native_resolution.h's.
//
// The calls are looked up in user32 at run time and their context values are written out here, so the file needs
// no particular _WIN32_WINNT: SetProcessDpiAwarenessContext is Windows 10 1703, GetWindowDpiAwarenessContext and
// GetAwarenessFromDpiAwarenessContext are 1607. Where one is missing the line says so.
//
// The awareness asked for is per-monitor (version 1), the same one the Compatibility tab's "Override high DPI
// scaling behavior: Application" gives the game: that is the state flown on 2026-12-04.
//
// WHEN. Setting it at Elite's first d3d11 call came too late (2026-12-04 01:04, log edvr_gfx_20261204_010445): the
// window was made per-monitor aware, but Elite had already measured the monitor while unaware, read 2560x1440, and
// made a 2560x1440 borderless window in the top left corner of the 3840x2160 screen. Elite measures with user32
// imports of its executable (GetSystemMetrics, GetMonitorInfoA, EnumDisplayMonitors, EnumDisplaySettingsA,
// EnumDisplayDevicesA; dumpbin /imports, build 337337). So DllMain swaps those import slots, and CreateWindowExW's,
// for hooks: the first to run evaluates only the launch profile (runtime_profile.h: edup_profile.ini, Settings.xml,
// command line) and calls SetProcessDpiAwarenessContext in the flat profile, stashing the result for
// nativeResolutionStartup() to log once ED-UP's log opens. Full ED-UP start-up (proxy chaining, plugins, signature
// threads, LoadLibrary/cursor hooks) stays at its normal entry point, leaving VR and chained-proxy start-up order
// unchanged. An unload puts the slots back (nativeResolutionUninstallEarly, DllMain's detach).
#include "native_resolution.h"

#include <windows.h>

#include <atomic>
#include <string>

#include "../common/config.h"            // executableDirectory
#include "../common/game_build_core.h"   // gamesig::isGameExecutable
#include "../common/iat_hook.h"
#include "../common/log.h"
#include "../common/native_resolution.h"
#include "../common/runtime_profile.h"

namespace edvr {
namespace {

// ---- the early DPI check: the executable's screen queries (see WHEN above) ----
IatPatch g_patchMetrics, g_patchMonitorInfo, g_patchEnumMonitors, g_patchEnumSettings, g_patchEnumDevices,
    g_patchCreateWindow;
const wchar_t* g_moduleDir = nullptr;             // persistent pointer from loaderPhase() in DllMain
unsigned g_patchesApplied = 0;                    // written in DllMain, read after the log opens

using DpiContext = HANDLE;   // DPI_AWARENESS_CONTEXT
// DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE, as winuser.h defines it.
const DpiContext kPerMonitorAware = reinterpret_cast<DpiContext>(static_cast<intptr_t>(-3));

using SetProcessContextFn = BOOL(WINAPI*)(DpiContext);
using GetThreadContextFn = DpiContext(WINAPI*)();
using GetWindowContextFn = DpiContext(WINAPI*)(HWND);
using AwarenessFromContextFn = int(WINAPI*)(DpiContext);
using DpiForWindowFn = UINT(WINAPI*)(HWND);

struct User32Dpi {
    SetProcessContextFn setProcess = nullptr;
    GetThreadContextFn threadContext = nullptr;
    GetWindowContextFn windowContext = nullptr;
    AwarenessFromContextFn awarenessOf = nullptr;
    DpiForWindowFn dpiForWindow = nullptr;
};

User32Dpi resolveUser32() {
    User32Dpi u;
    const HMODULE user = GetModuleHandleW(L"user32.dll");   // Elite imports it, so it is mapped before this DLL
    if (!user) return u;
    u.setProcess = reinterpret_cast<SetProcessContextFn>(GetProcAddress(user, "SetProcessDpiAwarenessContext"));
    u.threadContext = reinterpret_cast<GetThreadContextFn>(GetProcAddress(user, "GetThreadDpiAwarenessContext"));
    u.windowContext = reinterpret_cast<GetWindowContextFn>(GetProcAddress(user, "GetWindowDpiAwarenessContext"));
    u.awarenessOf = reinterpret_cast<AwarenessFromContextFn>(GetProcAddress(user, "GetAwarenessFromDpiAwarenessContext"));
    u.dpiForWindow = reinterpret_cast<DpiForWindowFn>(GetProcAddress(user, "GetDpiForWindow"));
    return u;
}

// The calling thread's awareness, which is the process's unless the thread set its own: this runs on the thread of
// Elite's first hooked screen query or ED-UP start-up, which sets none.
nativeres::Awareness processAwareness(const User32Dpi& u) {
    if (!u.threadContext || !u.awarenessOf) return nativeres::Awareness::Unknown;
    return nativeres::awarenessFrom(u.awarenessOf(u.threadContext()));
}

struct WindowCount {
    DWORD pid = 0;
    unsigned all = 0;
    unsigned visible = 0;
};

BOOL CALLBACK countWindow(HWND hwnd, LPARAM param) {
    WindowCount* c = reinterpret_cast<WindowCount*>(param);
    DWORD pid = 0;
    GetWindowThreadProcessId(hwnd, &pid);
    if (pid == c->pid) {
        ++c->all;
        if (IsWindowVisible(hwnd)) ++c->visible;
    }
    return TRUE;
}

WindowCount gameWindows() {
    WindowCount c;
    c.pid = GetCurrentProcessId();
    EnumWindows(&countWindow, reinterpret_cast<LPARAM>(&c));
    return c;
}

struct EarlyDpiResult {
    const char* firstQuery = nullptr;   // null: nativeResolutionStartup ran before any hooked screen query
    RuntimeProfile profile = RuntimeProfile::LegacyVr;
    nativeres::Awareness before = nativeres::Awareness::Unknown;
    nativeres::Awareness after = nativeres::Awareness::Unknown;
    nativeres::Action action = nativeres::Action::NotFlat;
    WindowCount windows{};
    bool hasSetProcess = false;
    bool setOk = false;
    DWORD setError = 0;
};

INIT_ONCE g_dpiOnce = INIT_ONCE_STATIC_INIT;
std::atomic<bool> g_dpiDone{false};
EarlyDpiResult g_dpiResult{};

// Runs once, on whichever arrives first: Elite's first hooked user32 screen query, or nativeResolutionStartup() in
// initOnceCallback(). InitOnceExecuteOnce blocks any concurrent thread until the awareness call completes and passes
// the winning caller's API name via `param`, avoiding any race on firstQuery.
BOOL CALLBACK dpiOnceCallback(PINIT_ONCE, PVOID param, PVOID*) {
    const char* api = static_cast<const char*>(param);
    EarlyDpiResult r{};
    r.firstQuery = api;
    if (api) {
        const std::wstring modDir = g_moduleDir ? std::wstring(g_moduleDir) : std::wstring();
        r.profile = runtimeProfileEvaluate(modDir, executableDirectory()).active;
    } else {
        r.profile = runtimeProfileValue();
    }
    const User32Dpi u = resolveUser32();
    r.before = processAwareness(u);
    r.action = nativeres::decide(r.profile == RuntimeProfile::Flat, r.before);
    if (r.action == nativeres::Action::Set) {
        r.windows = gameWindows();
        r.hasSetProcess = u.setProcess != nullptr;
        if (u.setProcess) {
            r.setOk = u.setProcess(kPerMonitorAware) != FALSE;
            if (r.setOk) r.after = processAwareness(u);
            else r.setError = GetLastError();
        }
    }
    g_dpiResult = r;
    g_dpiDone.store(true, std::memory_order_release);
    return TRUE;
}

void ensureEarlyDpi(const char* api) {
    if (g_dpiDone.load(std::memory_order_acquire)) return;
    InitOnceExecuteOnce(&g_dpiOnce, dpiOnceCallback, const_cast<char*>(api), nullptr);
}

int WINAPI hookGetSystemMetrics(int index) {
    ensureEarlyDpi("GetSystemMetrics");
    return reinterpret_cast<int(WINAPI*)(int)>(g_patchMetrics.original)(index);
}
BOOL WINAPI hookGetMonitorInfoA(HMONITOR monitor, LPMONITORINFO info) {
    ensureEarlyDpi("GetMonitorInfoA");
    return reinterpret_cast<BOOL(WINAPI*)(HMONITOR, LPMONITORINFO)>(g_patchMonitorInfo.original)(monitor, info);
}
BOOL WINAPI hookEnumDisplayMonitors(HDC dc, LPCRECT clip, MONITORENUMPROC proc, LPARAM data) {
    ensureEarlyDpi("EnumDisplayMonitors");
    return reinterpret_cast<BOOL(WINAPI*)(HDC, LPCRECT, MONITORENUMPROC, LPARAM)>(g_patchEnumMonitors.original)(
        dc, clip, proc, data);
}
BOOL WINAPI hookEnumDisplaySettingsA(LPCSTR device, DWORD mode, DEVMODEA* devMode) {
    ensureEarlyDpi("EnumDisplaySettingsA");
    return reinterpret_cast<BOOL(WINAPI*)(LPCSTR, DWORD, DEVMODEA*)>(g_patchEnumSettings.original)(device, mode, devMode);
}
BOOL WINAPI hookEnumDisplayDevicesA(LPCSTR device, DWORD index, PDISPLAY_DEVICEA out, DWORD flags) {
    ensureEarlyDpi("EnumDisplayDevicesA");
    return reinterpret_cast<BOOL(WINAPI*)(LPCSTR, DWORD, PDISPLAY_DEVICEA, DWORD)>(g_patchEnumDevices.original)(
        device, index, out, flags);
}
HWND WINAPI hookCreateWindowExW(DWORD exStyle, LPCWSTR className, LPCWSTR windowName, DWORD style, int x, int y,
                                int width, int height, HWND parent, HMENU menu, HINSTANCE instance, LPVOID param) {
    ensureEarlyDpi("CreateWindowExW");
    using Fn = HWND(WINAPI*)(DWORD, LPCWSTR, LPCWSTR, DWORD, int, int, int, int, HWND, HMENU, HINSTANCE, LPVOID);
    return reinterpret_cast<Fn>(g_patchCreateWindow.original)(exStyle, className, windowName, style, x, y, width,
                                                              height, parent, menu, instance, param);
}

// The process is the game: its main module is EliteDangerous64.exe, by the build resolver's own rule. A rig or the
// installer that loads this DLL keeps its own imports.
bool processIsGame() {
    wchar_t path[MAX_PATH] = {};
    const DWORD n = GetModuleFileNameW(nullptr, path, MAX_PATH);
    return n > 0 && n < MAX_PATH && edvr::gamesig::isGameExecutable(path);
}

std::atomic<bool> g_windowNoted{false};

}  // namespace

void nativeResolutionInstallEarly(const wchar_t* moduleDir) {
    // DllMain, under the loader lock: only the executable's own import slots, one pointer each. No config, no log, no
    // load. The count is said by nativeResolutionStartup once the log is open.
    g_moduleDir = moduleDir;
    if (!processIsGame()) return;
    struct Slot { const char* name; void* hook; IatPatch* patch; };
    const Slot slots[] = {
        {"GetSystemMetrics", reinterpret_cast<void*>(&hookGetSystemMetrics), &g_patchMetrics},
        {"GetMonitorInfoA", reinterpret_cast<void*>(&hookGetMonitorInfoA), &g_patchMonitorInfo},
        {"EnumDisplayMonitors", reinterpret_cast<void*>(&hookEnumDisplayMonitors), &g_patchEnumMonitors},
        {"EnumDisplaySettingsA", reinterpret_cast<void*>(&hookEnumDisplaySettingsA), &g_patchEnumSettings},
        {"EnumDisplayDevicesA", reinterpret_cast<void*>(&hookEnumDisplayDevicesA), &g_patchEnumDevices},
        {"CreateWindowExW", reinterpret_cast<void*>(&hookCreateWindowExW), &g_patchCreateWindow},
    };
    for (const Slot& s : slots) {
        if (iatHookInstall("user32.dll", s.name, s.hook, s.patch)) ++g_patchesApplied;
    }
}

void nativeResolutionUninstallEarly() {
    // DllMain's detach: the module is pinned only once ED-UP starts, so an unload before that would leave the slots
    // pointing at unmapped code. Each slot gets its original back only where it still holds our hook.
    IatPatch* const patches[] = {&g_patchMetrics,    &g_patchMonitorInfo, &g_patchEnumMonitors,
                                 &g_patchEnumSettings, &g_patchEnumDevices, &g_patchCreateWindow};
    for (IatPatch* p : patches) iatHookUninstall(p);
}

void nativeResolutionStartup() {
    ensureEarlyDpi(nullptr);
    const EarlyDpiResult& r = g_dpiResult;
    if (r.firstQuery) {
        Log::get().note("native resolution: checked at the game's first %s (%u of 6 screen-query imports hooked "
                        "from DllMain); full ED-UP start-up stayed deferred to its normal entry point.",
                        r.firstQuery, g_patchesApplied);
    } else {
        Log::get().note("native resolution: checked at ED-UP start-up, before any hooked screen query (%u of 6 "
                        "screen-query imports hooked from DllMain).",
                        g_patchesApplied);
    }
    switch (r.action) {
    case nativeres::Action::NotFlat:
        Log::get().note("native resolution: not the flat profile (%s); the game stays %s, as Windows starts it.",
                        runtimeProfileNameOf(r.profile), nativeres::awarenessName(r.before));
        return;
    case nativeres::Action::AlreadyAware:
        Log::get().note("native resolution: the game is already %s (the Compatibility tab's high DPI setting, or the "
                        "game's own manifest); nothing to change.", nativeres::awarenessName(r.before));
        return;
    case nativeres::Action::Set:
        break;
    }
    if (!r.hasSetProcess) {
        Log::get().note("native resolution: on, but this Windows has no SetProcessDpiAwarenessContext (Windows 10 1703 or "
                        "later); the game stays %s.", nativeres::awarenessName(r.before));
        return;
    }
    if (!r.setOk) {
        Log::get().note("native resolution: on, but SetProcessDpiAwarenessContext failed (Win32 %lu); the game stays %s.",
                        static_cast<unsigned long>(r.setError), nativeres::awarenessName(r.before));
        return;
    }
    Log::get().note("native resolution: on: the game is now %s (was %s), so its window and back buffer take the "
                    "display's own size. The game had %u top-level window(s) (%u visible) already; a window made before "
                    "this keeps Windows' scaling (the first-frame line below says which the game window is).",
                    nativeres::awarenessName(r.after), nativeres::awarenessName(r.before), r.windows.all,
                    r.windows.visible);
}

void nativeResolutionNoteWindow(void* hwnd) {
    if (!hwnd || g_windowNoted.exchange(true, std::memory_order_acq_rel)) return;
    const User32Dpi u = resolveUser32();
    const HWND window = static_cast<HWND>(hwnd);
    const nativeres::Awareness own = (u.windowContext && u.awarenessOf)
        ? nativeres::awarenessFrom(u.awarenessOf(u.windowContext(window))) : nativeres::Awareness::Unknown;
    const UINT dpi = u.dpiForWindow ? u.dpiForWindow(window) : 0;
    Log::get().note("native resolution: the game window at the first frame is %s, %u DPI (%u%% scaling; 0 = unreadable); "
                    "the process is %s.", nativeres::awarenessName(own), dpi, dpi * 100u / 96u,
                    nativeres::awarenessName(processAwareness(u)));
}

}  // namespace edvr
