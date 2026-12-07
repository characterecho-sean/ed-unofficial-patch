#include "menu.h"

#include <windows.h>
#include <dxgi.h>

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cmath>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cwctype>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "../common/config.h"
#include "../common/fps_overlay_mode.h"
#include "../common/runtime_profile.h"
#include "../common/frame_flag.h"
#include "../common/guard.h"
#include "../common/hotkey.h"
#include "flat_notice_queue.h"
#include "../common/iniedit.h"
#include "../common/log.h"
#include "../common/mirror_location.h"
#include "../common/native_render_settings.h"
#include "../common/openxr_resolution_entries.h"
#include "../common/parallel_projection_notice.h"
#include "../common/proxy.h"
#include "../common/star_glow.h"        // starGlowPercent: the Star glow row's hint follows the setting
#include "../common/timing.h"
#include "../common/temporal_mode.h"
#include "../common/vr_supersample_notice.h"
#include "../common/vscreen_fit.h"
#include "aa_compare.h"     // aaCompareNoteMenuEdit(): an F8 pick of the AA mode ends an AA comparison
#include "cockpit_glass_core.h"   // parseLook, dirtRowDim: the Legacy glass dirt row dims unless visual.cockpit_glass is legacy
#include "device_hook.h"
#include "dittosr_math.h"   // dittoSharpenModeFromText, dittoSharpenWord: the DittoSR filter row shows the older words as the choices they mean
#include "elite_binds.h"
#include "flat_elite_settings.h"
#include "flat_runtime.h"
#include "flat_wrapper_note.h"
#include "hotkey_capture.h"
#include "input_gate.h"
#include "joy_watch.h"
#include "menu_edit_hold.h"
#include "menu_write.h"
#include "menu_aim_prompt.h"    // F177: the aiming choice at start: the page's words, the trigger, the writes
#include "menu_flat_rows.h"
#include "menu_flat_status.h"
#include "menu_flat_status_layout.h"
#include "menu_tab_strip.h"
#include "menu_flat_footer.h"
#include "menu_keys.h"
#include "menu_pad.h"
#include "menu_panel.h"
#include "menu_policy.h"
#include "menu_flat_layout.h"
#include "menu_pages.h"
#include "menu_restart.h"
#include "native_menu.h"
#include "native_reflex.h"
#include "native_reflex_session.h"
#include "native_render_labels.h"
#include "vr_runtime.h"
#include "menu_schema.h"
#include "perf_monitor.h"
#include "sharpen_pass.h"
#include "star_glow_bloom_reader.h"   // Elite's Bloom option, read for the Star glow row's hint (when a menu opens or the setting changes, never per frame)
#include "temporal_pass.h"
#include "terrain_checkerboard.h"   // Elite's terrain checkerboard rendering in VR: the worker's tick and the word it publishes
#include "ui_layer_math.h"  // uiQualityParse: the HUD Anti-Aliasing row dims while fix.ui_quality is off (or the anti-aliasing is), UI quality read as the layer reads it
#include "vscreen.h"        // vScreenRenderBelowEye: Elite's Supersampling below 1, from the sizes
#include "concourse_pane.h"     // concoursePaneTakeToast: the concourse window mode's toast (TEMPORARY, docs\concourse-cull-2026-11-05.md)
#include "vr_ssaa_hold.h"       // vrSsaaHoldNoticeDue: the Supersampling hold's toast (a requested value held at 1.0)
#include "vr_ssaa_hold_math.h"  // ssaahold::formatHoldToast
#include "mode_watch.h"         // modeWatchNoticeDue: the 3D mode watch's toast, once per commit
#include "vscreen_res.h"
#include "xess_fg_debug_view.h"   // fgdebug::parseView: the debug view row's pause badge reads the key as the runtime does
#include "xess_fg.h"        // xessFgBridged, xessFgMaxGeneratedFrames: the XeSS Frame Generation rows (hint, and the options the GPU cannot make)
#include "xinput_watch.h"   // the Hotkeys page's capture reads the pad
#include "../../include/edvr_plugin_api.h"
#include "../plugins/plugin_manager.h"
#include "../plugins/plugin_setting_restore.h"
#include "../plugins/plugin_row_registry.h"
#include <map>
// fsr3_engine.h is deliberately NOT included: the Temporal AA status line
// reaches AMD's price and its name through temporal_pass.h's
// temporalPassTrainedTotals, which answers for the engine in force (F6).

#ifdef EDVR_HAVE_VERSION_HEADER
#include "edvr_version.h"
#endif
#ifndef EDVR_VERSION_STRING
#define EDVR_VERSION_STRING "unknown"
#endif

namespace edvr {

// The generated row table: every [fix], [visual] and [menu] row tagged `menu`, and every
// developer-tier key the code reads (tools/gen_settings_schema.py).
#include "menu_schema.inc"

namespace {

constexpr int kRowDefCount = static_cast<int>(sizeof(kMenuRows) / sizeof(kMenuRows[0]));

// How many rows a page shows at once; the rest scroll.
constexpr int kVisibleRows = 9;
// The fade, in and out.
constexpr uint64_t kFadeMs = 150;
// (Hold-to-repeat's timings and the tracker live in menu_keys.h now, so
// the test can step them.)
// The draw the gate follows: a panel whose export has not run within this
// long is not being seen, and the keyboard goes back to the game.
constexpr uint64_t kDrawnFreshMs = 250;
// ...and a menu that has not been drawn at all for this long after opening
// closes itself and says why.
constexpr uint64_t kNotDrawnCloseMs = 1500;
// A toast's life, and the pitch it sits below the look direction.
constexpr uint64_t kToastMs = 2500;
constexpr float    kToastPitchDeg = -12.0f;
// The Status page's live values are refreshed at this cadence while shown;
// the Monitor page's at four a second, so its digits read as a gauge and
// not a flicker.
constexpr uint64_t kStatusRefreshMs = 500;
constexpr uint64_t kMonitorRefreshMs = 250;
// R twice within this long resets a row to its shipped value.
constexpr uint64_t kResetArmMs = 3000;

enum class EntryKind { Setting, Action, Heading, PluginSetting, Approval, AimChoice };

struct Entry {
    EntryKind   kind = EntryKind::Setting;
    int         def = -1;        // index into kMenuRows for Setting
    int         action = -1;     // index into g_actions for Action
    int         pluginSetting = -1; // index into g_pluginRows.rows() for PluginSetting
    uint32_t    candidateId = 0;    // plugin manager candidate id for Approval; looked up when drawn and when activated
    const char* text = "";       // for Heading
    bool        note = false;    // a Heading drawn as a line of small text (F177's page), not as a group heading
    int         choice = -1;     // for AimChoice: the row of menu_aim_prompt.h (F177)
};

struct Page {
    const char*        name = "";
    std::vector<Entry> entries;
    int                highlight = 0;   // an entry index; never a heading when one exists
    int                scroll = 0;
    bool               status = false;    // an information page: no rows to pick
    bool               monitor = false;   // ...and this one is the performance monitor
    bool               prompt = false;    // F177: the aiming choice page, which exists only while it is up
    int                visibleRows = 0;   // rows drawn at once; 0 is kVisibleRows
};

struct Action {
    std::string  label;
    std::string  hint;
    MenuActionFn fn = nullptr;
    void*        user = nullptr;
};

static plugins::PluginRowRegistry g_pluginRows;   // the addons' rows and the queue that carries every change to them to this thread (plugin_row_registry.h)

struct RowState {
    std::string value;     // the effective value, as Config reads it
    std::string snapshot;  // restart rows: the value at launch
    bool        pending = false;
    bool        auditNoted = false;
    EditGeneration edits;  // protect the optimistic value until the latest edit's write completes (menu_edit_hold.h)
    // A hotkey row: the Elite bindings the same press also triggers, as the last
    // check found them (hotkey_capture.h). Zero is clear or not yet checked.
    int         clashCount = 0;
    char        clashList[160] = "";
};

// The keys a typed value can be built from: the digits (top row and the
// numeric pad), the letters, and the punctuation a value in this ini can
// contain -- a decimal point, a minus, a comma for a list, a space, and
// Backspace. Nothing else is admitted, so a stray key cannot corrupt a
// value, and the gate keeps every one of them from the game meanwhile.
struct EditKey {
    int  vk;
    char plain;    // the character it types, or 0 for Backspace
    char shifted;  // what Shift makes of it, when that differs
};
constexpr EditKey kEditKeys[] = {
    {'0', '0', ')'}, {'1', '1', '!'}, {'2', '2', '@'}, {'3', '3', '#'}, {'4', '4', '$'},
    {'5', '5', '%'}, {'6', '6', '^'}, {'7', '7', '&'}, {'8', '8', '*'}, {'9', '9', '('},
    {VK_NUMPAD0, '0', '0'}, {VK_NUMPAD1, '1', '1'}, {VK_NUMPAD2, '2', '2'},
    {VK_NUMPAD3, '3', '3'}, {VK_NUMPAD4, '4', '4'}, {VK_NUMPAD5, '5', '5'},
    {VK_NUMPAD6, '6', '6'}, {VK_NUMPAD7, '7', '7'}, {VK_NUMPAD8, '8', '8'},
    {VK_NUMPAD9, '9', '9'}, {VK_DECIMAL, '.', '.'}, {VK_SUBTRACT, '-', '-'},
    {'A', 'a', 'A'}, {'B', 'b', 'B'}, {'C', 'c', 'C'}, {'D', 'd', 'D'}, {'E', 'e', 'E'},
    {'F', 'f', 'F'}, {'G', 'g', 'G'}, {'H', 'h', 'H'}, {'I', 'i', 'I'}, {'J', 'j', 'J'},
    {'K', 'k', 'K'}, {'L', 'l', 'L'}, {'M', 'm', 'M'}, {'N', 'n', 'N'}, {'O', 'o', 'O'},
    {'P', 'p', 'P'}, {'Q', 'q', 'Q'}, {'R', 'r', 'R'}, {'S', 's', 'S'}, {'T', 't', 'T'},
    {'U', 'u', 'U'}, {'V', 'v', 'V'}, {'W', 'w', 'W'}, {'X', 'x', 'X'}, {'Y', 'y', 'Y'},
    {'Z', 'z', 'Z'},
    {VK_OEM_PERIOD, '.', '>'}, {VK_OEM_MINUS, '-', '_'}, {VK_OEM_COMMA, ',', '<'},
    {VK_SPACE, ' ', ' '}, {VK_BACK, 0, 0},
};
constexpr int kEditKeyCount = static_cast<int>(sizeof(kEditKeys) / sizeof(kEditKeys[0]));
// A typed value is never longer than this: the longest thing in the ini is
// a key name, and the row has to show it.
constexpr size_t kEditMax = 40;

struct State {
    bool configured = false;
    Hotkey summon;
    std::string summonName;
    bool privateWanted = true;
    bool developer = false;
    bool toasts = true;
    bool noticesOn = true;   // menu.toasts, read in both profiles: whether menuShowNotice shows a notice (VR's toast, flat's screen card)
    float distance = 1.4f;
    float curve = 0.2f;
    float textDeg = 1.1f;
    float widthDeg = 30.0f;
    int   idleSeconds = 0;
    int   aimMode = 2;   // 0 head, 1 keys, 2 both
    // The tooltip beside the highlighted row: how long a row must be held
    // before it appears, 0 for never. The row it is showing, when it is up.
    float    tooltipDelayS = 1.5f;
    uint64_t highlightSinceMs = 0;
    bool     tooltipUp = false;
    bool     tooltipsWere = true;    // to notice a live change of shape
    uint32_t flatOutSized[2] = {0, 0};  // the output size the flat menu's raster was last sized for (sizeContent)
    bool     tipWidthNoted = false;
    int      tooltipScroll = 0;      // lines of the tooltip's body scrolled past
    uint64_t tickMs = 0;

    bool  open = false;
    bool  escapeDown = false;   // the Escape tracker (menuEscapeAction): the flat open seeds it from the raw key, the VR open leaves it
    bool  flatKeysReadyShown = false;
    bool  flatNativeScaleShown = false;
    // The flat panel's settings warning (flat_elite_settings.h): Elite's graphics files, read
    // when the menu opens and when they change; whether the warning is up and the words it
    // was built from (a change of either rebuilds the raster and is logged, at most
    // kFlatWarnLogMax times a session).
    FlatSettingsWatcher flatSettings;
    bool        flatSettingsForce = false;
    bool        flatWarnActive = false;
    std::string flatWarnKey;
    // The conditions the words were built from (structure admission, a render size that does not fit, EDVR's TAA above the
    // output, with the measured sizes): set with the key, which carries all of it, so the panel and the log say what the key says.
    FlatWarningCause flatWarnCause;
    // A cause that differs from the one on show waits kFlatWarnHoldMs before it replaces it (flat_elite_settings.h, FlatWarnHold);
    // each hold that starts is logged, at most kFlatWarnHeldLogMax times a session.
    FlatWarnHold flatWarnHold;
    int         flatWarnHeldLogged = 0;
    int         flatWarnLogged = 0;
    // The graphics-wrapper note (flat_wrapper_note.h): said once in the log when it is first drawn.
    bool        flatWrapperNoteLogged = false;
    // visual.star_glow's Bloom hint (star_glow_bloom.h): Elite's Bloom option, read when the setting rises above 100, moves while it is there, and when a menu
    // opens while it is there (star_glow_bloom_reader.h). The config generation last looked at makes the per-frame tick one compare.
    sgb::Watch  starGlowBloom;
    uint32_t    starGlowBloomGen = 0;
    bool        starGlowBloomGenSeen = false;
    // Elite's Supersampling below 1.0 in VR (vr_supersample_notice.h, design section 83): the headset toast is said once a
    // session, the Status line and the settings pages' note whenever vScreen has measured it. Never in a flat session.
    bool        vrSupersamplingToasted = false;
    // Elite's terrain checkerboard rendering in VR (terrain_checkerboard_notice.h, design section 84): the published version that
    // last toasted, 0 for never. The toast is said once per RAISE of the option, so it follows the file and can be said again.
    uint32_t    terrainCheckerboardToasted = 0;
    // Parallel projection left on for a canted Pimax (parallel_projection_notice.h, docs/canted-projection.md): decided once a menu session,
    // at the first tick that holds the eye poses and the headset's names. The notice is the toast (said then) and the Status page's hint.
    // The latch belongs to the session nativeMenuSessionId names, so a close or a new session starts it again.
    ppn::SessionLatch parallelProjection;
    float alpha = 0.0f;
    uint64_t openedMs = 0;
    uint64_t lastInputMs = 0;
    uint64_t lastTickMs = 0;
    float anchor[12] = {};
    bool  anchorValid = false;

    std::vector<Page> pages;
    int  page = 0;
    bool contentDirty = true;
    bool developerBuilt = false;

    // The graphics provider publishes the live OpenXR view bounds after the
    // native session starts.  Keep the last coherent snapshot so the menu
    // can preview a restart value without constructing a runtime of its own.
    EdvrNativeRenderSizing renderSizing{};
    bool renderSizingAvailable = false;

    KeyRepeat keys[12];
    bool shiftHeld = false;
    MenuPadNavigation padNavigation;
    int padIndex = -1;
    bool padReady = false;
    bool padReadyNoted = false;

    // Elite's own panel keys as aliases of the menu's actions (menu_keys.h
    // holds the rules; docs/settings-menu.md, "Your Elite keys"). The raw
    // answers are cached so a hotkey.menu change re-resolves without a
    // file read; one tracker per adopted alias, its vk copied from the
    // table. The aliases are never Hotkey bindings.
    EliteKeySlots  aliasSlots[kMenuUiElementCount] = {};
    MenuAliasTable aliases = {};
    KeyRepeat      aliasKeys[kMenuAliasMax];
    // 0 never read, 1 read off, 2 no files, 3 read but nothing adopted,
    // 4 adopted.
    uint8_t aliasSource = 0;
    bool    readGameBindings = true;      // hotkey.read_game_bindings as last configured
    bool    aliasesLiveShown = false;     // what the last raster's legend assumed; a change marks contentDirty
    bool    sharedWarnShown = false;      // whether the last raster carried KEYS SHARED WITH THE GAME; same
    bool    aliasHeldBackNoted = false;   // the held-back line, once per session
    bool    flatFooterShortNoted = false; // the flat footer fell back to the short restart wording (logged once)
    int     footerLogged = 0;            // the footer's measured widths, at most four per session
    std::string footerLoggedText;         // ...and the last footer they were logged for

    // Typing a value (a number, or a free string): the row being typed
    // into, the buffer, and the caret's blink. Enter opens and commits,
    // Escape cancels, Backspace deletes.
    int         editEntry = -1;      // an entry index on the current page, or -1
    int         editDef = -1;
    std::string editBuf;
    bool        editBad = false;     // the buffer is out of bounds or not a number
    KeyRepeat   editKeys[kEditKeyCount];

    // Capturing a hotkey (hotkey_capture.h; docs/settings-menu.md, "Hotkeys
    // page"): Enter on a hotkey row waits for the NEXT key, pad button or HOTAS
    // button and makes it the value. While it waits the menu's own navigation is
    // suspended -- every key is the capture's, so binding Up or Enter cannot also
    // move the highlight -- and Escape cancels it instead of closing the menu.
    // The note is what the row (short) and the footer (long) say afterwards.
    HotkeyCapture capture;
    int           captureEntry = -1;      // an entry index on the current page, or -1
    int           captureDef = -1;
    int           noteDef = -1;
    uint64_t      noteUntilMs = 0;
    std::string   noteRow;                // fits the value column
    std::string   noteFooter;             // fits the footer's second line
    bool          clashStale = true;      // Elite's bindings changed (or have not been read) since the last check
    uint32_t      registeredSig = 0;      // the live hotkey registry, to notice a rebind elsewhere

    bool aimParked = false;
    int  aimSameCount = 0;
    int  aimLast = -1;

    uint32_t lastDrawn = 0;
    uint64_t lastDrawnMs = 0;
    bool     notDrawnNoted = false;
    bool     noConsumerNoted = false;
    bool     noPoseNoted = false;
    bool     pollRequest = false;
    bool     reconcileAfterPoll = false;   // successful saves need a row refresh even if a poll already read the file before completion

    // Toasts: queued texts, and the one on screen.
    std::vector<std::string> toastQueue;
    bool     toastUp = false;
    float    toastAlpha = 0.0f;
    uint64_t toastUntilMs = 0;
    std::string toastText;

    // menuShowNotice in the flat profile, which draws no toasts: the notice is the panel's raster at a toast's size, composited in the
    // upper left corner while it is up (the machine is ScreenNoticeState, menu_policy.h, kept apart from the VR toast path: it queues while the
    // menu is open and shows only once its own raster is the live one, which the toast's fade does not). The queue keeps a notice raised while
    // the menu is open until it closes (flat_notice_queue.h).
    edvr::FlatNoticeQueue flatNotice;
    edvr::ScreenNoticeState screenNotice;

    // The head-locked readout (menu.fps_overlay, VR only), shown while the menu is
    // down: re-anchored to the head every frame, re-rasterised twice a
    // second.
    bool     overlay = false;   // menu.fps_overlay is compact or detailed
    FpsOverlayMode overlayMode = FpsOverlayMode::Off;
    // The flat monitor panel (menu_panel.h, the monitor slot; design doc, 2026-11-16 and 2026-11-19): its key (hotkey.monitor_panel, flat only), whether it is
    // up (session state, never written), what it shows (menu.monitor_panel_view, a setting, so it is kept), the machine that composites it only once a raster
    // built since it was raised is live (on the monitor slot's own serial), the output size its raster was built for, and its refresh clock.
    Hotkey      monitorKey;
    std::string monitorKeyName;
    bool        monitorPanelOpen = false;
    MonitorPanelView monitorView = MonitorPanelView::Full;
    ScreenReadoutState monitorPanel;
    uint32_t    monitorSized[2] = {0, 0};
    uint64_t    monitorTextMs = 0;
    bool     overlayLock = false;
    float    overlayYaw = 0.0f;
    float    overlayPitch = -16.0f;
    bool     overlayUp = false;
    float    overlayAlpha = 0.0f;
    uint64_t overlayTextMs = 0;
    std::string overlayText;
    float    overlayTextDeg = 0.0f;
    // The menu-embedded copy's own refresh clock (menu.fps_overlay_lock).
    // Kept apart from overlayTextMs: the floating readout's own block runs
    // first each tick and, on its own cadence, resets that field to "now"
    // before this one's check ever sees it due -- a shared field starved
    // the embedded copy's refresh outright (found 2026-09-25).
    uint64_t menuOverlayTextMs = 0;

    // Restart bookkeeping.
    bool snapshotTaken = false;
    std::string lastWrite;
    std::vector<std::string> menuWroteDotted;  // one-shot suppression of outside-edit toasts

    // F177: the aiming choice at start (menu_aim_prompt.h). The two settings it reads are cached at each configure, the rest is the page's own life.
    bool     aimPromptKeyOn = true;        // menu.aim_choice_prompt
    bool     nativeOnFootKeyOn = true;     // fix.native_on_foot
    bool     aimPromptUp = false;          // the page is the one on screen
    bool     aimPromptWide = false;        // its card is still on screen (it stays through the fade-out, so the geometry and the raster agree)
    bool     aimPromptShown = false;       // it opened once this session: never again
    bool     aimPromptPicked = false;      // a choice was made, so the close says so and not "later"
    bool     aimPromptNoted = false;       // the "not shown" reason was said
    bool     aimPromptGaveUp = false;      // the open failed kRetryMax times with the door ready
    int      aimPromptReturnPage = 0;      // the page the menu showed before it
    int      aimPromptFailedWithDoor = 0;  // open attempts that failed with the door ready (F190: a try without the door is waiting, never counted)
    uint64_t aimPromptNextTryMs = 0;
    aimprompt::Door aimPromptDoor;         // F190: when the door was first ready in this stretch of the VR profile (cleared at a profile switch); the page opens 2 s after
    bool     aimPromptAfterSwitch = false; // F190: this stretch of the VR profile began with a live switch from flat, so the shown line says so

    // The reset-to-shipped arm.
    int      resetArmedEntry = -1;
    uint64_t resetArmedMs = 0;

    uint64_t statusRefreshMs = 0;
    uint32_t markers = 0;
};

State g_s;
std::vector<Action> g_actions;
RowState g_rows[kRowDefCount > 0 ? kRowDefCount : 1];

FaultBudget g_budget("menuTick", 6);

// ---------------------------------------------------------------------------
// Values

std::string dottedOf(const MenuRowDef& d) {
    return std::string(d.section) + "." + d.key;
}

bool menuRowControlsPages(const MenuRowDef& d) {
    // The DLSS preset, DittoSR's rows and the XeSS Frame Generation rows come and go with these choices.
    return strcmp(d.section, "fix") == 0 &&
        (strcmp(d.key, "temporal_aa") == 0 || strcmp(d.key, "xess_frame_generation") == 0);
}

std::string rowValue(const MenuRowDef& d) {
    if (runtimeFlatProfile() && strcmp(d.section, "fix") == 0 &&
        strcmp(d.key, "temporal_aa") == 0)
        return Config::get().requestedTemporalMode();
    const std::string key = dottedOf(d);
    const std::string value = Config::get().getString(key.c_str(), d.shipped);
    if (key == "fix.nvidia_reflex") return native_reflex::modeWord(native_reflex::parseMode(value));
    return value;
}

bool flatDlssSelected() {
    for (int i = 0; i < kRowDefCount; ++i)
        if (strcmp(kMenuRows[i].section, "fix") == 0 &&
            strcmp(kMenuRows[i].key, "temporal_aa") == 0)
            return _stricmp(g_rows[i].value.c_str(), "dlss") == 0 ||
                   _stricmp(g_rows[i].value.c_str(), "dlaa") == 0;
    return false;
}

bool boolOf(const std::string& v, bool def) {
    std::string s = v;
    for (char& c : s) c = static_cast<char>(tolower(static_cast<unsigned char>(c)));
    if (s == "1" || s == "true" || s == "yes" || s == "on") return true;
    if (s == "0" || s == "false" || s == "no" || s == "off") return false;
    return def;
}

// on/off in the file's own dialect, so a toggle written from the menu looks
// like the line the user (or the ini) already had.
std::string boolWord(bool on, const std::string& current) {
    std::string s = current;
    for (char& c : s) c = static_cast<char>(tolower(static_cast<unsigned char>(c)));
    if (s == "1" || s == "0") return on ? "1" : "0";
    if (s == "true" || s == "false") return on ? "true" : "false";
    if (s == "yes" || s == "no") return on ? "yes" : "no";
    return on ? "on" : "off";
}

// What a step or a typed value writes into the file (menu_schema.h): 0.30 -> 0.3, 1.00 -> 1.0.
std::string formatNumber(double v, int precision) { return menuFileNumber(v, precision); }

bool isOpenxrRenderScaleRow(const MenuRowDef& d) {
    return strcmp(d.section, "fix") == 0 &&
           strcmp(d.key, "openxr_resolution") == 0;
}

// fix.temporal_aa_model (the DLSS preset row): NVIDIA's reconstruction
// model, which only DLSS and DLAA read (temporal_mode.h). The performance
// page omits it until one of those is the Anti-aliasing choice (aaDependentRowHidden).
// A copy that is still on the page dims and stops responding, as a backstop.
bool isDlssPresetRow(const MenuRowDef& d) {
    return strcmp(d.section, "fix") == 0 && strcmp(d.key, "temporal_aa_model") == 0;
}

bool dlssPresetDisabled() {
    if (runtimeFlatProfile()) return !flatDlssSelected();
    return temporalEngineFor(Config::get().getString("fix.temporal_aa", "off")) !=
           TemporalEngine::Nvidia;
}

bool isNvidiaLowLatencyRow(const MenuRowDef& d) {
    return strcmp(d.section, "fix") == 0 && strcmp(d.key, "nvidia_reflex") == 0;
}

// fix.render_sharpness (the Sharpening row). VR sharpens whatever it submits,
// so there its row never dims. The flat profile sharpens the temporal pass's
// output (flat_sharpen.h), so with anti-aliasing off there is nothing for it
// to act on: the row stays on the panel, dimmed, and stops responding, the way
// the DLSS preset row does under a mode that does not read it.
bool isSharpenRow(const MenuRowDef& d) {
    return strcmp(d.section, "fix") == 0 && strcmp(d.key, "render_sharpness") == 0;
}

bool sharpenRowDisabled() {
    return flatSharpenRowDim(runtimeFlatProfile(),
                             temporalModeEnabled(Config::get().requestedTemporalMode()));
}

// fix.hud_antialiasing (the HUD Anti-Aliasing row, 2026-10-24 on the flat panel; on VR's Performance page too since 2026-11-03). It smooths the UI layer, which is
// live only while fix.ui_quality is not off AND the profile's own anti-aliasing is on (flat_ui_layer.cpp for flat, ui_layer.cpp's uiLayerConfigure for VR), so with
// either off the row stays on the page, dimmed, and stops responding. UI quality is read as the layer reads it (uiQualityParse, the shipped 100 for a missing line)
// and the anti-aliasing as the running profile reads it (flat: the flat mode, requestedTemporalMode; VR: fix.temporal_aa), live, every time the page is drawn or a
// row is touched. The hint and the refused step name the cause that applies: UI quality first when it is off, else the anti-aliasing.
bool isHudAntiAliasingRow(const MenuRowDef& d) {
    return strcmp(d.section, "fix") == 0 && strcmp(d.key, "hud_antialiasing") == 0;
}

bool hudAntiAliasingUiQualityOn() {
    const std::string quality = Config::get().getString("fix.ui_quality", "100");
    return uiQualityParse(quality.c_str(), nullptr) > 0.0f;
}

bool hudAntiAliasingModeOn() {
    return runtimeFlatProfile() ? temporalModeEnabledFor(Config::get().requestedTemporalMode(), true)
                                : temporalModeEnabledFor(Config::get().getString("fix.temporal_aa", "off"), false);
}

bool hudAntiAliasingRowDisabled() {
    return hudAntiAliasingRowDim(hudAntiAliasingUiQualityOn(), hudAntiAliasingModeOn());
}

const char* hudAntiAliasingHint() {
    return hudAntiAliasingUiQualityOn() ? "Needs anti-aliasing: turn it on to use this." : "Needs UI quality: turn it on to use this.";
}

const char* hudAntiAliasingRefusal() {
    return hudAntiAliasingUiQualityOn() ? "HUD Anti-Aliasing is inactive: turn anti-aliasing on first."
                                        : "HUD Anti-Aliasing is inactive: turn UI quality on above first.";
}

// fix.xess_frame_generation and fix.xess_generated_frames (the XeSS Frame Generation and XeSS-FG frames rows, flat Performance tab only, 2026-11-12). The page
// omits both until Anti-aliasing is XeSS-SR, and omits the frames row until Frame generation is on. A copy still on the page dims and refuses a change. The
// mode is the value the panel shows (shownValue), live; the rows are flat only, so a VR menu never has them.
bool isXessFgToggleRow(const MenuRowDef& d) {
    return strcmp(d.section, "fix") == 0 && strcmp(d.key, "xess_frame_generation") == 0;
}

// menu.fps_overlay: a file that still says on or off (a switch until 2026-11) is shown, and stepped from, as compact or off.
bool isFpsOverlayRow(const MenuRowDef& d) {
    return strcmp(d.section, "menu") == 0 && strcmp(d.key, "fps_overlay") == 0;
}

bool isXessFgFramesRow(const MenuRowDef& d) {
    return strcmp(d.section, "fix") == 0 && strcmp(d.key, "xess_generated_frames") == 0;
}

// Both read the value the panel shows (g_rows), as flatDlssSelected does, not Config: an F8 change is shown at once but reaches Config only with the reload after
// the worker's write, so reading Config dimmed the rows one change late (2026-11-12).
const std::string& shownValue(const char* section, const char* key) {
    static const std::string none;
    for (int i = 0; i < kRowDefCount; ++i)
        if (strcmp(kMenuRows[i].section, section) == 0 && strcmp(kMenuRows[i].key, key) == 0) return g_rows[i].value;
    return none;
}

bool isDustAppearanceRow(const MenuRowDef& d) {
    return strcmp(d.section, "fix") == 0 &&
           (strcmp(d.key, "normal_space_dust_gain") == 0 || strcmp(d.key, "normal_space_dust_offset_copy") == 0);
}

const char* dustAppearanceDisabledHint() {
    // Follow the menu's pending values so the row reacts in the same frame as a settings edit.
    const bool flat = runtimeFlatProfile();
    const bool dustOn = flat || shownValue("fix", "normal_space_dust") != "off";
    const bool qualityOn = uiQualityParse(shownValue("fix", "ui_quality").c_str(), nullptr) > 0.0f;
    const bool aaOn = temporalModeEnabledFor(shownValue("fix", "temporal_aa"), flat);
    return normalSpaceDustDisabledHint(dustOn, qualityOn, aaOn);
}

bool dustAppearanceRowRefused(const MenuRowDef& d) {
    const char* hint = isDustAppearanceRow(d) ? dustAppearanceDisabledHint() : nullptr;
    if (!hint) return false;
    g_s.lastWrite = hint;
    g_s.contentDirty = true;
    return true;
}

bool flatAntiAliasingIsXess() { return _stricmp(shownValue("fix", "temporal_aa").c_str(), "xess") == 0; }

// fix.dittosr_sharpness, fix.dittosr_frame_weight, fix.dittosr_anti_shimmer and fix.dittosr_sharpen. The performance page
// omits them until Anti-aliasing is DittoSR. The mode is the value the panel shows, so they appear on the same change
// that selects DittoSR, before the ini write reaches Config. A copy still on the page dims and stops responding.
bool isDittoRow(const MenuRowDef& d) {
    return strcmp(d.section, "fix") == 0 &&
           (strcmp(d.key, "dittosr_sharpness") == 0 || strcmp(d.key, "dittosr_frame_weight") == 0 ||
            strcmp(d.key, "dittosr_anti_shimmer") == 0 || strcmp(d.key, "dittosr_sharpen") == 0);
}

// The DittoSR filter row shows the older ini words (cas, rcas) as the choice they now mean.
bool isDittoSharpenRow(const MenuRowDef& d) {
    return strcmp(d.section, "fix") == 0 && strcmp(d.key, "dittosr_sharpen") == 0;
}

bool antiAliasingIsDitto() { return _stricmp(shownValue("fix", "temporal_aa").c_str(), "dittosr") == 0; }

bool dittoRowDisabled() { return !antiAliasingIsDitto(); }

const char* dittoRowHint() { return "Choose DittoSR above to use this."; }

const char* dittoRowRefusal(const MenuRowDef& d) {
    static char text[120];
    snprintf(text, sizeof(text), "%s is inactive: choose DittoSR above first.", d.label);
    return text;
}

bool dittoRowRefused(const MenuRowDef& d, const char** why) {
    if (!isDittoRow(d) || !dittoRowDisabled()) return false;
    *why = dittoRowRefusal(d);
    return true;
}

bool xessFgToggleOn() { return boolOf(shownValue("fix", "xess_frame_generation"), false); }

bool xessFgToggleRowDisabled() { return xessFgToggleRowDim(runtimeFlatProfile(), flatAntiAliasingIsXess()); }

bool xessFgFramesRowDisabled() { return xessFgFramesRowDim(runtimeFlatProfile(), flatAntiAliasingIsXess(), xessFgToggleOn()); }

// The highlighted dimmed row's hint, and the line a refused change leaves: the AA mode comes first, because turning the toggle on does nothing without it.
const char* xessFgDimHint(bool framesRow) {
    if (xessFgToggleRowDisabled()) return "Needs XeSS anti-aliasing: choose XeSS above to use this.";
    return framesRow ? "Needs XeSS Frame Generation: turn it on above to use this." : "";
}

const char* xessFgRefusal(bool framesRow) {
    const char* row = framesRow ? "XeSS-FG frames" : "Frame generation";
    static char text[120];
    if (xessFgToggleRowDisabled())
        snprintf(text, sizeof(text), "%s is inactive: choose XeSS anti-aliasing above first.", row);
    else
        snprintf(text, sizeof(text), "%s is inactive: turn XeSS Frame Generation on above first.", row);
    return text;
}

// A change to either row refused for its dim, or false.
bool xessFgRowRefused(const MenuRowDef& d, const char** why) {
    const bool toggle = isXessFgToggleRow(d), frames = isXessFgFramesRow(d);
    if (!(toggle && xessFgToggleRowDisabled()) && !(frames && xessFgFramesRowDisabled())) return false;
    *why = xessFgRefusal(frames);
    return true;
}

// The toggle is on but frame generation is not running: either it was never tried this session (it takes effect at the next launch), or it
// was tried and failed or stopped (xessFgProblem), which a restart alone will not fix. The second wins.
bool xessFgNeedsRestart() { return xessFgToggleOn() && (!xessFgBridged() || xessFgProblem() != nullptr); }

// The toggle is on, but exclusive fullscreen holds frame generation off until the game is windowed again. Not after a
// fault (xessFgProblem): the plain swap chain can be in exclusive fullscreen too, and windowing it brings nothing back.
bool xessFgPausedByFullscreen() { return xessFgExclusiveFullscreen() && xessFgToggleOn() && xessFgProblem() == nullptr; }

// advanced.xess_fg_debug_view: the XeSS-FG debug view row of the flat Debug tab.
// Dimmed while the view cannot act (xessFgDebugViewUnavailable says why, and the highlighted row's hint repeats it). A change is not refused: the
// value is stored, and the log says why it does nothing. In exclusive fullscreen XeSS-FG generates no frame, so a view that is not off is paused.
bool isXessFgDebugViewRow(const MenuRowDef& d) {
    return strcmp(d.section, "advanced") == 0 && strcmp(d.key, "xess_fg_debug_view") == 0;
}

bool xessFgDebugViewRowDisabled() { return runtimeFlatProfile() && xessFgDebugViewUnavailable() != nullptr; }

const char* xessFgDebugViewHint() {
    static char text[200];
    const char* why = xessFgDebugViewUnavailable();
    snprintf(text, sizeof(text), "Not available: %s. Details in the EDVR log.", why ? why : "unknown");
    return text;
}

bool xessFgDebugViewPaused() {
    fgdebug::View view = fgdebug::View::Off;
    fgdebug::parseView(shownValue("advanced", "xess_fg_debug_view").c_str(), &view);   // read as the runtime reads it: unknown text is off
    // As xessFgPausedByFullscreen: with frame generation turned off, windowing the game would not bring the view back either.
    return xessFgExclusiveFullscreen() && xessFgToggleOn() && view != fgdebug::View::Off;
}

const char* xessFgRestartHint() {
    static char text[200];
    if (const char* problem = xessFgProblem()) {
        snprintf(text, sizeof(text), "Not running: %s. Details in the EDVR log.", problem);
        return text;
    }
    return "Takes effect at the next game start.";
}

// The rows that only sometimes need a restart (menu_restart.h: the table and the rule), judged from the state the menu shows now and the runtime's own
// answers. Judged afresh each time rather than stored: the bridge's state and the shown values are what the answer depends on, and a stored flag would
// go stale when either moves. The launch value of the Anti-aliasing row is its snapshot (takeSnapshot).
RestartState rowConditionalState(int def) {
    const MenuRowDef& d = kMenuRows[def];
    if (!conditionalRestartFor(d.section, d.key)) return RestartState::NotPending;
    RestartInput in;
    in.flatProfile = runtimeFlatProfile();
    in.aaIsXess = flatAntiAliasingIsXess();
    in.fgOn = xessFgToggleOn();
    in.bridged = xessFgBridged();
    in.problemPresent = xessFgProblem() != nullptr;
    for (int i = 0; i < kRowDefCount; ++i) {
        if (strcmp(kMenuRows[i].section, "fix") == 0 && strcmp(kMenuRows[i].key, "temporal_aa") == 0) {
            in.aaChangedSinceLaunch = g_rows[i].value != g_rows[i].snapshot;
            break;
        }
    }
    return conditionalRestartState(in, d.section, d.key);
}

// A row waits for a restart: its own `restart` setting changed since launch, or its condition says so.
bool rowWaiting(int def) { return g_rows[def].pending || rowConditionalState(def) == RestartState::PendingRestart; }


// visual.star_glow (the Star glow row). It strengthens the halo of Elite's own bloom, so with Elite's Bloom option off it changes nothing, and the
// menus say so (star_glow_bloom.h: the flat panel's Visual tab as a note under the rows, the VR menu as the hint line while this row is highlighted).
// The row is never dimmed for it: a dimmed row stops responding, and the setting is still the player's to make. Matched by key, so the hint follows
// the row wherever it is drawn (`menu visual` since 2026-10-27: the flat Visual tab and VR's Visual page both draw it).
static_assert(sgb::kStockPercent == kStarGlowStock, "the hint's threshold is the setting's stock value");
bool isStarGlowRow(const MenuRowDef& d) {
    return strcmp(d.section, "visual") == 0 && strcmp(d.key, "star_glow") == 0;
}

// visual.cockpit_glass_dirt and visual.cockpit_glass_lights (the Legacy glass dirt and Legacy glass lights rows, both menus' Visual page, directly under Cockpit glass). Only the legacy canopy
// shader draws that dirt, so with visual.cockpit_glass = odyssey the rows stay on the page, dimmed, and stop responding to steps, typing and reset, the way the Sharpening row does with the
// anti-aliasing off. The look is read as the glass reads it (parseLook: anything but "legacy" is odyssey), live, every time the page is drawn or a row is touched.
bool isCockpitGlassDirtRow(const MenuRowDef& d) {
    return strcmp(d.section, "visual") == 0 && (strcmp(d.key, "cockpit_glass_dirt") == 0 || strcmp(d.key, "cockpit_glass_lights") == 0);
}

bool cockpitGlassDirtRowDisabled() {
    return cockpit_glass::dirtRowDim(cockpit_glass::parseLook(Config::get().getString("visual.cockpit_glass", "odyssey").c_str(), nullptr));
}

const char* cockpitGlassDirtHint() { return "Needs Cockpit glass set to Legacy: choose it above to use this."; }

const char* cockpitGlassDirtRefusal() { return "This row is inactive: set Cockpit glass to Legacy above first."; }

// fix.station_window_distance (the Window 3D distance row, directly under Optimized stations on the flat panel's Performance tab). It is part of that setting, so with the setting
// off the row stays on the page, dimmed, and stops responding, the way the Legacy glass dirt row does. Read as the station reads it: anything but "off" is on.
bool isStationWindowDistanceRow(const MenuRowDef& d) {
    return strcmp(d.section, "fix") == 0 && strcmp(d.key, "station_window_distance") == 0;
}

bool stationWindowDistanceRowDisabled() { return Config::get().getString("fix.optimized_stations", "on") == "off"; }

const char* stationWindowDistanceHint() { return "Needs Optimized stations: turn it on above to use this."; }

// fix.skip_rooms_behind_doors (the Skip rooms behind doors row, under Window 3D distance on the flat panel's Performance tab): part of Optimized stations too, so dimmed and
// refused the same way while that is off.
bool isRoomsBehindDoorsRow(const MenuRowDef& d) { return strcmp(d.section, "fix") == 0 && strcmp(d.key, "skip_rooms_behind_doors") == 0; }

const char* roomsBehindDoorsRefusal() { return "Skip closed rooms is inactive: turn Optimized stations on above first."; }

const char* stationWindowDistanceRefusal() { return "Window 3D distance is inactive: turn Optimized stations on above first."; }

// The on-foot panel's width: "auto", or a width in pixels -- never a list, so
// this is not a headset row despite living beside one in the ini. The height
// is not a setting any more; it is derived from whichever width applies.
bool isVscreenResolutionRow(const MenuRowDef& d) {
    return strcmp(d.section, "fix") == 0 && strcmp(d.key, "vscreen_res_width") == 0;
}

constexpr uint32_t kVscreenWidthLo = 640, kVscreenWidthHi = 8192;

// "auto" (any case), or digits within the panel patch's own sane range --
// vscreen_res.cpp refuses outside it anyway, so a value this rejects would
// only be refused later with a less specific message.
bool parseVscreenWidth(const std::string& text, uint32_t* out) {
    std::string v = text;
    while (!v.empty() && v.front() == ' ') v.erase(v.begin());
    while (!v.empty() && v.back() == ' ') v.pop_back();
    if (_stricmp(v.c_str(), "auto") == 0) {
        if (out) *out = 0;
        return true;
    }
    if (v.empty() || v.size() > 5) return false;
    uint32_t value = 0;
    for (char c : v) {
        if (c < '0' || c > '9') return false;
        value = value * 10 + static_cast<uint32_t>(c - '0');
    }
    if (value < kVscreenWidthLo || value > kVscreenWidthHi) return false;
    if (out) *out = value;
    return true;
}

bool coherentNativeRenderSizing(const EdvrNativeRenderSizing& sizing) {
    if (sizing.size != sizeof(sizing) ||
        sizing.version != EDVR_NATIVE_RENDER_SIZING_VERSION_1 ||
        sizing.valid != 1 || sizing.generation == 0 ||
        !std::isfinite(sizing.requestedScale) ||
        !std::isfinite(sizing.effectiveScale) || sizing.reserved != 0) {
        return false;
    }
    const float expected = edvr::native_render::effectiveScale(
        sizing.requestedScale, sizing.eyes, 2);
    if (std::fabs(expected - sizing.effectiveScale) > 0.0001f) return false;
    for (unsigned eye = 0; eye < 2; ++eye) {
        const EdvrNativeRenderViewBounds& bounds = sizing.eyes[eye];
        if (!bounds.originalWidth || !bounds.originalHeight ||
            !bounds.maxWidth || !bounds.maxHeight ||
            bounds.originalWidth > bounds.maxWidth ||
            bounds.originalHeight > bounds.maxHeight ||
            !sizing.activeWidth[eye] || !sizing.activeHeight[eye] ||
            sizing.activeWidth[eye] > bounds.maxWidth ||
            sizing.activeHeight[eye] > bounds.maxHeight) {
            return false;
        }
        if (sizing.activeWidth[eye] != edvr::native_render::scaledDimension(
                bounds.originalWidth, bounds.maxWidth, sizing.effectiveScale) ||
            sizing.activeHeight[eye] != edvr::native_render::scaledDimension(
                bounds.originalHeight, bounds.maxHeight, sizing.effectiveScale)) {
            return false;
        }
    }
    return true;
}

bool readNativeRenderSizing(EdvrNativeRenderSizing* out) {
    if (!out) return false;
    EdvrNativeRenderSizing candidate{};
    if (!edvrQueryNativeRenderSizing(EDVR_NATIVE_RENDER_SIZING_VERSION_1,
                                     sizeof(candidate), &candidate) ||
        !coherentNativeRenderSizing(candidate)) {
        return false;
    }
    *out = candidate;
    return true;
}

// The shared formatter, so the label, the hint, the tooltip and the
// graphics log cannot disagree on 180 versus 180.0.
std::string percentText(float scale) {
    return edvr::native_render::formatPercent(scale * 100.0f) + "%";
}

std::string dimensionsText(uint32_t w, uint32_t h) {
    char text[32];
    snprintf(text, sizeof(text), "%ux%u", w, h);
    return text;
}

std::string megapixelsText(uint32_t w, uint32_t h) {
    char text[32];
    snprintf(text, sizeof(text), "%.1f MP", edvr::native_render::megapixels(w, h));
    return text;
}

std::string eyeDimensions(const EdvrNativeRenderSizing& sizing, float scale) {
    const float effective = edvr::native_render::effectiveScale(
        scale, sizing.eyes, 2);
    const uint32_t width[2] = {
        edvr::native_render::scaledDimension(sizing.eyes[0].originalWidth,
                                             sizing.eyes[0].maxWidth, effective),
        edvr::native_render::scaledDimension(sizing.eyes[1].originalWidth,
                                             sizing.eyes[1].maxWidth, effective)};
    const uint32_t height[2] = {
        edvr::native_render::scaledDimension(sizing.eyes[0].originalHeight,
                                             sizing.eyes[0].maxHeight, effective),
        edvr::native_render::scaledDimension(sizing.eyes[1].originalHeight,
                                             sizing.eyes[1].maxHeight, effective)};
    char text[96];
    if (width[0] == width[1] && height[0] == height[1]) {
        snprintf(text, sizeof(text), "%ux%u", width[0], height[0]);
    } else {
        snprintf(text, sizeof(text), "L%ux%u R%ux%u", width[0], height[0],
                 width[1], height[1]);
    }
    return text;
}

// ---------------------------------------------------------------------------
// fix.openxr_resolution: a list of per-headset widths, of which the row shows
// only the worn headset's (docs/openxr-resolution-per-headset-2026-09-14.md,
// "Menu"). Everything below reads the sizing and the labels LIVE rather than
// from s.renderSizing: that snapshot is refreshed only while the menu is open,
// and two of the sites (the reload badge and its audit line) run with it
// closed.

// The worn headset: its tokens and eye 0's recommendation, when the sizing
// is coherent and the last query's labels are valid. False before the first
// query and after the host closes, which the Status page shows as `unknown`.
bool currentHeadset(std::string* rt, std::string* sys, uint32_t* w, uint32_t* h,
                    EdvrNativeRenderSizing* sizingOut = nullptr,
                    NativeRenderLabels* labelsOut = nullptr) {
    EdvrNativeRenderSizing sizing{};
    NativeRenderLabels labels{};
    if (!readNativeRenderSizing(&sizing) || !nativeRenderLabels(&labels)) return false;
    if (rt) *rt = labels.runtimeToken;
    if (sys) *sys = labels.systemToken;
    if (w) *w = sizing.eyes[0].originalWidth;
    if (h) *h = sizing.eyes[0].originalHeight;
    if (sizingOut) *sizingOut = sizing;
    if (labelsOut) *labelsOut = labels;
    return true;
}

// What one on-disk value means for the worn headset, computed once so the
// label, the value column, the hint, the tooltip, the badge, the step and
// the log line all derive from the same numbers. The scale chain is the
// host's own: clampScale (0.25..2.0) then effectiveScale (the runtime's
// maximum over both eyes and both axes) then scaledDimension.
struct ResolutionView {
    bool        headset = false;   // sizing coherent and labels valid
    std::string rt, sys, key;      // the worn tokens and rt/sys
    NativeRenderLabels labels{};
    EdvrNativeRenderSizing sizing{};
    edvr::native_render::ResolutionEntry entries[edvr::native_render::kResolutionEntryMax];
    size_t      entryCount = 0;
    uint32_t    matched = 0;       // 0 none, 1 runtime/system, 2 runtime-only
    uint32_t    entryWidth = 0;    // the matched entry's width, 0 when none
    uint32_t    width = 0;         // resolved: the entry's, else the recommendation
    float       asked = 1.0f;      // width / recommendation, unclamped
    float       requested = 1.0f;  // clampScale(asked)
    float       effective = 1.0f;  // after the runtime cap
    uint32_t    afterW[2] = {};    // per eye, after a restart
    uint32_t    afterH[2] = {};
    int         clamp = 0;         // 0 none, 1 capped at 200%, -1 floored at 25%, 2 runtime cap
};

ResolutionView resolutionView(const std::string& value) {
    using namespace edvr::native_render;
    ResolutionView v;
    v.headset = currentHeadset(&v.rt, &v.sys, nullptr, nullptr, &v.sizing, &v.labels);
    v.entryCount = parseResolutionEntries(value.c_str(), v.entries, nullptr);
    if (!v.headset) return v;
    v.key = headsetKey(v.rt, v.sys);
    v.entryWidth = resolveResolutionWidth(v.entries, v.entryCount, v.rt, v.sys, &v.matched);
    const uint32_t rec = v.sizing.eyes[0].originalWidth;
    v.width = v.entryWidth ? v.entryWidth : rec;
    v.asked = widthToScale(v.width, rec);
    v.requested = clampScale(v.asked);
    v.effective = effectiveScale(v.requested, v.sizing.eyes, 2);
    for (unsigned eye = 0; eye < 2; ++eye) {
        v.afterW[eye] = scaledDimension(v.sizing.eyes[eye].originalWidth,
                                        v.sizing.eyes[eye].maxWidth, v.effective);
        v.afterH[eye] = scaledDimension(v.sizing.eyes[eye].originalHeight,
                                        v.sizing.eyes[eye].maxHeight, v.effective);
    }
    // The runtime's cap is named first: it binds whatever the 2x clamp did.
    if (v.effective + 0.0005f < v.requested) v.clamp = 2;
    else if (v.asked > EDVR_NATIVE_RENDER_SCALE_MAXIMUM + 0.0005f) v.clamp = 1;
    else if (v.asked < EDVR_NATIVE_RENDER_SCALE_MINIMUM - 0.0005f) v.clamp = -1;
    return v;
}

// The width the on-disk value gives the worn headset: the matched entry's,
// else the recommendation; 0 with no headset.
uint32_t resolvedWidth(const std::string& value, uint32_t* matched = nullptr) {
    const ResolutionView v = resolutionView(value);
    if (matched) *matched = v.matched;
    return v.headset ? v.width : 0;
}

// The restart badge for this row: whether the width the on-disk value would
// build differs from the width the host DID build for this VR start, as an
// integer compare of the same arithmetic. A typed width above 2x resolves
// to the same active width as 2x and badges nothing; a canonicalising
// rewrite of the list, or a hand edit to another headset's entry, badges
// nothing either. With no coherent sizing no restart is known to be needed.
bool renderScaleRowPending(const std::string& value) {
    const ResolutionView v = resolutionView(value);
    return v.headset && v.afterW[0] != v.sizing.activeWidth[0];
}

// Whether an entry keyed on the WORN key exists for R to remove: the exact
// runtime/system entry, or -- when the system token is empty, so the worn
// key is the runtime alone -- the runtime-only entry the menu itself wrote
// for this headset (matched 2 with no system). A runtime-only fallback under
// a non-empty system token is another key's entry and is left alone. (One rule,
// kept as its own function: the resolution row is the only per-headset row now,
// but the field-of-view trims had a row that asked the same question.)
bool wornEntryRemovable(bool headset, uint32_t matched, const std::string& sys) {
    return headset && (matched == 1 || (matched == 2 && sys.empty()));
}

bool resolutionEntryRemovable(const ResolutionView& v) {
    return wornEntryRemovable(v.headset, v.matched, v.sys);
}

bool sameEyes(const ResolutionView& v) {
    return v.afterW[0] == v.afterW[1] && v.afterH[0] == v.afterH[1] &&
           v.sizing.activeWidth[0] == v.sizing.activeWidth[1] &&
           v.sizing.activeHeight[0] == v.sizing.activeHeight[1];
}

std::string activeDimensions(const EdvrNativeRenderSizing& sizing) {
    if (sizing.activeWidth[0] == sizing.activeWidth[1] &&
        sizing.activeHeight[0] == sizing.activeHeight[1]) {
        return dimensionsText(sizing.activeWidth[0], sizing.activeHeight[0]);
    }
    return "L" + dimensionsText(sizing.activeWidth[0], sizing.activeHeight[0]) + " R" +
           dimensionsText(sizing.activeWidth[1], sizing.activeHeight[1]);
}

// "(11.6 MP, 180%)", or with the clamp that applied: "(11.6 MP, 200% cap)",
// "(0.2 MP, 25% floor)", "(66.2 MP, runtime cap 164.5%)".
std::string afterRestartFacts(const ResolutionView& v) {
    std::string p = "(" + megapixelsText(v.afterW[0], v.afterH[0]) + ", ";
    if (v.clamp == 2) p += "runtime cap " + percentText(v.effective);
    else if (v.clamp == 1) p += "200% cap";
    else if (v.clamp == -1) p += "25% floor";
    else p += percentText(v.effective);
    return p + ")";
}

std::string openxrResolutionLabel(const ResolutionView& v) {
    if (!v.headset) return "Per eye resolution";
    char text[48];
    snprintf(text, sizeof(text), "Per eye resolution %u px", v.width);
    return text;
}

std::string openxrResolutionValue(const ResolutionView& v) {
    if (!v.headset) return "unavailable";
    const std::string dimensions = eyeDimensions(v.sizing, v.requested);
    // The value column carries pixels. Distinct eyes are expanded in the
    // always-visible selected-row hint; keep the explicitly labelled left
    // eye here so neither number is clipped by the fixed-width column.
    const size_t rightEye = dimensions.find(" R");
    return dimensions.substr(0, rightEye);
}

// Why the row has no headset to key on. On the native path the host has
// not published its sizing yet (the per-tick refresh picks it up within a
// second of VR init, so "a moment" is honest); off the native path no
// query ever runs and the key is inert for the whole session, which is
// said plainly so nobody there waits, retries or hunts for a publish that
// never comes. nativeMenuActive() is the predicate the Status page's
// Runtime line already uses.
constexpr const char* kNoHeadsetSizing = "No headset sizing published yet; try again in a moment.";
constexpr const char* kNotNativeWrite = "not written: native OpenXR only";
const char* noHeadsetWriteText() { return nativeMenuActive() ? kNoHeadsetSizing : kNotNativeWrite; }

// The two-line hint under the rows. When the eyes differ the megapixels and
// percent move to the tooltip and the hint keeps the L/R form, because the
// longest distinct-eye hint already fills the box (measured 2026-09-14).
std::string openxrResolutionHint(const ResolutionView& v) {
    if (!v.headset) {
        return nativeMenuActive() ? "Headset sizing not published yet. Changes apply after a game restart."
                                  : "Native OpenXR only; this runtime ignores it.";
    }
    const uint32_t recW = v.sizing.eyes[0].originalWidth, recH = v.sizing.eyes[0].originalHeight;
    std::string hint;
    if (!v.entryWidth) {
        hint = "Not set for this headset: 100% = ";
        if (sameEyes(v)) {
            hint += dimensionsText(recW, recH) + " (" + megapixelsText(recW, recH) + ")";
            // Only after an entry was removed on a rig still running it:
            // the fresh case has nothing running but 100%. (Measured
            // 2026-09-14: two lines at 16384x16384; the distinct-eye form
            // with this clause would be three, so it leaves it to the
            // tooltip.)
            if (v.afterW[0] != v.sizing.activeWidth[0]) hint += ". Active: " + activeDimensions(v.sizing);
        } else {
            hint += eyeDimensions(v.sizing, 1.0f);
        }
        return hint + " / eye.";
    }
    hint = "After restart: ";
    if (sameEyes(v)) {
        hint += dimensionsText(v.afterW[0], v.afterH[0]) + " " + afterRestartFacts(v);
    } else {
        hint += eyeDimensions(v.sizing, v.requested);
    }
    return hint + ". Active: " + activeDimensions(v.sizing) + " / eye.";
}

// The tooltip's facts line, in place of the Text default (no range,
// `Shipped (empty)`).
const char* openxrResolutionFacts() {
    return "Range: a quarter to twice the recommended width, within runtime limits.  "
           "Shipped 100% (no entry).  Applies after a game restart.";
}

// "Saved for: " and the list, for a per-headset row's tooltip: at most four
// entries, so the ini prose after them is not pushed out of the 1024-byte
// popup (the log line carries the whole list). The entry in effect for the
// worn headset -- the exact key, or the runtime-only fallback -- is marked,
// and is always among the four shown: past the fourth it takes the last slot,
// so its marker cannot be hidden behind `and N more`. With an empty system
// token the runtime-only entry IS this headset's own (the key is the runtime
// alone), so it is not called a fallback.
std::string savedForText(const edvr::native_render::HeadsetEntry* entries, size_t count,
                         bool headset, const std::string& rt, const std::string& sys,
                         uint32_t matched, uint32_t value) {
    std::string body = "\nSaved for: ";
    if (!count || !entries) return body + "none.";
    size_t matchedAt = count;
    for (size_t i = 0; i < count && matchedAt == count; ++i) {
        const edvr::native_render::HeadsetEntry& e = entries[i];
        if (headset && e.runtime == rt && e.value == value &&
            ((matched == 1 && e.system == sys) || (matched == 2 && e.system.empty()))) {
            matchedAt = i;
        }
    }
    const size_t shown = (std::min)(count, static_cast<size_t>(4));
    for (size_t i = 0; i < shown; ++i) {
        const size_t at = (i + 1 == shown && matchedAt >= shown) ? matchedAt : i;
        if (i) body += ", ";
        body += edvr::native_render::formatHeadsetEntry(entries[at]);
        if (at == matchedAt) {
            body += (matched == 2 && !sys.empty()) ? " (this headset, runtime-only)"
                                                   : " (this headset)";
        }
    }
    if (count > shown) {
        char more[64];
        snprintf(more, sizeof(more), " and %u more (see %s)",
                 static_cast<unsigned>(count - shown), Config::get().iniName());
        body += more;
    }
    return body + ".";
}

// The tooltip's body: the headset, the recommendation, the after-restart and
// active sizes, what Elite actually submits against what it was given, and
// the saved entries.
std::string openxrResolutionTooltip(const ResolutionView& v) {
    using namespace edvr::native_render;
    std::string body;
    if (!v.headset) {
        body = nativeMenuActive() ? "This headset: unknown (no headset sizing published yet)."
                                  : "This headset: not read (native OpenXR only; this runtime ignores the key).";
    } else {
        const uint32_t recW = v.sizing.eyes[0].originalWidth, recH = v.sizing.eyes[0].originalHeight;
        body = "This headset: " + v.key + " (" + v.labels.runtimeName + ", ";
        body += v.sys.empty() ? std::string("runtime reported no system name)")
                              : std::string(v.labels.systemName) + ")";
        body += ". Runtime recommends " + dimensionsText(recW, recH) + " per eye (" +
                megapixelsText(recW, recH) + "); 100% is that, not the panel.";
        char digits[16];
        snprintf(digits, sizeof(digits), "%u", v.width);
        if (!v.entryWidth) {
            body += "\nAfter restart: no entry, 100% = " + eyeDimensions(v.sizing, 1.0f) +
                    " per eye (" + megapixelsText(recW, recH) + ").";
        } else {
            body += std::string("\nAfter restart: ") + digits + " wide";
            if (v.matched == 2) body += " (runtime-only entry " + v.rt + ":" + digits + ")";
            body += " = " + eyeDimensions(v.sizing, v.requested) + " per eye " + afterRestartFacts(v) + ".";
        }
        body += "\nActive: " + activeDimensions(v.sizing) + ".";
        // What Elite submits, against the size it was GIVEN (the active size).
        uint32_t ew = 0, eh = 0;
        if (eyeTextureSize(&ew, &eh) && ew && v.sizing.activeWidth[0]) {
            char line[120];
            snprintf(line, sizeof(line), "\nElite submits %ux%u (x%.2f of the active size).", ew, eh,
                     static_cast<double>(ew) / static_cast<double>(v.sizing.activeWidth[0]));
            body += line;
        }
    }
    body += savedForText(v.entries, v.entryCount, v.headset, v.rt, v.sys, v.matched,
                         v.entryWidth);
    return body;
}

// One Left/Right step: 100 px, on the grid of round hundreds (Sean's
// choice, 2026-09-15; the earlier 5%-of-recommendation grid gave 88 px on
// the Quest 3 and 248 on the Pimax and never landed on a number anyone
// would type). A press moves to the ADJACENT hundred in the direction
// pressed (3283 -> 3300 or 3200; the 1824 recommendation -> 1900 or 1800),
// `mult` hundreds with Shift, and the result is clamped to a quarter..twice
// the recommendation and to the effective cap over both eyes and both axes
// (the height can bind before maxWidth does). A press never moves against
// its own direction: Right from a width already above the clamp leaves it
// alone rather than writing the lower clamped value.
constexpr uint32_t kResolutionStep = 100;
uint32_t steppedResolution(const ResolutionView& v, int dir, int mult) {
    const uint32_t rec = v.sizing.eyes[0].originalWidth;
    const double count = static_cast<double>(mult > 0 ? mult : 1);
    const double pos = static_cast<double>(v.width) / kResolutionStep;
    const double target = dir > 0 ? std::floor(pos) + count : std::ceil(pos) - count;
    double snapped = target * kResolutionStep;
    const double lo = std::ceil(rec * 0.25);
    double hi = rec * 2.0;
    const uint32_t cap = edvr::native_render::effectiveWidthCap(v.sizing.eyes);
    if (cap && cap < hi) hi = cap;
    if (snapped < lo) snapped = lo;
    if (snapped > hi) snapped = hi;
    if (snapped < 1.0) snapped = 1.0;
    if (snapped > edvr::native_render::kResolutionWidthMax) snapped = edvr::native_render::kResolutionWidthMax;
    if (dir > 0 && snapped < v.width) return v.width;
    if (dir < 0 && snapped > v.width) return v.width;
    return static_cast<uint32_t>(snapped);
}

// A typed width for this row: digits only, 1..16384.
bool parseTypedWidth(const std::string& text, uint32_t* out) {
    std::string digits = text;
    while (!digits.empty() && digits.front() == ' ') digits.erase(digits.begin());
    while (!digits.empty() && digits.back() == ' ') digits.pop_back();
    if (digits.empty() || digits.size() > 5) return false;
    uint32_t width = 0;
    for (char c : digits) {
        if (c < '0' || c > '9') return false;
        width = width * 10 + static_cast<uint32_t>(c - '0');
    }
    if (width < 1 || width > edvr::native_render::kResolutionWidthMax) return false;
    if (out) *out = width;
    return true;
}

// Names the settings file this process read (Config::iniName), never a literal one.
std::string eightHeadsetsText() {
    return std::string("Eight headsets saved; remove one in ") + Config::get().iniName() + " first.";
}
// A runtime whose name has no ASCII letter or digit yields an empty runtime
// token, which the grammar cannot key an entry on (mergeHeadsetEntry refuses
// it); said as such rather than as a full list.
constexpr const char* kNoRuntimeToken = "not written: the runtime's name yields no key";

// Whether a row that needs a restart has an on-disk value the running game
// does not have. The resolution row is compared on the WORN headset's width,
// never as text: a hand edit to another headset's entry, or a canonicalising
// rewrite of the list, changes nothing here and must badge nothing.
bool rowPending(const MenuRowDef& d, const std::string& value, const std::string& snapshot) {
    if (isOpenxrRenderScaleRow(d)) return renderScaleRowPending(value);
    return value != snapshot;
}

// (A number row's step is menuStepOf in menu_schema.h: the row's own `step` -- 0.01 m for an eye trim, 10 ms for the smoothing -- else the range in about
// twenty steps rounded to 1, 2 or 5 times a power of ten.)

struct ChoiceItem {
    std::string value;
    std::string label;
    bool disabled = false;   // a choice this machine cannot make (XeSS-FG frames above the GPU's maximum): skipped by stepping, listed as "(not supported)"
};

const char* nvidiaLabel() {
    if (runtimeFlatProfile()) return flatRuntimeNativeScale() ? "DLAA" : "DLSS";
    float quality = 0.0f;
    deviceHookHmdQuality(&quality);
    return temporalNvidiaLabel(quality);
}

// The adapter the game device was created on, read once per device. Unknown until that read: DLSS and FSR 4.1
// stay out of the list rather than being offered on a GPU that has not been named yet.
edvr::TemporalGpu g_menuGpu = edvr::TemporalGpu::Unknown;
ID3D11Device* g_menuGpuDevice = nullptr;

bool processIsWine() {
    const HMODULE ntdll = GetModuleHandleW(L"ntdll.dll");
    return ntdll && GetProcAddress(ntdll, "wine_get_version") != nullptr;
}

const char* temporalGpuName(edvr::TemporalGpu gpu) {
    switch (gpu) {
        case edvr::TemporalGpu::Nvidia: return "NVIDIA";
        case edvr::TemporalGpu::Amd: return "AMD";
        case edvr::TemporalGpu::Other: return "other";
        default: return "unknown";
    }
}

edvr::TemporalGpu temporalGpuOfDevice(ID3D11Device* dev, uint32_t* vendorOut, uint32_t* deviceOut) {
    if (vendorOut) *vendorOut = 0;
    if (deviceOut) *deviceOut = 0;
    if (!dev) return edvr::TemporalGpu::Unknown;
    IDXGIDevice* dxgi = nullptr;
    if (FAILED(dev->QueryInterface(__uuidof(IDXGIDevice), reinterpret_cast<void**>(&dxgi))) || !dxgi)
        return edvr::TemporalGpu::Unknown;
    IDXGIAdapter* adapter = nullptr;
    edvr::TemporalGpu gpu = edvr::TemporalGpu::Unknown;
    if (SUCCEEDED(dxgi->GetAdapter(&adapter)) && adapter) {
        DXGI_ADAPTER_DESC desc{};
        if (SUCCEEDED(adapter->GetDesc(&desc))) {
            if (vendorOut) *vendorOut = desc.VendorId;
            if (deviceOut) *deviceOut = desc.DeviceId;
            gpu = edvr::temporalGpuFromAdapter(desc.VendorId, desc.DeviceId, desc.Description, processIsWine());
        }
        adapter->Release();
    }
    dxgi->Release();
    return gpu;
}

void noteMenuGpu(ID3D11Device* dev) {
    if (dev == g_menuGpuDevice && g_menuGpuDevice) return;
    uint32_t vendor = 0, device = 0;
    const edvr::TemporalGpu next = temporalGpuOfDevice(dev, &vendor, &device);
    const bool changed = next != g_menuGpu || dev != g_menuGpuDevice;
    g_menuGpuDevice = dev;
    g_menuGpu = next;
    if (!changed) return;
    g_s.contentDirty = true;
    if (!dev) return;
    Log::get().note("performance menu: adapter vendor=0x%04X device=0x%04X is %s; Anti-aliasing lists %s%s",
                    vendor, device, temporalGpuName(next),
                    next == edvr::TemporalGpu::Nvidia ? "DLSS/DLAA" : "no DLSS",
                    next == edvr::TemporalGpu::Amd ? " and FSR 4.1" : ", no FSR 4.1");
}

bool temporalAaRow(const MenuRowDef& d) {
    return strcmp(d.section, "fix") == 0 && strcmp(d.key, "temporal_aa") == 0;
}

// Saving the first enabled choice must not require starting Reflex while Off.
// Adapter/profile eligibility is passive; driver proof is shown separately.
bool nvidiaLowLatencyChoiceOffered() {
    return runtimeVrProfile() && g_menuGpu == edvr::TemporalGpu::Nvidia;
}

std::vector<ChoiceItem> choicesOf(const MenuRowDef& d) {
    std::vector<ChoiceItem> out;
    const bool unavailableNvidiaLowLatency = isNvidiaLowLatencyRow(d) && !nvidiaLowLatencyChoiceOffered();
    std::string packed(d.choices);
    size_t pos = 0;
    while (pos <= packed.size()) {
        size_t bar = packed.find('|', pos);
        if (bar == std::string::npos) bar = packed.size();
        std::string item = packed.substr(pos, bar - pos);
        if (!item.empty()) {
            ChoiceItem c;
            const size_t eq = item.find('=');
            if (eq != std::string::npos) {
                c.value = item.substr(0, eq);
                c.label = item.substr(eq + 1);
            } else {
                c.value = item;
                c.label = item;
            }
            if (temporalAaRow(d) && c.value == "dlss") {
                c.label = nvidiaLabel();
            }
            if (runtimeFlatProfile() && temporalAaRow(d)) {
                if (c.value == "off") c.label = "Off";
                else if (c.value == "on") c.label = "TAA";
                else if (c.value == "dlss") c.label = nvidiaLabel();
                else if (c.value == "fsr") c.label = "FSR3";
                else if (c.value == "fsr4") c.label = "FSR4";
            }
            // XeSS-FG frames: an option above what the GPU can generate (xessFgMaxGeneratedFrames, 0 while unknown = all enabled) is disabled.
            if (isXessFgFramesRow(d)) c.disabled = !xessFgFramesOptionEnabled(atoi(c.value.c_str()), xessFgMaxGeneratedFrames());
            // DLSS/DLAA on an NVIDIA adapter, FSR 4.1 on an AMD adapter. A disabled choice is skipped by stepping and left
            // out of the choice list. The stored value still displays, so an ini that already names one keeps its label.
            if (temporalAaRow(d) && !edvr::temporalAaChoiceOffered(c.value.c_str(), g_menuGpu)) c.disabled = true;
            if (unavailableNvidiaLowLatency && c.value != "off") c.disabled = true;
            out.push_back(c);
        }
        pos = bar + 1;
    }
    return out;
}

// A two-way choice where one side is "leave the game alone" reads better as
// a switch than as a word to cycle: on is the fix, off is stock. The
// installer's own rule (settings_view.cpp's twoChoiceToggle), so the two
// settings windows agree about which rows are switches. The value written
// is still the choice string; only the control changes.
bool twoChoiceSwitch(const MenuRowDef& d, std::string* onValue, std::string* offValue) {
    if (d.kind != MenuKind::Choice) return false;
    const std::vector<ChoiceItem> items = choicesOf(d);
    if (items.size() != 2) return false;
    int off = -1;
    for (int i = 0; i < 2; ++i) {
        if (items[i].value == "stock" || items[i].value == "off") off = i;
    }
    if (off < 0) return false;
    if (onValue) *onValue = items[1 - off].value;
    if (offValue) *offValue = items[off].value;
    return true;
}

// What a switch is SET to, in the file's own word -- suppressed when the
// word would only repeat the switch (a plain on/off pair), kept when it
// would not (on writes "steady", off writes "stock").
std::string switchWord(const MenuRowDef& d, const std::string& value) {
    std::string on, off;
    if (!twoChoiceSwitch(d, &on, &off)) return std::string();
    if (on == "on" && off == "off") return std::string();
    const std::string current = _stricmp(value.c_str(), on.c_str()) == 0 ? on : off;
    for (const ChoiceItem& c : choicesOf(d)) {
        if (_stricmp(c.value.c_str(), current.c_str()) == 0) return c.label;
    }
    return current;
}

std::string displayValue(const MenuRowDef& d, const std::string& v) {
    if (strcmp(d.section, "fix") == 0 && strcmp(d.key, "temporal_aa") == 0 && _stricmp(v.c_str(), "dlaa") == 0) {
        return "DLAA"; // explicit legacy 1:1 mode, even below HMD Quality 1
    }
    switch (d.kind) {
        case MenuKind::Toggle:
            return boolOf(v, boolOf(d.shipped, false)) ? "on" : "off";
        case MenuKind::Number:
            // menu_schema.h: "+0.15 m", "0 ms (exact)", "30%", or the plain number.
            return menuFormatNumber(d, atof(v.c_str()));
        case MenuKind::Choice: {
            if (isFpsOverlayRow(d)) {
                const char* word = fpsOverlayWord(parseFpsOverlay(v.c_str()));
                for (const ChoiceItem& c : choicesOf(d)) {
                    if (_stricmp(c.value.c_str(), word) == 0) return c.label;
                }
            }
            if (isHudAntiAliasingRow(d)) {
                const char* word = hudAaName(hudAaParse(v.c_str()));
                for (const ChoiceItem& c : choicesOf(d)) {
                    if (_stricmp(c.value.c_str(), word) == 0) return c.label;
                }
            }
            if (isDittoSharpenRow(d)) {
                const char* word = dittoSharpenWord(dittoSharpenModeFromText(v.c_str()));
                for (const ChoiceItem& c : choicesOf(d)) {
                    if (_stricmp(c.value.c_str(), word) == 0) return c.label;
                }
            }
            // A stored value above what the GPU can generate is shown as the clamped one (the file is not rewritten).
            if (isXessFgFramesRow(d)) {
                char shown[8];
                snprintf(shown, sizeof(shown), "%d", xessFgFramesShown(atoi(v.c_str()), xessFgMaxGeneratedFrames()));
                for (const ChoiceItem& c : choicesOf(d)) {
                    if (c.value == shown) return c.label;
                }
            }
            for (const ChoiceItem& c : choicesOf(d)) {
                if (_stricmp(c.value.c_str(), v.c_str()) == 0) return c.label;
            }
            return v.empty() ? "(empty)" : v;
        }
        case MenuKind::Hotkey:
            // An empty hotkey is an unbound one.
            if (v.empty()) return "(none)";
            return v.size() > 28 ? v.substr(0, 27) + "~" : v;
        case MenuKind::Text:
        default:
            if (v.empty()) return "(empty)";
            return v.size() > 28 ? v.substr(0, 27) + "~" : v;
    }
}

// ---------------------------------------------------------------------------
// The flat panel's settings warning (flat_elite_settings.h). Shown only while a
// temporal mode is selected and the runtime has stood its work down for the shape
// of a post chain whose output copy it found, or for a render size that does not fit
// the output (flatRuntimeStructuralRefusal, which follows the stand-down and nothing
// else): a treated session, a session that is merely starting (no scene yet), and a
// loading screen see nothing.

constexpr int kFlatWarnLogMax = 24;
// The held-change lines (a cause that waits out kFlatWarnHoldMs before it replaces the one on show) are bounded on their own: a
// run of transients must not use up the budget that says what the panel showed, and the other way round.
constexpr int kFlatWarnHeldLogMax = 8;

// The flat page is the rows of menu_flat_rows.h and nothing else; a blank line and the warning's pointer (two lines at the narrowest ruler) make up the rest of
// the card. (The wrapper note, when there is one, takes what is left.) The warning's own words are on the Status page: its lines and a full warning are the card.
static_assert(static_cast<int>(kFlatPageRowCount) + 1 + 2 <= kMenuMaxLines,
              "the flat page's rows, a blank line and the warning's pointer fit the card's lines");
static_assert(kFlatStatusMaxLines + FlatSettingsWarning::kMaxLines <= kMenuMaxLines,
              "the flat Status page's lines and a full settings warning fit the card's lines");

// The selected mode as the panel names it on its Anti-aliasing row.
std::string flatModeLabel() {
    const std::string value = Config::get().requestedTemporalMode();
    for (int i = 0; i < kRowDefCount; ++i)
        if (strcmp(kMenuRows[i].section, "fix") == 0 && strcmp(kMenuRows[i].key, "temporal_aa") == 0)
            return displayValue(kMenuRows[i], value);
    return value;
}

struct FlatWarnRuler { int emPx; };
int flatWarnMeasure(const char* text, void* context) {
    return menuPanelMeasureLine(text, static_cast<FlatWarnRuler*>(context)->emPx);
}

// One tick: read Elite's files when they are wanted, and notice a change in what the
// warning would say. The files are read when the menu opens, when the warning becomes
// wanted, and then at most every couple of seconds while it is wanted or the panel is up;
// a treated session with the panel closed never touches them.
void flatWarningTick(uint64_t now) {
    State& s = g_s;
    const char* reason = "";
    bool standing = false;
    // The runtime's atomic first: a treated session pays a load and nothing else.
    const bool refusing = flatRuntimeStructuralRefusal(&reason, &standing) &&
                          temporalModeEnabled(Config::get().requestedTemporalMode());
    if (refusing || s.open || s.flatSettingsForce) {
        const bool force = s.flatSettingsForce || (refusing && !s.flatWarnActive);
        s.flatSettingsForce = false;
        if (s.flatSettings.poll(now, force)) {
            char line[512];
            flatFormatEliteSettings(line, sizeof(line), s.flatSettings.settings());
            Log::get().note("%s", line);
        }
    }
    const std::string label = refusing ? flatModeLabel() : std::string();
    // Which of the warning's conditions hold (flat_elite_settings.h, flatWarningCause). The route's key being auto means the
    // game's final copy is admitted by its structure, so a refusal is not about bloom or depth of field and those are not
    // named. A refusal for the render size says the sizes; EDVR's TAA above the output says what to set. All of it comes from
    // the runtime's own measurements (the scene's and the output's sizes at the final copy), never from Elite's settings file.
    uint32_t renderW = 0, renderH = 0, outputW = 0, outputH = 0;
    const bool sizesKnown = refusing && flatRuntimeSceneSizes(&renderW, &renderH, &outputW, &outputH);
    const bool renderSizeReason = refusing && std::strcmp(reason, flatMonoReasonName(FlatMonoReason::RenderSize)) == 0;
    const FlatWarningCause cause = flatWarningCause(refusing, refusing && flatRuntimeStructureAdmission(),
                                                    refusing && flatRuntimeTaaAboveOutput(), renderSizeReason, sizesKnown,
                                                    renderW, renderH, outputW, outputH);
    const std::string key = refusing ? flatSettingsWarningKey(label.c_str(), s.flatSettings.settings(), cause)
                                     : std::string();
    // A cause that differs from the one on show waits kFlatWarnHoldMs before it replaces it (flat_elite_settings.h, FlatWarnHold).
    // The scene's size moves only when a final copy is evaluated, at the stand-down's probe frames while stood down, so a loading
    // screen's size stood as the computed cause for one probe interval and the words flipped back and forth; a show and a hide
    // stay immediate. Asked every tick and before the comparison below, so a cause that returns to the one on show drops the
    // change that was waiting.
    if (!s.flatWarnHold.admit(refusing, s.flatWarnActive, s.flatWarnKey, key, now)) {
        if (s.flatWarnHold.began() && s.flatWarnHeldLogged < kFlatWarnHeldLogMax) {
            ++s.flatWarnHeldLogged;
            char held[360];
            flatFormatWarnHeldLog(held, sizeof(held), s.flatWarnCause, cause);
            Log::get().note("%s", held);
            if (s.flatWarnHeldLogged == kFlatWarnHeldLogMax)
                Log::get().note("flat settings warning: further held changes are not logged this session");
        }
        return;
    }
    if (refusing == s.flatWarnActive && key == s.flatWarnKey) return;
    const bool was = s.flatWarnActive;
    s.flatWarnActive = refusing;
    s.flatWarnKey = key;
    s.flatWarnCause = cause;
    s.contentDirty = true;
    if (s.flatWarnLogged >= kFlatWarnLogMax) return;
    ++s.flatWarnLogged;
    if (refusing) {
        FlatSettingsWarning w;
        flatComposeSettingsWarning(label.c_str(), s.flatSettings.settings(), 0, nullptr, nullptr, &w, cause);
        char line[900];
        flatFormatSettingsWarningLog(line, sizeof(line), was, label.c_str(), reason, standing, cause, w);
        Log::get().note("%s", line);
    } else {
        Log::get().note("flat settings warning: hidden (the work is not stood down for the shape of "
                        "a post chain now, or the mode is off)");
    }
    if (s.flatWarnLogged == kFlatWarnLogMax)
        Log::get().note("flat settings warning: further changes are not logged this session");
}

// visual.star_glow's Bloom hint (star_glow_bloom.h, star_glow_bloom_reader.h), in both profiles. Where Elite keeps its graphics files, and the game's folder for the
// stock presets, are set once with the menu.
void starGlowBloomConfigure() {
    g_s.starGlowBloom.configure(flatEliteGraphicsFolder(), executableDirectory());
}

// One tick: the setting is looked at only when the config's generation moved (a reload or a write), and the files only when it rises above 100 or moves while it is
// there. Said in the log when the setting rises and when the Bloom state changes.
void starGlowBloomTick() {
    State& s = g_s;
    const uint32_t generation = Config::get().generation();
    if (s.starGlowBloomGenSeen && generation == s.starGlowBloomGen) return;
    s.starGlowBloomGenSeen = true;
    s.starGlowBloomGen = generation;
    const int percent = starGlowPercent(Config::get());
    const int before = s.starGlowBloom.percent();
    std::string line;
    const bool said = s.starGlowBloom.noteSetting(percent, &line);
    if (said) Log::get().note("%s", line.c_str());
    if (said || percent != before) s.contentDirty = true;
}

// A menu has opened: the files are read again while the setting is above 100 (the player may have changed Elite's Bloom since), and a changed state is said.
void starGlowBloomMenuOpened() {
    std::string line;
    if (g_s.starGlowBloom.noteMenuOpened(&line)) Log::get().note("%s", line.c_str());
    g_s.contentDirty = true;
}

// ---------------------------------------------------------------------------
// The ini write (docs/settings-menu.md, "Persistence")

bool readWhole(const std::wstring& path, std::string* out) {
    HANDLE f = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
                           nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (f == INVALID_HANDLE_VALUE) return false;
    const DWORD size = GetFileSize(f, nullptr);
    if (size == INVALID_FILE_SIZE || size > (4u << 20)) {
        CloseHandle(f);
        return false;
    }
    out->resize(size);
    DWORD got = 0;
    const BOOL ok = size == 0 || ReadFile(f, &(*out)[0], size, &got, nullptr);
    CloseHandle(f);
    return ok && got == size;
}

std::string utf8Of(const std::wstring& w) {
    if (w.empty()) return std::string();
    const int need = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), static_cast<int>(w.size()),
                                         nullptr, 0, nullptr, nullptr);
    if (need <= 0) return std::string();
    std::string out(static_cast<size_t>(need), '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.c_str(), static_cast<int>(w.size()), &out[0], need,
                        nullptr, nullptr);
    return out;
}

std::wstring stampName() {
    SYSTEMTIME t{};
    GetLocalTime(&t);
    wchar_t buf[40];
    _snwprintf_s(buf, _TRUNCATE, L"%04u%02u%02u-%02u%02u%02u", t.wYear, t.wMonth, t.wDay,
                 t.wHour, t.wMinute, t.wSecond);
    return buf;
}

bool dirExistsW(const std::wstring& p) {
    const DWORD a = GetFileAttributesW(p.c_str());
    return a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY);
}

// The menu and seat memory follow the source the installer recorded.
std::wstring mirrorDir() {
    wchar_t env[MAX_PATH] = {};
    if (!GetEnvironmentVariableW(L"LOCALAPPDATA", env, MAX_PATH)) return std::wstring();
    return edvr::runtimeMirrorDirFor(env, executableDirectory(), true);
}

bool g_backedUp = false;
bool g_mirrorNoted = false;
bool g_mirrorFailNoted = false;

bool menuIniWritePairs(const std::vector<std::pair<std::string, std::string>>& pairs, std::string* err) {
    const std::wstring path = Config::get().path();
    // The file this process reads and this write replaces: edvr-flat.ini under the
    // flat profile, edvr.ini otherwise (Config::iniName names it for the messages).
    // Its own name, both for the safety copies below and for what a failure says.
    const std::string fileName = Config::get().iniName();
    const size_t leafAt = path.find_last_of(L"\\/");
    const std::wstring leaf = leafAt == std::wstring::npos ? path : path.substr(leafAt + 1);
    std::string source;
    // Re-read before every write, the settings window's 2026-08-28 lesson:
    // the file on disk is the source, never a copy cached when the panel
    // opened.
    if (!readWhole(path, &source) || source.empty()) {
        *err = fileName + " could not be read";
        return false;
    }
    const std::wstring mdir = mirrorDir();
    const bool pathInMirror =
        !mdir.empty() && _wcsicmp(path.c_str(), (mdir + L"\\" + leaf).c_str()) == 0;
    if (!g_backedUp) {
        g_backedUp = true;   // tried once; a failure must not block editing
        auto tryBackupIn = [&](const std::wstring& root) {
            if (root.empty()) return false;
            if (!dirExistsW(root) && !CreateDirectoryW(root.c_str(), nullptr) &&
                GetLastError() != ERROR_ALREADY_EXISTS)
                return false;
            const std::wstring dir = root + L"\\menu-" + stampName();
            if (!CreateDirectoryW(dir.c_str(), nullptr) && GetLastError() != ERROR_ALREADY_EXISTS)
                return false;
            return CopyFileW(path.c_str(), (dir + L"\\" + leaf).c_str(), FALSE) != FALSE;
        };
        // Prefer the per-user folder's backup subfolder when settings live there (or when the game
        // folder under Program Files is read-only to unelevated runs).
        const std::wstring userBackupRoot = mdir.empty() ? std::wstring() : mdir + L"\\backup";
        const std::wstring gameBackupRoot = executableDirectory() + L"\\edup_backup";
        if (pathInMirror) {
            if (!tryBackupIn(userBackupRoot)) tryBackupIn(gameBackupRoot);
        } else {
            if (!tryBackupIn(gameBackupRoot)) tryBackupIn(userBackupRoot);
        }
    }
    MergeReport report;
    const std::string updated = mergeIni(source, source, &source, pairs, &report);
    // Atomic, through the one writer iniedit owns (the whole new file beside the
    // old one, flushed, then one replace that is tried again while a reader has
    // the file for a moment), so config.cpp's size check never meets half a save
    // and a reload that lands between two writes cannot fail the second.
    std::wstring why;
    // Copy on write: settings read from the game folder (an install not migrated yet, another Windows user's first save,
    // a game folder under Program Files) are saved to this user's own %LOCALAPPDATA%\EDUP\<install> copy, and the
    // process reads that copy from then on. The game folder's file is left for other users and older versions.
    if (!mdir.empty() && !pathInMirror) {
        const std::wstring userPath = mdir + L"\\" + (isFlatIniName(fileName.c_str()) ? kIniNameFlatW : kIniNameVrW);
        std::wstring userWhy;
        if (writeFileAtomic(userPath, updated, &userWhy)) {
            Config::get().adoptSettingsPath(userPath);
            Log::get().note("menu: settings saved to %s, this user's own copy; the game folder's %s is left as it was.",
                            utf8Of(userPath).c_str(), utf8Of(leaf).c_str());
            return true;
        }
        if (!g_mirrorFailNoted) {
            g_mirrorFailNoted = true;
            Log::get().note("menu: this user's settings copy %s could not be written (%s); saving to %s instead.",
                            utf8Of(userPath).c_str(), utf8Of(userWhy).c_str(), utf8Of(path).c_str());
        }
    }
    if (!writeFileAtomic(path, updated, &why)) {
        *err = fileName + ": " + utf8Of(why);
        return false;
    }
    // When settings still live beside the game (portable/legacy install), refresh the mirror copy
    // outside the game folder. When settings already live in %LOCALAPPDATA%\EDUP\<install>, the
    // write above already updated the canonical per-user file directly.
    if (!mdir.empty() && !pathInMirror) {
        std::wstring mirrorWhy;
        if (writeGenerations(mdir, leaf, updated, false, &mirrorWhy)) {
            if (!g_mirrorNoted) {
                g_mirrorNoted = true;
                Log::get().note("menu: each write is mirrored to %s, the installer's copy outside "
                                "the game folder.",
                                utf8Of(mdir).c_str());
            }
        } else if (!g_mirrorFailNoted) {
            // Once: a mirror that cannot be written fails every write the same
            // way, and the menu never fails a settings change over its safety net.
            g_mirrorFailNoted = true;
            Log::get().note("menu: the mirror copy in %s could not be written: %s.",
                            utf8Of(mdir).c_str(), utf8Of(mirrorWhy).c_str());
        }
    }
    return true;
}

bool menuIniWrite(const std::string& dotted, const std::string& value, std::string* err) {
    return menuIniWritePairs({{dotted, value}}, err);
}

// THE WRITE RUNS OFF THE FRAME THREAD. The first build did the read, the
// merge, the write, the replace, the mirror copy and the backup copy on
// the render thread -- a several-millisecond hitch on every change, which
// is exactly the class of drop the Monitor page exists to attribute. Now
// the frame thread enqueues and shows the value at once; a worker does the
// I/O, serialised, coalescing repeated changes to one key while a key is
// held; and the frame thread drains the results, asking for the reload
// that applies each landed write.
struct Writer {
    std::mutex              m;
    std::condition_variable cv;
    std::thread             thread;
    bool                    started = false;
    bool                    quit = false;
    std::vector<WriteJob>   queue;
    std::vector<WriteDone>  done;
};
// Like the panel worker, this may still be joinable when Windows terminates
// the other threads before DLL detach. Do not register a thread destructor
// with the CRT; stopWriter remains the normal explicit join path.
Writer& g_writer = *new Writer;

void writerMain() {
    for (;;) {
        std::vector<WriteJob> jobs;
        {
            std::unique_lock<std::mutex> lock(g_writer.m);
            g_writer.cv.wait(lock, [] { return g_writer.quit || !g_writer.queue.empty(); });
            // A quit leaves only when the queue is empty: what was queued before it (a held edit flushed at shutdown) is still written.
            if (g_writer.queue.empty()) return;
            jobs.swap(g_writer.queue);
        }
        // Coalesce: the last value for each key is the one that matters. A job with several keys (F177) is written whole, never folded into another.
        std::vector<WriteJob> last;
        for (size_t i = 0; i < jobs.size(); ++i) {
            bool later = false;
            for (size_t j = i + 1; j < jobs.size(); ++j) {
                if (jobs[i].pairs.empty() && jobs[j].pairs.empty() && jobs[j].dotted == jobs[i].dotted) {
                    later = true;
                    break;
                }
            }
            if (!later) last.push_back(jobs[i]);
        }
        for (const WriteJob& job : last) {
            WriteDone d = runMenuWrite(job, [](const WriteJob& write, std::string* err) {
                bool ok = false;
                guarded("menu/write", [&] { ok = write.pairs.empty() ? menuIniWrite(write.dotted, write.value, err) : menuIniWritePairs(write.pairs, err); });
                return ok;
            });
            std::lock_guard<std::mutex> lock(g_writer.m);
            g_writer.done.push_back(d);
        }
    }
}

void enqueueWrite(const WriteJob& job) {
    std::lock_guard<std::mutex> lock(g_writer.m);
    if (!g_writer.started) {
        g_writer.started = true;
        g_writer.quit = false;
        g_writer.thread = std::thread(writerMain);
    }
    g_writer.queue.push_back(job);
    g_writer.cv.notify_one();
}

// HELD NUMERIC EDITS (menu_edit_hold.h). A held Left/Right on a Number row steps every 83 ms; each step is shown at once but its write waits here, and the steps of a
// quarter second are written together, and once more on release: about four config refreshes a second on the frame thread instead of about twelve. The writes below go to the same queue as every other change.
void writeHeldEdit(void*, const WriteJob& job, EditFlush) { enqueueWrite(job); }
// The burst reads as one change in the log and on the Status page: from what the file held before its first step to the value of its last.
void mergeHeldEdit(WriteJob& pending, const WriteJob& latest) {
    const std::string before = pending.before, fromValue = pending.fromValue, dropped = pending.dropped;
    pending = latest;
    pending.before = before;
    pending.fromValue = fromValue;
    pending.dropped = dropped;
}
EditCoalescer<WriteJob> g_held(&writeHeldEdit, nullptr, &mergeHeldEdit);

void stopWriter() {
    {
        std::lock_guard<std::mutex> lock(g_writer.m);
        g_writer.quit = true;
        g_writer.cv.notify_one();
    }
    if (g_writer.started && g_writer.thread.joinable()) g_writer.thread.join();
    g_writer.started = false;
}

// ---------------------------------------------------------------------------
// Pages

// DLSS preset, DittoSR's rows, and the XeSS Frame Generation rows. Omitted until their parent is the selected value.
bool menuDependentRowHidden(const MenuRowDef& d) {
    if (strcmp(d.section, "fix") != 0) return false;
    return aaDependentRowHidden(d.key, shownValue("fix", "temporal_aa").c_str(), xessFgToggleOn());
}

void addSettingRows(Page& p, MenuTier tier, const char* page, bool grouped) {
    const char* lastGroup = nullptr;
    for (int i = 0; i < kRowDefCount; ++i) {
        const MenuRowDef& d = kMenuRows[i];
        if (d.tier != tier) continue;
        if (page && _stricmp(d.page, page) != 0) continue;
        if (menuDependentRowHidden(d)) continue;
        if (grouped && d.group[0] && (!lastGroup || strcmp(lastGroup, d.group) != 0)) {
            Entry h;
            h.kind = EntryKind::Heading;
            h.text = d.group;
            p.entries.push_back(h);
            lastGroup = d.group;
        }
        Entry e;
        e.kind = EntryKind::Setting;
        e.def = i;
        p.entries.push_back(e);
    }
}

void firstSelectable(Page& p) {
    p.highlight = 0;
    for (size_t i = 0; i < p.entries.size(); ++i) {
        if (p.entries[i].kind != EntryKind::Heading) {
            p.highlight = static_cast<int>(i);
            return;
        }
    }
}

static int64_t callSettingGetterSafely(EdvrPluginSettingGetter getter, const char* key, void* userData, int64_t fallback) {
    __try {
        return getter(key, userData);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return fallback;
    }
}

static void callSettingSetterSafely(EdvrPluginSettingSetter setter, const char* key, int64_t val, void* userData) {
    __try {
        setter(key, val, userData);
    } __except (EXCEPTION_EXECUTE_HANDLER) {}
}

void stepPluginSetting(int psIdx, int dir) {
    std::lock_guard<std::recursive_mutex> lock(g_pluginRows.mutex());
    if (psIdx < 0 || psIdx >= static_cast<int>(g_pluginRows.rows().size())) return;
    auto& ps = g_pluginRows.rows()[psIdx];
    if (ps.retired) return;   // its addon is gone or faulted; the row goes at the next tick
    int64_t val = ps.cachedValue;
    if (ps.getter) {
        val = callSettingGetterSafely(ps.getter, ps.key.c_str(), ps.userData, ps.cachedValue);
    }

    if (ps.type == EDVR_PLUGIN_SETTING_BOOL) {
        val = (val == 0) ? 1 : 0;
    } else if (ps.type == EDVR_PLUGIN_SETTING_CHOICE) {
        int count = static_cast<int>(ps.choiceOptions.size());
        if (count > 0) {
            val = (val + (dir >= 0 ? 1 : count - 1)) % count;
        }
    } else if (ps.type == EDVR_PLUGIN_SETTING_INT) {
        val += dir * ps.stepValue;
        if (val < ps.minValue) val = ps.minValue;
        if (val > ps.maxValue) val = ps.maxValue;
    } else if (ps.type == EDVR_PLUGIN_SETTING_FLOAT) {
        float fval = 0.0f;
        memcpy(&fval, &val, sizeof(float));
        float fstep = 0.05f;
        memcpy(&fstep, &ps.stepValue, sizeof(float));
        if (fstep == 0.0f) fstep = 0.05f;
        float fmin = 0.0f, fmax = 1.0f;
        memcpy(&fmin, &ps.minValue, sizeof(float));
        memcpy(&fmax, &ps.maxValue, sizeof(float));
        fval += dir * fstep;
        if (fval < fmin) fval = fmin;
        if (fval > fmax) fval = fmax;
        memcpy(&val, &fval, sizeof(float));
    } else if (ps.type == EDVR_PLUGIN_SETTING_ACTION) {
        val = 1;
    }

    ps.cachedValue = val;
    if (ps.setter) {
        callSettingSetterSafely(ps.setter, ps.key.c_str(), val, ps.userData);
    }

    WriteJob job;
    job.destination = WriteDestination::PluginSetting;
    job.dotted = plugins::pluginSettingIniKey(ps.owner, ps.header, ps.key);   // the key registration reads the value back from
    if (ps.type == EDVR_PLUGIN_SETTING_BOOL) {
        job.value = (val != 0) ? "on" : "off";
    } else if (ps.type == EDVR_PLUGIN_SETTING_CHOICE) {
        if (!ps.choiceOptions.empty() && val >= 0 && val < static_cast<int64_t>(ps.choiceOptions.size())) {
            job.value = ps.choiceOptions[static_cast<size_t>(val)];
        } else {
            job.value = std::to_string(val);
        }
    } else if (ps.type == EDVR_PLUGIN_SETTING_FLOAT) {
        float fval = 0.0f;
        memcpy(&fval, &val, sizeof(float));
        char buf[32];
        snprintf(buf, sizeof(buf), "%.2f", fval);
        job.value = buf;
    } else {
        job.value = std::to_string(val);
    }
    enqueueWrite(job);
    g_s.contentDirty = true;
}

void buildPages();

// What activating an approval row does. The row holds a candidate id; a stale or already approved id
// does nothing, and the pages rebuild either way so no approval row outlives its candidate. The approval is saved to the ini only when the
// addon loaded; a failed load leaves the row in place (with its reason) for a retry. *reason, when given, receives why nothing was approved.
bool approveAddonCandidate(uint32_t id, std::string* reason = nullptr) {
    plugins::ApprovalResult r = plugins::PluginManager::instance().approveCandidate(id);
    if (r.applied) {
        WriteJob job;
        job.destination = WriteDestination::AddonApproval;
        job.dotted = "addons." + r.stem;
        job.value = r.sha256;
        enqueueWrite(job);
        Log::get().note("menu: approved addon '%s' (hash %s); saving approval to %s",
                        r.stem.c_str(), r.sha256.c_str(), Config::get().iniName());
    }
    if (reason) *reason = r.reason;
    buildPages();
    return r.applied;
}

void buildPluginsPage(Page& p) {
    // Lock order: the manager's mutex comes before g_pluginRows.mutex() (approving an addon registers its
    // settings while the manager holds its lock). So the candidates are copied here, before the settings
    // lock is taken; nothing below calls into the manager with the settings lock held.
    // While the addons are dormant (a flat session) their rows and the approval list are hidden, not deleted.
    const bool hidden = g_pluginRows.hidden();
    std::vector<plugins::CandidatePlugin> unapproved;
    if (!hidden) unapproved = plugins::PluginManager::instance().candidatesSnapshot();
    unapproved.erase(std::remove_if(unapproved.begin(), unapproved.end(),
                                    [](const plugins::CandidatePlugin& c) { return c.approved; }),
                     unapproved.end());

    std::lock_guard<std::recursive_mutex> lock(g_pluginRows.mutex());
    std::map<std::string, std::vector<int>> groups;
    for (size_t i = 0; i < g_pluginRows.rows().size() && !hidden; ++i) {
        if (g_pluginRows.rows()[i].retired) continue;   // inert, awaiting erase on the next drain: not drawn meanwhile
        groups[g_pluginRows.rows()[i].header].push_back(static_cast<int>(i));
    }

    for (const auto& kv : groups) {
        if (kv.second.empty()) continue;
        Entry h;
        h.kind = EntryKind::Heading;
        h.text = g_pluginRows.internHeading(g_pluginRows.rows()[kv.second[0]].header);   // rows move when the vector grows
        p.entries.push_back(h);

        for (int idx : kv.second) {
            Entry e;
            e.kind = EntryKind::PluginSetting;
            e.pluginSetting = idx;
            p.entries.push_back(e);
        }
    }

    if (!unapproved.empty()) {
        Entry h;
        h.kind = EntryKind::Heading;
        h.text = "Discovered Addons (Pending Approval)";
        p.entries.push_back(h);

        for (const auto& c : unapproved) {
            Entry e;
            e.kind = EntryKind::Approval;
            e.candidateId = c.id;
            p.entries.push_back(e);
        }
    }

    if (p.entries.empty()) {
        Entry h;
        h.kind = EntryKind::Heading;
        h.text = "No plugins or addons registered";
        p.entries.push_back(h);
    }
}

// F177: the Aiming choice row sits right under Look to aim on the Native on foot page. Its key is in [menu], at the end of the file, so the page's file order puts it last.
void moveRowAfter(Page& p, const char* section, const char* key, const char* afterSection, const char* afterKey) {
    auto find = [&](const char* sec, const char* k) {
        for (size_t i = 0; i < p.entries.size(); ++i) {
            const Entry& e = p.entries[i];
            if (e.kind != EntryKind::Setting) continue;
            const MenuRowDef& d = kMenuRows[e.def];
            if (strcmp(d.section, sec) == 0 && strcmp(d.key, k) == 0) return static_cast<int>(i);
        }
        return -1;
    };
    const int from = find(section, key), after = find(afterSection, afterKey);
    if (from < 0 || after < 0 || from == after + 1) return;
    const Entry moved = p.entries[from];
    p.entries.erase(p.entries.begin() + from);
    p.entries.insert(p.entries.begin() + (from < after ? after : after + 1), moved);
}

// F177: the aiming choice page (menu_aim_prompt.h): the heading, the words as lines of small text, the three rows. The row lit is the player's current setting.
Page makeAimPromptPage() {
    Page p;
    p.name = aimprompt::kPageName;
    p.prompt = true;
    p.visibleRows = aimprompt::kPageLines;
    Entry h;
    h.kind = EntryKind::Heading;
    h.text = aimprompt::kHeading;
    p.entries.push_back(h);
    for (int i = 0; i < aimprompt::kNoteCount; ++i) {
        Entry n;
        n.kind = EntryKind::Heading;
        n.note = true;
        n.text = aimprompt::kNotes[i];
        p.entries.push_back(n);
    }
    const int firstRow = static_cast<int>(p.entries.size());
    for (int c = 0; c < aimprompt::kChoiceCount; ++c) {
        Entry e;
        e.kind = EntryKind::AimChoice;
        e.choice = c;
        p.entries.push_back(e);
    }
    const bool lookOn = _stricmp(Config::get().getString("fix.native_on_foot_look_to_aim", "off").c_str(), "on") == 0;
    p.highlight = firstRow + aimprompt::highlightFor(lookOn);
    return p;
}

// The flat profile's three tabs (menu_flat_rows.h). Each walks the generated schema (edvr.ini order) and keeps the rows its table names.
// Performance: the flat settings the panel always had. The rows are the table in menu_flat_rows.h, which a rig checks
// against the flat profile's key gate: a row listed there whose key is refused fails the build instead of reading a silent 0.
void addFlatPerformanceRows(Page& p) {
    for (int i = 0; i < kRowDefCount; ++i) {
        const MenuRowDef& d = kMenuRows[i];
        if (!flatPageHasRow(d.section, d.key)) continue;
        if (menuDependentRowHidden(d)) continue;
        Entry e;
        e.kind = EntryKind::Setting;
        e.def = i;
        p.entries.push_back(e);
    }
}

// Visual (2026-10-22): the [visual] options that do something in flat, for everyone. The rows are the table in menu_flat_rows.h, kept in edvr.ini
// order whatever page their `menu` token names: Intro movie and Star glow are `menu visual`, which VR's Visual page lists too; a row only this tab
// shows would be `menu flat_visual`, a page VR builds none of. The generator fails the build for a row the table lists that the schema has no row for.
void addFlatVisualRows(Page& p) {
    for (int i = 0; i < kRowDefCount; ++i) {
        const MenuRowDef& d = kMenuRows[i];
        if (d.tier != MenuTier::Fix || !flatVisualHasRow(d.section, d.key)) continue;
        Entry e;
        e.kind = EntryKind::Setting;
        e.def = i;
        p.entries.push_back(e);
    }
}

// Debug: for bug reports, all off by default. A heading says so; the rows are the `menu debug` rows named in kFlatDebugRows.
void addFlatDebugRows(Page& p) {
    Entry h;
    h.kind = EntryKind::Heading;
    h.text = "For bug reports. All are off unless you turn them on.";
    p.entries.push_back(h);
    for (int i = 0; i < kRowDefCount; ++i) {
        const MenuRowDef& d = kMenuRows[i];
        if (d.tier != MenuTier::Fix || _stricmp(d.page, kFlatDebugPage) != 0 || !flatDebugHasRow(d.section, d.key)) continue;
        Entry e;
        e.kind = EntryKind::Setting;
        e.def = i;
        p.entries.push_back(e);
    }
}

MenuTier menuTierOf(MenuPageTier t) {
    return t == MenuPageTier::Advanced ? MenuTier::Advanced : t == MenuPageTier::Experimental ? MenuTier::Experimental : MenuTier::Fix;
}

// One page of the table (menu_pages.h): its name and its entries from its source.
// Notes on the sources, kept from the pages' own history:
//  - Mirror window (2026-10-28 as "Desktop window"; renamed F173): the `menu desktop_window` rows, no group headings, the page is the group.
//  - Native on foot (2026-10-14): the `menu native_on_foot` rows of edvr.ini, in file order; compatibility settings without that tag stay out. Grouped (F127).
//  - Visual (2026-10-27): the `menu visual` rows, under the ini's own heading blocks. The flat Visual tab is the same name and another list (kFlatVisualRows).
//  - Hotkeys: the rows the generator made from [hotkey]'s annotations; a `# ui:` row always, a `# dev:` row only with developer mode on (hotkeyPageRowsFor says which,
//    and a rig pins it; the flat page is the Fix rows whose key the flat profile reads: the Menu key and the AA comparison key). No group headings: the [hotkey] block's own title is a paragraph.
//  - Advanced: by page name, a developer hotkey row is Advanced tier too, and belongs to the Hotkeys page.
Page makePage(const MenuPageDef& d) {
    State& s = g_s;
    Page p;
    p.name = d.name;
    switch (d.source) {
        case MenuPageSource::Settings:
            addSettingRows(p, menuTierOf(d.tier), d.token, d.grouped);
            break;
        case MenuPageSource::FlatPerformance: addFlatPerformanceRows(p); break;
        case MenuPageSource::FlatVisual: addFlatVisualRows(p); break;
        case MenuPageSource::FlatDebug: addFlatDebugRows(p); break;
        case MenuPageSource::Hotkeys: {
            int rows[32];
            const int n = hotkeyPageRowsFor(kMenuRows, kRowDefCount, runtimeFlatProfile(), s.developer, rows, 32);
            for (int i = 0; i < n; ++i) {
                Entry e;
                e.kind = EntryKind::Setting;
                e.def = rows[i];
                p.entries.push_back(e);
            }
            break;
        }
        case MenuPageSource::Plugins: buildPluginsPage(p); break;
        case MenuPageSource::Monitor:
            p.status = true;
            p.monitor = true;
            return p;
        case MenuPageSource::Status:
            p.status = true;
            return p;
        case MenuPageSource::Actions:
            for (size_t i = 0; i < g_actions.size(); ++i) {
                Entry e;
                e.kind = EntryKind::Action;
                e.action = static_cast<int>(i);
                p.entries.push_back(e);
            }
            break;
    }
    if (d.post == MenuPagePost::AimChoiceAfterLookToAim) moveRowAfter(p, "menu", "aim_choice_prompt", "fix", "native_on_foot_look_to_aim");   // F177
    firstSelectable(p);
    return p;
}

void buildPages() {
    State& s = g_s;
    const int keepPage = s.page;
    // The page being read keeps its place through a rebuild. The developer
    // switch sits at the BOTTOM of the Performance page and rebuilds the
    // pages when flipped; without this the highlight jumped back to the
    // first row under the hand that had just reached the last one.
    const char* keepName = s.pages.empty() ? "" : s.pages[s.page].name;
    const int keepHighlight = s.pages.empty() ? 0 : s.pages[s.page].highlight;
    const int keepScroll = s.pages.empty() ? 0 : s.pages[s.page].scroll;
    const size_t keepCount = s.pages.empty() ? 0 : s.pages[s.page].entries.size();
    // The row under the highlight, so a parent change that adds or drops its children puts the highlight back on that row
    // rather than on the first one. -1 when the highlight is not a setting.
    int keepDef = -1;
    if (!s.pages.empty() && s.page >= 0 && s.page < static_cast<int>(s.pages.size()) &&
        keepHighlight >= 0 && keepHighlight < static_cast<int>(s.pages[s.page].entries.size()) &&
        s.pages[s.page].entries[keepHighlight].kind == EntryKind::Setting)
        keepDef = s.pages[s.page].entries[keepHighlight].def;
    s.pages.clear();
    const bool flat = runtimeFlatProfile();
    for (size_t i = 0; i < kMenuPageCount; ++i) {
        if (menuPageShown(kMenuPages[i], flat, s.developer)) s.pages.push_back(makePage(kMenuPages[i]));
    }
    s.developerBuilt = s.developer;
    // F177: while the aiming choice is up its page is the last, and the one shown.
    if (s.aimPromptUp) s.pages.push_back(makeAimPromptPage());
    s.page = s.aimPromptUp ? static_cast<int>(s.pages.size()) - 1 : keepPage < static_cast<int>(s.pages.size()) ? keepPage : 0;
    // Same page, same rows: put the highlight and the scroll back. A page
    // whose rows changed (an action registered on Instruments) starts at
    // its first row as before.
    {
        Page& p = s.pages[s.page];
        if (strcmp(p.name, keepName) == 0 && p.entries.size() == keepCount &&
            keepHighlight >= 0 && keepHighlight < static_cast<int>(p.entries.size())) {
            p.highlight = keepHighlight;
            p.scroll = keepScroll;
        } else if (strcmp(p.name, keepName) == 0 && keepDef >= 0) {
            for (size_t i = 0; i < p.entries.size(); ++i) {
                if (p.entries[i].kind == EntryKind::Setting && p.entries[i].def == keepDef) {
                    p.highlight = static_cast<int>(i);
                    break;
                }
            }
        }
    }
    s.contentDirty = true;
}

bool refreshRowValues() {
    bool parentsChanged = false;
    for (int i = 0; i < kRowDefCount; ++i) {
        RowState& r = g_rows[i];
        if (r.edits.writePending()) continue;
        const MenuRowDef& d = kMenuRows[i];
        const std::string value = rowValue(d);
        if (r.value == value) continue;
        r.value = value;
        if (menuRowControlsPages(d)) parentsChanged = true;
    }
    return parentsChanged;
}

void takeSnapshot() {
    for (int i = 0; i < kRowDefCount; ++i) {
        const MenuRowDef& d = kMenuRows[i];
        // A row of the conditional-restart table needs its launch value too (menu_restart.h).
        if (d.applies == 2 || conditionalRestartFor(d.section, d.key)) g_rows[i].snapshot = g_rows[i].value;
        g_rows[i].pending = false;
    }
    g_s.snapshotTaken = true;
}

int pendingRestartCount() {
    int n = 0;
    for (int i = 0; i < kRowDefCount; ++i) n += rowWaiting(i) ? 1 : 0;
    return n;
}

// ---------------------------------------------------------------------------
// The Status page

void statusLine(MenuContent& c, const char* left, const char* right) {
    if (c.lineCount >= kMenuMaxLines) return;
    MenuLine& l = c.lines[c.lineCount++];
    strncpy(l.left, left, sizeof(l.left) - 1);
    l.left[sizeof(l.left) - 1] = 0;
    strncpy(l.right, right, sizeof(l.right) - 1);
    l.right[sizeof(l.right) - 1] = 0;
    l.style = kMenuInfo;
    l.badge = kBadgeNone;
}

void buildFlatStatus(MenuContent& c);   // below, with the output's published size it reads

void buildStatus(MenuContent& c) {
    if (runtimeFlatProfile()) {
        buildFlatStatus(c);
        return;
    }
    char buf[200];
    snprintf(buf, sizeof(buf), "%s / game build %s", EDVR_VERSION_STRING, gameBuildVersion().c_str());
    statusLine(c, "ED-UP", buf);
    statusLine(c, "Runtime",
               nativeMenuActive() ? "native OpenXR (experimental)"
               : (glitchConsumerPresent() ? "not identified" : "no compositor consumer"));
    if (!nativeMenuActive()) {
        // Nothing else publishes a runtime kind now that the legacy OpenVR
        // proxy is gone, so the three lines below would read `unknown` for
        // the whole session and the row's refusals would promise a publish
        // that never comes; one line says why instead.
        statusLine(c, "Headset", "native OpenXR only (not in use on this runtime)");
    } else {
        // The worn headset as the native host named it: the raw names for
        // eyes, the sanitised key (at most 61 bytes, never cut) for a user
        // with edvr.ini open, and the recommendation the widths are
        // measured against. `unknown` before the first query.
        NativeRenderLabels labels{};
        EdvrNativeRenderSizing sizing{};
        if (nativeRenderLabels(&labels)) {
            if (labels.systemName[0]) {
                snprintf(buf, sizeof(buf), "%s via %s", labels.systemName, labels.runtimeName);
            } else {
                snprintf(buf, sizeof(buf), "%s (runtime reported no system name)", labels.runtimeName);
            }
            statusLine(c, "Headset", buf);
            statusLine(c, "Headset key",
                       edvr::native_render::headsetKey(labels.runtimeToken, labels.systemToken).c_str());
        } else {
            statusLine(c, "Headset", "unknown");
            statusLine(c, "Headset key", "unknown");
        }
        if (readNativeRenderSizing(&sizing)) {
            snprintf(buf, sizeof(buf), "%ux%u / eye (%.1f MP)", sizing.eyes[0].originalWidth,
                     sizing.eyes[0].originalHeight,
                     edvr::native_render::megapixels(sizing.eyes[0].originalWidth,
                                                     sizing.eyes[0].originalHeight));
        } else {
            snprintf(buf, sizeof(buf), "not published yet");
        }
        statusLine(c, "Recommended", buf);
    }
    if (nativeMenuActive()) statusLine(c, "Native effects", "Menu, temporal and sharpening connected; other effects pending");
    uint32_t ew = 0, eh = 0;
    float outer = 0.0f, inner = 0.0f;
    if (eyeTextureSize(&ew, &eh) && eyeTangents(&outer, &inner)) {
        snprintf(buf, sizeof(buf), "%ux%u, tangents %.2f/%.2f", ew, eh,
                 static_cast<double>(outer), static_cast<double>(inner));
    } else {
        snprintf(buf, sizeof(buf), "not published yet");
    }
    statusLine(c, "Eye texture", buf);
    {
        const std::string mode = Config::get().getString("fix.temporal_aa", "off");
        uint32_t n = 0, resets = 0;
        double avg = 0.0, mx = 0.0, rej = 0.0, clip = 0.0;
        uint32_t rn = 0;
        double rmx = 0.0, fullL = 0.0, fullR = 0.0;
        const bool haveFull = temporalPassDlaaFullTotals(0, &rn, &fullL, &rmx) &&
                              temporalPassDlaaFullTotals(1, &rn, &fullR, &rmx);
        // The current engine, not whichever one has a count (F6). The
        // per-eye figures above are NGX's alone, and they keep answering
        // after a live switch to fsr -- so they are shown only while NVIDIA
        // is the engine in force.
        const char* engineWord = "NVIDIA";
        bool amdEngine = false;
        const bool haveTrained =
            temporalPassTrainedTotals(&n, &avg, &mx, &resets, &engineWord, &amdEngine) && n;
        if (!amdEngine && haveFull) {
            // Per eye: the pooled figure below mixed eyes
            // into one number and called it "ms/eye", which it was not.
            size_t len = static_cast<size_t>(snprintf(buf, sizeof(buf), "%s, NVIDIA", mode.c_str()));
            if (len >= sizeof(buf)) len = sizeof(buf) - 1;
            len += static_cast<size_t>(snprintf(buf + len, sizeof(buf) - len,
                                                " L %.2f R %.2f ms", fullL, fullR));
            if (len >= sizeof(buf)) len = sizeof(buf) - 1;
        } else if (haveTrained) {
            snprintf(buf, sizeof(buf), "%s, %s %.2f ms/eye", mode.c_str(), engineWord, avg);
        } else if (temporalPassTotals(&n, &avg, &mx, &rej, &clip) && n) {
            snprintf(buf, sizeof(buf), "%s, %.2f ms/eye", mode.c_str(), avg);
        } else {
            snprintf(buf, sizeof(buf), "%s", mode.c_str());
        }
        statusLine(c, "Temporal AA", buf);
    }
    {
        // Stage 0 price report: the last CLOSED window's per-region median, stereo-pair-summed.
        // Absent until 600 pairs have run once, or a treatment/size/format/
        // setting change closed a shorter window early.
        double regionMs[3] = {};
        double otherMs = 0.0;
        uint32_t pairs = 0;
        uint32_t dropped = 0;
        if (temporalPassPriceWindow(regionMs, &otherMs, &pairs, &dropped)) {
            snprintf(buf, sizeof(buf),
                     "%u pairs, median ms prep %.2f full %.2f ui %.2f other %.2f, "
                     "%u dropped",
                     pairs, regionMs[0], regionMs[1], regionMs[2], otherMs, dropped);
            statusLine(c, "Temporal AA price", buf);
        }
    }
    {
        uint32_t n = 0;
        double avg = 0.0, mx = 0.0;
        const std::string v = Config::get().getString("fix.render_sharpness", "0.0");
        if (sharpenPassTotals(&n, &avg, &mx) && n) {
            snprintf(buf, sizeof(buf), "%s, %.2f ms/eye", v.c_str(), avg);
        } else {
            snprintf(buf, sizeof(buf), "%s", atof(v.c_str()) > 0.0 ? v.c_str() : "off");
        }
        statusLine(c, "Sharpening", buf);
    }
    {
        char line[240];
        inputGateStatusLine(line, sizeof(line));
        statusLine(c, "Keyboard", line);
    }
    {
        // Elite's panel keys the menu answers to, or why it does not. The
        // gate is never private on THIS page by design, so the held-back
        // test is the door evidence alone (inputGateGameKeyboardSeen), not
        // the alias predicate, which would read "held back" here always.
        const State& s = g_s;
        char v[64];
        if (s.aliasSource == 0) {
            snprintf(v, sizeof(v), "not read yet");
        } else if (s.aliasSource == 1) {
            snprintf(v, sizeof(v), "off (read_game_bindings)");
        } else if (s.aliasSource == 2) {
            snprintf(v, sizeof(v), "no bindings files found");
        } else if (s.aliasSource == 3) {
            snprintf(v, sizeof(v), "none adopted (see log)");
        } else if (!s.privateWanted || !inputGateGameKeyboardSeen()) {
            // The page pair follows Tab, so it works in shared mode and on
            // a rig whose game keyboard has not reached a door; only the
            // rest is off or held back.
            bool pageAdopted = false;
            for (int i = 0; i < s.aliases.count; ++i) {
                pageAdopted |= menuAliasFollowsTab(s.aliases.alias[i].nav);
            }
            if (!s.privateWanted) {
                snprintf(v, sizeof(v), "%s (keys shared)", pageAdopted ? "page keys only" : "off");
            } else {
                snprintf(v, sizeof(v), "%sheld back (see log)", pageAdopted ? "page keys only; rest " : "");
            }
        } else {
            menuAliasStatusValue(s.aliases, v, sizeof(v));
        }
        statusLine(c, "Elite keys", v);
    }
    {
        int w = 0, h = 0;
        double ms = 0.0;
        float gpu = 0.0f;
        if (menuPanelStats(&w, &h, &ms, &gpu)) {
            // The bitmap is wider than the card when the tooltip's strip is
            // in it, so say which number is which.
            const int card =
                g_s.tooltipDelayS > 0.0f ? static_cast<int>(w / kTipRatio + 0.5f) : w;
            snprintf(buf, sizeof(buf), "%dx%d bitmap (%d card), %.1f ms to draw, %.2f ms/eye GPU", w,
                     h, card, ms, static_cast<double>(gpu));
        } else {
            snprintf(buf, sizeof(buf), "no raster yet");
        }
        statusLine(c, "This panel", buf);
    }
    {
        const int n = pendingRestartCount();
        if (n == 0) {
            snprintf(buf, sizeof(buf), "none");
        } else {
            std::string names;
            for (int i = 0; i < kRowDefCount && names.size() < 50; ++i) {
                if (!rowWaiting(i)) continue;
                if (!names.empty()) names += ", ";
                names += kMenuRows[i].key;
            }
            snprintf(buf, sizeof(buf), "%d: %s", n, names.c_str());
        }
        statusLine(c, "Waiting for a restart", buf);
    }
    statusLine(c, "Last write", g_s.lastWrite.empty() ? "none this session" : g_s.lastWrite.c_str());
}

// One note line (the Monitor's small text under the gauges).
void addMonitorNote(MenuContent& c, const char* text) {
    if (c.lineCount >= kMenuMaxLines) return;
    MenuLine& l = c.lines[c.lineCount++];
    strncpy(l.left, text, sizeof(l.left) - 1);
    l.style = kMenuNote;
    l.badge = kBadgeNone;
}

// The Monitor page: fpsVR's readout from perf_monitor.h, and the frame-time
// strips underneath. The flat profile's is the rendered and the presented frame
// rate (the presented one only while the XeSS Frame Generation bridge exists),
// the slow samplers, and strips for the CPU, the rendered and the presented
// period; it has no GPU strip (nothing times the flat frame on the GPU).
void buildMonitor(MenuContent& c) {
    const bool flat = runtimeFlatProfile();
    PerfTile tiles[kMenuMaxTiles];
    const int n = flat ? perfMonitorFlatTiles(tiles, kMenuMaxTiles) : perfMonitorTiles(tiles, kMenuMaxTiles);
    for (int i = 0; i < n; ++i) {
        strncpy(c.tiles[i].caption, tiles[i].caption, sizeof(c.tiles[i].caption) - 1);
        strncpy(c.tiles[i].value, tiles[i].value, sizeof(c.tiles[i].value) - 1);
        strncpy(c.tiles[i].sub, tiles[i].sub, sizeof(c.tiles[i].sub) - 1);
    }
    c.tileCount = n;
    // Three across in flat: the card is a fraction of the screen's height (menu_flat_layout.h), so four tiles would be too narrow for their numbers.
    c.tileColumns = flat ? 3 : 4;
    if (flat) {
        // "FG stopped: <why>" or "Presented: unavailable (<why>)", only for a session with the bridge (perf_presented.h).
        PerfReadout r;
        perfMonitorReadout(&r, 0.0f);
        char note[200];
        formatBridgeNote(r, note, sizeof(note));
        if (note[0]) addMonitorNote(c, note);
    } else {
        // The local render-to-submit diagnostic is separate from SteamVR's gauges.
        char line[200];
        perfMonitorLocalGpuLine(line, sizeof(line));
        addMonitorNote(c, line);
    }
    if (nativeMenuActive()) {
        char line[240];
        perfMonitorNativeTimingLine(line, sizeof(line));
        addMonitorNote(c, line);
    }
    // One line under the gauges: the last drop and what EDVR was doing.
    {
        char line[200];
        perfMonitorLastDropLine(line, sizeof(line));
        addMonitorNote(c, line);
    }
    c.compact = true;
    c.graphCount = 0;
    const bool nativeGraphs = nativeMenuActive();
    // VR: two strips, fpsVR's pair -- the GPU frame the compositor measured, and the render thread's own busy time. Flat: the CPU's, the rendered period and,
    // under the bridge, the presented one.
    const int vrKinds[2] = {kGraphGpu, kGraphCpu};
    const char* vrNames[2] = {"GPU", "CPU"};
    const int flatKinds[3] = {kGraphCpu, kGraphPeriod, kGraphPresented};
    const char* flatNames[3] = {"CPU thread", "Rendered", "Presented"};
    const int strips = flat ? 3 : 2;
    for (int g = 0; g < strips; ++g) {
        const int kind = flat ? flatKinds[g] : vrKinds[g];
        MenuGraph& mg = c.graphs[c.graphCount];
        mg.count = perfMonitorGraph(kind, mg.samples, static_cast<int>(sizeof(mg.samples) / sizeof(mg.samples[0])), &mg.budgetMs);
        if (!mg.count) continue;
        if (flat) {
            snprintf(mg.label, sizeof(mg.label), "%s", flatNames[g]);
        } else {
            mg.zeroIsValid = nativeGraphs;
            snprintf(mg.label, sizeof(mg.label), "%s",
                     nativeGraphs ? (g == 0 ? "Producer GPU" : "Application wall") : vrNames[g]);
        }
        ++c.graphCount;
    }
}

// ---------------------------------------------------------------------------
// Content

// THE TOOLTIP'S STRIP (the fractions live in menu_panel.h, because the
// raster draws from the same numbers the model reserves). The bitmap is
// wider than the menu card by a gap and a tooltip's width. The strip is
// transparent when no tooltip is up, so the panel's size never changes as
// one comes and goes -- and the whole bitmap is SLID along its own surface
// so the CARD lands where the user was looking rather than the bitmap's
// middle.
// F177's page has no tooltip strip beside it: it is wide enough to hold its words and has no rows with a tooltip.
bool tooltipsOn() { return g_s.tooltipDelayS > 0.0f && !g_s.aimPromptWide; }

// The card's width in degrees: the player's width_degrees, or the aiming choice page's own while its card is on screen.
float cardWidthDeg() { return g_s.aimPromptWide ? aimprompt::kWidthDeg : g_s.widthDeg; }

// The panel's half-width in METRES: the card exactly as wide as
// width_degrees asks, plus the strip beside it. Scaled in metres and not in
// degrees, because the bitmap maps linearly onto the surface while tan does
// not -- multiplying the ANGLE by the ratio would draw the card 3.6% wider
// than it was asked for at the default, and 9% at width_degrees 45.
float panelHalfW(float widthDeg, bool withTip) {
    const float card = g_s.distance * tanf(widthDeg * 0.5f * 0.0174532925f);
    return withTip ? card * kTipRatio : card;
}

// How far to slide the bitmap along its own surface so the CARD's middle
// sits on the anchor's forward. The card is the bitmap's left part, so the
// surface moves right by the difference.
//
// This is a shift along the surface and NOT a turn of the anchor. Turning
// the anchor would put the card's middle in the right direction but leave
// it facing the old one: at the default ratio the card would be seen 9
// degrees oblique, its left edge 1.50 m away and its right 1.41 m. A shift
// leaves the card exactly where it was before the strip existed -- same
// width, same distance, square to the look -- and, being recomputed every
// frame rather than latched at summon, it cannot go stale when the ini is
// edited with the panel up.
float panelShift(float halfW, bool withTip) {
    return withTip ? halfW * (kTipRatio - 1.0f) / kTipRatio : 0.0f;
}

// The back buffer's size, published by the Present hook (menuFlatBeforePresent) for the flat profile's sizing below. 0 until the first Present: the
// flat card is then sized for 1920x1080, and rebuilt the tick after the real size arrives.
std::atomic<uint32_t> g_flatOutW{0};
std::atomic<uint32_t> g_flatOutH{0};
// The swap chain description's Windowed flag, published with the size: -1 until the first Present, 0 exclusive fullscreen, 1 windowed or borderless. With the XeSS
// Frame Generation bridge the description is the bridge's own answer about the real window (device_hook.cpp patches it).
std::atomic<int> g_flatWindowed{-1};

// One row's value as its row shows it (the Performance tab's words), "" when there is no such row.
std::string shownText(const char* section, const char* key) {
    for (int i = 0; i < kRowDefCount; ++i)
        if (strcmp(kMenuRows[i].section, section) == 0 && strcmp(kMenuRows[i].key, key) == 0) return displayValue(kMenuRows[i], g_rows[i].value);
    return std::string();
}

// The flat Status page (menu_flat_status.h): its lines, then, while Elite's graphics-settings warning is up, the warning's words wrapped to the note face's width
// (the Performance tab says only where to look: see buildContent).
void buildFlatStatus(MenuContent& c) {
    State& s = g_s;
    FlatStatusInput in;
    const std::string build = gameBuildVersion();
    in.version = EDVR_VERSION_STRING;
    in.gameBuild = build.c_str();
    in.outW = g_flatOutW.load(std::memory_order_relaxed);
    in.outH = g_flatOutH.load(std::memory_order_relaxed);
    in.refreshHz = perfMonitorRefreshHz();
    const int windowed = g_flatWindowed.load(std::memory_order_relaxed);
    in.displayMode = windowed < 0 ? FlatDisplayMode::Unknown : windowed ? FlatDisplayMode::Windowed : FlatDisplayMode::Exclusive;

    const std::string requested = Config::get().requestedTemporalMode();
    in.aaOn = temporalModeEnabled(requested);
    const std::string label = flatModeLabel();
    in.aaLabel = label.c_str();
    const std::string model = (label == "DLSS" || label == "DLAA") ? shownText("fix", "temporal_aa_model") : std::string();
    in.aaModel = model.c_str();
    const char* reason = "";
    bool standing = false;
    in.aaRun = flatRuntimeStructuralRefusal(&reason, &standing) ? FlatAaRun::Paused : flatRuntimeActive() ? FlatAaRun::Running : FlatAaRun::NotRunning;
    in.sceneKnown = flatRuntimeSceneSizes(&in.renderW, &in.renderH, &in.sceneOutW, &in.sceneOutH);

    // Frame generation, from the same rule the rows' restart marks follow (menu_restart.h).
    int fgDef = -1;
    for (int i = 0; i < kRowDefCount && fgDef < 0; ++i)
        if (strcmp(kMenuRows[i].section, "fix") == 0 && strcmp(kMenuRows[i].key, "xess_frame_generation") == 0) fgDef = i;
    const RestartState fgState = fgDef >= 0 ? rowConditionalState(fgDef) : RestartState::NotPending;
    const char* fgProblem = xessFgProblem();
    in.fgProblem = fgProblem ? fgProblem : "";
    in.fgExclusiveFullscreen = xessFgExclusiveFullscreen();
    if (!xessFgToggleOn()) in.fg = FlatFgState::Off;
    else if (fgState == RestartState::Stopped) in.fg = FlatFgState::Stopped;
    else if (fgState == RestartState::PendingRestart) in.fg = FlatFgState::NextLaunch;
    else if (!xessFgBridged()) in.fg = FlatFgState::NeedsXess;
    else if (xessFgActiveGeneratedFrames() > 0) {
        in.fg = FlatFgState::On;
        in.fgFactor = 1 + xessFgActiveGeneratedFrames();
    } else in.fg = FlatFgState::OnIdle;

    const std::string sharpening = shownText("fix", "render_sharpness");
    const std::string hud = shownText("fix", "ui_quality");
    const std::string hudAa = _stricmp(shownValue("fix", "ui_quality").c_str(), "off") == 0 ? std::string() : shownText("fix", "hud_antialiasing");
    in.sharpening = sharpening.c_str();
    in.hudQuality = hud.c_str();
    in.hudAntiAliasing = hudAa.c_str();
    in.wrapper = contextWrapperFile();
    in.keyboardReady = inputGateGameKeyboardSeen();
    in.eliteWarningActive = s.flatWarnActive;
    in.waitingCount = pendingRestartCount();
    // Their labels, cut so the line stays one line.
    std::string waiting;
    for (int i = 0; i < kRowDefCount; ++i) {
        if (!rowWaiting(i)) continue;
        if (!waiting.empty()) waiting += ", ";
        waiting += kMenuRows[i].label;
    }
    if (waiting.size() > 24) waiting = waiting.substr(0, 21) + "...";
    in.waitingLabels = waiting.c_str();
    in.lastWrite = s.lastWrite.c_str();

    FlatStatusLine lines[kFlatStatusMaxLines];
    const int n = flatStatusLines(in, lines, kFlatStatusMaxLines);
    FlatSettingsWarning warning;
    if (s.flatWarnActive) {
        FlatWarnRuler ruler{c.capPx * 8 / 7};   // the note face's em (menu_panel.cpp, Font::Hint)
        const int width = c.cardPx - 2 * (c.capPx * 8 / 10);
        flatComposeSettingsWarning(flatModeLabel().c_str(), s.flatSettings.settings(), width,
                                   &flatWarnMeasure, &ruler, &warning, s.flatWarnCause);
    }
    // The rows as drawn: the note face, a caption column as wide as the widest caption, long values wrapped under it (menu_flat_status_layout.h).
    const int em = flatStatusEmPx(c.capPx);
    c.rowFontPx = em;
    FlatWarnRuler statusRuler{em};
    FlatStatusLayout layout;
    flatStatusLayout(lines, n, c.cardPx, c.capPx, &flatWarnMeasure, &statusRuler, &layout);
    c.infoSplitPx = layout.splitPx;
    for (int i = 0; i < layout.rowCount; ++i) {
        statusLine(c, layout.rows[i].caption, layout.rows[i].value);
        // The warning's words go right under their line.
        if (strcmp(layout.rows[i].caption, "Elite settings") == 0) {
            for (int k = 0; k < warning.count && c.lineCount < kMenuMaxLines; ++k) {
                MenuLine& l = c.lines[c.lineCount++];
                l = MenuLine{};
                strncpy(l.left, warning.line[k], sizeof(l.left) - 1);
                l.style = kMenuNote;
            }
        }
    }
}

// The bitmap's size. In VR, from the headset's own pixels per degree at the
// panel: the panel is specified in degrees, so it reads the same size in
// any headset and composites near 1:1. In flat, from the output's own
// pixels (menu_flat_layout.h), and the composite draws it 1:1 too.
// `withTip` adds the strip beside the card; the card itself keeps its size.
// `toast` is a flat notice's card rather than the menu's.
void sizeContent(MenuContent& c, float widthDeg, float textDeg, bool withTip = false, bool toast = false) {
    if (menuPolicyFor(runtimeFlatProfile()).sizing == MenuSizing::OutputPx) {
        const uint32_t ow = g_flatOutW.load(std::memory_order_relaxed);
        const uint32_t oh = g_flatOutH.load(std::memory_order_relaxed);
        if (!toast) {   // what the MENU's raster was sized for: a changed output rebuilds it (menuTick)
            g_s.flatOutSized[0] = ow;
            g_s.flatOutSized[1] = oh;
        }
        const FlatCardSize fs = flatCardSize(static_cast<int>(ow), static_cast<int>(oh),
                                             toast ? kFlatNoticeHeightFrac : kFlatMenuCardHeightFrac);
        c.cardPx = fs.cardPx;
        c.widthPx = flatBitmapWidth(fs.cardPx, withTip, kTipRatio);
        c.capPx = fs.capPx;
        return;
    }
    float ppd = 45.0f;
    uint32_t ew = 0, eh = 0;
    float outer = 0.0f, inner = 0.0f;
    if (eyeTextureSize(&ew, &eh) && eyeTangents(&outer, &inner) && ew > 0) {
        const float spanDeg = (atanf(outer) + atanf(inner)) * 57.2957795f;
        if (spanDeg > 20.0f) ppd = static_cast<float>(ew) / spanDeg;
    }
    if (ppd < 12.0f) ppd = 12.0f;
    if (ppd > 80.0f) ppd = 80.0f;
    int card = static_cast<int>(ppd * widthDeg + 0.5f);
    if (card < 480) card = 480;
    if (card > 1600) card = 1600;
    // The ratio is applied AFTER the card is clamped, so the strip is
    // always exactly its fraction of the card and the anchor's offset,
    // which is computed from the ratio alone, stays exact.
    c.cardPx = card;
    c.widthPx = withTip ? static_cast<int>(card * kTipRatio + 0.5f) : card;
    c.capPx = static_cast<int>(ppd * textDeg + 0.5f);
    if (c.capPx < 10) c.capPx = 10;
    if (c.capPx > 80) c.capPx = 80;
}

// The footer composer's ruler: the raster's own DrawTextW at the footer's
// em, which is the content's cap (menu_panel.cpp, Font::Small).
int measureFooterLine(const char* utf8, void* ctx) {
    return menuPanelMeasureLine(utf8, static_cast<const MenuContent*>(ctx)->capPx);
}

void cancelEdit();

// The frame-rate readout's raster: VR's menu.fps_overlay, and flat's monitor panel in its detailed and compact views (menu.monitor_panel_view). Compact is the one line; detailed is a card of two or three lines and a strip of the rendered
// frame time (and one of the presented, under the XeSS-FG bridge) against its budget, from the same reading in both profiles. VR: the fixed 42-pixel reference
// face and an angular width, as the line always had. Flat: the menu's own text height at this output, composited at its own pixel size in the top right corner.
bool buildReadoutContent(MenuContent& c, FpsOverlayMode mode, bool flat, float textDeg) {
    int cap = 42;
    float deg = textDeg;
    if (flat) {
        const uint32_t ow = g_flatOutW.load(std::memory_order_relaxed);
        const uint32_t oh = g_flatOutH.load(std::memory_order_relaxed);
        cap = flatCardSize(static_cast<int>(ow), static_cast<int>(oh), kFlatMenuCardHeightFrac).capPx;
        deg = 0.0f;
    }
    if (mode == FpsOverlayMode::Compact) {
        char line[120];
        perfMonitorOverlayLine(line, sizeof(line));
        if (!flat) return menuPanelBuildOverlayContent(c, line, textDeg, nullptr);
        const char* one[1] = {line};
        return menuPanelBuildReadoutContent(c, one, 1, cap, 0, 0.0f, nullptr);
    }
    PerfReadout r;
    perfMonitorReadout(&r, 1.0f);
    char l1[96], l2[96], note[200], l3[96];
    formatDetailRates(r, l1, sizeof(l1));
    formatDetailTimes(r, l2, sizeof(l2));
    formatBridgeNote(r, note, sizeof(note));
    snprintf(l3, sizeof(l3), "%.90s", note);
    const char* lines[3];
    int n = 0;
    lines[n++] = l1;
    if (l2[0]) lines[n++] = l2;
    if (l3[0]) lines[n++] = l3;
    if (!menuPanelBuildReadoutContent(c, lines, n, cap, cap * 14, deg, nullptr)) return false;
    const int kinds[2] = {kGraphPeriod, kGraphPresented};
    const char* names[2] = {"Rendered", "Presented"};
    c.graphCount = 0;
    for (int g = 0; g < 2; ++g) {
        MenuGraph& mg = c.graphs[c.graphCount];
        mg.count = perfMonitorGraph(kinds[g], mg.samples, static_cast<int>(sizeof(mg.samples) / sizeof(mg.samples[0])), &mg.budgetMs);
        if (!mg.count) continue;
        snprintf(mg.label, sizeof(mg.label), "%s", names[g]);
        ++c.graphCount;
    }
    return true;
}

// The flat monitor panel's raster (menu_panel.h, the monitor slot): the Monitor page's tiles, notes and strips (buildMonitor) on a card of the menu's width and
// text height at this output, under one tab that names it and a footer that says which key puts it away. No rows, no highlight, no tooltip.
void buildMonitorPanel(MenuContent& c) {
    State& s = g_s;
    memset(&c, 0, sizeof(c));
    c.popupLine = -1;
    const uint32_t ow = g_flatOutW.load(std::memory_order_relaxed);
    const uint32_t oh = g_flatOutH.load(std::memory_order_relaxed);
    const FlatCardSize fs = flatCardSize(static_cast<int>(ow), static_cast<int>(oh), kFlatMenuCardHeightFrac);
    c.cardPx = c.widthPx = fs.cardPx;
    c.capPx = fs.capPx;
    c.tabCount = 1;
    c.activeTab = 0;
    snprintf(c.tabs[0], sizeof(c.tabs[0]), "%s", "Monitor");
    buildMonitor(c);
    snprintf(c.footer, sizeof(c.footer), "%s hides this panel", s.monitorKeyName.c_str());
}

void buildContent(MenuContent& c) {
    State& s = g_s;
    memset(&c, 0, sizeof(c));
    c.popupLine = -1;
    // F177: the aiming choice page has its own, wider card, with no strip beside it, and its text is shrunk (never grown) until its widest line fits that card.
    const bool promptPage = s.aimPromptUp && !s.pages.empty() && s.pages[s.page].prompt;
    if (promptPage) {
        sizeContent(c, aimprompt::kWidthDeg, s.textDeg, false);
        static double widestEm = 0.0;   // the face is fixed, so the measure is taken once
        if (!(widestEm > 0.0)) {
            for (int i = 0; i < aimprompt::kNoteCount; ++i) {
                const double em = menuPanelMeasureLine(aimprompt::kNotes[i], 100) / 100.0;
                if (em > widestEm) widestEm = em;
            }
        }
        c.capPx = aimprompt::fitCapPx(c.cardPx, c.capPx, widestEm);
    } else {
        sizeContent(c, s.widthDeg, s.textDeg, tooltipsOn());
    }

    // menu.fps_overlay_lock: a frame-rate line at the top of the open menu card, so it can be watched while changing settings. Its own switch since
    // 2026-11-19, in both profiles: it no longer needs menu.fps_overlay on.
    if (s.overlayLock) {
        char line[120];
        perfMonitorOverlayLine(line, sizeof(line));
        strncpy(c.overlayLine, line, sizeof(c.overlayLine) - 1);
        c.overlayLine[sizeof(c.overlayLine) - 1] = 0;
    }

    // The tab strip: a window of pages that fits the panel, always
    // including the current one, with an arrow at whichever end has more.
    // Developer mode adds four pages, and the strip ran off the edge --
    // the tabs beyond it could not be seen, so nothing said they existed.
    {
        const int total = static_cast<int>(s.pages.size());
        const int pad = c.capPx * 8 / 10;
        const int gap = c.capPx / 2;
        const bool single = promptPage;   // F177: the page is the only tab while it is up
        const int arrow = c.capPx;    // the room an arrow takes at either end
        int room = c.cardPx - 2 * pad;
        // The tab face: the panel's own, shrunk until every page's tab fits the row (menu_tab_strip.h); the widths are measured in it, as the raster lays them.
        {
            const char* names[64];
            const int n = total < 64 ? total : 64;
            for (int i = 0; i < n; ++i) names[i] = s.pages[i].name;
            c.tabFontPx = single ? tabStripDefaultEm(c.capPx) : tabStripFitEm(names, n, room, c.capPx, &menuPanelTabWidth);
        }
        const int tabEm = c.tabFontPx;
        auto tabWidth = [&](int i) { return menuPanelTabWidth(s.pages[i].name, tabEm); };
        int first = 0, last = total - 1;
        // Grow outward from the current page while there is room, ending
        // before the arrows that say what is left over.
        first = last = s.page;
        room -= tabWidth(s.page);
        for (bool grew = true; grew && !single;) {
            grew = false;
            if (last + 1 < total) {
                const int need = tabWidth(last + 1) + gap + (last + 2 < total ? arrow : 0);
                if (need <= room) {
                    room -= tabWidth(last + 1) + gap;
                    ++last;
                    grew = true;
                }
            }
            if (first > 0) {
                const int need = tabWidth(first - 1) + gap + (first - 1 > 0 ? arrow : 0);
                if (need <= room) {
                    room -= tabWidth(first - 1) + gap;
                    --first;
                    grew = true;
                }
            }
        }
        if (last - first + 1 > kMenuMaxTabs) last = first + kMenuMaxTabs - 1;
        for (int i = first; i <= last; ++i) {
            strncpy(c.tabs[c.tabCount++], s.pages[i].name, sizeof(c.tabs[0]) - 1);
        }
        c.activeTab = s.page - first;
        c.tabMoreLeft = first > 0 && !single;
        c.tabMoreRight = last < total - 1 && !single;
    }
    Page& p = s.pages[s.page];
    const int pendingN = pendingRestartCount();
    // Whether Elite's adopted keys ACT on this page right now (menu_keys.h,
    // the one predicate). The legend, the tooltip and the reminder line
    // all follow this rather than mere adoption, so the panel never names
    // a key that would do nothing -- or worse, would reach the ship.
    const bool gateHolds = inputGateHoldsGameKeyboard();
    const bool aliasesLive = s.aliases.adopted && menuAliasMayAct(gateHolds, s.editEntry >= 0, p.status);
    s.aliasesLiveShown = s.aliases.adopted && menuAliasMayAct(gateHolds, false, p.status);
    const char* navName[kNavCount];
    for (int i = 0; i < kNavCount; ++i) navName[i] = s.aliases.navName[i];

    if (p.monitor) {
        // No hint line: the tiles carry their own captions, and the height
        // is better spent on them. It therefore sets no reserveHint either
        // (menu_panel.cpp): reserving the box would hold its height with
        // nothing in it, adding to the bitmap's height and pushing the page
        // nearer the raster's 2048-px bound for no reason.
        buildMonitor(c);
    } else if (p.status) {
        buildStatus(c);
        // Fifteen lines on the native path. At the raster's row pitch of
        // two caps the bitmap's 2048-px height guard (menu_panel.cpp,
        // rasterise) trips from a 51-px cap, which is the Pimax at the
        // default 1.1 deg (~46-50 ppd); the Monitor page's pitch of 1.7
        // moves that to 56, and the guard now logs when it does trip.
        c.compact = true;
        snprintf(c.hint, sizeof(c.hint), "%s",
                 "The page a support thread will ask to see. Tab or PageDown for the next page.");
        if (runtimeFlatProfile()) {
            // The flat page has no VR notice to share this slot with, and no PageDown.
            snprintf(c.hint, sizeof(c.hint), "%s", "The page a support thread will ask to see. Tab for the next page.");
        } else {
            // Elite's Supersampling below 1.0 (VR; vr_supersample_notice.h, design section 83), when vScreen has measured the
            // world rendered under the eye texture: the open menu says it HERE, in the hint this page has anyway. A line of its
            // own, or a note on a settings page, would take the bitmap past the 2048-px guard on the Pimax (see the header).
            uint32_t rw = 0, rh = 0, ew = 0, eh = 0;
            if (vScreenRenderBelowEye(&rw, &rh, &ew, &eh)) vrss::formatStatusHint(c.hint, sizeof(c.hint));
            // Elite's terrain checkerboard rendering (VR; terrain_checkerboard_notice.h, design section 84) writes this SAME hint and
            // the page has one slot: the one that applies shows, and when both do they take turns every 6 s (the page rebuilds every
            // 500 ms). The supersampling answer is the one the line above just asked: vrss::below of the sizes it filled in, which
            // stay zero when it said no. This one is a live predicate on an atomic the worker publishes (VR profile only), so the hint
            // ends when the option is turned off in the game. No line of its own, for the reason above.
            if (tcn::pickStatusHint(vrss::below(rw, rh, ew, eh), terrainCheckerboardOn(), s.tickMs) == tcn::Hint::Checkerboard)
                tcn::formatStatusHint(c.hint, sizeof(c.hint));
            // Parallel projection left on for a canted Pimax (parallel_projection_notice.h) shares the same slot: alone when neither of the
            // two above applies, otherwise every third 6 s turn, so none of the three is hidden. Decided once a session (the tick above).
            if (s.parallelProjection.notice &&
                ppn::statusHintTurn(vrss::below(rw, rh, ew, eh) || terrainCheckerboardOn(), s.tickMs, tcn::kHintAlternateMs))
                ppn::formatStatusHint(c.hint, sizeof(c.hint));
        }
    } else {
        // The tooltip waits for the look or the hand to settle on one row:
        // it is an explanation for someone who has stopped, not something
        // to flick past.
        const bool showTip =
            tooltipsOn() &&
            s.tickMs >= s.highlightSinceMs + static_cast<uint64_t>(s.tooltipDelayS * 1000.0f);
        // Keep the highlight in the window.
        const int requestedRows = p.visibleRows > 0 ? p.visibleRows : kVisibleRows;
        const int visibleRows = p.prompt ? requestedRows : menuPanelEntryRows(c, requestedRows);
        if (p.prompt) c.compact = true;   // F177: fifteen lines in the height guard
        const int total = static_cast<int>(p.entries.size());
        if (p.highlight >= total) p.highlight = total ? total - 1 : 0;
        if (p.highlight < p.scroll) p.scroll = p.highlight;
        if (p.highlight >= p.scroll + visibleRows) p.scroll = p.highlight - visibleRows + 1;
        if (p.scroll < 0) p.scroll = 0;
        for (int i = p.scroll; i < total && c.lineCount < visibleRows; ++i) {
            const Entry& e = p.entries[i];
            MenuLine& l = c.lines[c.lineCount++];
            l.badge = kBadgeNone;
            l.dim = false;
            if (e.kind == EntryKind::Heading) {
                strncpy(l.left, e.text, sizeof(l.left) - 1);
                l.style = e.note ? kMenuNote : kMenuHeading;
                continue;
            }
            const bool hi = (i == p.highlight);
            if (e.kind == EntryKind::AimChoice) {
                strncpy(l.left, aimprompt::kRows[e.choice], sizeof(l.left) - 1);
                l.style = hi ? kMenuRowHi : kMenuRow;
                continue;
            }
            if (e.kind == EntryKind::Action) {
                const Action& a = g_actions[e.action];
                strncpy(l.left, a.label.c_str(), sizeof(l.left) - 1);
                strncpy(l.right, "run", sizeof(l.right) - 1);
                l.style = hi ? kMenuRowHi : kMenuRow;
                if (hi) snprintf(c.hint, sizeof(c.hint), "%s", a.hint.c_str());
                continue;
            }
            if (e.kind == EntryKind::Approval) {
                plugins::CandidatePlugin cand;
                const bool found = plugins::PluginManager::instance().candidateById(e.candidateId, &cand);
                if (found && cand.conflicted) {
                    // Several files claim this name: shown so the player can find them, with no approval to give.
                    std::string label = "[Conflict] " + cand.stem;
                    strncpy(l.left, label.c_str(), sizeof(l.left) - 1);
                    strncpy(l.right, "refused", sizeof(l.right) - 1);
                    l.style = kMenuRow;
                    if (hi) {
                        snprintf(c.hint, sizeof(c.hint), "More than one file in plugins\\ is named '%s'; none can load. Rename or remove all but one.",
                                 cand.stem.c_str());
                    }
                } else if (found && !cand.approved) {
                    std::string label = "[Approve] " + cand.stem;
                    strncpy(l.left, label.c_str(), sizeof(l.left) - 1);
                    strncpy(l.right, "approve", sizeof(l.right) - 1);
                    l.style = hi ? kMenuRowHi : kMenuRow;
                    if (!cand.loadNote.empty()) {
                        strncpy(l.right, cand.loadNote.c_str(), sizeof(l.right) - 1);   // why the last try failed; selecting retries
                    }
                    if (hi) {
                        snprintf(c.hint, sizeof(c.hint), "SHA-256: %s. Select to approve it, save the approval to %s and load it now.%s%s",
                                 cand.sha256.c_str(), Config::get().iniName(),
                                 cand.loadNote.empty() ? "" : " Last try: ", cand.loadNote.c_str());
                    }
                } else {
                    strncpy(l.left, "(already handled)", sizeof(l.left) - 1);   // a frame between the approval and the rebuild
                    l.style = kMenuRow;
                }
                continue;
            }
            if (e.kind == EntryKind::PluginSetting) {
                std::lock_guard<std::recursive_mutex> lock(g_pluginRows.mutex());
                if (e.pluginSetting >= 0 && e.pluginSetting < static_cast<int>(g_pluginRows.rows().size())) {
                    const auto& ps = g_pluginRows.rows()[e.pluginSetting];
                    strncpy(l.left, ps.label.c_str(), sizeof(l.left) - 1);
                    l.style = hi ? kMenuRowHi : kMenuRow;
                    if (hi && !ps.hint.empty()) snprintf(c.hint, sizeof(c.hint), "%s", ps.hint.c_str());

                    int64_t val = ps.cachedValue;
                    if (ps.getter) {
                        val = callSettingGetterSafely(ps.getter, ps.key.c_str(), ps.userData, ps.cachedValue);
                    }
                    if (ps.type == EDVR_PLUGIN_SETTING_BOOL) {
                        l.toggle = (val != 0) ? 2 : 1;
                        l.right[0] = 0;
                    } else if (ps.type == EDVR_PLUGIN_SETTING_CHOICE) {
                        if (!ps.choiceOptions.empty() && val >= 0 && val < static_cast<int64_t>(ps.choiceOptions.size())) {
                            strncpy(l.right, ps.choiceOptions[static_cast<size_t>(val)].c_str(), sizeof(l.right) - 1);
                        } else {
                            snprintf(l.right, sizeof(l.right), "%lld", val);
                        }
                    } else if (ps.type == EDVR_PLUGIN_SETTING_INT) {
                        snprintf(l.right, sizeof(l.right), "%lld", val);
                    } else if (ps.type == EDVR_PLUGIN_SETTING_FLOAT) {
                        float fval = 0.0f;
                        memcpy(&fval, &val, sizeof(float));
                        snprintf(l.right, sizeof(l.right), "%.2f", fval);
                    } else if (ps.type == EDVR_PLUGIN_SETTING_ACTION) {
                        strncpy(l.right, "run", sizeof(l.right) - 1);
                    }
                }
                continue;
            }
            const MenuRowDef& d = kMenuRows[e.def];
            const RowState& r = g_rows[e.def];
            const bool waiting = rowWaiting(e.def);
            const bool stopped = !waiting && rowConditionalState(e.def) == RestartState::Stopped;
            const bool editingThis = (s.editEntry == i);
            const bool capturingThis = (s.captureEntry == i);
            const bool hotkeyRow = d.kind == MenuKind::Hotkey;
            const bool noteOnThis = hotkeyRow && s.noteDef == e.def && s.noteUntilMs > s.tickMs;
            const bool dlssRow = isDlssPresetRow(d);
            const bool nvidiaLowLatencyRow = isNvidiaLowLatencyRow(d);
            const bool unavailableNvidiaLowLatency = nvidiaLowLatencyRow && !nvidiaLowLatencyChoiceOffered();
            const auto nvidiaStatus = hi && nvidiaLowLatencyRow
                ? native_reflex::modeStatusForUser() : native_reflex::ModeStatus::Unavailable;
            const bool nvidiaSourceReady = hi && nvidiaLowLatencyRow && native_reflex::availableForUser();
            const char* nvidiaStatusHint = hi && nvidiaLowLatencyRow
                ? native_reflex::modeStatusHint(nvidiaStatus, nvidiaSourceReady) : nullptr;
            const std::string nvidiaHint = hi && nvidiaLowLatencyRow
                ? native_reflex::modeTooltipHint(nvidiaStatus, nvidiaSourceReady) : std::string();
            const bool sharpenRow = isSharpenRow(d);
            const bool hudAaRow = isHudAntiAliasingRow(d);
            const bool dustAppearanceRow = isDustAppearanceRow(d);
            const char* dustHint = dustAppearanceRow ? dustAppearanceDisabledHint() : nullptr;
            const bool glassDirtRow = isCockpitGlassDirtRow(d);
            const bool windowDistanceRow = isStationWindowDistanceRow(d);
            const bool doorsRow = isRoomsBehindDoorsRow(d);
            const bool xessFramesRow = isXessFgFramesRow(d);
            const bool xessToggleRow = isXessFgToggleRow(d);
            const bool xessDebugRow = isXessFgDebugViewRow(d);   // advanced.xess_fg_debug_view
            const bool dittoRow = isDittoRow(d);
            const bool dim = unavailableNvidiaLowLatency ||
                             (dlssRow && dlssPresetDisabled()) ||
                             (dittoRow && dittoRowDisabled()) ||
                             (xessFramesRow && xessFgFramesRowDisabled()) ||
                             (xessToggleRow && xessFgToggleRowDisabled()) ||
                             (xessDebugRow && xessFgDebugViewRowDisabled()) ||
                             (sharpenRow && sharpenRowDisabled()) ||
                             (hudAaRow && hudAntiAliasingRowDisabled()) || dustHint ||
                             (glassDirtRow && cockpitGlassDirtRowDisabled()) ||
                             (doorsRow && stationWindowDistanceRowDisabled()) ||
                             (windowDistanceRow && stationWindowDistanceRowDisabled());
            l.dim = dim;
            strncpy(l.left, d.label, sizeof(l.left) - 1);
            if (dlssRow) {
                const std::string mode = runtimeFlatProfile() ? Config::get().requestedTemporalMode()
                                                              : Config::get().getString("fix.temporal_aa", "off");
                snprintf(l.left, sizeof(l.left), "%s preset", _stricmp(mode.c_str(), "dlaa") == 0 ? "DLAA" : nvidiaLabel());
            }
            if (runtimeFlatProfile() && strcmp(d.section, "fix") == 0 &&
                strcmp(d.key, "temporal_aa") == 0) {
                strncpy(l.left, "Anti-aliasing", sizeof(l.left) - 1);
            }
            const bool openxrScaleRow = isOpenxrRenderScaleRow(d);
            // The worn headset's entry, resolved once for every site of this
            // row below (label, value, hint, tooltip, reset prompt).
            const ResolutionView res = openxrScaleRow ? resolutionView(r.value) : ResolutionView{};
            if (openxrScaleRow) {
                snprintf(l.left, sizeof(l.left), "%s", openxrResolutionLabel(res).c_str());
            }
            std::string v = openxrScaleRow ? openxrResolutionValue(res)
                                           : displayValue(d, r.value);
            if (editingThis) {
                // What has been typed, with a caret. The raster shows a
                // typed row in the value colour whatever its kind.
                v = s.editBuf + "_";
            } else if (waiting) {
                // The resolution preview already describes the selected
                // after-restart value.  The pending badge supplies the same
                // timing cue as every other restart row, while keeping the
                // per-eye dimensions readable. A conditional row (menu_restart.h)
                // whose value is its launch value shows no arrow: only the badge.
                if (!openxrScaleRow && r.value != r.snapshot) v = displayValue(d, r.snapshot) + " -> " + v;
                l.badge = kBadgePending;
            } else if (stopped) {
                l.badge = kBadgeStopped;   // the value stays as set; the highlighted row's hint says why (xessFgRestartHint)
            } else if (!dim && ((xessToggleRow && xessFgPausedByFullscreen()) || (xessDebugRow && xessFgDebugViewPaused()))) {
                // On, but exclusive fullscreen holds frame generation off until the game is windowed again (so the debug view
                // shows nothing either); the highlighted row's hint says what to choose instead.
                l.badge = kBadgePaused;
            } else if (d.applies == 2) {
                l.badge = kBadgeRestart;
            } else if (d.applies == 0) {
                l.badge = kBadgeUnknown;
            }
            if (hotkeyRow) {
                // A hotkey row speaks for itself: waiting for the input, then (for a few
                // seconds) what became of it; and while it stands, a badge when Elite's own
                // bindings use the same press. The words that did not fit are the footer's.
                if (capturingThis) v = "press a key / button...";
                else if (noteOnThis) v = s.noteRow;
                else if (r.clashCount) l.badge = kBadgeClash;
            }
            strncpy(l.right, v.c_str(), sizeof(l.right) - 1);
            l.reserveBadge = d.applies == 2 || d.applies == 0 ||
                             (runtimeFlatProfile() && conditionalRestartFor(d.section, d.key) != nullptr) ||
                             r.clashCount > 0;
            // Anything with two states is a switch, drawn where the value
            // would be: a plain boolean, and a two-way choice where one
            // side is "leave the game alone". The installer's own rule.
            // A row with a change waiting for a restart keeps its words,
            // because a switch cannot show two values at once.
            if (!editingThis && !waiting && !stopped) {
                std::string on;
                if (d.kind == MenuKind::Toggle) {
                    l.toggle = boolOf(r.value, boolOf(d.shipped, false)) ? 2 : 1;
                    l.right[0] = 0;
                } else if (twoChoiceSwitch(d, &on, nullptr)) {
                    l.toggle = _stricmp(r.value.c_str(), on.c_str()) == 0 ? 2 : 1;
                    // The word stays only where it says something the
                    // switch does not.
                    const std::string word = switchWord(d, r.value);
                    strncpy(l.right, word.c_str(), sizeof(l.right) - 1);
                    l.right[sizeof(l.right) - 1] = 0;
                }
            }
            l.style = (editingThis || capturingThis) ? kMenuRowEdit
                      : hi        ? kMenuRowHi
                      : dim       ? kMenuDim
                                  : kMenuRow;
            if (nvidiaStatusHint)
                snprintf(c.hint, sizeof(c.hint), "%s", nvidiaStatusHint);
            else if (hi && dustAppearanceRow)
                snprintf(c.hint, sizeof(c.hint), "%s", dustHint ? dustHint : "Applies to dust drawn into the HDR UI layer.");
            else if (hi && dim && hudAaRow)
                snprintf(c.hint, sizeof(c.hint), "%s", hudAntiAliasingHint());
            else if (hi && dim && glassDirtRow)
                snprintf(c.hint, sizeof(c.hint), "%s", cockpitGlassDirtHint());
            else if (hi && dim && (windowDistanceRow || doorsRow))
                snprintf(c.hint, sizeof(c.hint), "%s", stationWindowDistanceHint());
            else if (hi && dim && (xessFramesRow || xessToggleRow))
                snprintf(c.hint, sizeof(c.hint), "%s", xessFgDimHint(xessFramesRow));
            else if (hi && dim && dittoRow)
                snprintf(c.hint, sizeof(c.hint), "%s", dittoRowHint());
            else if (hi && dim && xessDebugRow)
                snprintf(c.hint, sizeof(c.hint), "%s", xessFgDebugViewHint());
            else if (hi && ((xessDebugRow && xessFgDebugViewPaused()) || ((xessFramesRow || xessToggleRow) && xessFgPausedByFullscreen())))
                snprintf(c.hint, sizeof(c.hint), "%s", "Paused in exclusive fullscreen: choose Borderless or Windowed in Elite's display options.");
            else if (hi && (xessFramesRow || xessToggleRow) && xessFgNeedsRestart())
                snprintf(c.hint, sizeof(c.hint), "%s", xessFgRestartHint());
            else if (hi && dim && runtimeFlatProfile())
                snprintf(c.hint, sizeof(c.hint), "%s",
                         sharpenRow ? "Turn anti-aliasing on to sharpen."
                                    : "Choose DLSS to change its model preset.");
            // The Star glow row, highlighted, in the VR menu: Elite's Bloom is off, so the setting changes nothing. The row keeps its style (no dim). The flat panel
            // says it as a note under the Visual tab's rows instead.
            if (const char* bloomHint = sgb::rowHint(runtimeFlatProfile(), hi && isStarGlowRow(d), s.starGlowBloom.percent(), s.starGlowBloom.state()))
                snprintf(c.hint, sizeof(c.hint), "%s", bloomHint);
            if (hi && openxrScaleRow) {
                snprintf(c.hint, sizeof(c.hint), "%s", openxrResolutionHint(res).c_str());
            }
            if (hi && isVscreenResolutionRow(d)) {
                // announce=false: this runs every frame the row is highlighted,
                // not once at startup, so the resolver must stay silent here.
                uint32_t vw = 0, vh = 0;
                vscreenfit::Decision autoRule;
                resolveVScreenTargetResolution(Config::get(), &vw, &vh, /*announce=*/false, &autoRule);
                if (vw && vh && autoRule.width) {
                    // "auto": which of its two rules chose it (vscreen_fit.h).
                    vscreenfit::formatHint(c.hint, sizeof(c.hint), autoRule);
                } else if (vw && vh) {
                    snprintf(c.hint, sizeof(c.hint), "Currently resolves to %ux%u.", vw, vh);
                } else {
                    snprintf(c.hint, sizeof(c.hint),
                             "No runtime width on record yet; the panel stays at the "
                             "game's own 1920x1080 until a session with VR running has "
                             "completed once.");
                }
            }
            if (hi && showTip) {
                // The tooltip beside the row: what the ini says about this
                // key, in the ini's own words, plus the facts a person
                // needs to type a value -- the range, the default, and
                // whether the change waits for a restart.
                c.popupLine = c.lineCount - 1;
                c.popupScroll = s.tooltipScroll;
                snprintf(c.popupTitle, sizeof(c.popupTitle), "%s.%s", d.section, d.key);
                // THE FACTS FIRST, THE INI'S PROSE LAST. Some comment
                // blocks run to three thousand characters, and this buffer
                // holds 1024 bytes (MenuContent.popup); if the prose led,
                // the truncation ate exactly the four things somebody about
                // to change a value needs -- its range, its shipped value,
                // when it applies, and which key does it.
                std::string body;
                if (openxrScaleRow) {
                    body += openxrResolutionFacts();
                } else if (isVscreenResolutionRow(d) && d.lo[0] && d.hi[0]) {
                    body += std::string("\"auto\", or a width in pixels from ") + d.lo +
                            " to " + d.hi + ". The height always follows it at 16:9.  ";
                } else if (d.kind == MenuKind::Number && d.lo[0] && d.hi[0]) {
                    body += std::string("Range ") + d.lo + " to " + d.hi + (d.unit[0] ? std::string(" ") + d.unit : std::string()) + ".  ";
                } else if (d.kind == MenuKind::Choice) {
                    std::string list;
                    for (const ChoiceItem& ch : choicesOf(d)) {
                        // Anti-aliasing drops a vendor mode this GPU cannot run. XeSS-FG keeps its "(not supported)" line.
                        if (ch.disabled && temporalAaRow(d)) continue;
                        if (!list.empty()) list += ", ";
                        list += ch.label;
                        if (ch.disabled) list += " (not supported)";
                    }
                    if (!list.empty()) body += "Choices: " + list + ".  ";
                    if (xessFramesRow && xessFgMaxGeneratedFrames() != 0)
                        body += "This GPU makes up to " + std::to_string(xessFgMaxGeneratedFrames()) + " per frame.  ";
                }
                if (!openxrScaleRow) {
                    body += std::string("Shipped ") + displayValue(d, d.shipped) + ".  " +
                            (nvidiaLowLatencyRow ? ""
                             : d.applies == 1   ? "Applies at once."
                             : d.applies == 2 ? "Takes effect at the next launch."
                                              : "When it applies is not documented.");
                }
                if (openxrScaleRow) body += "\n" + openxrResolutionTooltip(res);
                if (!nvidiaHint.empty()) body += std::string("\n") + nvidiaHint;
                if (editingThis) {
                    body += s.editBad ? "\nThat is not a value this key accepts."
                                      : "\nEnter writes it, Escape leaves it alone.";
                } else if (s.resetArmedEntry == i && openxrScaleRow) {
                    // R clears only the worn headset's entry, never the
                    // whole list; say what it falls back to -- and when
                    // there is nothing keyed on the worn key to remove,
                    // say that instead of promising a removal the second
                    // press then declines (resolutionEntryRemovable).
                    if (!res.headset) {
                        body += std::string("\nR would remove this headset's entry, but ") +
                                (nativeMenuActive() ? "no headset sizing is published yet."
                                                    : "this runtime ignores it (native OpenXR only).");
                    } else if (!resolutionEntryRemovable(res)) {
                        body += "\nNo entry for this headset; R removes nothing.";
                    } else {
                        std::string fallback = "100%";
                        const ResolutionView after = resolutionView(edvr::native_render::removeResolutionEntry(
                            r.value, res.rt, res.sys));
                        if (after.matched == 2) {
                            char digits[16];
                            snprintf(digits, sizeof(digits), "%u", after.entryWidth);
                            fallback = after.rt + ":" + digits;
                        }
                        body += "\nPress R again to remove this headset's entry (back to " + fallback + ").";
                    }
                } else if (dustHint) {
                    body += std::string("\n") + dustHint;
                } else if (dim && dittoRow) {
                    body += std::string("\n") + dittoRowHint();
                } else if (dim && !nvidiaLowLatencyRow) {
                    body += "\nInactive: only DLSS and DLAA read this preset.";
                } else if (s.resetArmedEntry == i) {
                    body += "\nPress R again to reset it to the shipped value.";
                } else if (capturingThis) {
                    body += "\nPress the key (with Ctrl, Shift or Alt for a chord), the pad button or the HOTAS "
                            "button. Esc cancels; Delete clears it.";
                } else if (hotkeyRow) {
                    // The menu key is the one hotkey that cannot be cleared from here: with it gone nothing
                    // in the headset could open this menu again.
                    body += strcmp(d.key, "menu") == 0
                                ? "\nEnter, then press a key, pad button or HOTAS button. This key can be "
                                  "changed here but not cleared; clear it in the ini if you must."
                                : "\nEnter, then press a key, pad button or HOTAS button. Delete clears it.";
                } else if (aliasesLive) {
                    // The keys the player already uses in the ship, named
                    // only while they act here.
                    char act[64];
                    menuComposeTipAction(navName, !(d.kind == MenuKind::Toggle || d.kind == MenuKind::Choice),
                                         act, sizeof(act));
                    body += std::string("\n") + act;
                } else if (d.kind == MenuKind::Toggle || d.kind == MenuKind::Choice) {
                    body += "\nEnter or Left/Right changes it.";
                } else {
                    body += "\nEnter types a value; Left/Right steps it.";
                }
                if (hotkeyRow && !editingThis) {
                    if (r.clashCount) {
                        body += std::string("\nElite also uses this press: ") + r.clashList +
                                (strcmp(d.key, "menu") == 0 && s.summon.kind() == HotkeyKind::Key
                                     ? ". ED-UP keeps the menu key from the game, so those are masked while it is installed."
                                     : ". The key is watched, not captured: the game sees the press too, so one press does both.");
                    } else if (!s.readGameBindings && !runtimeFlatProfile()) {   // flat never reads them (the gate refuses the key), so it says nothing
                        body += "\nNot checked against your Elite bindings (hotkey.read_game_bindings is off).";
                    }
                }
                body += std::string("\n\n") + (d.detail[0] ? d.detail : d.hint);
                strncpy(c.popup, body.c_str(), sizeof(c.popup) - 1);
            }
        }
        // The Star glow's Bloom note (flat only, on the Visual tab only, and only with the setting above 100 and Elite's Bloom known to be off): a blank
        // line, then the words wrapped to the note face's width. The row stays live.
        if (const char* bloomNote = sgb::tabNote(runtimeFlatProfile(), strcmp(p.name, kFlatTabNames[1]) == 0, s.starGlowBloom.percent(),
                                                 s.starGlowBloom.state())) {
            FlatWarnRuler ruler{c.capPx * 8 / 7};   // the note face's em (menu_panel.cpp, Font::Hint)
            FlatSettingsWarning note;
            flatWrapWarning(bloomNote, c.cardPx - 2 * (c.capPx * 8 / 10), &flatWarnMeasure, &ruler, &note);
            if (c.lineCount < kMenuMaxLines) c.lines[c.lineCount++].style = kMenuNote;
            for (int i = 0; i < note.count && c.lineCount < kMenuMaxLines; ++i) {
                MenuLine& l = c.lines[c.lineCount++];
                strncpy(l.left, note.line[i], sizeof(l.left) - 1);
                l.style = kMenuNote;
            }
        }
        // The settings warning (flat only, and only while frames are refused for the shape of the post chain): its words are on the Status tab
        // (buildFlatStatus); here a blank line and a one-line pointer to them, wrapped to the note face's width.
        if (runtimeFlatProfile() && s.flatWarnActive) {
            FlatWarnRuler ruler{c.capPx * 8 / 7};   // the note face's em (menu_panel.cpp, Font::Hint)
            const int width = c.cardPx - 2 * (c.capPx * 8 / 10);
            FlatSettingsWarning pointer;
            flatWrapWarning(kFlatWarningPointer, width, &flatWarnMeasure, &ruler, &pointer);
            if (c.lineCount < kMenuMaxLines) c.lines[c.lineCount++].style = kMenuNote;
            for (int i = 0; i < pointer.count && c.lineCount < kMenuMaxLines; ++i) {
                MenuLine& l = c.lines[c.lineCount++];
                strncpy(l.left, pointer.line[i], sizeof(l.left) - 1);
                l.style = kMenuNote;
            }
        }
        // The graphics-wrapper note (flat only, while a temporal mode is selected, and only when the hook-mode probe found
        // a wrapper such as ReShade handling every graphics call): the words wrapped to the note face's width, after a
        // blank line, and said once in the log the first time they are drawn.
        if (runtimeFlatProfile()) {
            const char* wrapper = contextWrapperFile();
            FlatWarnRuler ruler{c.capPx * 8 / 7};
            FlatSettingsWarning note;
            flatComposeWrapperNote(temporalModeEnabled(Config::get().requestedTemporalMode()), wrapper,
                                   c.cardPx - 2 * (c.capPx * 8 / 10), &flatWarnMeasure, &ruler, &note);
            if (note.count > 0) {
                if (c.lineCount < kMenuMaxLines) c.lines[c.lineCount++].style = kMenuNote;
                for (int i = 0; i < note.count && c.lineCount < kMenuMaxLines; ++i) {
                    MenuLine& l = c.lines[c.lineCount++];
                    strncpy(l.left, note.line[i], sizeof(l.left) - 1);
                    l.style = kMenuNote;
                }
                if (!s.flatWrapperNoteLogged) {
                    s.flatWrapperNoteLogged = true;
                    Log::get().note("flat wrapper note: shown in the panel (mode=%s): %s handles every graphics call, so every "
                                    "call ED-UP makes goes through it first.", flatModeLabel().c_str(), wrapper);
                }
            }
        }
        // A page that shows fewer rows than the window would otherwise make
        // its card shorter, so its tab read a different size than the others
        // (Performance at six rows, Debug at three, at the same width). The
        // row region is sized to `lineCount`, so a page that does not fill
        // the window leaves its last rows empty instead of shrinking the
        // panel -- the same constant-shape rule the hint and footer boxes
        // follow, the footer's kFooterLines keeping its two lines whatever
        // the status line says. The pad comes after the note blocks above
        // (the Visual tab's Bloom note, the flat wrapper and settings
        // warnings) so the window is filled whatever they add. A short page
        // keeps scrolling at zero: the clamp above pins scroll to the
        // highlight and the highlight never passes its last entry, so a pad
        // row is never highlighted and maps to no setting. A padded page also
        // holds its hint box's height (reserveHint, menu_panel.cpp): its row
        // hint is row-dependent, so without the hold the card would grow and
        // shrink as the page scrolls. Only the padded pages reserve it -- the
        // Monitor is built without a hint line (see above) and the prompt page
        // pads nothing, so reserving for them would add an empty box to the
        // bitmap's height and push the page nearer the raster's 2048-px bound.
        if (!p.prompt && c.lineCount > 0) {
            c.reserveHint = true;
            for (int i = c.lineCount; i < visibleRows && i < kMenuMaxLines; ++i) {
                c.lines[i].style = kMenuInfo;   // an empty, non-selectable row: presence only, not a setting
                c.lineCount++;
            }
        }
        if (c.lineCount == 0) {
            MenuLine& l = c.lines[c.lineCount++];
            strncpy(l.left, "Nothing on this page yet.", sizeof(l.left) - 1);
            l.style = kMenuDim;
        }
        // The DWELL is what this records, not whether a card was drawn. A
        // row that yields no tooltip -- an action, a heading, an empty
        // page -- would otherwise leave the flag clear forever, and the
        // tick below would ask for a fresh raster of the whole bitmap on
        // every frame for as long as the highlight sat there. The
        // Instruments page is built entirely from actions.
        s.tooltipUp = showTip;
    }

    // The footer: a legend line and at most one status line, composed
    // against the raster's own ruler so what is drawn is what fits.
    // MEASURED 2026-09-11: the old 115-character legend was 1520 px in a
    // 770 px line at the default width 30 / text 1.1, cut after about 55
    // characters, so "Tab page", the pending count and KEYS SHARED WITH
    // THE GAME had never been visible -- the likeliest root of "how do I
    // change tabs". The width is the card less the raster's pad either
    // side (menu_panel.cpp: pad = cap * 8 / 10).
    if (promptPage) {
        // F177: the page says how to answer it, and nothing else; the pending count and the legend of the other pages are not its business.
        snprintf(c.footer, sizeof(c.footer), "%s", aimprompt::kFooter);
        return;
    }
    if (runtimeFlatProfile()) {
        FooterWrite write = FooterWrite::None;
        if (s.lastWrite.compare(0, 7, "FAILED:") == 0) write = FooterWrite::Failed;
        else if (s.lastWrite.compare(0, 8, "writing ") == 0) write = FooterWrite::Saving;
        else if (!s.lastWrite.empty()) write = FooterWrite::Saved;
        // The installed version, on every page, drawn at the right end of this same
        // footer line (menu_panel.cpp). Flat only: VR's footer does not carry it.
        snprintf(c.footerTag, sizeof(c.footerTag), "ED-UP %s", EDVR_VERSION_STRING);
        // The second line is "<key> close | <count waiting for a restart> | saved" and the tag shares it at the right end: the long wording is
        // measured against the raster's own ruler with the tag and a gap, and the short one (the VR footer's) is used if it would touch the tag.
        const int linePx = c.cardPx - 2 * (c.capPx * 8 / 10);
        const int tagPx = menuPanelMeasureLine(c.footerTag, c.capPx) + c.capPx * 2;
        char status[160], line2[200];
        for (int shortForm = 0; shortForm < 2; ++shortForm) {
            // The flat panel keeps the keyboard private on every page, so "ready" is the same on a status page as on any other.
            menuFlatFooterStatus(write, s.flatKeysReadyShown, pendingN, shortForm != 0, status, sizeof(status));
            if (s.padReady) snprintf(line2, sizeof(line2), "LB/RB pages  %s close%s", s.summonName.c_str(), status);
            else snprintf(line2, sizeof(line2), "%s/Esc close%s", s.summonName.c_str(), status);
            if (shortForm || menuPanelMeasureLine(line2, c.capPx) + tagPx <= linePx) break;
            if (!s.flatFooterShortNoted) {
                s.flatFooterShortNoted = true;
                Log::get().note("menu panel: the flat footer's restart count does not fit beside the version in %d px; using the short wording.", linePx);
            }
        }
        // The first line names what the keys do on the highlighted row: a hotkey row is rebound with Enter (or A) and Left/Right do nothing there; while a row
        // waits for its key, the capture's own keys.
        const bool hotkeyRow = !p.status && p.highlight >= 0 && p.highlight < static_cast<int>(p.entries.size()) &&
                               p.entries[p.highlight].kind == EntryKind::Setting && kMenuRows[p.entries[p.highlight].def].kind == MenuKind::Hotkey;
        const bool clearable = s.captureDef >= 0 && strcmp(kMenuRows[s.captureDef].key, "menu") != 0;
        if (s.captureEntry >= 0)
            snprintf(c.footer, sizeof(c.footer), "%s\n%s", clearable ? kFlatFooterCapture : kFlatFooterCaptureKeep, line2);
        else if (s.padReady)
            snprintf(c.footer, sizeof(c.footer), "%s\n%s", hotkeyRow ? kFlatFooterPadHotkey : kFlatFooterPad, line2);
        else
            snprintf(c.footer, sizeof(c.footer), "%s\n%s", hotkeyRow ? kFlatFooterHotkey : kFlatFooterKeys, line2);
        return;
    }
    {
        MenuFooterInput in = {};
        in.editing = s.editEntry >= 0;
        in.capturing = s.captureEntry >= 0;
        in.canClear = in.capturing && s.captureDef >= 0 && strcmp(kMenuRows[s.captureDef].key, "menu") != 0;
        // A note from something just done.
        in.note = (!p.status && s.noteUntilMs > s.tickMs) ? s.noteFooter.c_str() : "";
        in.statusPage = p.status;
        in.pageName = p.name;
        in.privateWanted = s.privateWanted;
        // During the fade-out the flag is already clear and the warning
        // would flash; a closed menu shares nothing it needs to warn of.
        // The tick sets the gate BEFORE building content, so on the open
        // tick this reads the gate the menu will have, not the closed
        // menu's 0 (which composed a false warning on every open).
        in.gatePrivate = !s.open || inputGatePrivate();
        // What this raster says about the gate, for the tick to compare
        // against (menuComposeFooter's rule for the fault line).
        s.sharedWarnShown = in.privateWanted && !in.statusPage && !in.gatePrivate;
        in.aliasesLive = aliasesLive;
        in.adopted = s.aliases.adopted;
        for (int i = 0; i < kNavCount; ++i) in.navName[i] = navName[i];
        in.pendingN = pendingN;
        in.widthPx = c.cardPx - 2 * (c.capPx * 8 / 10);
        menuComposeFooter(in, &measureFooterLine, &c, c.footer, sizeof(c.footer));
        // The flight instrument for the measurement above: each line's
        // width against its line, at most four footers a session, and
        // never the same footer twice. A line over the width is the
        // composer's own failure, since it measured with this ruler.
        if (s.footerLogged < 4 && s.footerLoggedText != c.footer) {
            s.footerLoggedText = c.footer;
            ++s.footerLogged;
            const char* line = c.footer;
            for (int n = 1; line && *line; ++n) {
                const char* nl = strchr(line, '\n');
                char one[160];
                const size_t len = nl ? static_cast<size_t>(nl - line) : strlen(line);
                snprintf(one, sizeof(one), "%.*s", static_cast<int>(len), line);
                const int px = menuPanelMeasureLine(one, c.capPx);
                Log::get().note("menu panel: footer line %d measures %d px in a %d px line%s.", n, px,
                                in.widthPx, px > in.widthPx ? " -- ellipsised" : "");
                line = nl ? nl + 1 : nullptr;
            }
        }
    }
}

// The toast's and the overlay's angular width.
constexpr float kToastWidthDeg = 16.0f;
constexpr float kOverlayWidthDeg = 12.0f;

void buildToastContent(MenuContent& c, const std::string& text, float widthDeg, float capScale) {
    memset(&c, 0, sizeof(c));
    c.toast = true;
    c.lineCount = 1;
    strncpy(c.lines[0].left, text.c_str(), sizeof(c.lines[0].left) - 1);
    c.lines[0].style = kMenuInfo;
    c.popupLine = -1;
    sizeContent(c, widthDeg, g_s.textDeg * capScale, false, true);
    // The card must never be wider than the bitmap it lives in: everything
    // downstream reads cardPx as a part of widthPx.
    if (c.widthPx > 1200) {
        c.widthPx = 1200;
        c.cardPx = c.widthPx;
    }
}

// ---------------------------------------------------------------------------
// Editing

// `held`: a step of a held Number row (stepRow). Its value is shown now like any other, but the write waits in g_held for the burst to end; any other change is
// queued at once, behind a held edit that is waiting, so the file sees them in the order they were made.
void enqueueChange(WriteJob& job, bool held = false) {
    State& s = g_s;
    if (!held) g_held.flush(EditFlush::Other);
    const MenuRowDef& d = kMenuRows[job.def];
    job.before = g_rows[job.def].value;
    job.gen = g_rows[job.def].edits.next();
    std::vector<char> waitedBefore(static_cast<size_t>(kRowDefCount));
    for (int i = 0; i < kRowDefCount; ++i) waitedBefore[static_cast<size_t>(i)] = rowWaiting(i) ? 1 : 0;
    // Show it now; the worker writes it; the reload that follows confirms it.
    g_rows[job.def].value = job.value;
    if (d.applies == 2) {
        g_rows[job.def].pending = rowPending(d, job.value, g_rows[job.def].snapshot);
    }
    // One line for each row this write made wait for a restart (the written row, or another the written value now decides: the Anti-aliasing choice
    // decides the frame generation rows).
    for (int i = 0; i < kRowDefCount; ++i) {
        if (waitedBefore[static_cast<size_t>(i)] || !rowWaiting(i)) continue;
        const MenuRowDef& w = kMenuRows[i];
        Log::get().note("menu: %s = %s applies at next game start (%s)", dottedOf(w).c_str(),
                        g_rows[i].value.empty() ? "(default)" : g_rows[i].value.c_str(),
                        conditionalRestartFor(w.section, w.key) ? kRestartReasonConditional : kRestartReasonSetting);
    }
    // An F8 pick of the anti-aliasing mode ends an AA comparison that is showing it off (aa_compare.h): the player's choice wins.
    if (job.dotted == "fix.temporal_aa") aaCompareNoteMenuEdit();
    if (menuRowControlsPages(d)) buildPages();
    s.lastWrite = job.headset.empty() ? "writing " + job.dotted + " = " + job.value
                                      : "writing " + job.headset + " = " + job.toValue;
    s.contentDirty = true;
    perfMonitorNoteEvent(kEvIniWrite);   // one per STEP, held or not: the config refresh line's "menu edits queued" against its refreshes is the coalescing at work
    if (held) g_held.hold(job, job.def, s.page, s.tickMs);
    else enqueueWrite(job);
}

void applyChange(int defIndex, const std::string& fileValue, bool held = false) {
    const MenuRowDef& d = kMenuRows[defIndex];
    if (dustAppearanceRowRefused(d)) return;
    if (isNvidiaLowLatencyRow(d) && fileValue != "off" && !nvidiaLowLatencyChoiceOffered()) {
        g_s.lastWrite = native_reflex::kModeUnavailableHint;
        g_s.contentDirty = true;
        return;
    }
    WriteJob job;
    job.def = defIndex;
    job.dotted = dottedOf(d);
    job.value = fileValue;
    enqueueChange(job, held);
}

// What one per-headset write needs to know about the row it is changing: the
// worn key, what that key resolves to now, and what ONE entry may hold. The
// resolution row fills it from its ResolutionView. (The field-of-view trims
// filled it from a row of their own until 2026-09-29; they are ini-only now.)
struct HeadsetWrite {
    bool        headset = false;
    std::string rt, sys, key;
    uint32_t    matched = 0;
    uint32_t    entryValue = 0;   // what the worn key resolves to now
    uint32_t    lo = 1, hi = edvr::native_render::kResolutionWidthMax;
};

HeadsetWrite headsetWriteOf(const ResolutionView& v) {
    HeadsetWrite w;
    w.headset = v.headset;
    w.rt = v.rt;
    w.sys = v.sys;
    w.key = v.key;
    w.matched = v.matched;
    w.entryValue = v.entryWidth;
    w.lo = edvr::native_render::kResolutionWidthMin;
    w.hi = edvr::native_render::kResolutionWidthMax;
    return w;
}

// The write for a per-headset list (fix.openxr_resolution): the
// worn headset's entry merged into the list (every other headset's entry kept
// -- re-serialised in the canonical `rt/sys:V` spacing and case, never resized
// or re-keyed -- malformed tokens dropped and named), the whole list written
// through the one-value merge. `value` 0 removes the entry. False, with the
// reason in the last-write line, when there is no headset to key on, the
// runtime's name yields no token, or the list is full.
bool applyHeadsetChange(int defIndex, const HeadsetWrite& w, uint32_t value, bool held = false) {
    using namespace edvr::native_render;
    State& s = g_s;
    if (!w.headset) {
        s.lastWrite = noHeadsetWriteText();
        s.contentDirty = true;
        return false;
    }
    if (w.rt.empty()) {
        s.lastWrite = kNoRuntimeToken;
        s.contentDirty = true;
        return false;
    }
    const std::string& before = g_rows[defIndex].value;
    std::string list;
    if (value) {
        if (!mergeHeadsetEntry(before, w.rt, w.sys, value, &list, w.lo, w.hi)) {
            s.lastWrite = eightHeadsetsText();
            s.contentDirty = true;
            return false;
        }
    } else {
        list = removeHeadsetEntry(before, w.rt, w.sys, w.lo, w.hi);
    }
    WriteJob job;
    job.def = defIndex;
    job.dotted = dottedOf(kMenuRows[defIndex]);
    job.value = list;
    job.headset = w.key;
    char digits[16];
    if (w.matched == 1 || (w.matched == 2 && w.sys.empty())) {
        // The entry keyed on the worn key (the runtime-only one IS this
        // headset's own when the system token is empty).
        snprintf(digits, sizeof(digits), "%u", w.entryValue);
        job.fromValue = digits;
    } else if (w.matched == 2) {
        // No entry under the worn key, but a runtime-only fallback was in
        // effect; the log says so rather than hiding the value that ran.
        snprintf(digits, sizeof(digits), "%u", w.entryValue);
        job.fromValue = "(none; was " + w.rt + ":" + digits + ")";
    } else {
        job.fromValue = "(none)";
    }
    if (value) {
        snprintf(digits, sizeof(digits), "%u", value);
        job.toValue = digits;
    } else {
        job.toValue = "(none)";
    }
    HeadsetEntry parsed[kHeadsetEntryMax];
    std::vector<std::string> skipped;
    parseHeadsetEntries(before.c_str(), parsed, &skipped, w.lo, w.hi);
    for (const std::string& token : skipped) {
        if (!job.dropped.empty()) job.dropped += ", ";
        job.dropped += token;
    }
    enqueueChange(job, held);
    return true;
}

bool applyResolutionChange(int defIndex, const ResolutionView& v, uint32_t width, bool held = false) {
    return applyHeadsetChange(defIndex, headsetWriteOf(v), width, held);
}

// The worker's results, on the frame thread: the log line, the Status
// page's last-write, the reload request for each landed write, and the
// row put back to what the file says when a write failed.
void aimPromptWriteDone(const WriteDone& w);   // F177, below with the keys

void drainWrites() {
    State& s = g_s;
    std::vector<WriteDone> done;
    {
        std::lock_guard<std::mutex> lock(g_writer.m);
        if (g_writer.done.empty()) return;
        done.swap(g_writer.done);
    }
    bool parentsChanged = false;
    for (const WriteDone& w : done) {
        if (w.job.destination == WriteDestination::Pairs) {   // F177: the aiming choice, no row owns it
            aimPromptWriteDone(w);
            continue;
        }
        const bool rolledBack = completeMenuWrite(w, s, kMenuRows, g_rows, kRowDefCount,
            [](const MenuRowDef& d) { return rowValue(d); },
            [](const MenuRowDef& d, const std::string& value, const std::string& snapshot) {
                return rowPending(d, value, snapshot);
            },
            [](const char* format, auto... args) { Log::get().note(format, args...); },
            Config::get().iniName());
        if (w.job.destination == WriteDestination::BuiltinRow && w.job.def >= 0 && w.job.def < kRowDefCount) {
            if (w.ok) {
                menuNoteOwnChange(w.job.dotted.c_str());
                s.reconcileAfterPoll = true;
            } else if (rolledBack && menuRowControlsPages(kMenuRows[w.job.def])) {
                parentsChanged = true;
            }
        }
    }
    if (parentsChanged) buildPages();
}

void stepRow(int defIndex, int dir, int mult) {
    const MenuRowDef& d = kMenuRows[defIndex];
    const std::string& cur = g_rows[defIndex].value;
    if (isDlssPresetRow(d) && dlssPresetDisabled()) {
        g_s.lastWrite = "DLSS preset is inactive: select DLSS or DLAA above first.";
        g_s.contentDirty = true;
        return;
    }
    if (const char* why = nullptr; dittoRowRefused(d, &why)) {
        g_s.lastWrite = why;
        g_s.contentDirty = true;
        return;
    }
    if (isSharpenRow(d) && sharpenRowDisabled()) {
        g_s.lastWrite = "Sharpening is inactive: turn anti-aliasing on above first.";
        g_s.contentDirty = true;
        return;
    }
    if (isHudAntiAliasingRow(d) && hudAntiAliasingRowDisabled()) {
        g_s.lastWrite = hudAntiAliasingRefusal();
        g_s.contentDirty = true;
        return;
    }
    if (isCockpitGlassDirtRow(d) && cockpitGlassDirtRowDisabled()) {
        g_s.lastWrite = cockpitGlassDirtRefusal();
        g_s.contentDirty = true;
        return;
    }
    if (isStationWindowDistanceRow(d) && stationWindowDistanceRowDisabled()) {
        g_s.lastWrite = stationWindowDistanceRefusal();
        g_s.contentDirty = true;
        return;
    }
    if (isRoomsBehindDoorsRow(d) && stationWindowDistanceRowDisabled()) {
        g_s.lastWrite = roomsBehindDoorsRefusal();
        g_s.contentDirty = true;
        return;
    }
    if (const char* why = nullptr; xessFgRowRefused(d, &why)) {
        g_s.lastWrite = why;
        g_s.contentDirty = true;
        return;
    }
    if (isOpenxrRenderScaleRow(d)) {
        // A width for the worn headset, stepped by 100 px on the grid of
        // round hundreds (steppedResolution); the generated row is Text,
        // for which stepping would otherwise be a no-op.
        const ResolutionView v = resolutionView(cur);
        if (!v.headset) {
            g_s.lastWrite = noHeadsetWriteText();
            g_s.contentDirty = true;
            return;
        }
        const uint32_t next = steppedResolution(v, dir, mult);
        if (next != v.width) applyResolutionChange(defIndex, v, next, true);
        return;
    }
    switch (d.kind) {
        case MenuKind::Toggle: {
            const bool on = boolOf(cur, boolOf(d.shipped, false));
            applyChange(defIndex, boolWord(!on, cur));
            break;
        }
        case MenuKind::Choice: {
            const std::vector<ChoiceItem> items = choicesOf(d);
            if (items.empty()) return;
            int at = -1;
            const std::string curWord = isFpsOverlayRow(d)
                                            ? std::string(fpsOverlayWord(parseFpsOverlay(cur.c_str())))
                                            : (isHudAntiAliasingRow(d) ? std::string(hudAaName(hudAaParse(cur.c_str())))
                                               : isDittoSharpenRow(d) ? std::string(dittoSharpenWord(dittoSharpenModeFromText(cur.c_str())))
                                                                      : cur);
            for (size_t i = 0; i < items.size(); ++i) {
                if (_stricmp(items[i].value.c_str(), curWord.c_str()) == 0) at = static_cast<int>(i);
            }
            const int n = static_cast<int>(items.size());
            int next = at < 0 ? 0 : ((at + (dir >= 0 ? 1 : n - 1)) % n);
            // Choices this machine cannot make are skipped (XeSS-FG frames above the GPU's maximum); at most one lap, and none enabled changes nothing.
            for (int lap = 0; lap < n && items[next].disabled; ++lap) next = (next + (dir >= 0 ? 1 : n - 1)) % n;
            if (items[next].disabled) return;
            applyChange(defIndex, items[next].value);
            break;
        }
        case MenuKind::Number: {
            // The step, the snap to the step grid and the bounds are menu_schema.h's, where a rig holds them.
            const double v = menuSteppedNumber(d, atof(cur.empty() ? d.shipped : cur.c_str()), dir, mult);
            applyChange(defIndex, formatNumber(v, d.precision), true);   // held: a burst of steps is one write
            break;
        }
        case MenuKind::Hotkey:   // captured, not stepped
        case MenuKind::Text:
        default:
            break;
    }
}

// Typing a value, defined with the keys below.
void beginEdit(int entryIndex, int defIndex);
void cancelEdit();
void commitEdit();
// Capturing a hotkey, defined after the keys.
void beginCapture(int entryIndex, int defIndex);

// F177: a row of the aiming choice page was chosen. A choice is one write job holding both pairs, then the page closes; "Ask me next time" closes it and writes nothing.
void closeMenu(const char* why);
void aimPromptPick(int choice) {
    State& s = g_s;
    if (choice == aimprompt::kLater) {
        closeMenu("aim choice: ask next time");
        return;
    }
    const aimprompt::Writes w = aimprompt::writesFor(choice);
    if (w.count != 2) {
        closeMenu("aim choice: no such row");
        return;
    }
    WriteJob job;
    job.destination = WriteDestination::Pairs;
    job.dotted = w.pair[0].key;
    job.value = w.pair[0].value;
    for (int i = 0; i < w.count; ++i) job.pairs.emplace_back(w.pair[i].key, w.pair[i].value);
    s.aimPromptPicked = true;
    // Either setting can be seen by a reload before the write completion is drained.
    menuNoteOwnChange(w.pair[0].key);
    menuNoteOwnChange(w.pair[1].key);
    enqueueWrite(job);
    Log::get().note("%s", choice == aimprompt::kLookToAim ? aimprompt::kLogPickedLookToAim : aimprompt::kLogPickedMouse);
    closeMenu("aim choice");
}

// The write of a pick came back (drainWrites). The line that says it landed, or that it did not: a failed write leaves both settings as they were and the page on, and a toast says so.
void aimPromptWriteDone(const WriteDone& w) {
    State& s = g_s;
    char line[400];
    if (w.ok) {
        // A reload can consume the marks before the worker saves the pair.
        for (const auto& pair : w.job.pairs) menuNoteOwnChange(pair.first.c_str());
        aimprompt::Writes wr;
        wr.count = static_cast<int>(w.job.pairs.size()) == 2 ? 2 : 0;
        for (int i = 0; i < wr.count; ++i) wr.pair[i] = {w.job.pairs[static_cast<size_t>(i)].first.c_str(), w.job.pairs[static_cast<size_t>(i)].second.c_str()};
        aimprompt::formatSaved(line, sizeof(line), wr, Config::get().iniName());
        s.lastWrite = w.job.dotted + " = " + w.job.value;
        s.pollRequest = true;
        s.reconcileAfterPoll = true;
    } else {
        for (const auto& pair : w.job.pairs) {
            auto& keys = s.menuWroteDotted;
            keys.erase(std::remove(keys.begin(), keys.end(), pair.first), keys.end());
        }
        aimprompt::formatWriteFailed(line, sizeof(line), w.err.c_str());
        s.lastWrite = "FAILED: " + w.err;
        if (s.toasts) s.toastQueue.push_back("Aiming choice not saved (see the log)");
    }
    Log::get().note("%s", line);
    s.contentDirty = true;
}

void activateEntry() {
    State& s = g_s;
    Page& p = s.pages[s.page];
    if (p.status || p.entries.empty()) return;
    const Entry& e = p.entries[p.highlight];
    if (e.kind == EntryKind::AimChoice) {
        aimPromptPick(e.choice);   // the page closes and is rebuilt away: nothing below may use p or e
        return;
    }
    if (e.kind == EntryKind::Approval) {
        const uint32_t id = e.candidateId;   // copied: the rebuild below frees the entry
        std::string why;
        const bool applied = approveAddonCandidate(id, &why);
        s.lastWrite = applied ? "approved an addon" : why.empty() ? "addon not approved" : "addon not approved: " + why;
        s.contentDirty = true;
        return;
    }
    if (e.kind == EntryKind::Action) {
        const Action& a = g_actions[e.action];
        Log::get().note("menu: running \"%s\".", a.label.c_str());
        if (a.fn) a.fn(a.user);
        s.lastWrite = "ran: " + a.label;
        s.contentDirty = true;
        return;
    }
    if (e.kind == EntryKind::PluginSetting) {
        stepPluginSetting(e.pluginSetting, +1);
        return;
    }
    if (e.kind == EntryKind::Setting) {
        const MenuRowDef& d = kMenuRows[e.def];
        if (d.kind == MenuKind::Toggle || d.kind == MenuKind::Choice) {
            stepRow(e.def, +1, 1);
        } else if (d.kind == MenuKind::Hotkey) {
            // A hotkey is never typed: the next key, pad button or HOTAS button is the value.
            beginCapture(p.highlight, e.def);
        } else {
            // A number or a free string: type it. Enter again commits.
            beginEdit(p.highlight, e.def);
        }
    }
}

// The dwell the tooltip waits on restarts whenever the row changes.
void noteHighlightMoved() {
    g_s.highlightSinceMs = g_s.tickMs;
    g_s.tooltipUp = false;
    g_s.tooltipScroll = 0;
}

// Scroll the tooltip's body. Returns whether it moved -- when it did not,
// the key is free to do what it did before, which is change the page.
bool scrollTooltip(int lines) {
    State& s = g_s;
    if (!s.tooltipUp) return false;
    const int max = menuPanelPopupScrollMax();
    // The raster reports what is left to scroll from where it is NOW, so
    // the ceiling is where it already sits plus that.
    const int ceiling = s.tooltipScroll + max;
    int next = s.tooltipScroll + lines;
    if (next < 0) next = 0;
    if (next > ceiling) next = ceiling;
    if (next == s.tooltipScroll) return false;
    s.tooltipScroll = next;
    s.contentDirty = true;
    return true;
}

void moveHighlight(int dir) {
    State& s = g_s;
    Page& p = s.pages[s.page];
    if (p.status || p.entries.empty()) return;
    int h = p.highlight;
    const int n = static_cast<int>(p.entries.size());
    for (int tries = 0; tries < n; ++tries) {
        h += dir;
        if (h < 0 || h >= n) return;
        if (p.entries[h].kind != EntryKind::Heading) {
            p.highlight = h;
            noteHighlightMoved();
            s.contentDirty = true;
            return;
        }
    }
}

void changePage(int dir) {
    State& s = g_s;
    const int n = static_cast<int>(s.pages.size());
    if (n == 0 || s.aimPromptUp) return;   // F177: the aiming choice page is the only page while it is up
    s.page = ((s.page + dir) % n + n) % n;
    s.resetArmedEntry = -1;
    noteHighlightMoved();
    s.contentDirty = true;
}

// ---------------------------------------------------------------------------
// Keys

bool gameHasFocus() {
    HWND fg = GetForegroundWindow();
    if (!fg) return false;
    DWORD pid = 0;
    GetWindowThreadProcessId(fg, &pid);
    return pid == GetCurrentProcessId();
}

// The raw key, through EDVR's own import of GetAsyncKeyState, which the
// gate never patches. A vk of 0 is no key.
bool rawKeyDown(int vk) { return vk != 0 && (GetAsyncKeyState(vk) & 0x8000) != 0; }

// Edge-and-repeat over the raw key (menu_keys.h, keyRepeatStep). Returns
// how many presses this key delivered this tick; act=false tracks the key
// and swallows it until it is released.
int pollKey(KeyRepeat& k, uint64_t now, bool focused, bool act = true) {
    return keyRepeatStep(k, focused && rawKeyDown(k.vk), now, act);
}

enum KeyIndex {
    kUp, kDown, kLeft, kRight, kEnter, kSpace, kTab, kPgUp, kPgDn, kHome, kEnd, kReset
};

// What each fixed key does, as the one dispatcher sees it (KeyIndex
// order). Tab is PageNext here and PagePrev with Shift, decided at the
// poll; the resolver hands the rules this same table, so a panel key that
// lands on one of these is refused for the reason the table gives.
constexpr MenuNav kFixedNavs[12] = {kNavUp,       kNavDown,     kNavLeft,   kNavRight,
                                    kNavSelect,   kNavSelect,   kNavPageNext, kNavReadBack,
                                    kNavReadOn,   kNavHome,     kNavEnd,    kNavReset};

void initKeys() {
    const int vks[12] = {VK_UP, VK_DOWN, VK_LEFT, VK_RIGHT, VK_RETURN, VK_SPACE,
                         VK_TAB, VK_PRIOR, VK_NEXT, VK_HOME, VK_END, 'R'};
    for (int i = 0; i < 12; ++i) {
        g_s.keys[i].vk = vks[i];
        g_s.keys[i].down = false;
        g_s.keys[i].nextMs = 0;
    }
    for (int i = 0; i < kEditKeyCount; ++i) {
        g_s.editKeys[i].vk = kEditKeys[i].vk;
        g_s.editKeys[i].down = false;
        g_s.editKeys[i].nextMs = 0;
    }
}

// ---------------------------------------------------------------------------
// Elite's panel keys

// Apply the rules (menu_keys.h) to the cached slots: the fixed keys with
// their navs, Escape, the summon chord and every registered hotkey are
// what a panel key is checked against. Returns whether the table changed.
// Each alias tracker takes its vk and is PRIMED FROM THE RAW KEY: a key
// held through a rebind cannot act on its new meaning until it is pressed
// afresh. No file is read here, which is what lets a hotkey.menu change
// re-resolve at once.
bool resolveAliases() {
    State& s = g_s;
    MenuAliasInput in[kMenuUiElementCount];
    for (int i = 0; i < kMenuUiElementCount; ++i) {
        const EliteKeySlots& sl = s.aliasSlots[i];
        MenuAliasInput& e = in[i];
        e.element = kMenuUiElements[i].element;
        e.nav = kMenuUiElements[i].nav;
        e.repeats = kMenuUiElements[i].repeats;
        e.slots = sl.present ? sl.count : 0;
        for (int k = 0; k < 2; ++k) {
            e.binding[k] = sl.slot[k].binding;
            e.eliteName[k] = sl.slot[k].eliteName;
            e.keyboard[k] = sl.slot[k].keyboard;
            e.chorded[k] = sl.slot[k].chorded;
            e.modifierMain[k] = sl.slot[k].modifierMain;
        }
    }
    MenuFixedKeys fixed = {};
    for (int i = 0; i < 12; ++i) {
        fixed.vks[i] = s.keys[i].vk;
        fixed.navs[i] = kFixedNavs[i];
    }
    fixed.count = 12;
    fixed.escapeVk = VK_ESCAPE;
    fixed.summonVk = s.summon.key();
    fixed.summonMods = s.summon.mods();
    fixed.registeredCount = hotkeyRegisteredKeys(fixed.registered, 16);
    MenuAliasTable t;
    menuAliasResolve(in, kMenuUiElementCount, fixed, &t);
    // The resolver zeroes the whole table, padding included, so the same
    // slots give a memcmp-equal answer (pinned by menu_test).
    const bool changed = memcmp(&t, &s.aliases, sizeof(t)) != 0;
    s.aliases = t;
    for (int i = 0; i < kMenuAliasMax; ++i) {
        KeyRepeat& k = s.aliasKeys[i];
        k.vk = i < t.count ? t.alias[i].vk : 0;
        keyRepeatPrime(k, rawKeyDown(k.vk));
    }
    bool anyFile = false;
    for (int i = 0; i < kMenuUiElementCount; ++i) anyFile |= s.aliasSlots[i].filesSeen > 0;
    s.aliasSource = !anyFile ? 2 : !t.adopted ? 3 : 4;
    s.contentDirty = true;
    return changed;
}

// The basename of the file the answers came from, for the log.
const char* aliasFileName() {
    const State& s = g_s;
    for (int i = 0; i < kMenuUiElementCount; ++i) {
        if (s.aliasSlots[i].present && s.aliasSlots[i].file[0]) return s.aliasSlots[i].file;
    }
    return "your bindings files";
}

// The outcome, one line, after every read of the slots: what was adopted
// from which file and what was skipped and why, or which of the three
// ways there was nothing to adopt. `prefix` is the re-read's own opening
// ("your Elite bindings changed -- "); empty on the first read. A second
// line follows only for keys this build cannot name, so a log can be
// acted on. This is the line whose ABSENCE says the code never ran: the
// call after the camera keys' adoption is unconditional.
void logAliasOutcome(const char* prefix) {
    const State& s = g_s;
    const char* file = aliasFileName();
    if (s.aliasSource == 2) {
        Log::get().note("menu keys: %sno bindings files were found under Options\\Bindings or "
                        "ControlSchemes, so the menu's own keys only.",
                        prefix);
        return;
    }
    // Sized past Log::note's own 1200-byte line, so its "...[truncated]"
    // marker is the backstop and the skipped list is never the binding
    // cap: a hand-built file with a pad on every Primary and the cursor
    // cluster on every Secondary skips 18 items (~770 chars), and a 600-
    // byte list dropped "Home (read on; ...)" -- the very question the
    // list exists to answer.
    char skipped[1200];
    menuAliasSkippedText(s.aliases, skipped, sizeof(skipped));
    if (s.aliasSource == 3) {
        // Nothing adopted: either no panel key is on the keyboard at all,
        // or every one that is already means something here.
        bool anyKeyboard = false;
        for (int i = 0; i < s.aliases.skippedCount; ++i) {
            anyKeyboard |= s.aliases.skipped[i].reason != kSkipNotKeyboard;
        }
        if (!anyKeyboard) {
            Log::get().note("menu keys: %snone of Elite's panel keys is on a keyboard key in %s "
                            "(they are on a controller or the mouse); the menu's own keys only.",
                            prefix, file);
        } else {
            Log::get().note("menu keys: %severy keyboard panel key in %s is already one of the "
                            "menu's own (%s); the menu's own keys only.",
                            prefix, file, skipped);
        }
    } else {
        char summary[400];
        menuAliasSummary(s.aliases, summary, sizeof(summary));
        Log::get().note("menu keys: %sadopted from %s -- %s.%s%s%s Tab, the arrows, Enter and "
                        "Escape still work.",
                        prefix, file, summary, skipped[0] ? " Skipped: " : "", skipped,
                        skipped[0] ? "." : "");
    }
    std::string unnamed;
    for (int i = 0; i < s.aliases.skippedCount; ++i) {
        const MenuAliasSkipped& k = s.aliases.skipped[i];
        if (k.reason != kSkipUnnamed) continue;
        if (!unnamed.empty()) unnamed += ", ";
        unnamed += std::string(k.element) + " " + k.name;
    }
    if (!unnamed.empty()) {
        Log::get().note("menu keys: keys this build cannot name: %s (please report this line).",
                        unnamed.c_str());
    }
}

// ---------------------------------------------------------------------------
// Typing a value

// Whether what has been typed could be written. A number must parse and
// sit within the row's bounds; anything else is the author's business.
bool editBufferBad() {
    const State& s = g_s;
    if (s.editDef < 0) return false;
    const MenuRowDef& d = kMenuRows[s.editDef];
    // The per-headset row takes one headset's number -- a width in pixels,
    // 1..16384 -- never the list.
    if (isOpenxrRenderScaleRow(d)) return !parseTypedWidth(s.editBuf, nullptr);
    if (isVscreenResolutionRow(d)) return !parseVscreenWidth(s.editBuf, nullptr);
    if (d.kind != MenuKind::Number) return false;
    if (s.editBuf.empty()) return true;
    char* end = nullptr;
    const double v = strtod(s.editBuf.c_str(), &end);
    if (!end || *end) return true;
    if (d.lo[0] && v < atof(d.lo)) return true;
    if (d.hi[0] && v > atof(d.hi)) return true;
    return false;
}

void beginEdit(int entryIndex, int defIndex) {
    if (dustAppearanceRowRefused(kMenuRows[defIndex])) return;
    State& s = g_s;
    std::string seed = g_rows[defIndex].value;
    // A typed value is a change like a step is: the dimmed Sharpening row takes
    // neither (stepRow says why).
    if (isSharpenRow(kMenuRows[defIndex]) && sharpenRowDisabled()) {
        s.lastWrite = "Sharpening is inactive: turn anti-aliasing on above first.";
        s.contentDirty = true;
        return;
    }
    if (const char* why = nullptr; dittoRowRefused(kMenuRows[defIndex], &why)) {
        s.lastWrite = why;
        s.contentDirty = true;
        return;
    }
    if (isCockpitGlassDirtRow(kMenuRows[defIndex]) && cockpitGlassDirtRowDisabled()) {
        s.lastWrite = cockpitGlassDirtRefusal();
        s.contentDirty = true;
        return;
    }
    if (const char* why = nullptr; xessFgRowRefused(kMenuRows[defIndex], &why)) {
        s.lastWrite = why;
        s.contentDirty = true;
        return;
    }
    if (isStationWindowDistanceRow(kMenuRows[defIndex]) && stationWindowDistanceRowDisabled()) {
        s.lastWrite = stationWindowDistanceRefusal();
        s.contentDirty = true;
        return;
    }
    if (isRoomsBehindDoorsRow(kMenuRows[defIndex]) && stationWindowDistanceRowDisabled()) {
        s.lastWrite = roomsBehindDoorsRefusal();
        s.contentDirty = true;
        return;
    }
    if (isOpenxrRenderScaleRow(kMenuRows[defIndex])) {
        // The buffer holds the worn headset's width as digits, never the
        // list (so kEditMax cannot cut it); with no headset to key on the
        // edit is refused and the Status page says why.
        const uint32_t width = resolvedWidth(seed);
        if (!width) {
            s.lastWrite = noHeadsetWriteText();
            s.contentDirty = true;
            return;
        }
        char digits[16];
        snprintf(digits, sizeof(digits), "%u", width);
        seed = digits;
    }
    s.editEntry = entryIndex;
    s.editDef = defIndex;
    s.editBuf = seed;
    if (s.editBuf.size() > kEditMax) s.editBuf.resize(kEditMax);
    // Every typing key is seeded from the raw key: one held as the row
    // opens -- a letter that is also a panel key, or Space, which is also
    // the fixed select key -- is parked until released, so it cannot land
    // in the buffer it opened. (Belt and braces over the act=false tracking
    // outside an edit; it also closes the Space-appended-at-open case that
    // commitEdit's trim only papered over, since editBufferBad reads the
    // untrimmed buffer.)
    for (KeyRepeat& k : s.editKeys) keyRepeatPrime(k, rawKeyDown(k.vk));
    s.editBad = editBufferBad();
    s.contentDirty = true;
}

void cancelEdit() {
    State& s = g_s;
    if (s.editEntry < 0) return;
    s.editEntry = -1;
    s.editDef = -1;
    s.editBuf.clear();
    s.editBad = false;
    s.contentDirty = true;
}

void applyChange(int defIndex, const std::string& fileValue, bool held);

void commitEdit() {
    State& s = g_s;
    if (s.editEntry < 0 || s.editDef < 0) return;
    const int def = s.editDef;
    std::string v = s.editBuf;
    // Trim the spaces a person types either side of a value; the ini would
    // keep them and the next read would not match.
    while (!v.empty() && v.front() == ' ') v.erase(v.begin());
    while (!v.empty() && v.back() == ' ') v.pop_back();
    const bool bad = editBufferBad();
    cancelEdit();
    const MenuRowDef& d = kMenuRows[def];
    if (bad) {
        // The per-headset row drops the dotted key: with it the line is 70
        // bytes and the Status page's 63-byte field cut the range off
        // mid-word (the row is highlighted and the key is the tooltip's
        // title).
        if (isOpenxrRenderScaleRow(d)) {
            s.lastWrite = "not written: needs a width in pixels, 1 to 16384";
        } else if (isVscreenResolutionRow(d)) {
            s.lastWrite = "not written: needs \"auto\" or a width in pixels, 640 to 8192";
        } else {
            s.lastWrite = std::string("not written: ") + dottedOf(d) + " needs a number" +
                          (d.lo[0] && d.hi[0] ? std::string(" from ") + d.lo + " to " + d.hi : "");
        }
        s.contentDirty = true;
        return;
    }
    if (isOpenxrRenderScaleRow(d)) {
        // The typed width is the worn headset's entry; the file gets the
        // merged list, the other headsets' entries untouched.
        uint32_t width = 0;
        const ResolutionView view = resolutionView(g_rows[def].value);
        if (parseTypedWidth(v, &width) && (width != view.width || !view.entryWidth)) {
            applyResolutionChange(def, view, width);
        }
        return;
    }
    if (v != g_rows[def].value) applyChange(def, v);
}

// One tick of the typing keys. Returns whether anything was typed.
bool handleEditKeys(uint64_t now, bool focused) {
    State& s = g_s;
    bool any = false;
    for (int i = 0; i < kEditKeyCount; ++i) {
        const int n = pollKey(s.editKeys[i], now, focused);
        if (!n) continue;
        any = true;
        const EditKey& k = kEditKeys[i];
        for (int rep = 0; rep < n; ++rep) {
            if (k.vk == VK_BACK) {
                if (!s.editBuf.empty()) s.editBuf.pop_back();
            } else if (s.editBuf.size() < kEditMax) {
                s.editBuf.push_back(s.shiftHeld ? k.shifted : k.plain);
            }
        }
    }
    if (any) {
        s.editBad = editBufferBad();
        s.contentDirty = true;
    }
    return any;
}

// ---------------------------------------------------------------------------
// Capturing a hotkey (hotkey_capture.h)

std::string bindingText(const HotkeyBinding& b) {
    char text[64];
    hotkeyFormatBinding(b, text, sizeof(text));
    return text;
}

HotkeyBinding hotkeyOfRow(int def) {
    HotkeyBinding b;
    hotkeyParseBinding(g_rows[def].value.c_str(), &b, /*quiet=*/true);
    return b;
}

ClashScope clashScopeOf(const MenuRowDef&) {
    // Every EDVR key works wherever the player is.
    return ClashScope::AnyContext;
}

// Every hotkey row but one, for the duplicate check. The developer rows are in it
// whether or not the page shows them: a hidden hotkey fires all the same.
struct HotkeyOthers {
    std::vector<std::string> names;
    std::vector<HotkeyOther> list;
};
void collectOtherHotkeys(int exceptDef, HotkeyOthers* out) {
    out->names.clear();
    out->list.clear();
    std::vector<int> defs;
    for (int i = 0; i < kRowDefCount; ++i) {
        if (i == exceptDef || kMenuRows[i].kind != MenuKind::Hotkey) continue;
        // A key only the flat profile reads (flat_profile_keys.h) binds nothing in VR, so it takes no key from a VR row.
        if (!runtimeFlatProfile() && flatProfileOnlyKey(dottedOf(kMenuRows[i]).c_str())) continue;
        defs.push_back(i);
        out->names.push_back(dottedOf(kMenuRows[i]));
    }
    for (size_t k = 0; k < defs.size(); ++k) {
        out->list.push_back(HotkeyOther{out->names[k].c_str(), hotkeyOfRow(defs[k])});
    }
}

// Elite's bindings against every hotkey row's value: the badge and the tooltip's
// "Elite also uses this". Run when the menu opens, when Elite rewrites its
// bindings, and after a capture; reading the file is the cost, so never per frame.
void refreshHotkeyClashes() {
    State& s = g_s;
    s.clashStale = false;
    static EliteBindUse uses[1024];
    int n = 0;
    if (s.readGameBindings) {
        n = eliteBindsAllUses(uses, 1024, nullptr, 0);
        if (n < 0) n = 0;
    }
    for (int i = 0; i < kRowDefCount; ++i) {
        if (kMenuRows[i].kind != MenuKind::Hotkey) continue;
        RowState& r = g_rows[i];
        r.clashCount = 0;
        r.clashList[0] = 0;
        const HotkeyBinding b = hotkeyOfRow(i);
        if (b.kind == HotkeyKind::None || n == 0) continue;
        const BindCheck c = hotkeyCheckBinding(b, nullptr, 0, uses, n, clashScopeOf(kMenuRows[i]));
        r.clashCount = c.clashCount;
        snprintf(r.clashList, sizeof(r.clashList), "%s", c.clashList);
    }
    s.contentDirty = true;
}

// One look at every input a capture reads. Keys need the game focused (a press in
// another window is not for this panel); the pad and the joystick table are the
// game's own state.
void captureSnapshotNow(bool focused, CaptureSnapshot* out) {
    *out = CaptureSnapshot();
    if (focused) {
        for (int vk = 8; vk < 255; ++vk) {
            if (hotkeyCaptureKeyEligible(vk) && rawKeyDown(vk)) out->keyDown[vk] = 1;
        }
        if (rawKeyDown(VK_CONTROL)) out->mods |= kHotkeyCtrl;
        if (rawKeyDown(VK_MENU)) out->mods |= kHotkeyAlt;
        if (rawKeyDown(VK_SHIFT)) out->mods |= kHotkeyShift;
    }
    xinputWatchTick();
    xinputSnapshot(&out->padButtons, &out->padTriggers);
    joyWatchSnapshot(&out->joy, stampMs());
}

// Whatever is down now must not act on the menu's navigation when the capture
// ends: the key that was just bound is held, and it may be Up or Enter.
void primeNavigationKeys() {
    State& s = g_s;
    for (KeyRepeat& k : s.keys) keyRepeatPrime(k, rawKeyDown(k.vk));
    for (KeyRepeat& k : s.editKeys) keyRepeatPrime(k, rawKeyDown(k.vk));
    for (int i = 0; i < s.aliases.count; ++i) keyRepeatPrime(s.aliasKeys[i], rawKeyDown(s.aliasKeys[i].vk));
    uint16_t buttons = 0;
    if (s.padIndex >= 0) xinputSlotSnapshot(static_cast<unsigned>(s.padIndex), &buttons);
    s.padNavigation.prime(buttons);
}

void endCapture() {
    State& s = g_s;
    if (s.captureEntry < 0 && !s.capture.active()) return;
    s.capture.end();
    s.captureEntry = -1;
    s.captureDef = -1;
    hotkeysSuspend(false);   // EDVR's own hotkeys work again (hotkey.h)
    primeNavigationKeys();
    s.contentDirty = true;
}

// What the row and the footer say for a while afterwards. The row has a value
// column's worth of words; the footer's second line has the rest.
void setHotkeyNote(int def, const std::string& row, const std::string& footer, uint64_t ms = 6000) {
    State& s = g_s;
    s.noteDef = def;
    s.noteRow = row;
    s.noteFooter = footer;
    s.noteUntilMs = s.tickMs + ms;
    s.lastWrite = footer.empty() ? row : footer;
    s.contentDirty = true;
}

int hotkeyRowByDotted(const char* dotted) {
    for (int i = 0; i < kRowDefCount; ++i) {
        if (kMenuRows[i].kind == MenuKind::Hotkey && dottedOf(kMenuRows[i]) == dotted) return i;
    }
    return -1;
}

void startCapture(int entryIndex, int defIndex) {
    State& s = g_s;
    if (s.capture.active()) return;
    CaptureSnapshot snap;
    captureSnapshotNow(gameHasFocus(), &snap);
    s.capture.begin(snap);   // what is held now (the Enter that got here) waits for a release
    s.captureEntry = entryIndex;
    s.captureDef = defIndex;
    hotkeysSuspend(true);    // the key about to be chosen must not also do its job on the way (hotkey.h)
    s.noteDef = -1;
    s.noteUntilMs = 0;
    s.resetArmedEntry = -1;
    s.contentDirty = true;
    Log::get().note("menu: waiting for a key, pad button or HOTAS button for %s (Esc cancels%s).",
                    dottedOf(kMenuRows[defIndex]).c_str(),
                    strcmp(kMenuRows[defIndex].key, "menu") == 0 ? "" : ", Delete clears");
}

// What a row's decision is made from: the row, its value now, every other hotkey, Elite's
// bindings. `others` and `names` outlive the call.
struct RowDecisionInput {
    HotkeyOthers others;
    std::vector<EliteBindUse> uses;
    HotkeyRowContext ctx;
};
void buildRowContext(int def, RowDecisionInput* in) {
    State& s = g_s;
    collectOtherHotkeys(def, &in->others);
    in->uses.clear();
    if (s.readGameBindings) {
        in->uses.resize(1024);
        const int n = eliteBindsAllUses(in->uses.data(), 1024, nullptr, 0);
        in->uses.resize(n > 0 ? static_cast<size_t>(n) : 0);
    }
    in->ctx.rowKey = kMenuRows[def].key;
    in->ctx.currentText = g_rows[def].value.c_str();
    in->ctx.others = in->others.list.data();
    in->ctx.nOthers = static_cast<int>(in->others.list.size());
    in->ctx.uses = in->uses.data();
    in->ctx.nUses = static_cast<int>(in->uses.size());
    in->ctx.scope = clashScopeOf(kMenuRows[def]);
    in->ctx.flatPadNavigation = runtimeFlatProfile();
}

// Enter on a hotkey row.
void beginCapture(int entryIndex, int defIndex) {
    if (runtimeFlatProfile() && !g_s.flatKeysReadyShown) {
        const char* note = "Hotkey capture needs the keyboard gate";
        Log::get().note("menu: %s; the game's keyboard has not reached the gate.", note);
        setHotkeyNote(defIndex, "capture unavailable", note);
        return;
    }
    startCapture(entryIndex, defIndex);
}

// Carry out a decision. The checks and the order they run in are hotkey_capture.cpp's
// (hotkeyDecide, which a rig drives); this is the side effects.
void applyDecision(int def, const CaptureDecision& dec) {
    const MenuRowDef& d = kMenuRows[def];
    const std::string dotted = dottedOf(d);
    const std::string text = bindingText(dec.binding);
    switch (dec.outcome) {
        case CaptureOutcome::Waiting:
            return;
        case CaptureOutcome::Cancelled:
            Log::get().note("menu: %s left as it was (Esc).", dotted.c_str());
            setHotkeyNote(def, "cancelled", std::string(), 2000);
            return;
        case CaptureOutcome::ClearAlready:
            setHotkeyNote(def, "already empty", std::string(), 2500);
            return;
        case CaptureOutcome::ClearRefusedMenu:
            Log::get().note("menu: hotkey.menu cannot be cleared from the menu (nothing could open it again).");
            setHotkeyNote(def, "can't clear the menu key",
                          "The menu key can be changed here but not cleared; clear hotkey.menu in the ini if you must.");
            return;
        case CaptureOutcome::Clear:
            Log::get().note("menu: %s cleared.", dotted.c_str());
            g_rows[def].clashCount = 0;
            g_rows[def].clashList[0] = 0;
            applyChange(def, std::string());
            setHotkeyNote(def, "cleared", dotted + " cleared.");
            return;
        case CaptureOutcome::Reserved:
            Log::get().note("menu: %s: %s refused -- it is one of the menu's own navigation keys.", dotted.c_str(),
                            text.c_str());
            setHotkeyNote(def, "the menu's own key",
                          dec.binding.kind == HotkeyKind::Pad
                              ? text + " navigates the flat panel (D-pad, A/B, LB/RB); pick another button."
                              : text + " has a key this menu navigates with (arrows, Enter, Space, Tab, PageUp/Down, Home, End, R, Esc), "
                                "with any modifier; pick another key.");
            return;
        case CaptureOutcome::Duplicate: {
            const int other = hotkeyRowByDotted(dec.check.duplicateOf);
            const char* what = other >= 0 ? kMenuRows[other].label : dec.check.duplicateOf;
            Log::get().note("menu: %s: %s refused -- already %s.", dotted.c_str(), text.c_str(), dec.check.duplicateOf);
            setHotkeyNote(def, std::string("used by ") + what,
                          text + " is already " + dec.check.duplicateOf + "; nothing changed.");
            return;
        }
        case CaptureOutcome::Unchanged:
            setHotkeyNote(def, "unchanged", std::string(), 2500);
            return;
        case CaptureOutcome::Bind:
            break;
    }
    const bool masksElite = strcmp(d.key, "menu") == 0 && dec.binding.kind == HotkeyKind::Key;
    RowState& r = g_rows[def];
    r.clashCount = dec.check.clashCount;
    snprintf(r.clashList, sizeof(r.clashList), "%s", dec.check.clashList);
    Log::get().note("menu: %s captured %s%s%s%s.", dotted.c_str(), text.c_str(),
                    dec.binding.kind == HotkeyKind::Key ? " (keyboard)"
                    : dec.binding.kind == HotkeyKind::Pad ? " (gamepad)" : " (joystick or HOTAS)",
                    dec.check.clashCount ? "; Elite also uses it: " : "; Elite does not use it",
                    dec.check.clashCount ? dec.check.clashList : "");
    applyChange(def, text);
    if (dec.check.clashCount) {
        setHotkeyNote(def, "set - also used in Elite",
                      masksElite ? std::string("Elite's ") + dec.check.clashList +
                                       " is masked by the menu key; ED-UP keeps it from the game."
                                 : std::string("Elite also uses ") + text + ": " + dec.check.clashList +
                                       ". The game sees the press too.");
    } else {
        setHotkeyNote(def, "set",
                      strcmp(d.key, "menu") == 0 ? std::string("Menu key is now ") + text + "." : dotted + " = " + text);
    }
}

// One tick of a waiting capture. The whole keyboard, the pad and the joystick
// table are read; the menu's navigation does not run, so no key is two things.
void handleCapture(uint64_t now) {
    State& s = g_s;
    // The row must still be the row (a developer switch rebuilds the pages).
    Page& p = s.pages[s.page];
    if (s.captureEntry < 0 || s.captureEntry >= static_cast<int>(p.entries.size()) ||
        p.entries[s.captureEntry].def != s.captureDef) {
        endCapture();
        return;
    }
    const bool focused = gameHasFocus();
    CaptureSnapshot snap;
    captureSnapshotNow(focused, &snap);
    if (!focused) {
        // Another window has the keyboard: nothing here is for this panel, and what
        // is held when focus comes back is not a press.
        s.capture.begin(snap);
        return;
    }
    const int def = s.captureDef;
    const CaptureStep st = s.capture.step(snap, strcmp(kMenuRows[def].key, "menu") != 0);
    if (st.kind == CaptureKind::Waiting) return;
    s.lastInputMs = now;
    s.aimParked = true;
    RowDecisionInput in;
    buildRowContext(def, &in);
    const CaptureDecision dec = hotkeyDecide(st, in.ctx);
    endCapture();
    applyDecision(def, dec);
}
void closeMenu(const char* why);

// The one dispatcher: every fixed key and every adopted Elite key is a
// MenuNav, so an alias is structurally an alias of a fixed key's action and
// there is no second switch to drift from this one. Back is the only nav
// no fixed key emits (Escape has its own edge in menuTick, because it
// must first abandon a value being typed); it closes the menu, and the
// closing key is captured into the gate's release tail, so Backspace or
// Ctrl reaches the game only after a release and a fresh press.
void dispatchNav(MenuNav nav, uint64_t now) {
    State& s = g_s;
    Page& p = s.pages[s.page];
    switch (nav) {
        case kNavUp: moveHighlight(-1); break;
        case kNavDown: moveHighlight(+1); break;
        case kNavLeft:
        case kNavRight:
            if (!p.status && !p.entries.empty()) {
                const auto& entry = p.entries[p.highlight];
                if (entry.kind == EntryKind::Setting) {
                    stepRow(entry.def, nav == kNavLeft ? -1 : +1, s.shiftHeld ? 5 : 1);
                } else if (entry.kind == EntryKind::PluginSetting) {
                    stepPluginSetting(entry.pluginSetting, nav == kNavLeft ? -1 : +1);
                }
            }
            break;
        case kNavSelect: activateEntry(); break;
        case kNavBack: closeMenu("UI_Back"); break;
        case kNavPageNext: changePage(+1); break;
        case kNavPagePrev: changePage(-1); break;
        // PageUp and PageDown read the explanation beside the row when
        // there is more of it than fits. Tab is what changes the page,
        // so these only fall back to that when nothing can scroll.
        case kNavReadBack:
            if (!scrollTooltip(-3)) changePage(-1);
            break;
        case kNavReadOn:
            if (!scrollTooltip(+3)) changePage(+1);
            break;
        case kNavHome:
            if (!p.status) { p.highlight = 0; moveHighlight(0); if (p.entries.size() && p.entries[0].kind == EntryKind::Heading) moveHighlight(+1); noteHighlightMoved(); s.contentDirty = true; }
            break;
        case kNavEnd:
            if (!p.status && !p.entries.empty()) { p.highlight = static_cast<int>(p.entries.size()) - 1; noteHighlightMoved(); s.contentDirty = true; }
            break;
        case kNavReset:
            if (!p.status && !p.entries.empty() && p.entries[p.highlight].kind == EntryKind::Setting) {
                if (s.resetArmedEntry == p.highlight && now - s.resetArmedMs < kResetArmMs) {
                    const int def = p.entries[p.highlight].def;
                    const MenuRowDef& d = kMenuRows[def];
                    if (isOpenxrRenderScaleRow(d)) {
                        // Only the worn headset's entry goes, never
                        // d.shipped (the empty list, every headset's entry).
                        const ResolutionView v = resolutionView(g_rows[def].value);
                        if (!v.headset) {
                            s.lastWrite = noHeadsetWriteText();
                            s.contentDirty = true;
                        } else if (!resolutionEntryRemovable(v)) {
                            // The key has its own Status line two above;
                            // naming it here overran the 63-byte field.
                            s.lastWrite = "no entry to remove for this headset";
                            s.contentDirty = true;
                        } else {
                            applyResolutionChange(def, v, 0);
                        }
                    } else if (isCockpitGlassDirtRow(d) && cockpitGlassDirtRowDisabled()) {
                        s.lastWrite = cockpitGlassDirtRefusal();
                        s.contentDirty = true;
                    } else if (const char* why = nullptr; dittoRowRefused(d, &why)) {
                        s.lastWrite = why;
                        s.contentDirty = true;
                    } else if (const char* why = nullptr; xessFgRowRefused(d, &why)) {
                        s.lastWrite = why;
                        s.contentDirty = true;
                    } else if (isStationWindowDistanceRow(d) && stationWindowDistanceRowDisabled()) {
                        s.lastWrite = stationWindowDistanceRefusal();
                        s.contentDirty = true;
                    } else if (isRoomsBehindDoorsRow(d) && stationWindowDistanceRowDisabled()) {
                        s.lastWrite = roomsBehindDoorsRefusal();
                        s.contentDirty = true;
                    } else {
                        applyChange(def, d.shipped);
                    }
                    s.resetArmedEntry = -1;
                } else {
                    s.resetArmedEntry = p.highlight;
                    s.resetArmedMs = now;
                    s.contentDirty = true;
                }
            }
            break;
        case kNavCount:
        default:
            break;
    }
}

// The held edit's tick (menu_edit_hold.h), once per menu tick before the keys are read, from the trackers' last poll: is a key that steps a row down (Left and Right,
// the menu's own and Elite's adopted ones), which row is highlighted, which page is shown.
bool stepKeyHeld() {
    const State& s = g_s;
    if (s.padReady && s.padNavigation.stepHeld()) return true;
    for (int i = 0; i < 12; ++i)
        if ((kFixedNavs[i] == kNavLeft || kFixedNavs[i] == kNavRight) && s.keys[i].down) return true;
    for (int i = 0; i < s.aliases.count; ++i)
        if ((s.aliases.alias[i].nav == kNavLeft || s.aliases.alias[i].nav == kNavRight) && s.aliasKeys[i].down) return true;
    return false;
}

int highlightedSettingDef() {
    const State& s = g_s;
    if (s.pages.empty()) return -1;
    const Page& p = s.pages[s.page];
    if (p.status || p.entries.empty() || p.highlight < 0 || p.highlight >= static_cast<int>(p.entries.size())) return -1;
    return p.entries[p.highlight].kind == EntryKind::Setting ? p.entries[p.highlight].def : -1;
}

void tickHeldEdit(uint64_t now) {
    if (!g_held.pending()) return;
    g_held.tick(now, stepKeyHeld(), highlightedSettingDef(), g_s.page);
}

void handleKeys(uint64_t now) {
    State& s = g_s;
    // A hotkey row is waiting for its input: every key, the pad and the HOTAS are the
    // capture's, and the menu's navigation does not run. (So binding Up or Enter cannot
    // also move the highlight; the keys held when the capture ends are primed so they
    // do not act on it afterwards either.)
    if (s.captureEntry >= 0) {
        handleCapture(now);
        return;
    }
    const bool focused = gameHasFocus();
    s.shiftHeld = (GetAsyncKeyState(VK_SHIFT) & 0x8000) != 0;
    bool any = false;
    Page& p = s.pages[s.page];
    // Elite's adopted keys act only while the gate PROVABLY holds the
    // game's keyboard, never while typing, never on a status page: there
    // an adopted key IS a game key, and one press of E would cycle the
    // ship's panel and the menu's page at once. The fixed keys keep their
    // documented, shared behaviour on those pages -- and so does the page
    // pair, which follows Tab. (The predicate itself is evaluated per alias
    // below, since this tick's fixed keys can change its inputs.)
    const bool gateHolds = inputGateHoldsGameKeyboard();
    // While a value is being typed the navigation keys are the editor's:
    // Enter commits, the arrows and Tab are held (Escape cancels, from the
    // tick). Everything else goes into the buffer.
    if (s.editEntry >= 0) {
        if (s.editEntry != p.highlight) cancelEdit();
    }
    if (s.editEntry >= 0) {
        if (handleEditKeys(now, focused)) any = true;
        for (int i = 0; i < 12; ++i) {
            const int n = pollKey(s.keys[i], now, focused);
            if (!n) continue;
            any = true;
            if (i == kEnter) commitEdit();
        }
        // The adopted keys are typing keys here (W, A, S, D, Space...):
        // tracked and swallowed, so one still held when Enter writes the
        // value is parked until released rather than fired on its menu
        // meaning.
        for (int i = 0; i < s.aliases.count; ++i) pollKey(s.aliasKeys[i], now, focused, false);
        if (any) {
            s.lastInputMs = now;
            s.aimParked = true;
        }
        return;
    }
    // Not typing: the typing keys are tracked against their REAL state and
    // swallowed, so one held down before an edit begins is parked and does
    // not fire the moment it does. (The old poll passed focused=false,
    // which forced every tracker to "up" each tick and tracked nothing --
    // the opposite of what its comment said; beginEdit's prime is the
    // second guard.)
    for (int i = 0; i < kEditKeyCount; ++i) pollKey(s.editKeys[i], now, focused, false);
    for (int i = 0; i < 12; ++i) {
        const int n = pollKey(s.keys[i], now, focused);
        if (!n) continue;
        any = true;
        dispatchNav(i == kTab && s.shiftHeld ? kNavPagePrev : kFixedNavs[i], now);
    }
    // Elite's own keys, through the same trackers and the same dispatcher.
    // A page key is edge-only (menu_keys.h, `repeats`): a repeat tick is
    // one where the tracker was already down. Swallowed edges are counted
    // for the held-back line below. The predicate is asked afresh before
    // EACH alias, not once for the tick: the fixed loop above, or an
    // earlier alias, can have opened a row for typing (Enter on a Number
    // row) or moved to a status page (Tab onto Monitor) this very tick,
    // and a W still held in its repeat train would otherwise fire on the
    // stale answer -- moving the highlight off the row just opened, so the
    // next tick's check cancelled the edit, or paging a second time from a
    // page where aliases are inert. Asked afresh, the held key is parked
    // until released, the swallow-until-release rule. The page pair is the
    // exception and follows Tab (menuAliasMayActNav): on Monitor and Status
    // it acts, and reaches the ship as Tab does there -- asked for after
    // the first flight, when Q/E did nothing on the very pages a player
    // wants to leave.
    bool swallowedEdge = false;
    for (int i = 0; i < s.aliases.count; ++i) {
        const MenuAlias& a = s.aliases.alias[i];
        KeyRepeat& k = s.aliasKeys[i];
        const bool wasDown = k.down;
        const bool isDown = focused && rawKeyDown(a.vk);
        const bool liveNow =
            menuAliasMayActNav(a.nav, gateHolds, s.editEntry >= 0, s.pages[s.page].status);
        const int n = keyRepeatStep(k, isDown, now, liveNow);
        if (!liveNow && isDown && !wasDown && !menuAliasFollowsTab(a.nav)) swallowedEdge = true;
        if (!n) continue;
        if (!a.repeats && wasDown) continue;
        any = true;
        dispatchNav(a.nav, now);
        if (!s.open) return;   // Back closed the menu
    }
    if (any) {
        s.lastInputMs = now;
        s.aimParked = true;
    }
    if (s.resetArmedEntry >= 0 && now - s.resetArmedMs >= kResetArmMs) {
        s.resetArmedEntry = -1;
        s.contentDirty = true;
    }
    // A rig where the flag is set but the game's keyboard has never been
    // seen reaching a door ("Tab boosts"): the aliases stay inert there by
    // design, and the log says so once, on the first swallowed press after
    // the open's own settling tick. `p` was bound at the top of the tick
    // and a fixed Tab may have moved the page since: read the page afresh.
    const bool statusNow = s.pages[s.page].status;
    if (swallowedEdge && !s.aliasHeldBackNoted && s.open && !statusNow && s.privateWanted &&
        inputGatePrivate() && !gateHolds && now - s.openedMs > 500) {
        s.aliasHeldBackNoted = true;
        Log::get().note("menu keys: your Elite panel keys are held back until the game's keyboard "
                        "is seen reaching the gate (the 'keyboard gate: the game's captured "
                        "keyboard is reaching the gate' line); the menu's own keys work meanwhile.");
    }
    // The legend follows the live predicate, never mere adoption: one extra
    // raster on the tick after open, so it never names a dead key.
    const bool legendLive = s.aliases.adopted && menuAliasMayAct(gateHolds, false, statusNow);
    if (legendLive != s.aliasesLiveShown) {
        s.aliasesLiveShown = legendLive;
        s.contentDirty = true;
    }
}

// The flat panel chooses one slot actually used by Elite. Merely seeing a
// connected controller in EDVR's own raw watcher is not proof of a game door.
void preparePadNavigation(uint64_t now, bool visibleFocused) {
    State& s = g_s;
    const bool wasReady = s.padReady;
    if (!s.open) {
        inputGateSetPadPrivate(false, -1);
        s.padReady = false;
        if (wasReady) s.contentDirty = true;
        return;
    }
    xinputWatchTick();
    uint16_t buttons = 0;
    if (s.padIndex >= 0 &&
        (!xinputSlotSnapshot(static_cast<unsigned>(s.padIndex), &buttons) ||
         !inputGatePadSeen(s.padIndex))) {
        inputGateSetPadPrivate(false, -1);
        s.padIndex = -1;
        s.padNavigation.prime(0);
    }
    if (visibleFocused && s.padIndex < 0) {
        for (unsigned i = 0; i < 4; ++i) {
            if (!inputGatePadSeen(static_cast<int>(i)) || !xinputSlotSnapshot(i, &buttons)) continue;
            s.padIndex = static_cast<int>(i);
            s.padNavigation.prime(buttons);
            break;
        }
    }
    const bool connected = s.padIndex >= 0 &&
        xinputSlotSnapshot(static_cast<unsigned>(s.padIndex), &buttons);
    inputGateSetPadPrivate(visibleFocused && connected, s.padIndex);
    s.padReady = visibleFocused && connected && inputGatePadPrivate(s.padIndex);
    if (s.padReady != wasReady) s.contentDirty = true;
    if (!s.padReady) s.padNavigation.prime(buttons);
    if (s.padReady && !s.padReadyNoted) {
        s.padReadyNoted = true;
        Log::get().note("menu: flat controller navigation active in proven private slot %d; "
                        "DPad moves/steps, A selects/commits, B cancels/closes, LB/RB change page.",
                        s.padIndex);
    }
    (void)now;
}

void handlePadNavigation(uint64_t now) {
    State& s = g_s;
    if (!s.open || !s.padReady) return;
    // Controller ownership is independent of the keyboard door. Do not reuse
    // a stale modifier from a frame where handleKeys could not run.
    s.shiftHeld = rawKeyDown(VK_SHIFT);
    uint16_t buttons = 0;
    if (!xinputSlotSnapshot(static_cast<unsigned>(s.padIndex), &buttons)) return;
    if (s.captureEntry >= 0) {
        // Captured inputs never double as navigation, even on the completion tick.
        s.padNavigation.prime(buttons);
        return;
    }
    for (int i = 0; i < kMenuPadCount; ++i) {
        const bool editing = s.editEntry >= 0;
        const int n = s.padNavigation.step(i, buttons, now, !editing || i == 4 || i == 5);
        if (!n) continue;
        s.lastInputMs = now;
        s.aimParked = true;
        if (editing) {
            if (i == 4) commitEdit();
            else if (i == 5) cancelEdit();
        } else dispatchNav(kMenuPadNavs[i], now);
        if (!s.open) return;
        if (s.captureEntry >= 0) {
            s.padNavigation.prime(buttons);
            return;
        }
    }
}

// ---------------------------------------------------------------------------
// Head-aim

// Rotate and translate the current head into the anchor's frame: org is
// the head's position, dir its forward, both in anchor space.
bool headRayInAnchor(float org[3], float dir[3]) {
    const State& s = g_s;
    if (!s.anchorValid) return false;
    float c[12];
    if (!headPose(c)) return false;
    const float* a = s.anchor;
    const float dt[3] = {c[3] - a[3], c[7] - a[7], c[11] - a[11]};
    // World forward of the current head: R * (0,0,-1) = the negated third column.
    const float fw[3] = {-c[2], -c[6], -c[10]};
    for (int i = 0; i < 3; ++i) {
        // Ra^T * v: dot with Ra's i-th column.
        org[i] = a[0 * 4 + i] * dt[0] + a[1 * 4 + i] * dt[1] + a[2 * 4 + i] * dt[2];
        dir[i] = a[0 * 4 + i] * fw[0] + a[1 * 4 + i] * fw[1] + a[2 * 4 + i] * fw[2];
    }
    return true;
}

void handleAim(uint64_t now) {
    State& s = g_s;
    if (s.aimMode == 1) return;
    // A look that wanders must not take the row out from under a value
    // being typed, or one waiting for its key.
    if (s.editEntry >= 0 || s.captureEntry >= 0) return;
    Page& p = s.pages[s.page];
    if (p.status || p.entries.empty()) return;
    float org[3], dir[3];
    if (!headRayInAnchor(org, dir)) return;
    const float aspect = menuPanelAspect();
    if (!(aspect > 0.0f)) return;
    // The whole panel, strip included: the hit test works in the bitmap's
    // own coordinates, and menuPanelLineAt rejects the strip itself.
    const float halfW = panelHalfW(cardWidthDeg(), tooltipsOn());
    const float halfH = halfW * aspect;
    const float shift = panelShift(halfW, tooltipsOn());
    float su = 0.0f, sv = 0.0f;
    int line = -1;
    const bool onPanel = menuPanelHit(org, dir, s.distance, s.curve, halfW, halfH, shift, &su, &sv);
    if (onPanel) {
        line = menuPanelLineAt(su, 1.0f - sv);
        // Reading the tooltip is using the menu. Without this, resting on
        // the card generates no input at all and an idle_dismiss set by
        // hand would close the panel mid-sentence.
        s.lastInputMs = now;
    }
    // The line index is into the CONTENT's window; map it to an entry.
    int entry = -1;
    if (line >= 0) {
        entry = p.scroll + line;
        if (entry >= static_cast<int>(p.entries.size())) entry = -1;
        else if (p.entries[entry].kind == EntryKind::Heading) entry = -1;
    }
    if (entry == s.aimLast) {
        if (s.aimSameCount < 1000) ++s.aimSameCount;
    } else {
        s.aimLast = entry;
        s.aimSameCount = 0;
    }
    if (entry < 0) return;
    // Parked after a key press until the look moves two rows away.
    if (s.aimParked) {
        if (abs(entry - p.highlight) >= 2) s.aimParked = false;
        else return;
    }
    // Hysteresis: a resting head must not flicker the highlight. Three
    // consecutive ticks on the new row (about 33 ms), and the row must be
    // a neighbour crossed decisively or a jump.
    if (entry != p.highlight && s.aimSameCount >= 3) {
        p.highlight = entry;
        s.resetArmedEntry = -1;
        noteHighlightMoved();
        s.contentDirty = true;
        s.lastInputMs = now;
    }
}

// ---------------------------------------------------------------------------
// Open, close, anchor

// Anchor the panel where the head is looking, UPRIGHT IN THE WORLD: the
// anchor's yaw and pitch are the head's look direction's, its roll is
// zero, so the panel's edges are level whatever tilt the head had at the
// summon (the first build latched the whole head pose, roll included, and
// a head cocked at F8 got a cocked menu -- flown 2026-09-07). The offsets
// add to those angles: zero and zero is where you are looking; a toast
// sits a little below. R = Ry(yaw) * Rx(pitch), no Rz.
void latchAnchor(float yawDeg, float pitchDeg) {
    State& s = g_s;
    float c[12];
    if (!headPose(c)) {
        s.anchorValid = false;
        return;
    }
    // The look direction is minus the pose's third column; its yaw is
    // read on the horizon, its pitch from its rise. Looking straight up or
    // down leaves no horizon to read a yaw from, so the head's up axis
    // stands in (it points along the horizon then: forward when looking
    // down, backward when looking up).
    float fx = -c[2], fy = -c[6], fz = -c[10];
    float hx = fx, hz = fz;
    if (hx * hx + hz * hz < 0.05f * 0.05f) {
        const float sgn = fy < 0.0f ? 1.0f : -1.0f;
        hx = sgn * c[1];
        hz = sgn * c[9];
    }
    const float yaw = atan2f(-hx, -hz) + yawDeg * 0.0174532925f;
    const float rise = fy > 1.0f ? 1.0f : (fy < -1.0f ? -1.0f : fy);
    const float pitch = asinf(rise) + pitchDeg * 0.0174532925f;
    const float cy = cosf(yaw), sy = sinf(yaw), cp = cosf(pitch), sp = sinf(pitch);
    // Ry(yaw) * Rx(pitch), row-major, with the head's position.
    const float out[12] = {cy, sy * sp, sy * cp, c[3],
                           0.0f, cp, -sp, c[7],
                           -sy, cy * sp, cy * cp, c[11]};
    memcpy(s.anchor, out, sizeof(out));
    s.anchorValid = true;
    publishMenuAnchor(out);
}

void openMenu(uint64_t now) {
    State& s = g_s;
    const MenuProfilePolicy pol = menuPolicyFor(runtimeFlatProfile());
    const bool world = pol.anchor == MenuAnchor::World;
    if (world) {
        if (!glitchConsumerPresent() && !nativeMenuAvailable()) {
            if (!s.noConsumerNoted) {
                s.noConsumerNoted = true;
                Log::get().note("menu: the menu key was pressed, but no compositor consumer has "
                                "hooked the compositor, so there is no door to draw the panel "
                                "at. The menu stays closed and the keyboard stays the game's. "
                                "See the runtime diagnosis in this log.");
                vrRuntimeExplainOnce();
            }
            return;
        }
        if (!s.aimPromptUp) s.aimPromptWide = false;   // F177: an ordinary open while the wide card was fading takes the player's own width back
        latchAnchor(0.0f, 0.0f);
        if (!s.anchorValid) {
            if (!s.noPoseNoted) {
                s.noPoseNoted = true;
                Log::get().note("menu: no head pose has been published yet, so the panel has "
                                "nowhere to anchor. Try again once the headset is tracking.");
            }
            return;
        }
    }
    inputGateInstall();
    if (pol.padNavigation) {
        s.padIndex = -1;
        s.padReady = false;
        s.padReadyNoted = false;
        s.padNavigation.prime(0);
        inputGateSetPadPrivate(false, -1);
    }
    // Every tracker is seeded from the raw key: one held as the menu opens
    // -- W for thrust, Down on the way in -- does nothing until released
    // and pressed afresh. handleKeys runs only while open, so before this
    // a Down held through the summon fired once on the first tick and then
    // repeated; with W/S adopted (held constantly for thrust) the seed is
    // required, not optional, and it changes the fixed keys the same way.
    for (KeyRepeat& k : s.keys) keyRepeatPrime(k, rawKeyDown(k.vk));
    for (KeyRepeat& k : s.editKeys) keyRepeatPrime(k, rawKeyDown(k.vk));
    if (pol.adoptGameKeys) {
        for (int i = 0; i < s.aliases.count; ++i) {
            keyRepeatPrime(s.aliasKeys[i], rawKeyDown(s.aliasKeys[i].vk));
        }
    }
    // Rebuild from the refreshed parents. Flat also needs a rebuild each time it opens.
    const bool parentsChanged = !s.reconcileAfterPoll && refreshRowValues();
    if (parentsChanged || !world || s.developer != s.developerBuilt) buildPages();
    if (menuProfileHasPage(MenuPageSource::Hotkeys, runtimeFlatProfile())) {
        // Elite's bindings are read for the Hotkeys page's badges when the menu opens (and again
        // when Elite rewrites them: VR only, the flat profile does not read them, see menuAdoptGameBindings), never per frame; nothing from a capture survives a close.
        s.clashStale = true;
        s.captureEntry = -1;
        s.noteUntilMs = 0;
    }
    s.open = true;
    s.openedMs = now;
    s.lastInputMs = now;
    s.highlightSinceMs = now;
    s.tooltipUp = false;
    s.contentDirty = true;
    if (world) {
        s.lastDrawnMs = now;   // grace: the first draw has not had a chance yet
        s.aimParked = false;
        s.toastUp = false;
        s.toastAlpha = 0.0f;
        s.overlayUp = false;
        s.overlayAlpha = 0.0f;
    } else {
        s.lastDrawn = menuDrawnValue();
        s.lastDrawnMs = 0;
        s.escapeDown = rawKeyDown(VK_ESCAPE);
        s.flatNativeScaleShown = flatRuntimeNativeScale();
        s.flatSettingsForce = true;   // Elite's graphics files are looked at when the panel opens
        s.alpha = 1.0f;
    }
    starGlowBloomMenuOpened();   // Elite's Bloom option is read again when the Star glow is above 100 (flat: the files are looked at when the panel opens)
    if (world) {
        perfMonitorNoteEvent(kEvMenu);
        Log::get().note("menu: open (%s, %.1f m, keys %s).", s.pages[s.page].name,
                        static_cast<double>(s.distance), s.privateWanted ? "private" : "shared");
    } else {
        Log::get().note("menu: flat graphics panel open; keyboard %s.",
                        s.privateWanted ? "private" : "shared");
    }
}

void aimPromptClosed();   // F177, below

void closeMenu(const char* why) {
    State& s = g_s;
    g_held.flush(EditFlush::Close);   // a held edit is written now, open or not: a close is never the end of an edit
    if (!s.open) return;
    s.open = false;
    cancelEdit();
    endCapture();
    s.resetArmedEntry = -1;
    inputGateSetPrivate(false);
    inputGateSetPadPrivate(false, -1);
    s.padReady = false;
    if (menuPolicyFor(runtimeFlatProfile()).primesHotkeysOnClose) hotkeysPrimeAll(); // a held navigation key must not become a hotkey on close
    perfMonitorNoteEvent(kEvMenu);
    Log::get().note("menu: closed (%s).", why);
    // Changes still waiting for a restart: say so once, now the open menu's badges and footer are gone. Not at a profile switch: the pending state
    // belongs to the profile being left (menuProfileSwitch retakes the snapshot).
    if (strcmp(why, "profile switch") != 0) {
        char notice[64];
        menuRestartCloseNotice(pendingRestartCount(), notice, sizeof(notice));
        if (notice[0]) menuShowNotice(notice);
    }
    if (s.aimPromptUp) aimPromptClosed();
}

// F177: the aiming choice page leaves with the menu. A close that was not a pick (Esc, the menu key, idle, a tracking change) says "later" and writes nothing; the page is rebuilt away and the menu
// goes back to the page it had shown before it.
void aimPromptClosed() {
    State& s = g_s;
    s.aimPromptUp = false;   // aimPromptWide stays until the card has faded, so the geometry and the raster agree
    if (!s.aimPromptPicked) Log::get().note("%s", aimprompt::kLogLater);
    buildPages();
    s.page = s.aimPromptReturnPage >= 0 && s.aimPromptReturnPage < static_cast<int>(s.pages.size()) ? s.aimPromptReturnPage : 0;
    s.contentDirty = true;
}

// F177: opens the menu on the aiming choice page; false when the menu could not open (no compositor door yet, no head pose), with the pages as they were.
bool openAimPrompt(uint64_t now) {
    State& s = g_s;
    s.aimPromptReturnPage = s.page;
    s.aimPromptUp = true;
    s.aimPromptWide = true;
    buildPages();
    openMenu(now);
    if (s.open) return true;
    s.aimPromptUp = false;
    s.aimPromptWide = false;
    buildPages();
    s.page = s.aimPromptReturnPage >= 0 && s.aimPromptReturnPage < static_cast<int>(s.pages.size()) ? s.aimPromptReturnPage : 0;
    return false;
}

// F177: the reason the page will not open, said once a session.
void aimPromptNoteNotShown(const char* reason) {
    State& s = g_s;
    if (s.aimPromptNoted) return;
    s.aimPromptNoted = true;
    char line[200];
    aimprompt::formatNotShown(line, sizeof(line), reason);
    Log::get().note("%s", line);
}

// Seconds since the game's process was created, for the line that says when the page opened.
double secondsSinceProcessStart() {
    FILETIME created{}, exited{}, kernel{}, user{}, nowFt{};
    if (!GetProcessTimes(GetCurrentProcess(), &created, &exited, &kernel, &user)) return 0.0;
    GetSystemTimeAsFileTime(&nowFt);
    ULARGE_INTEGER a{}, b{};
    a.LowPart = created.dwLowDateTime;
    a.HighPart = created.dwHighDateTime;
    b.LowPart = nowFt.dwLowDateTime;
    b.HighPart = nowFt.dwHighDateTime;
    return b.QuadPart > a.QuadPart ? static_cast<double>(b.QuadPart - a.QuadPart) / 1.0e7 : 0.0;
}

// The page opened: never again this session, and the line says on which frame and how long after the game started.
void aimPromptNoteShown(aimprompt::Frame frame) {
    State& s = g_s;
    s.aimPromptShown = true;
    s.aimPromptNoted = true;   // it showed: no "not shown" line follows
    char line[160];
    aimprompt::formatShown(line, sizeof(line), frame, secondsSinceProcessStart());
    Log::get().note("%s", line);
}

// F177, F188, F190: once a session, in the headset, the menu opens itself on the aiming choice page (menu_aim_prompt.h decides; the facts are the menu's own). The door is the first Submit of Elite's
// eye frames (the compositor consumer's or the native menu's pose): at game load that comes with the splash, before the game's first rendered scene, and in a session that began flat it comes
// after the player turned 3D on. The page opens 2 s after the door is first ready in this stretch of the VR profile.
void aimPromptTick(uint64_t now) {
    State& s = g_s;
    if (s.aimPromptShown || s.aimPromptGaveUp) return;
    aimprompt::Trigger t;
    t.vr = !runtimeFlatProfile();
    t.keyOn = s.aimPromptKeyOn;
    t.nativeOnFoot = s.nativeOnFootKeyOn;
    t.menuOpen = s.open;
    t.shownThisSession = s.aimPromptShown;
    t.focused = gameHasFocus();
    const aimprompt::Decision d = aimprompt::decide(t);
    if (d.verdict == aimprompt::Verdict::NotShown) {
        aimPromptNoteNotShown(d.reason);
        return;
    }
    if (d.verdict != aimprompt::Verdict::Show || now < s.aimPromptNextTryMs) return;
    s.aimPromptNextTryMs = now + aimprompt::kRetryMs;
    // The door is asked first, so a try before the first Submit says nothing: openMenu would note a menu key press that never happened.
    float headNow[12];
    const bool doorReady = (glitchConsumerPresent() || nativeMenuAvailable()) && headPose(headNow);
    if (aimprompt::stepFor(&s.aimPromptDoor, doorReady, now) != aimprompt::Step::Open) return;   // waiting for the door, or settling: nothing is tried and nothing counts
    const bool scenePast = sceneArrived();
    const bool opened = openAimPrompt(now);
    switch (aimprompt::afterAttempt(opened, doorReady, &s.aimPromptFailedWithDoor)) {
        case aimprompt::Retry::Opened:
            aimPromptNoteShown(aimprompt::frameFor(false, s.aimPromptAfterSwitch, scenePast));
            break;
        case aimprompt::Retry::GiveUp:
            s.aimPromptGaveUp = true;
            aimPromptNoteNotShown("the menu could not open in 10 s although the compositor door and a head pose were ready");
            break;
        case aimprompt::Retry::TryAgain:
            break;
    }
}

// F190: the player's first opening of the menu in the headset, before the page has shown this session, opens it on the aiming choice page in place of its usual one. Returns true when the key
// press was taken (the page is up, or the menu could not open and said why); false when the usual open follows. A give-up of the tick above does not stop it: the player opening the menu is
// the door being ready.
bool aimPromptOnFirstMenuOpen(uint64_t now) {
    State& s = g_s;
    aimprompt::Trigger t;
    t.vr = !runtimeFlatProfile();
    t.keyOn = s.aimPromptKeyOn;
    t.nativeOnFoot = s.nativeOnFootKeyOn;
    t.menuOpen = s.open;
    t.shownThisSession = s.aimPromptShown;
    t.focused = true;
    if (!aimprompt::opensOnFirstMenu(t)) return false;
    if (openAimPrompt(now)) aimPromptNoteShown(aimprompt::frameFor(true, s.aimPromptAfterSwitch, sceneArrived()));
    return true;
}

}  // namespace

// Called at a profile switch, render thread, frame boundary. The menu closes; the flat panel's raster and its device objects
// are let go by calling menuPanelFlatResize directly (menuFlatResize returns early unless the flat profile is active, and the
// profile now active may be VR); and the first-time block of menuConfigure runs again under the new profile. Safe when the menu
// never configured: menuPanelFlatResize tests each pointer, and inputGateSetPrivate(false) is a no-op while the flag is clear.
void menuProfileSwitch() {
    State& s = g_s;
    if (s.open) closeMenu("profile switch");
    // Pending row values and toast marks describe the profile being left.
    for (RowState& row : g_rows) row.edits.discard();
    s.menuWroteDotted.clear();
    s.reconcileAfterPoll = false;
    // The outgoing profile's flat notice, queued or on screen, goes with it: Config::switchProfile clears the AA comparison override it described.
    s.flatNotice.clear();
    s.screenNotice.clear();
    s.monitorPanelOpen = false;   // session state: the incoming profile starts with the monitor panel down
    s.monitorPanel.clear();
    inputGateSetPrivate(false);
    menuPanelFlatResize();
    s.lastDrawn = menuDrawnValue();
    s.lastDrawnMs = 0;
    s.contentDirty = true;
    s.configured = false;
    // F190: the next stretch of the VR profile starts its own door, its settle and its count of failed tries. The profile still answers for the one being left (commitPosted calls this before it
    // sets the new one), so a profile that is not VR (flat, or the pass-through of a VR-only install on a game started flat) means the next stretch begins with a switch to VR. A "not shown"
    // reason said in the flat profile does not stand for the VR one.
    s.aimPromptDoor = aimprompt::Door{};
    s.aimPromptFailedWithDoor = 0;
    s.aimPromptAfterSwitch = !runtimeVrProfile();
    if (!s.aimPromptShown) s.aimPromptNoted = false;
}

bool menuIsConfigured() { return g_s.configured; }

sgb::Bloom menuStarGlowBloom() { return g_s.starGlowBloom.state(); }

bool menuFlatPadOwnsHotkey(uint16_t buttons, uint8_t trigger) {
    const State& s = g_s;
    if (!runtimeFlatProfile() || !s.open || !s.padReady || !gameHasFocus() ||
        !inputGatePadPrivate(s.padIndex) || !menuPadOwnsButton(buttons, trigger)) return false;
    // The existing menu binding still has to reach menuTick, which decides
    // whether a press closes the panel or becomes navigation.
    const HotkeyBinding& summon = s.summon.binding();
    return summon.kind != HotkeyKind::Pad || summon.padButtons != buttons ||
           summon.padTrigger != trigger;
}

// ---------------------------------------------------------------------------

void menuAdoptGameBindings(bool enabled, const char* why) {
    State& s = g_s;
    s.readGameBindings = enabled;
    s.clashStale = true;   // the Hotkeys page checks its keys against these same files
    if (!enabled) {
        memset(s.aliasSlots, 0, sizeof(s.aliasSlots));
        memset(&s.aliases, 0, sizeof(s.aliases));
        for (KeyRepeat& k : s.aliasKeys) {
            k.vk = 0;
            keyRepeatPrime(k, false);
        }
        s.aliasSource = 1;
        s.contentDirty = true;
        Log::get().note("menu keys: not read from Elite (hotkey.read_game_bindings = 0); the "
                        "menu's own keys only.");
        return;
    }
    for (int i = 0; i < kMenuUiElementCount; ++i) {
        eliteBindsLookupSlots(kMenuUiElements[i].element, kEliteKeyAllowModifierMain,
                              &s.aliasSlots[i]);
    }
    const bool changed = resolveAliases();
    if (!why) {
        logAliasOutcome("");
    } else if (changed) {
        char prefix[96];
        snprintf(prefix, sizeof(prefix), "%s -- ", why);
        logAliasOutcome(prefix);
    } else {
        // Silence here is indistinguishable from the re-read being dead
        // (the camera keys learned this in the field), so the no-change
        // case says so.
        Log::get().note("menu keys: your Elite bindings files changed, but the panel keys read "
                        "the same as before.");
    }
}

// The switch for Elite's panel keys (menuConfigure, for the profiles that adopt them).
static void menuAdoptGameBindingsSwitch(Config& cfg, bool summonChanged, const std::string& key) {
    State& s = g_s;
    // Elite's panel keys follow the same switch as the camera keys. The
    // live flip is handled HERE and not by device_hook's fingerprint poll:
    // if the files did not change while the setting was off, the
    // fingerprint still matches and that poll never re-reads. A summon key
    // change re-resolves the cached slots without a file read (R3: a
    // panel key that is the new menu key, or half of its chord, is dropped;
    // the old key leaves hotkey.cpp's registry with the binding, and the tick
    // below re-resolves the aliases when the registry changes).
    {
        const bool read = cfg.getBool("hotkey.read_game_bindings", true);
        if (s.configured && s.aliasSource != 0 && read != s.readGameBindings) {
            if (read) {
                Log::get().note("menu keys: hotkey.read_game_bindings turned on; reading your "
                                "Elite panel keys now.");
            }
            menuAdoptGameBindings(read, nullptr);
        } else if (s.configured && summonChanged && s.aliasSource >= 3) {
            if (resolveAliases()) {
                char prefix[96];
                snprintf(prefix, sizeof(prefix), "hotkey.menu changed to %s; re-resolved -- ",
                         key.c_str());
                logAliasOutcome(prefix);
            }
        }
    }
}

// menu.tooltip_delay, in both profiles (the flat allow-list carries it, flat_profile_keys.h). Under a third of a second is not a dwell, it is a flicker:
// those values, and 0, mean no tooltip at all.
static float menuReadTooltipDelay(Config& cfg) {
    float delay = cfg.getFloat("menu.tooltip_delay", 1.5f);
    if (!(delay >= 0.3f)) delay = 0.0f;
    if (delay > 10.0f) delay = 10.0f;
    return delay;
}

// The frame-rate keys (2026-11-19). menu.fps_overlay (off | compact | detailed; the old on and off still read) is the head-locked readout, VR only: a profile
// with the monitor panel (flat) does not read it, and its readout is off. menu.monitor_panel_view (full | detailed | compact) is what that panel shows, flat
// only. menu.fps_overlay_lock, the line at the top of the open menu card, is read in both and depends on neither. The yaw and pitch are the headset's and
// are read, with their defaults, in both.
static void menuReadFpsOverlayKeys(Config& cfg, bool monitorPanelProfile) {
    State& s = g_s;
    const FpsOverlayMode mode =
        monitorPanelProfile ? FpsOverlayMode::Off : parseFpsOverlay(cfg.getString("menu.fps_overlay", "off").c_str());
    const MonitorPanelView view =
        monitorPanelProfile ? parseMonitorPanelView(cfg.getString("menu.monitor_panel_view", "full").c_str()) : MonitorPanelView::Full;
    const bool ovLock = cfg.getBool("menu.fps_overlay_lock", false);
    float yaw = cfg.getFloat("menu.fps_overlay_yaw", 0.0f);
    float pitch = cfg.getFloat("menu.fps_overlay_pitch", 20.0f);
    if (!(yaw >= -60.0f) || yaw > 60.0f) yaw = 0.0f;
    if (!(pitch >= -45.0f) || pitch > 45.0f) pitch = 20.0f;
    if (s.configured && mode != s.overlayMode) {
        Log::get().note("menu: the frame-rate overlay is %s.", fpsOverlayWord(mode));
        s.overlayTextMs = 0;   // the next tick builds the new shape at once
        s.overlayText.clear();
    }
    if (monitorPanelProfile && (!s.configured || view != s.monitorView)) {
        // At configure too (a profile switch clears s.configured): a flight log says which view F5 will show.
        Log::get().note("menu: the monitor panel view is %s (menu.monitor_panel_view).", monitorPanelViewWord(view));
        s.monitorTextMs = 0;   // up now: the next tick builds the new view at once
    }
    s.monitorView = view;
    if (s.configured && ovLock != s.overlayLock) {
        Log::get().note("menu: the frame-rate line at the top of the menu is %s.", ovLock ? "on" : "off");
        if (s.open) s.contentDirty = true;
    }
    s.overlayMode = mode;
    s.overlay = mode != FpsOverlayMode::Off;
    s.overlayLock = ovLock;
    s.overlayYaw = yaw;
    s.overlayPitch = pitch;
}

// The [menu] keys: the profiles that read them (menu_policy.h) -- the flat profile reads none, and its values are the policy's.
static void menuReadMenuKeys(Config& cfg) {
    State& s = g_s;
    const std::string kb = cfg.getString("menu.keyboard", "private");
    s.privateWanted = _stricmp(kb.c_str(), "shared") != 0;
    const std::string aim = cfg.getString("menu.aim", "keys");
    s.aimMode = _stricmp(aim.c_str(), "head") == 0 ? 0 : _stricmp(aim.c_str(), "keys") == 0 ? 1 : 2;
    float d = cfg.getFloat("menu.distance", 1.4f);
    if (!(d >= 0.5f) || d > 5.0f) d = 1.4f;
    s.distance = d;
    float c = cfg.getFloat("menu.curve", 0.2f);
    if (!(c >= 0.0f) || c > 0.9f) c = 0.2f;
    s.curve = c;
    float t = cfg.getFloat("menu.text_degrees", 1.1f);
    if (!(t >= 0.6f) || t > 3.0f) t = 1.1f;
    if (s.configured && t != s.textDeg) {
        // VR's head-locked readout has its own reference raster. Make a text
        // setting edit wake its half-second refresh even when the measured
        // line itself has not changed.
        s.overlayTextMs = 0;
    }
    s.textDeg = t;
    float w = cfg.getFloat("menu.width_degrees", 30.0f);
    if (!(w >= 16.0f) || w > 45.0f) w = 30.0f;
    s.idleSeconds = cfg.getIntInRange("menu.idle_dismiss", 0, 0, 600);
    s.tooltipDelayS = menuReadTooltipDelay(cfg);
    // With a tooltip beside it, the panel reaches out to
    // atan(2.14 * tan(w/2)) on the right -- 29.8 degrees at the default
    // width, 41.5 at the widest. Past about 35 the strip leaves one eye's
    // frustum on most headsets and the card renders to one eye only, which
    // is the worst possible thing to do to text somebody has stopped to
    // read. So the card is held to 36 degrees while tooltips are on.
    if (s.tooltipDelayS > 0.0f && w > 36.0f) {
        if (!s.tipWidthNoted) {
            s.tipWidthNoted = true;
            Log::get().note(
                "menu: width_degrees = %.0f is held to 36 while the settings tooltip is on, "
                "because the card beside the panel would otherwise reach past 35 degrees and "
                "be seen by one eye only. Set menu.tooltip_delay = 0 to have the full width "
                "back without it.",
                static_cast<double>(w));
        }
        w = 36.0f;
    }
    // The bitmap changes shape when either of these does, and nothing else
    // would ask for the raster that follows: no [menu] key is a menu row,
    // so this is the hand-edit-while-it-is-up path.
    if (s.configured && (w != s.widthDeg || (s.tooltipDelayS > 0.0f) != s.tooltipsWere)) {
        s.contentDirty = true;
    }
    s.widthDeg = w;
    s.tooltipsWere = s.tooltipDelayS > 0.0f;
    s.toasts = cfg.getBool("menu.toasts", true);
    s.aimPromptKeyOn = cfg.getBool("menu.aim_choice_prompt", true);   // F177
    s.nativeOnFootKeyOn = _stricmp(cfg.getString("fix.native_on_foot", "on").c_str(), "on") == 0;
    const bool dev = cfg.getBool("menu.developer", false);
    if (dev != s.developer) {
        s.developer = dev;
        if (s.configured) buildPages();
    }
}

void menuConfigure(Config& cfg) {
    State& s = g_s;
    const bool flat = runtimeFlatProfile();
    if (!flat && !runtimeVrProfile()) {
        s.configured = false;
        s.summon.setBinding("");
        s.monitorKey.setBinding("");
        s.monitorKeyName.clear();
        s.monitorPanelOpen = false;
        return;
    }
    const MenuProfilePolicy pol = menuPolicyFor(flat);
    const std::string key = cfg.getString("hotkey.menu", "F8");
    const bool summonChanged = key != s.summonName || !s.configured;
    if (summonChanged) {
        s.summonName = key;
        s.summon.setBinding(key.c_str());
        if (pol.anchor == MenuAnchor::World && !s.summon.bound() && !key.empty()) {
            Log::get().note("menu: hotkey.menu = \"%s\" bound nothing (the line above says "
                            "why), so the menu cannot be summoned this session.",
                            key.c_str());
        }
    }
    // The flat monitor panel's key (hotkey.monitor_panel; flat only, flat_profile_keys.h). VR does not read it: its binding is cleared, so nothing is watched.
    {
        std::string monKey;
        if (pol.monitorPanel) monKey = cfg.getString("hotkey.monitor_panel", "F5");
        if (monKey != s.monitorKeyName || !s.configured) {
            s.monitorKeyName = monKey;
            s.monitorKey.setBinding(monKey.c_str());
            if (pol.monitorPanel) {
                if (monKey.empty()) {
                    Log::get().note("menu: the monitor panel key is off (hotkey.monitor_panel is empty).");
                } else if (!s.monitorKey.bound()) {
                    Log::get().note("menu: hotkey.monitor_panel = \"%s\" bound nothing (the line above says why), so the monitor panel cannot be shown this session.",
                                    monKey.c_str());
                } else {
                    Log::get().note("menu: monitor panel key %s (hotkey.monitor_panel).", monKey.c_str());
                }
            }
        }
        if (!s.monitorKey.bound()) s.monitorPanelOpen = false;   // nothing could put it away again
    }
    if (pol.adoptGameKeys) menuAdoptGameBindingsSwitch(cfg, summonChanged, key);
    if (pol.readsMenuKeys) {
        menuReadMenuKeys(cfg);
    } else {
        // The flat profile reads no [menu] key (src/common/flat_profile_keys.h): the policy's values stand in, and nothing a VR session left in the
        // State (a width, a toast switch, the overlay) is read in flat.
        s.privateWanted = pol.keyboardAlwaysPrivate;
        s.aimMode = 1;
        // The tooltip's delay is the one [menu] key flat reads besides menu.toasts: the strip beside the card is the same raster in both. A change of whether
        // it shows changes the bitmap's width, so the card is rebuilt.
        const float delay = menuReadTooltipDelay(cfg);
        if (s.configured && (delay > 0.0f) != (s.tooltipDelayS > 0.0f)) s.contentDirty = true;
        s.tooltipDelayS = delay;
        s.tooltipsWere = delay > 0.0f;
        s.toasts = false;      // toasts are the world placement's; the flat notice follows s.noticesOn
    }
    menuReadFpsOverlayKeys(cfg, pol.monitorPanel);
    s.noticesOn = cfg.getBool("menu.toasts", true);   // flat-listed (flat_profile_keys.h); notices follow it in both profiles
    inputGateConfigure(cfg);
    if (!s.configured) {
        s.configured = true;
        if (flat) s.flatSettings.setFolder(flatEliteGraphicsFolder());
        starGlowBloomConfigure();
        initKeys();
        refreshRowValues();
        takeSnapshot();
        buildPages();
        if (flat) {
            Log::get().note("menu: flat graphics panel configured; summon with %s.", key.c_str());
            // F177: the flat profile has no aiming choice page; the log says so once.
            aimPromptNoteNotShown("the flat profile has no such page");
        } else {
            Log::get().note("menu: %d rows in the table (%d on the Fixes/Performance pages); "
                            "summon with %s. docs/settings-menu.md.",
                            kRowDefCount,
                            static_cast<int>(s.pages[0].entries.size() + s.pages[1].entries.size()),
                            key.c_str());
        }
    }
}

void menuRegisterAction(const char* label, const char* hint, MenuActionFn fn, void* user) {
    Action a;
    a.label = label ? label : "";
    a.hint = hint ? hint : "";
    a.fn = fn;
    a.user = user;
    g_actions.push_back(a);
    if (g_s.configured && g_s.developer) buildPages();
}

void menuRequestConfigPoll() { g_s.pollRequest = true; }

bool menuTakeConfigPollRequest() {
    const bool r = g_s.pollRequest;
    g_s.pollRequest = false;
    return r;
}

void menuShowNotice(const char* text) {
    State& s = g_s;
    if (!text || !*text) return;
    if (!s.configured) {
        Log::get().note("menu: notice \"%s\" not shown: the menu is not configured in this profile.", text);
        return;
    }
    const MenuProfilePolicy pol = menuPolicyFor(runtimeFlatProfile());
    // Both profiles' notices follow menu.toasts (flat reads it since the restart-indication step; the shipped default is on).
    if (!s.noticesOn) {
        Log::get().note("menu: notice \"%s\" not queued: menu.toasts is off.", text);
        return;
    }
    if (pol.noticePlacement == MenuNoticePlacement::ScreenCorner) {
        s.flatNotice.show(text);
        Log::get().note("menu: notice \"%s\" queued for the flat screen (upper left, about %llu s).", text,
                        static_cast<unsigned long long>((kToastMs + 500) / 1000));
        return;
    }
    // The newest AA notice (or "Windows: " notice, the concourse pane mode) replaces an older one of its kind still waiting or on screen: a quick second press
    // must not queue behind the first.
    const char* const kind = std::strncmp(text, "Windows: ", 9) == 0 ? "Windows: " : "AA ";
    const size_t kindLen = std::strlen(kind);
    for (size_t i = s.toastQueue.size(); i-- > 0;) {
        if (s.toastQueue[i].compare(0, kindLen, kind) == 0) s.toastQueue.erase(s.toastQueue.begin() + static_cast<std::ptrdiff_t>(i));
    }
    if (s.toastUp && s.toastText.compare(0, kindLen, kind) == 0) s.toastUntilMs = 0;
    s.toastQueue.push_back(text);
    Log::get().note("menu: notice \"%s\" queued as a toast.", text);
}

void menuNoteOwnChange(const char* dotted) {
    auto& keys = g_s.menuWroteDotted;
    if (dotted && std::find(keys.begin(), keys.end(), dotted) == keys.end()) keys.emplace_back(dotted);
}

void menuNoteConfigReloaded() {
    State& s = g_s;
    if (!s.configured) return;
    std::vector<std::string> changed;
    bool parentsChanged = false;
    for (int i = 0; i < kRowDefCount; ++i) {
        const MenuRowDef& d = kMenuRows[i];
        RowState& r = g_rows[i];
        // A reload can race any held, queued or in-flight edit, even on several rows at once.
        if (r.edits.writePending()) continue;
        const std::string v = rowValue(d);
        const std::string dotted = dottedOf(d);
        const bool openxrScaleRow = isOpenxrRenderScaleRow(d);
        if (v != r.value) {
            const std::string was = r.value;
            r.value = v;
            s.contentDirty = true;
            if (menuRowControlsPages(d)) parentsChanged = true;
            const auto& keys = s.menuWroteDotted;
            const bool byMenu = std::find(keys.begin(), keys.end(), dotted) != keys.end();
            if (!byMenu && openxrScaleRow) {
                // The list would toast truncated; say what it means here.
                // A hand edit that touched only another headset's entry
                // changes nothing for the worn one, and says so rather
                // than announcing a width that is not pending.
                const uint32_t width = resolvedWidth(v);
                char text[96];
                if (width && width == resolvedWidth(was)) {
                    snprintf(text, sizeof(text), "OpenXR res.: list changed (not this headset)");
                } else if (width) {
                    snprintf(text, sizeof(text), "OpenXR res.: %u wide for this headset (after restart)", width);
                } else {
                    snprintf(text, sizeof(text), "OpenXR res.: list changed (after restart)");
                }
                changed.push_back(text);
            } else if (!byMenu) {
                changed.push_back(std::string(d.label) + ": " + displayValue(d, v) +
                                 (d.applies == 2 ? " (at next launch)" : ""));
            }
        }
        if (d.applies == 2 && s.snapshotTaken && openxrScaleRow) {
            // Numerically, against what the host built: a hand edit to
            // another headset's entry or a canonicalising rewrite of the
            // list badges nothing (renderScaleRowPending).
            r.pending = renderScaleRowPending(v);
            if (r.pending && !r.auditNoted) {
                r.auditNoted = true;
                const ResolutionView view = resolutionView(v);
                Log::get().note("%s: %s now gives this headset (%s) %u wide on disk but is read "
                                "when VR starts; the running value is %u wide (%s). Restart the game "
                                "to apply it.",
                                Config::get().iniName(), dotted.c_str(), view.key.c_str(), view.width,
                                view.sizing.activeWidth[0],
                                percentText(edvr::native_render::widthToScale(
                                    view.sizing.activeWidth[0], view.sizing.eyes[0].originalWidth)).c_str());
            }
        } else if (d.applies == 2 && s.snapshotTaken) {
            r.pending = rowPending(d, v, r.snapshot);
            if (r.pending && !r.auditNoted) {
                r.auditNoted = true;
                Log::get().note("%s: %s is now %s on disk but is read at launch; the running "
                                "value is still %s. Restart the game to apply it.",
                                Config::get().iniName(), dotted.c_str(), v.empty() ? "(default)" : v.c_str(),
                                r.snapshot.empty() ? "(default)" : r.snapshot.c_str());
            }
        }
    }
    s.menuWroteDotted.clear();
    s.reconcileAfterPoll = false;
    if (parentsChanged) buildPages();
    if (s.toasts && !s.open) {
        for (size_t i = 0; i < changed.size() && i < 3; ++i) s.toastQueue.push_back(changed[i]);
    }
}

void menuFlatBeforePresent(IDXGISwapChain* swap, unsigned flags) {
    if (!runtimeFlatProfile() || !g_s.configured) return;
    // The output's own size, for the card's raster (sizeContent). Published before the closed-menu return below so that the first open already has it.
    if (swap && !(flags & DXGI_PRESENT_TEST)) {
        DXGI_SWAP_CHAIN_DESC desc{};
        if (SUCCEEDED(swap->GetDesc(&desc)) && desc.BufferDesc.Width > 0 && desc.BufferDesc.Height > 0) {
            g_flatOutW.store(desc.BufferDesc.Width, std::memory_order_relaxed);
            g_flatOutH.store(desc.BufferDesc.Height, std::memory_order_relaxed);
            g_flatWindowed.store(desc.Windowed ? 1 : 0, std::memory_order_relaxed);
        }
        perfMonitorNoteSwapChain(swap);   // the display's refresh rate, for the Monitor's budgets (every few seconds)
    }
    if (!(g_s.screenNotice.compositing(g_s.open) || (g_s.monitorPanelOpen && g_s.monitorPanel.compositing())) ||
        (flags & DXGI_PRESENT_TEST)) return;
    menuPanelCompositeFlat(swap);
}

void menuFlatResize() {
    if (!runtimeFlatProfile()) return;
    menuPanelFlatResize();
    g_s.lastDrawn = menuDrawnValue();
    g_s.lastDrawnMs = 0;
    g_s.contentDirty = true;
    inputGateSetPrivate(false);
    inputGateSetPadPrivate(false, -1);
    g_s.padReady = false;
}

static void menuDrainPluginRows();

void menuTick(ID3D11Device* dev) {
    State& s = g_s;
    noteMenuGpu(dev);
    menuDrainPluginRows();
    if (!s.configured) return;
    {
        // TEMPORARY (concourse window mode, docs\concourse-cull-2026-11-05.md): a hotkey change of the mode, and the capture's result, are said as a notice (flat: the panel's
        // raster in the upper left, as the AA comparison's; VR: a toast). menuShowNotice keeps only the newest "Windows: " notice.
        char windowsToast[64];
        if (concoursePaneTakeToast(windowsToast, sizeof(windowsToast))) menuShowNotice(windowsToast);
    }
    // One body for both profiles (menu_policy.h). The order of the steps is each profile's own order with the other's steps left out; a step that only one
    // profile has is gated by the policy field that names why, or by `world` where it is the VR panel's tooling the design brings to flat step by step.
    const MenuProfilePolicy pol = menuPolicyFor(runtimeFlatProfile());
    const bool world = pol.anchor == MenuAnchor::World;
    const bool hotkeysPage = menuProfileHasPage(MenuPageSource::Hotkeys, runtimeFlatProfile());   // one answer, the page table's (menu_pages.h)
    guardedBudget(g_budget, [&] {
        if (world) {
            static bool lastNvidiaLowLatencyAvailable = false;
            static native_reflex::ModeStatus lastNvidiaModeStatus = native_reflex::ModeStatus::Unavailable;
            const bool nvidiaLowLatencyAvailable = native_reflex::availableForUser();
            const auto nvidiaModeStatus = native_reflex::modeStatusForUser();
            if (nvidiaLowLatencyAvailable != lastNvidiaLowLatencyAvailable || nvidiaModeStatus != lastNvidiaModeStatus) {
                lastNvidiaLowLatencyAvailable = nvidiaLowLatencyAvailable;
                lastNvidiaModeStatus = nvidiaModeStatus;
                s.contentDirty = true;
            }
            static uint64_t lastNativeRevision = 0;
            const uint64_t nativeRevision = nativeMenuRevision();
            if (nativeRevision != lastNativeRevision) {
                lastNativeRevision = nativeRevision;
                closeMenu("native tracking origin or availability changed");
                s.alpha = 0.0f;
            }
        }
        const uint64_t now = nowMs();
        uint64_t dt = 0;
        if (pol.fade) {
            dt = s.lastTickMs ? now - s.lastTickMs : 0;
            s.lastTickMs = now;
        }
        // The clock the content build reads, so the tooltip's dwell and the
        // raster agree on when the row was last moved.
        s.tickMs = now;

        // The monitor's ring: one clock read and a store per frame, and the
        // compositor's sample when a new one was published. Its slow
        // samplers run only while the Monitor page is showing. Both profiles
        // (the flat one rings the rendered and the presented frame rate; the
        // flat census stays the driver of engine motion's clock, which
        // perfMonitorFrame leaves alone there).
        perfMonitorFrame(dev);
        // The flat monitor panel's full view needs the slow samplers too; its detailed and compact views read only the cheap per-frame figures, as VR's readout does.
        perfMonitorSetActive((s.open && s.pages[s.page].monitor) || (s.monitorPanelOpen && s.monitorView == MonitorPanelView::Full));
        tickHeldEdit(now);   // a held numeric edit whose burst has ended is written now (menu_edit_hold.h); the worker's results are drained after it
        // A completed write can have been parsed by an earlier poll while its row was still protected. If the requested poll found nothing new, refresh from that cached Config.
        if (s.reconcileAfterPoll && !s.pollRequest) menuNoteConfigReloaded();
        // Writes the worker finished since last frame.
        drainWrites();

        // The Hotkeys page's upkeep. A hotkey rebound anywhere (this page, the ini, a rewrite of
        // the registry by the reload) changes which keys are EDVR's: the panel keys adopted from
        // Elite are resolved against that set (rule R5), so they are resolved again when it moves.
        if (pol.adoptGameKeys) {
            int vks[16];
            const int n = hotkeyRegisteredKeys(vks, 16);
            uint32_t sig = 2166136261u ^ static_cast<uint32_t>(n);
            for (int i = 0; i < n; ++i) sig = (sig ^ static_cast<uint32_t>(vks[i])) * 16777619u;
            sig |= 1u;   // never 0: 0 is "not yet looked"
            if (s.registeredSig && sig != s.registeredSig && s.aliasSource >= 3) {
                if (resolveAliases()) logAliasOutcome("your hotkeys changed -- ");
            }
            s.registeredSig = sig;
        }
        if (hotkeysPage) {
            if (s.noteUntilMs && s.tickMs >= s.noteUntilMs) {
                s.noteUntilMs = 0;
                s.noteDef = -1;
                s.contentDirty = true;
            }
            // A belt for the suspension of EDVR's hotkeys (hotkey.h): it is only ever on while a row waits.
            if (s.captureEntry < 0 && hotkeysSuspended()) hotkeysSuspend(false);
            if (s.open) {
                const Page& page = s.pages[s.page];
                if (s.clashStale && !page.entries.empty() && page.entries[0].kind == EntryKind::Setting &&
                    kMenuRows[page.entries[0].def].kind == MenuKind::Hotkey) {
                    refreshHotkeyClashes();   // only the page that shows the badges reads the files
                }
            }
        }

        if (pol.noticePlacement == MenuNoticePlacement::WorldToast) {
            // The VR Supersampling hold (vr_ssaa_hold.h): while the game's Supersampling is held at 1.0 in VR, a requested value that is
            // not 1.0 is said once per change, as a toast. The measured notice below cannot fire under the hold (the world is drawn at
            // the eye's own size), so it is kept for the cases the hold does not cover (3D mode 0, flat).
            {
                float requested = 0.0f;
                if (vrSsaaHoldNoticeDue(&requested)) {
                    char holdToast[120];
                    ssaahold::formatHoldToast(holdToast, sizeof(holdToast), requested);
                    if (s.toasts) {
                        s.toastQueue.push_back(holdToast);
                        Log::get().note("vr ssaa gate: notice queued as a toast (\"%s\")", holdToast);
                    } else {
                        Log::get().note("vr ssaa gate: notice not queued: menu.toasts is off");
                    }
                    s.contentDirty = true;
                }
            }

            // The 3D mode watch (mode_watch.h): a commit says once, as a toast, which profile EDVR is running now, or that it is paused.
            {
                char modeToast[160];
                if (modeWatchNoticeDue(modeToast, sizeof(modeToast))) {
                    if (s.toasts) {
                        s.toastQueue.push_back(modeToast);
                        Log::get().note("mode watch: notice queued as a toast (\"%s\")", modeToast);
                    } else {
                        Log::get().note("mode watch: notice not queued: menu.toasts is off");
                    }
                    s.contentDirty = true;
                }
            }

            // Elite's Supersampling below 1.0 (vr_supersample_notice.h, design section 83): once vScreen has measured the world
            // rendered under the eye texture, the headset says so once a session as a toast (the menu's own notice, with the log
            // line vScreen wrote; the open menu keeps it as the Status page's hint). Gated on menu.toasts like every toast, and
            // this is the world-toast placement: the flat profile never reaches it.
            if (!s.vrSupersamplingToasted) {
                uint32_t rw = 0, rh = 0, ew = 0, eh = 0;
                if (vScreenRenderBelowEye(&rw, &rh, &ew, &eh)) {
                    s.vrSupersamplingToasted = true;
                    if (s.toasts) {
                        char toast[96];
                        vrss::formatToast(toast, sizeof(toast));
                        s.toastQueue.push_back(toast);
                        Log::get().note("vr supersampling: the headset notice is queued as a toast (\"%s\"); the Status page shows the "
                                        "advice as its hint while the menu is open.", toast);
                    } else {
                        Log::get().note("vr supersampling: menu.toasts is off, so no toast; the Status page shows the advice as its "
                                        "hint while the menu is open.");
                    }
                    s.contentDirty = true;
                }
            }

            // Elite's terrain checkerboard rendering (terrain_checkerboard_notice.h, design section 84), VR only like the rest of this
            // placement. The tick starts the reader on its own thread at the first VR frame boundary, once; everything after that loads the
            // word it publishes and never a file. A toast once per RAISE of the option: toastOnRaise sets the latch (the published
            // version) before the toasts test, so turning the option off and on again says it again and an option that stays on says it
            // once. Gated on menu.toasts like every toast and logged either way; the open menu has it as the Status page's hint, a live
            // predicate that ends when the option does.
            terrainCheckerboardTick();
            {
                tcn::State cbState = tcn::State::Unknown;
                uint32_t cbVersion = 0;
                terrainCheckerboardPublished(&cbState, &cbVersion);
                if (tcn::toastOnRaise(&s.terrainCheckerboardToasted, cbState, cbVersion)) {
                    char terrainToast[96];
                    char terrainNote[400];
                    tcn::formatToast(terrainToast, sizeof(terrainToast));
                    if (s.toasts) s.toastQueue.push_back(terrainToast);
                    tcn::formatQueuedLog(terrainNote, sizeof(terrainNote), s.toasts, terrainToast);
                    Log::get().note("%s", terrainNote);
                    s.contentDirty = true;
                }
            }

            // Parallel projection left on for a canted Pimax (parallel_projection_notice.h, docs/canted-projection.md), VR only like the rest of
            // this placement. Decided once a menu session (ppn::SessionLatch), from the first tick that holds the eye poses the native menu was given
            // and the headset's names: ppn::decide, the same call the openxr half logs from. A close or a new session starts the decision again,
            // so an earlier session's verdict is neither kept nor said twice. Only Notice (PimaxXR, which applies Pimax Play's toggle) reaches the
            // user: a toast, gated on menu.toasts like every toast, and the Status page's hint while the menu is open. A runtime not known to
            // apply the toggle gets the openxr log line alone. Nothing is said when the views are not a pair of orientations yet: the check waits.
            {
                // The identity is read before the poses. A close between the two reads leaves this tick's answer for the old session, which the
                // next tick resets; it cannot put a new session's poses under the old identity for a whole session. Once this session is decided
                // the tick does nothing more: the poses (a mutex and a copy) and the names are fetched only while a decision is still due.
                const uint64_t parallelSession = nativeMenuSessionId();
                if (parallelSession != s.parallelProjection.session || !s.parallelProjection.checked) {
                    float eyes[2][12]{};
                    NativeRenderLabels labels{};
                    const bool named = nativeMenuEyePoses(eyes) && nativeRenderLabels(&labels) && labels.valid;
                    if (ppn::latchTick(s.parallelProjection, parallelSession, named ? eyes : nullptr, labels.systemName, labels.runtimeName)) {
                        char parallelToast[96];
                        ppn::formatToast(parallelToast, sizeof(parallelToast));
                        if (s.toasts) {
                            s.toastQueue.push_back(parallelToast);
                            Log::get().note("parallel projection: the headset notice is queued as a toast (\"%s\"); the Status page shows the "
                                            "advice as its hint while the menu is open.", parallelToast);
                        } else {
                            Log::get().note("parallel projection: menu.toasts is off, so no toast; the Status page shows the advice as its "
                                            "hint while the menu is open.");
                        }
                        s.contentDirty = true;
                    }
                }
            }
        }

        // F177: the aiming choice at start, once a session.
        if (pol.headAim) aimPromptTick(now);

        // The summon key: EDVR's own, focus-gated. With Shift, recentre. While a hotkey row
        // waits for its input the key is a candidate for the capture (the menu key can be
        // rebound to itself, or taken for another row and refused), not a command: the
        // edge is still consumed here so it cannot close the menu when the capture ends.
        // A pad binding in an existing flat ini may overlap panel navigation. Its opening
        // edge still works; once open, the panel owns that button (A selects, B backs out,
        // and the others navigate).
        {
            const bool summonPressed = s.summon.pressed();
            const HotkeyBinding& summonBinding = s.summon.binding();
            const bool padNavSummon = pol.padNavigation && summonBinding.kind == HotkeyKind::Pad &&
                menuPadOwnsButton(summonBinding.padButtons, summonBinding.padTrigger);
            const bool shift = world && summonPressed && (GetAsyncKeyState(VK_SHIFT) & 0x8000) != 0;
            switch (menuSummonAction(summonPressed, s.open, padNavSummon, s.padReady, hotkeysPage && s.captureEntry >= 0, shift, world)) {
                case MenuSummonAction::Open:
                    if (pol.headAim) {
                        if (!aimPromptOnFirstMenuOpen(now)) openMenu(now);   // F190: the first open of a session that has not shown the aiming page opens on it
                    } else {
                        openMenu(now);
                    }
                    break;
                case MenuSummonAction::Recentre:
                    latchAnchor(0.0f, 0.0f);
                    s.lastInputMs = now;
                    Log::get().note("menu: recentred where you are looking.");
                    break;
                case MenuSummonAction::Close:
                    closeMenu("the menu key");
                    break;
                case MenuSummonAction::None:
                    break;
            }
        }
        if (s.summon.takeMissedWhileUnfocused()) {
            if (world) {
                Log::get().note("menu: %s was received but another application had focus. "
                                "Focus Elite's desktop window and press it again.",
                                s.summonName.c_str());
            } else {
                Log::get().note("menu: %s was pressed while Elite was unfocused.",
                                s.summonName.c_str());
            }
        }
        // The flat monitor panel's key: up or down whatever the menu is doing. The panel takes no input, so the press is only watched (the game sees it too);
        // a hotkey row waiting for its input takes the edge as a candidate instead. pressed() is read every tick so its edge latch stays current.
        if (pol.monitorPanel) {
            const bool was = s.monitorPanelOpen;
            s.monitorPanelOpen = menuMonitorPanelToggle(s.monitorKey.pressed(), s.monitorPanelOpen, hotkeysPage && s.captureEntry >= 0);
            if (s.monitorPanelOpen != was) Log::get().note("menu: the monitor panel is %s (%s).", s.monitorPanelOpen ? "up" : "down", s.monitorKeyName.c_str());
            if (s.monitorKey.takeMissedWhileUnfocused())
                Log::get().note("menu: %s (the monitor panel key) was pressed while Elite was unfocused.", s.monitorKeyName.c_str());
        }
        starGlowBloomTick();
        if (pol.closesOnFocusLoss && s.open && !gameHasFocus()) closeMenu("Elite lost focus");

        // Refresh the read-only OpenXR sizing snapshot while the menu is
        // visible. Comparing the whole POD also notices a stop/restart that
        // happened while the menu was hidden, without opening an XR session.
        if (pol.sizing == MenuSizing::HeadsetPpd && s.open) {
            EdvrNativeRenderSizing latest{};
            const bool available = readNativeRenderSizing(&latest);
            const bool changed = available != s.renderSizingAvailable ||
                                 (available &&
                                  std::memcmp(&latest, &s.renderSizing, sizeof(latest)) != 0);
            if (changed) {
                s.renderSizingAvailable = available;
                s.renderSizing = available ? latest : EdvrNativeRenderSizing{};
                s.contentDirty = true;
                // A re-init that republished the sizing clears or raises
                // the per-headset row's badge without a write.
                if (s.snapshotTaken) {
                    for (int i = 0; i < kRowDefCount; ++i) {
                        const MenuRowDef& row = kMenuRows[i];
                        if (row.applies == 2 && isOpenxrRenderScaleRow(row)) {
                            g_rows[i].pending = rowPending(row, g_rows[i].value,
                                                           g_rows[i].snapshot);
                        }
                    }
                }
            }
        }

        if (s.open) {
            // Escape, then the navigation keys, then the head. Escape ends
            // a value being typed before it closes the menu, so a typed
            // value can be abandoned without losing the panel. A hotkey row waiting for its input owns Escape
            // (it cancels the capture, in handleCapture); the edge is still tracked, so the Esc that
            // cancelled it cannot close the menu a tick later. Where the menu closes on focus loss
            // (flat, above) the focus is already known to be Elite's.
            const bool esc = (pol.closesOnFocusLoss || gameHasFocus()) && (GetAsyncKeyState(VK_ESCAPE) & 0x8000) != 0;
            switch (menuEscapeAction(esc, s.escapeDown, hotkeysPage && s.captureEntry >= 0, s.editEntry >= 0)) {
                case MenuEscapeAction::CancelEdit:
                    cancelEdit();
                    s.lastInputMs = now;
                    break;
                case MenuEscapeAction::Close:
                    closeMenu("Escape");
                    break;
                case MenuEscapeAction::None:
                    break;
            }
        }
        if (world && s.open) {
            handleKeys(now);
            handleAim(now);
            if (s.idleSeconds > 0 && now - s.lastInputMs > static_cast<uint64_t>(s.idleSeconds) * 1000) {
                closeMenu("idle");
            }
        }

        // The tooltip's dwell has passed: nothing else changed, so ask for the one re-raster that brings it up. Both profiles: the flat card's highlight dwells
        // on the keyboard or the pad the same way.
        if (s.open && !s.tooltipUp && tooltipsOn() && !s.pages[s.page].status &&
            now >= s.highlightSinceMs + static_cast<uint64_t>(s.tooltipDelayS * 1000.0f)) {
            s.contentDirty = true;
        }

        // The draw the gate follows.
        const uint32_t drawn = menuDrawnValue();
        if (drawn != s.lastDrawn) {
            s.lastDrawn = drawn;
            s.lastDrawnMs = now;
        }
        if (menuNotDrawn(s.open, now, s.openedMs, s.lastDrawnMs, kNotDrawnCloseMs)) {
            if (world) {
                if (!s.notDrawnNoted) {
                    s.notDrawnNoted = true;
                    Log::get().note("menu: the panel is not being drawn -- the openvr half never "
                                    "called the door export (a mismatched pair, or every submit "
                                    "path refused). The menu closes and the keyboard stays the "
                                    "game's; please report this log.");
                }
            } else {
                Log::get().note("menu: flat panel was not drawn; closing and releasing keyboard.");
            }
            closeMenu("not drawn");
        }

        // Fade toward the target.
        if (pol.fade) {
            const float target = s.open ? 1.0f : 0.0f;
            const float rate = dt > 0 ? static_cast<float>(dt) / static_cast<float>(kFadeMs) : 1.0f;
            if (s.alpha < target) s.alpha = s.alpha + rate > target ? target : s.alpha + rate;
            else if (s.alpha > target) s.alpha = s.alpha - rate < target ? target : s.alpha - rate;
            if (!s.open && s.alpha <= 0.0f) s.aimPromptWide = false;   // F177: the wide card is gone
        }

        // Toasts, when the menu is down; the overlay when nothing else is up.
        if (pol.noticePlacement == MenuNoticePlacement::WorldToast) {
            if (!s.open && s.alpha <= 0.0f) {
                if (!s.toastUp && !s.toastQueue.empty()) {
                    s.toastText = s.toastQueue.front();
                    s.toastQueue.erase(s.toastQueue.begin());
                    latchAnchor(0.0f, kToastPitchDeg);
                    if (s.anchorValid) {
                        s.toastUp = true;
                        s.overlayUp = false;
                        s.overlayAlpha = 0.0f;
                        s.toastUntilMs = now + kToastMs;
                        MenuContent c;
                        buildToastContent(c, s.toastText, kToastWidthDeg, 1.0f);
                        menuPanelSubmit(c);
                    }
                }
                if (s.toastUp) {
                    const bool alive = now < s.toastUntilMs;
                    const float target = alive ? 1.0f : 0.0f;
                    const float rate = dt > 0 ? static_cast<float>(dt) / static_cast<float>(kFadeMs) : 1.0f;
                    if (s.toastAlpha < target) s.toastAlpha = s.toastAlpha + rate > target ? target : s.toastAlpha + rate;
                    else if (s.toastAlpha > target) s.toastAlpha = s.toastAlpha - rate < target ? target : s.toastAlpha - rate;
                    if (!alive && s.toastAlpha <= 0.0f) {
                        s.toastUp = false;
                        s.contentDirty = true;   // the menu's content must be re-sent after a toast
                    }
                }
                // The head-locked readout: the door anchors it to each frame's
                // own pose (setMenuHeadLock below), so it rides the look with no
                // lag, the toolkit's way; its text is refreshed twice a second.
                // Never while a toast has the panel.
                if (s.overlay && !s.toastUp) {
                    float pose[12];
                    s.anchorValid = headPose(pose);
                    if (s.anchorValid) {
                        // compact: twice a second; detailed: about four times a second, and always re-rasterised (its strip moves).
                        const bool detailed = s.overlayMode == FpsOverlayMode::Detailed;
                        if (!s.overlayUp || dueMs(s.overlayTextMs, detailed ? 250 : 500)) {
                            s.overlayTextMs = stampMs();
                            if (detailed) {
                                MenuContent c;
                                if (buildReadoutContent(c, FpsOverlayMode::Detailed, false, s.textDeg)) {
                                    s.overlayText.clear();
                                    s.overlayTextDeg = s.textDeg;
                                    menuPanelSubmit(c);
                                }
                            } else {
                                char line[120];
                                perfMonitorOverlayLine(line, sizeof(line));
                                if (!s.overlayUp || line != s.overlayText || s.overlayTextDeg != s.textDeg) {
                                    s.overlayText = line;
                                    MenuContent c;
                                    if (menuPanelBuildOverlayContent(c, s.overlayText.c_str(), s.textDeg,
                                                                      nullptr)) {
                                        s.overlayTextDeg = s.textDeg;
                                        menuPanelSubmit(c);
                                    }
                                }
                            }
                            s.overlayUp = true;
                        }
                    }
                } else if (s.overlayUp && !s.overlay) {
                    s.overlayUp = false;
                    s.overlayAlpha = 0.0f;
                }
                if (s.overlayUp && !s.toastUp) {
                    const float rate = dt > 0 ? static_cast<float>(dt) / static_cast<float>(kFadeMs) : 1.0f;
                    const float target = 0.9f;
                    if (s.overlayAlpha < target) s.overlayAlpha = s.overlayAlpha + rate > target ? target : s.overlayAlpha + rate;
                } else {
                    s.overlayAlpha = 0.0f;
                }
            } else {
                s.toastUp = false;
                s.toastAlpha = 0.0f;
                s.overlayUp = false;
                s.overlayAlpha = 0.0f;
            }
        }

        // The flat monitor panel (hotkey.monitor_panel): its own raster on the monitor slot (menu_panel.h), top right, so it is on screen with the menu, a notice,
        // or alone, and none of them holds another back. What it shows is menu.monitor_panel_view: full is the Monitor page (buildMonitorPanel), on the Monitor
        // page's cadence; detailed and compact are the readout's card and line (buildReadoutContent), about four and two times a second. Each refreshes at once
        // when the output's size or the view changes, and is composited only once a raster built since the panel was raised is live (on the slot's serial).
        if (pol.monitorPanel) {
            // Down: the clock is cleared, so the next raise builds at once. Kept from the last raster, a raise within 250 ms of it waited out the
            // failed-build backoff below with nothing in the corner (PR #241 review).
            if (!s.monitorPanelOpen) s.monitorTextMs = 0;
            const FpsOverlayMode readout = monitorPanelReadoutMode(s.monitorView);
            const uint64_t cadenceMs = readout == FpsOverlayMode::Detailed ? 250 : readout == FpsOverlayMode::Compact ? 500 : kMonitorRefreshMs;
            const uint32_t outW = g_flatOutW.load(std::memory_order_relaxed);
            const uint32_t outH = g_flatOutH.load(std::memory_order_relaxed);
            const bool sizeChanged = outW != s.monitorSized[0] || outH != s.monitorSized[1];
            const bool refreshDue = sizeChanged || dueMs(s.monitorTextMs, cadenceMs);
            if (s.monitorPanel.tick(s.monitorPanelOpen, refreshDue, menuPanelMonitorRasterSerial()) && (s.monitorPanel.submitted || dueMs(s.monitorTextMs, 250))) {
                s.monitorTextMs = stampMs();   // also paces a readout build that fails, while the panel stays up
                s.monitorSized[0] = outW;      // the size this build is for, whichever view builds it
                s.monitorSized[1] = outH;
                const uint32_t before = menuPanelMonitorRasterSerial();
                MenuContent mc;
                const bool built = readout == FpsOverlayMode::Off ? (buildMonitorPanel(mc), true) : buildReadoutContent(mc, readout, true, 0.0f);
                if (built) {
                    mc.slotOwner = kSlotOwnerMonitorPanel;
                    menuPanelSubmitMonitor(mc);
                    s.monitorPanel.didSubmit(before);
                }
            }
        }

        // The gate, then content, geometry, visibility. The gate is decided
        // BEFORE the content is built: the footer's fault line reads the
        // gate, and built first it read the closed menu's 0 on the open
        // tick and composed KEYS SHARED WITH THE GAME for a gate that went
        // private a few lines later -- at HEAD that sat past the old
        // single line's clip and was never seen; the two-line footer shows
        // it. Nothing between here and the old spot read the gate.
        const bool showingMenu = !world || (s.alpha > 0.0f && !s.toastUp);
        const bool drawnFresh = menuDrawnFresh(s.open, now, s.lastDrawnMs, kDrawnFreshMs);
        // A status page releases the keyboard to the game in VR (menu.keyboard decides the rest); a profile whose panel always takes the keyboard (flat)
        // keeps it private there too, so Tab and Esc on the Status page do not also reach the game (Engine Boost, the pause menu).
        const bool statusReleases = menuStatusPageReleasesKeyboard(s.pages[s.page].status, pol.keyboardAlwaysPrivate);
        inputGateSetPrivate(s.open && showingMenu && drawnFresh && !statusReleases);
        if (world) {
            // The fault line follows the gate the way the legend follows the
            // live predicate: a raster that said one thing while the gate now
            // says another is re-sent, so the warning appears when the draw
            // stalls and goes when it resumes, on a rig with nothing adopted
            // too (the legend's own comparison fires only with aliases).
            const bool sharedWarn = s.open && s.privateWanted && !s.pages[s.page].status && !inputGatePrivate();
            if (sharedWarn != s.sharedWarnShown) {
                s.sharedWarnShown = sharedWarn;
                s.contentDirty = true;
            }
        } else {
            // The flat panel's keys follow the gate too: they are handled only once it holds the keyboard.
            const bool keysReady = drawnFresh && inputGateHoldsGameKeyboard();
            if (keysReady != s.flatKeysReadyShown) {
                s.flatKeysReadyShown = keysReady;
                s.contentDirty = true;
            }
            if (!keysReady && s.captureEntry >= 0) {
                const int def = s.captureDef;
                endCapture();
                setHotkeyNote(def, "capture cancelled", "Keyboard gate unavailable");
            }
            const bool nativeScale = flatRuntimeNativeScale();
            if (nativeScale != s.flatNativeScaleShown) {
                s.flatNativeScaleShown = nativeScale;
                s.contentDirty = true;
            }
            flatWarningTick(now);
            // The raster is sized from the output's pixels (sizeContent): a resize, or the first Present's size, builds it again.
            if (s.open && (g_flatOutW.load(std::memory_order_relaxed) != s.flatOutSized[0] ||
                           g_flatOutH.load(std::memory_order_relaxed) != s.flatOutSized[1])) {
                s.contentDirty = true;
            }
            preparePadNavigation(now, drawnFresh && gameHasFocus());
            // The flat panel keeps the keyboard private on every page, the Status page included, so its keys run once the gate holds it.
            if (keysReady) handleKeys(now);
            handlePadNavigation(now);
            if (s.open && dev && !menuPanelFlatRasterReady()) s.contentDirty = true;
        }
        if (world ? (s.open || s.alpha > 0.0f) : s.open) {
            {
                Page& p = s.pages[s.page];
                if (p.status && dueMs(s.statusRefreshMs, p.monitor ? kMonitorRefreshMs : kStatusRefreshMs)) {
                    s.statusRefreshMs = stampMs();
                    s.contentDirty = true;
                }
                // The locked FPS readout refreshes at the same cadence as the
                // head-locked overlay: twice a second, cheaply.
                if (menuHeaderFpsLine(s.open, s.overlayLock) && dueMs(s.menuOverlayTextMs, 500)) {
                    s.menuOverlayTextMs = stampMs();
                    s.contentDirty = true;
                }
            }
            if (s.contentDirty) {
                s.contentDirty = false;
                MenuContent c;
                buildContent(c);
                menuPanelSubmit(c);
            }
        }
        if (pol.noticePlacement == MenuNoticePlacement::ScreenCorner) {
            // A notice from outside the menu (menuShowNotice): rasterised at a toast's size, composited once that raster is the live one.
            // With the menu open the notice stays queued and starts when it closes (it was cleared here and lost).
            if (const std::string* notice = s.flatNotice.take(s.open)) {
                s.screenNotice.start(now, kToastMs, menuPanelRasterSerial());
                MenuContent n;
                buildToastContent(n, *notice, kToastWidthDeg, 1.0f);
                menuPanelSubmit(n);
            }
            const bool resend = s.screenNotice.tick(s.open, now, menuPanelRasterSerial(), [] {
                int rasterH = 0;
                return menuPanelStats(nullptr, &rasterH, nullptr, nullptr) && rasterH > 0 &&
                       rasterH < flatNoticeMaxRasterPx(static_cast<int>(g_flatOutH.load(std::memory_order_relaxed)));
            });
            if (resend) s.contentDirty = true;   // the menu's content must be re-sent after a notice
        }
        MenuGeometry g;
        bool showingOverlay = false;
        if (world) {
            showingOverlay = !showingMenu && !s.toastUp && s.overlayUp && s.overlayAlpha > 0.0f;
            g.dist = s.distance;
            g.curve = (s.toastUp || showingOverlay) ? 0.0f : s.curve;
            // The toast and the head-locked overlay are their own bitmaps with
            // no strip, so they take no shift.
            const bool menuBranch = !s.toastUp && !showingOverlay;
            const float widthDeg =
                s.toastUp ? kToastWidthDeg : showingOverlay ? kOverlayWidthDeg : cardWidthDeg();
            g.halfW = panelHalfW(widthDeg, menuBranch && tooltipsOn());
            g.shift = panelShift(g.halfW, menuBranch && tooltipsOn());
            g.alpha = s.toastUp ? s.toastAlpha : showingOverlay ? s.overlayAlpha : s.alpha;
            g.overlayRaster = showingOverlay;
            if (!glitchConsumerPresent() && !nativeMenuAvailable()) {
                g.alpha = 0.0f;
                inputGateSetPrivate(false);
            }
        } else {
            g.dist = 1.0f;
            g.curve = 0.0f;
            g.halfW = 0.62f;
            // The menu, else a notice, in the upper left corner. (The readout and the monitor panel are the monitor slot's, below.)
            g.alpha = s.screenNotice.panelVisible(s.open) ? 1.0f : 0.0f;
            g.flatCorner = 0;
        }
        menuPanelSetGeometry(g);
        if (pol.monitorPanel || pol.noticePlacement == MenuNoticePlacement::ScreenCorner) {
            // The monitor slot, in the upper right corner, 1:1 like the menu (menu_flat_layout.h flatPlace): the monitor panel, in whichever view, only once its
            // own raster is the live one. Down: alpha 0, so nothing stale stays on screen.
            MenuGeometry mg;
            mg.dist = 1.0f;
            mg.curve = 0.0f;
            mg.halfW = 0.62f;
            // A raster is drawn only for the owner it was built for: one still in flight for the other (the slot is shared) draws nothing this frame.
            const uint8_t slotOwner = menuPanelMonitorRasterOwner();
            const bool panelLive = s.monitorPanelOpen && s.monitorPanel.compositing() && slotOwner == kSlotOwnerMonitorPanel;
            mg.alpha = panelLive ? 1.0f : 0.0f;
            mg.flatCorner = static_cast<int>(FlatCorner::UpperRight);
            menuPanelSetMonitorGeometry(mg);
        }
        if (world) {
            setMenuHeadLock(showingOverlay, s.overlayYaw, s.overlayPitch);
            setMenuVisible(g.alpha);
        }
        inputGateTick();
        if (dev) menuPanelTick(dev);
    });
    if (!g_budget.shouldRun()) {
        // A faulting tick must not leave the keyboard taken, or EDVR's hotkeys held still.
        inputGateSetPrivate(false);
        if (world) {
            hotkeysSuspend(false);
            setMenuVisible(0.0f);
        } else {
            inputGateSetPadPrivate(false, -1);
        }
    }
}

void menuRemovePluginSettings(const char* ownerId) {
    // Any thread, usually the plugin manager's (a fault on the OpenXR owner thread, a failed initialise). The rows go
    // inert here, under the settings mutex, so nothing calls into the addon's DLL again; the erase and the page rebuild
    // are the menu thread's, at the top of its next tick (menuDrainPluginRows), because the menu thread may be inside
    // menuTick holding Page and Entry values that index into those rows.
    g_pluginRows.retire(ownerId ? ownerId : "");
}

void menuSetPluginRowsHidden(bool hidden) {
    g_pluginRows.postHidden(hidden);
}

// Menu thread, top of menuTick, whether or not the menu is configured (an unconfigured menu builds its pages from the
// rows when it does configure, so only the registry changes then).
static void menuDrainPluginRows() {
    // The settings mutex is not held here: the rebuild takes the plugin manager's lock first (see PluginManager::m_mutex).
    if (g_pluginRows.drain() && g_s.configured) buildPages();
}

static int registerPluginSettingLocked(const char* ownerId, const EdvrPluginSettingDef* setting);

int menuRegisterPluginSetting(const char* ownerId, const EdvrPluginSettingDef* setting) {
    if (!setting || setting->structSize < sizeof(EdvrPluginSettingDef)) return -1;
    int rc;
    {
        std::lock_guard<std::recursive_mutex> lock(g_pluginRows.mutex());
        rc = registerPluginSettingLocked(ownerId, setting);
    }
    // The pages are the menu thread's to rebuild: this may be any thread.
    if (rc == 0) g_pluginRows.postChanged();
    return rc;
}

// Caller holds g_pluginRows.mutex().
static int registerPluginSettingLocked(const char* ownerId, const EdvrPluginSettingDef* setting) {
    std::string headerStr = (setting->header && setting->header[0]) ? setting->header : "Plugins";
    std::string keyStr = setting->key ? setting->key : "";

    const std::string owner = ownerId ? ownerId : "";
    std::string iniKey = plugins::pluginSettingIniKey(owner, headerStr, keyStr);
    int64_t initialVal = plugins::restoredPluginSettingValue(*setting, iniKey);

    plugins::PluginSettingRow& row = g_pluginRows.upsertLocked(owner, headerStr, keyStr);
    row.label = setting->label ? setting->label : keyStr;
    row.hint = setting->hint ? setting->hint : "";
    row.type = setting->type;
    row.minValue = setting->minValue;
    row.maxValue = setting->maxValue;
    row.stepValue = setting->stepValue != 0 ? setting->stepValue : 1;
    row.defaultValue = setting->defaultValue;
    row.getter = setting->getter;
    row.setter = setting->setter;
    row.userData = setting->userData;
    row.cachedValue = initialVal;
    row.choiceOptions.clear();
    if (setting->choiceOptions && setting->choiceCount > 0) {
        for (uint32_t i = 0; i < setting->choiceCount; ++i) {
            if (setting->choiceOptions[i]) row.choiceOptions.push_back(setting->choiceOptions[i]);
        }
    }
    if (setting->setter) {
        callSettingSetterSafely(setting->setter, keyStr.c_str(), initialVal, setting->userData);
    }
    return 0;
}

void menuShutdown() {
    inputGateSetPrivate(false);
    inputGateSetPadPrivate(false, -1);
    hotkeysSuspend(false);
    setMenuVisible(0.0f);
    setMenuHeadLock(false, 0.0f, 0.0f);
    inputGateShutdown();
    g_held.flush(EditFlush::Shutdown);   // before the writer stops, which writes what was queued before it quit
    stopWriter();
    menuPanelShutdown();
    perfMonitorShutdown();
    // The terrain checkerboard reader's stop flag and wake event (it only reads, so nothing about it needs to run at process exit).
    terrainCheckerboardShutdown();
}

}  // namespace edvr
