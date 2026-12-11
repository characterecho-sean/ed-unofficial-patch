#include "detect.h"

#include <windows.h>
#include <tlhelp32.h>
#include <dxgi.h>

#include <algorithm>
#include <array>
#include <cctype>
#include <cwctype>
#include <set>
#include <vector>

#include "probe.h"
#include "update_json.h"

namespace edvr::installer {
namespace {

const wchar_t* kGameExe = L"EliteDangerous64.exe";

std::wstring lower(std::wstring s) {
    for (wchar_t& c : s) c = static_cast<wchar_t>(towlower(c));
    return s;
}

std::wstring env(const wchar_t* name) {
    wchar_t buf[1024]{};
    const DWORD n = GetEnvironmentVariableW(name, buf, 1024);
    if (n == 0 || n >= 1024) return std::wstring();
    return std::wstring(buf, n);
}

std::string readTextFileImpl(const std::wstring& path, size_t limit = 4u << 20) {
    HANDLE f = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                           OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (f == INVALID_HANDLE_VALUE) return std::string();
    LARGE_INTEGER size{};
    if (!GetFileSizeEx(f, &size) || size.QuadPart <= 0 ||
        static_cast<size_t>(size.QuadPart) > limit) {
        CloseHandle(f);
        return std::string();
    }
    std::string text(static_cast<size_t>(size.QuadPart), '\0');
    DWORD read = 0;
    const BOOL ok = ReadFile(f, &text[0], static_cast<DWORD>(text.size()), &read, nullptr);
    CloseHandle(f);
    // A short read is a failure, not a shorter file. config.cpp refuses one for
    // the same reason and records what it cost: a truncated ini looks exactly
    // like a file somebody deleted settings from, and the merge would write
    // that reading back to disk as though they had.
    if (!ok || read < text.size()) return std::string();
    return text;
}

std::wstring regString(HKEY root, const wchar_t* subkey, const wchar_t* value, DWORD extraFlags) {
    HKEY key = nullptr;
    if (RegOpenKeyExW(root, subkey, 0, KEY_READ | extraFlags, &key) != ERROR_SUCCESS)
        return std::wstring();
    wchar_t buf[1024]{};
    DWORD bytes = sizeof(buf) - sizeof(wchar_t);
    DWORD type = 0;
    const LSTATUS st =
        RegQueryValueExW(key, value, nullptr, &type, reinterpret_cast<BYTE*>(buf), &bytes);
    RegCloseKey(key);
    if (st != ERROR_SUCCESS || (type != REG_SZ && type != REG_EXPAND_SZ)) return std::wstring();
    return std::wstring(buf);
}

// Every subdirectory of `dir` in deterministic case-insensitive order, or nothing if it cannot be listed.
std::vector<std::wstring> subdirs(const std::wstring& dir) {
    std::vector<std::wstring> out;
    WIN32_FIND_DATAW fd{};
    HANDLE h = FindFirstFileW(joinPath(dir, L"*").c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE) return out;
    do {
        if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) continue;
        const std::wstring name = fd.cFileName;
        if (name == L"." || name == L"..") continue;
        out.push_back(name);
    } while (FindNextFileW(h, &fd));
    FindClose(h);
    std::sort(out.begin(), out.end(),
              [](const std::wstring& a, const std::wstring& b) { return lower(a) < lower(b); });
    return out;
}

std::vector<std::wstring> filesMatching(const std::wstring& dir, const std::wstring& pattern) {
    std::vector<std::wstring> out;
    WIN32_FIND_DATAW fd{};
    HANDLE h = FindFirstFileW(joinPath(dir, pattern).c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE) return out;
    do {
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
        out.push_back(fd.cFileName);
    } while (FindNextFileW(h, &fd));
    FindClose(h);
    std::sort(out.begin(), out.end(),
              [](const std::wstring& a, const std::wstring& b) { return lower(a) < lower(b); });
    return out;
}

bool asciiContainsNoCase(const std::string& hay, const char* needle) {
    if (hay.empty() || !needle || !*needle) return false;
    std::string h = hay;
    std::string n = needle;
    for (char& c : h) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    for (char& c : n) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return h.find(n) != std::string::npos;
}

unsigned long long fileWriteTimeTicks(const std::wstring& path) {
    WIN32_FILE_ATTRIBUTE_DATA data{};
    if (!GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &data)) return 0;
    if (data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) return 0;
    return (static_cast<unsigned long long>(data.ftLastWriteTime.dwHighDateTime) << 32) |
           static_cast<unsigned long long>(data.ftLastWriteTime.dwLowDateTime);
}

