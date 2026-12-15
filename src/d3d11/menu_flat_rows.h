// The rows of the flat profile's F8 panel, in three tables: the Performance tab (kFlatPageRows, the panel's settings), the Visual tab
// (kFlatVisualRows, the [visual] options) and the Debug tab (kFlatDebugRows, the rows every flat user may reach for a bug report, labelled debug).
//
// menu.cpp builds the pages from them, and tools\flat_sharpen_test reads them to
// fail the build for any row whose key the flat profile's gate refuses
// (runtime_profile.h: runtimeProfileAllowsKey). A refused key raises no error:
// its getter answers 0 or "off", so the row shows a value that does nothing and
// the log says nothing. That is the failure this table exists to make loud.
//
// `read` says how the row's value reaches the panel and the code that acts on it:
//   Allowlist      through Config's getters, so the key must pass the gate;
//   RequestedMode  through Config::requestedTemporalMode(), which is the one
//                  read that bypasses it -- fix.temporal_aa, the mode itself.
//
// Order is the panel's: menu.cpp walks the generated schema (edvr.ini order) and
// keeps the rows that are named here, so a row is added by adding it here and
// giving it a `# ui:` line in edvr.ini.
#pragma once

#include <cstddef>
#include <cstdio>
#include <cstring>

#include "../common/temporal_mode.h"

