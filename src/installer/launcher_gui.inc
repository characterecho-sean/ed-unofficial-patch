// The launcher's part of the window. This is not a header: gui.cpp includes it, inside its own
// anonymous namespace and only when EDUP_LAUNCHER is defined, because it draws with that file's
// state (`g`, `dp`, `setReport`) and its helpers. The installer's target never sees it.
//
// What is here is window glue: a band under the report with the update line and the Play
// buttons, and the three or four places gui.cpp calls into it. What the launcher DOES lives in
// launcher_session.cpp and the files it uses, none of which touch a control.

// Defined later in gui.cpp.
void applyLayout();
void showSurvey();
bool runAction(AppArgs::Act action);
const wchar_t* installButtonLabel();

enum : int {
    kIdUpdate = 1080,
    kIdRc = 1081,
    kIdModeVr = 1083,
    kIdModeFlat = 1084,
    kIdDirect = 1085,
    kIdCloseAfter = 1086,
    kIdSteamFrontier = 1087,
    kIdVrMode = 1088,
    kIdVrRefresh = 1089,
    kIdThemeToggle = 1090,
    kIdPlay = 1091,
    kIdPlayPreset = 1092,
    kIdSettingsPreset = 1093,
    kIdPresetName = 1094,
    kIdSavePreset = 1095,
    kIdRemovePreset = 1096,
    kIdPresetStatus = 1097,
    kIdSavePresetChanges = 1098,
    kIdDiscardPresetChanges = 1099,
};

constexpr UINT_PTR kTimerVrProbe = 2001;
constexpr UINT kVrProbeIntervalMs = 5000;

struct VrModeChoice {
    edvr::VrHeadsetMode mode;
    const wchar_t* label;
};
// Elite Dangerous's in-game Options > Graphics > 3D headset modes, in dropdown order.
const VrModeChoice kVrModeChoices[] = {
    {edvr::VrHeadsetMode::NotSet, L"Not Set"},
    {edvr::VrHeadsetMode::HmdHeadphones, L"HMD (Headphones)"},
    {edvr::VrHeadsetMode::HmdSpeakers, L"HMD (Speakers)"},
    {edvr::VrHeadsetMode::HmdCinemaHeadphones, L"HMD Cinema (Headphones)"},
    {edvr::VrHeadsetMode::HmdCinemaSpeakers, L"HMD Cinema (Speakers)"},
};

// Posted by the session's worker threads: lParam is a heap std::function<void()> to run here.
const UINT kMsgLauncherJob = WM_APP + 2;

// Launch hero card geometry (96-dpi units) on Screen::Play.
constexpr int kLaunchTop = kContentTop;
constexpr int kLaunchBtnY = kLaunchTop + 38;
constexpr int kLaunchBtnH = 38;
constexpr int kLaunchPresetY = kLaunchBtnY + kLaunchBtnH + 10;
constexpr int kLaunchDividerY = kLaunchPresetY + 40;
constexpr int kLaunchDirectY = kLaunchDividerY + 10;
constexpr int kLaunchOptWithDirectY = kLaunchDirectY + 30;
constexpr int kLaunchOptNoDirectY = kLaunchDividerY + 12;
constexpr int kLaunchBottomWithDirect = kLaunchOptWithDirectY + 42;
constexpr int kLaunchBottomNoDirect = kLaunchOptNoDirectY + 42;
constexpr int kPlayBannerH = 46;
constexpr int kVrCardH = 96;
constexpr int kPresetFirstRowY = kContentTop + 33;
constexpr int kPresetFieldH = 30;
constexpr int kPresetStatusY = kPresetFirstRowY + kPresetFieldH + 4;
constexpr int kPresetStatusH = 24;
constexpr int kPresetNameRowY = kPresetStatusY + kPresetStatusH + 2;

struct VrProbeController {
    std::mutex mu;
    HWND window = nullptr;
    HANDLE cancelEvent = nullptr;
    std::atomic<bool> shuttingDown{false};
    ~VrProbeController() {
        if (cancelEvent) CloseHandle(cancelEvent);
    }
};

struct LaunchProfileChoice {
    std::wstring gameDir;
    std::string mode;
    std::wstring vrPreset;
    std::wstring flatPreset;
};

struct LauncherGui {
    HWND update = nullptr;
    HWND rc = nullptr;
    HWND modeVr = nullptr;
    HWND modeFlat = nullptr;
    HWND play = nullptr;
    HWND playPreset = nullptr;
    HWND settingsPreset = nullptr;
    HWND presetStatus = nullptr;
    HWND presetName = nullptr;
    HWND savePreset = nullptr;
    HWND savePresetChanges = nullptr;
    HWND discardPresetChanges = nullptr;
    HWND removePreset = nullptr;
    HWND direct = nullptr;           // "Start Elite directly", for Steam / Frontier / Epic installs
    HWND closeAfter = nullptr;       // "Close the launcher once Elite has started", saved in launcher.ini
    HWND steamFrontier = nullptr;    // "Use Frontier account login", for Steam direct launch
    HWND vrMode = nullptr;           // preferred VR headset mode (NotSet or HMD modes) for Settings.xml routes
    HWND vrRefresh = nullptr;        // manual Refresh button in the VR headset readout card
    HWND themeToggle = nullptr;      // bottom-left auto/light/dark theme toggle pill
    RECT vrModeLabelPx{};
    RECT playPresetLabelPx{};
    RECT settingsPresetLabelPx{};
    RECT presetNameLabelPx{};
    RECT presetNameFramePx{};
    std::vector<LaunchProfileChoice> profileChoices;
    std::vector<std::wstring> presetNames;
    std::unique_ptr<LauncherSession> session;
    VrHeadsetReport vrReport;
    std::wstring vrReportGameDir;    // install folder `vrReport` belongs to
    std::wstring vrActiveProbeGameDir;  // install folder currently being probed on `vrProbeThread`
    std::shared_ptr<VrProbeController> vrProbeCtrl;
    std::thread vrProbeThread;
    bool vrProbing = false;
    bool vrProbingBusyUi = false;    // true only for explicit probes; 5 s timer refreshes never flash the button
    bool vrProbePending = false;
    VrProbeTrigger vrPendingTrigger = VrProbeTrigger::ManualRefresh;
    bool vrHaveReport = false;
    bool vrSawSignedPayload = false; // tracks async payload load so startup upgrades to a live OpenXR check
    bool vrLiveProbeTimedOut = false;  // stops spawning live probes for this session after one timeout
    uint64_t vrProbeGen = 0;
    ULONGLONG vrLastProbeMs = 0;
    ULONGLONG vrLastLiveProbeMs = 0;
    std::wstring playCaption;        // beside the Play buttons on Screen::Play
    int playCaptionLeft = 320;       // right of visible Play buttons, in design units
    int launchBottom = kLaunchBottomWithDirect;
    bool playBannerShown = false;    // update available strip under Launch on Screen::Play
    int updateTextRight = 460;       // right edge (design units) for the painted update status line
    bool restoreViaPlan = false;     // the user agreed to a settings restore the elevated copy does
    bool noPayloadShown = false;
    bool edhmRecovering = false;     // guard against re-entrant AV-interference recovery
    std::wstring edhmInterferenceAskedDir;  // avoids re-prompting on passive missing-DLL detection for this folder
    std::wstring developerNote;      // set per Install, read by confirmText
    // Cached route, remembered mode, and layout signature (#198).
    std::wstring cachedRouteSource;
    std::wstring cachedRouteDir;
    LaunchRoute  cachedRoute;
    bool         haveCachedRoute = false;
    std::wstring cachedModeDir;
    std::string  cachedMode;
    bool         haveCachedMode = false;
    bool         layoutDirty = true;
    Screen       lastLayoutScreen = Screen::Install;
    UINT         lastLayoutDpi = 0;
    bool         lastAvailable = false;
    bool         lastPlayBanner = false;
    bool         lastShowDirect = false;
    std::wstring lastUpdateLabel;
    std::wstring lastInstallLabel;
    std::wstring lastDirectLabel;
    std::wstring lastPresetStatus;
};
LauncherGui lg;

void invalidateLauncherCache() {
    lg.haveCachedRoute = false;
    lg.haveCachedMode = false;
    lg.layoutDirty = true;
}

int launcherVrTop() {
    return lg.playBannerShown ? (lg.launchBottom + 10 + kPlayBannerH + 10) : (lg.launchBottom + 12);
}

int launcherStatusTop() {
    return launcherVrTop() + kVrCardH + (lg.playBannerShown ? 10 : 12);
}

bool sameInstallDir(const std::wstring& a, const std::wstring& b) {
    return (a.empty() && b.empty()) || LauncherState::sameInstall(a, b);
}

bool launcherHasSignedOpenXrLoader() {
    return lg.session && lg.session->payloadState() == PayloadState::Ready &&
           lg.session->payload().kind == PayloadKind::Manifest &&
           payloadInfo().find("openxr_loader") != nullptr;
}

void setVrRefreshBusy(bool busy) {
    lg.vrProbingBusyUi = busy;
    if (lg.vrRefresh) {
        SetWindowTextW(lg.vrRefresh, busy ? tr(L"Checking...") : tr(L"Refresh"));
        EnableWindow(lg.vrRefresh, busy ? FALSE : TRUE);
    }
}

int vrTriggerPriority(VrProbeTrigger trigger) {
    switch (trigger) {
        case VrProbeTrigger::ManualRefresh: return 3;
        case VrProbeTrigger::InstallSelected: return 2;
        case VrProbeTrigger::PlayTabOpened: return 1;
        case VrProbeTrigger::PeriodicTimer:
        default: return 0;
    }
}

void startVrHeadsetProbe(VrProbeTrigger trigger, bool bypassThrottle = false) {
    if (!g.window) return;
    if (lg.vrProbeCtrl && lg.vrProbeCtrl->shuttingDown.load()) return;

    const std::wstring gameDir = g.haveSurvey ? g.survey.game.dir : std::wstring();
    const bool reportDirChanged = lg.vrHaveReport && !sameInstallDir(lg.vrReportGameDir, gameDir);
    const bool activeProbeDirChanged = lg.vrProbing && !sameInstallDir(lg.vrActiveProbeGameDir, gameDir);
    const bool installChanged = reportDirChanged || activeProbeDirChanged;
    if (installChanged) {
        ++lg.vrProbeGen;  // discard any in-flight probe started for the previous install
        lg.vrHaveReport = false;
        lg.vrReportGameDir.clear();
        lg.vrReport = VrHeadsetReport{};
        lg.vrReport.status = VrStatusKind::Checking;
        InvalidateRect(g.window, nullptr, FALSE);
    }

    const bool onPlay = g.screen == Screen::Play;
    const bool minimized = IsIconic(g.window) != FALSE;
    const bool playing = lg.session && lg.session->playing();
    const bool elevated = isElevatedForPlay();
    // Do not feed stale g.survey.gameRunning* into decideVrProbe: probeVrHeadset takes a live
    // process snapshot and blocks OpenXR whenever EliteDangerous64.exe is running anywhere, while
    // letting Refresh and the 5 s timer recover immediately once an external Elite session closes.
    const VrProbeDecision decision =
        decideVrProbe(trigger, onPlay, minimized, playing, false, elevated, lg.vrLiveProbeTimedOut);
    if (!decision.shouldRun) return;

    const bool forced = trigger == VrProbeTrigger::ManualRefresh || trigger == VrProbeTrigger::InstallSelected;
    if (lg.vrProbing) {
        if (forced || installChanged || trigger == VrProbeTrigger::PlayTabOpened) {
            if (!lg.vrProbePending || vrTriggerPriority(trigger) >= vrTriggerPriority(lg.vrPendingTrigger)) {
                lg.vrPendingTrigger = trigger;
            }
            lg.vrProbePending = true;
            if (trigger != VrProbeTrigger::PeriodicTimer && !lg.vrProbingBusyUi) {
                setVrRefreshBusy(true);
            }
        }
        return;
    }
    const ULONGLONG now = GetTickCount64();
    const bool liveUpgradeNeeded =
        trigger == VrProbeTrigger::PlayTabOpened && decision.allowLiveProbe && !lg.vrReport.hasLiveResult;
    if (!forced && !installChanged && !bypassThrottle && !liveUpgradeNeeded && lg.vrHaveReport &&
        now - lg.vrLastProbeMs < 3000) {
        return;
    }

    if (lg.vrProbeThread.joinable()) lg.vrProbeThread.join();
    if (!lg.vrProbeCtrl) {
        lg.vrProbeCtrl = std::make_shared<VrProbeController>();
        lg.vrProbeCtrl->window = g.window;
        lg.vrProbeCtrl->cancelEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    }

    lg.vrProbing = true;
    lg.vrActiveProbeGameDir = gameDir;
    lg.vrProbePending = false;
    const uint64_t gen = ++lg.vrProbeGen;
    if (!lg.vrHaveReport) {
        lg.vrReport = VrHeadsetReport{};
        lg.vrReport.status = VrStatusKind::Checking;
    }
    if (trigger != VrProbeTrigger::PeriodicTimer) {
        setVrRefreshBusy(true);
    } else {
        lg.vrProbingBusyUi = false;
    }
    InvalidateRect(g.window, nullptr, FALSE);

    VrProbeOptions opts;
    opts.gameDir = gameDir;
    opts.dataRoot = g.args.dataRoot;
    opts.hasSignedLoader = launcherHasSignedOpenXrLoader();
    opts.allowLiveProbe = decision.allowLiveProbe;
    opts.isElevated = elevated;
    opts.liveProbeTimeoutMs = 2500;
    opts.cancelEvent = lg.vrProbeCtrl->cancelEvent;
    std::shared_ptr<VrProbeController> ctrl = lg.vrProbeCtrl;

    lg.vrProbeThread = std::thread([ctrl, opts, gen]() {
        VrHeadsetReport report = probeVrHeadset(opts);
        if (ctrl->shuttingDown.load()) return;
        std::lock_guard<std::mutex> lock(ctrl->mu);
        if (ctrl->shuttingDown.load() || !ctrl->window) return;
        std::function<void()>* job = new std::function<void()>([ctrl, report = std::move(report),
                                                                probedDir = opts.gameDir, gen]() {
            if (ctrl->shuttingDown.load()) return;
            lg.vrProbing = false;
            lg.vrActiveProbeGameDir.clear();
            if (gen == lg.vrProbeGen) {
                const bool sameDir = lg.vrHaveReport && sameInstallDir(lg.vrReportGameDir, probedDir);
                const ULONGLONG completedMs = GetTickCount64();
                const VrHeadsetReport merged =
                    sameDir ? mergeStaticRefreshWithLive(report, lg.vrReport, completedMs - lg.vrLastLiveProbeMs) : report;
                if (report.hasLiveResult) lg.vrLastLiveProbeMs = completedMs;
                lg.vrHaveReport = true;
                lg.vrReportGameDir = probedDir;
                lg.vrLastProbeMs = completedMs;
                if (merged.liveProbeTimedOut) lg.vrLiveProbeTimedOut = true;
                lg.vrReport = merged;
            }
            setVrRefreshBusy(false);
            InvalidateRect(g.window, nullptr, FALSE);
            if (lg.vrProbePending) {
                const VrProbeTrigger nextTrigger = lg.vrPendingTrigger;
                lg.vrProbePending = false;
                startVrHeadsetProbe(nextTrigger, /*bypassThrottle=*/true);
            }
        });
        if (!PostMessageW(ctrl->window, kMsgLauncherJob, 0, reinterpret_cast<LPARAM>(job))) delete job;
    });
}

bool launcherTimer(WPARAM timerId) {
    if (timerId != kTimerVrProbe) return false;
    if (!lg.vrProbing) {
        startVrHeadsetProbe(VrProbeTrigger::PeriodicTimer);
    }
    return true;
}

bool launcherPayloadReady() { return lg.session && lg.session->payloadState() == PayloadState::Ready; }

bool launcherBusy() { return lg.session && (lg.session->updating() || lg.session->applying()); }

bool launcherEdhmBusy() { return launcherBusy() || (lg.session && lg.session->playing()); }