bool isOdysseyProduct(const std::wstring& dir, const std::wstring& product,
                      const ProductVersionInfo* verInfo) {
    const std::wstring exePath = joinPath(dir, kGameExe);
    // 1. The executable's own PE version strings are authoritative when present.
    if (eliteExeIsLegacy(exePath)) return false;
    if (eliteExeIsOdyssey(exePath)) return true;

    // 2. VersionInfo.txt "name" identifies Odyssey even in a custom-named folder.
    if (verInfo && verInfo->hasName && asciiContainsNoCase(verInfo->name, "odyssey"))
        return true;

    // 3. Folder leaf name: standard Odyssey names and Frontier's Odyssey SKU
    //    prefix (FORC-FDEV-DO-*, e.g. FORC-FDEV-DO-1000; legacy SKUs use FORC-FDEV-D-*).
    const std::wstring low = lower(product);
    if (low.find(L"odyssey") != std::wstring::npos) return true;
    const std::wstring kOdysseySkuPrefix = L"forc-fdev-do-";
    if (low.size() > kOdysseySkuPrefix.size() &&
        low.compare(0, kOdysseySkuPrefix.size(), kOdysseySkuPrefix) == 0) {
        return true;
    }
    return false;
}

GameInstall makeGameInstall(const std::wstring& dir, const std::wstring& source,
                            const std::wstring& product) {
    GameInstall gi;
    gi.dir = canonicalPath(dir);
    gi.source = source;
    gi.product = product.empty() ? leafOf(gi.dir) : product;
    ProductVersionInfo verInfo;
    const bool haveVer = readProductVersionInfo(gi.dir, &verInfo);
    if (haveVer && verInfo.hasVersion) gi.version = verInfo.version;
    gi.exeWriteTime = fileWriteTimeTicks(joinPath(gi.dir, kGameExe));
    gi.odyssey = isOdysseyProduct(gi.dir, gi.product, haveVer ? &verInfo : nullptr);
    gi.openvrDir = findOpenvrDir(gi.dir);
    return gi;
}

std::vector<GameInstall> deduplicateInstalls(const std::vector<GameInstall>& found) {
    std::vector<GameInstall> unique;
    std::set<std::wstring> seen;
    for (const GameInstall& gi : found) {
        if (!seen.insert(lower(gi.dir)).second) continue;
        unique.push_back(gi);
    }
    return unique;
}

struct InstallRankKey {
    bool odyssey = false;
    bool hasVersion = false;
    std::array<long long, 4> version{};
    unsigned long long exeWriteTime = 0;
};

InstallRankKey rankKeyOf(const GameInstall& gi) {
    InstallRankKey key;
    key.odyssey = gi.odyssey;
    std::vector<long long> parts;
    if (parseGameVersion(gi.version, &parts)) {
        key.hasVersion = true;
        for (size_t i = 0; i < parts.size() && i < key.version.size(); ++i)
            key.version[i] = parts[i];
    }
    key.exeWriteTime = gi.exeWriteTime;
    return key;
}

// A store told us where it put the game. Confirm it, and add every product
// folder underneath that really holds the executable.
//
// "Underneath" is one level of Products\ and no more. A recursive search of a
// Steam library would take minutes and could wander into somebody's backups.
void addFromRoot(const std::wstring& root, const std::wstring& source,
                 std::vector<GameInstall>* out) {
    if (root.empty()) return;
    const std::wstring clean = canonicalPath(root);

    if (gameDirLooksRight(clean)) {
        // The root IS a product folder: name it by its own leaf.
        out->push_back(makeGameInstall(clean, source, leafOf(clean)));
        return;
    }

    auto scanProducts = [&](const std::wstring& products) {
        if (!dirExists(products)) return;
        for (const std::wstring& p : subdirs(products)) {
            const std::wstring dir = joinPath(products, p);
            if (gameDirLooksRight(dir)) out->push_back(makeGameInstall(dir, source, p));
        }
    };

    if (lower(leafOf(clean)) == L"products") {
        scanProducts(clean);
        return;
    }

    // Store roots point at either the launcher folder or the game folder above
    // Products\. Both shapes appear in the wild, and Steam adds one more level
    // (the library, then "Elite Dangerous").
    const std::wstring candidates[] = {
        clean,
        joinPath(clean, L"Elite Dangerous"),
        joinPath(clean, L"EDLaunch"),
    };
    for (const std::wstring& c : candidates) {
        scanProducts(joinPath(c, L"Products"));
    }
}

