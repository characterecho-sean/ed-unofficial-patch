#include "launcher_core.h"

#include <windows.h>
#include <shellapi.h>

#include <algorithm>
#include <vector>

#include "install_manifest.h"
#include "mirror.h"
#include "state.h"
#include "update_http.h"
#include "update_json.h"
#include "update_manifest.h"
#include "update_util.h"

namespace edvr::installer {
namespace {

bool lastWrite(const std::wstring& path, FILETIME* out) {
    WIN32_FILE_ATTRIBUTE_DATA data;
    if (!GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &data)) return false;
    *out = data.ftLastWriteTime;
    return true;
}

}  // namespace

std::wstring LauncherRoots::launcherDir() const { return joinPath(dataRoot, L"launcher"); }
std::wstring LauncherRoots::cacheDir() const { return joinPath(dataRoot, L"payload"); }
std::wstring LauncherRoots::exePath() const { return joinPath(launcherDir(), kLauncherExeName); }

LauncherRoots launcherRoots(const std::wstring& dataRootArg) {
    LauncherRoots roots;
    if (dataRootArg.empty()) {
        roots.dataRoot = defaultMirrorRoot();
        roots.canonical = true;
    } else {
        roots.dataRoot = dataRootArg;
        roots.canonical = false;
    }
    return roots;
}

bool listPayloadFolder(const std::wstring& dir, Manifest* out, std::vector<PayloadFile>* files, std::string* error) {
    auto fail = [&](const std::string& text) {
        if (error) *error = text;
        return false;
    };
    if (!dirExists(dir)) return fail("the --payload folder does not exist");
    std::string chosenName = kManifestAssetName;
    std::wstring manifestPath = joinPath(dir, widenUtf8(kManifestAssetName));
    if (!fileExists(manifestPath)) {
        const std::wstring v2Path = joinPath(dir, widenUtf8(kManifestV2AssetName));
        if (fileExists(v2Path)) {
            chosenName = kManifestV2AssetName;
            manifestPath = v2Path;
        }
    }
    std::string bytes, readError;
    if (!readFileBytes(manifestPath, &bytes, kMaxManifestBytes, &readError))
        return fail(std::string("that folder has no ") + kManifestAssetName + " or " + kManifestV2AssetName + " (" + readError +
                    "); point --payload at an unpacked ed-up-<version>.zip with its release manifest beside the files");
    JsonValue root;
    std::string parseError;
    if (!parseJson(bytes, &root, &parseError)) return fail(chosenName + " is not valid JSON: " + parseError);
    Manifest manifest;
    long long schemaSeen = 0;
    const ManifestParse parsed = parseManifest(root, &manifest, &parseError, &schemaSeen);
    if (parsed == ManifestParse::SchemaTooNew) return fail(kSchemaTooNewMessage);
    if (parsed != ManifestParse::Ok) return fail(chosenName + " is refused: " + parseError);

    // The manifest is unsigned here: the folder is the user's own, named with --payload. A file the
    // folder does not hold is skipped, as a folder unpacked from the core zip alone lacks the DLSS and
    // XeSS ones; usePayloadFiles then simply has no bytes for it.
    std::vector<PayloadFile> found;
    for (const ManifestFile& file : manifest.files) {
        std::wstring relative = widenUtf8(file.path);
        for (wchar_t& c : relative) {
            if (c == L'/') c = L'\\';
        }
        const std::wstring path = joinPath(dir, relative);
        if (!fileExists(path)) continue;
        PayloadFile f;
        f.id = file.id;
        f.path = path;
        f.sha256 = file.sha256;  // usePayloadFiles hashes the file against the manifest's, so a folder that disagrees is refused
        found.push_back(std::move(f));
    }
    *files = std::move(found);
    *out = std::move(manifest);
    return true;
}

