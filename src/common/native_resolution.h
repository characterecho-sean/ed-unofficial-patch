// The flat game's native resolution under Windows scaling: the decision and the words for it, free of any Windows call so the rig can include it.
// The calls are src\d3d11\native_resolution.cpp's.
//
// Why: Elite's executable declares no DPI awareness, so on a display with Windows scaling above 100% Windows tells it
// the screen is smaller than it is (3840x2160 at 150% reads as 2560x1440). Elite sizes its borderless window and its
// back buffer from that, every upscaler then resolves to the smaller size, and Windows stretches the picture to the
// panel. A per-monitor DPI-aware process sees the panel's own size, and every route follows it with no change.
// Flight 2026-12-04 (log edvr_gfx_20261204_002207): with the awareness set by the Compatibility tab, the window and
// the back buffer stayed 3840x2160 and the game never resized.
#pragma once

namespace edvr {
namespace nativeres {

// What Windows answered for the process or a window, as GetAwarenessFromDpiAwarenessContext gives it
// (DPI_AWARENESS_UNAWARE 0, SYSTEM_AWARE 1, PER_MONITOR_AWARE 2), or Unknown when the call is not there.
enum class Awareness { Unknown = -1, Unaware = 0, System = 1, PerMonitor = 2 };

inline Awareness awarenessFrom(int value) {
    switch (value) {
    case 0: return Awareness::Unaware;
    case 1: return Awareness::System;
    case 2: return Awareness::PerMonitor;
    default: return Awareness::Unknown;
    }
}

inline const char* awarenessName(Awareness a) {
    switch (a) {
    case Awareness::Unaware: return "DPI-unaware";
    case Awareness::System: return "system DPI-aware";
    case Awareness::PerMonitor: return "per-monitor DPI-aware";
    default: return "of unknown DPI awareness";
    }
}

enum class Action {
    NotFlat,        // not the flat profile: the VR mirror window and passthrough are left as Windows makes them
    AlreadyAware,   // a Compatibility tab setting (or a manifest) already made the process aware: nothing to change
    Set,            // ask Windows for per-monitor awareness
};

// flat: the launch profile is flat. current: the process's awareness now.
// An Unknown awareness (Windows before 10 1607) still tries: the setter reports for itself whether it exists.
inline Action decide(bool flat, Awareness current) {
    if (!flat) return Action::NotFlat;
    if (current == Awareness::System || current == Awareness::PerMonitor) return Action::AlreadyAware;
    return Action::Set;
}

}  // namespace nativeres
}  // namespace edvr