// ---- Steam ---------------------------------------------------------------
//
// The library index, not a guessed path: people move Elite to whichever drive
// has room, and libraryfolders.vdf is where Steam records that.
void findSteam(std::vector<GameInstall>* out) {
    std::wstring steam = regString(HKEY_CURRENT_USER, L"Software\\Valve\\Steam", L"SteamPath", 0);
    if (steam.empty())
        steam = regString(HKEY_LOCAL_MACHINE, L"SOFTWARE\\Valve\\Steam", L"InstallPath",
                          KEY_WOW64_32KEY);
    if (steam.empty()) return;
    for (wchar_t& c : steam) {
        if (c == L'/') c = L'\\';
    }

    std::vector<std::wstring> libraries{steam};
    const std::string vdf = readTextFileImpl(joinPath(steam, L"steamapps\\libraryfolders.vdf"));
    // Deliberately not a VDF parser: every entry of interest is a "path" key
    // whose value is a quoted, backslash-escaped Windows path, and that is all
    // this needs to read. A wrong or stale entry costs nothing -- it simply
    // fails the executable check below.
    size_t p = 0;
    while ((p = vdf.find("\"path\"", p)) != std::string::npos) {
        const size_t open = vdf.find('"', p + 6);
        if (open == std::string::npos) break;
        const size_t close = vdf.find('"', open + 1);
        if (close == std::string::npos) break;
        std::string raw = vdf.substr(open + 1, close - open - 1);
        std::string unescaped;
        for (size_t i = 0; i < raw.size(); ++i) {
            if (raw[i] == '\\' && i + 1 < raw.size() && raw[i + 1] == '\\') ++i;
            unescaped += raw[i];
        }
        libraries.push_back(fromUtf8(unescaped));
        p = close + 1;
    }

    for (const std::wstring& lib : libraries) {
        if (lib.empty()) continue;
        addFromRoot(joinPath(lib, L"steamapps\\common\\Elite Dangerous"), L"Steam", out);
    }
}

// ---- Epic ----------------------------------------------------------------
//
// The executable check identifies Elite: a manifest's display name and the
// player's chosen folder name need not contain the game's name.
//
// Two generations of the store record the folder. The older one writes a
// .item file per install under ProgramData. The current one writes a
// transaction journal, installations.jsonl, under the AppDataPath it stores
// in the registry (com.epicgames.eglv2 when that value is absent).
void findEpic(std::vector<GameInstall>* out) {
    const std::wstring manifests =
        joinPath(env(L"ProgramData"), L"Epic\\EpicGamesLauncher\\Data\\Manifests");
    const std::vector<GameInstall> found = findEpicInstalls(manifests);
    out->insert(out->end(), found.begin(), found.end());

    std::wstring data = regString(HKEY_CURRENT_USER, L"Software\\Epic Games\\EpicGamesLauncher",
                                  L"AppDataPath", 0);
    if (data.empty()) {
        const std::wstring local = env(L"LOCALAPPDATA");
        if (!local.empty()) data = joinPath(local, L"com.epicgames.eglv2");
    }
    if (data.empty()) return;
    const std::vector<GameInstall> journal = findEpicJournal(joinPath(data, L"installations.jsonl"));
    out->insert(out->end(), journal.begin(), journal.end());
}

// ---- Frontier launcher ---------------------------------------------------
// The folders Frontier's launcher may be installed in. May hold empty strings and
// folders that do not exist; a caller probes each one.
std::vector<std::wstring> frontierInstallRoots() {
    std::vector<std::wstring> roots;

    // The uninstall registry, both views: whatever the launcher's installer
    // recorded is the authoritative answer for an install that moved.
    const wchar_t* uninstallRoots[] = {
        L"SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\Uninstall",
        L"SOFTWARE\\WOW6432Node\\Microsoft\\Windows\\CurrentVersion\\Uninstall",
    };
    for (const wchar_t* uroot : uninstallRoots) {
        HKEY key = nullptr;
        if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, uroot, 0, KEY_READ, &key) != ERROR_SUCCESS) continue;
        for (DWORD i = 0;; ++i) {
            wchar_t sub[512]{};
            DWORD len = 512;
            if (RegEnumKeyExW(key, i, sub, &len, nullptr, nullptr, nullptr, nullptr) !=
                ERROR_SUCCESS) {
                break;
            }
            const std::wstring path = std::wstring(uroot) + L"\\" + sub;
            const std::wstring name = lower(regString(HKEY_LOCAL_MACHINE, path.c_str(),
                                                      L"DisplayName", 0));
            if (name.find(L"elite dangerous") == std::wstring::npos &&
                name.find(L"frontier") == std::wstring::npos) {
                continue;
            }
            roots.push_back(regString(HKEY_LOCAL_MACHINE, path.c_str(), L"InstallLocation", 0));
        }
        RegCloseKey(key);
    }

    // And the places it has installed itself to by default, on every fixed
    // drive. Cheap: five directory probes per drive, no walking.
    const std::wstring progFiles86 = env(L"ProgramFiles(x86)");
    const std::wstring progFiles = env(L"ProgramFiles");
    if (!progFiles86.empty()) roots.push_back(joinPath(progFiles86, L"Frontier"));
    if (!progFiles.empty()) roots.push_back(joinPath(progFiles, L"Frontier"));

    const DWORD drives = GetLogicalDrives();
    for (int i = 0; i < 26; ++i) {
        if (!(drives & (1u << i))) continue;
        wchar_t root[4] = {static_cast<wchar_t>(L'A' + i), L':', L'\\', 0};
        if (GetDriveTypeW(root) != DRIVE_FIXED) continue;
        const std::wstring d(root);
        roots.push_back(d + L"Frontier");
        roots.push_back(d + L"Games\\Frontier");
        roots.push_back(d + L"EDLaunch");
        roots.push_back(d + L"Games\\EDLaunch");
        roots.push_back(d + L"Program Files (x86)\\Frontier");
    }
    return roots;
}