bool launcherFolderHasEdup() {
    return g.haveSurvey && (g.survey.d3d11.kind == DllKind::Edvr || g.survey.openvrCurrent.kind == DllKind::Edvr ||
                            g.survey.state.present);
}

void launcherUpdateSettingsToggle();
bool launcherCheckEdhmInterference(bool refreshDisk = false);

const wchar_t* launcherNoPayloadText() {
    if (g.haveSurvey && g.survey.state.present) {
        return tr(L"ED-UP is installed in this folder, but this launcher has no local release package yet.\r\n\r\n"
                  L"Press Download when Updates shows a release to enable repair and updates, or start the launcher with "
                  L"--payload and the folder of an unpacked ed-up zip.");
    }
    return tr(L"There is nothing to install from yet.\r\n\r\n"
              L"Press Download when Updates shows a release, or start the launcher with "
              L"--payload and the folder of an unpacked ed-up zip.");
}

std::wstring launcherSubtitle() {
    std::wstring head;
    if (!lg.session || lg.session->payloadState() == PayloadState::Loading) {
        head = tr(L"loading");
    } else if (lg.session->payloadState() == PayloadState::Ready) {
        head = fromUtf8(lg.session->payload().version);
    } else if (g.haveSurvey && g.survey.state.present && !g.survey.state.edvrVersion.empty() &&
               !installRecordStale(g.survey)) {
        head = fromUtf8(g.survey.state.edvrVersion) + L" (" + tr(L"no local package") + L")";
    } else {
        head = tr(L"no release downloaded yet");
    }
    return head + L"  \x00b7  " + tr(L"launcher") + L" " + fromUtf8(EDUP_LAUNCHER_VERSION) +
           L"  \x00b7  " + tr(L"unofficial patch for Elite Dangerous in VR and flat");
}

const LaunchRoute& launcherRouteFor(const std::wstring& source, const std::wstring& dir) {
    if (!lg.haveCachedRoute || lg.cachedRouteSource != source || lg.cachedRouteDir != dir) {
        lg.cachedRoute = routeFor(source, dir, true);
        lg.cachedRouteSource = source;
        lg.cachedRouteDir = dir;
        lg.haveCachedRoute = true;
    }
    return lg.cachedRoute;
}

// The remembered mode of the folder on screen, "vr" or "flat", else "vr".
std::string launcherRememberedMode() {
    if (!g.haveSurvey) return "vr";
    if (!lg.haveCachedMode || lg.cachedModeDir != g.survey.game.dir) {
        LauncherState state;
        state.load(joinPath(launcherRootsFor(g.args).launcherDir(), L"launcher.ini"), nullptr);
        lg.cachedMode = state.mode(g.survey.game.dir) == "flat" ? "flat" : "vr";
        lg.cachedModeDir = g.survey.game.dir;
        lg.haveCachedMode = true;
    }
    return lg.cachedMode;
}

LaunchProfileChoice& launcherProfileChoice() {
    const std::wstring& dir = g.survey.game.dir;
    for (LaunchProfileChoice& choice : lg.profileChoices) {
        if (sameInstallDir(choice.gameDir, dir)) return choice;
    }
    const std::wstring settingsDir = mirrorDirOfGame(g.survey.game);
    const std::wstring root = settingsDir.empty() ? dir : settingsDir;
    lg.profileChoices.push_back({dir, launcherRememberedMode(), SettingsModel::activePreset(root, "vr"),
                                 SettingsModel::activePreset(root, "flat")});
    return lg.profileChoices.back();
}

bool launcherModeAvailable(const std::string& mode) {
    if (!g.haveSurvey) return false;
    const std::string scope = installedScope(g.survey);
    return scope.empty() || scope == "both" || scope == mode;
}

bool launcherSettingsDirty() {
    return g.settings.editsInDraft() &&
           (g.settings.hasUnsavedChanges() || settingsListHasPendingEdit(g.settingsList));
}

std::string launcherSelectedMode() {
    return g.haveSurvey ? launcherProfileChoice().mode : "vr";
}

std::wstring& launcherSelectedPreset() {
    const bool vr = launcherSelectedMode() == "vr";
    LaunchProfileChoice& choice = launcherProfileChoice();
    return vr ? choice.vrPreset : choice.flatPreset;
}

void syncLauncherPresetCombos(bool refill) {
    const std::wstring selected = g.haveSurvey ? launcherSelectedPreset() : std::wstring();
    for (HWND combo : {lg.playPreset, lg.settingsPreset}) {
        if (!combo) continue;
        if (refill) {
            SendMessageW(combo, CB_RESETCONTENT, 0, 0);
            SendMessageW(combo, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(tr(L"Default")));
            for (size_t index = 0; index < lg.presetNames.size(); ++index) {
                const std::wstring& name = lg.presetNames[index];
                const LRESULT item = SendMessageW(combo, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(name.c_str()));
                if (item >= 0) SendMessageW(combo, CB_SETITEMDATA, static_cast<WPARAM>(item),
                                           static_cast<LPARAM>(index + 1));
            }
        }
        const auto found = std::find(lg.presetNames.begin(), lg.presetNames.end(), selected);
        const LRESULT selection = found == lg.presetNames.end() ? 0 : found - lg.presetNames.begin() + 1;
        const LRESULT count = SendMessageW(combo, CB_GETCOUNT, 0, 0);
        for (LRESULT i = 0; i < count; ++i) {
            if (SendMessageW(combo, CB_GETITEMDATA, static_cast<WPARAM>(i), 0) != selection) continue;
            if (SendMessageW(combo, CB_GETCURSEL, 0, 0) != i)
                SendMessageW(combo, CB_SETCURSEL, static_cast<WPARAM>(i), 0);
            break;
        }
    }
}

void refreshLauncherSettingsFolder() {
    g.settingsFolder = g.haveSurvey
        ? settingsFolderFor(g.survey.game.dir, mirrorDirOfGame(g.survey.game), g.settingsEdition, g.args.dataRoot.empty())
        : std::wstring();
    EnableWindow(g.openSettingsFolder, !g.settingsFolder.empty());
}

void loadLauncherSettings() {
    // A background survey can refresh the saved settings, but must preserve an open draft
    // or an in-progress inline edit.
    if (launcherSettingsDirty() || settingsListHasPendingEdit(g.settingsList)) return;
    settingsListSetModel(g.settingsList, nullptr, {});
    std::vector<std::wstring> names;
    if (g.haveSurvey) {
        LaunchProfileChoice& choice = launcherProfileChoice();
        if (!launcherModeAvailable(choice.mode)) choice.mode = choice.mode == "vr" ? "flat" : "vr";
        g.settingsEdition = choice.mode;
        const std::wstring dir = mirrorDirOfGame(g.survey.game);
        names = SettingsModel::listPresets(dir.empty() ? g.survey.game.dir : dir, g.settingsEdition);
        std::wstring& selected = launcherSelectedPreset();
        if (!selected.empty() && std::find(names.begin(), names.end(), selected) == names.end())
            selected.clear();
        // Default writes directly to disk; named presets stage edits in memory until saved.
        // SettingsModel writes directly into `dir` when present, so mirror echo is unnecessary.
        if (g.settings.load(g.survey.game.dir, g.settingsEdition, dir, selected))
            settingsListSetModel(g.settingsList, &g.settings, {});
    }
    const bool refill = names != lg.presetNames;
    lg.presetNames = std::move(names);
    syncLauncherPresetCombos(refill);
    refreshLauncherSettingsFolder();
    launcherUpdateSettingsToggle();
}

void showLauncherSettingsFolder() {
    if (g.screen != Screen::Settings || g.settingsFolder.empty()) return;
    openFolderFromGui(g.settingsFolder, [folder = g.settingsFolder]() {
        std::wstring message = tr(L"Could not open the settings folder. You can open this path in your file manager:");
        message += L"\n\n" + fromUtf8(hostPathFor(folder));
        const std::wstring title = tr(L"Open settings folder");
        refreshLauncherSettingsFolder();
        MessageBoxW(g.window, message.c_str(), title.c_str(), MB_OK | MB_ICONWARNING);
    });
}

std::wstring launcherPresetName() {
    wchar_t name[61]{};
    GetWindowTextW(lg.presetName, name, 61);
    const std::wstring raw(name);
    const auto first = std::find_if_not(raw.begin(), raw.end(), [](wchar_t c) { return std::iswspace(c); });
    if (first == raw.end()) return {};
    const auto last = std::find_if_not(raw.rbegin(), raw.rend(), [](wchar_t c) { return std::iswspace(c); });
    return std::wstring(first, last.base());
}

void updateLauncherPresetManager() {
    const bool shown = g.screen == Screen::Settings;
    for (HWND control : {lg.settingsPreset, lg.presetName, lg.removePreset, lg.savePreset,
                         lg.savePresetChanges, lg.discardPresetChanges})
        ShowWindow(control, shown ? SW_SHOW : SW_HIDE);
    const bool ready = g.haveSurvey && g.settings.loaded();
    const bool dirty = ready && launcherSettingsDirty();
    ShowWindow(lg.presetStatus, shown && g.haveSurvey ? SW_SHOW : SW_HIDE);
    std::wstring status;
    if (!ready) {
        status = trLine(g.settings.lastError());
    } else if (!g.settings.editsInDraft()) {
        status = g.settings.writesLive()
                     ? tr(L"Default edits apply live (marked rows need a restart).")
                     : tr(L"Default edits save right away; press Play to apply.");
    } else {
        status = dirty ? tr(L"Unsaved preset changes. Save or discard before playing.")
                       : tr(L"Preset draft: edits stay unsaved until you save.");
    }
    if (lg.lastPresetStatus != status) {
        lg.lastPresetStatus = status;
        SetWindowTextW(lg.presetStatus, status.c_str());
    }
    const bool canSelect = g.haveSurvey && !launcherBusy();
    const bool enabled = canSelect && ready;
    EnableWindow(lg.settingsPreset, canSelect);
    EnableWindow(lg.presetName, enabled);
    EnableWindow(lg.removePreset, canSelect && !dirty && !launcherSelectedPreset().empty());
    EnableWindow(lg.savePresetChanges, enabled && dirty);
    EnableWindow(lg.discardPresetChanges, enabled && dirty);
    EnableWindow(lg.savePreset, enabled && !launcherPresetName().empty());
}

bool confirmLauncherDiscard() {
    settingsListFinishEdit(g.settingsList);
    if (!g.settings.hasUnsavedChanges()) return true;
    if (MessageBoxW(g.window, tr(L"Discard your unsaved settings changes?"), kAppTitle,
                    MB_OKCANCEL | MB_ICONQUESTION | MB_DEFBUTTON2) != IDOK)
        return false;
    g.settings.discardChanges();
    return true;
}

bool requireSavedLauncherSettings() {
    settingsListFinishEdit(g.settingsList);
    if (!g.settings.hasUnsavedChanges()) return true;
    MessageBoxW(g.window, tr(L"Save or discard your changes on the Settings tab first."), kAppTitle,
                MB_OK | MB_ICONINFORMATION);
    return false;
}

void showLauncherPresetError() {
    const std::wstring error = trLine(g.settings.lastError());
    MessageBoxW(g.window, error.c_str(), kAppTitle, MB_OK | MB_ICONWARNING);
}

// The install Play was last pressed for, as an index into g.installs, else g.installs.size(). A folder
// that was browsed to is put back in the list while it still holds a game the window would take.
size_t launcherRememberedInstall() {
    LauncherState state;
    state.load(joinPath(launcherRootsFor(g.args).launcherDir(), L"launcher.ini"), nullptr);
    GameInstall restored;
    const size_t choice = rememberedInstallChoice(g.installs, state.lastInstall(), describeDir, eliteExeIsLegacy, &restored);
    if (choice == kNoRememberedInstall) return g.installs.size();
    if (choice == g.installs.size()) {
        g.installs.push_back(restored);
        const std::wstring label = restored.source + L"  \x00b7  " + restored.dir;
        SendMessageW(g.combo, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(label.c_str()));
    }
    return choice;
}

int launcherButtonWidth(HDC dc, HWND button, int minWidth, int maxWidth) {
    wchar_t label[128]{};
    GetWindowTextW(button, label, 128);
    const int widthPx = ui::textWidth(dc, label, ui::fonts().body) + dp(24);
    const int width = g.dpi > 0 ? MulDiv(widthPx, 96, static_cast<int>(g.dpi)) : minWidth;
    return std::clamp(width, minWidth, maxWidth);
}

void moveLauncherCombo(HWND combo, int x, int y, int width) {
    ui::styleCombo(combo, g.dpi, true);
    // MoveWindow sizes the dropdown list as well as positioning its closed field.
    moveContentControl(combo, dp(x), dp(y), dp(width), dp(kPresetFieldH + 6 * 24), TRUE);
    SendMessageW(combo, CB_SETITEMHEIGHT, 0, dp(24));
    SendMessageW(combo, CB_SETITEMHEIGHT, static_cast<WPARAM>(-1), dp(22));
    RECT rc{};
    GetWindowRect(combo, &rc);
    const int itemHeight = dp(kPresetFieldH) - (rc.bottom - rc.top - dp(22));
    if (itemHeight > 0) SendMessageW(combo, CB_SETITEMHEIGHT, static_cast<WPARAM>(-1), itemHeight);
}

void layoutLauncherPresetManager(HDC dc, int left, int right) {
    const int labelW = 98;
    const int x = left + labelW;
    const int gap = 10;
    const int buttonW = std::max({launcherButtonWidth(dc, lg.savePreset, 124, 196),
                                  launcherButtonWidth(dc, lg.removePreset, 124, 196),
                                  launcherButtonWidth(dc, lg.discardPresetChanges, 124, 196)});
    const int buttonX = right - buttonW;
    const int saveW = launcherButtonWidth(dc, lg.savePresetChanges, 124, 196);
    const int saveX = buttonX - gap - saveW;
    const int nameW = buttonX - x - gap;
    moveLauncherCombo(lg.settingsPreset, x, kPresetFirstRowY, saveX - x - gap);
    moveContentControl(lg.savePresetChanges, dp(saveX), dp(kPresetFirstRowY), dp(saveW), dp(kPresetFieldH), TRUE);
    moveContentControl(lg.removePreset, dp(buttonX), dp(kPresetFirstRowY), dp(buttonW), dp(kPresetFieldH), TRUE);
    moveContentControl(lg.presetStatus, dp(x), dp(kPresetStatusY), dp(nameW), dp(kPresetStatusH), TRUE);
    moveContentControl(lg.discardPresetChanges, dp(buttonX), dp(kPresetStatusY), dp(buttonW), dp(kPresetStatusH), TRUE);
    moveContentControl(lg.savePreset, dp(buttonX), dp(kPresetNameRowY), dp(buttonW), dp(kPresetFieldH), TRUE);
    const int nameTop = dp(kPresetNameRowY);
    const int nameBottom = dp(kPresetNameRowY + kPresetFieldH);
    const int nameTextH = ui::textHeightPx(ui::fonts().body);
    moveContentControl(lg.presetName, dp(x + 8), nameTop + std::max(0, (nameBottom - nameTop - nameTextH) / 2),
                       dp(nameW - 16), nameTextH, TRUE);
    lg.settingsPresetLabelPx = RECT{dp(left), dp(kPresetFirstRowY), dp(x - 8), dp(kPresetFirstRowY + kPresetFieldH)};
    lg.presetNameLabelPx = RECT{dp(left), nameTop, dp(x - 8), nameBottom};
    lg.presetNameFramePx = RECT{dp(x), nameTop, dp(x + nameW), nameBottom};
}