PayloadLoad loadLauncherPayload(const LauncherRoots& roots, const std::wstring& payloadDir, const char* const* keys) {
    PayloadLoad load;
    std::string error;
    if (!payloadDir.empty()) {
        std::vector<PayloadFile> files;
        Manifest folderManifest;
        if (!listPayloadFolder(payloadDir, &folderManifest, &files, &error)) {
            load.note = error;
            return load;
        }
        load.kind = PayloadKind::Folder;
        load.version = folderManifest.build;
        for (const ManifestFile& f : folderManifest.files) {
            if (f.id == "edhm_2dmigoto") { load.hasOptInEdhmAsset = true; break; }
        }
        if (!usePayloadFiles(folderManifest, files, &error)) {
            load.note = error;
            return load;
        }
        load.ok = true;
        return load;
    }

    LauncherState state;
    if (!state.load(joinPath(roots.launcherDir(), L"launcher.ini"), &error)) {
        load.note = error;
        return load;
    }
    if (state.currentManifest().empty()) {
        // The normal first run: no update has been adopted, so there is nothing to install yet.
        load.firstRun = true;
        load.note = "no update has been adopted yet";
        return load;
    }

    OfflineClient offline;
    UpdaterSettings settings;
    settings.launcherDir = roots.launcherDir();
    settings.cacheDir = roots.cacheDir();
    settings.keys = keys;
    Updater updater(offline, settings);
    Manifest manifest;
    std::vector<PayloadFile> files;
    const std::wstring manifestPath =
        joinPath(joinPath(settings.launcherDir, L"manifests"), widenUtf8(state.currentManifest()) + L".json");
    const bool includeEdhm = state.edhm2dMigoto();
    if (!updater.loadManifestFile(manifestPath, &manifest, &files, &error, &includeEdhm)) {
        load.note = error;
        return load;
    }
    load.kind = PayloadKind::Manifest;
    load.manifestPath = manifestPath;
    load.version = manifest.build;
    for (const ManifestFile& f : manifest.files) {
        if (f.id == "edhm_2dmigoto") { load.hasOptInEdhmAsset = true; break; }
    }
    if (!usePayloadFiles(manifest, files, &error)) {
        load.note = error;
        return load;
    }
    load.ok = true;
    return load;
}

bool payloadPresent(const PayloadInfo& info) { return !info.files.empty(); }

