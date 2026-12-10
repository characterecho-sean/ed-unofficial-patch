#include "launcher_session.h"

#include <windows.h>

#include <cctype>
#include <chrono>
#include <condition_variable>
#include <mutex>

#include "frontier_login.h"
#include "game_language.h"
#include "launch_route.h"
#include "launcher_state.h"
#include "probe.h"
#include "update_util.h"
#include "../common/iniedit.h"

namespace edvr::installer {
namespace {

// The updater's messages are lower-case fragments with no full stop; the window shows sentences.
std::string sentence(std::string text) {
    if (text.empty()) return text;
    text[0] = static_cast<char>(std::toupper(static_cast<unsigned char>(text[0])));
    if (text.back() != '.') text += '.';
    return text;
}

std::wstring launcherIniPath(const LauncherRoots& roots) { return joinPath(roots.launcherDir(), L"launcher.ini"); }

std::wstring pendingManagedUpdatePath(const LauncherRoots& roots) {
    return joinPath(roots.launcherDir(), L"pending-linux-update");
}

constexpr size_t kManagedUpdateRequestSize = 3 * 64 + 2;

std::wstring frontierLoginPath(const LauncherRoots& roots) { return joinPath(roots.launcherDir(), kFrontierLoginFile); }

// The installs the launcher can sign in for itself: Steam's, and the one from Frontier's own store.
bool goesDirect(const std::wstring& source) {
    return _wcsicmp(source.c_str(), L"Steam") == 0 || _wcsicmp(source.c_str(), L"Frontier launcher") == 0;
}

// "name 42%" or just the name when the size is not known.
std::string progressText(const std::string& name, unsigned long long received, unsigned long long total) {
    if (total == 0) return "Downloading " + name + "...";
    const unsigned long long percent = received >= total ? 100 : received * 100 / total;
    return "Downloading " + name + "  " + std::to_string(percent) + "%";
}

}  // namespace

std::unique_ptr<HttpClient> LauncherSession::makeHttp() const {
    if (env_.makeHttp) return env_.makeHttp();
    return std::unique_ptr<HttpClient>(new WinHttpClient(false, EDUP_LAUNCHER_VERSION));
}

UpdaterSettings LauncherSession::updaterSettings() const {
    UpdaterSettings s;
    s.launcherDir = env_.roots.launcherDir();
    s.cacheDir = env_.roots.cacheDir();
    s.channel = channel_;
    s.keys = env_.keys;
    s.managedLinuxLauncher = env_.managedLinuxLauncher && env_.roots.canonical;
    if (!env_.apiBase.empty()) s.apiBase = env_.apiBase;
    return s;
}

void LauncherSession::start() {
    LauncherState state;
    if (state.load(launcherIniPath(env_.roots), nullptr)) {
        channel_ = state.channel();
        language_ = state.language();
        theme_ = state.theme();
    }
    if (!env_.channelOverride.empty()) channel_ = env_.channelOverride;

    // The payload first: it is what makes Install available. The window is already up.
    payloadState_ = PayloadState::Loading;
    const unsigned long long gen = ++payloadGen_;
    const LauncherRoots roots = env_.roots;
    const std::wstring payloadDir = env_.payloadDir;
    const char* const* keys = env_.keys;
    spawn([this, roots, payloadDir, keys, gen]() {
        const PayloadLoad load = loadLauncherPayload(roots, payloadDir, keys);
        post([this, load, gen]() { payloadLoaded(load, gen); });
    });
    beginCheck();
}

void LauncherSession::shutdown() {
    cancel_ = true;
    for (std::thread& t : workers_) {
        if (t.joinable()) t.join();
    }
    workers_.clear();
}

void LauncherSession::payloadLoaded(const PayloadLoad& load, unsigned long long gen, bool notify) {
    if (gen < payloadGen_) return;
    payload_ = load;
    payloadState_ = load.ok ? PayloadState::Ready : PayloadState::None;
    const bool hasEdhmAsset = load.ok && payloadInfo().find("edhm_2dmigoto") != nullptr;
    if (load.ok && load.kind == PayloadKind::Manifest && edhm2dMigoto_ &&
        load.hasOptInEdhmAsset && !hasEdhmAsset) {
        LauncherState state;
        if (state.load(launcherIniPath(env_.roots), nullptr) &&
            !state.currentManifest().empty() &&
            state.edhmOptInFailedManifest() == state.currentManifest()) {
            edhmOptInDownloadFailed_ = true;
            if (edhmWarning_.empty()) edhmWarning_ = kEdhmInterferenceWarning;
        } else {
            edhmOptInDownloadFailed_ = false;
        }
    } else {
        edhmOptInDownloadFailed_ = false;
        // Only clear an opt-in download warning when opt-in is ON and the manifest asset is now present;
        // never clear an antivirus DLL-removal fallback warning set after opting out.
        if (edhm2dMigoto_ && load.kind == PayloadKind::Manifest && hasEdhmAsset &&
            edhmWarning_ == kEdhmInterferenceWarning) {
            edhmWarning_.clear();
        }
    }
    if (notify) {
        changed();
        resumeManagedUpdate();
    }
}

void LauncherSession::beginCheck() {
    checkState_ = CheckState::Checking;
    updateLine_ = "Checking for updates...";
    changed();
    UpdaterSettings settings = updaterSettings();
    const std::wstring self = env_.selfExe;
    spawn([this, settings, self]() mutable {
        std::unique_ptr<HttpClient> http = makeHttp();
        if (!self.empty()) settings.launcherSha256 = sha256File(self);
        Updater updater(*http, settings);
        const UpdateCheck result = updater.check();
        post([this, result, launcherSha = settings.launcherSha256, channel = settings.channel]() {
            checkDone(result, launcherSha, channel);
        });
    });
}

void LauncherSession::checkDone(const UpdateCheck& result, const std::string& launcherSha, const std::string& channel) {
    if (updating_) return;  // an update is under way against the check that offered it
    if (channel != channel_) {
        beginCheck();
        return;
    }
    launcherSha_ = launcherSha;
    checkChannel_ = channel;
    check_ = result;
    switch (result.outcome) {
        case UpdateOutcome::Available:
            checkState_ = CheckState::Available;
            updateLine_ = "ED-UP " + result.manifest.version + " is available.";
            break;
        case UpdateOutcome::UpToDate:
            // Not always "up to date": a release with no signed update, with nothing downloaded yet, lands here too.
            checkState_ = CheckState::UpToDate;
            updateLine_ = sentence(result.message);
            break;
        case UpdateOutcome::Refused:
            checkState_ = CheckState::Refused;
            updateLine_ = sentence(result.message);
            break;
        default:
            checkState_ = CheckState::Skipped;
            updateLine_ = sentence(result.message);
            break;
    }
    changed();
    if (recheckNeeded_ && !updating_) {
        recheckNeeded_ = false;
        if (checkState_ != CheckState::Available) {
            beginCheck();
            return;
        }
    }
    if (autoUpdateAfterCheck_) {
        autoUpdateAfterCheck_ = false;
        if (checkState_ == CheckState::Available && edhm2dMigoto_) {
            beginUpdate();
            return;
        }
    }
    // Started by a self-update: the user already pressed Download, so carry on.
    if (env_.managedLinuxLauncher) {
        resumeManagedUpdate();
    } else if (env_.updatedFlag && !autoResumed_ && checkState_ == CheckState::Available) {
        autoResumed_ = true;
        beginUpdate();
    }
}

std::string LauncherSession::managedUpdateScope() const {
    if (!env_.managedLinuxLauncher || !env_.selectedGameDir) return {};
    const std::wstring game = env_.selectedGameDir();
    if (game.empty()) return {};
    const std::string scope = channel_ + "\n" + narrowUtf8(game);
    return sha256Bytes(scope.data(), scope.size());
}

std::string LauncherSession::pendingManagedManifest() const {
    const std::string scope = managedUpdateScope();
    if (scope.empty() || launcherSha_.empty()) return {};
    // The file lives in the selected prefix. Its two hashes bind the update to
    // the executable that actually started and the channel/game the user chose.
    const std::string suffix = "\n" + launcherSha_ + "\n" + scope;
    std::string request;
    if (!readFileBytes(pendingManagedUpdatePath(env_.roots), &request, kManagedUpdateRequestSize, nullptr) ||
        request.size() != 64 + suffix.size() || request.compare(64, suffix.size(), suffix) != 0 ||
        request.find_first_not_of("0123456789abcdef") != 64) return {};
    return request.substr(0, 64);
}

void LauncherSession::resumeManagedUpdate() {
    if (updating_ || applying_ || managedConfirmation_ || payloadState_ == PayloadState::Loading) return;
    const std::string pending = pendingManagedManifest();
    if (pending.empty()) return;
    const std::wstring cached = joinPath(joinPath(env_.roots.launcherDir(), L"manifests"), widenUtf8(pending) + L".json");
    const bool optInMissing =
        edhm2dMigoto_ && payload_.hasOptInEdhmAsset && payloadInfo().find("edhm_2dmigoto") == nullptr;
    if (payload_.ok && payload_.kind == PayloadKind::Manifest && samePath(payload_.manifestPath, cached) && !optInMissing) {
        // The payload may have been cached before the restart. Use the normal
        // plan and confirmation even when the release check is offline.
        confirmSwitchedPayload(pending);
    } else if (checkState_ == CheckState::Available && checkChannel_ == channel_) {
        if (check_.manifestSha256 == pending && !check_.launcherNeedsUpdate) {
            beginUpdate();
        } else {
            const std::string line = "Earlier update expired. Press Download for ED-UP " + check_.manifest.version + ".";
            if (updateLine_ != line) {
                updateLine_ = line;
                changed();
            }
        }
    }
}

void LauncherSession::confirmSwitchedPayload(const std::string& pending) {
    if (!env_.payloadSwitched) return;
    managedConfirmation_ = !pending.empty();
    const bool handled = env_.payloadSwitched();
    managedConfirmation_ = false;
    if (handled) finishManagedUpdate(pending);
}

void LauncherSession::finishManagedUpdate(const std::string& pending) {
    if (!pending.empty() && !cancel_ && pendingManagedManifest() == pending) {
        DeleteFileW(pendingManagedUpdatePath(env_.roots).c_str());
    }
}

void LauncherSession::selectedGameChanged() { resumeManagedUpdate(); }

void LauncherSession::setIncludeReleaseCandidates(bool include) {
    channel_ = include ? "rc" : "stable";
    LauncherState state;
    std::string error;
    if (state.load(launcherIniPath(env_.roots), &error)) {
        state.setChannel(channel_);
        createDirectories(env_.roots.launcherDir());
        state.save(&error);
    }
    if (updating_ || checkState_ == CheckState::Checking) return;
    beginCheck();
}

void LauncherSession::updateFailed(const std::string& why) {
    updating_ = false;
    if (checkChannel_ != channel_) {
        beginCheck();
        return;
    }
    updateLine_ = sentence(why);
    changed();
}

void LauncherSession::beginUpdate() {
    if (checkState_ != CheckState::Available || updating_ || applying_ || managedConfirmation_) return;
    if (env_.canBeginUpdate && !env_.canBeginUpdate()) return;
    const UpdateCheck check = check_;
    // The check compares the running executable's digest to the signed release.
    const bool selfUpdate = check.launcherNeedsUpdate && env_.roots.canonical &&
                            (env_.managedLinuxLauncher || !env_.updatedFlag);
    updating_ = true;
    updateLine_ = selfUpdate ? "Updating the launcher..." : "Starting the update...";
    changed();

    const UpdaterSettings settings = updaterSettings();
    const LauncherRoots roots = env_.roots;
    const std::wstring self = env_.selfExe;
    const std::string updateScope = managedUpdateScope();
    const std::string pending = pendingManagedManifest();
    const bool managedResume = !pending.empty() && check.manifestSha256 == pending && !selfUpdate;
    spawn([this, check, settings, roots, selfUpdate, self, updateScope, pending, managedResume]() mutable {
        std::unique_ptr<HttpClient> http = makeHttp();
        std::string error;
        // Progress is posted when the whole percent changes, not on every chunk.
        auto lastShown = std::make_shared<std::string>();
        DownloadProgress progress = [this, lastShown](const std::string& name, unsigned long long received,
                                                      unsigned long long total) {
            const std::string text = progressText(name, received, total);
            if (text == *lastShown) return;
            *lastShown = text;
            post([this, text]() {
                if (!updating_) return;
                updateLine_ = text;
                changed();
            });
        };
        if (selfUpdate) {
            if (self.empty() || !downloadLauncher(*http, check, self, &cancel_, progress, &error)) {
                post([this, error]() { updateFailed("could not update the launcher: " + error); });
                return;
            }
            post([this, updateScope]() {
                if (cancel_) return;
                if (checkChannel_ != channel_ || updateScope != managedUpdateScope()) {
                    DeleteFileW(newLauncherPath(env_.selfExe).c_str());
                    updating_ = false;
                    beginCheck();
                    return;
                }
                if (env_.managedLinuxLauncher) finishManagedSelfUpdate(updateScope);
                else finishSelfUpdate();
            });
            return;
        }
        Updater updater(*http, settings);
        std::set<std::string> verified;
        std::string optInWarning;
        if (!updater.downloadUpdate(check, &cancel_, progress, &error, &verified, &optInWarning)) {
            post([this, error]() { updateFailed("the update did not finish: " + error); });
            return;
        }
        // Adopt on the window's thread, where a channel change cannot cross the
        // decision to publish both the stored and the in-memory payload.
        post([this, check, settings, roots, verified = std::move(verified), optInWarning,
              updateScope, pending, managedResume]() {
            if (cancel_) return;
            updating_ = false;
            if (settings.channel != channel_) {
                beginCheck();
                return;
            }
            OfflineClient offline;
            Updater adopter(offline, settings);
            std::string error;
            if (!adopter.commitManifest(check, &error, &verified)) {
                updateFailed("the update did not finish: " + error);
                return;
            }
            // The window installs from the adopted manifest after an update.
            const std::wstring prevManifestPath = payload_.manifestPath;
            const PayloadLoad load = loadLauncherPayload(roots, std::wstring(), settings.keys);
            // Only an adopted update supersedes the pending startup load.
            payloadLoaded(load, ++payloadGen_, false);
            if (!load.ok) {
                updateLine_ = sentence("the update was downloaded but could not be switched to: " + load.note);
                changed();
                return;
            }
            const bool optInMissing =
                edhm2dMigoto_ && load.hasOptInEdhmAsset && payloadInfo().find("edhm_2dmigoto") == nullptr;
            if (!optInWarning.empty()) {
                edhmWarning_ = optInWarning;
            } else if (optInMissing) {
                edhmWarning_ = kEdhmInterferenceWarning;
            } else if (payloadInfo().find("edhm_2dmigoto") != nullptr) {
                edhmWarning_.clear();
            }
            updateLine_ = "ED-UP " + check_.manifest.version + " is ready to install.";
            checkState_ = CheckState::UpToDate;
            changed();
            if (recheckNeeded_) {
                recheckNeeded_ = false;
                if (edhm2dMigoto_ && payload_.ok && payload_.kind == PayloadKind::Manifest &&
                    payload_.hasOptInEdhmAsset && payloadInfo().find("edhm_2dmigoto") == nullptr) {
                    beginCheck();
                }
            }
            // If we only re-adopted the same manifest on a failed opt-in download retry, stay on
            // the current screen so the warning on Settings remains visible.
            const bool sameManifestFailedOptIn =
                !prevManifestPath.empty() && samePath(prevManifestPath, load.manifestPath) &&
                (!optInWarning.empty() || optInMissing);
            if (sameManifestFailedOptIn || (!updateScope.empty() && updateScope != managedUpdateScope())) return;
            if (managedResume) {
                resumeManagedUpdate();
            } else {
                confirmSwitchedPayload(pending);
            }
        });
    });
}

void LauncherSession::finishSelfUpdate() {
    std::string error;
    const FileMover move = env_.move ? env_.move : FileMover(moveReplacing);
    if (!swapInNewLauncher(env_.selfExe, move, &error)) {
        DeleteFileW(newLauncherPath(env_.selfExe).c_str());
        updateFailed("could not update the launcher: " + error);
        return;
    }
    spawn([this]() {
        const bool started = !cancel_ && env_.startNewLauncher && env_.startNewLauncher(env_.selfExe, cancel_);
        post([this, started]() {
            if (cancel_) return;
            if (!started) {
                updating_ = false;
                updateLine_ = "The launcher was updated. Close this window and start ED-UP again to carry on.";
                changed();
                return;
            }
            if (env_.closeWindow) env_.closeWindow();
        });
    });
}

void LauncherSession::finishManagedSelfUpdate(const std::string& updateScope) {
    std::string error;
    const std::wstring pendingPath = pendingManagedUpdatePath(env_.roots);
    std::string earlierRequest;
    bool hadEarlierRequest = false;
    if (!updateScope.empty()) {
        hadEarlierRequest = fileExists(pendingPath);
        if (hadEarlierRequest && !readFileBytes(pendingPath, &earlierRequest, kManagedUpdateRequestSize, &error)) {
            DeleteFileW(newLauncherPath(env_.selfExe).c_str());
            updateFailed("could not read the earlier pending patch update: " + error);
            return;
        }
        const std::string request = check_.manifestSha256 + "\n" + check_.manifest.launcher.sha256 + "\n" + updateScope;
        std::wstring writeError;
        if (!edvr::writeFileAtomic(pendingPath, request, &writeError)) {
            DeleteFileW(newLauncherPath(env_.selfExe).c_str());
            updateFailed("could not save the pending patch update: " + narrowUtf8(writeError));
            return;
        }
    }
    const FileMover move = env_.move ? env_.move : FileMover(moveReplacing);
    if (!swapInNewLauncher(env_.selfExe, move, &error)) {
        if (!updateScope.empty()) {
            if (hadEarlierRequest) {
                std::wstring restoreError;
                if (!edvr::writeFileAtomic(pendingPath, earlierRequest, &restoreError)) {
                    error += "; the earlier pending patch update could not be restored: " + narrowUtf8(restoreError);
                }
            } else {
                DeleteFileW(pendingPath.c_str());
            }
        }
        DeleteFileW(newLauncherPath(env_.selfExe).c_str());
        updateFailed("could not update the launcher: " + error);
        return;
    }
    if (env_.closeWindow) env_.closeWindow();
}

LauncherSession::LauncherSession(SessionEnv env) : env_(std::move(env)) {
    LauncherState state;
    if (state.load(launcherIniPath(env_.roots), nullptr)) {
        directLaunch_ = state.directLaunch();
        closeAfterStart_ = state.closeAfterStart();
        steamFrontierLogin_ = state.steamFrontierLogin();
        vrStereoMode_ = state.vrStereoMode();
        edhm2dMigoto_ = state.edhm2dMigoto();
        edhmOptInDownloadFailed_ =
            edhm2dMigoto_ && !state.currentManifest().empty() &&
            state.edhmOptInFailedManifest() == state.currentManifest();
    }
}

void LauncherSession::setSteamFrontierLogin(bool on, bool clearSavedLogin) {
    if (on == steamFrontierLogin_) return;
    if (!on && clearSavedLogin) deleteFrontierLogin(frontierLoginPath(env_.roots));
    steamFrontierLogin_ = on;
    LauncherState state;
    std::string error;
    if (state.load(launcherIniPath(env_.roots), &error)) {
        state.setSteamFrontierLogin(on);
        createDirectories(env_.roots.launcherDir());
        state.save(&error);
    }
    changed();
}

void LauncherSession::setLanguage(const std::string& code) {
    language_ = code;
    LauncherState state;
    if (!state.load(launcherIniPath(env_.roots), nullptr)) return;
    state.setLanguage(code);
    createDirectories(env_.roots.launcherDir());
    state.save(nullptr);
}

void LauncherSession::setTheme(const std::string& mode) {
    theme_ = (mode == "dark" || mode == "light") ? mode : std::string();
    LauncherState state;
    if (!state.load(launcherIniPath(env_.roots), nullptr)) return;
    state.setTheme(theme_);
    createDirectories(env_.roots.launcherDir());
    state.save(nullptr);
}

void LauncherSession::setVrStereoMode(edvr::VrHeadsetMode mode) {
    const edvr::VrHeadsetMode normalized = edvr::vrHeadsetModeFromInt(edvr::vrHeadsetModeToken(mode));
    if (normalized == vrStereoMode_) return;
    vrStereoMode_ = normalized;
    LauncherState state;
    std::string error;
    if (state.load(launcherIniPath(env_.roots), &error)) {
        state.setVrStereoMode(normalized);
        createDirectories(env_.roots.launcherDir());
        state.save(&error);
    }
    changed();
}

edvr::VrHeadsetMode LauncherSession::seedVrStereoModeFromSettings(const std::wstring& gameDir) {
    if (vrStereoMode_ != edvr::VrHeadsetMode::NotSet || !env_.detectVrMode) return vrStereoMode_;
    const edvr::VrHeadsetMode detected = env_.detectVrMode(gameDir);
    if (detected != edvr::VrHeadsetMode::NotSet) setVrStereoMode(detected);
    return vrStereoMode_;
}

void LauncherSession::setCloseAfterStart(bool on) {
    if (on == closeAfterStart_) return;
    closeAfterStart_ = on;
    LauncherState state;
    std::string error;
    if (state.load(launcherIniPath(env_.roots), &error)) {
        state.setCloseAfterStart(on);
        createDirectories(env_.roots.launcherDir());
        state.save(&error);
    }
    changed();
}

bool LauncherSession::setEdhm2dMigoto(bool on, const std::function<bool()>& confirm) {
    if (on == edhm2dMigoto_) return edhm2dMigoto_;
    if (on && (!confirm || !confirm())) return edhm2dMigoto_;
    edhm2dMigoto_ = on;
    edhmOptInDownloadFailed_ = false;
    if (on) edhmWarning_.clear();
    LauncherState state;
    std::string error;
    if (state.load(launcherIniPath(env_.roots), &error)) {
        state.setEdhm2dMigoto(on);
        state.setEdhmOptInFailedManifest(std::string());
        createDirectories(env_.roots.launcherDir());
        state.save(&error);
    }
    if (on && payload_.ok && payload_.kind == PayloadKind::Manifest && payload_.hasOptInEdhmAsset &&
        payloadInfo().find("edhm_2dmigoto") == nullptr) {
        // The adopted schema-3 release carries edhm_2dmigoto, which was skipped while opted out;
        // re-check (or queue one if a check/update is already in flight) so Update can fetch only
        // the opt-in asset on demand.
        if (updating_ || checkState_ == CheckState::Checking) {
            recheckNeeded_ = true;
        } else {
            beginCheck();
        }
    } else if (!on) {
        recheckNeeded_ = false;
        autoUpdateAfterCheck_ = false;
    }
    changed();
    return edhm2dMigoto_;
}

void LauncherSession::retryEdhmOptInDownload() {
    if (!edhm2dMigoto_ || updating_ || applying_) return;
    edhmOptInDownloadFailed_ = false;
    edhmWarning_.clear();
    LauncherState state;
    std::string error;
    if (state.load(launcherIniPath(env_.roots), &error) && !state.edhmOptInFailedManifest().empty()) {
        state.setEdhmOptInFailedManifest(std::string());
        createDirectories(env_.roots.launcherDir());
        state.save(&error);
    }
    if (checkState_ == CheckState::Available) {
        beginUpdate();
        return;
    }
    autoUpdateAfterCheck_ = true;
    if (checkState_ == CheckState::Checking) {
        recheckNeeded_ = true;
        changed();
    } else {
        beginCheck();
    }
}

void LauncherSession::setEdhmWarning(const std::string& warning) {
    if (edhmWarning_ == warning) return;
    edhmWarning_ = warning;
    changed();
}

void LauncherSession::gameIsRunning() {
    gameStarted_ = true;
    // Close-after-start leaves the game to run on its own, so the window goes; otherwise it steps aside.
    if (closeAfterStart()) {
        if (env_.closeWindow) env_.closeWindow();
    } else if (env_.windowAside) {
        env_.windowAside(true);
    }
}

bool LauncherSession::setDirectLaunch(bool on, const std::function<bool()>& confirm) {
    // Unticking forgets the Frontier login, whether or not the setting was on a moment ago.
    if (!on) deleteFrontierLogin(frontierLoginPath(env_.roots));
    if (on == directLaunch_) return directLaunch_;
    // Only turning it on is a decision to be asked about; a No leaves it exactly as it was.
    if (on && (!confirm || !confirm())) return directLaunch_;
    directLaunch_ = on;
    LauncherState state;
    std::string error;
    if (state.load(launcherIniPath(env_.roots), &error)) {
        state.setDirectLaunch(on);
        createDirectories(env_.roots.launcherDir());
        state.save(&error);
    }
    changed();
    return directLaunch_;
}

void LauncherSession::rememberPlay(const std::wstring& gameDir, const char* mode) {
    LauncherState state;
    std::string ignored;
    if (state.load(launcherIniPath(env_.roots), &ignored)) {
        if (mode) state.setMode(gameDir, mode);
        state.setLastInstall(gameDir);
        createDirectories(env_.roots.launcherDir());
        state.save(&ignored);
    }
}

bool LauncherSession::standInForEdLaunch(const std::wstring& gameDir, bool on, bool vr, std::string* error) {
    if (!on) return removeEdLaunchShim(gameDir, error);
    if (!installEdLaunchShim(env_.selfExe, gameDir, error)) return false;
    if (!writeEdLaunchMode(gameDir, vr)) {
        if (error) *error = "The mode for the EDLaunch stand-in could not be written.";
        return false;
    }
    return true;
}

void LauncherSession::beginPlay(const std::wstring& source, const std::wstring& gameDir, bool vr, bool elevated,
                                const RouteOps& ops, const WatchNames& names, const WatchTiming& timing,
                                const std::function<bool()>& confirmPlay,
                                const PreparePlaySettings& prepareSettings) {
    if (playing_ || applying_ || updating_) return;
    if (elevated) {
        playLine_ = elevatedRefusal();
        changed();
        return;
    }
    const bool direct = directLaunch() && goesDirect(source);
    const bool epicDirect = directLaunch() && _wcsicmp(source.c_str(), L"Epic") == 0;
    if (!direct) {
        const LaunchRoute route = routeFor(source, gameDir, vr, nullptr, epicDirect);
        if (route.kind == RouteKind::None) {
            playLine_ = route.why.empty() ? "No launch route for this install." : route.why;
            changed();
            return;
        }
    }
    if (confirmPlay && !confirmPlay()) return;
    if (playing_ || applying_ || updating_) return;
    if (direct) {
        beginDirectPlay(source, gameDir, vr, ops, names, timing, prepareSettings);
        return;
    }
    if (epicDirect) {
        std::string error;
        if (!installEdLaunchShim(env_.selfExe, gameDir, &error) || !writeEdLaunchMode(gameDir, vr)) {
            playLine_ = error.empty() ? "The stand-in for EDLaunch.exe could not be written." : error;
            changed();
            return;
        }
    }
    startRouteAndWatch(source, gameDir, vr, elevated, ops, names, timing, "Starting Elite...", epicDirect,
                       false, prepareSettings);
}

void LauncherSession::startRouteAndWatch(const std::wstring& source, const std::wstring& gameDir, bool vr, bool elevated,
                                         const RouteOps& ops, const WatchNames& names, const WatchTiming& timing,
                                         const std::string& startLine, bool direct, bool allowUnsetVrMode,
                                         const PreparePlaySettings& prepareSettings) {
    const LaunchRoute route = routeFor(source, gameDir, vr, nullptr, direct);
    std::string error;
    if (elevated) {
        playLine_ = elevatedRefusal();
        changed();
        return;
    }
    if (route.kind == RouteKind::None) {
        playLine_ = route.why.empty() ? "No launch route for this install." : route.why;
        changed();
        return;
    }
    const bool sharedSteamPrefix = route.kind == RouteKind::Steam && ops.underWine && !ops.wrappedCarriesMode;
    const bool routeCarriesMode = route.carriesMode || ops.wrappedCarriesMode;
    // If an existing VR player already has mode 3..6 in Settings.xml and vr_3d_mode is still
    // NotSet, seed and persist that choice so it survives between sessions; NotSet stays
    // reserved for a new VR user who has never chosen a headset mode in Settings.xml.
    if (!routeCarriesMode && vr && vrStereoMode_ == edvr::VrHeadsetMode::NotSet) {
        seedVrStereoModeFromSettings(gameDir);
    }
    const bool skipUnsetVr = allowUnsetVrMode && vr && vrStereoMode_ == edvr::VrHeadsetMode::NotSet;
    bool preparedMode = false;
    if (!routeCarriesMode && env_.prepareLaunchMode && !skipUnsetVr) {
        if (!env_.prepareLaunchMode(vr, vrStereoMode_, &error)) {
            playLine_ = error.empty() ? "Elite's Settings.xml could not be updated for this launch." : error;
            changed();
            return;
        }
        preparedMode = true;
    }
    std::function<void(bool)> finishSettings;
    if (prepareSettings && !prepareSettings(&error, &finishSettings)) {
        if (preparedMode && env_.restoreLaunchMode) env_.restoreLaunchMode();
        playLine_ = error.empty() ? "Could not apply the settings preset." : error;
        changed();
        return;
    }
    if (!startRoute(route, ops, elevated, &error)) {
        if (finishSettings) finishSettings(false);
        if (preparedMode && env_.restoreLaunchMode) env_.restoreLaunchMode();
        playLine_ = error;
        changed();
        return;
    }
    if (finishSettings) finishSettings(true);
    // Every start remembers its install. Mode is remembered whenever the route carries a mode flag
    // or Settings.xml was updated for the chosen mode.
    const bool modeApplied = routeCarriesMode || (static_cast<bool>(env_.prepareLaunchMode) && !skipUnsetVr);
    rememberPlay(gameDir, modeApplied ? (vr ? "vr" : "flat") : nullptr);
    playing_ = true;
    gameStarted_ = false;
    // Opening the address only submits a request to the host. Observe the game
    // before treating the launch as successful or honoring Close after start.
    if (sharedSteamPrefix)
        playLine_ = "Steam launch requested. If Proton is waiting, close ED-UP to release the prefix.";
    else
        playLine_ = skipUnsetVr ? (startLine + " Starting in Elite's current 3D mode.") : startLine;
    changed();
    spawn([this, names, timing, sharedSteamPrefix]() {
        auto onEvent = [this](WatchEvent e) {
            post([this, e]() {
                if (e == WatchEvent::WaitingForGame) {
                    playLine_ = "Waiting for Elite to start; if EDLaunch is updating the game, let it finish.";
                } else if (e == WatchEvent::GameSeen) {
                    playLine_ = "Elite is running.";
                    gameIsRunning();
                } else {
                    playLine_ = "Elite has closed.";
                }
                changed();
            });
        };
        const WatchOutcome outcome = env_.watchGame
            ? env_.watchGame(names, timing, &cancel_, onEvent)
            : watchLaunch(names, timing, &cancel_, onEvent);
        post([this, outcome, sharedSteamPrefix]() {
            playing_ = false;
            switch (outcome.kind) {
                case WatchOutcome::Kind::GameRan:
                    playLine_ = outcome.edlaunchClosed ? "Elite has closed, and so has EDLaunch."
                                                        : "Elite has closed. EDLaunch is still open and was left as it is.";
                    if (env_.windowAside) env_.windowAside(false);
                    break;
                case WatchOutcome::Kind::EdlaunchLeft:
                    playLine_ = "EDLaunch closed before the game started, so there is nothing more to wait for.";
                    break;
                case WatchOutcome::Kind::NeverStarted:
                    playLine_ = sharedSteamPrefix
                        ? "Steam did not start Elite. Close ED-UP if Proton is waiting, then check Steam on the host."
                        : "Neither EDLaunch nor Elite started. If you start it from Steam or Epic, check that launcher is running.";
                    break;
                case WatchOutcome::Kind::CouldNotWatch:
                    playLine_ = "Windows would not list the running programs, so the launcher cannot tell when Elite ends.";
                    break;
                default:
                    break;  // cancelled: the window is closing
            }
            changed();
        });
    });
}

// Direct launch (docs\design-launcher-2026-11-07.md, "Direct, on Steam and the Frontier store"): the
// sign-in on a worker, the start, and the wait on the process handle held here. A fallback goes back
// to the window's thread and takes the Steam route, with its reason as the line.
// What a question to the window shares between the worker that asks and the window's thread that answers.
struct LauncherSession::Asked {
    std::mutex m;
    std::condition_variable cv;
    bool done = false;
    bool ok = false;
    LoginForm form;
    std::string code;
};

std::shared_ptr<LauncherSession::Asked> LauncherSession::askOnWindow(const std::function<bool(Asked&)>& ask) {
    std::shared_ptr<Asked> state = std::make_shared<Asked>();
    post([state, ask]() {
        const bool ok = ask(*state);
        std::lock_guard<std::mutex> lock(state->m);
        state->ok = ok;
        state->done = true;
        state->cv.notify_all();
    });
    std::unique_lock<std::mutex> lock(state->m);
    while (!state->done) {
        if (cancel_) return nullptr;  // the window is closing and may never run the job
        state->cv.wait_for(lock, std::chrono::milliseconds(100));
    }
    return state;
}

void LauncherSession::beginDirectPlay(const std::wstring& source, const std::wstring& gameDir, bool vr, const RouteOps& ops,
                                      const WatchNames& names, const WatchTiming& timing,
                                      const PreparePlaySettings& prepareSettings) {
    rememberPlay(gameDir, vr ? "vr" : "flat");
    playing_ = true;
    gameStarted_ = false;
    playLine_ = "Signing in to Frontier...";
    changed();
    const std::string base = env_.frontierBase.empty() ? std::string(kFrontierApiBase) : env_.frontierBase;
    const bool frontierStore = _wcsicmp(source.c_str(), L"Steam") != 0 || steamFrontierLogin();
    spawn([this, source, gameDir, vr, ops, names, timing, base, frontierStore, prepareSettings]() {
        std::unique_ptr<HttpClient> http = makeHttp();
        DirectEnv direct;
        direct.http = http.get();
        direct.apiBase = base;
        direct.makeSteam = env_.makeSteam;
        direct.machineKeys = env_.machineKeys;
        direct.clock = env_.clock;
        direct.cancel = &cancel_;
        direct.progress = [this](const std::string& line) {
            post([this, line]() {
                if (!playing_) return;
                playLine_ = line;
                changed();
            });
        };
        if (frontierStore) {
            direct.loginPath = frontierLoginPath(env_.roots);
            // The window's modal questions, asked from here: the job runs on the window's thread and
            // this thread waits for the answer.
            if (env_.askLogin && env_.askCode) {
                direct.prompts.askLogin = [this](const std::string& note, LoginForm* form) {
                    const LoginForm known = *form;
                    const std::shared_ptr<Asked> answer = askOnWindow([this, note, known](Asked& a) {
                        a.form = known;
                        return env_.askLogin(note, &a.form);
                    });
                    if (!answer || !answer->ok) return false;
                    *form = answer->form;
                    wipeString(&answer->form.password);
                    return true;
                };
                direct.prompts.askCode = [this](const std::string& email, const std::string& note, std::string* code) {
                    const std::shared_ptr<Asked> answer = askOnWindow([this, email, note](Asked& a) { return env_.askCode(email, note, &a.code); });
                    if (!answer || !answer->ok) return false;
                    *code = answer->code;
                    return true;
                };
            }
        }
        DirectRequest request;
        request.productDir = gameDir;
        request.vr = vr;
        request.frontier = frontierStore;
        request.languageCode = resolvedGameLanguageCode(language_);
        const std::wstring edlaunch = findEdLaunch(gameDir);
        const size_t slash = edlaunch.find_last_of(L"\\/");
        request.languageArg = gameLanguageArgument(slash == std::wstring::npos ? std::wstring() : edlaunch.substr(0, slash), request.languageCode);
        DirectPlan plan = planDirectLaunch(direct, request);
        if (cancel_) return;  // the window is closing

        // Whatever went wrong, the game is not running yet: the install's own route is the way on.
        auto fallBack = [this, source, gameDir, vr, ops, names, timing, frontierStore, prepareSettings](const std::string& reason) {
            post([this, source, gameDir, vr, ops, names, timing, reason, frontierStore, prepareSettings]() {
                playing_ = false;
                startRouteAndWatch(source, gameDir, vr, false, ops, names, timing,
                                   fallbackLine(reason, frontierStore), false, true, prepareSettings);
            });
        };
        if (!plan.start && plan.stopped) {
            // A cancelled question, or a sign-in that cannot go on without one: nothing is started.
            const std::string line = plan.reason;
            post([this, line]() {
                playing_ = false;
                playLine_ = line;
                changed();
            });
            return;
        }
        if (!plan.start) {
            fallBack(plan.reason);
            return;
        }
        std::function<void(bool)> finishSettings;
        std::string error;
        if (prepareSettings && !prepareSettings(&error, &finishSettings)) {
            post([this, error]() {
                playing_ = false;
                playLine_ = error.empty() ? "Could not apply the settings preset." : error;
                changed();
            });
            return;
        }
        const GameStarter start = env_.startGame ? env_.startGame : GameStarter(startGameProcess);
        HANDLE process = nullptr;
        if (!cancel_) {
            // Only a Steam install's game gets Steam's app id, and only for its own start: the process's
            // environment is put back straight after, so the next start from this window does not inherit it.
            std::unique_ptr<ScopedEnvironmentVariable> appId;
            if (plan.steamAppId) appId.reset(new ScopedEnvironmentVariable(L"SteamAppId", kSteamAppId));
            process = start(plan.exe, plan.args, plan.workDir);
        }
        if (finishSettings) finishSettings(process != nullptr);
        plan = DirectPlan();  // the tokens are not needed again
        if (!process) {
            if (cancel_) return;
            fallBack("Elite could not be started directly");
            return;
        }
        post([this]() {
            playLine_ = "Elite is running.";
            gameIsRunning();
            changed();
        });
        while (WaitForSingleObject(process, 200) == WAIT_TIMEOUT) {
            if (cancel_) {
                CloseHandle(process);
                return;  // the window is closing; the game is left running
            }
        }
        CloseHandle(process);
        post([this]() {
            playing_ = false;
            playLine_ = "Elite has closed.";
            if (env_.windowAside) env_.windowAside(false);
            changed();
        });
    });
}

void LauncherSession::beginElevatedApply(const PlanFile& plan, const ElevatedRunner& runner,
                                         std::function<void(const ElevatedResult&)> done) {
    if (applying_) return;
    applying_ = true;
    changed();
    const std::wstring exe = env_.selfExe;
    const std::wstring dir = env_.roots.launcherDir();
    const std::string pending = managedConfirmation_ ? pendingManagedManifest() : std::string();
    spawn([this, plan, runner, done, exe, dir, pending]() {
        const ElevatedResult result = applyElevated(exe, dir, plan, runner);
        post([this, result, done, pending]() {
            applying_ = false;
            if (result.outcome.status == ApplyOutcome::Status::Done ||
                result.outcome.status == ApplyOutcome::Status::NothingToDo) {
                finishManagedUpdate(pending);
            }
            changed();
            if (done) done(result);
        });
    });
}

}  // namespace edvr::installer
