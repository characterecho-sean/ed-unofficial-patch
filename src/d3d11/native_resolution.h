// The flat game's native resolution (src\common\native_resolution.h says why): makes the flat game per-monitor DPI-aware, so
// on a scaled display Elite's window and back buffer are the panel's own size.
#pragma once

namespace edvr {

// DllMain, under the loader lock, in the game process only: swaps the executable's import slots for the user32 calls
// Elite measures the screen with, and CreateWindowExW, for hooks that check the launch profile and set flat per-monitor
// DPI awareness before Windows answers the first of them (leaving full ED-UP start-up deferred to its normal entry
// point). Pointer swaps only: no config, log or load. `moduleDir` is loaderPhase()'s persistent module directory string.
void nativeResolutionInstallEarly(const wchar_t* moduleDir);

// DllMain's detach: puts back every slot that still holds our hook.
void nativeResolutionUninstallEarly();

// Once, from ED-UP's start-up (initOnceCallback), after the settings and the profile are read and the log is open.
// Logs the early check's outcome (or runs the check here if ED-UP started before any hooked screen query). Windows fixes
// a window's awareness when the window is made, so the line says how many windows the game already had.
void nativeResolutionStartup();

// Once, at the first frame the game's window is looked at (vr_display_observer.cpp): that window's own awareness and
// DPI, which say whether the startup call came in time.
void nativeResolutionNoteWindow(void* hwnd);

}  // namespace edvr