void findFrontier(std::vector<GameInstall>* out) {
    // Where the launcher itself keeps Products these days.
    addFromRoot(joinPath(env(L"LOCALAPPDATA"), L"Frontier_Developments"), L"Frontier launcher", out);
    for (const std::wstring& r : frontierInstallRoots()) addFromRoot(r, L"Frontier launcher", out);
}

// ---- who is running ------------------------------------------------------

// The full path of a running process's executable, or nothing.
//
// PROCESS_QUERY_LIMITED_INFORMATION is the right to ask for: it is granted
// across integrity levels, where the older PROCESS_QUERY_INFORMATION is
// refused for anything running higher than the asker -- and a game launched by
// a Steam that runs elevated, beside an installer that does not, is exactly
// that shape. When it is refused anyway the caller reads the silence as the
// dangerous answer, which is the whole reason this can return nothing.
std::wstring processImagePath(DWORD pid) {
    HANDLE proc = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!proc) return std::wstring();
    wchar_t buf[1024]{};
    DWORD chars = 1024;
    const BOOL ok = QueryFullProcessImageNameW(proc, 0, buf, &chars);
    CloseHandle(proc);
    if (!ok || chars == 0 || chars >= 1024) return std::wstring();
    return std::wstring(buf, chars);
}

// The folder a path names a file in. A path with nothing above it but a drive
// keeps its separator: "C:" on its own means the current directory on C:,
// which is not the folder anybody asked about.
std::wstring parentOf(const std::wstring& path) {
    const size_t slash = path.find_last_of(L"\\/");
    if (slash == std::wstring::npos) return std::wstring();
    if (slash == 2 && path[1] == L':') return path.substr(0, 3);
    return path.substr(0, slash);
}

// The same folder, however each side spelled it: case, trailing separators and
// a "." or ".." on the way are differences Windows does not have.
//
// What this does not undo is a junction or an 8.3 short name -- two routes to
// one folder still read as two folders. Both sides of every comparison here
// come from a store's own record of where it put the game, or from the folder
// the user picked, and neither arrives in those shapes.
bool sameDir(const std::wstring& a, const std::wstring& b) {
    if (a.empty() || b.empty()) return false;
    return _wcsicmp(canonicalPath(a).c_str(), canonicalPath(b).c_str()) == 0;
}

}  // namespace

std::string toUtf8(const std::wstring& s) {
    if (s.empty()) return std::string();
    const int need = WideCharToMultiByte(CP_UTF8, 0, s.c_str(), static_cast<int>(s.size()), nullptr,
                                         0, nullptr, nullptr);
    if (need <= 0) return std::string();
    std::string out(static_cast<size_t>(need), '\0');
    WideCharToMultiByte(CP_UTF8, 0, s.c_str(), static_cast<int>(s.size()), &out[0], need, nullptr,
                        nullptr);
    return out;
}

std::wstring fromUtf8(const std::string& s) {
    if (s.empty()) return std::wstring();
    const int need =
        MultiByteToWideChar(CP_UTF8, 0, s.c_str(), static_cast<int>(s.size()), nullptr, 0);
    if (need <= 0) return std::wstring();
    std::wstring out(static_cast<size_t>(need), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.c_str(), static_cast<int>(s.size()), &out[0], need);
    return out;
}

std::string readTextFile(const std::wstring& path, size_t limit) {
    return readTextFileImpl(path, limit);
}

