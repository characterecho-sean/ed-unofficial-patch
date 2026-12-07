// A diagnostic: the XeSS-FG debug view (advanced.xess_fg_debug_view, docs\xess-fg-artifacts-2026-11-28.md). Its F8 Debug row is
// menu.cpp's, its wiring xess_fg.cpp's and device_hook.cpp's, its rig tools\xess_fg_debug_test. Off, it costs a counter read a Present.
//
// The pure half: the key's values, the three XeSS-FG debug features each value turns on, what one Present sends across a context made again, a
// fallback and a change back to off, and the one log line. No Windows API and no SDK header, so tools\xess_fg_debug_test compiles this header
// alone; xess_fg.cpp static_asserts the feature numbers against the SDK's xefg_swapchain_debug.h.
#pragma once

#include <cstddef>
#include <cstdint>
#include <cstdio>

namespace edvr {
namespace fgdebug {

// advanced.xess_fg_debug_view's values, named for what the screen shows.
enum class View : uint8_t {
    Off = 0,                 // off: no debug feature
    Tag = 1,                 // tag: XeSS-FG marks each generated frame
    GeneratedOnly = 2,       // generated_only: only generated frames are presented
    GeneratedOnlyBlack = 3,  // generated_only_black: only generated frames, and black where an interpolation failed
};
constexpr int kViewCount = 4;

// xefg_swapchain_debug_feature_t (SDK 3.0.2, xefg_swapchain_debug.h), as plain numbers.
constexpr uint32_t kFeatureShowOnlyInterpolation = 0;
constexpr uint32_t kFeatureTagInterpolatedFrames = 1;
constexpr uint32_t kFeaturePresentFailedInterpolation = 2;
constexpr int kFeatureCount = 3;

inline const char* viewName(View v) {
    switch (v) {
    case View::Off: return "off";
    case View::Tag: return "tag";
    case View::GeneratedOnly: return "generated_only";
    case View::GeneratedOnlyBlack: return "generated_only_black";
    }
    return "off";
}

// What the screen shows under each value, for the log line.
inline const char* viewSays(View v) {
    switch (v) {
    case View::Off: return "every frame is presented as usual, unmarked";
    case View::Tag: return "XeSS-FG marks each generated frame with pink quads in its corners and vertical bars on its sides that move from frame to frame";
    case View::GeneratedOnly: return "only generated frames are presented; where an interpolation fails the rendered frame is shown";
    case View::GeneratedOnlyBlack: return "only generated frames are presented; where an interpolation fails a black frame is shown";
    }
    return "";
}

inline const char* featureName(int feature) {
    switch (feature) {
    case 0: return "show-only-interpolation";
    case 1: return "tag-interpolated-frames";
    case 2: return "present-failed-interpolation";
    default: return "unknown";
    }
}

// [text, text + n) against `name`, ASCII case-insensitive.
inline bool sameWord(const char* text, size_t n, const char* name) {
    size_t i = 0;
    for (; i < n && name[i]; ++i) {
        char c = text[i];
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
        if (c != name[i]) return false;
    }
    return i == n && name[i] == '\0';
}

// The key's text as a view. Case-insensitive; spaces, tabs and line ends around it are ignored. Null or empty is off, and known. Any other text
// is off, and the false return says it was not one of the four values (the log line names it).
inline bool parseView(const char* text, View* out) {
    *out = View::Off;
    if (!text) return true;
    while (*text == ' ' || *text == '\t' || *text == '\r' || *text == '\n') ++text;
    size_t n = 0;
    while (text[n]) ++n;
    while (n && (text[n - 1] == ' ' || text[n - 1] == '\t' || text[n - 1] == '\r' || text[n - 1] == '\n')) --n;
    if (n == 0) return true;
    for (int v = 0; v < kViewCount; ++v) {
        if (sameWord(text, n, viewName(static_cast<View>(v)))) {
            *out = static_cast<View>(v);
            return true;
        }
    }
    return false;
}

// Each feature's enable value (0 or 1), indexed by its number, under one view.
struct Features {
    uint32_t enable[kFeatureCount];
};

inline Features featuresFor(View v) {
    Features f{{0u, 0u, 0u}};
    switch (v) {
    case View::Off: break;
    case View::Tag: f.enable[kFeatureTagInterpolatedFrames] = 1u; break;
    case View::GeneratedOnly: f.enable[kFeatureShowOnlyInterpolation] = 1u; break;
    case View::GeneratedOnlyBlack:
        f.enable[kFeatureShowOnlyInterpolation] = 1u;
        f.enable[kFeaturePresentFailedInterpolation] = 1u;
        break;
    }
    return f;
}

// Why the view cannot act on this Present. None: it can.
enum class Blocked : uint8_t { None = 0, NoSdk, NoBridge, Released, Stopped, NoExport };

// The log line's reason.
inline const char* blockedWhy(Blocked b) {
    switch (b) {
    case Blocked::None: return "";
    case Blocked::NoSdk: return "this build has no XeSS SDK (EDVR_HAVE_XESS=0)";
    case Blocked::NoBridge:
        return "no XeSS-FG bridge this session: it is made only at launch, with fix.xess_frame_generation on and the xess anti-aliasing mode, "
               "and an earlier xess-fg line says why it was not";
    case Blocked::Released:
        return "the bridge let go of Elite's window when Elite made a second swap chain, and frame generation ended for this session";
    case Blocked::Stopped:
        return "frame generation stopped for this session after a fault (the xess-fg line that says frame generation stops says why)";
    case Blocked::NoExport: return "libxess_fg.dll does not export xefgSwapChainEnableDebugFeature";
    }
    return "";
}

// The settings panel's reason (its hint), at most 80 characters.
inline const char* blockedShort(Blocked b) {
    switch (b) {
    case Blocked::None: return "";
    case Blocked::NoSdk: return "this build has no XeSS SDK";
    case Blocked::NoBridge: return "XeSS Frame Generation is not running this session";
    case Blocked::Released: return "frame generation ended when Elite made a second swap chain";
    case Blocked::Stopped: return "frame generation stopped after a fault";
    case Blocked::NoExport: return "this XeSS-FG library has no debug features";
    }
    return "";
}

// What one Present does about the view.
struct Step {
    bool send = false;               // make xefgSwapChainEnableDebugFeature(f, enable[f], nullptr) for all three features
    uint32_t enable[kFeatureCount] = {0u, 0u, 0u};
    bool log = false;                // write the one line (formatLine)
    bool reapplied = false;          // the calls carry an unchanged view to a new XeSS-FG context
    bool known = true;               // the key's text was one of the four values
    View view = View::Off;           // the view the line names
    Blocked blocked = Blocked::None; // the refusal the line names; None when the view can act
};

// The render thread's memory of what it sent and what it said. It outlives any one bridge, so a context made again is told the view again.
struct Tracker {
    uint64_t context = 0;            // the XeSS-FG context `applied` was sent to; 0: none
    View applied = View::Off;        // what that context was last told (Off: nothing, its features start disabled)
    bool said = false;               // a line was written
    View saidView = View::Off;       // the view that line named
    bool saidKnown = true;
    Blocked saidBlocked = Blocked::None;
};

// One Present. `wanted` and `known`: parseView's answer for the key. `context`: a nonzero serial for the live XeSS-FG context (never reused),
// 0 when there is none. `blocked`: None only when the debug call can be made on that context; None with no context is read as NoBridge.
// Calls: all three features, with `wanted`'s values, when `wanted` differs from what this context was told. A new context starts at off, so
// under off it is not called at all, and under any other view it is told again. The line: the first Present, a change of `wanted` or `known`,
// any Present that makes calls, and a change of refusal while `wanted` is not off. Nothing else, so nothing is written per frame.
inline Step step(Tracker& t, View wanted, bool known, uint64_t context, Blocked blocked) {
    Step s;
    s.view = wanted;
    s.known = known;
    s.blocked = blocked == Blocked::None && context == 0 ? Blocked::NoBridge : blocked;
    if (s.blocked != Blocked::None) {
        // No context to call: what one was told died with it, or nothing was ever sent.
        t.context = 0;
        t.applied = View::Off;
    } else {
        if (context != t.context) {
            s.reapplied = wanted != View::Off && t.said && t.saidView == wanted;
            t.context = context;
            t.applied = View::Off;
        }
        if (wanted != t.applied) {
            const Features f = featuresFor(wanted);
            s.send = true;
            for (int i = 0; i < kFeatureCount; ++i) s.enable[i] = f.enable[i];
            t.applied = wanted;
        }
    }
    s.log = !t.said || wanted != t.saidView || known != t.saidKnown || s.send || (wanted != View::Off && s.blocked != t.saidBlocked);
    if (s.log) {
        t.said = true;
        t.saidView = wanted;
        t.saidKnown = known;
        t.saidBlocked = s.blocked;
    }
    return s;
}

inline const char* resultOr(const char* const results[kFeatureCount], int f) {
    return results && results[f] ? results[f] : "not called";
}

// The one log line for a Step. `raw`: the key's text, named when it was not a value. `results[f]`: the SDK's answer to that feature's call
// ("ok" or its result name), null for a call not made; `results` itself may be null. Returns the length written, at most n - 1.
inline size_t formatLine(char* out, size_t n, const Step& s, const char* raw, const char* const results[kFeatureCount]) {
    if (!out || n == 0) return 0;
    char unknown[128] = "";
    if (!s.known)
        std::snprintf(unknown, sizeof(unknown), " (\"%.48s\" is not off, tag, generated_only or generated_only_black; read as off)",
                      raw ? raw : "");
    const char* name = viewName(s.view);
    int w = 0;
    if (s.send) {
        w = std::snprintf(out, n, "xess-fg: debug view %s%s (advanced.xess_fg_debug_view)%s: %s=%u (%s), %s=%u (%s), %s=%u (%s); %s", name,
                          s.reapplied ? " re-applied to a new XeSS-FG context" : "", unknown,
                          featureName(0), static_cast<unsigned>(s.enable[0]), resultOr(results, 0),
                          featureName(1), static_cast<unsigned>(s.enable[1]), resultOr(results, 1),
                          featureName(2), static_cast<unsigned>(s.enable[2]), resultOr(results, 2), viewSays(s.view));
    } else if (s.view != View::Off && s.blocked != Blocked::None) {
        w = std::snprintf(out, n, "xess-fg: debug view %s (advanced.xess_fg_debug_view)%s does nothing: %s", name, unknown,
                          blockedWhy(s.blocked));
    } else {
        w = std::snprintf(out, n, "xess-fg: debug view %s (advanced.xess_fg_debug_view)%s: %s", name, unknown, viewSays(s.view));
    }
    if (w < 0) {
        out[0] = '\0';
        return 0;
    }
    return static_cast<size_t>(w) < n ? static_cast<size_t>(w) : n - 1;
}

}  // namespace fgdebug
}  // namespace edvr