// Shows, hides and enables everything the launcher owns, from the session and the survey.
void updateLauncherControls() {
    if (!lg.session) return;
    const bool onPlay = g.screen == Screen::Play;
    const bool onSetup = g.screen == Screen::Install;
    const bool payloadOk = launcherPayloadReady();
    const bool payloadLoading = lg.session->payloadState() == PayloadState::Loading;
    const bool busy = launcherBusy();
    const bool gameHere = g.haveSurvey && g.survey.gameRunningHere;

    // Install and Repair need the payload; Uninstall works without one (the planner then only keeps more).
    const bool survey = g.haveSurvey;
    if (survey && !launcherSettingsDirty() && !launcherModeAvailable(launcherSelectedMode()))
        loadLauncherSettings();
    refreshLauncherSettingsFolder();
    const wchar_t* installLabel = installButtonLabel();
    if (g.install && lg.lastInstallLabel != installLabel) {
        lg.lastInstallLabel = installLabel;
        SetWindowTextW(g.install, installLabel);
    }
    EnableWindow(g.install, survey && payloadOk && !busy && !gameHere);
    EnableWindow(g.repair, survey && payloadOk && !busy && !gameHere);
    EnableWindow(g.uninstall, survey && !payloadLoading && !busy && !gameHere);

    const bool available = lg.session->checkState() == CheckState::Available && !lg.session->updating();
    const wchar_t* updateLabel = launcherFolderHasEdup() ? tr(L"Download & update") : tr(L"Download & install");
    lg.playBannerShown = onPlay && (available || lg.session->updating());

    // Play route and options (shown on Screen::Play).
    lg.playCaption.clear();
    bool showDirect = false, showSteamFrontier = false, showVrMode = false,
         playEnabled = false, sharedSteamPrefix = false;
    const bool hasVr = launcherModeAvailable("vr");
    const bool hasFlat = launcherModeAvailable("flat");
    const bool selectedVr = launcherSelectedMode() == "vr";
    ui::setButtonStyle(lg.modeVr, selectedVr ? ui::ButtonStyle::SegmentActive : ui::ButtonStyle::Segment);
    ui::setButtonStyle(lg.modeFlat, selectedVr ? ui::ButtonStyle::Segment : ui::ButtonStyle::SegmentActive);
    const wchar_t* directLabel = tr(L"Start Elite directly (no Frontier launcher)");
    if (survey) {
        const LaunchRoute& route = launcherRouteFor(g.survey.game.source, g.survey.game.dir);
        const bool anyGame = g.survey.gameRunningHere || g.survey.gameRunningElsewhere;
        playEnabled = (selectedVr ? hasVr : hasFlat) &&
                      route.kind != RouteKind::None && !lg.session->playing() && !busy &&
                      !anyGame && !g.survey.gameRunStateUnknown;
        const bool frontierStore = route.kind == RouteKind::Frontier && _wcsicmp(g.survey.game.source.c_str(), L"Frontier launcher") == 0;
        const bool epic = route.kind == RouteKind::Epic;
        showDirect = (route.kind == RouteKind::Steam || frontierStore || epic) && lg.session->directLaunchOffered();
        const bool directOn = showDirect && lg.session->directLaunch();
        sharedSteamPrefix = runningUnderWine() && route.kind == RouteKind::Steam;
        showSteamFrontier = route.kind == RouteKind::Steam && directOn;
        directLabel = epic ? tr(L"Skip the Epic launcher") : tr(L"Start Elite directly (no Frontier launcher)");
        if (route.kind != RouteKind::None) {
            const bool bothModes = hasVr && hasFlat;
            // Non-direct Steam/Epic launches write StereoscopicMode in Settings.xml.
            showVrMode = hasVr && selectedVr && !directOn && route.kind != RouteKind::Frontier;
            const bool steamFrontierOn = showSteamFrontier && lg.session->steamFrontierLogin();
            if (route.kind == RouteKind::Frontier || directOn) {
                lg.playCaption = directOn ? (epic ? tr(L"Signs in to Epic and Frontier, starts Elite itself, and exits once Elite is running.")
                                              : frontierStore ? tr(L"Signs in itself. If that fails, it starts EDLaunch.")
                                              : steamFrontierOn ? tr(L"Signs in with your Frontier account. If that fails, it starts through Steam.")
                                                                : tr(L"Signs in itself. If that fails, it starts through Steam."))
                                 : bothModes ? tr(L"Starts EDLaunch with the mode you pick, then closes it when Elite exits.")
                                 : hasVr ? tr(L"Starts EDLaunch in VR, then closes it when Elite exits.")
                                         : tr(L"Starts EDLaunch in flat, then closes it when Elite exits.");
            } else if (sharedSteamPrefix) {
                lg.playCaption = tr(L"Requests the selected mode in Steam. If Proton waits, close ED-UP.");
            } else {
                lg.playCaption = route.kind == RouteKind::Steam
                                     ? tr(L"Sets Elite's 3D mode in Settings.xml, then starts Elite through Steam.")
                                     : tr(L"Sets Elite's 3D mode in Settings.xml, then starts Elite through Epic.");
            }
        } else {
            lg.playCaption = fromUtf8(route.why);
        }
        if (gameHere || g.survey.gameRunningElsewhere) lg.playCaption = tr(L"Elite is already running.");
    } else lg.playCaption = tr(L"Pick an install above first.");
    if (lg.session->playing() || !lg.session->playLine().empty()) lg.playCaption = fromUtf8(lg.session->playLine());

    if (lg.direct && lg.lastDirectLabel != directLabel) {
        lg.lastDirectLabel = directLabel;
        SetWindowTextW(lg.direct, directLabel);
    }

    lg.launchBottom = showDirect ? kLaunchBottomWithDirect : kLaunchBottomNoDirect;

    // Re-measure and move controls only when screen, scale, labels or card height actually changed,
    // avoiding repeated GetDC/textWidth/MoveWindow work on every download progress tick (#198).
    const bool needRelayout = lg.layoutDirty || lg.lastLayoutScreen != g.screen || lg.lastLayoutDpi != g.dpi ||
                              lg.lastAvailable != available || lg.lastPlayBanner != lg.playBannerShown ||
                              lg.lastShowDirect != showDirect ||
                              lg.lastUpdateLabel != updateLabel;
    if (needRelayout) {
        lg.layoutDirty = false;
        lg.lastLayoutScreen = g.screen;
        lg.lastLayoutDpi = g.dpi;
        lg.lastAvailable = available;
        lg.lastPlayBanner = lg.playBannerShown;
        lg.lastShowDirect = showDirect;
        lg.lastUpdateLabel = updateLabel;

        const int innerLeft = kMargin + kCardPad;
        const int innerRight = g.layoutWidth - kMargin - kCardPad;
        HDC dc = GetDC(g.window);
        const HFONT font = ui::fonts().body;

        // Update button (shared HWND: sits in Play's update banner or Setup's Updates card).
        if (lg.update) {
            SetWindowTextW(lg.update, updateLabel);
            const int labelPx = ui::textWidth(dc, updateLabel, font) + dp(28);
            int btnW = g.dpi > 0 ? MulDiv(labelPx, 96, static_cast<int>(g.dpi)) : 140;
            if (btnW < 126) btnW = 126;
            if (btnW > 210) btnW = 210;
            const int btnLeft = innerRight - btnW;
            const int btnY = onPlay ? (lg.launchBottom + 10 + (kPlayBannerH - 28) / 2) : (kUpdatesTop + 34);
            lg.updateTextRight = available ? (btnLeft - 12) : innerRight;
            moveContentControl(lg.update, dp(btnLeft), dp(btnY), dp(btnW), dp(28), TRUE);
        }
        if (lg.rc) {
            const int rcW = 248;
            moveContentControl(lg.rc, dp(innerRight - rcW), dp(kUpdatesTop + 8), dp(rcW), dp(22), TRUE);
        }

        const int modeW = std::max(launcherButtonWidth(dc, lg.modeVr, 58, 96),
                                   launcherButtonWidth(dc, lg.modeFlat, 58, 96));
        const int playX = innerLeft + 2 * modeW + 18;
        const int playW = launcherButtonWidth(dc, lg.play, 104, 136);
        moveContentControl(lg.modeVr, dp(innerLeft), dp(kLaunchBtnY), dp(modeW), dp(kLaunchBtnH), TRUE);
        moveContentControl(lg.modeFlat, dp(innerLeft + modeW + 4), dp(kLaunchBtnY), dp(modeW), dp(kLaunchBtnH), TRUE);
        moveContentControl(lg.play, dp(playX), dp(kLaunchBtnY), dp(playW), dp(kLaunchBtnH), TRUE);
        lg.playCaptionLeft = playX + playW + 18;

        const int presetX = innerLeft + 80;
        moveLauncherCombo(lg.playPreset, presetX, kLaunchPresetY, 226);
        lg.playPresetLabelPx = RECT{dp(innerLeft), dp(kLaunchPresetY), dp(presetX - 8), dp(kLaunchPresetY + kPresetFieldH)};
        const int vrModeW = 212;
        const int vrModeX = innerRight - vrModeW;
        moveLauncherCombo(lg.vrMode, vrModeX, kLaunchPresetY, vrModeW);
        lg.vrModeLabelPx = RECT{dp(presetX + 238), dp(kLaunchPresetY), dp(vrModeX - 8), dp(kLaunchPresetY + kPresetFieldH)};
        if (g.screen == Screen::Settings) layoutLauncherPresetManager(dc, innerLeft, innerRight);

        // Direct launch checkbox gets the full interior width on its own clean row.
        if (lg.direct)
            moveContentControl(lg.direct, dp(innerLeft), dp(kLaunchDirectY), dp(innerRight - innerLeft), dp(22), TRUE);

        // Bottom options row inside Launch card.
        const int optY = showDirect ? kLaunchOptWithDirectY : kLaunchOptNoDirectY;
        if (lg.closeAfter) moveContentControl(lg.closeAfter, dp(innerLeft), dp(optY + 3), dp(340), dp(22), TRUE);
        if (lg.steamFrontier)
            moveContentControl(lg.steamFrontier, dp(innerLeft + 352), dp(optY + 3), dp(innerRight - (innerLeft + 352)), dp(22), TRUE);

        if (lg.vrRefresh) {
            const int wRefresh = ui::textWidth(dc, tr(L"Refresh"), ui::fonts().caption);
            const int wChecking = ui::textWidth(dc, tr(L"Checking..."), ui::fonts().caption);
            const int labelPx = (wRefresh > wChecking ? wRefresh : wChecking) + dp(22);
            int btnW = g.dpi > 0 ? MulDiv(labelPx, 96, static_cast<int>(g.dpi)) : 82;
            if (btnW < 76) btnW = 76;
            if (btnW > 136) btnW = 136;
            const int vrTop = launcherVrTop();
            moveContentControl(lg.vrRefresh, dp(innerRight - btnW), dp(vrTop + 7), dp(btnW), dp(22), TRUE);
        }

        ReleaseDC(g.window, dc);
    }

    ShowWindow(lg.update, (onPlay || onSetup) && available ? SW_SHOW : SW_HIDE);
    EnableWindow(lg.update, !lg.session->applying());
    ShowWindow(lg.rc, onSetup ? SW_SHOW : SW_HIDE);
    if (lg.vrRefresh) {
        ShowWindow(lg.vrRefresh, onPlay ? SW_SHOW : SW_HIDE);
        EnableWindow(lg.vrRefresh, !lg.vrProbingBusyUi);
    }

    for (HWND control : {lg.modeVr, lg.modeFlat, lg.play, lg.playPreset})
        ShowWindow(control, onPlay ? SW_SHOW : SW_HIDE);
    EnableWindow(lg.modeVr, hasVr && !busy);
    EnableWindow(lg.modeFlat, hasFlat && !busy);
    EnableWindow(lg.play, playEnabled);
    EnableWindow(lg.playPreset, survey && !busy);
    EnableWindow(g.settingsList, !lg.session->updating());
    updateLauncherPresetManager();

    ShowWindow(lg.direct, onPlay && showDirect ? SW_SHOW : SW_HIDE);
    EnableWindow(lg.direct, !lg.session->playing() && !busy);
    if (ui::checkboxChecked(lg.direct) != lg.session->directLaunch()) ui::toggleCheckbox(lg.direct);

    ShowWindow(lg.closeAfter, onPlay ? SW_SHOW : SW_HIDE);
    EnableWindow(lg.closeAfter, !busy);
    if (ui::checkboxChecked(lg.closeAfter) != lg.session->closeAfterStartSetting()) ui::toggleCheckbox(lg.closeAfter);

    ShowWindow(lg.steamFrontier, onPlay && showSteamFrontier ? SW_SHOW : SW_HIDE);
    EnableWindow(lg.steamFrontier, !lg.session->playing() && !busy);
    if (lg.steamFrontier && ui::checkboxChecked(lg.steamFrontier) != lg.session->steamFrontierLoginSetting())
        ui::toggleCheckbox(lg.steamFrontier);

    if (lg.vrMode) {
        ShowWindow(lg.vrMode, onPlay && showVrMode ? SW_SHOW : SW_HIDE);
        EnableWindow(lg.vrMode, !lg.session->playing() && !busy);
        const int wantMode = edvr::vrHeadsetModeToken(lg.session->vrStereoMode());
        LRESULT match = 0;
        const LRESULT count = SendMessageW(lg.vrMode, CB_GETCOUNT, 0, 0);
        for (LRESULT i = 0; i < count; ++i) {
            if (static_cast<int>(SendMessageW(lg.vrMode, CB_GETITEMDATA, static_cast<WPARAM>(i), 0)) == wantMode) {
                match = i;
                break;
            }
        }
        if (SendMessageW(lg.vrMode, CB_GETCURSEL, 0, 0) != match)
            SendMessageW(lg.vrMode, CB_SETCURSEL, static_cast<WPARAM>(match), 0);
    }
    launcherUpdateSettingsToggle();
}

void launcherRefresh() {
    updateLauncherControls();
    if (lg.session && lg.session->payloadState() == PayloadState::None && !lg.noPayloadShown && g.report) {
        lg.noPayloadShown = true;
        setReport(toUtf8(launcherNoPayloadText()));
    }
    const bool hasSignedLoader = launcherHasSignedOpenXrLoader();
    const bool loaderJustReady = hasSignedLoader && !lg.vrSawSignedPayload;
    lg.vrSawSignedPayload = hasSignedLoader;
    if (loaderJustReady && g.screen == Screen::Play && (!lg.vrHaveReport || !lg.vrReport.hasLiveResult)) {
        startVrHeadsetProbe(VrProbeTrigger::PlayTabOpened, /*bypassThrottle=*/true);
    }
    InvalidateRect(g.window, nullptr, FALSE);
}

// Positions the controls the launcher cards own. Called from applyLayout, after its own loop, because their
// visibility is the session's call and not the screen's alone.
void layoutLauncherControls() {
    if (!lg.update) return;
    // These are not in `places`, so a change of scale does not reach their font on its own.
    for (HWND control :
         {lg.update, lg.rc, lg.modeVr, lg.modeFlat, lg.play, lg.playPreset, lg.direct, lg.closeAfter, lg.steamFrontier,
          lg.vrMode, lg.settingsPreset, lg.presetName, lg.savePreset, lg.savePresetChanges,
          lg.discardPresetChanges, lg.removePreset})
        if (control) SendMessageW(control, WM_SETFONT, reinterpret_cast<WPARAM>(ui::fonts().body), TRUE);
    for (HWND control : {lg.vrRefresh, lg.themeToggle, lg.presetStatus})
        if (control) SendMessageW(control, WM_SETFONT, reinterpret_cast<WPARAM>(ui::fonts().caption), TRUE);
    if (g.openSettingsFolder) {
        const bool onSettings = g.screen == Screen::Settings;
        ShowWindow(g.openSettingsFolder, onSettings ? SW_SHOW : SW_HIDE);
        if (onSettings) {
            const HFONT font = ui::fonts().body;
            SendMessageW(g.openSettingsFolder, WM_SETFONT, reinterpret_cast<WPARAM>(font), TRUE);
            HDC dc = GetDC(g.window);
            const int right = dp(g.layoutWidth - kMargin - kCardPad);
            const int left = dp(kMargin + kCardPad) + dp(kSettingsSearchFrameWidth) + dp(12);
            const int width = std::min(right - left, ui::textWidth(dc, tr(L"Open settings folder"), font) + dp(24));
            ReleaseDC(g.window, dc);
            moveContentControl(g.openSettingsFolder, right - width, dp(kSettingsSearchY), width, dp(32), TRUE);
        }
    }
    // Position the footer even before kMsgFirstScan creates lg.session.
    if (lg.themeToggle) {
        moveContentControl(lg.themeToggle, dp(kMargin), dp(layoutBottom(kTipTop - 2)), dp(70), dp(22), TRUE);
    }
    lg.layoutDirty = true;
    updateLauncherControls();
}