bool isDeveloperInstall(const std::wstring& gameDir) {
    FILETIME record{};
    const bool haveRecord = lastWrite(statePath(gameDir), &record);
    for (const wchar_t* pattern : {L"edup_native_receipt.json*", L"edup_flat_receipt.json*",
                                   L"edvr_native_receipt.json*", L"edvr_flat_receipt.json*"}) {
        WIN32_FIND_DATAW find;
        HANDLE h = FindFirstFileW(joinPath(gameDir, pattern).c_str(), &find);
        if (h == INVALID_HANDLE_VALUE) continue;
        bool newer = false;
        do {
            if (find.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
            if (!haveRecord || CompareFileTime(&find.ftLastWriteTime, &record) > 0) newer = true;
        } while (!newer && FindNextFileW(h, &find));
        FindClose(h);
        if (newer) return true;
    }
    return false;
}

std::wstring fileVersionOf(const std::wstring& path) {
    DWORD handle = 0;
    const DWORD size = GetFileVersionInfoSizeW(path.c_str(), &handle);
    if (size == 0) return std::wstring();
    std::vector<unsigned char> buffer(size);
    if (!GetFileVersionInfoW(path.c_str(), 0, size, buffer.data())) return std::wstring();
    struct LangCp {
        WORD lang, cp;
    };
    LangCp* langs = nullptr;
    UINT langBytes = 0;
    if (!VerQueryValueW(buffer.data(), L"\\VarFileInfo\\Translation", reinterpret_cast<void**>(&langs), &langBytes) ||
        langBytes < sizeof(LangCp))
        return std::wstring();
    for (UINT i = 0; i < langBytes / sizeof(LangCp); ++i) {
        wchar_t sub[96];
        _snwprintf_s(sub, _TRUNCATE, L"\\StringFileInfo\\%04x%04x\\FileVersion", langs[i].lang, langs[i].cp);
        wchar_t* value = nullptr;
        UINT length = 0;
        if (VerQueryValueW(buffer.data(), sub, reinterpret_cast<void**>(&value), &length) && value && length > 0)
            return std::wstring(value, wcsnlen(value, length));
    }
    return std::wstring();
}

namespace {
HANDLE g_instanceMutex = nullptr;
}  // namespace

bool takeInstanceMutex(unsigned waitMs, bool replacing) {
    HANDLE handoff = replacing ? OpenEventW(EVENT_MODIFY_STATE, FALSE, kInstanceHandoffEvent) : nullptr;
    HANDLE approved = handoff ? OpenEventW(SYNCHRONIZE, FALSE, kInstanceHandoffApprovedEvent) : nullptr;
    if (handoff && !approved) {
        CloseHandle(handoff);
        return false;
    }
    if (handoff) SetEvent(handoff);
    bool acquired = false;
    const ULONGLONG deadline = GetTickCount64() + waitMs;
    for (;;) {
        const bool canReplace = !approved || WaitForSingleObject(approved, 0) == WAIT_OBJECT_0;
        HANDLE h = canReplace ? CreateMutexW(nullptr, FALSE, kInstanceMutexName) : nullptr;
        if (h && GetLastError() != ERROR_ALREADY_EXISTS) {
            // Check after creating the mutex. The old launcher can close between
            // an ordinary start's attempt and its check for a waiting replacement.
            HANDLE reservation = replacing ? nullptr : OpenEventW(SYNCHRONIZE, FALSE, kInstanceHandoffEvent);
            if (reservation) {
                CloseHandle(reservation);
            } else {
                g_instanceMutex = h;
                acquired = true;
                break;
            }
        }
        if (h) CloseHandle(h);
        const ULONGLONG now = GetTickCount64();
        if (now >= deadline) break;
        Sleep(static_cast<DWORD>(std::min<ULONGLONG>(100, deadline - now)));
    }
    if (handoff) CloseHandle(handoff);
    if (approved) CloseHandle(approved);
    return acquired;
}

void releaseInstanceMutex() {
    if (g_instanceMutex) CloseHandle(g_instanceMutex);
    g_instanceMutex = nullptr;
}

void bringRunningLauncherForward() {
    HWND window = FindWindowW(kLauncherWindowClass, nullptr);
    if (!window) return;
    if (IsIconic(window)) ShowWindow(window, SW_RESTORE);
    SetForegroundWindow(window);
}

std::wstring restartArguments(bool addUpdated) {
    int argc = 0;
    wchar_t** argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    std::wstring out;
    for (int i = 1; argv && i < argc; ++i) {
        if (wcscmp(argv[i], L"--updated") == 0) continue;
        out += quoteArg(argv[i]) + L" ";
    }
    if (argv) LocalFree(argv);
    if (addUpdated) out += L"--updated";
    return out;
}

bool startLauncherProcess(const std::wstring& exe, const std::wstring& arguments, bool replacing,
                          const std::atomic<bool>* cancel) {
    std::wstring line = quoteArg(exe) + L" " + arguments;
    const size_t slash = exe.find_last_of(L"\\/");
    const std::wstring dir = slash == std::wstring::npos ? std::wstring() : exe.substr(0, slash);
    STARTUPINFOW si{};
    si.cb = sizeof(si);
    PROCESS_INFORMATION pi{};
    HANDLE handoff = nullptr, approved = nullptr;
    if (replacing) {
        handoff = CreateEventW(nullptr, TRUE, FALSE, kInstanceHandoffEvent);
        if (!handoff) return false;
        if (GetLastError() != ERROR_ALREADY_EXISTS) {
            approved = CreateEventW(nullptr, TRUE, FALSE, kInstanceHandoffApprovedEvent);
        }
        if (!approved || GetLastError() == ERROR_ALREADY_EXISTS) {
            if (approved) CloseHandle(approved);
            CloseHandle(handoff);
            return false;
        }
    }
    bool started = CreateProcessW(exe.c_str(), &line[0], nullptr, nullptr, FALSE, 0, nullptr,
                                  dir.empty() ? nullptr : dir.c_str(), &si, &pi) != FALSE;
    if (started) {
        if (handoff) {
            // Keep our mutex while the replacement opens the reservation. The
            // replacement then waits for this process to close its window.
            const HANDLE waits[] = {handoff, pi.hProcess};
            DWORD ready = WAIT_TIMEOUT;
            const ULONGLONG deadline = GetTickCount64() + kInstanceHandoffWaitMs;
            for (ULONGLONG now = GetTickCount64();
                 ready == WAIT_TIMEOUT && now < deadline && (!cancel || !*cancel); now = GetTickCount64()) {
                const DWORD waitMs = static_cast<DWORD>(std::min<ULONGLONG>(100, deadline - now));
                ready = WaitForMultipleObjects(2, waits, FALSE, waitMs);
            }
            started = ready == WAIT_OBJECT_0 && (!cancel || !*cancel) &&
                      WaitForSingleObject(pi.hProcess, 0) == WAIT_TIMEOUT && SetEvent(approved);
            if (!started && WaitForSingleObject(pi.hProcess, 0) == WAIT_TIMEOUT) {
                // The unapproved child can hold the reservation after this process closes its handles.
                // Stop only the process we started, before releasing the reservation to ordinary starts.
                if (TerminateProcess(pi.hProcess, ERROR_CANCELLED)) WaitForSingleObject(pi.hProcess, 1000);
            }
        }
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
    }
    if (handoff) CloseHandle(handoff);
    if (approved) CloseHandle(approved);
    return started;
}

std::wstring quoteArg(const std::wstring& arg) {
    if (!arg.empty() && arg.find_first_of(L" \t\"") == std::wstring::npos) return arg;
    std::wstring out = L"\"";
    size_t backslashes = 0;
    for (wchar_t c : arg) {
        if (c == L'\\') {
            ++backslashes;
            continue;
        }
        if (c == L'"') {
            out.append(backslashes * 2 + 1, L'\\');
            out += L'"';
        } else {
            out.append(backslashes, L'\\');
            out += c;
        }
        backslashes = 0;
    }
    out.append(backslashes * 2, L'\\');  // trailing backslashes must not escape the closing quote
    out += L'"';
    return out;
}

}  // namespace edvr::installer