std::wstring leafOf(const std::wstring& path) {
    const size_t slash = path.find_last_of(L"\\/");
    return slash == std::wstring::npos ? path : path.substr(slash + 1);
}

std::wstring joinPath(const std::wstring& dir, const std::wstring& leaf) {
    if (dir.empty()) return leaf;
    if (leaf.empty()) return dir;
    std::wstring out = dir;
    if (out.back() != L'\\' && out.back() != L'/') out += L'\\';
    out += leaf;
    return out;
}

bool fileExists(const std::wstring& path) {
    const DWORD a = GetFileAttributesW(path.c_str());
    return a != INVALID_FILE_ATTRIBUTES && !(a & FILE_ATTRIBUTE_DIRECTORY);
}

bool dirExists(const std::wstring& path) {
    const DWORD a = GetFileAttributesW(path.c_str());
    return a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY);
}

std::wstring canonicalPath(const std::wstring& path) {
    wchar_t buf[1024]{};
    const DWORD n = GetFullPathNameW(path.c_str(), 1024, buf, nullptr);
    std::wstring out = (n > 0 && n < 1024) ? std::wstring(buf, n) : path;
    while (out.size() > 3 && (out.back() == L'\\' || out.back() == L'/')) out.pop_back();
    return out;
}

// Whether a resolved target stays inside its root: the normalised full path is under the root, and no component between the root and
// the file that exists now is a reparse point (a junction or a symbolic link), which would carry the write somewhere else. The root
// itself may be a junction, as a game folder under a library link always could be.
bool targetStaysInside(const std::wstring& root, const std::wstring& path) {
    auto full = [](const std::wstring& in) {
        wchar_t buffer[32768];
        const DWORD n = GetFullPathNameW(in.c_str(), static_cast<DWORD>(sizeof(buffer) / sizeof(buffer[0])), buffer, nullptr);
        return (n == 0 || n >= sizeof(buffer) / sizeof(buffer[0])) ? std::wstring() : std::wstring(buffer, n);
    };
    std::wstring r = full(root);
    const std::wstring f = full(path);
    if (r.empty() || f.empty()) return false;
    while (r.size() > 1 && (r.back() == L'\\' || r.back() == L'/')) r.pop_back();
    if (f.size() <= r.size() + 1 || _wcsnicmp(f.c_str(), r.c_str(), r.size()) != 0 || f[r.size()] != L'\\') return false;
    // Every directory strictly between the root and the file.
    size_t at = r.size();
    for (;;) {
        const size_t slash = f.find(L'\\', at + 1);
        if (slash == std::wstring::npos) break;
        const DWORD attributes = GetFileAttributesW(f.substr(0, slash).c_str());
        if (attributes == INVALID_FILE_ATTRIBUTES) break;   // nothing below here exists yet
        if (attributes & FILE_ATTRIBUTE_REPARSE_POINT) return false;
        at = slash;
    }
    return true;
}

bool gameDirLooksRight(const std::wstring& dir) {
    return !dir.empty() && fileExists(joinPath(dir, kGameExe));
}

std::wstring findOpenvrDir(const std::wstring& gameDir) {
    // Both layouts are in the field, and a previous install leaves the renamed
    // original as the only openvr file in the folder -- so the search goes by
    // FILE, not by folder name, and accepts either name.
    const std::wstring candidates[] = {
        joinPath(gameDir, L"Openvr\\win64"),
        joinPath(gameDir, L"Openvr"),
        gameDir,
    };
    for (const std::wstring& c : candidates) {
        if (!dirExists(c)) continue;
        if (fileExists(joinPath(c, L"openvr_api.dll")) ||
            fileExists(joinPath(c, L"openvr_api_orig.dll"))) {
            return c;
        }
    }
    return std::wstring();
}

bool readProductVersionInfo(const std::wstring& productDir, ProductVersionInfo* out) {
    if (productDir.empty() || !out) return false;
    std::string bytes = readTextFileImpl(joinPath(productDir, L"VersionInfo.txt"), 1u << 20);
    if (bytes.empty()) return false;
    if (bytes.compare(0, 3, "\xEF\xBB\xBF") == 0) bytes.erase(0, 3);
    JsonValue json;
    if (!parseJson(bytes, &json, nullptr) || !json.isObject()) return false;

    ProductVersionInfo parsed;
    if (const JsonValue* version = json.findNoCase("Version"); version && version->isString()) {
        parsed.version = version->text;
        parsed.hasVersion = true;
    }
    if (const JsonValue* exe = json.findNoCase("executable"); exe && exe->isString()) {
        parsed.executable = exe->text;
        parsed.hasExecutable = true;
    }
    if (const JsonValue* name = json.findNoCase("name"); name && name->isString()) {
        parsed.name = name->text;
        parsed.hasName = true;
    }
    if (!parsed.hasName && !parsed.hasVersion && !parsed.hasExecutable) return false;

    // This file writes booleans as strings as well: its useWatchDog64 is "true".
    const JsonValue* aware = json.findNoCase("steamaware");
    if (aware && aware->type == JsonValue::Type::Bool) parsed.steamAware = aware->boolean;
    else if (aware && aware->isString()) parsed.steamAware = _stricmp(aware->text.c_str(), "false") != 0;
    const JsonValue* offline = json.findNoCase("offline");
    parsed.offline = offline && offline->type == JsonValue::Type::Bool && offline->boolean;
    *out = std::move(parsed);
    return true;
}