std::wstring fillVrPlaceholders(const wchar_t* pattern, const std::wstring& a,
                                const std::wstring& b = L"", const std::wstring& c = L"") {
    std::wstring out = pattern ? pattern : L"";
    const std::wstring* vals[3] = {&a, &b, &c};
    for (int i = 0; i < 3; ++i) {
        const size_t at = out.find(L"%s");
        if (at == std::wstring::npos) break;
        out.replace(at, 2, *vals[i]);
    }
    return out;
}

void paintLauncherVrCard(HDC dc) {
    const ui::Theme& t = ui::theme();
    const ui::Fonts& f = ui::fonts();
    const int top = launcherVrTop();
    const int bottom = top + kVrCardH;

    const RECT card{dp(kMargin), dp(top), dp(g.layoutWidth - kMargin), dp(bottom)};
    ui::paintCard(dc, card, g.dpi);

    const VrHeadsetReport& vr = lg.vrReport;
    const wchar_t* badgeText = tr(L"Checking...");
    COLORREF badgeColour = t.muted;
    switch (vr.status) {
        case VrStatusKind::Ready:
            badgeText = tr(L"Ready");
            badgeColour = t.good;
            break;
        case VrStatusKind::Standby:
            badgeText = tr(L"Standby");
            badgeColour = t.warn;
            break;
        case VrStatusKind::HeadsetUnverified:
            badgeText = tr(L"Unverified");
            badgeColour = t.warn;
            break;
        case VrStatusKind::RuntimeUnverified:
            badgeText = tr(L"Runtime unverified");
            badgeColour = t.warn;
            break;
        case VrStatusKind::RuntimeInactive:
            badgeText = tr(L"Runtime off");
            badgeColour = (vr.headsetFromUsb || vr.runtimeMismatch) ? t.warn : t.muted;
            break;
        case VrStatusKind::NotConfigured:
            badgeText = tr(L"Not configured");
            badgeColour = t.warn;
            break;
        case VrStatusKind::Error:
            badgeText = tr(L"Check failed");
            badgeColour = t.bad;
            break;
        case VrStatusKind::Checking:
        default:
            badgeText = tr(L"Checking...");
            badgeColour = t.muted;
            break;
    }

    const int innerLeftPx = dp(kMargin + kCardPad);
    const int innerRightPx = dp(g.layoutWidth - kMargin - kCardPad);

    const std::wstring heading = tr(L"VR headset");
    const int headW = ui::textWidth(dc, heading, f.heading);
    RECT headRect{innerLeftPx, dp(top + 7), innerLeftPx + headW + dp(4), dp(top + 29)};
    ui::drawText(dc, heading, headRect, f.heading, t.text, DT_LEFT | DT_VCENTER | DT_SINGLELINE);

    ui::paintStatusPill(dc, innerLeftPx + headW + dp(10), dp(top + 8), dp(20), badgeColour, badgeText,
                        f.caption, g.dpi);

    // Primary readout line: detected headset (left, bold) + active VR runtime (right, caption).
    std::wstring headsetLine;
    bool headsetDim = false;
    if (vr.status == VrStatusKind::Checking) {
        headsetLine = tr(L"Checking VR headset and runtime...");
        headsetDim = true;
    } else if (!vr.headsetName.empty()) {
        headsetLine = vr.headsetName;
    } else if (vr.status == VrStatusKind::Ready) {
        headsetLine = tr(L"VR headset detected");
    } else if (vr.status == VrStatusKind::Standby) {
        headsetLine = tr(L"Waiting for headset");
        headsetDim = true;
    } else if (vr.status == VrStatusKind::HeadsetUnverified || vr.status == VrStatusKind::RuntimeUnverified) {
        headsetLine = tr(L"Headset status unknown");
        headsetDim = true;
    } else if (vr.status == VrStatusKind::NotConfigured) {
        headsetLine = tr(L"No VR runtime found");
        headsetDim = true;
    } else {
        headsetLine = tr(L"No headset detected");
        headsetDim = true;
    }

    std::wstring runtimeValue = vr.status == VrStatusKind::RuntimeUnverified ? tr(L"Wine/Proton OpenXR bridge")
        : vr.runtimeDisplayName.empty() ? tr(L"None") : vr.runtimeDisplayName;
    if (!vr.runtimeVersion.empty() && !vr.runtimeDisplayName.empty()) {
        runtimeValue += L" " + vr.runtimeVersion;
    }
    const std::wstring runtimeLine =
        vr.status == VrStatusKind::Checking ? std::wstring()
                                            : (std::wstring(tr(L"VR runtime")) + L": " + runtimeValue);

    int headsetRightPx = innerRightPx;
    if (!runtimeLine.empty()) {
        const int maxRuntimeW = (innerRightPx - innerLeftPx) * 46 / 100;
        int rtW = ui::textWidth(dc, runtimeLine, f.caption) + dp(4);
        if (rtW > maxRuntimeW) rtW = maxRuntimeW;
        const int rtLeftPx = innerRightPx - rtW;
        RECT rtRect{rtLeftPx, dp(top + 35), innerRightPx, dp(top + 54)};
        ui::drawText(dc, runtimeLine, rtRect, f.caption, t.subtext,
                     DT_RIGHT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
        headsetRightPx = rtLeftPx - dp(12);
    }

    RECT headsetRect{innerLeftPx, dp(top + 34), headsetRightPx, dp(top + 54)};
    ui::drawText(dc, headsetLine, headsetRect, headsetDim ? f.body : f.bodyBold,
                 headsetDim ? t.subtext : t.text, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);

    // Detail & guidance line (up to 2 lines).
    std::wstring detailLine;
    COLORREF detailColour = t.subtext;
    const std::wstring rtName = vr.runtimeDisplayName.empty() ? std::wstring(L"OpenXR") : vr.runtimeDisplayName;
    switch (vr.status) {
        case VrStatusKind::Checking:
            detailLine = tr(L"Inspecting the active OpenXR runtime, running VR services, and connected hardware.");
            break;
        case VrStatusKind::Ready:
            if (vr.openCompositeInstalled) {
                detailLine = tr(L"OpenComposite is installed as Elite's openvr_api.dll, so ED-UP's VR bridge is not active.");
                detailColour = t.warn;
            } else if (!vr.transportName.empty()) {
                detailLine = fillVrPlaceholders(tr(L"Connected via %s and ready for VR launch."), vr.transportName);
            } else {
                detailLine = tr(L"Connected and ready for VR launch.");
            }
            break;
        case VrStatusKind::HeadsetUnverified:
        case VrStatusKind::Standby:
            if (vr.openCompositeInstalled) {
                detailLine = tr(L"OpenComposite is installed as Elite's openvr_api.dll, so ED-UP's VR bridge is not active.");
                detailColour = t.warn;
            } else if (vr.status == VrStatusKind::HeadsetUnverified) {
                detailLine = tr(L"Select Refresh to check your headset.");
            } else {
                detailLine = fillVrPlaceholders(
                    tr(L"%s is running, but no active headset responded. Wake or connect your headset, then refresh."),
                    rtName);
            }
            break;
        case VrStatusKind::RuntimeUnverified:
            if (vr.openCompositeInstalled) {
                detailLine = tr(L"OpenComposite is installed as Elite's openvr_api.dll, so ED-UP's VR bridge is not active.");
            } else if (!vr.mismatchRuntimeName.empty()) {
                detailLine = fillVrPlaceholders(
                    tr(L"%s is running on the host. This Wine/Proton session could not verify OpenXR access."),
                    vr.mismatchRuntimeName);
            } else {
                detailLine = tr(L"The Wine/Proton OpenXR bridge is configured. Access to its Linux runtime could not be verified.");
            }
            detailColour = t.warn;
            break;
        case VrStatusKind::RuntimeInactive:
            if (vr.openCompositeInstalled) {
                detailLine = tr(L"OpenComposite is installed as Elite's openvr_api.dll, so ED-UP's VR bridge is not active.");
                detailColour = t.warn;
            } else if (vr.runtimeMismatch && !vr.mismatchRuntimeName.empty()) {
                detailLine = fillVrPlaceholders(
                    tr(L"%s is running while %s is set as your active OpenXR runtime. Switch OpenXR or start %s."),
                    vr.mismatchRuntimeName, rtName, rtName);
                detailColour = t.warn;
            } else if (vr.headsetFromUsb) {
                detailLine = fillVrPlaceholders(
                    tr(L"Detected over USB. Start %s to connect before launching Elite in VR."), rtName);
            } else {
                detailLine = fillVrPlaceholders(
                    tr(L"%s is your active OpenXR runtime, but is not running yet. Start it or connect your headset."),
                    rtName);
            }
            break;
        case VrStatusKind::NotConfigured:
            if (vr.activeRuntimeMissingFile) {
                detailLine = tr(L"Active OpenXR runtime file is missing. Open SteamVR, Meta Horizon Link, Virtual Desktop, or Pimax Play to restore it.");
                detailColour = t.warn;
            } else if (!vr.linuxHostRuntimeName.empty()) {
                detailLine = fillVrPlaceholders(
                    tr(L"%s was found on Linux, but no Windows OpenXR runtime is registered in this Wine/Proton prefix."),
                    vr.linuxHostRuntimeName);
                detailColour = t.warn;
            } else if (vr.headsetFromUsb) {
                detailLine = tr(L"Detected over USB, but no active OpenXR runtime is registered yet.");
                detailColour = t.warn;
            } else {
                detailLine = tr(L"No active OpenXR runtime is registered. Start SteamVR, Meta Horizon Link, Virtual Desktop, Pimax Play, or WiVRn to enable VR.");
            }
            break;
        case VrStatusKind::Error:
            if (vr.localConfigInvalid) {
                detailLine = tr(L"edup_openxr.ini could not be read by ED-UP. Repair ED-UP or fix the file, then refresh.");
            } else if (vr.activeLibraryMissingFile) {
                detailLine = tr(L"Active OpenXR runtime library is missing. Open SteamVR, Meta Horizon Link, Virtual Desktop, or Pimax Play to restore it.");
            } else if (vr.liveProbeTimedOut) {
                detailLine = fillVrPlaceholders(
                    tr(L"%s did not respond in time. Live checks are paused until you restart the launcher."), rtName);
            } else {
                detailLine = fillVrPlaceholders(
                    tr(L"The active OpenXR runtime could not be queried. Restart %s and refresh."), rtName);
            }
            detailColour = t.warn;
            break;
    }

    RECT detailRect{innerLeftPx, dp(top + 56), innerRightPx, dp(bottom - 6)};
    ui::drawText(dc, detailLine, detailRect, f.caption, detailColour,
                 DT_LEFT | DT_TOP | DT_WORDBREAK | DT_END_ELLIPSIS);
}

std::wstring launcherFormattedUpdateLine(COLORREF* colourOut) {
    const ui::Theme& t = ui::theme();
    COLORREF colour = t.text;
    if (lg.session->checkState() == CheckState::Refused) colour = t.warn;
    else if (lg.session->checkState() == CheckState::Skipped) colour = t.subtext;
    if (colourOut) *colourOut = colour;
    std::string statusLine = lg.session->updateLine();
    if (lg.session->checkState() == CheckState::Available && g.haveSurvey && g.survey.state.present &&
        !g.survey.state.edvrVersion.empty() && !installRecordStale(g.survey) &&
        statusLine == ("ED-UP " + g.survey.state.edvrVersion + " is available.")) {
        statusLine = "ED-UP " + g.survey.state.edvrVersion + " package available for repair and updates.";
    }
    return trLine(statusLine);
}

// Paints the Launch hero card and optional inline update notification strip on Screen::Play.
void paintLauncherPlay(HDC dc) {
    const ui::Theme& t = ui::theme();
    const ui::Fonts& f = ui::fonts();

    const RECT hero{dp(kMargin), dp(kLaunchTop), dp(g.layoutWidth - kMargin), dp(lg.launchBottom)};
    ui::paintAccentCard(dc, hero, g.dpi);

    RECT launchHead{dp(kMargin + kCardPad), dp(kLaunchTop + 10), dp(g.layoutWidth - kMargin - kCardPad),
                    dp(kLaunchTop + 28)};
    ui::drawText(dc, tr(L"Launch Mode"), launchHead, f.heading, t.text, DT_LEFT | DT_SINGLELINE | DT_END_ELLIPSIS);

    RECT divider{dp(kMargin + kCardPad), dp(kLaunchDividerY), dp(g.layoutWidth - kMargin - kCardPad),
                 dp(kLaunchDividerY) + 1};
    ui::fillRect(dc, divider, t.cardBorder);

    if (!lg.session) return;

    RECT caption{dp(lg.playCaptionLeft), dp(kLaunchBtnY - 2), dp(g.layoutWidth - kMargin - kCardPad),
                 dp(kLaunchBtnY + kLaunchBtnH + 2)};
    ui::drawText(dc, lg.playCaption, caption, f.caption, t.subtext, DT_LEFT | DT_VCENTER | DT_WORDBREAK | DT_END_ELLIPSIS);

    ui::drawText(dc, tr(L"Preset"), lg.playPresetLabelPx, f.caption, t.subtext,
                 DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
    if (lg.vrMode && IsWindowVisible(lg.vrMode)) {
        ui::drawText(dc, tr(L"VR 3D mode"), lg.vrModeLabelPx, f.caption, t.subtext,
                     DT_RIGHT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
    }

    if (lg.playBannerShown) {
        const int bannerTop = lg.launchBottom + 10;
        const RECT banner{dp(kMargin), dp(bannerTop), dp(g.layoutWidth - kMargin), dp(bannerTop + kPlayBannerH)};
        ui::fillRounded(dc, banner, dp(8), t.cardBg);
        ui::strokeRounded(dc, banner, dp(8), t.accent);
        COLORREF colour = t.text;
        const std::wstring text = launcherFormattedUpdateLine(&colour);
        RECT line{dp(kMargin + kCardPad), dp(bannerTop + 8), dp(lg.updateTextRight), dp(bannerTop + kPlayBannerH - 8)};
        ui::drawText(dc, text, line, f.body, colour, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
    }

    paintLauncherVrCard(dc);
}

void paintLauncherPresetManager(HDC dc) {
    const ui::Theme& t = ui::theme();
    const ui::Fonts& f = ui::fonts();
    const RECT card{dp(kMargin), dp(kContentTop), dp(g.layoutWidth - kMargin), dp(kSettingsTop - 12)};
    ui::paintCard(dc, card, g.dpi);
    const RECT heading{dp(kMargin + kCardPad), dp(kContentTop + 10), dp(g.layoutWidth - kMargin - kCardPad),
                       dp(kContentTop + 29)};
    const wchar_t* title = !g.haveSurvey ? tr(L"Settings presets")
                           : g.settingsEdition == "vr" ? tr(L"VR presets") : tr(L"Flat presets");
    ui::drawText(dc, title, heading, f.heading, t.text, DT_LEFT | DT_SINGLELINE | DT_END_ELLIPSIS);
    if (!lg.session) return;
    const UINT labelFlags = DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS;
    ui::drawText(dc, tr(L"Editing"), lg.settingsPresetLabelPx, f.caption, t.subtext, labelFlags);
    ui::drawText(dc, tr(L"New name"), lg.presetNameLabelPx, f.caption, t.subtext, labelFlags);
    ui::fillRounded(dc, lg.presetNameFramePx, dp(6), t.control);
    ui::strokeRounded(dc, lg.presetNameFramePx, dp(6), GetFocus() == lg.presetName ? t.accent : t.controlBorder);
}

// Paints the Updates card at the top of Screen::Install (Setup tab).
void paintLauncherUpdatesCard(HDC dc) {
    const ui::Theme& t = ui::theme();
    const ui::Fonts& f = ui::fonts();

    const RECT updatesCard{dp(kMargin), dp(kUpdatesTop), dp(g.layoutWidth - kMargin), dp(kUpdatesBottom)};
    ui::paintCard(dc, updatesCard, g.dpi);
    RECT updatesHead{dp(kMargin + kCardPad), dp(kUpdatesTop + 8), dp(kMargin + kCardPad + 200),
                     dp(kUpdatesTop + 26)};
    ui::drawText(dc, tr(L"Updates"), updatesHead, f.heading, t.text, DT_LEFT | DT_SINGLELINE | DT_END_ELLIPSIS);
    if (!lg.session) return;

    COLORREF colour = t.text;
    const std::wstring text = launcherFormattedUpdateLine(&colour);
    RECT line{dp(kMargin + kCardPad), dp(kUpdatesTop + 34), dp(lg.updateTextRight), dp(kUpdatesTop + 62)};
    ui::drawText(dc, text, line, f.body, colour, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
}

void refillVrModeChoices() {
    if (!lg.vrMode) return;
    int selectedMode = lg.session ? edvr::vrHeadsetModeToken(lg.session->vrStereoMode()) : 0;
    const LRESULT cur = SendMessageW(lg.vrMode, CB_GETCURSEL, 0, 0);
    if (cur != CB_ERR)
        selectedMode = static_cast<int>(SendMessageW(lg.vrMode, CB_GETITEMDATA, static_cast<WPARAM>(cur), 0));
    SendMessageW(lg.vrMode, CB_RESETCONTENT, 0, 0);
    LRESULT match = 0;
    for (const VrModeChoice& choice : kVrModeChoices) {
        const LRESULT idx = SendMessageW(lg.vrMode, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(tr(choice.label)));
        if (idx >= 0) {
            const int token = edvr::vrHeadsetModeToken(choice.mode);
            SendMessageW(lg.vrMode, CB_SETITEMDATA, static_cast<WPARAM>(idx), static_cast<LPARAM>(token));
            if (token == selectedMode) match = idx;
        }
    }
    SendMessageW(lg.vrMode, CB_SETCURSEL, static_cast<WPARAM>(match), 0);
}

void refillScopeChoices() {
    if (!g.scopeCombo) return;
    const LRESULT sel = SendMessageW(g.scopeCombo, CB_GETCURSEL, 0, 0);
    SendMessageW(g.scopeCombo, CB_RESETCONTENT, 0, 0);
    for (const wchar_t* choice : kScopeChoices) {
        SendMessageW(g.scopeCombo, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(tr(choice)));
    }
    SendMessageW(g.scopeCombo, CB_SETCURSEL, sel == CB_ERR ? 0 : sel, 0);
}

void setControlText(int id, const wchar_t* english) {
    if (HWND control = GetDlgItem(g.window, id)) SetWindowTextW(control, tr(english));
}

void syncThemeToggleLabel() {
    if (!lg.themeToggle) return;
    const ui::ThemeMode mode = ui::themeMode();
    const wchar_t* label = mode == ui::ThemeMode::Dark  ? tr(L"Theme: dark (follow Windows)")
                           : mode == ui::ThemeMode::Light ? tr(L"Theme: light (switch to dark)")
                                                          : tr(L"Theme: follow Windows (switch to light)");
    SetWindowTextW(lg.themeToggle, label);
}

// The words on the window, in the language `code` names. Does not write launcher.ini.
void applyLauncherLanguage(const std::string& code) {
    l10nSet(code.empty() ? l10nSystemCode() : l10nCanonicalCode(code));
    invalidateLauncherCache();
    setControlText(kIdTabPlay, L"Play");
    setControlText(kIdTabInstall, L"Setup");
    setControlText(kIdTabSettings, L"Settings");
    setControlText(kIdBrowse, L"Browse...");
    setControlText(kIdChkKeep, L"Keep the settings I have changed");
    setControlText(kIdChkPurge, L"Clean purge on uninstall");
    setControlText(kIdInstall, L"Install");
    if (g.haveSurvey && g.install) SetWindowTextW(g.install, installButtonLabel());
    setControlText(kIdRepair, L"Repair");
    setControlText(kIdUninstall, L"Uninstall");
    setControlText(kIdCollectLogs, L"Save logs");
    setControlText(kIdUpdate, L"Download & install");
    setControlText(kIdRc, L"Include release candidates");
    setControlText(kIdModeVr, L"VR");
    setControlText(kIdModeFlat, L"FLAT");
    setControlText(kIdPlay, L"Play");
    setControlText(kIdSavePreset, L"Save as new");
    setControlText(kIdSavePresetChanges, L"Save changes");
    setControlText(kIdDiscardPresetChanges, L"Discard changes");
    setControlText(kIdRemovePreset, L"Remove preset");
    setControlText(kIdOpenSettingsFolder, L"Open settings folder");
    setControlText(kIdDirect, L"Start Elite directly (no Frontier launcher)");
    setControlText(kIdCloseAfter, L"Close the launcher once Elite has started");
    setControlText(kIdSteamFrontier, L"Use Frontier account login");
    setControlText(kIdDiscord, L"Ask on Discord");
    setControlText(kIdCopyPath, L"Copy path");
    setControlText(kIdShowFolder, L"Show folder");
    setCaptionLabels();
    if (lg.vrRefresh) SetWindowTextW(lg.vrRefresh, lg.vrProbingBusyUi ? tr(L"Checking...") : tr(L"Refresh"));
    syncThemeToggleLabel();
    if (g.search) SendMessageW(g.search, EM_SETCUEBANNER, TRUE, reinterpret_cast<LPARAM>(tr(L"Search settings")));
    if (lg.presetName)
        SendMessageW(lg.presetName, EM_SETCUEBANNER, TRUE, reinterpret_cast<LPARAM>(tr(L"New preset name")));
    refillScopeChoices();
    refillVrModeChoices();
    syncLauncherPresetCombos(true);
    if (g.languageCombo) {
        const LRESULT count = SendMessageW(g.languageCombo, CB_GETCOUNT, 0, 0);
        for (LRESULT i = 0; i < count; ++i) {
            const auto stored = reinterpret_cast<const char*>(SendMessageW(g.languageCombo, CB_GETITEMDATA, static_cast<WPARAM>(i), 0));
            if (stored && l10nCode() == stored) {
                SendMessageW(g.languageCombo, CB_SETCURSEL, static_cast<WPARAM>(i), 0);
                break;
            }
        }
    }
    if (g.haveSurvey) rebuildStatus();
    if (lg.session) updateLauncherControls();
    if (lg.session && lg.session->payloadState() == PayloadState::None)
        setReport(toUtf8(launcherNoPayloadText()));
    applyLayout();
}

// CB_SETITEMDATA keeps the code. The pointer has static storage duration, so it outlives the control.
void fillLanguageCombo() {
    if (!g.languageCombo) return;
    SendMessageW(g.languageCombo, CB_RESETCONTENT, 0, 0);
    size_t count = 0;
    const L10nLanguage* langs = l10nLanguages(&count);
    for (size_t i = 0; i < count; ++i) {
        const LRESULT index = SendMessageW(g.languageCombo, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(langs[i].name));
        if (index >= 0) SendMessageW(g.languageCombo, CB_SETITEMDATA, static_cast<WPARAM>(index), reinterpret_cast<LPARAM>(langs[i].code));
    }
}

void applyNativeControlThemes() {
    const bool dark = ui::theme().dark;
    const wchar_t* cfd = dark ? L"DarkMode_CFD" : nullptr;
    const wchar_t* exp = dark ? L"DarkMode_Explorer" : nullptr;
    for (HWND combo : {g.combo, g.scopeCombo, g.languageCombo, lg.vrMode, lg.playPreset, lg.settingsPreset})
        ui::refreshComboTheme(combo);
    if (lg.presetName) SetWindowTheme(lg.presetName, cfd, nullptr);
    if (g.search) SetWindowTheme(g.search, cfd, nullptr);
    if (g.report) SetWindowTheme(g.report, exp, nullptr);
    if (g.settingsList) {
        SetWindowTheme(g.settingsList, exp, nullptr);
        settingsListRefreshTheme(g.settingsList);
    }
}

void applyLauncherTheme(const std::string& mode) {
    if (mode == "dark") ui::setThemeMode(ui::ThemeMode::Dark);
    else if (mode == "light") ui::setThemeMode(ui::ThemeMode::Light);
    else ui::setThemeMode(ui::ThemeMode::System);
    syncThemeToggleLabel();
    if (g.window) {
        if (!g.resizable) ui::applyWindowChrome(g.window);
        applyNativeControlThemes();
        RedrawWindow(g.window, nullptr, nullptr,
                     RDW_INVALIDATE | RDW_ALLCHILDREN | RDW_ERASE | RDW_FRAME | RDW_UPDATENOW);
    }
}

void createLauncherPresetManager(HWND window) {
    const HFONT font = ui::fonts().body;
    lg.settingsPreset = ui::makeCombo(window, kIdSettingsPreset, g.dpi, true);
    lg.savePresetChanges = ui::makeButton(window, L"Save changes", kIdSavePresetChanges, ui::ButtonStyle::Primary, font);
    lg.removePreset = ui::makeButton(window, L"Remove preset", kIdRemovePreset, ui::ButtonStyle::Secondary, font);
    lg.presetStatus = CreateWindowExW(0, L"STATIC", L"",
                                     WS_CHILD | SS_LEFT | SS_CENTERIMAGE | SS_ENDELLIPSIS | SS_NOPREFIX,
                                     0, 0, 10, 10, window,
                                     reinterpret_cast<HMENU>(static_cast<INT_PTR>(kIdPresetStatus)), nullptr, nullptr);
    SendMessageW(lg.presetStatus, WM_SETFONT, reinterpret_cast<WPARAM>(ui::fonts().caption), TRUE);
    lg.discardPresetChanges = ui::makeButton(window, L"Discard changes", kIdDiscardPresetChanges,
                                             ui::ButtonStyle::Secondary, font);
    lg.presetName = CreateWindowExW(0, L"EDIT", L"", WS_CHILD | WS_TABSTOP | ES_AUTOHSCROLL, 0, 0, 10, 10,
                                    window, reinterpret_cast<HMENU>(static_cast<INT_PTR>(kIdPresetName)),
                                    nullptr, nullptr);
    SendMessageW(lg.presetName, WM_SETFONT, reinterpret_cast<WPARAM>(font), TRUE);
    SendMessageW(lg.presetName, EM_SETLIMITTEXT, 60, 0);
    if (ui::theme().dark) SetWindowTheme(lg.presetName, L"DarkMode_CFD", nullptr);
    lg.savePreset = ui::makeButton(window, L"Save as new", kIdSavePreset, ui::ButtonStyle::Secondary, font);
    for (HWND button : {lg.savePresetChanges, lg.removePreset, lg.discardPresetChanges, lg.savePreset})
        ShowWindow(button, SW_HIDE);
}

void createLauncherControls(HWND window) {
    const ui::Fonts& f = ui::fonts();
    lg.update = ui::makeButton(window, L"Download & install", kIdUpdate, ui::ButtonStyle::Primary, f.body);
    lg.rc = ui::makeCheckbox(window, L"Include release candidates", kIdRc, false, f.body);
    lg.modeVr = ui::makeButton(window, L"VR", kIdModeVr, ui::ButtonStyle::SegmentActive, f.body);
    lg.modeFlat = ui::makeButton(window, L"FLAT", kIdModeFlat, ui::ButtonStyle::Segment, f.body);
    lg.play = ui::makeButton(window, L"Play", kIdPlay, ui::ButtonStyle::Primary, f.body);
    lg.playPreset = ui::makeCombo(window, kIdPlayPreset, g.dpi, true);
    lg.vrMode = ui::makeCombo(window, kIdVrMode, g.dpi, true);
    lg.direct = ui::makeCheckbox(window, L"Start Elite directly (no Frontier launcher)", kIdDirect, false, f.body);
    lg.closeAfter = ui::makeCheckbox(window, L"Close the launcher once Elite has started", kIdCloseAfter, false, f.body);
    lg.steamFrontier = ui::makeCheckbox(window, L"Use Frontier account login", kIdSteamFrontier, false, f.body);
    refillVrModeChoices();
    lg.vrRefresh = ui::makeButton(window, L"Refresh", kIdVrRefresh, ui::ButtonStyle::Secondary, f.caption);
    lg.themeToggle = ui::makeButton(window, L"Theme: follow Windows (switch to light)", kIdThemeToggle,
                                    ui::ButtonStyle::ThemeToggle, f.caption);
    syncThemeToggleLabel();
    for (HWND control :
         {lg.update, lg.rc, lg.modeVr, lg.modeFlat, lg.play, lg.playPreset, lg.vrMode, lg.direct, lg.closeAfter,
          lg.steamFrontier, lg.vrRefresh})
        ShowWindow(control, SW_HIDE);
}

// The window is up: load the payload, ask GitHub, and say what start-up had to say.
void launcherBegin() {
    SessionEnv env;
    env.roots = launcherRootsFor(g.args);
    env.payloadDir = g.args.payloadDir;
    env.channelOverride = g.args.channel;
    env.closeAfterStartArg = g.args.closeAfterStart;
    env.frontierLoginArg = g.args.frontierLogin;
    env.updatedFlag = g.args.updated;
    wchar_t installed[2]{};
    env.managedLinuxLauncher = runningUnderWine() &&
        GetEnvironmentVariableW(L"EDUP_LINUX_INSTALLED_LAUNCHER", installed, 2) == 1 && installed[0] == L'1';
    env.selectedGameDir = []() { return g.haveSurvey ? g.survey.game.dir : std::wstring(); };
    wchar_t self[MAX_PATH * 2]{};
    const DWORD n = GetModuleFileNameW(nullptr, self, static_cast<DWORD>(sizeof(self) / sizeof(self[0])));
    env.selfExe.assign(self, n);
    const HWND window = g.window;
    env.post = [window](std::function<void()> job) {
        std::function<void()>* heap = new std::function<void()>(std::move(job));
        if (!PostMessageW(window, kMsgLauncherJob, 0, reinterpret_cast<LPARAM>(heap))) delete heap;
    };
    env.changed = []() { launcherRefresh(); };
    env.canBeginUpdate = []() { return !launcherSettingsDirty(); };
    env.payloadSwitched = []() {
        // Switched: look at the folder again, then the ordinary install, with its plan and its confirmation.
        if (!g.haveSurvey) return false;
        g.survey = surveyTarget(g.survey.game, mirrorDirOfGame(g.survey.game));
        showSurvey();
        return runAction(AppArgs::Act::Install);
    };
    // A Frontier-store direct launch asks for the login, and for the code Frontier emails, in modal windows
    // of the launcher's own. Both run here, on the window's thread, while the session's worker waits.
    env.askLogin = [window](const std::string& note, LoginForm* form) {
        FrontierDialogOptions options;
        options.owner = window;
        options.dpi = g.dpi;
        options.underWine = runningUnderWine();
        return showFrontierLogin(options, note, form);
    };
    env.askCode = [window](const std::string& email, const std::string& note, std::string* code) {
        FrontierDialogOptions options;
        options.owner = window;
        options.dpi = g.dpi;
        options.underWine = runningUnderWine();
        return showFrontierCode(options, email, note, code);
    };
    env.closeWindow = [window]() { PostMessageW(window, WM_CLOSE, 0, 0); };
    env.windowAside = [window](bool aside) {
        ShowWindow(window, aside ? SW_MINIMIZE : SW_RESTORE);
        if (!aside) SetForegroundWindow(window);
    };
    // Direct launch is not offered under Wine yet: the Steam ticket and the game start have not been shown to
    // work inside a Proton prefix. --direct-dry-run stays, as the way to find out.
    env.directLaunchOffered = !runningUnderWine();
    env.startNewLauncher = [](const std::wstring& exe, const std::atomic<bool>& cancel) {
        // Portable Wine or Proton users reopen the updated launcher themselves.
        if (runningUnderWine()) return false;
        return startLauncherProcess(exe, restartArguments(true), true, &cancel);
    };
    const std::wstring settingsBackupDir = joinPath(env.roots.launcherDir(), L"backups");
    auto lastSettingsSnapshot = std::make_shared<SettingsXmlSnapshot>();
    env.detectVrMode = [](const std::wstring& gameDir) {
        return detectVrHeadsetModeFromSettingsXml(defaultEliteSettingsXmlPath(gameDir));
    };
    env.prepareLaunchMode = [settingsBackupDir, lastSettingsSnapshot](
                                bool vr, edvr::VrHeadsetMode preferredVrMode, std::string* error) {
        const std::wstring gameDir = g.haveSurvey ? g.survey.game.dir : std::wstring();
        return prepareSettingsXmlForLaunch(defaultEliteSettingsXmlPath(gameDir), settingsBackupDir, vr,
                                             preferredVrMode, error, L"EliteDangerous64.exe",
                                             lastSettingsSnapshot.get());
    };
    env.restoreLaunchMode = [lastSettingsSnapshot]() {
        restoreSettingsXmlFromSnapshot(*lastSettingsSnapshot);
        *lastSettingsSnapshot = SettingsXmlSnapshot();
    };
    lg.session.reset(new LauncherSession(env));
    lg.session->start();
    if (lg.session->includeReleaseCandidates()) ui::toggleCheckbox(lg.rc);
    if (g.window) SetTimer(g.window, kTimerVrProbe, kVrProbeIntervalMs, nullptr);
    launcherRefresh();
}

void launcherAfterScan() {
    if (lg.session && g.haveSurvey) {
        if (lg.session->seedVrStereoModeFromSettings(g.survey.game.dir) != edvr::VrHeadsetMode::NotSet) {
            updateLauncherControls();
        }
    }
    const std::string& note = launcherStartupNote();
    if (!note.empty() && g.haveSurvey) setReport(note);
    // Open on Play when ED-UP is already installed (the everyday workflow); stay on Setup
    // for first-run installs or explicit --autorun actions so Updates, Install and Log are up front.
    if (!g.args.autorun && g.args.action == AppArgs::Act::None && launcherFolderHasEdup()) {
        showScreen(Screen::Play);
    }
    launcherCheckEdhmInterference();
}

void launcherShutdown() {
    // A worker stuck connecting can hold the join for up to a network timeout, so the window goes first.
    if (g.window) {
        KillTimer(g.window, kTimerVrProbe);
        ShowWindow(g.window, SW_HIDE);
    }
    if (lg.vrProbeCtrl) {
        lg.vrProbeCtrl->shuttingDown.store(true);
        {
            std::lock_guard<std::mutex> lock(lg.vrProbeCtrl->mu);
            lg.vrProbeCtrl->window = nullptr;
        }
        if (lg.vrProbeCtrl->cancelEvent) SetEvent(lg.vrProbeCtrl->cancelEvent);
    }
    if (lg.vrProbeThread.joinable()) lg.vrProbeThread.join();
    lg.vrProbeCtrl.reset();
    if (lg.session) lg.session->shutdown();
}

// Closing is refused while the elevated copy is writing: it cannot be called back, and walking
// away from it would leave the user not knowing what it did.
bool launcherMayClose() {
    if (!lg.session || !lg.session->applying()) return true;
    setReport("An install is in progress. Wait for it to finish; this window closes when you press close again.\r\n");
    return false;
}

// Runs a job a worker thread posted.
void runLauncherJob(LPARAM param) {
    std::function<void()>* job = reinterpret_cast<std::function<void()>*>(param);
    if (!job) return;
    (*job)();
    delete job;
}

// WM_COMMAND for the launcher's own controls. True when it was one of them.
bool launcherCommand(int id, int code) {
    if (id == kIdThemeToggle && code == BN_CLICKED) {
        const ui::ThemeMode cur = ui::themeMode();
        const std::string next = cur == ui::ThemeMode::System ? "light"
                                 : cur == ui::ThemeMode::Light ? "dark"
                                                               : std::string();
        if (lg.session) {
            lg.session->setTheme(next);
        } else {
            const std::wstring dir = launcherRootsFor(g.args).launcherDir();
            if (createDirectories(dir)) {
                LauncherState state;
                if (state.load(joinPath(dir, L"launcher.ini"), nullptr)) {
                    state.setTheme(next);
                    state.save(nullptr);
                }
            }
        }
        applyLauncherTheme(next);
        return true;
    }
    if (!lg.session) return false;
    if (id == kIdPresetName) {
        if (code == EN_CHANGE) updateLauncherPresetManager();
        if (code == EN_SETFOCUS || code == EN_KILLFOCUS) InvalidateRect(g.window, nullptr, FALSE);
        return true;
    }
    if (id == kIdPlayPreset || id == kIdSettingsPreset) {
        if (code == CBN_SELCHANGE && g.haveSurvey && !launcherBusy()) {
            const HWND combo = id == kIdPlayPreset ? lg.playPreset : lg.settingsPreset;
            const LRESULT item = SendMessageW(combo, CB_GETCURSEL, 0, 0);
            const LRESULT data = item == CB_ERR ? CB_ERR : SendMessageW(combo, CB_GETITEMDATA, static_cast<WPARAM>(item), 0);
            if (data >= 0 && static_cast<size_t>(data) <= lg.presetNames.size()) {
                const std::wstring name = data == 0 ? std::wstring() : lg.presetNames[static_cast<size_t>(data - 1)];
                if (name == launcherSelectedPreset()) return true;
                if (!confirmLauncherDiscard()) {
                    syncLauncherPresetCombos(false);
                    return true;
                }
                launcherSelectedPreset() = name;
                SetWindowTextW(lg.presetName, L"");
                loadLauncherSettings();
                updateLauncherPresetManager();
                InvalidateRect(g.window, nullptr, FALSE);
                if (id == kIdPlayPreset && !g.settings.loaded()) showLauncherPresetError();
            }
        }
        return true;
    }
    if (id == kIdVrMode && code == CBN_SELCHANGE) {
        const LRESULT index = SendMessageW(lg.vrMode, CB_GETCURSEL, 0, 0);
        if (index != CB_ERR) {
            const int token = static_cast<int>(SendMessageW(lg.vrMode, CB_GETITEMDATA, static_cast<WPARAM>(index), 0));
            lg.session->setVrStereoMode(edvr::vrHeadsetModeFromInt(token));
        }
        return true;
    }
    if (code != BN_CLICKED) return false;
    switch (id) {
        case kIdModeVr:
        case kIdModeFlat: {
            const std::string mode = id == kIdModeVr ? "vr" : "flat";
            if (launcherBusy() || !launcherModeAvailable(mode) || launcherSelectedMode() == mode) return true;
            if (!confirmLauncherDiscard()) return true;
            launcherProfileChoice().mode = mode;
            SetWindowTextW(lg.presetName, L"");
            loadLauncherSettings();
            updateLauncherControls();
            InvalidateRect(g.window, nullptr, FALSE);
            return true;
        }
        case kIdSavePresetChanges: {
            if (!g.haveSurvey || launcherBusy()) return true;
            settingsListFinishEdit(g.settingsList);
            if (!g.settings.hasUnsavedChanges()) return true;
            if (!g.settings.saveChanges()) {
                showLauncherPresetError();
                return true;
            }
            updateLauncherControls();
            SetFocus(lg.settingsPreset);
            return true;
        }
        case kIdDiscardPresetChanges:
            if (g.haveSurvey && !launcherBusy() && confirmLauncherDiscard()) {
                loadLauncherSettings();
                updateLauncherPresetManager();
                SetFocus(lg.settingsPreset);
            }
            return true;
        case kIdSavePreset: {
            if (!g.haveSurvey || launcherBusy()) return true;
            const std::wstring name = launcherPresetName();
            if (name.empty()) return true;
            settingsListFinishEdit(g.settingsList);
            if (!g.settings.savePreset(name)) {
                showLauncherPresetError();
                return true;
            }
            launcherSelectedPreset() = name;
            g.settings.discardChanges();
            SetWindowTextW(lg.presetName, L"");
            loadLauncherSettings();
            updateLauncherPresetManager();
            SetFocus(lg.settingsPreset);
            return true;
        }
        case kIdRemovePreset: {
            if (!g.haveSurvey || launcherBusy()) return true;
            settingsListFinishEdit(g.settingsList);
            if (g.settings.hasUnsavedChanges()) return true;
            const std::wstring name = launcherSelectedPreset();
            if (name.empty()) return true;
            const std::wstring prompt = std::wstring(tr(L"Remove this preset?")) + L"\n\n" + name;
            if (MessageBoxW(g.window, prompt.c_str(), kAppTitle, MB_YESNO | MB_ICONQUESTION | MB_DEFBUTTON2) != IDYES)
                return true;
            if (!g.settings.removePreset(name)) {
                showLauncherPresetError();
                return true;
            }
            launcherSelectedPreset().clear();
            loadLauncherSettings();
            updateLauncherPresetManager();
            SetFocus(lg.settingsPreset);
            return true;
        }
        case kIdUpdate:
            if (requireSavedLauncherSettings()) lg.session->beginUpdate();
            return true;
        case kIdVrRefresh:
            startVrHeadsetProbe(VrProbeTrigger::ManualRefresh);
            return true;
        case kIdCloseAfter:
            ui::toggleCheckbox(lg.closeAfter);
            lg.session->setCloseAfterStart(ui::checkboxChecked(lg.closeAfter));
            return true;
        case kIdSteamFrontier: {
            ui::toggleCheckbox(lg.steamFrontier);
            const bool isSteam = g.haveSurvey && _wcsicmp(g.survey.game.source.c_str(), L"Steam") == 0;
            bool hasFrontierInstall = false;
            for (const GameInstall& inst : g.installs) {
                if (_wcsicmp(inst.source.c_str(), L"Frontier launcher") == 0) {
                    hasFrontierInstall = true;
                    break;
                }
            }
            lg.session->setSteamFrontierLogin(ui::checkboxChecked(lg.steamFrontier), isSteam && !hasFrontierInstall);
            updateLauncherControls();
            InvalidateRect(g.window, nullptr, FALSE);
            return true;
        }
        case kIdRc:
            ui::toggleCheckbox(lg.rc);
            lg.session->setIncludeReleaseCandidates(ui::checkboxChecked(lg.rc));
            return true;
        case kIdDirect: {
            // Turning it on asks first, with No as the default; a No leaves it off. Turning it off just does.
            const bool want = !ui::checkboxChecked(lg.direct);
            // A Steam install is asked with Steam's words; one from Frontier's store is told about the login.
            const bool frontierStore = g.haveSurvey && _wcsicmp(g.survey.game.source.c_str(), L"Frontier launcher") == 0;
            const bool epic = g.haveSurvey && _wcsicmp(g.survey.game.source.c_str(), L"Epic") == 0;
            const char* question = epic ? kDirectLaunchQuestionEpic
                                        : frontierStore ? kDirectLaunchQuestionFrontier : kDirectLaunchQuestion;
            const bool was = lg.session->directLaunch();
            lg.session->setDirectLaunch(want, [question]() {
                return MessageBoxW(g.window, fromUtf8(question).c_str(), kAppTitle,
                                   MB_YESNO | MB_ICONQUESTION | MB_DEFBUTTON2) == IDYES;
            });
            if (epic && lg.session->directLaunch() != was) {
                const bool vr = launcherSelectedMode() == "vr";
                std::string error;
                if (!lg.session->standInForEdLaunch(g.survey.game.dir, lg.session->directLaunch(), vr, &error)) {
                    // A failed turn-on can already have written the stand-in (the mode file failed after it).
                    // Turning the setting off has to take that file back, and must not touch a folder that has none.
                    if (lg.session->directLaunch()) {
                        const std::wstring live = findEdLaunch(g.survey.game.dir);
                        std::wstring marker;
                        const size_t slash = live.find_last_of(L"\\/");
                        if (!live.empty() && slash != std::wstring::npos)
                            marker = joinPath(live.substr(0, slash), kEdLaunchMarkerName);
                        lg.session->setDirectLaunch(false, nullptr);
                        if (!marker.empty() && fileExists(marker)) {
                            std::string restoreError;
                            if (!removeEdLaunchShim(g.survey.game.dir, &restoreError) && !restoreError.empty()) {
                                if (!error.empty()) error += " ";
                                error += restoreError;
                            }
                        }
                    }
                    MessageBoxW(g.window, fromUtf8(error).c_str(), kAppTitle, MB_OK | MB_ICONWARNING);
                }
            }
            invalidateLauncherCache();
            updateLauncherControls();
            return true;
        }
        case kIdPlay: {
            if (!g.haveSurvey || !IsWindowEnabled(lg.play)) return true;
            if (!requireSavedLauncherSettings()) return true;
            if (launcherCheckEdhmInterference(true) || launcherBusy()) {
                // Antivirus recovery (synchronous or elevated) ran or is still running; do not launch Elite until it finishes.
                return true;
            }
            const std::string mode = launcherSelectedMode();
            const bool vr = mode == "vr";
            if (vr && !isElevatedForPlay() && lg.vrMode && IsWindowVisible(lg.vrMode)) {
                // Seed from an existing 3..6 value in Settings.xml before treating the user as
                // unset; NotSet is reserved for a new VR user who has never chosen one yet.
                lg.session->seedVrStereoModeFromSettings(g.survey.game.dir);
                if (lg.session->vrStereoMode() == edvr::VrHeadsetMode::NotSet) {
                    MessageBoxW(g.window, tr(L"Choose your preferred VR 3D mode before launching in VR."), kAppTitle,
                                MB_OK | MB_ICONINFORMATION);
                    SetFocus(lg.vrMode);
                    SendMessageW(lg.vrMode, CB_SHOWDROPDOWN, TRUE, 0);
                    return true;
                }
            }
            std::function<bool()> confirmVr;
            if (vr && lg.vrHaveReport && sameInstallDir(lg.vrReportGameDir, g.survey.game.dir)) {
                const VrPreflightWarning warn = evaluateVrLaunchPreflight(lg.vrReport);
                if (warn != VrPreflightWarning::None) {
                    std::wstring prompt;
                    switch (warn) {
                        case VrPreflightWarning::NoRuntime:
                            prompt = tr(L"No active OpenXR runtime was found. Elite may fail to start in VR.\n\nLaunch in VR anyway?");
                            break;
                        case VrPreflightWarning::MissingRuntimeFile:
                            prompt = tr(L"Your active OpenXR runtime file is missing. Open SteamVR, Meta Horizon Link, Virtual Desktop, or Pimax Play to restore it.\n\nLaunch in VR anyway?");
                            break;
                        case VrPreflightWarning::MissingRuntimeLibrary:
                            prompt = tr(L"Your active OpenXR runtime library is missing. Open SteamVR, Meta Horizon Link, Virtual Desktop, or Pimax Play to restore it.\n\nLaunch in VR anyway?");
                            break;
                        case VrPreflightWarning::InvalidLocalConfig:
                            prompt = tr(L"edup_openxr.ini could not be read by ED-UP, so Elite will not start in VR. Repair ED-UP or fix the file.\n\nLaunch in VR anyway?");
                            break;
                        case VrPreflightWarning::None:
                        default:
                            break;
                    }
                    if (!prompt.empty()) {
                        confirmVr = [prompt]() {
                            return MessageBoxW(g.window, prompt.c_str(), kAppTitle,
                                               MB_YESNO | MB_ICONWARNING | MB_DEFBUTTON2) == IDYES;
                        };
                    }
                }
            }
            const std::wstring gameDir = g.survey.game.dir;
            const std::wstring settingsDir = mirrorDirOfGame(g.survey.game);
            const std::wstring preset = launcherSelectedPreset();
            struct LiveEditDecision {
                bool decided = false;
                SettingsModel::LiveChangesAction action = SettingsModel::LiveChangesAction::Cancel;
            };
            const auto decision = std::make_shared<LiveEditDecision>();
            const auto confirmPlay = [confirmVr, gameDir, mode, settingsDir, preset, decision]() {
                if (confirmVr && !confirmVr()) return false;
                if (gameRunState(gameDir) != GameRunState::NotRunning) return true;
                std::wstring activeName;
                if (!SettingsModel::liveChangesSinceApplied(gameDir, mode, settingsDir, &activeName)) return true;
                const std::wstring targetLabel = preset.empty() ? std::wstring(tr(L"Default")) : preset;
                const std::wstring prompt =
                    std::wstring(tr(L"In-game settings changes were detected while this preset was active:")) +
                    L" " + activeName + L"\n\n" +
                    tr(L"Yes: Save those changes to that preset and continue with:") + L" " + targetLabel + L"\n" +
                    tr(L"No: Discard the in-game changes and continue") + L"\n" +
                    tr(L"Cancel: Do not launch Elite");
                const int answer = MessageBoxW(g.window, prompt.c_str(), kAppTitle,
                                               MB_YESNOCANCEL | MB_ICONQUESTION | MB_DEFBUTTON3);
                if (answer == IDCANCEL) return false;
                decision->decided = true;
                decision->action = answer == IDYES ? SettingsModel::LiveChangesAction::KeepInPreset
                                                   : SettingsModel::LiveChangesAction::Discard;
                return true;
            };
            const auto activate = [gameDir, mode, settingsDir, preset, decision](
                                      std::string* error, std::function<void(bool)>* finish) {
                const GameRunState running = gameRunState(gameDir);
                if (running != GameRunState::NotRunning) {
                    *error = running == GameRunState::Unknown ? "Could not verify that Elite is closed."
                                                               : "Elite is already running.";
                    return false;
                }
                SettingsModel settings;
                SettingsModel::ResolveLiveChanges resolve;
                if (decision->decided) {
                    const SettingsModel::LiveChangesAction chosen = decision->action;
                    resolve = [chosen](const std::wstring&, const std::wstring&) { return chosen; };
                }
                if (settings.load(gameDir, mode, settingsDir, preset) && settings.activatePreset(finish, resolve))
                    return true;
                *error = settings.lastError();
                return false;
            };
            invalidateLauncherCache();
            lg.session->beginPlay(g.survey.game.source, gameDir, vr, isElevatedForPlay(), realRouteOps(), WatchNames(),
                                  WatchTiming(), confirmPlay, activate);
            g.mode = eliteGameMode();
            rebuildStatus();
            InvalidateRect(g.window, nullptr, FALSE);
            return true;
        }
        default:
            return false;
    }
}

// What the elevated copy needs: true when this run goes through it, which is when the folder
// needs administrator rights and this process has none.
bool launcherNeedsElevatedCopy() { return needsElevationFor(g.survey) && !isElevated(); }

// The settings restore the user agreed to is done by the elevated copy when the folder needs it.
bool launcherRestoreHere(bool agreed) {
    lg.restoreViaPlan = false;
    if (agreed && launcherNeedsElevatedCopy()) {
        lg.restoreViaPlan = true;
        return false;
    }
    return true;
}

// Per Install, Repair or Uninstall: forget what the last one agreed to, and note whether the folder
// belongs to a developer (the confirmation then says a branch build would be replaced).
void launcherBeginAction() {
    lg.restoreViaPlan = false;
    lg.developerNote.clear();
    if (g.haveSurvey && isDeveloperInstall(g.survey.game.dir))
        lg.developerNote =
            L"This folder was last changed by a branch build (install_edup.py), not by this launcher. Going on "
            L"replaces that build with this release.";
}

// Asks, then hands the confirmed install to the elevated copy and reports what it says.
void launcherApplyElevated(const AppArgs& args, const Plan& plan) {
    // The copy with administrator rights installs only a signed download (launcher_plan.h says why).
    const PayloadLoad& payload = lg.session->payload();
    if (payload.kind != PayloadKind::Manifest && args.action != AppArgs::Act::Uninstall) {
        setReport(planReport(plan) +
                  "\r\n----\r\nNothing was changed. This game folder needs administrator rights, and the copy of the launcher "
                  "that has them installs only a signed download, never a --payload folder. Start the launcher without "
                  "--payload and press Download, or run it as administrator.\r\n");
        return;
    }
    const int answer = MessageBoxW(
        g.window,
        L"This game folder can only be written to by an administrator (it is usually under Program Files).\n\n"
        L"Windows will ask for permission, and a short-lived copy of the launcher with administrator rights "
        L"makes the change. The launcher itself stays as it is.\n\nContinue?",
        kAppTitle, MB_YESNO | MB_ICONQUESTION | MB_DEFBUTTON2);
    if (answer != IDYES) return;

    PlanFile file;
    file.action = args.action == AppArgs::Act::Uninstall ? "uninstall" : args.action == AppArgs::Act::Repair ? "repair" : "install";
    file.dir = g.survey.game.dir;
    file.source = g.survey.game.source;
    file.scope = args.scope;
    file.keepSettings = args.keepSettings;
    file.removeSettings = args.removeSettings;
    file.purge = args.purge;
    file.edhm2dMigoto = args.edhm2dMigoto;
    file.restoreMirror = lg.restoreViaPlan;
    // The copy finds the manifest, the cache and the mirror under the data root the plan file sits in.
    if (payload.kind == PayloadKind::Manifest) file.manifestSha = manifestShaOf(payload.manifestPath);
    lg.restoreViaPlan = false;

    const std::string shown = planReport(plan);
    setReport(shown + "\r\n----\r\nWaiting for Windows' permission prompt...\r\n");
    lg.session->beginElevatedApply(file, runWithUac, [shown](const ElevatedResult& result) {
        if (result.declined) {
            setReport(shown + "\r\n----\r\nThe permission prompt was declined, so nothing was changed.\r\n");
        } else if (!result.error.empty() && result.outcome.lines.empty()) {
            setReport(shown + "\r\n----\r\n" + result.error + "\r\n");
        } else {
            setReport(shown + "\r\n----\r\n" + outcomeReport(result.outcome));
        }
        g.survey = surveyTarget(g.survey.game, mirrorDirOfGame(g.survey.game));
        loadLauncherSettings();
        showSurvey();
    });
}

const DllInfo* launcherEdhmDllOnDisk() {
    if (!g.haveSurvey) return nullptr;
    for (const DllInfo& d : g.survey.otherD3d11) {
        if (_wcsicmp(leafOf(d.path).c_str(), L"d3d11_edhm.dll") == 0) return &d;
    }
    return nullptr;
}

bool launcherEdhm2dMigotoActiveOnDisk() {
    return g.haveSurvey && edhm2dMigotoActive(g.survey);
}

bool launcherEdhmPresentOnDisk() {
    if (!g.haveSurvey) return false;
    const DllInfo* disk = launcherEdhmDllOnDisk();
    if (disk && disk->kind != DllKind::Absent) return true;
    if (g.survey.edhmConfigPresent) return true;
    if (_wcsicmp(g.survey.state.chainTarget.c_str(), L"d3d11_edhm.dll") == 0) return true;
    if (g.survey.d3d11.kind != DllKind::Absent && g.survey.d3d11.kind != DllKind::Edvr &&
        modNameOf(g.survey.d3d11) == L"EDHM")
        return true;
    return false;
}

void launcherApplyEdhmPlan(bool wantOn, bool isFallbackRestore, bool revertOnBlock = true);

bool launcherDismissMissingEdhm() {
    if (!lg.session || !g.haveSurvey || launcherEdhmBusy()) return false;
    const std::wstring mirrorDir = mirrorDirOfGame(g.survey.game);
    g.survey = surveyTarget(g.survey.game, mirrorDir);
    Options options;
    options.nowUtc = utcNow();
    options.settingsDir = mirrorDir;
    const Plan plan = planEdhmDismiss(g.survey, options);
    if (plan.blocked || plan.nothingToDo) {
        showSurvey();
        return false;
    }
    if (launcherNeedsElevatedCopy()) {
        const wchar_t* prompt =
            L"This game folder can only be written to by an administrator. Windows will ask for permission "
            L"to clear the saved EDHM recovery record so later updates do not put d3d11_edhm.dll back.\n\nContinue?";
        if (MessageBoxW(g.window, prompt, kAppTitle, MB_YESNO | MB_ICONQUESTION | MB_DEFBUTTON2) != IDYES) {
            showSurvey();
            return false;
        }
        PlanFile file;
        file.action = "edhm_dismiss";
        file.dir = g.survey.game.dir;
        file.source = g.survey.game.source;
        setReport("Clearing EDHM recovery state...\r\n----\r\nWaiting for Windows' permission prompt...\r\n");
        lg.session->beginElevatedApply(file, runWithUac, [](const ElevatedResult& result) {
            if (result.declined) {
                setReport("The permission prompt was declined, so the EDHM recovery record was not changed.\r\n");
            } else if (!result.error.empty() && result.outcome.lines.empty()) {
                setReport(result.error + "\r\n");
            } else {
                setReport(outcomeReport(result.outcome));
            }
            g.survey = surveyTarget(g.survey.game, mirrorDirOfGame(g.survey.game));
            showSurvey();
        });
        return true;
    }
    applyPlan(plan, PayloadProvider{});
    g.survey = surveyTarget(g.survey.game, mirrorDir);
    showSurvey();
    return false;
}

bool launcherTriggerEdhmInterferenceFallback(bool askFirst = false) {
    if (!lg.session || lg.edhmRecovering || launcherEdhmBusy()) return false;
    if (askFirst) {
        if (g.haveSurvey && _wcsicmp(lg.edhmInterferenceAskedDir.c_str(), g.survey.game.dir.c_str()) == 0) {
            return false;
        }
        if (g.haveSurvey) lg.edhmInterferenceAskedDir = g.survey.game.dir;
        const int answer = MessageBoxW(
            g.window,
            L"d3d11_edhm.dll is missing from your game folder.\n\n"
            L"If antivirus removed the tailored 2DMigoto DLL, choose Yes to restore your backed-up "
            L"standard d3d11_edhm.dll and d3dx.ini settings.\n\n"
            L"If you uninstalled EDHM yourself, choose No to turn the option off without putting "
            L"d3d11_edhm.dll back.\n\n"
            L"Restore your backed-up EDHM files?",
            kAppTitle, MB_YESNO | MB_ICONWARNING | MB_DEFBUTTON2);
        if (answer != IDYES) {
            lg.session->setEdhm2dMigoto(false, nullptr);
            lg.session->setEdhmWarning(std::string());
            return launcherDismissMissingEdhm();
        }
    }
    lg.edhmRecovering = true;
    lg.session->setEdhm2dMigoto(false, nullptr);
    lg.session->setEdhmWarning(kEdhmInterferenceWarning);
    launcherApplyEdhmPlan(false, true);
    return true;
}

void launcherVerifyEdhmAfterEnable() {
    if (!g.haveSurvey || !lg.session) return;
    g.survey = surveyTarget(g.survey.game, mirrorDirOfGame(g.survey.game));
    const FileRecord* rec = g.survey.state.file("edhm_2dmigoto");
    if (!rec || rec->existing != existingName(ExistingMode::OptIn)) return;
    if (!edhm2dMigotoDllActive(g.survey)) launcherTriggerEdhmInterferenceFallback(false);
}

bool launcherCheckEdhmInterference(bool refreshDisk) {
    if (!lg.session || !lg.session->edhm2dMigoto() || !g.haveSurvey || g.survey.gameRunningHere ||
        launcherEdhmBusy() || lg.edhmRecovering)
        return false;
    const FileRecord* rec = g.survey.state.file("edhm_2dmigoto");
    if (!rec || rec->existing != existingName(ExistingMode::OptIn)) return false;
    if (refreshDisk) {
        const DllInfo fresh = probeDll(joinPath(g.survey.game.dir, L"d3d11_edhm.dll"));
        if (fresh.kind == DllKind::Absent) {
            return launcherTriggerEdhmInterferenceFallback(true);
        }
        return false;
    }
    const DllInfo* disk = launcherEdhmDllOnDisk();
    if (!disk || disk->kind == DllKind::Absent) {
        return launcherTriggerEdhmInterferenceFallback(true);
    }
    return false;
}

void launcherApplyEdhmPlan(bool wantOn, bool isFallbackRestore, bool revertOnBlock) {
    if (!lg.session || !g.haveSurvey || launcherEdhmBusy()) {
        lg.edhmRecovering = false;
        launcherUpdateSettingsToggle();
        return;
    }
    const std::wstring mirrorDir = mirrorDirOfGame(g.survey.game);
    g.survey = surveyTarget(g.survey.game, mirrorDir);

    if (wantOn) {
        // Only apply EDHM 2DMigoto immediately when ED-UP is already installed in this folder;
        // otherwise keep the saved preference as "Pending install" until normal Install runs.
        if (!launcherFolderHasEdup()) {
            lg.edhmRecovering = false;
            launcherUpdateSettingsToggle();
            return;
        }
        if (!launcherPayloadReady()) {
            lg.edhmRecovering = false;
            launcherUpdateSettingsToggle();
            return;
        }
        const PayloadFileEntry* entry = payloadInfo().find("edhm_2dmigoto");
        if (!entry) {
            lg.edhmRecovering = false;
            launcherUpdateSettingsToggle();
            return;
        }
        // Check that antivirus has not removed the cached payload file before placement.
        if (lg.session->payload().kind == PayloadKind::Manifest) {
            const PayloadCache cache(launcherRootsFor(g.args).cacheDir());
            const std::wstring cached = cache.pathFor(entry->sha);
            if (!fileExists(cached) || _stricmp(sha256File(cached).c_str(), entry->sha.c_str()) != 0) {
                launcherTriggerEdhmInterferenceFallback();
                return;
            }
        }
    }

    Options options;
    options.edhm2dMigoto = wantOn;
    options.backupStamp = timestampName();
    options.nowUtc = utcNow();
    options.settingsDir = mirrorDir;
    const Plan plan = wantOn ? planEdhmToggle(g.survey, options, payloadInfo())
                             : planEdhmRestore(g.survey, options);
    if (plan.blocked) {
        lg.edhmRecovering = false;
        if (wantOn && revertOnBlock) lg.session->setEdhm2dMigoto(false, nullptr);
        setReport(planReport(plan) + "\r\n----\r\n" + planSummary(plan) + "\r\n");
        if (!isFallbackRestore && !plan.problems.empty()) {
            std::wstring text;
            for (const std::string& p : plan.problems) text += fromUtf8(p) + L"\n\n";
            MessageBoxW(g.window, text.c_str(), kAppTitle, MB_OK | MB_ICONWARNING);
        }
        showSurvey();
        return;
    }
    if (plan.nothingToDo) {
        lg.edhmRecovering = false;
        showSurvey();
        return;
    }

    if (launcherNeedsElevatedCopy()) {
        const PayloadLoad& payload = lg.session->payload();
        if (wantOn && payload.kind != PayloadKind::Manifest) {
            lg.edhmRecovering = false;
            if (revertOnBlock) lg.session->setEdhm2dMigoto(false, nullptr);
            if (!isFallbackRestore) {
                MessageBoxW(g.window,
                            L"This game folder needs administrator rights, and the elevated helper installs only from a signed release download.",
                            kAppTitle, MB_OK | MB_ICONWARNING);
            }
            showSurvey();
            return;
        }
        const wchar_t* prompt =
            isFallbackRestore
                ? L"d3d11_edhm.dll went missing (possibly removed by antivirus). Windows will ask for administrator permission to restore your backed-up standard d3d11_edhm.dll and d3dx.ini settings.\n\nContinue?"
                : L"This game folder can only be written to by an administrator (it is usually under Program Files).\n\nWindows will ask for permission, and a short-lived copy of the launcher with administrator rights will update your EDHM compatibility files.\n\nContinue?";
        if (MessageBoxW(g.window, prompt, kAppTitle, MB_YESNO | MB_ICONQUESTION | MB_DEFBUTTON2) != IDYES) {
            lg.edhmRecovering = false;
            if (wantOn && revertOnBlock) lg.session->setEdhm2dMigoto(false, nullptr);
            showSurvey();
            return;
        }
        PlanFile file;
        file.action = wantOn ? "edhm_apply" : "edhm_restore";
        file.dir = g.survey.game.dir;
        file.source = g.survey.game.source;
        file.edhm2dMigoto = wantOn;
        if (wantOn) file.manifestSha = manifestShaOf(payload.manifestPath);
        const std::string shown = planReport(plan);
        setReport(shown + "\r\n----\r\nWaiting for Windows' permission prompt...\r\n");
        lg.session->beginElevatedApply(file, runWithUac, [shown, wantOn, revertOnBlock](const ElevatedResult& result) {
            lg.edhmRecovering = false;
            if (result.declined) {
                setReport(shown + "\r\n----\r\nThe permission prompt was declined, so nothing was changed.\r\n");
                if (wantOn && revertOnBlock && lg.session) lg.session->setEdhm2dMigoto(false, nullptr);
            } else if (!result.error.empty() && result.outcome.lines.empty()) {
                setReport(shown + "\r\n----\r\n" + result.error + "\r\n");
                if (wantOn && revertOnBlock && lg.session) lg.session->setEdhm2dMigoto(false, nullptr);
            } else {
                setReport(shown + "\r\n----\r\n" + outcomeReport(result.outcome));
                const bool applied = result.outcome.status == ApplyOutcome::Status::Done ||
                                     result.outcome.status == ApplyOutcome::Status::NothingToDo;
                if (!applied && wantOn && revertOnBlock && lg.session) {
                    lg.session->setEdhm2dMigoto(false, nullptr);
                } else if (applied && wantOn) {
                    launcherVerifyEdhmAfterEnable();
                }
            }
            g.survey = surveyTarget(g.survey.game, mirrorDirOfGame(g.survey.game));
            loadLauncherSettings();
            showSurvey();
        });
        return;
    }

    const ApplyResult result = applyPlan(plan, wantOn ? PayloadProvider{payloadItem} : PayloadProvider{});
    lg.edhmRecovering = false;
    if (!result.ok) {
        setReport(planReport(plan) + "\r\n----\r\n" + result.error + "\r\n");
        if (wantOn) {
            lg.session->setEdhm2dMigoto(false, nullptr);
            lg.session->setEdhmWarning(kEdhmInterferenceWarning);
        }
        g.survey = surveyTarget(g.survey.game, mirrorDir);
        showSurvey();
        return;
    }
    setReport(planReport(plan) + "\r\n----\r\nDone.\r\n");
    if (!plan.problems.empty() && !isFallbackRestore) {
        std::wstring text;
        for (const std::string& p : plan.problems) text += fromUtf8(p) + L"\n\n";
        MessageBoxW(g.window, text.c_str(), kAppTitle, MB_OK | MB_ICONWARNING);
    }
    if (wantOn) {
        launcherVerifyEdhmAfterEnable();
    }
    g.survey = surveyTarget(g.survey.game, mirrorDir);
    loadLauncherSettings();
    showSurvey();
}

void launcherSetEdhmLoggingFlag(std::string key, bool wantHide) {
    if (!lg.session || !g.haveSurvey || launcherEdhmBusy()) {
        launcherUpdateSettingsToggle();
        return;
    }
    const std::wstring mirrorDir = mirrorDirOfGame(g.survey.game);
    g.survey = surveyTarget(g.survey.game, mirrorDir);
    Options options;
    options.nowUtc = utcNow();
    options.settingsDir = mirrorDir;
    const Plan plan = planEdhmLogging(g.survey, options, key, wantHide);
    if (plan.blocked) {
        if (!plan.problems.empty()) {
            std::wstring text;
            for (const std::string& p : plan.problems) text += fromUtf8(p) + L"\n\n";
            MessageBoxW(g.window, text.c_str(), kAppTitle, MB_OK | MB_ICONWARNING);
        }
        launcherUpdateSettingsToggle();
        return;
    }
    if (plan.nothingToDo) {
        launcherUpdateSettingsToggle();
        return;
    }

    if (launcherNeedsElevatedCopy()) {
        const wchar_t* prompt =
            L"This game folder can only be written to by an administrator (it is usually under Program Files).\n\n"
            L"Windows will ask for permission, and a short-lived copy of the launcher with administrator rights will update d3dx.ini.\n\n"
            L"Continue?";
        if (MessageBoxW(g.window, prompt, kAppTitle, MB_YESNO | MB_ICONQUESTION | MB_DEFBUTTON2) != IDYES) {
            launcherUpdateSettingsToggle();
            return;
        }
        PlanFile file;
        file.action = "edhm_logging";
        file.dir = g.survey.game.dir;
        file.source = g.survey.game.source;
        file.d3dxLoggingKey = key;
        file.d3dxHideFlag = wantHide;
        setReport("Updating d3dx.ini...\r\n----\r\nWaiting for Windows' permission prompt...\r\n");
        lg.session->beginElevatedApply(file, runWithUac, [](const ElevatedResult& result) {
            if (result.declined) {
                setReport("The permission prompt was declined, so d3dx.ini was not changed.\r\n");
            } else if (!result.error.empty() && result.outcome.lines.empty()) {
                setReport(result.error + "\r\n");
            } else {
                setReport(outcomeReport(result.outcome));
            }
            g.survey = surveyTarget(g.survey.game, mirrorDirOfGame(g.survey.game));
            showSurvey();
        });
        return;
    }

    const ApplyResult result = applyPlan(plan, PayloadProvider{});
    if (!result.ok) {
        std::wstring msg = L"Could not update d3dx.ini.";
        if (!result.error.empty()) msg += L"\n\n" + fromUtf8(result.error);
        MessageBoxW(g.window, msg.c_str(), kAppTitle, MB_OK | MB_ICONWARNING);
    }
    g.survey = surveyTarget(g.survey.game, mirrorDir);
    launcherUpdateSettingsToggle();
}

void launcherUpdateSettingsToggle() {
    if (!g.settingsList) return;
    if (!lg.session) {
        settingsListSetLauncherToggles(g.settingsList, {});
        return;
    }
    std::vector<LauncherToggleRow> rows;
    const std::wstring edhmGroup = tr(L"EDHM compatibility");
    const bool busy = launcherEdhmBusy();

    LauncherToggleRow migotoRow;
    migotoRow.visible = true;
    migotoRow.control = LauncherControlKind::Toggle;
    migotoRow.enabled = true;
    migotoRow.group = edhmGroup;
    migotoRow.label = tr(L"(Experimental) Use tailored 2DMigoto dll for EDHM compatibility improvements.");
    migotoRow.description =
        tr(L"Backs up your standard d3d11_edhm.dll and d3dx.ini settings, installs the signed 2DMigoto build, and applies ED-UP compatibility settings. Turning off restores them.");
    migotoRow.searchTerms = L"edhm 2dmigoto 3dmigoto d3d11_edhm d3dx.ini experimental hud compatibility allow_platform_update upscaling";
    migotoRow.on = lg.session->edhm2dMigoto();
    migotoRow.busy = busy;
    migotoRow.warning = trLine(lg.session->edhmWarning());

    const bool dll2dOnDisk = g.haveSurvey && edhm2dMigotoDllActive(g.survey);
    const bool active2d = launcherEdhm2dMigotoActiveOnDisk();
    const bool edhmPresent = launcherEdhmPresentOnDisk();
    const DllInfo* diskDll = launcherEdhmDllOnDisk();
    const bool hasEdhmDll = diskDll && diskDll->kind != DllKind::Absent;
    const bool hasPendingDllRestore = dll2dOnDisk || (hasEdhmDll && g.survey.state.file("edhm_2dmigoto") != nullptr);
    const bool hasPendingIniRestore = g.survey.state.edhmD3dxBackup.anySaved();
    const bool hasPendingRestore = g.haveSurvey && (hasPendingDllRestore || hasPendingIniRestore);
    const bool externalEdhmKept =
        hasEdhmDll && !dll2dOnDisk && !g.survey.state.edhmExternalSha.empty();
    const bool payloadReady = launcherPayloadReady();
    const bool hasPayloadAsset = payloadReady && payloadInfo().find("edhm_2dmigoto") != nullptr;
    const bool hasOptInAsset =
        lg.session->payload().kind == PayloadKind::Manifest && lg.session->payload().hasOptInEdhmAsset;

    if (!g.haveSurvey) {
        migotoRow.statusText = tr(L"No install selected");
        migotoRow.statusTone = LauncherRowTone::Muted;
    } else if (migotoRow.busy) {
        migotoRow.statusText = tr(L"Applying...");
        migotoRow.statusTone = LauncherRowTone::Accent;
    } else if (active2d && migotoRow.on) {
        migotoRow.statusText = tr(L"2DMigoto active");
        migotoRow.statusTone = LauncherRowTone::Good;
    } else if (dll2dOnDisk && migotoRow.on) {
        if (g.survey.d3dxIniPresent && g.survey.d3dxIniUnreadable) {
            migotoRow.statusText = tr(L"d3dx.ini unreadable");
        } else if (g.survey.d3dxIniPresent && g.survey.d3dxIniUtf16) {
            migotoRow.statusText = tr(L"d3dx.ini unsupported encoding");
        } else {
            migotoRow.statusText = tr(L"Incompatible d3dx.ini");
        }
        migotoRow.statusTone = LauncherRowTone::Warn;
        if (hasPayloadAsset && launcherFolderHasEdup()) migotoRow.actionLink = tr(L"Apply now");
    } else if (hasPendingRestore && !migotoRow.on) {
        migotoRow.statusText = hasPendingDllRestore ? tr(L"2DMigoto still on disk") : tr(L"d3dx.ini restore pending");
        migotoRow.statusTone = LauncherRowTone::Warn;
        migotoRow.actionLink = tr(L"Restore standard");
    } else if (migotoRow.on && externalEdhmKept) {
        migotoRow.statusText = tr(L"EDHM updated externally");
        migotoRow.statusTone = LauncherRowTone::Muted;
        if (hasPayloadAsset && launcherFolderHasEdup()) migotoRow.actionLink = tr(L"Apply now");
    } else if (migotoRow.on && !payloadReady) {
        migotoRow.statusText = tr(L"Download a release first");
        migotoRow.statusTone = LauncherRowTone::Warn;
    } else if (migotoRow.on && !hasPayloadAsset && hasOptInAsset) {
        if (lg.session->checkState() == CheckState::Checking) {
            migotoRow.statusText = tr(L"Checking...");
            migotoRow.statusTone = LauncherRowTone::Accent;
        } else {
            migotoRow.statusText = tr(L"Download required");
            migotoRow.statusTone = LauncherRowTone::Warn;
            if (lg.session->checkState() == CheckState::Available) {
                migotoRow.actionLink = tr(L"Download now");
            } else if (lg.session->checkState() != CheckState::Refused &&
                       (lg.session->edhmOptInDownloadFailed() ||
                        lg.session->checkState() == CheckState::UpToDate ||
                        lg.session->checkState() == CheckState::Skipped)) {
                migotoRow.actionLink = tr(L"Retry download");
            }
        }
    } else if (migotoRow.on && !hasPayloadAsset) {
        migotoRow.statusText = tr(L"Not in this release");
        migotoRow.statusTone = LauncherRowTone::Warn;
    } else if (migotoRow.on && !edhmPresent) {
        migotoRow.statusText = tr(L"EDHM not detected");
        migotoRow.statusTone = LauncherRowTone::Muted;
    } else if (migotoRow.on) {
        migotoRow.statusText = tr(L"Pending install");
        migotoRow.statusTone = LauncherRowTone::Accent;
        if (launcherFolderHasEdup()) migotoRow.actionLink = tr(L"Apply now");
    } else if (hasEdhmDll) {
        migotoRow.statusText = tr(L"Standard EDHM");
        migotoRow.statusTone = LauncherRowTone::Muted;
    } else {
        migotoRow.statusText = tr(L"Off");
        migotoRow.statusTone = LauncherRowTone::Muted;
    }

    migotoRow.onToggle = [](bool want) {
        if (!lg.session || launcherEdhmBusy() || !requireSavedLauncherSettings()) return;
        if (want) {
            const bool accepted = lg.session->setEdhm2dMigoto(true, []() {
                return MessageBoxW(g.window, fromUtf8(kEdhm2dMigotoQuestion).c_str(), kAppTitle,
                                   MB_YESNO | MB_ICONQUESTION | MB_DEFBUTTON2) == IDYES;
            });
            if (!accepted) {
                launcherUpdateSettingsToggle();
                return;
            }
            lg.edhmInterferenceAskedDir.clear();
            launcherApplyEdhmPlan(true, false);
        } else {
            lg.session->setEdhmWarning(std::string());
            lg.session->setEdhm2dMigoto(false, nullptr);
            launcherApplyEdhmPlan(false, false);
        }
    };
    migotoRow.onAction = []() {
        if (!lg.session || launcherEdhmBusy() || !requireSavedLauncherSettings()) return;
        if (lg.session->edhm2dMigoto() && launcherPayloadReady() &&
            lg.session->payload().kind == PayloadKind::Manifest &&
            payloadInfo().find("edhm_2dmigoto") == nullptr &&
            lg.session->payload().hasOptInEdhmAsset) {
            if (lg.session->checkState() == CheckState::Available) {
                lg.session->beginUpdate();
            } else if (lg.session->checkState() != CheckState::Refused) {
                lg.session->retryEdhmOptInDownload();
            }
            return;
        }
        launcherApplyEdhmPlan(lg.session->edhm2dMigoto(), false, false);
    };
    rows.push_back(std::move(migotoRow));

    const bool managed2d = active2d && migotoRow.on;
    const bool d3dxReadable = g.haveSurvey && g.survey.d3dxIniPresent && !g.survey.d3dxIniUnreadable && !g.survey.d3dxIniUtf16;
    const bool d3dxUsable = managed2d && d3dxReadable && !g.survey.d3dxIniReadOnly && !g.survey.gameRunningHere;
    auto buildLoggingRow = [&](std::wstring labelText, std::wstring descText, const wchar_t* search,
                               const char* keyName, bool hiddenNow) {
        LauncherToggleRow r;
        r.visible = true;
        r.control = LauncherControlKind::Checkbox;
        r.enabled = d3dxUsable;
        r.group = edhmGroup;
        r.label = std::move(labelText);
        r.description = std::move(descText);
        r.searchTerms = search;
        r.on = d3dxReadable && hiddenNow;
        r.busy = busy;
        if (!g.haveSurvey) {
            r.statusText = tr(L"No install selected");
            r.statusTone = LauncherRowTone::Muted;
        } else if (!managed2d) {
            r.statusText = tr(L"Requires 2DMigoto");
            r.statusTone = LauncherRowTone::Muted;
        } else if (!g.survey.d3dxIniPresent) {
            r.statusText = tr(L"d3dx.ini not found");
            r.statusTone = LauncherRowTone::Muted;
        } else if (g.survey.d3dxIniUnreadable) {
            r.statusText = tr(L"d3dx.ini unreadable");
            r.statusTone = LauncherRowTone::Warn;
        } else if (g.survey.d3dxIniUtf16) {
            r.statusText = tr(L"d3dx.ini unsupported encoding");
            r.statusTone = LauncherRowTone::Warn;
        } else if (g.survey.d3dxIniReadOnly) {
            r.statusText = tr(L"d3dx.ini read-only");
            r.statusTone = LauncherRowTone::Warn;
        } else if (g.survey.gameRunningHere) {
            r.statusText = tr(L"Close Elite first");
            r.statusTone = LauncherRowTone::Warn;
        } else if (busy) {
            r.statusText = tr(L"Applying...");
            r.statusTone = LauncherRowTone::Accent;
        } else if (r.on) {
            r.statusText = tr(L"Hidden");
            r.statusTone = LauncherRowTone::Good;
        } else {
            r.statusText = tr(L"Shown");
            r.statusTone = LauncherRowTone::Muted;
        }
        const std::string keyCopy(keyName);
        r.onToggle = [keyCopy](bool wantHide) { launcherSetEdhmLoggingFlag(keyCopy, wantHide); };
        return r;
    };

    rows.push_back(buildLoggingRow(
        tr(L"Hide Refresh/Reload messages from EDHM"),
        tr(L"Sets [Logging] show_reload_message = 0 in d3dx.ini while 2DMigoto is active; unchecking or turning 2DMigoto off restores your original setting."),
        L"edhm d3dx.ini logging show_reload_message refresh reload messages banners hide",
        "show_reload_message",
        d3dxReadable && readEdhmHideReloadMessages(g.survey.d3dxIniText)));

    rows.push_back(buildLoggingRow(
        tr(L"Hide Warnings from EDHM"),
        tr(L"Sets [Logging] show_warnings = 0 in d3dx.ini while 2DMigoto is active; unchecking or turning 2DMigoto off restores your original setting."),
        L"edhm d3dx.ini logging show_warnings warnings banners hide",
        "show_warnings",
        d3dxReadable && readEdhmHideWarnings(g.survey.d3dxIniText)));

    settingsListSetLauncherToggles(g.settingsList, std::move(rows));
}