namespace edvr {

enum class FlatRowRead { Allowlist, RequestedMode };

struct FlatPageRow {
    const char* section;
    const char* key;
    FlatRowRead read;
};

inline constexpr FlatPageRow kFlatPageRows[] = {
    {"fix", "temporal_aa",       FlatRowRead::RequestedMode},
    {"fix", "temporal_aa_model", FlatRowRead::Allowlist},
    // DittoSR's picture controls, under the DLSS preset and dimmed unless Anti-aliasing is DittoSR (menu.cpp). `menu performance`, so VR's page has them too.
    {"fix", "dittosr_sharpness", FlatRowRead::Allowlist},
    {"fix", "dittosr_frame_weight", FlatRowRead::Allowlist},
    {"fix", "dittosr_anti_shimmer", FlatRowRead::Allowlist},
    {"fix", "dittosr_sharpen", FlatRowRead::Allowlist},
    // XeSS Frame Generation: flat only (`menu flat_performance`), dimmed with AA Off (xessFgToggleRowDim), the frames
    // row dimmed as well while the toggle is off. The tab's order is edvr.ini's: they sit under the DLSS preset row there.
    {"fix", "xess_frame_generation", FlatRowRead::Allowlist},
    {"fix", "xess_generated_frames", FlatRowRead::Allowlist},
    {"fix", "frame_generation", FlatRowRead::Allowlist},
    {"fix", "frame_generation_multiplier", FlatRowRead::Allowlist},
    {"fix", "render_sharpness",  FlatRowRead::Allowlist},
    {"fix", "ui_quality",        FlatRowRead::Allowlist},
    // HUD Anti-Aliasing (2026-10-24), directly under UI quality: flat only. Its `menu flat_performance` token (tools\gen_settings_schema.py) is a page VR's
    // menu builds none of, so the row is on this tab and not on VR's Performance page; the generator fails the build for a `flat_performance` row not listed here.
    {"fix", "hud_antialiasing",  FlatRowRead::Allowlist},
    {"fix", "optimized_stations", FlatRowRead::Allowlist},
    // Directly under Optimized stations, and dimmed while that is off (menu.cpp): `menu performance`, so VR's Performance page shows it too (VR culls a carrier only for now).
    {"fix", "station_window_distance", FlatRowRead::Allowlist},
    // Under it, and dimmed while Optimized stations is off (menu.cpp): the rooms behind a carrier's shut doors; also `menu performance`, on VR's page.
    {"fix", "skip_rooms_behind_doors", FlatRowRead::Allowlist},
    // What the monitor panel shows (2026-11-19): `menu flat_performance`, flat only. The frame-rate line in the menu card: `menu performance`, so VR's page has it
    // too. menu.fps_overlay and its yaw and pitch are VR's head-locked readout and have no row here. They sit after the [fix] rows: the tab's order is edvr.ini's.
    {"menu", "monitor_panel_view", FlatRowRead::Allowlist},
    {"menu", "fps_overlay_lock", FlatRowRead::Allowlist},
};
inline constexpr size_t kFlatPageRowCount = sizeof(kFlatPageRows) / sizeof(kFlatPageRows[0]);

// The Visual tab (2026-10-22): the [visual] options that do something in flat, for every flat user (Fix tier). All are choices, all live:
//   intro_video  Intro movie  skip, or the game's own movie (flat, 2026-10-14). On the Performance tab until 2026-10-22, as fix.intro_video.
//                             Its `menu visual` token is the page VR's menu builds too (2026-10-27), so the row is on both Visual pages.
//   star_glow    Star glow    100 to 400 percent of the halo the game's own bloom draws around a star. Its `menu visual` token (2026-10-27) is the page
//                             VR's menu builds too: the headset reads the key since the VR port, so the row is on both Visual pages. A row only this tab
//                             should show would be `menu flat_visual`, a page VR builds none of, as `menu flat_performance` is for the Performance tab.
//   particle_billboard  Billboards  steady, or the game's own (2026-11-03). The VR fix ported to the flat draw thunks (vscreen.cpp FlatParticleScope):
//                             plumes stay upright and face the viewer instead of swimming when the mouse turns, and the explosions' billboards lose their roll.
//                             It is a [fix] key with a plain `menu` token, so its row is on VR's Fix page and, listed here, on this tab too; the edvr.ini order
//                             puts it ahead of the two [visual] rows.
// The other `menu visual` rows (World scale, Intro background picture, Screen curve) are VR's: the flat gate (flat_profile_keys.h) refuses their keys, so a
// flat row for them would show a value that does nothing. They are not listed here.
// Order is the tab's: menu.cpp walks the generated schema (edvr.ini order) and keeps the rows named here, whatever page their token names.
// tools\gen_settings_schema.py fails the build for a row named here that the schema has no row for (no `menu` token, a key the code does not read).
inline constexpr FlatPageRow kFlatVisualRows[] = {
    {"visual", "intro_video", FlatRowRead::Allowlist},
    {"visual", "star_glow",   FlatRowRead::Allowlist},
    // Cockpit glass (2026-11-03): odyssey (the game's) or the Horizons 3.8 look, both profiles; its `menu visual` token is the page VR's menu builds too.
    {"visual", "cockpit_glass", FlatRowRead::Allowlist},
    // Legacy glass dirt (2026-11-05): how much dirt the legacy look draws, in percent. Dimmed unless cockpit_glass is legacy (menu.cpp cockpitGlassDirtRowDisabled).
    {"visual", "cockpit_glass_dirt", FlatRowRead::Allowlist},
    // Legacy glass lights (2026-11-06): which lights reach that dirt. Dimmed unless cockpit_glass is legacy, as the row above.
    {"visual", "cockpit_glass_lights", FlatRowRead::Allowlist},
    {"fix", "particle_billboard", FlatRowRead::Allowlist},
    // Normal-space dust appearance (2026-12-02): gain adds additive copies, offset copy adds one small viewport-offset copy.
    // Both live, menu visual, and affect flat/vscreen dust draws.
    {"fix", "normal_space_dust_gain", FlatRowRead::Allowlist},
    {"fix", "normal_space_dust_offset_copy", FlatRowRead::Allowlist},
};
inline constexpr size_t kFlatVisualRowCount = sizeof(kFlatVisualRows) / sizeof(kFlatVisualRows[0]);

// The Debug tab (2026-10-16). All are [advanced] keys with `menu debug` on their ui: line in edvr.ini (a per-key exception of
// tools\gen_settings_schema.py, MENU_ADVANCED_EXCEPTIONS), all live, all off by default:
//   flat_cpu_timing    CPU timing in the log   a toggle: the census's clocks (flat_cpu.h Census::setClocks, flat_runtime.cpp)
//   flat_refusal_view  Motion source view      a toggle: the prep's per-pixel class painted over the resolved image
//   xess_fg_debug_view XeSS-FG debug view      a choice (2026-11-28): XeSS-FG's own
//                                              debug features (xess_fg.cpp, xess_fg_debug_view.h). Dimmed while they cannot act (menu.cpp).
// Order is the tab's: menu.cpp walks the generated schema (edvr.ini order) and keeps the `debug` rows named here.
inline constexpr FlatPageRow kFlatDebugRows[] = {
    {"advanced", "flat_cpu_timing",    FlatRowRead::Allowlist},
    {"advanced", "flat_refusal_view",  FlatRowRead::Allowlist},
    {"advanced", "xess_fg_debug_view", FlatRowRead::Allowlist},
};
inline constexpr size_t kFlatDebugRowCount = sizeof(kFlatDebugRows) / sizeof(kFlatDebugRows[0]);
// The generated page name the Debug rows carry (the `menu debug` token).
inline constexpr const char* kFlatDebugPage = "debug";
// The tabs, in order: Performance (the existing page), Visual, then Debug. Debug is always last.
inline constexpr const char* kFlatTabNames[] = {"Performance", "Visual", "Debug"};
inline constexpr size_t kFlatTabCount = sizeof(kFlatTabNames) / sizeof(kFlatTabNames[0]);

inline bool flatDebugHasRow(const char* section, const char* key) {
    for (const FlatPageRow& r : kFlatDebugRows) {
        if (std::strcmp(r.section, section) == 0 && std::strcmp(r.key, key) == 0) return true;
    }
    return false;
}
inline bool flatVisualHasRow(const char* section, const char* key) {
    for (const FlatPageRow& r : kFlatVisualRows) {
        if (std::strcmp(r.section, section) == 0 && std::strcmp(r.key, key) == 0) return true;
    }
    return false;
}
inline bool flatPageHasRow(const char* section, const char* key) {
    for (const FlatPageRow& r : kFlatPageRows) {
        if (std::strcmp(r.section, section) == 0 && std::strcmp(r.key, key) == 0) return true;
    }
    return false;
}

// Whether the Sharpening row is dimmed (and ignores steps and typing). In the flat
// profile the sharpening acts on the temporal pass's output, so with anti-aliasing
// off there is nothing for it to act on: the row stays on the panel and dims, the
// way the DLSS preset row does under a mode that does not read it. VR sharpens
// whatever it submits, so there the row never dims. One function so a rig can read
// the whole truth table; menu.cpp asks it and nothing else.
inline bool flatSharpenRowDim(bool flatProfile, bool antiAliasingOn) {
    return flatProfile && !antiAliasingOn;
}

// Whether the HUD Anti-Aliasing row is dimmed (and ignores steps): it smooths the HUD layer, which is live only while fix.ui_quality is not off AND the flat
// anti-aliasing is on (flat_ui_layer.cpp: flatUiLayerOn is uiLayerCrispOn, whose stand-down reason with no mode is "no temporal mode is on"), so with either off
// there is nothing for it to act on. Flat only (VR's menu has no such row). One function so a rig can read the whole truth table; menu.cpp asks it and nothing else.
inline bool hudAntiAliasingRowDim(bool uiQualityOn, bool antiAliasingOn) {
    return !uiQualityOn || !antiAliasingOn;
}

// The dust controls only affect normal-space dust taken into the HDR UI layer.
inline const char* normalSpaceDustDisabledHint(bool dustOn, bool uiQualityOn, bool antiAliasingOn) {
    if (!dustOn) return "Turn on Normal-space dust to use this.";
    if (!uiQualityOn) return "Turn on UI quality to use this.";
    if (!antiAliasingOn) return "Turn on anti-aliasing to use this.";
    return nullptr;
}

// The toggle stays visible in F8 with AA Off so the player can see its hint.
inline bool xessFgToggleRowDim(bool flatProfile, bool temporalAa) {
    return flatProfile && !temporalAa;
}

// The frames row's dim: the toggle's, and while XeSS Frame Generation is off there is nothing for the multiplier to act on.
inline bool xessFgFramesRowDim(bool flatProfile, bool temporalAa, bool frameGenerationOn) {
    return xessFgToggleRowDim(flatProfile, temporalAa) || !frameGenerationOn;
}

// A child of Anti-aliasing, or of XeSS Frame Generation. The performance page (and the installer's settings list) leaves it out until that parent is
// the selected value. `key` is the ini key, `aaMode` is fix.temporal_aa, `fgOn` is fix.xess_frame_generation. Anything else stays.
inline bool aaModeIs(const char* mode, const char* name) {
    if (!mode || !name) return false;
    for (; *mode && *name; ++mode, ++name) {
        char a = *mode, b = *name;
        if (a >= 'A' && a <= 'Z') a = static_cast<char>(a - 'A' + 'a');
        if (b >= 'A' && b <= 'Z') b = static_cast<char>(b - 'A' + 'a');
        if (a != b) return false;
    }
    return *mode == '\0' && *name == '\0';
}

inline bool aaDependentRowHidden(const char* key, const char* aaMode, bool fgOn) {
    if (!key) return false;
    if (!aaMode) aaMode = "";
    if (std::strcmp(key, "temporal_aa_model") == 0) return !aaModeIs(aaMode, "dlss") && !aaModeIs(aaMode, "dlaa");
    if (std::strcmp(key, "dittosr_sharpness") == 0 || std::strcmp(key, "dittosr_frame_weight") == 0 ||
        std::strcmp(key, "dittosr_anti_shimmer") == 0 || std::strcmp(key, "dittosr_sharpen") == 0)
        return !aaModeIs(aaMode, "dittosr");
    if (std::strcmp(key, "xess_generated_frames") == 0 || std::strcmp(key, "frame_generation_multiplier") == 0)
        return !fgOn || !temporalModeEnabled(aaMode);
    return false;
}

// Whether the frames option `frames` (1 = 2x, 2 = 3x, 3 = 4x) can be chosen on this GPU. `maxFrames` is the GPU's maximum generated frames per rendered frame
// (xessFgMaxGeneratedFrames), 0 while it is not known yet: then every option is enabled.
inline bool xessFgFramesOptionEnabled(int frames, unsigned maxFrames) {
    return maxFrames == 0 || (frames >= 1 && static_cast<unsigned>(frames) <= maxFrames);
}

// The frames value the panel shows for a stored or typed one: clamped to 1 and, when the GPU's maximum is known, to it. The stored value is not rewritten.
inline int xessFgFramesShown(int stored, unsigned maxFrames) {
    int v = stored < 1 ? 1 : stored > 3 ? 3 : stored;
    if (maxFrames != 0 && static_cast<unsigned>(v) > maxFrames) v = static_cast<int>(maxFrames);
    return v;
}

// The shared selector stores total displayed frames; legacy XeSS stores only
// generated frames. Both controls obey the same runtime limit.
inline bool frameGenerationFramesOptionEnabled(const char* key, int value, unsigned maxFrames) {
    const int offset = std::strcmp(key, "frame_generation_multiplier") == 0 ? 1 : 0;
    return xessFgFramesOptionEnabled(value - offset, maxFrames);
}

inline int frameGenerationFramesShown(const char* key, int stored, unsigned maxFrames) {
    const int offset = std::strcmp(key, "frame_generation_multiplier") == 0 ? 1 : 0;
    return xessFgFramesShown(stored - offset, maxFrames) + offset;
}

// The first Allowlist row whose dotted key `allows` refuses, or null. `allows` is
// runtimeProfileAllowsKey in the product and a deliberately broken copy in the rig
// that proves this check can fail.
template <class Allows>
const FlatPageRow* flatPageFirstRefused(Allows allows) {
    for (const FlatPageRow& r : kFlatPageRows) {
        if (r.read != FlatRowRead::Allowlist) continue;
        char dotted[96];
        std::snprintf(dotted, sizeof(dotted), "%s.%s", r.section, r.key);
        if (!allows(static_cast<const char*>(dotted))) return &r;
    }
    for (const FlatPageRow& r : kFlatVisualRows) {
        if (r.read != FlatRowRead::Allowlist) continue;
        char dotted[96];
        std::snprintf(dotted, sizeof(dotted), "%s.%s", r.section, r.key);
        if (!allows(static_cast<const char*>(dotted))) return &r;
    }
    for (const FlatPageRow& r : kFlatDebugRows) {
        if (r.read != FlatRowRead::Allowlist) continue;
        char dotted[96];
        std::snprintf(dotted, sizeof(dotted), "%s.%s", r.section, r.key);
        if (!allows(static_cast<const char*>(dotted))) return &r;
    }
    return nullptr;
}

}  // namespace edvr