bool parseGameVersion(const std::string& text, std::vector<long long>* parts) {
    if (!parts) return false;
    parts->clear();
    if (text.empty()) return false;
    size_t start = 0;
    for (;;) {
        const size_t end = text.find('.', start);
        const std::string piece =
            text.substr(start, end == std::string::npos ? std::string::npos : end - start);
        if (piece.empty() || piece.size() > 9) return false;
        long long value = 0;
        for (char c : piece) {
            if (c < '0' || c > '9') return false;
            value = value * 10 + (c - '0');
        }
        parts->push_back(value);
        if (end == std::string::npos) break;
        start = end + 1;
    }
    return parts->size() >= 2 && parts->size() <= 4;
}

bool installRanksBefore(const GameInstall& a, const GameInstall& b) {
    const InstallRankKey ka = rankKeyOf(a);
    const InstallRankKey kb = rankKeyOf(b);
    if (ka.odyssey != kb.odyssey) return ka.odyssey;
    if (ka.hasVersion != kb.hasVersion) return ka.hasVersion;
    if (ka.hasVersion && ka.version != kb.version) return ka.version > kb.version;
    if (ka.exeWriteTime != kb.exeWriteTime) return ka.exeWriteTime > kb.exeWriteTime;
    return false;
}

void rankInstalls(std::vector<GameInstall>* installs) {
    if (!installs || installs->size() < 2) return;
    std::stable_sort(installs->begin(), installs->end(), installRanksBefore);
}

std::vector<GameInstall> findInstallsUnder(const std::wstring& root, const std::wstring& source,
                                           bool (*isLegacyExe)(const std::wstring&),
                                           bool keepLegacyWhenOnly) {
    if (root.empty()) return {};
    std::vector<GameInstall> found;
    addFromRoot(root, source, &found);
    std::vector<GameInstall> unique = deduplicateInstalls(found);
    if (unique.empty()) return {};
    bool (*legacyCheck)(const std::wstring&) = isLegacyExe ? isLegacyExe : eliteExeIsLegacy;
    std::vector<GameInstall> supported = withoutLegacyInstalls(unique, legacyCheck);
    if (!supported.empty()) {
        rankInstalls(&supported);
        return supported;
    }
    if (!keepLegacyWhenOnly) return {};
    rankInstalls(&unique);
    return unique;
}

std::wstring selectProductDir(const std::wstring& root,
                              bool (*isLegacyExe)(const std::wstring&)) {
    const std::vector<GameInstall> found =
        findInstallsUnder(root, std::wstring(), isLegacyExe, true);
    return found.empty() ? std::wstring() : found.front().dir;
}

std::vector<GameInstall> siblingProductInstalls(const std::wstring& gameDir,
                                                bool (*isLegacyExe)(const std::wstring&)) {
    if (gameDir.empty()) return {};
    const std::wstring clean = canonicalPath(gameDir);
    const std::wstring parent = parentOf(clean);
    if (parent.empty() || lower(leafOf(parent)) != L"products" || !dirExists(parent))
        return {};
    bool (*legacyCheck)(const std::wstring&) = isLegacyExe ? isLegacyExe : eliteExeIsLegacy;
    std::vector<GameInstall> found;
    for (const std::wstring& p : subdirs(parent)) {
        const std::wstring dir = joinPath(parent, p);
        if (sameDir(dir, clean) || !gameDirLooksRight(dir)) continue;
        found.push_back(makeGameInstall(dir, std::wstring(), p));
    }
    std::vector<GameInstall> supported =
        withoutLegacyInstalls(deduplicateInstalls(found), legacyCheck);
    rankInstalls(&supported);
    return supported;
}

bool describeDir(const std::wstring& dir, const std::wstring& source, GameInstall* out) {
    return describeDirWithInstalls(dir, source, findInstalls(), out);
}

bool describeDirWithInstalls(const std::wstring& dir, const std::wstring& source,
                             const std::vector<GameInstall>& installs, GameInstall* out) {
    if (dir.empty() || !out) return false;
    const std::vector<GameInstall> found = findInstallsUnder(dir, source, nullptr, true);
    if (found.empty()) return false;
    *out = found.front();
    for (const GameInstall& install : installs) {
        if (!sameDir(install.dir, out->dir) || install.source.empty()) continue;
        out->source = install.source;
        break;
    }
    return true;
}

std::vector<GameInstall> findEpicInstalls(const std::wstring& manifestDir) {
    std::vector<GameInstall> found;
    for (const std::wstring& name : filesMatching(manifestDir, L"*.item")) {
        std::string text = readTextFileImpl(joinPath(manifestDir, name), 1u << 20);
        // The previous reader accepted BOM-prefixed manifests. Keep that file
        // encoding tolerance here while the shared parser checks the JSON body.
        if (text.compare(0, 3, "\xef\xbb\xbf") == 0) text.erase(0, 3);
        JsonValue manifest;
        if (!parseJson(text, &manifest, nullptr)) continue;
        const JsonValue* location = manifest.find("InstallLocation");
        if (!location || !location->isString() || location->text.empty()) continue;
        addFromRoot(fromUtf8(location->text), L"Epic", &found);
    }
    std::vector<GameInstall> unique = deduplicateInstalls(found);
    rankInstalls(&unique);
    return unique;
}

namespace {

// One non-empty line of a journal, with a trailing CR removed. Blank lines are
// not lines: a writer may end the file with a newline.
std::vector<std::string> journalLines(std::string text) {
    if (text.compare(0, 3, "\xef\xbb\xbf") == 0) text.erase(0, 3);
    std::vector<std::string> lines;
    std::string line;
    auto push = [&]() {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (!line.empty()) lines.push_back(line);
        line.clear();
    };
    for (char c : text) {
        if (c == '\n') push();
        else line.push_back(c);
    }
    push();
    return lines;
}

}  // namespace

std::vector<GameInstall> findEpicJournal(const std::wstring& journalPath) {
    const std::string text = readTextFileImpl(journalPath);
    if (text.empty()) return {};
    const std::vector<std::string> lines = journalLines(text);
    if (lines.empty()) return {};

    // The first object is the log header, not an install. A later launcher
    // that changes the version is left unread rather than guessed at.
    JsonValue header;
    if (!parseJson(lines[0], &header, nullptr) || !header.isObject() || header.find("installationId"))
        return {};
    const JsonValue* version = header.find("version");
    if (!version || !version->isInt() || version->integer != 1) return {};

    // Each line is a whole snapshot of one installation. The last line for an
    // id wins, including a deletion. A line that is not that shape abandons
    // the file: applying the prefix of a torn log would resurrect a removed
    // install.
    struct Snapshot {
        std::string id;
        std::string dir;  // empty when this snapshot is not a Windows install to offer
    };
    std::vector<Snapshot> current;
    for (size_t i = 1; i < lines.size(); ++i) {
        JsonValue row;
        if (!parseJson(lines[i], &row, nullptr) || !row.isObject()) return {};
        const JsonValue* id = row.find("installationId");
        if (!id || !id->isString() || id->text.empty() || id->text.find('\0') != std::string::npos)
            return {};
        const JsonValue* deleted = row.find("deleted");
        if (deleted && deleted->type != JsonValue::Type::Bool) return {};

        std::string dir;
        const bool gone = deleted && deleted->boolean;
        if (!gone) {
            const JsonValue* complete = row.find("complete");
            const JsonValue* platform = row.find("platform");
            const JsonValue* location = row.find("dir");
            if (complete && complete->type == JsonValue::Type::Bool && complete->boolean &&
                platform && platform->isString() && platform->text == "Windows" &&
                location && location->isString() && !location->text.empty()) {
                dir = location->text;
            }
        }
        bool replaced = false;
        for (Snapshot& snap : current) {
            if (snap.id != id->text) continue;
            snap.dir = dir;
            replaced = true;
            break;
        }
        if (!replaced) current.push_back(Snapshot{id->text, dir});
    }

    std::vector<GameInstall> found;
    for (const Snapshot& snap : current) {
        if (!snap.dir.empty()) addFromRoot(fromUtf8(snap.dir), L"Epic", &found);
    }
    std::vector<GameInstall> unique = deduplicateInstalls(found);
    rankInstalls(&unique);
    return unique;
}

GameRunState runStateOfSnapshot(void* snapshot, const wchar_t* exeName, const std::wstring& dir) {
    HANDLE snap = static_cast<HANDLE>(snapshot);
    // This used to return NotRunning: a snapshot that could not be taken read as
    // a machine with no game on it, and the installer went on to replace files
    // the game had open. Not knowing is not the same answer as "stopped", and
    // the caller is told which it got.
    if (snap == nullptr || snap == INVALID_HANDLE_VALUE) return GameRunState::Unknown;

    PROCESSENTRY32W pe{};
    pe.dwSize = sizeof(pe);
    GameRunState state = GameRunState::NotRunning;
    bool listed = false;  // the list was read to its end, or the answer no longer depends on the rest
    if (Process32FirstW(snap, &pe)) {
        do {
            if (_wcsicmp(pe.szExeFile, exeName) != 0) continue;

            // The name matched, which is where this used to stop. Every
            // install on the machine carries the same one; only the folder a
            // running copy was launched from has its files held open.
            const std::wstring image = processImagePath(pe.th32ProcessID);

            // A process that cannot be read is not a process that can be
            // cleared -- it could be this very folder's, started elevated or
            // already on its way out -- and a caller with no folder to compare
            // against has asked the older question. Both read as the refusal,
            // because a refusal is the direction somebody can recover from.
            if (image.empty() || dir.empty() || sameDir(parentOf(image), dir)) {
                state = GameRunState::ThisFolder;
                listed = true;
                break;  // nothing a later process says softens this
            }
            state = GameRunState::OtherFolder;
        } while (Process32NextW(snap, &pe));
        // Read straight after the loop that ended it: ERROR_NO_MORE_FILES is the
        // list running out; anything else is the list failing part-way, and a
        // process in the part not read could be the game.
        if (!listed) listed = GetLastError() == ERROR_NO_MORE_FILES;
    }
    CloseHandle(snap);
    return listed ? state : GameRunState::Unknown;
}

GameRunState runStateOf(const wchar_t* exeName, const std::wstring& dir) {
    return runStateOfSnapshot(CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0), exeName, dir);
}

GameRunState gameRunState(const std::wstring& gameDir) { return runStateOf(kGameExe, gameDir); }

std::vector<std::wstring> frontierLauncherRoots() { return frontierInstallRoots(); }

std::vector<GameInstall> withoutLegacyInstalls(const std::vector<GameInstall>& installs, bool (*isLegacyExe)(const std::wstring&)) {
    std::vector<GameInstall> kept;
    for (const GameInstall& gi : installs) {
        if (!isLegacyExe(joinPath(gi.dir, kGameExe))) kept.push_back(gi);
    }
    return kept;
}

const char* onlyLegacyInstallsText() {
    // The planner's words for the same refusal, so Browse and the scan say one thing.
    return "The only Elite Dangerous install found is Elite Dangerous (Horizons), not Elite Dangerous: Odyssey. "
           "ED-UP supports Odyssey only; no ED-UP build supports that game.";
}

std::vector<GameInstall> findInstalls(size_t* legacyLeftOut) {
    std::vector<GameInstall> found;
    findSteam(&found);
    findEpic(&found);
    findFrontier(&found);

    // One install can be reachable through more than one store record (an Epic
    // manifest and the uninstall registry can name the same folder). Keep the
    // first, which is the more specific source.
    std::vector<GameInstall> unique = deduplicateInstalls(found);
    std::vector<GameInstall> supported = withoutLegacyInstalls(unique, eliteExeIsLegacy);
    if (legacyLeftOut) *legacyLeftOut = unique.size() - supported.size();
    rankInstalls(&supported);
    return supported;
}

bool nvidiaAdapterPresent(std::wstring* name) {
    // DXGI rather than WMI or the registry: it is the same enumeration the
    // game's D3D11 device comes from, it needs no COM apartment, and a
    // software adapter (the render-only "Basic Render Driver") is flagged as
    // such rather than passing for a card. 0x10DE is NVIDIA's PCI vendor id.
    IDXGIFactory1* factory = nullptr;
    if (FAILED(CreateDXGIFactory1(__uuidof(IDXGIFactory1), reinterpret_cast<void**>(&factory))) ||
        !factory) {
        return false;
    }
    bool found = false;
    for (UINT i = 0; !found; ++i) {
        IDXGIAdapter1* adapter = nullptr;
        if (factory->EnumAdapters1(i, &adapter) != S_OK || !adapter) break;
        DXGI_ADAPTER_DESC1 desc{};
        if (SUCCEEDED(adapter->GetDesc1(&desc)) && !(desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) &&
            desc.VendorId == 0x10DE) {
            found = true;
            if (name) *name = desc.Description;
        }
        adapter->Release();
    }
    factory->Release();
    return found;
}

}  // namespace edvr::installer
