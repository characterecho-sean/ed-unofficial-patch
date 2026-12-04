#include "vr_headset.h"

#include <windows.h>
#include <shlobj.h>
#include <tlhelp32.h>

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cwctype>
#include <utility>

#include "app.h"
#include "detect.h"
#include "launcher_state.h"
#include "logbundle.h"
#include "probe.h"
#include "update_cache.h"
#include "update_json.h"
#include "update_keys.h"
#include "update_manifest.h"
#include "update_util.h"

namespace edvr::installer {
namespace {

std::wstring toLowerW(std::wstring s) {
    for (wchar_t& c : s) c = static_cast<wchar_t>(std::towlower(c));
    return s;
}

std::string toLowerA(std::string s) {
    for (char& c : s) {
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    }
    return s;
}

bool containsW(const std::wstring& haystack, const wchar_t* needle) {
    return haystack.find(needle) != std::wstring::npos;
}

bool isKnownVrServiceProcess(const std::string& lowerProc) {
    // VirtualDesktop.Service.exe runs automatically at boot whenever Virtual Desktop is installed,
    // even when using a wired SteamVR headset; only VirtualDesktop.Streamer.exe signals an active
    // Virtual Desktop session.
    static const char* const kKnown[] = {
        "vrserver.exe", "vrmonitor.exe", "vrcompositor.exe", "vrserver", "vrmonitor",
        "ovrserver_x64.exe", "oculusclient.exe", "metaquestlink.exe",
        "virtualdesktop.streamer.exe",
        "alvr_dashboard.exe", "alvr_launcher.exe", "alvr_dashboard", "alvr_launcher",
        "pi_server.exe", "pimaxclient.exe", "pimaxplay.exe", "piservice.exe", "piservice_launcher.exe",
        "mixedrealityportal.exe", "holoshellapp.exe",
        "varjobase.exe", "varjoserver.exe",
        "viveconsole.exe", "vivehub.exe", "viveruntime.exe",
        "wivrn-server", "wivrn-ipc", "monado-service", "monado-ipc", "envision",
    };
    for (const char* name : kKnown) {
        if (lowerProc == name) return true;
    }
    return false;
}

bool isEliteGameProcess(const std::string& lowerProc) {
    // Linux /proc/<pid>/comm truncates process names to 15 chars ("elitedangerous6").
    return lowerProc == "elitedangerous64.exe" || lowerProc == "elitedangerous6";
}

std::wstring trimW(const std::wstring& s) {
    size_t a = 0;
    while (a < s.size() && std::iswspace(s[a])) ++a;
    size_t b = s.size();
    while (b > a && std::iswspace(s[b - 1])) --b;
    return s.substr(a, b - a);
}

std::string trimA(const std::string& s) {
    size_t a = 0;
    while (a < s.size() && (s[a] == ' ' || s[a] == '\t' || s[a] == '\r' || s[a] == '\n')) ++a;
    size_t b = s.size();
    while (b > a && (s[b - 1] == ' ' || s[b - 1] == '\t' || s[b - 1] == '\r' || s[b - 1] == '\n')) --b;
    return s.substr(a, b - a);
}

std::wstring dirOfPath(const std::wstring& path) {
    const size_t slash = path.find_last_of(L"\\/");
    return slash == std::wstring::npos ? std::wstring() : path.substr(0, slash);
}

std::wstring stemOfPath(const std::wstring& path) {
    const size_t slash = path.find_last_of(L"\\/");
    std::wstring base = slash == std::wstring::npos ? path : path.substr(slash + 1);
    const size_t dot = base.find_last_of(L'.');
    if (dot != std::wstring::npos && dot > 0) base.resize(dot);
    return base;
}

bool isAbsolutePathW(const std::wstring& p) {
    if (p.size() >= 2 && p[1] == L':') return true;
    if (!p.empty() && (p[0] == L'\\' || p[0] == L'/')) return true;
    return false;
}

bool hasPathSeparatorW(const std::wstring& p) {
    return p.find_first_of(L"\\/") != std::wstring::npos;
}

std::wstring normalizeWinePosixPath(const std::wstring& path, bool underWine) {
    if (underWine && !path.empty() && path[0] == L'/') {
        std::wstring mapped = L"Z:";
        for (wchar_t c : path) mapped.push_back(c == L'/' ? L'\\' : c);
        return mapped;
    }
    return path;
}

std::string stripUtf8Bom(std::string s) {
    if (s.size() >= 3 && static_cast<unsigned char>(s[0]) == 0xEF &&
        static_cast<unsigned char>(s[1]) == 0xBB && static_cast<unsigned char>(s[2]) == 0xBF) {
        s.erase(0, 3);
    }
    return s;
}

bool readUtf8TextFile(const std::wstring& path, std::string* out) {
    if (!out || path.empty()) return false;
    std::string buf;
    if (!readFileBytes(path, &buf, 4ull << 20, nullptr) || buf.empty()) return false;
    *out = stripUtf8Bom(std::move(buf));
    return true;
}

// Linux procfs entries such as /proc/<pid>/comm report 0 bytes to GetFileSizeEx
// even though ReadFile returns the process name. Read directly into a small
// bounded buffer without relying on file size.
bool readSmallProcText(const std::wstring& path, std::string* out) {
    if (!out || path.empty()) return false;
    HANDLE file = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
                              nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) return false;
    char buf[256]{};
    DWORD got = 0;
    const BOOL ok = ReadFile(file, buf, static_cast<DWORD>(sizeof(buf) - 1), &got, nullptr);
    CloseHandle(file);
    if (!ok || got == 0) return false;
    out->assign(buf, got);
    return true;
}

std::wstring currentModulePath() {
    wchar_t buf[MAX_PATH * 4]{};
    const DWORD cap = static_cast<DWORD>(sizeof(buf) / sizeof(buf[0]));
    const DWORD n = GetModuleFileNameW(nullptr, buf, cap);
    return (n > 0 && n < cap) ? std::wstring(buf, n) : std::wstring();
}

std::wstring resolveOpenvrDirForGame(const std::wstring& gameDir) {
    if (gameDir.empty()) return {};
    std::wstring dir = findOpenvrDir(gameDir);
    if (!dir.empty()) return dir;
    return joinPath(gameDir, L"Openvr\\win64");
}

std::wstring localAppDataDir() {
    PWSTR known = nullptr;
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_LocalAppData, 0, nullptr, &known)) && known) {
        std::wstring out(known);
        CoTaskMemFree(known);
        if (!out.empty()) return out;
    }
    wchar_t buf[2048]{};
    const DWORD n = GetEnvironmentVariableW(L"LOCALAPPDATA", buf, static_cast<DWORD>(sizeof(buf) / sizeof(buf[0])));
    return (n > 0 && n < sizeof(buf) / sizeof(buf[0])) ? trimW(std::wstring(buf, n)) : std::wstring();
}

std::wstring readRegString(HKEY root, const wchar_t* subkey, const wchar_t* valueName) {
    HKEY key = nullptr;
    if (RegOpenKeyExW(root, subkey, 0, KEY_READ, &key) != ERROR_SUCCESS) return {};
    DWORD type = 0;
    DWORD bytes = 0;
    if (RegQueryValueExW(key, valueName, nullptr, &type, nullptr, &bytes) != ERROR_SUCCESS ||
        (type != REG_SZ && type != REG_EXPAND_SZ) || bytes == 0 || bytes > 32768) {
        RegCloseKey(key);
        return {};
    }
    std::wstring buf(bytes / sizeof(wchar_t) + 1, L'\0');
    if (RegQueryValueExW(key, valueName, nullptr, &type, reinterpret_cast<BYTE*>(&buf[0]), &bytes) != ERROR_SUCCESS) {
        RegCloseKey(key);
        return {};
    }
    RegCloseKey(key);
    while (!buf.empty() && buf.back() == L'\0') buf.pop_back();
    if (type == REG_EXPAND_SZ && !buf.empty()) {
        wchar_t expanded[1024]{};
        const DWORD n = ExpandEnvironmentStringsW(buf.c_str(), expanded, 1024);
        if (n > 0 && n < 1024) return trimW(std::wstring(expanded));
    }
    return trimW(buf);
}

std::vector<std::wstring> readAvailableOpenXrRuntimes() {
    std::vector<std::wstring> out;
    const HKEY roots[] = {HKEY_LOCAL_MACHINE, HKEY_CURRENT_USER};
    for (HKEY root : roots) {
        HKEY key = nullptr;
        if (RegOpenKeyExW(root, L"SOFTWARE\\Khronos\\OpenXR\\1\\AvailableRuntimes", 0, KEY_READ, &key) !=
            ERROR_SUCCESS) {
            continue;
        }
        for (DWORD idx = 0; idx < 64; ++idx) {
            wchar_t name[1024]{};
            DWORD nameLen = 1024;
            DWORD type = 0;
            DWORD disabled = 0;
            DWORD dataLen = sizeof(disabled);
            const LSTATUS st = RegEnumValueW(key, idx, name, &nameLen, nullptr, &type,
                                             reinterpret_cast<BYTE*>(&disabled), &dataLen);
            if (st == ERROR_NO_MORE_ITEMS) break;
            if (st != ERROR_SUCCESS) continue;
            if (type == REG_DWORD && disabled != 0) continue;  // Khronos spec: non-zero disables entry
            std::wstring path(name, nameLen);
            const bool dup = std::any_of(out.begin(), out.end(),
                                         [&](const std::wstring& existing) { return samePath(existing, path); });
            if (!path.empty() && !dup) {
                out.push_back(std::move(path));
            }
        }
        RegCloseKey(key);
    }
    return out;
}

bool hasProcess(const std::vector<std::string>& lowerProcs, const char* name) {
    return std::find(lowerProcs.begin(), lowerProcs.end(), name) != lowerProcs.end();
}

std::vector<std::string> snapshotRunningProcesses(bool underWine, bool* snapshotOk) {
    if (snapshotOk) *snapshotOk = false;
    std::vector<std::string> out;
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap != INVALID_HANDLE_VALUE) {
        PROCESSENTRY32W entry{};
        entry.dwSize = sizeof(entry);
        // Mirror detect.cpp runStateOfSnapshot: only mark the snapshot trustworthy if enumeration
        // started cleanly and reached ERROR_NO_MORE_FILES (fail closed on partial/truncated scans).
        SetLastError(ERROR_SUCCESS);
        if (Process32FirstW(snap, &entry)) {
            for (;;) {
                std::string narrow;
                for (const wchar_t* p = entry.szExeFile; *p; ++p) {
                    const wchar_t ch = *p;
                    narrow.push_back(ch < 128 ? static_cast<char>(ch) : '?');
                }
                narrow = toLowerA(std::move(narrow));
                if (!narrow.empty() && std::find(out.begin(), out.end(), narrow) == out.end()) {
                    out.push_back(std::move(narrow));
                }
                SetLastError(ERROR_SUCCESS);
                if (!Process32NextW(snap, &entry)) {
                    if (GetLastError() == ERROR_NO_MORE_FILES && snapshotOk) *snapshotOk = true;
                    break;
                }
            }
        }
        CloseHandle(snap);
    }

    // Under Wine/Proton, native Linux OpenXR servers live in host /proc/<pid>/comm.
    if (underWine) {
        WIN32_FIND_DATAW fd{};
        HANDLE h = FindFirstFileW(L"Z:\\proc\\*", &fd);
        if (h != INVALID_HANDLE_VALUE) {
            int scanned = 0;
            do {
                if (++scanned > 4096) break;
                if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) continue;
                bool digits = fd.cFileName[0] != L'\0';
                for (const wchar_t* p = fd.cFileName; *p; ++p) {
                    if (*p < L'0' || *p > L'9') {
                        digits = false;
                        break;
                    }
                }
                if (!digits) continue;
                std::string comm;
                if (!readSmallProcText(std::wstring(L"Z:\\proc\\") + fd.cFileName + L"\\comm", &comm)) continue;
                while (!comm.empty() && (comm.back() == '\n' || comm.back() == '\r')) comm.pop_back();
                comm = toLowerA(std::move(comm));
                if ((isKnownVrServiceProcess(comm) || isEliteGameProcess(comm)) &&
                    std::find(out.begin(), out.end(), comm) == out.end()) {
                    out.push_back(std::move(comm));
                }
            } while (FindNextFileW(h, &fd));
            FindClose(h);
        }
    }
    return out;
}

// Dynamic SetupAPI scan for USB-connected VR headsets (zero link dependency on setupapi.lib).
UsbHeadsetMatch scanUsbVrHeadsets() {
    HMODULE mod = LoadLibraryExW(L"setupapi.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (!mod) return {};

    struct DevInfoData {
        DWORD cbSize;
        GUID classGuid;
        DWORD devInst;
        ULONG_PTR reserved;
    };
    using FnGetClassDevsW = HANDLE(WINAPI*)(const GUID*, PCWSTR, HWND, DWORD);
    using FnEnumDeviceInfo = BOOL(WINAPI*)(HANDLE, DWORD, DevInfoData*);
    using FnGetDeviceInstanceIdW = BOOL(WINAPI*)(HANDLE, DevInfoData*, PWSTR, DWORD, PDWORD);
    using FnGetDeviceRegPropW = BOOL(WINAPI*)(HANDLE, DevInfoData*, DWORD, PDWORD, PBYTE, DWORD, PDWORD);
    using FnDestroyDeviceInfoList = BOOL(WINAPI*)(HANDLE);

    auto fnGetDevs = reinterpret_cast<FnGetClassDevsW>(GetProcAddress(mod, "SetupDiGetClassDevsW"));
    auto fnEnum = reinterpret_cast<FnEnumDeviceInfo>(GetProcAddress(mod, "SetupDiEnumDeviceInfo"));
    auto fnInstId = reinterpret_cast<FnGetDeviceInstanceIdW>(GetProcAddress(mod, "SetupDiGetDeviceInstanceIdW"));
    auto fnRegProp = reinterpret_cast<FnGetDeviceRegPropW>(GetProcAddress(mod, "SetupDiGetDeviceRegistryPropertyW"));
    auto fnDestroy = reinterpret_cast<FnDestroyDeviceInfoList>(GetProcAddress(mod, "SetupDiDestroyDeviceInfoList"));
    if (!fnGetDevs || !fnEnum || !fnInstId || !fnDestroy) {
        FreeLibrary(mod);
        return {};
    }

    constexpr DWORD kDigcfPresent = 0x00000002;
    constexpr DWORD kDigcfAllClasses = 0x00000004;
    constexpr DWORD kSpdrpDeviceDesc = 0x00000000;
    constexpr DWORD kSpdrpFriendlyName = 0x0000000C;

    UsbHeadsetMatch best;
    HANDLE devs = fnGetDevs(nullptr, L"USB", nullptr, kDigcfPresent | kDigcfAllClasses);
    if (devs != INVALID_HANDLE_VALUE) {
        DevInfoData dev{};
        dev.cbSize = sizeof(dev);
        for (DWORD idx = 0; fnEnum(devs, idx, &dev); ++idx) {
            wchar_t idBuf[512]{};
            if (!fnInstId(devs, &dev, idBuf, 512, nullptr)) continue;
            std::wstring desc;
            if (fnRegProp) {
                wchar_t propBuf[256]{};
                DWORD propType = 0;
                if (fnRegProp(devs, &dev, kSpdrpFriendlyName, &propType, reinterpret_cast<PBYTE>(propBuf),
                              sizeof(propBuf) - sizeof(wchar_t), nullptr) &&
                    propType == REG_SZ) {
                    desc = propBuf;
                } else if (fnRegProp(devs, &dev, kSpdrpDeviceDesc, &propType, reinterpret_cast<PBYTE>(propBuf),
                                     sizeof(propBuf) - sizeof(wchar_t), nullptr) &&
                           propType == REG_SZ) {
                    desc = propBuf;
                }
            }
            UsbHeadsetMatch hit = identifyUsbVrHeadset(idBuf, desc);
            if (!hit.name.empty()) {
                best = std::move(hit);
                break;
            }
        }
        fnDestroy(devs);
    }
    FreeLibrary(mod);
    return best;
}

// ---------------------------------------------------------------------------
// Minimal Khronos OpenXR 1.0 C ABI used ONLY inside the short-lived
// `--probe-openxr` child process. Keeps launcher compilation independent of
// third_party/openxr headers and isolates runtime faults/threads from the UI.
// ---------------------------------------------------------------------------
using XrResult = int32_t;
using XrVersion = uint64_t;
using XrInstance = uint64_t;
using XrSystemId = uint64_t;
using XrStructureType = int32_t;
using XrFormFactor = int32_t;
using XrBool32 = uint32_t;
using XrFlags64 = uint64_t;

constexpr XrStructureType kXrTypeInstanceCreateInfo = 3;
constexpr XrStructureType kXrTypeInstanceProperties = 32;
constexpr XrStructureType kXrTypeSystemGetInfo = 4;
constexpr XrStructureType kXrTypeSystemProperties = 5;
constexpr XrFormFactor kXrFormFactorHmd = 1;
constexpr XrVersion kXrApiVersion10 = (1ULL << 48);
constexpr int kXrErrorInstanceLost = -13;
constexpr int kXrErrorFormFactorUnavailable = -35;
constexpr int kXrErrorRuntimeUnavailable = -51;

struct XrAppInfo {
    char applicationName[128];
    uint32_t applicationVersion;
    char engineName[128];
    uint32_t engineVersion;
    XrVersion apiVersion;
};

struct XrInstCreateInfo {
    XrStructureType type;
    const void* next;
    XrFlags64 createFlags;
    XrAppInfo applicationInfo;
    uint32_t enabledApiLayerCount;
    const char* const* enabledApiLayerNames;
    uint32_t enabledExtensionCount;
    const char* const* enabledExtensionNames;
};

struct XrInstProps {
    XrStructureType type;
    void* next;
    XrVersion runtimeVersion;
    char runtimeName[128];
};

struct XrSysGetInfo {
    XrStructureType type;
    const void* next;
    XrFormFactor formFactor;
};

struct XrSysGraphicsProps {
    uint32_t maxSwapchainImageHeight;
    uint32_t maxSwapchainImageWidth;
    uint32_t maxLayerCount;
};

struct XrSysTrackingProps {
    XrBool32 orientationTracking;
    XrBool32 positionTracking;
};

struct XrSysProps {
    XrStructureType type;
    void* next;
    XrSystemId systemId;
    uint32_t vendorId;
    char systemName[256];
    XrSysGraphicsProps graphicsProperties;
    XrSysTrackingProps trackingProperties;
};

using PfnXrCreateInstance = XrResult(__stdcall*)(const XrInstCreateInfo*, XrInstance*);
using PfnXrDestroyInstance = XrResult(__stdcall*)(XrInstance);
using PfnXrGetInstanceProperties = XrResult(__stdcall*)(XrInstance, XrInstProps*);
using PfnXrGetSystem = XrResult(__stdcall*)(XrInstance, const XrSysGetInfo*, XrSystemId*);
using PfnXrGetSystemProperties = XrResult(__stdcall*)(XrInstance, XrSystemId, XrSysProps*);

std::wstring formatXrVersion(XrVersion v) {
    if (v == 0) return {};
    const uint32_t major = static_cast<uint32_t>((v >> 48) & 0xFFFFU);
    const uint32_t minor = static_cast<uint32_t>((v >> 32) & 0xFFFFU);
    const uint32_t patch = static_cast<uint32_t>(v & 0xFFFFFFFFU);
    wchar_t buf[64]{};
    std::swprintf(buf, 64, L"%u.%u.%u", major, minor, patch);
    return buf;
}

bool verifySignedLoaderOnDisk(const std::wstring& path, const std::string& expectedSha256,
                              uint64_t expectedSize = 0) {
    if (path.empty() || expectedSha256.size() != 64) return false;
    WIN32_FILE_ATTRIBUTE_DATA attrs{};
    if (!GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &attrs)) return false;
    if ((attrs.dwFileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT)) != 0) return false;
    if (expectedSize > 0) {
        const uint64_t diskSize =
            (static_cast<uint64_t>(attrs.nFileSizeHigh) << 32) | static_cast<uint64_t>(attrs.nFileSizeLow);
        if (diskSize != expectedSize) return false;
    }
    const DllInfo info = probeDll(path);
    if (!info.is64 || !info.hasXrGetInstanceProcAddr) return false;
    return toLowerA(info.sha256) == toLowerA(expectedSha256);
}

std::string sanitizeSingleLine(std::string s) {
    for (char& c : s) {
        if (c == '\r' || c == '\n' || c == '\0') c = ' ';
    }
    return trimA(std::move(s));
}

std::wstring cleanHeadsetDisplayName(const std::wstring& raw) {
    std::wstring s = trimW(raw);
    if (s.empty()) return {};
    const std::wstring low = toLowerW(s);
    if (low == L"oculus quest 3" || low == L"quest 3") return L"Meta Quest 3";
    if (low == L"oculus quest 3s" || low == L"quest 3s") return L"Meta Quest 3S";
    if (low == L"oculus quest 2" || low == L"quest 2") return L"Meta Quest 2";
    if (low == L"oculus quest pro" || low == L"quest pro") return L"Meta Quest Pro";
    if (low == L"indexhmd" || low == L"index hmd") return L"Valve Index";
    return s;
}

bool parseHexUint(const std::wstring& text, size_t pos, uint32_t* out) {
    if (!out || pos + 4 > text.size()) return false;
    uint32_t val = 0;
    for (size_t i = 0; i < 4; ++i) {
        const wchar_t c = text[pos + i];
        uint32_t nibble = 0;
        if (c >= L'0' && c <= L'9') nibble = static_cast<uint32_t>(c - L'0');
        else if (c >= L'a' && c <= L'f') nibble = static_cast<uint32_t>(c - L'a' + 10);
        else if (c >= L'A' && c <= L'F') nibble = static_cast<uint32_t>(c - L'A' + 10);
        else return false;
        val = (val << 4) | nibble;
    }
    *out = val;
    return true;
}

VrPlatform findMismatchedRunningRuntime(VrPlatform active, const std::vector<std::string>& lowerProcs) {
    const VrPlatform candidates[] = {
        VrPlatform::SteamVr,
        VrPlatform::VirtualDesktopVdxr,
        VrPlatform::MetaLink,
        VrPlatform::Pimax,
        VrPlatform::WindowsMixedReality,
        VrPlatform::Varjo,
        VrPlatform::Vive,
        VrPlatform::Wivrn,
        VrPlatform::Monado,
    };
    for (VrPlatform p : candidates) {
        if (p == active) continue;
        if (active == VrPlatform::SteamVr && p == VrPlatform::VirtualDesktopVdxr) continue;
        if (isPlatformServiceRunning(p, lowerProcs)) return p;
    }
    return VrPlatform::Unknown;
}

VrPlatform detectStreamingBridge(VrPlatform active, const std::vector<std::string>& lowerProcs,
                                 const std::vector<std::wstring>& openVrDrivers, const std::wstring& systemName) {
    const std::wstring sysLow = toLowerW(systemName);
    if (containsW(sysLow, L"steam link") || containsW(sysLow, L"steamlink")) return VrPlatform::SteamLink;
    if (containsW(sysLow, L"virtual desktop") || containsW(sysLow, L"vdxr")) return VrPlatform::VirtualDesktopVdxr;
    if (containsW(sysLow, L"alvr")) return VrPlatform::Alvr;

    if (active == VrPlatform::SteamVr) {
        if (hasProcess(lowerProcs, "virtualdesktop.streamer.exe")) {
            return VrPlatform::VirtualDesktopVdxr;
        }
        if (hasProcess(lowerProcs, "alvr_dashboard.exe") || hasProcess(lowerProcs, "alvr_launcher.exe") ||
            hasProcess(lowerProcs, "alvr_dashboard") || hasProcess(lowerProcs, "alvr_launcher")) {
            return VrPlatform::Alvr;
        }
        for (const std::wstring& drv : openVrDrivers) {
            const std::wstring low = toLowerW(drv);
            if (containsW(low, L"alvr")) return VrPlatform::Alvr;
        }
    }
    return VrPlatform::Unknown;
}

bool pathsMatchCaseInsensitive(const std::wstring& a, const std::wstring& b) {
    if (a.size() != b.size()) return false;
    for (size_t i = 0; i < a.size(); ++i) {
        wchar_t ca = static_cast<wchar_t>(std::towlower(a[i]));
        wchar_t cb = static_cast<wchar_t>(std::towlower(b[i]));
        if (ca == L'/') ca = L'\\';
        if (cb == L'/') cb = L'\\';
        if (ca != cb) return false;
    }
    return true;
}

// Mirrors src/openxr/native_module.cpp localConfigPath(): edup_openxr.ini first,
// falling back to legacy edvr_openxr.ini when edup_openxr.ini is absent.
edvr::openxr::LocalConfigResult readInstallLocalOpenXrConfig(const std::wstring& gameDir,
                                                             edvr::openxr::LocalConfig* out) {
    if (out) *out = {};
    if (gameDir.empty()) return edvr::openxr::LocalConfigResult::Absent;
    const std::wstring openvrDir = resolveOpenvrDirForGame(gameDir);
    const std::wstring primary = joinPath(openvrDir, L"edup_openxr.ini");
    const std::wstring legacy = joinPath(openvrDir, L"edvr_openxr.ini");
    const std::wstring chosen = fileExists(primary) ? primary : (fileExists(legacy) ? legacy : primary);
    edvr::openxr::LocalConfig parsed;
    const edvr::openxr::LocalConfigResult res = edvr::openxr::readLocalConfig(chosen, parsed);
    if (out && res == edvr::openxr::LocalConfigResult::Ready) *out = std::move(parsed);
    return res;
}

bool detectInstallOpenCompositeActive(const std::wstring& gameDir) {
    if (gameDir.empty()) return false;
    const std::wstring openvrDir = resolveOpenvrDirForGame(gameDir);
    const std::wstring activeDll = joinPath(openvrDir, L"openvr_api.dll");
    if (!fileExists(activeDll)) return false;
    const DllInfo info = probeDll(activeDll);
    if (info.kind == DllKind::Absent || info.kind == DllKind::Edvr) return false;
    return _wcsicmp(modNameOf(info).c_str(), L"OpenComposite") == 0;
}

}  // namespace

VrPlatform classifyVrPlatform(const std::wstring& pathOrName, const std::wstring& libraryPath) {
    const std::wstring combined = toLowerW(pathOrName + L" " + libraryPath);
    if (combined.find_first_not_of(L" \t\r\n") == std::wstring::npos) return VrPlatform::Unknown;

    if (containsW(combined, L"vdxr") || containsW(combined, L"virtualdesktop") ||
        containsW(combined, L"virtual desktop")) {
        return VrPlatform::VirtualDesktopVdxr;
    }
    if (containsW(combined, L"wivrn")) return VrPlatform::Wivrn;
    if (containsW(combined, L"monado")) return VrPlatform::Monado;
    if (containsW(combined, L"alvr")) return VrPlatform::Alvr;
    if (containsW(combined, L"pimax")) return VrPlatform::Pimax;
    if (containsW(combined, L"varjo")) return VrPlatform::Varjo;
    if (containsW(combined, L"mixedreality") || containsW(combined, L"mixed reality") ||
        containsW(combined, L"hololens") || containsW(combined, L"\\wmr\\")) {
        return VrPlatform::WindowsMixedReality;
    }
    if (containsW(combined, L"oculus") || containsW(combined, L"meta quest") ||
        containsW(combined, L"meta horizon") || containsW(combined, L"ovr_openxr")) {
        return VrPlatform::MetaLink;
    }
    if (containsW(combined, L"viveconsole") || containsW(combined, L"vivehub") ||
        containsW(combined, L"viveruntime") || containsW(combined, L"htc_rr") ||
        containsW(combined, L"vive openxr") || containsW(combined, L"vive_openxr")) {
        return VrPlatform::Vive;
    }
    if (containsW(combined, L"steamvr") || containsW(combined, L"steamxr") || containsW(combined, L"vrclient")) {
        return VrPlatform::SteamVr;
    }
    return VrPlatform::Custom;
}

std::wstring vrPlatformDisplayName(VrPlatform platform, const std::wstring& customName) {
    switch (platform) {
        case VrPlatform::SteamVr: return L"SteamVR";
        case VrPlatform::MetaLink: return L"Meta Horizon Link";
        case VrPlatform::VirtualDesktopVdxr: return L"Virtual Desktop (VDXR)";
        case VrPlatform::SteamLink: return L"Steam Link";
        case VrPlatform::Alvr: return L"ALVR";
        case VrPlatform::Pimax: return L"Pimax Play";
        case VrPlatform::WindowsMixedReality: return L"Windows Mixed Reality";
        case VrPlatform::Varjo: return L"Varjo Base";
        case VrPlatform::Vive: return L"HTC Vive OpenXR";
        case VrPlatform::Monado: return L"Monado";
        case VrPlatform::Wivrn: return L"WiVRn";
        case VrPlatform::Custom: return customName.empty() ? L"OpenXR" : customName;
        case VrPlatform::Unknown:
        default:
            return customName;
    }
}

bool isWineOpenXrBridgePath(const std::wstring& pathOrName, const std::wstring& libraryPath) {
    const std::wstring combined = toLowerW(pathOrName + L" " + libraryPath);
    return containsW(combined, L"wineopenxr");
}

bool isPosixSharedLibraryPath(const std::wstring& path) {
    const std::wstring low = toLowerW(trimW(path));
    if (low.size() < 3) return false;
    if (low.compare(low.size() - 3, 3, L".so") == 0) return true;
    return low.find(L".so.") != std::wstring::npos;
}

bool isAbsolutePosixPath(const std::wstring& path) {
    return !path.empty() && path[0] == L'/' && path.compare(0, 2, L"//") != 0 &&
           path.find(L'\\') == std::wstring::npos;
}

namespace {

std::wstring wineHomeConfigDir(const std::wstring& homeDir) {
    if (isAbsolutePosixPath(homeDir)) return joinPath(normalizeWinePosixPath(homeDir, true), L".config");
    if (homeDir.empty() || homeDir.back() == L':') return {};
    std::wstring dosHome = homeDir;
    std::replace(dosHome.begin(), dosHome.end(), L'/', L'\\');
    dosHome = hostHomeFromWineHomeDir(dosHome);
    return dosHome.empty() ? std::wstring() : joinPath(dosHome, L".config");
}

}  // namespace

WineOpenXrEnvironment readWineOpenXrEnvironment(const std::function<std::wstring(const wchar_t*)>& read) {
    const auto hostValue = [&](const wchar_t* name) {
        // Proton can expose the container values under WINE_HOST_* with no plain Win32 counterpart.
        const std::wstring host = read((L"WINE_HOST_" + std::wstring(name)).c_str());
        return host.empty() ? read(name) : host;
    };
    WineOpenXrEnvironment env{hostValue(L"XDG_CONFIG_HOME"), hostValue(L"XDG_CONFIG_DIRS"),
                              hostValue(L"HOME"), hostValue(L"XDG_RUNTIME_DIR")};
    if (!isAbsolutePosixPath(env.home)) env.home = read(L"WINEHOMEDIR");
    return env;
}

OpenXrManifestInfo readFirstLinuxOpenXrManifest(const std::vector<std::wstring>& candidates, bool exactPath) {
    for (const std::wstring& candidate : candidates) {
        const DWORD attrs = GetFileAttributesW(candidate.c_str());
        if (attrs == INVALID_FILE_ATTRIBUTES) {
            const DWORD error = GetLastError();
            if (!exactPath && (error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND)) continue;
        }
        // The loader selects a candidate before parsing. Preserve that selection when reading fails.
        OpenXrManifestInfo info;
        info.jsonPath = candidate;
        if (attrs == INVALID_FILE_ATTRIBUTES) return info;
        std::string text;
        if (!(attrs & FILE_ATTRIBUTE_DIRECTORY) && readUtf8TextFile(candidate, &text)) {
            info = parseOpenXrRuntimeJson(text, candidate);
        }
        info.jsonExists = true;
        return info;
    }
    return {};
}

std::vector<std::wstring> linuxOpenXrManifestCandidates(const std::wstring& xdgConfigHome,
                                                        const std::wstring& homeDir,
                                                        const std::wstring& xdgConfigDirs) {
    std::vector<std::wstring> out;
    auto addDirectory = [&](const std::wstring& mappedDir) {
        if (mappedDir.empty()) return;
        // The native loader behind the x64 Proton bridge checks the ABI-specific name in
        // each directory before its generic name, then proceeds to the next directory.
        for (const wchar_t* suffix : {L"openxr\\1\\active_runtime.x86_64.json", L"openxr\\1\\active_runtime.json"}) {
            std::wstring path = joinPath(mappedDir, suffix);
            if (std::find(out.begin(), out.end(), path) == out.end()) out.push_back(std::move(path));
        }
    };

    // The XDG Base Directory Specification ignores relative paths in XDG_* variables.
    addDirectory(isAbsolutePosixPath(xdgConfigHome) ? normalizeWinePosixPath(xdgConfigHome, true)
                                                  : wineHomeConfigDir(homeDir));

    bool yieldedAny = false;
    size_t pos = 0;
    while (pos < xdgConfigDirs.size()) {
        size_t sep = xdgConfigDirs.find(L':', pos);
        if (sep == std::wstring::npos) sep = xdgConfigDirs.size();
        const std::wstring part = xdgConfigDirs.substr(pos, sep - pos);
        pos = sep < xdgConfigDirs.size() ? sep + 1 : xdgConfigDirs.size();
        if (isAbsolutePosixPath(part)) {
            yieldedAny = true;
            addDirectory(normalizeWinePosixPath(part, true));
        }
    }
    if (!yieldedAny) {
        // Pressure Vessel puts the imported runtime in this XDG directory.
        // Proton can expose the file to Win32 while omitting XDG_CONFIG_DIRS.
        addDirectory(L"Z:\\usr\\lib\\pressure-vessel\\overrides\\etc\\xdg");
        addDirectory(L"Z:\\etc\\xdg");
    }
    return out;
}

std::vector<std::wstring> linuxCompositorSocketPaths(const std::wstring& xdgRuntimeDir, VrPlatform platform) {
    std::vector<std::wstring> out;
    // Per the XDG Base Directory Specification, ignore a relative XDG_RUNTIME_DIR.
    if (!isAbsolutePosixPath(xdgRuntimeDir)) return out;
    const std::wstring mappedBase = normalizeWinePosixPath(xdgRuntimeDir, true);
    if (platform == VrPlatform::Wivrn) {
        out.push_back(joinPath(mappedBase, L"wivrn\\comp_ipc"));
        out.push_back(joinPath(mappedBase, L"wivrn_comp_ipc"));
    } else if (platform == VrPlatform::Monado) {
        out.push_back(joinPath(mappedBase, L"monado_comp_ipc"));
    }
    return out;
}

EffectiveRuntimeSelection resolveEffectiveOpenXrRuntime(edvr::openxr::LocalConfigResult localResult,
                                                        const edvr::openxr::LocalConfig& localConfig,
                                                        const std::wstring& envRuntime,
                                                        const std::wstring& regRuntime, bool underWine) {
    EffectiveRuntimeSelection sel;
    if (localResult == edvr::openxr::LocalConfigResult::Invalid) {
        sel.source = EffectiveRuntimeSource::LocalConfigInvalid;
        sel.localConfigInvalid = true;
        return sel;
    }
    // Both explicit runtime=system and an absent edup_openxr.ini use EDVR's packaged default
    // (native_module.cpp:381-389, native_local_config.h:100-107): system mode clears Win32
    // XR_RUNTIME_JSON so Windows' active registry runtime is used. Under Wine/Proton, when
    // ActiveRuntime points to wineopenxr and XR_RUNTIME_JSON is a Linux POSIX path, the child
    // inherits the Unix environment so wineopenxr.so still sees it, while runOpenXrProbeHelper
    // clears the Win32 PEB copy in-process just like ScopedRuntimeManifest::apply(L"system").
    // If regRuntime is empty in system mode, Elite has no usable Windows OpenXR runtime even if
    // a Linux POSIX XR_RUNTIME_JSON is set (#261).
    const bool systemMode = localResult == edvr::openxr::LocalConfigResult::Absent ||
                            edvr::openxr::localConfigUsesSystemRuntime(localConfig.runtime);
    if (systemMode) {
        if (!regRuntime.empty()) {
            sel.source = EffectiveRuntimeSource::Registry;
            sel.activeRuntimePath = regRuntime;
            sel.activeRuntimeFromEnv = false;
            const bool wineBridgeWithPosixEnv =
                underWine && isWineOpenXrBridgePath(regRuntime) && !envRuntime.empty() && envRuntime[0] == L'/';
            if (!envRuntime.empty() && !wineBridgeWithPosixEnv) {
                if (!pathsMatchCaseInsensitive(envRuntime, regRuntime)) {
                    sel.envDisagreesWithLocal = true;
                }
                sel.childEnvAction = ChildXrEnvAction::ClearXrRuntimeJson;
            }
        }
        return sel;
    }

    // Explicit path mode (native_local_config.h:108-112):
    // If XR_RUNTIME_JSON is already set in the environment, Elite keeps it;
    // otherwise Elite sets XR_RUNTIME_JSON to localConfig.runtime.
    if (!envRuntime.empty()) {
        sel.source = EffectiveRuntimeSource::EnvVar;
        sel.activeRuntimePath = envRuntime;
        sel.activeRuntimeFromEnv = true;
        if (!pathsMatchCaseInsensitive(envRuntime, localConfig.runtime)) {
            sel.envDisagreesWithLocal = true;
        }
        sel.childEnvAction = ChildXrEnvAction::Inherit;
    } else {
        sel.source = EffectiveRuntimeSource::LocalExplicit;
        sel.activeRuntimePath = localConfig.runtime;
        sel.activeRuntimeFromEnv = false;
        sel.childEnvAction = ChildXrEnvAction::SetXrRuntimeJson;
        sel.childEnvRuntimePath = localConfig.runtime;
    }
    return sel;
}

VrProbeDecision decideVrProbe(VrProbeTrigger trigger, bool onPlayTab, bool minimized, bool playing,
                              bool gameRunning, bool elevated, bool liveProbeTimedOut) {
    VrProbeDecision d;
    if (trigger == VrProbeTrigger::PeriodicTimer) {
        if (!onPlayTab || minimized || playing || gameRunning) return d;
        d.shouldRun = true;
        d.allowLiveProbe = false;  // Timer is strictly static-only; never spawns the live probe every 5 s.
        return d;
    }
    if ((trigger == VrProbeTrigger::PlayTabOpened || trigger == VrProbeTrigger::InstallSelected) && !onPlayTab) {
        return d;
    }
    // Explicit triggers (tab open, install switch, Refresh) still run static-only while Elite is
    // running so switching installs never stays stuck on "Checking...", without touching OpenXR.
    d.shouldRun = true;
    d.allowLiveProbe = !playing && !gameRunning && !elevated && !liveProbeTimedOut;
    return d;
}

OpenXrManifestInfo parseOpenXrRuntimeJson(const std::string& jsonUtf8, const std::wstring& jsonPath) {
    OpenXrManifestInfo info;
    info.jsonPath = jsonPath;
    JsonValue root;
    std::string err;
    const std::string cleanJson = stripUtf8Bom(jsonUtf8);
    if (!parseJson(cleanJson, &root, &err) || !root.isObject()) return info;
    const JsonValue* runtime = root.findNoCase("runtime");
    if (!runtime || !runtime->isObject()) return info;

    if (const JsonValue* name = runtime->findNoCase("name"); name && name->isString()) {
        info.runtimeName = trimW(widenUtf8(name->text));
    }
    if (const JsonValue* lib = runtime->findNoCase("library_path"); lib && lib->isString()) {
        std::wstring libPath = trimW(widenUtf8(lib->text));
        // Per the Khronos OpenXR loader spec, a bare library filename without any directory
        // separator is resolved via OS library search paths, not relative to the manifest dir.
        if (!libPath.empty() && !isAbsolutePathW(libPath) && hasPathSeparatorW(libPath)) {
            const std::wstring baseDir = dirOfPath(jsonPath);
            if (!baseDir.empty()) libPath = joinPath(baseDir, libPath);
        }
        info.libraryPath = std::move(libPath);
    }
    info.valid = !info.libraryPath.empty() || !info.runtimeName.empty();
    if (info.valid) info.contentSha256 = sha256Bytes(cleanJson.data(), cleanJson.size());
    return info;
}

std::vector<std::wstring> parseOpenVrExternalDrivers(const std::string& vrpathUtf8) {
    std::vector<std::wstring> out;
    JsonValue root;
    std::string err;
    if (!parseJson(vrpathUtf8, &root, &err) || !root.isObject()) return out;
    const JsonValue* drivers = root.findNoCase("external_drivers");
    if (!drivers || !drivers->isArray()) return out;
    for (const JsonValue& item : drivers->items) {
        if (item.isString() && !item.text.empty()) out.push_back(widenUtf8(item.text));
    }
    return out;
}

UsbHeadsetMatch identifyUsbVrHeadset(const std::wstring& instanceId, const std::wstring& description) {
    const std::wstring id = toLowerW(instanceId);
    const std::wstring desc = toLowerW(description);

    const size_t vidPos = id.find(L"vid_");
    const size_t pidPos = id.find(L"pid_");
    uint32_t vid = 0;
    uint32_t pid = 0;
    if (vidPos == std::wstring::npos || pidPos == std::wstring::npos) return {};
    if (!parseHexUint(id, vidPos + 4, &vid) || !parseHexUint(id, pidPos + 4, &pid)) return {};

    // Valve (0x28DE): match only Index HMD / camera / lighthouse HMD PIDs (never Steam Controller / Deck).
    if (vid == 0x28DE) {
        if (pid == 0x2300 || pid == 0x2400 || pid == 0x2613 ||
            (pid == 0x2000 && containsW(desc, L"index"))) {
            return {L"Valve Index"};
        }
        return {};
    }

    // Meta / Oculus (0x2833).
    if (vid == 0x2833) {
        if (pid == 0x0031) return {L"Oculus Rift"};
        if (pid == 0x0051 || pid == 0x0052) return {L"Oculus Rift S"};
        if (pid == 0x0183) return {L"Meta Quest"};
        if (pid == 0x0186) return {L"Meta Quest 2"};
        if (pid == 0x0187 || pid == 0x0188) return {L"Meta Quest Pro"};
        if (pid == 0x0182 || pid == 0x018C || pid == 0x0201 || pid == 0x0202) {
            if (containsW(desc, L"quest 3s")) return {L"Meta Quest 3S"};
            return {L"Meta Quest 3"};
        }
        if (containsW(desc, L"quest 3s")) return {L"Meta Quest 3S"};
        if (containsW(desc, L"quest 3")) return {L"Meta Quest 3"};
        if (containsW(desc, L"quest pro")) return {L"Meta Quest Pro"};
        if (containsW(desc, L"quest 2")) return {L"Meta Quest 2"};
        if (containsW(desc, L"rift s")) return {L"Oculus Rift S"};
        if (containsW(desc, L"rift")) return {L"Oculus Rift"};
        if (containsW(desc, L"quest") || containsW(desc, L"oculus")) {
            return {L"Meta Quest"};
        }
        return {};
    }

    // HTC Vive (0x0BB4).
    if (vid == 0x0BB4) {
        if (pid == 0x2C87) return {L"HTC Vive"};
        if (pid == 0x0309 || pid == 0x030A) return {L"HTC Vive Pro"};
        if (pid == 0x032B || pid == 0x0342) return {L"HTC Vive Pro 2"};
        if (pid == 0x0313) return {L"HTC Vive Cosmos"};
        if (pid == 0x034E || pid == 0x034F) return {L"HTC Vive XR Elite"};
        if (pid == 0x0356) return {L"HTC Vive Focus Vision"};
        return {};
    }

    if (vid == 0x35BD) return {L"Bigscreen Beyond"};

    if (vid == 0x34A4) {
        if (containsW(desc, L"crystal super")) return {L"Pimax Crystal Super"};
        if (containsW(desc, L"crystal light")) return {L"Pimax Crystal Light"};
        if (containsW(desc, L"crystal")) return {L"Pimax Crystal"};
        if (containsW(desc, L"8kx")) return {L"Pimax 8KX"};
        return {L"Pimax Headset"};
    }

    if (vid == 0x054C && (pid == 0x0CDE || pid == 0x0E52)) {
        return {L"PlayStation VR2"};
    }

    if (vid == 0x03F0) {
        if (pid == 0x0580) return {L"HP Reverb G2"};
        if (pid == 0x0C6A) return {L"HP Reverb"};
        return {};
    }

    if (vid == 0x045E && pid == 0x0659) {
        if (containsW(desc, L"reverb g2")) return {L"HP Reverb G2"};
        if (containsW(desc, L"odyssey")) return {L"Samsung Odyssey"};
        return {L"Windows Mixed Reality Headset"};
    }

    if (vid == 0x2D40) {
        if (pid == 0x00B9) return {L"PICO 4 Ultra"};
        if (pid == 0x00B6 || pid == 0x00B7) return {L"PICO 4"};
        if (pid == 0x00B0) return {L"PICO Neo 3"};
        return {};
    }

    if (vid == 0x30C1) {
        if (containsW(desc, L"xr-4")) return {L"Varjo XR-4"};
        if (containsW(desc, L"aero")) return {L"Varjo Aero"};
        return {L"Varjo Headset"};
    }

    if (vid == 0x3376) return {L"DPVR E4"};
    if (vid == 0x3582) return {L"Shiftall MeganeX"};
    return {};
}

bool isEliteRunning(const std::vector<std::string>& lowerProcesses) {
    for (const std::string& p : lowerProcesses) {
        if (isEliteGameProcess(p)) return true;
    }
    return false;
}

bool isPlatformServiceRunning(VrPlatform platform, const std::vector<std::string>& lowerProcesses) {
    switch (platform) {
        case VrPlatform::SteamVr:
        case VrPlatform::SteamLink:
            return hasProcess(lowerProcesses, "vrserver.exe") || hasProcess(lowerProcesses, "vrmonitor.exe") ||
                   hasProcess(lowerProcesses, "vrcompositor.exe") || hasProcess(lowerProcesses, "vrserver") ||
                   hasProcess(lowerProcesses, "vrmonitor");
        case VrPlatform::MetaLink:
            return hasProcess(lowerProcesses, "ovrserver_x64.exe") || hasProcess(lowerProcesses, "oculusclient.exe") ||
                   hasProcess(lowerProcesses, "metaquestlink.exe");
        case VrPlatform::VirtualDesktopVdxr:
            return hasProcess(lowerProcesses, "virtualdesktop.streamer.exe");
        case VrPlatform::Alvr:
            return hasProcess(lowerProcesses, "alvr_dashboard.exe") || hasProcess(lowerProcesses, "alvr_launcher.exe") ||
                   hasProcess(lowerProcesses, "alvr_dashboard") || hasProcess(lowerProcesses, "alvr_launcher");
        case VrPlatform::Pimax:
            return hasProcess(lowerProcesses, "pi_server.exe") || hasProcess(lowerProcesses, "pimaxclient.exe") ||
                   hasProcess(lowerProcesses, "pimaxplay.exe") || hasProcess(lowerProcesses, "piservice.exe") ||
                   hasProcess(lowerProcesses, "piservice_launcher.exe");
        case VrPlatform::WindowsMixedReality:
            return hasProcess(lowerProcesses, "mixedrealityportal.exe") || hasProcess(lowerProcesses, "holoshellapp.exe");
        case VrPlatform::Varjo:
            return hasProcess(lowerProcesses, "varjobase.exe") || hasProcess(lowerProcesses, "varjoserver.exe");
        case VrPlatform::Vive:
            return hasProcess(lowerProcesses, "viveconsole.exe") || hasProcess(lowerProcesses, "vivehub.exe") ||
                   hasProcess(lowerProcesses, "viveruntime.exe");
        case VrPlatform::Wivrn:
            return hasProcess(lowerProcesses, "wivrn-server") || hasProcess(lowerProcesses, "wivrn-ipc");
        case VrPlatform::Monado:
            return hasProcess(lowerProcesses, "monado-service") || hasProcess(lowerProcesses, "monado-ipc") ||
                   hasProcess(lowerProcesses, "envision");
        case VrPlatform::Custom:
        case VrPlatform::Unknown:
        default:
            return false;
    }
}

bool shouldRunLiveOpenXrProbe(VrPlatform activePlatform, const std::vector<std::string>& lowerProcesses,
                              bool underWine, bool activeFromEnv) {
    if (activePlatform == VrPlatform::Unknown) return false;
    // Never probe live OpenXR while Elite is running anywhere on the machine.
    if (isEliteRunning(lowerProcesses)) return false;
    if (isPlatformServiceRunning(activePlatform, lowerProcesses)) return true;
    if (underWine && activeFromEnv && activePlatform != VrPlatform::SteamVr) return true;
    return false;
}

OpenXrLiveProbe parseOpenXrProbeOutput(const std::string& stdoutUtf8) {
    OpenXrLiveProbe out;
    out.attempted = true;
    bool sawMarker = false;
    size_t pos = 0;
    while (pos < stdoutUtf8.size()) {
        size_t end = stdoutUtf8.find('\n', pos);
        if (end == std::string::npos) end = stdoutUtf8.size();
        const std::string line = trimA(stdoutUtf8.substr(pos, end - pos));
        pos = end < stdoutUtf8.size() ? end + 1 : stdoutUtf8.size();
        const size_t eq = line.find('=');
        if (eq == std::string::npos) continue;
        const std::string key = trimA(line.substr(0, eq));
        const std::string val = trimA(line.substr(eq + 1));
        if (key == "edup_openxr_probe" && val == "1") sawMarker = true;
        else if (key == "loader_loaded") out.loaderFound = (val == "1");
        else if (key == "instance_created") out.instanceCreated = (val == "1");
        else if (key == "headset_present") out.headsetPresent = (val == "1");
        else if (key == "result_code") out.resultCode = std::atoi(val.c_str());
        else if (key == "runtime_name") out.runtimeName = widenUtf8(val);
        else if (key == "runtime_version") out.runtimeVersion = widenUtf8(val);
        else if (key == "system_name") out.systemName = widenUtf8(val);
    }
    if (!sawMarker) {
        out.loaderFound = false;
        out.instanceCreated = false;
        out.headsetPresent = false;
        if (out.resultCode == 0) out.resultCode = -999;
    }
    return out;
}

// Builds a Windows Unicode environment block (NUL-separated entries, double-NUL terminated)
// derived from the current process environment with XR_RUNTIME_JSON cleared or overridden.
std::vector<wchar_t> buildChildEnvironment(ChildXrEnvAction action, const std::wstring& runtimePath, bool* okOut) {
    if (okOut) *okOut = true;
    if (action == ChildXrEnvAction::Inherit) return {};
    LPWCH raw = GetEnvironmentStringsW();
    if (!raw) {
        if (okOut) *okOut = false;
        return {};
    }

    std::vector<std::wstring> entries;
    for (const wchar_t* p = raw; *p != L'\0';) {
        const std::wstring entry(p);
        p += entry.size() + 1;
        const size_t eq = entry.find(L'=');
        // Preserve Windows drive-current-directory entries like "=C:=C:\..." (eq == 0).
        if (eq != std::wstring::npos && eq > 0) {
            const std::wstring key = entry.substr(0, eq);
            if (_wcsicmp(key.c_str(), L"XR_RUNTIME_JSON") == 0) continue;
        }
        entries.push_back(entry);
    }
    FreeEnvironmentStringsW(raw);

    if (action == ChildXrEnvAction::SetXrRuntimeJson && !runtimePath.empty()) {
        entries.push_back(L"XR_RUNTIME_JSON=" + runtimePath);
    }

    // Microsoft Learn (CreateProcessW, lpEnvironment): "All strings in the environment block must be
    // sorted alphabetically by name. The sort is case-insensitive, Unicode order, without regard to
    // locale." Sorting the full "NAME=VALUE" string misorders "ProgramFiles(x86)=" before "ProgramFiles=".
    auto envNameSlice = [](const std::wstring& e) -> std::pair<const wchar_t*, int> {
        if (e.empty()) return {L"", 0};
        const size_t eq = e.find(L'=', e[0] == L'=' ? 1 : 0);
        const size_t len = (eq == std::wstring::npos) ? e.size() : eq;
        return {e.c_str(), static_cast<int>(len)};
    };
    std::sort(entries.begin(), entries.end(), [&](const std::wstring& a, const std::wstring& b) {
        const auto na = envNameSlice(a);
        const auto nb = envNameSlice(b);
        return CompareStringOrdinal(na.first, na.second, nb.first, nb.second, TRUE) == CSTR_LESS_THAN;
    });

    std::vector<wchar_t> block;
    for (const std::wstring& e : entries) {
        block.insert(block.end(), e.begin(), e.end());
        block.push_back(L'\0');
    }
    if (block.empty()) block.push_back(L'\0');
    block.push_back(L'\0');
    return block;
}

OpenXrLiveProbe runOpenXrProbeSubprocess(const std::wstring& exePath, const std::wstring& commandLine,
                                         ChildXrEnvAction envAction, const std::wstring& envRuntimePath,
                                         unsigned int timeoutMs, HANDLE cancelEvent) {
    OpenXrLiveProbe result;
    if (cancelEvent && WaitForSingleObject(cancelEvent, 0) == WAIT_OBJECT_0) {
        return result;
    }
    result.attempted = true;
    result.loaderFound = false;
    if (exePath.empty() || commandLine.empty()) {
        result.resultCode = -998;
        return result;
    }

    bool envOk = true;
    std::vector<wchar_t> envBlock = buildChildEnvironment(envAction, envRuntimePath, &envOk);
    if (!envOk) {
        result.resultCode = -998;
        return result;
    }

    SECURITY_ATTRIBUTES sa{};
    sa.nLength = sizeof(sa);
    sa.bInheritHandle = TRUE;
    HANDLE pipeRead = nullptr;
    HANDLE pipeWrite = nullptr;
    if (!CreatePipe(&pipeRead, &pipeWrite, &sa, 0)) {
        result.resultCode = -998;
        return result;
    }
    SetHandleInformation(pipeRead, HANDLE_FLAG_INHERIT, 0);

    HANDLE nulHandle = CreateFileW(L"NUL", GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE,
                                   &sa, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);

    STARTUPINFOEXW siEx{};
    siEx.StartupInfo.cb = sizeof(STARTUPINFOW);
    siEx.StartupInfo.dwFlags = STARTF_USESTDHANDLES | STARTF_USESHOWWINDOW;
    siEx.StartupInfo.wShowWindow = SW_HIDE;
    siEx.StartupInfo.hStdInput = nulHandle != INVALID_HANDLE_VALUE ? nulHandle : nullptr;
    siEx.StartupInfo.hStdOutput = pipeWrite;
    siEx.StartupInfo.hStdError = nulHandle != INVALID_HANDLE_VALUE ? nulHandle : nullptr;

    // Limit handle inheritance strictly to the redirected std handles instead of leaking
    // every inheritable handle open in the launcher process.
    HANDLE inheritHandles[2]{};
    DWORD inheritCount = 0;
    inheritHandles[inheritCount++] = pipeWrite;
    if (nulHandle != INVALID_HANDLE_VALUE) inheritHandles[inheritCount++] = nulHandle;

    SIZE_T attrSize = 0;
    InitializeProcThreadAttributeList(nullptr, 1, 0, &attrSize);
    std::vector<BYTE> attrBuf(attrSize);
    bool haveAttrList = false;
    if (attrSize > 0) {
        auto* attrList = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(attrBuf.data());
        if (InitializeProcThreadAttributeList(attrList, 1, 0, &attrSize)) {
            if (UpdateProcThreadAttribute(attrList, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST, inheritHandles,
                                          inheritCount * sizeof(HANDLE), nullptr, nullptr)) {
                siEx.StartupInfo.cb = sizeof(STARTUPINFOEXW);
                siEx.lpAttributeList = attrList;
                haveAttrList = true;
            } else {
                DeleteProcThreadAttributeList(attrList);
            }
        }
    }

    std::vector<wchar_t> cmdBuf(commandLine.begin(), commandLine.end());
    cmdBuf.push_back(L'\0');
    const DWORD flags = CREATE_NO_WINDOW | (envBlock.empty() ? 0u : CREATE_UNICODE_ENVIRONMENT) |
                        (haveAttrList ? EXTENDED_STARTUPINFO_PRESENT : 0u);

    PROCESS_INFORMATION pi{};
    const BOOL started = CreateProcessW(exePath.c_str(), cmdBuf.data(), nullptr, nullptr, TRUE, flags,
                                        envBlock.empty() ? nullptr : envBlock.data(), nullptr,
                                        &siEx.StartupInfo, &pi);
    if (haveAttrList) DeleteProcThreadAttributeList(siEx.lpAttributeList);

    CloseHandle(pipeWrite);
    if (nulHandle != INVALID_HANDLE_VALUE) CloseHandle(nulHandle);

    if (!started) {
        CloseHandle(pipeRead);
        result.resultCode = -998;
        return result;
    }

    std::string collected;
    constexpr size_t kMaxStdoutBytes = 64 * 1024;
    auto drainPipe = [&]() {
        for (;;) {
            DWORD avail = 0;
            if (!PeekNamedPipe(pipeRead, nullptr, 0, nullptr, &avail, nullptr) || avail == 0) break;
            char chunk[1024];
            const DWORD want = avail < sizeof(chunk) ? avail : static_cast<DWORD>(sizeof(chunk));
            DWORD got = 0;
            if (!ReadFile(pipeRead, chunk, want, &got, nullptr) || got == 0) break;
            if (collected.size() < kMaxStdoutBytes) {
                const size_t keep = (std::min)(static_cast<size_t>(got), kMaxStdoutBytes - collected.size());
                collected.append(chunk, keep);
            }
        }
    };

    const ULONGLONG deadline = GetTickCount64() + (timeoutMs > 0 ? static_cast<ULONGLONG>(timeoutMs) : 2500ULL);
    bool timedOut = false;
    bool cancelled = false;
    for (;;) {
        drainPipe();
        if (cancelEvent && WaitForSingleObject(cancelEvent, 0) == WAIT_OBJECT_0) {
            cancelled = true;
            break;
        }
        const ULONGLONG now = GetTickCount64();
        if (now >= deadline) {
            timedOut = true;
            break;
        }
        const DWORD remaining = static_cast<DWORD>((std::min)(deadline - now, static_cast<ULONGLONG>(20)));
        if (WaitForSingleObject(pi.hProcess, remaining) == WAIT_OBJECT_0) {
            break;
        }
    }

    if (cancelled || timedOut) {
        TerminateProcess(pi.hProcess, 1);
        WaitForSingleObject(pi.hProcess, 1000);
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
        CloseHandle(pipeRead);
        if (cancelled) {
            result.attempted = false;
            return result;
        }
        result.loaderFound = true;
        result.timedOut = true;
        result.resultCode = -997;
        return result;
    }

    drainPipe();
    DWORD exitCode = 1;
    GetExitCodeProcess(pi.hProcess, &exitCode);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    CloseHandle(pipeRead);

    if (exitCode != 0 && collected.find("edup_openxr_probe=1") == std::string::npos) {
        // The probe child spawned and terminated abnormally before printing its marker (e.g. a
        // runtime crash inside openxr_loader/xrCreateInstance): report as a live Error (-999).
        result.loaderFound = true;
        result.resultCode = -999;
        return result;
    }
    return parseOpenXrProbeOutput(collected);
}

bool resolveSignedOpenXrLoader(const LauncherRoots& roots, const std::wstring& gameDir,
                               const char* const* keys, std::wstring* pathOut, std::string* shaOut) {
    if (pathOut) pathOut->clear();
    if (shaOut) shaOut->clear();
    if (roots.dataRoot.empty()) return false;

    LauncherState state;
    if (!state.load(joinPath(roots.launcherDir(), L"launcher.ini"), nullptr)) return false;
    const std::string manifestSha = state.currentManifest();
    if (!isLowerHex(manifestSha, 64)) return false;

    const std::wstring base = joinPath(joinPath(roots.launcherDir(), L"manifests"), widenUtf8(manifestSha));
    std::string manifestBytes;
    std::string sigText;
    if (!readFileBytes(base + L".json", &manifestBytes, kMaxManifestBytes, nullptr) ||
        !readFileBytes(base + L".sig", &sigText, 1024, nullptr)) {
        return false;
    }
    if (sha256Bytes(manifestBytes.data(), manifestBytes.size()) != manifestSha) return false;

    Manifest manifest;
    if (!loadVerifiedManifest(manifestBytes, sigText, keys ? keys : kUpdatePublicKeys, &manifest, nullptr)) {
        return false;
    }

    std::string expectedSha;
    uint64_t expectedSize = 0;
    for (const ManifestFile& f : manifest.files) {
        if (f.id == "openxr_loader") {
            expectedSha = f.sha256;
            expectedSize = f.size;
            break;
        }
    }
    if (!isLowerHex(expectedSha, 64)) return false;

    // Prefer the user-private payload cache over the game directory to minimize exposure on
    // shared/writable game installs, falling back to the game directory if the cache is absent.
    const PayloadCache cache(roots.cacheDir());
    const std::wstring cached = cache.pathFor(expectedSha);
    if (verifySignedLoaderOnDisk(cached, expectedSha, expectedSize)) {
        if (pathOut) *pathOut = cached;
        if (shaOut) *shaOut = expectedSha;
        return true;
    }

    if (!gameDir.empty()) {
        const std::wstring gameLoader = joinPath(resolveOpenvrDirForGame(gameDir), L"openxr_loader.dll");
        if (verifySignedLoaderOnDisk(gameLoader, expectedSha, expectedSize)) {
            if (pathOut) *pathOut = gameLoader;
            if (shaOut) *shaOut = expectedSha;
            return true;
        }
    }
    return false;
}

int runOpenXrProbeHelper(const LauncherRoots& roots, const std::wstring& gameDir, bool elevated,
                         const char* const* keys) {
    HANDLE outHandle = GetStdHandle(STD_OUTPUT_HANDLE);
    auto writeOut = [outHandle](const std::string& text) {
        if (!outHandle || outHandle == INVALID_HANDLE_VALUE || text.empty()) return;
        DWORD written = 0;
        WriteFile(outHandle, text.data(), static_cast<DWORD>(text.size()), &written, nullptr);
    };

    bool loaderLoaded = false;
    bool instanceCreated = false;
    bool headsetPresent = false;
    int resultCode = 0;
    std::string runtimeName;
    std::string runtimeVersion;
    std::string systemName;

    std::wstring loaderPath;
    std::string loaderSha;
    if (!elevated && resolveSignedOpenXrLoader(roots, gameDir, keys, &loaderPath, &loaderSha)) {
        // Under Wine/Proton, a Linux POSIX XR_RUNTIME_JSON (starting with '/') inherited for
        // wineopenxr.so would otherwise be read from the Win32 PEB by Windows openxr_loader.dll
        // before HKLM\...\ActiveRuntime and fail to open as a Windows path. Clearing it in-process
        // (matching ScopedRuntimeManifest::apply(L"system") in src/openxr/native_local_config.h)
        // clears only the Win32 PEB while leaving Unix environ intact for wineopenxr.so.
        if (runningUnderWine()) {
            const DWORD need = GetEnvironmentVariableW(L"XR_RUNTIME_JSON", nullptr, 0);
            if (need > 1) {
                std::wstring xrVal(need, L'\0');
                const DWORD got = GetEnvironmentVariableW(L"XR_RUNTIME_JSON", &xrVal[0], need);
                if (got > 0 && got < need && xrVal[0] == L'/') {
                    SetEnvironmentVariableW(L"XR_RUNTIME_JSON", nullptr);
                }
            }
        }
        // Payload cache files are named by their 64-hex SHA-256 with no extension.
        // Win32 LoadLibraryExW appends ".dll" when the leaf filename has no '.', unless
        // a trailing '.' is present (which Win32 strips when opening the file).
        std::wstring loadArg = loaderPath;
        const size_t slash = loadArg.find_last_of(L"\\/");
        const size_t dot = loadArg.find_last_of(L'.');
        if (dot == std::wstring::npos || (slash != std::wstring::npos && dot < slash)) {
            loadArg.push_back(L'.');
        }
        HMODULE loader = LoadLibraryExW(loadArg.c_str(), nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
        if (loader) {
            loaderLoaded = true;
            auto fnCreate = reinterpret_cast<PfnXrCreateInstance>(GetProcAddress(loader, "xrCreateInstance"));
            auto fnDestroy = reinterpret_cast<PfnXrDestroyInstance>(GetProcAddress(loader, "xrDestroyInstance"));
            auto fnInstProps =
                reinterpret_cast<PfnXrGetInstanceProperties>(GetProcAddress(loader, "xrGetInstanceProperties"));
            auto fnGetSys = reinterpret_cast<PfnXrGetSystem>(GetProcAddress(loader, "xrGetSystem"));
            auto fnSysProps =
                reinterpret_cast<PfnXrGetSystemProperties>(GetProcAddress(loader, "xrGetSystemProperties"));
            if (fnCreate && fnDestroy && fnGetSys) {
                XrInstCreateInfo ci{};
                ci.type = kXrTypeInstanceCreateInfo;
                std::snprintf(ci.applicationInfo.applicationName, sizeof(ci.applicationInfo.applicationName), "%s",
                              "ED-UP Launcher");
                ci.applicationInfo.applicationVersion = 1;
                std::snprintf(ci.applicationInfo.engineName, sizeof(ci.applicationInfo.engineName), "%s", "ED-UP");
                ci.applicationInfo.engineVersion = 1;
                ci.applicationInfo.apiVersion = kXrApiVersion10;

                XrInstance instance = 0;
                const XrResult cr = fnCreate(&ci, &instance);
                resultCode = static_cast<int>(cr);
                if (cr >= 0 && instance != 0) {
                    instanceCreated = true;
                    if (fnInstProps) {
                        XrInstProps ip{};
                        ip.type = kXrTypeInstanceProperties;
                        if (fnInstProps(instance, &ip) >= 0) {
                            ip.runtimeName[sizeof(ip.runtimeName) - 1] = '\0';
                            runtimeName = sanitizeSingleLine(ip.runtimeName);
                            runtimeVersion = narrowUtf8(formatXrVersion(ip.runtimeVersion));
                        }
                    }
                    XrSysGetInfo sgi{};
                    sgi.type = kXrTypeSystemGetInfo;
                    sgi.formFactor = kXrFormFactorHmd;
                    XrSystemId sysId = 0;
                    const XrResult sr = fnGetSys(instance, &sgi, &sysId);
                    resultCode = static_cast<int>(sr);
                    if (sr >= 0 && sysId != 0) {
                        headsetPresent = true;
                        if (fnSysProps) {
                            XrSysProps sp{};
                            sp.type = kXrTypeSystemProperties;
                            if (fnSysProps(instance, sysId, &sp) >= 0) {
                                sp.systemName[sizeof(sp.systemName) - 1] = '\0';
                                systemName = sanitizeSingleLine(sp.systemName);
                            }
                        }
                    }
                    fnDestroy(instance);
                }
            }
            FreeLibrary(loader);
        }
    }

    std::string payload;
    payload += "edup_openxr_probe=1\n";
    payload += std::string("loader_loaded=") + (loaderLoaded ? "1" : "0") + "\n";
    payload += std::string("instance_created=") + (instanceCreated ? "1" : "0") + "\n";
    payload += std::string("headset_present=") + (headsetPresent ? "1" : "0") + "\n";
    payload += "result_code=" + std::to_string(resultCode) + "\n";
    if (!runtimeName.empty()) payload += "runtime_name=" + runtimeName + "\n";
    if (!runtimeVersion.empty()) payload += "runtime_version=" + runtimeVersion + "\n";
    if (!systemName.empty()) payload += "system_name=" + systemName + "\n";
    writeOut(payload);
    return 0;
}

namespace {

bool usesWineOpenXrBridge(const VrProbeInputs& in) {
    return in.underWine && isWineOpenXrBridgePath(in.activeRuntimePath + L" " + in.activeManifest.runtimeName,
                                               in.activeManifest.libraryPath);
}

VrPlatform classifyActiveRuntime(const VrProbeInputs& in, bool wineBridge) {
    if (in.activeRuntimePath.empty()) return VrPlatform::Unknown;
    if (wineBridge && in.linuxHostManifest.valid && !in.linuxHostManifest.libraryPath.empty()) {
        const VrPlatform host = classifyVrPlatform(in.linuxHostManifest.runtimeName, in.linuxHostManifest.libraryPath);
        if (host != VrPlatform::Unknown && host != VrPlatform::Custom) return host;
    }
    return classifyVrPlatform(in.activeRuntimePath + L" " + in.activeManifest.runtimeName, in.activeManifest.libraryPath);
}

}  // namespace

VrHeadsetReport resolveVrHeadsetStatus(const VrProbeInputs& in) {
    VrHeadsetReport report;
    report.underWine = in.underWine;
    report.runtimeSource = in.runtimeSource;
    report.activeRuntimeFromEnv = in.activeRuntimeFromEnv;
    report.envDisagreesWithLocal = in.envDisagreesWithLocal;
    report.localConfigInvalid = in.localConfigInvalid;
    report.activeRuntimePath = in.activeRuntimePath;
    report.activeLibraryPath = in.activeManifest.libraryPath;
    report.activeManifestSha256 = in.activeManifest.contentSha256;
    report.usesWineBridge = usesWineOpenXrBridge(in);
    report.linuxHostRuntimePath = in.linuxHostManifest.jsonPath;
    if (in.linuxHostManifest.valid && !in.linuxHostManifest.libraryPath.empty()) {
        report.linuxHostManifestSha256 = in.linuxHostManifest.contentSha256;
        report.linuxHostRuntimeName = vrPlatformDisplayName(
            classifyVrPlatform(in.linuxHostManifest.runtimeName, in.linuxHostManifest.libraryPath),
            in.linuxHostManifest.runtimeName);
    }
    report.availableRuntimes = in.availableRuntimePaths;
    report.openCompositeInstalled = in.openVrShimIsOpenComposite;
    for (const std::string& proc : in.runningProcesses) {
        if (isKnownVrServiceProcess(proc) &&
            std::find(report.runningVrServices.begin(), report.runningVrServices.end(), proc) ==
                report.runningVrServices.end()) {
            report.runningVrServices.push_back(proc);
        }
    }

    if (in.localConfigInvalid) {
        report.status = VrStatusKind::Error;
        if (!in.usbHeadset.name.empty()) {
            report.headsetName = in.usbHeadset.name;
            report.headsetFromUsb = true;
        }
        return report;
    }

    // 1. Identify active OpenXR runtime.
    const bool hasActivePath = !in.activeRuntimePath.empty();
    if (!hasActivePath) {
        report.status = VrStatusKind::NotConfigured;
        report.activePlatform = VrPlatform::Unknown;
        if (!in.usbHeadset.name.empty()) {
            report.headsetName = in.usbHeadset.name;
            report.headsetFromUsb = true;
        }
        const VrPlatform running = findMismatchedRunningRuntime(VrPlatform::Unknown, in.runningProcesses);
        if (running != VrPlatform::Unknown) {
            report.mismatchRuntimeName = vrPlatformDisplayName(running);
        }
        return report;
    }

    const std::wstring fallbackCustomName =
        !in.activeManifest.runtimeName.empty()
            ? in.activeManifest.runtimeName
            : ((in.liveProbe.instanceCreated && !in.liveProbe.runtimeName.empty()) ? in.liveProbe.runtimeName
                                                                                   : stemOfPath(in.activeRuntimePath));
    report.activePlatform = classifyActiveRuntime(in, report.usesWineBridge);
    if (in.liveProbe.instanceCreated && !in.liveProbe.runtimeName.empty()) {
        const VrPlatform livePlat = classifyVrPlatform(in.liveProbe.runtimeName);
        if (livePlat != VrPlatform::Unknown && livePlat != VrPlatform::Custom) {
            // WiVRn builds on Monado's XRT state tracker and may report "Monado(XRT)"
            // from xrGetInstanceProperties; preserve WiVRn when already identified.
            if (!(report.activePlatform == VrPlatform::Wivrn && livePlat == VrPlatform::Monado)) {
                report.activePlatform = livePlat;
            }
        }
    }
    report.runtimeDisplayName = vrPlatformDisplayName(report.activePlatform, fallbackCustomName);
    report.runtimeVersion = in.liveProbe.runtimeVersion;

    if (!in.activeManifest.jsonExists) {
        report.status = VrStatusKind::NotConfigured;
        report.activeRuntimeMissingFile = true;
        if (!in.usbHeadset.name.empty()) {
            report.headsetName = in.usbHeadset.name;
            report.headsetFromUsb = true;
        }
        return report;
    }
    if (!in.activeManifest.valid) {
        report.status = VrStatusKind::Error;
        if (!in.usbHeadset.name.empty()) {
            report.headsetName = in.usbHeadset.name;
            report.headsetFromUsb = true;
        }
        return report;
    }
    if (!in.activeManifest.libraryPath.empty() && !in.activeManifest.libraryExists) {
        report.status = VrStatusKind::Error;
        report.activeLibraryMissingFile = true;
        if (!in.usbHeadset.name.empty()) {
            report.headsetName = in.usbHeadset.name;
            report.headsetFromUsb = true;
        }
        return report;
    }

    // 2. Detect companion streaming bridges and runtime mismatches.
    const bool activeServiceUp = isPlatformServiceRunning(report.activePlatform, in.runningProcesses);
    // Seeing a host service does not establish which runtime wineopenxr can reach from this prefix.
    const bool wineBridgeUnverified = report.usesWineBridge && report.activePlatform == VrPlatform::Custom;
    const VrStatusKind noHeadsetStatus = activeServiceUp ? VrStatusKind::Standby
        : wineBridgeUnverified ? VrStatusKind::RuntimeUnverified : VrStatusKind::RuntimeInactive;
    report.runningBridge =
        detectStreamingBridge(report.activePlatform, in.runningProcesses, in.openVrDrivers, in.liveProbe.systemName);
    if (report.runningBridge != VrPlatform::Unknown && report.runningBridge != report.activePlatform) {
        report.transportName = vrPlatformDisplayName(report.runningBridge);
    }

    const VrPlatform otherRunning = findMismatchedRunningRuntime(report.activePlatform, in.runningProcesses);
    if (otherRunning != VrPlatform::Unknown && !activeServiceUp) {
        report.runtimeMismatch = !wineBridgeUnverified;
        report.mismatchRuntimeName = vrPlatformDisplayName(otherRunning);
    }

    // 3. Resolve live status from out-of-process OpenXR probe -> running service -> USB hardware.
    if (in.liveProbe.attempted && in.liveProbe.loaderFound) {
        report.hasLiveResult = true;
        report.openXrResult = in.liveProbe.resultCode;
        report.liveProbeTimedOut = in.liveProbe.timedOut;
        if (in.liveProbe.timedOut) {
            report.status = VrStatusKind::Error;
            if (!in.usbHeadset.name.empty()) {
                report.headsetName = in.usbHeadset.name;
                report.headsetFromUsb = true;
            }
            return report;
        }
        if (in.liveProbe.instanceCreated && in.liveProbe.headsetPresent) {
            report.status = VrStatusKind::Ready;
            report.headsetName = cleanHeadsetDisplayName(in.liveProbe.systemName);
            if (report.headsetName.empty() && !in.usbHeadset.name.empty()) {
                report.headsetName = in.usbHeadset.name;
                report.headsetFromUsb = true;
            }
            return report;
        }
        if (in.liveProbe.instanceCreated && !in.liveProbe.headsetPresent) {
            if (in.liveProbe.resultCode == kXrErrorFormFactorUnavailable || in.liveProbe.resultCode == 0) {
                report.status = VrStatusKind::Standby;
            } else if (in.liveProbe.resultCode == kXrErrorRuntimeUnavailable ||
                       (in.underWine && in.liveProbe.resultCode == kXrErrorInstanceLost)) {
                // Under Wine/Proton, WiVRn and Monado IPC return XR_ERROR_INSTANCE_LOST (-13) while
                // waiting for a headset; on native Windows, -13 indicates a runtime fault (Error).
                report.status = noHeadsetStatus;
            } else {
                report.status = VrStatusKind::Error;
            }
            if (!in.usbHeadset.name.empty()) {
                report.headsetName = in.usbHeadset.name;
                report.headsetFromUsb = true;
            }
            return report;
        }
        if (report.usesWineBridge && in.liveProbe.resultCode == kXrErrorRuntimeUnavailable) {
            report.status = VrStatusKind::RuntimeUnverified;
            if (activeServiceUp) report.mismatchRuntimeName = vrPlatformDisplayName(report.activePlatform);
        } else if (in.liveProbe.resultCode == kXrErrorRuntimeUnavailable ||
                   in.liveProbe.resultCode == kXrErrorFormFactorUnavailable ||
                   (in.underWine && in.liveProbe.resultCode == kXrErrorInstanceLost)) {
            report.status = noHeadsetStatus;
        } else {
            report.status = VrStatusKind::Error;
        }
        if (!in.usbHeadset.name.empty()) {
            report.headsetName = in.usbHeadset.name;
            report.headsetFromUsb = true;
        }
        return report;
    }

    if (!in.usbHeadset.name.empty()) {
        report.headsetName = in.usbHeadset.name;
        report.headsetFromUsb = true;
    }
    // Under Wine, a running service only establishes runtime activity. A live probe is needed to check the headset.
    report.status = in.underWine && activeServiceUp ? VrStatusKind::HeadsetUnverified : noHeadsetStatus;
    return report;
}

VrHeadsetReport mergeStaticRefreshWithLive(const VrHeadsetReport& freshStatic, const VrHeadsetReport& previous,
                                            ULONGLONG liveAgeMs) {
    if (freshStatic.hasLiveResult || !previous.hasLiveResult) return freshStatic;
    if (freshStatic.status == VrStatusKind::NotConfigured || freshStatic.status == VrStatusKind::Error ||
        freshStatic.localConfigInvalid || freshStatic.activeRuntimeMissingFile ||
        freshStatic.activeLibraryMissingFile) {
        return freshStatic;
    }
    const bool sameRuntimePath = freshStatic.underWine && isAbsolutePosixPath(freshStatic.activeRuntimePath)
                                     ? freshStatic.activeRuntimePath == previous.activeRuntimePath
                                     : pathsMatchCaseInsensitive(freshStatic.activeRuntimePath, previous.activeRuntimePath);
    if (!sameRuntimePath || (freshStatic.underWine &&
        (freshStatic.activeManifestSha256 != previous.activeManifestSha256 ||
         freshStatic.usesWineBridge != previous.usesWineBridge))) {
        return freshStatic;
    }
    // Both the Windows bridge and the Linux active_runtime.json link can keep the same path
    // when the native loader changes runtimes. Without readable metadata there is no cache key.
    if (freshStatic.usesWineBridge && (freshStatic.linuxHostManifestSha256.empty() ||
        freshStatic.linuxHostManifestSha256 != previous.linuxHostManifestSha256 ||
        freshStatic.linuxHostRuntimePath != previous.linuxHostRuntimePath)) {
        return freshStatic;
    }

    const bool serviceIsActive = freshStatic.status == (freshStatic.underWine
        ? VrStatusKind::HeadsetUnverified : VrStatusKind::Standby);
    const bool stillActive =
        serviceIsActive ||
        (freshStatic.underWine && !freshStatic.usesWineBridge && freshStatic.activeRuntimeFromEnv &&
         freshStatic.activePlatform != VrPlatform::SteamVr);
    // Once the runtime's service stops, neither a live Ready nor a live timeout describes it any more.
    if (!stillActive) return freshStatic;

    if (previous.liveProbeTimedOut) {
        VrHeadsetReport out = freshStatic;
        out.hasLiveResult = true;
        out.liveProbeTimedOut = true;
        out.status = VrStatusKind::Error;
        out.openXrResult = previous.openXrResult;
        if (out.runtimeDisplayName.empty() && !previous.runtimeDisplayName.empty()) {
            out.runtimeDisplayName = previous.runtimeDisplayName;
        }
        if (!previous.runtimeVersion.empty()) out.runtimeVersion = previous.runtimeVersion;
        return out;
    }

    // A Wine/Proton runtime process can outlast the headset connection. Static polls do not renew live evidence.
    constexpr ULONGLONG kLiveResultLifetimeMs = 30000;
    const bool bridgeUnavailable = previous.status == VrStatusKind::RuntimeUnverified &&
                                   previous.openXrResult == kXrErrorRuntimeUnavailable;
    if ((freshStatic.underWine && liveAgeMs >= kLiveResultLifetimeMs) ||
        (serviceIsActive && (previous.status == VrStatusKind::RuntimeInactive ||
                             (previous.status == VrStatusKind::RuntimeUnverified && !bridgeUnavailable)))) {
        return freshStatic;
    }
    VrHeadsetReport out = freshStatic;
    out.hasLiveResult = true;
    out.status = previous.status;
    out.openXrResult = previous.openXrResult;
    out.activePlatform = previous.activePlatform;
    if (bridgeUnavailable) out.mismatchRuntimeName = previous.mismatchRuntimeName;
    if (!previous.runtimeDisplayName.empty()) out.runtimeDisplayName = previous.runtimeDisplayName;
    if (!previous.runtimeVersion.empty()) out.runtimeVersion = previous.runtimeVersion;
    if (!previous.headsetName.empty() && !previous.headsetFromUsb) {
        out.headsetName = previous.headsetName;
        out.headsetFromUsb = false;
    }
    if (out.transportName.empty() && !previous.transportName.empty()) {
        out.transportName = previous.transportName;
        out.runningBridge = previous.runningBridge;
    }
    return out;
}

VrPreflightWarning evaluateVrLaunchPreflight(const VrHeadsetReport& report) {
    if (report.status == VrStatusKind::Checking) return VrPreflightWarning::None;
    if (report.localConfigInvalid) return VrPreflightWarning::InvalidLocalConfig;
    if (report.activeLibraryMissingFile) return VrPreflightWarning::MissingRuntimeLibrary;
    if (report.status == VrStatusKind::NotConfigured) {
        return report.activeRuntimeMissingFile ? VrPreflightWarning::MissingRuntimeFile
                                               : VrPreflightWarning::NoRuntime;
    }
    return VrPreflightWarning::None;
}

std::wstring redactUserPath(const std::wstring& path) {
    if (path.empty()) return {};
    std::wstring out = path;
    auto isSep = [](wchar_t c) { return c == L'\\' || c == L'/'; };

    auto readComp = [&](size_t& p, std::wstring* compOut) -> bool {
        const size_t sepStart = p;
        while (p < out.size() && isSep(out[p])) ++p;
        if (p == sepStart || p >= out.size()) return false;
        const size_t start = p;
        while (p < out.size() && !isSep(out[p])) ++p;
        *compOut = toLowerW(out.substr(start, p - start));
        return true;
    };

    auto redactNextSegment = [&](size_t p) -> size_t {
        const size_t sepStart = p;
        while (p < out.size() && isSep(out[p])) ++p;
        if (p == sepStart || p >= out.size()) return p;
        const size_t userStart = p;
        while (p < out.size() && !isSep(out[p])) ++p;
        if (p > userStart) {
            out.replace(userStart, p - userStart, L"<user>");
            return userStart + 6;
        }
        return p;
    };

    // 1. Anchor profile directories to path roots (X:\, \\?\X:\, \??\X:\, leading /, UNC \\host\,
    //    \\?\UNC\host\, and WSL \\wsl.localhost\<distro>\) so unrelated subdirectories such as
    //    D:\Games\Home\Elite are not redacted, while handling mixed/doubled separators and
    //    immutable-Linux /var/home/<user> paths.
    size_t pos = 0;
    bool unc = false;
    const bool hasDevicePrefix =
        out.size() >= 4 && isSep(out[0]) &&
        ((isSep(out[1]) && (out[2] == L'?' || out[2] == L'.')) || (out[1] == L'?' && out[2] == L'?')) &&
        isSep(out[3]);
    if (hasDevicePrefix && out.size() >= 8 && toLowerW(out.substr(4, 3)) == L"unc" && isSep(out[7])) {
        pos = 7;
        unc = true;
    } else if (hasDevicePrefix && out.size() >= 6 && std::iswalpha(out[4]) && out[5] == L':') {
        pos = 6;
    } else if (out.size() >= 2 && std::iswalpha(out[0]) && out[1] == L':') {
        pos = 2;
    } else if (out.size() >= 2 && isSep(out[0]) && isSep(out[1])) {
        pos = 0;
        unc = true;
    }

    auto redactRootUser = [&](size_t startPos) {
        std::wstring first;
        if (!readComp(startPos, &first)) return;
        bool atUserParent = (first == L"users" || first == L"home");
        if (!atUserParent && first == L"var") {
            std::wstring second;
            if (readComp(startPos, &second) && second == L"home") atUserParent = true;
        }
        if (atUserParent) redactNextSegment(startPos);
    };

    if (unc) {
        std::wstring host;
        if (readComp(pos, &host)) {
            if (host == L"wsl.localhost" || host == L"wsl$") {
                std::wstring distro;
                if (readComp(pos, &distro)) redactRootUser(pos);
            } else {
                std::wstring share;
                if (readComp(pos, &share)) {
                    if (share == L"users") {
                        redactNextSegment(pos);
                    } else {
                        std::wstring next;
                        if (readComp(pos, &next) && next == L"users") redactNextSegment(pos);
                    }
                }
            }
        }
    } else {
        redactRootUser(pos);
    }

    // 2. Also redact Wine/Proton prefix profile paths (...\drive_c\users\<user>\...) anywhere in
    //    the path so prefixes outside /home and multi-occurrence paths do not leak usernames.
    size_t scan = 0;
    while (scan < out.size()) {
        const size_t sep = out.find_first_of(L"\\/", scan);
        if (sep == std::wstring::npos) break;
        size_t p = sep;
        std::wstring comp;
        if (!readComp(p, &comp)) break;
        if (comp == L"drive_c") {
            size_t afterDriveC = p;
            std::wstring next;
            if (readComp(afterDriveC, &next) && next == L"users") {
                scan = redactNextSegment(afterDriveC);
                continue;
            }
        }
        scan = p;
    }
    return out;
}

std::string formatVrEnvironmentSnapshot(const VrHeadsetReport& report) {
    auto statusName = [](VrStatusKind kind) -> const char* {
        switch (kind) {
            case VrStatusKind::Ready: return "ready";
            case VrStatusKind::Standby: return "standby";
            case VrStatusKind::HeadsetUnverified: return "headset_unverified";
            case VrStatusKind::RuntimeUnverified: return "runtime_unverified";
            case VrStatusKind::RuntimeInactive: return "runtime_inactive";
            case VrStatusKind::NotConfigured: return "not_configured";
            case VrStatusKind::Error: return "error";
            case VrStatusKind::Checking:
            default: return "checking";
        }
    };
    auto preflightName = [](VrPreflightWarning w) -> const char* {
        switch (w) {
            case VrPreflightWarning::NoRuntime: return "no_runtime";
            case VrPreflightWarning::MissingRuntimeFile: return "missing_runtime_file";
            case VrPreflightWarning::MissingRuntimeLibrary: return "missing_runtime_library";
            case VrPreflightWarning::InvalidLocalConfig: return "invalid_local_config";
            case VrPreflightWarning::None:
            default: return "none";
        }
    };
    auto sourceName = [](EffectiveRuntimeSource src) -> const char* {
        switch (src) {
            case EffectiveRuntimeSource::Registry: return "registry";
            case EffectiveRuntimeSource::EnvVar: return "XR_RUNTIME_JSON";
            case EffectiveRuntimeSource::LocalExplicit: return "edup_openxr.ini";
            case EffectiveRuntimeSource::LocalConfigInvalid: return "edup_openxr.ini (invalid)";
            case EffectiveRuntimeSource::None:
            default: return "(none)";
        }
    };

    std::string out;
    out += "ED-UP VR Environment Snapshot\r\n";
    out += "=============================\r\n";
    out += std::string("status: ") + statusName(report.status) + "\r\n";
    out += std::string("preflight_warning: ") + preflightName(evaluateVrLaunchPreflight(report)) + "\r\n";
    out += "runtime: " +
           (report.runtimeDisplayName.empty() ? std::string("(none)")
                                              : narrowUtf8(report.runtimeDisplayName) +
                                                    (report.runtimeVersion.empty()
                                                         ? std::string()
                                                         : " " + narrowUtf8(report.runtimeVersion))) +
           "\r\n";
    out += std::string("runtime_source: ") + sourceName(report.runtimeSource) + "\r\n";
    if (report.envDisagreesWithLocal) {
        out += "env_disagrees_with_local: yes\r\n";
    }
    if (!report.activeRuntimePath.empty()) {
        out += "active_runtime_json: " + narrowUtf8(redactUserPath(report.activeRuntimePath)) +
               (report.activeRuntimeMissingFile ? " [MISSING]" : "") + "\r\n";
    }
    if (!report.activeLibraryPath.empty()) {
        out += "active_runtime_library: " + narrowUtf8(redactUserPath(report.activeLibraryPath)) +
               (report.activeLibraryMissingFile ? " [MISSING]" : "") + "\r\n";
    }
    if (!report.linuxHostRuntimeName.empty()) {
        out += "linux_host_runtime: " + narrowUtf8(report.linuxHostRuntimeName) + "\r\n";
    }
    if (!report.linuxHostRuntimePath.empty()) {
        out += "linux_host_runtime_json: " + narrowUtf8(redactUserPath(report.linuxHostRuntimePath)) + "\r\n";
    }
    out += "headset: " +
           (report.headsetName.empty() ? std::string("(none)") : narrowUtf8(report.headsetName)) + "\r\n";
    out += std::string("headset_source: ") +
           (report.headsetName.empty() ? "(none)" : (report.headsetFromUsb ? "usb" : "openxr")) + "\r\n";
    if (!report.transportName.empty()) {
        out += "transport: " + narrowUtf8(report.transportName) + "\r\n";
    }
    if (report.liveProbeTimedOut) {
        out += "live_probe_timeout: yes\r\n";
    }
    if (report.openXrResult != 0) {
        out += "openxr_result: " + std::to_string(report.openXrResult) + "\r\n";
    }
    out += std::string("runtime_mismatch: ") +
           (report.runtimeMismatch ? ("yes (" + narrowUtf8(report.mismatchRuntimeName) + ")") : "no") + "\r\n";
    out += std::string("opencomposite_installed: ") + (report.openCompositeInstalled ? "yes" : "no") + "\r\n";
    out += std::string("under_wine: ") + (report.underWine ? "yes" : "no") + "\r\n";

    out += "running_vr_services: ";
    if (report.runningVrServices.empty()) {
        out += "(none)\r\n";
    } else {
        for (size_t i = 0; i < report.runningVrServices.size(); ++i) {
            if (i > 0) out += ", ";
            out += report.runningVrServices[i];
        }
        out += "\r\n";
    }

    if (!report.availableRuntimes.empty()) {
        out += "available_openxr_runtimes:\r\n";
        for (const std::wstring& rt : report.availableRuntimes) {
            out += "  - " + narrowUtf8(redactUserPath(rt)) + "\r\n";
        }
    }
    return out;
}

VrHeadsetReport probeVrHeadset(const VrProbeOptions& options) {
    VrProbeInputs in;
    in.underWine = runningUnderWine();

    auto readEnvW = [](const wchar_t* name) -> std::wstring {
        wchar_t buf[2048]{};
        const DWORD n = GetEnvironmentVariableW(name, buf, static_cast<DWORD>(sizeof(buf) / sizeof(buf[0])));
        return (n > 0 && n < sizeof(buf) / sizeof(buf[0])) ? std::wstring(buf, n) : std::wstring();
    };

    // Layer 1: Effective OpenXR runtime via EDVR's own native_local_config.h parser.
    edvr::openxr::LocalConfig localCfg;
    const edvr::openxr::LocalConfigResult localRes = readInstallLocalOpenXrConfig(options.gameDir, &localCfg);

    const std::wstring envRuntime = trimW(readEnvW(L"XR_RUNTIME_JSON"));
    std::wstring regRuntime = readRegString(HKEY_LOCAL_MACHINE, L"SOFTWARE\\Khronos\\OpenXR\\1", L"ActiveRuntime");
    if (regRuntime.empty()) {
        regRuntime = readRegString(HKEY_CURRENT_USER, L"SOFTWARE\\Khronos\\OpenXR\\1", L"ActiveRuntime");
    }

    const EffectiveRuntimeSelection sel =
        resolveEffectiveOpenXrRuntime(localRes, localCfg, envRuntime, regRuntime, in.underWine);
    in.runtimeSource = sel.source;
    in.activeRuntimePath = sel.activeRuntimePath;
    in.activeRuntimeFromEnv = sel.activeRuntimeFromEnv;
    in.envDisagreesWithLocal = sel.envDisagreesWithLocal;
    in.localConfigInvalid = sel.localConfigInvalid;
    in.availableRuntimePaths = readAvailableOpenXrRuntimes();

    // Under Wine/Proton, also inspect the Linux host XDG active_runtime.json chain:
    //  - when no Windows runtime is configured, record the host Linux manifest for diagnostics and
    //    card guidance without hiding NotConfigured / NoRuntime (Elite's Windows openxr_loader.dll
    //    can only reach a host runtime through Proton's wineopenxr registry entry or XR_RUNTIME_JSON);
    //  - when Windows points at Proton's wineopenxr bridge, read the host manifest as a
    //    platform hint so WiVRn / Monado / SteamVR behind wineopenxr is identified accurately.
    const WineOpenXrEnvironment host = in.underWine ? readWineOpenXrEnvironment(readEnvW) : WineOpenXrEnvironment{};

    auto libraryPresentForManifest = [&](const std::wstring& libPath) -> bool {
        if (libPath.empty()) return true;
        // A bare library filename with no separator is resolved by the OS dynamic loader search path.
        if (!hasPathSeparatorW(libPath)) return true;
        const std::wstring libFs = normalizeWinePosixPath(libPath, in.underWine);
        // Under Wine/Proton (especially Steam Pressure Vessel / Flatpak containers), Wine's Z:\
        // filesystem view does not always match the host namespace where a native Linux .so lives.
        // Treating POSIX .so paths as present fails safe against false MissingRuntimeLibrary
        // warnings (at the trade-off of not catching a deleted host .so statically).
        return fileExists(libFs) || (in.underWine && isPosixSharedLibraryPath(libPath));
    };

    if (!in.localConfigInvalid && !in.activeRuntimePath.empty()) {
        const std::wstring fsPath = normalizeWinePosixPath(in.activeRuntimePath, in.underWine);
        in.activeManifest.jsonPath = in.activeRuntimePath;
        in.activeManifest.jsonExists = fileExists(fsPath);
        if (in.activeManifest.jsonExists) {
            std::string jsonText;
            if (readUtf8TextFile(fsPath, &jsonText)) {
                in.activeManifest = parseOpenXrRuntimeJson(jsonText, fsPath);
                in.activeManifest.jsonExists = true;
                in.activeManifest.libraryExists = libraryPresentForManifest(in.activeManifest.libraryPath);
            }
        }
    }
    const bool wineBridge = usesWineOpenXrBridge(in);
    if (!in.localConfigInvalid && in.underWine && (in.activeRuntimePath.empty() || wineBridge)) {
        const bool posixOverride = !envRuntime.empty() && envRuntime[0] == L'/';
        if (!posixOverride) {
            in.linuxHostManifest = readFirstLinuxOpenXrManifest(
                linuxOpenXrManifestCandidates(host.configHome, host.home, host.configDirs));
        } else if (isAbsolutePosixPath(envRuntime)) {
            in.linuxHostManifest = readFirstLinuxOpenXrManifest({normalizeWinePosixPath(envRuntime, true)}, true);
        }
    }

    // Layer 2: Running VR runtime & streaming bridge processes (+ Linux compositor IPC sockets under Wine).
    bool procSnapshotOk = false;
    in.runningProcesses = snapshotRunningProcesses(in.underWine, &procSnapshotOk);
    if (in.underWine) {
        const std::wstring& xdgRuntimeDir = host.runtimeDir;
        if (!xdgRuntimeDir.empty()) {
            auto hasAnySocket = [](const std::vector<std::wstring>& paths) {
                for (const std::wstring& p : paths) {
                    if (fileExists(p)) return true;
                }
                return false;
            };
            if (!hasProcess(in.runningProcesses, "wivrn-server") &&
                hasAnySocket(linuxCompositorSocketPaths(xdgRuntimeDir, VrPlatform::Wivrn))) {
                in.runningProcesses.push_back("wivrn-ipc");
            }
            if (!hasProcess(in.runningProcesses, "monado-service") &&
                hasAnySocket(linuxCompositorSocketPaths(xdgRuntimeDir, VrPlatform::Monado))) {
                in.runningProcesses.push_back("monado-ipc");
            }
        }
    }

    // Layer 3: Active OpenVR shim check for OpenComposite in the selected install.
    in.openVrShimIsOpenComposite = detectInstallOpenCompositeActive(options.gameDir);

    // Layer 4: USB PnP hardware detection (fast, zero auto-launch).
    in.usbHeadset = scanUsbVrHeadsets();

    // Layer 5: SteamVR openvrpaths.vrpath (external drivers like ALVR).
    bool loadedVrPath = false;
    const std::wstring localAppData = localAppDataDir();
    if (!localAppData.empty()) {
        const std::wstring vrpathFile = joinPath(localAppData, L"openvr\\openvrpaths.vrpath");
        std::string vrpathText;
        if (readUtf8TextFile(vrpathFile, &vrpathText)) {
            in.openVrDrivers = parseOpenVrExternalDrivers(vrpathText);
            loadedVrPath = true;
        }
    }
    if (!loadedVrPath && in.underWine) {
        std::wstring linuxVrPath = trimW(readEnvW(L"VR_PATHREG_OVERRIDE"));
        if (!linuxVrPath.empty()) {
            linuxVrPath = normalizeWinePosixPath(linuxVrPath, true);
        } else if (isAbsolutePosixPath(host.configHome)) {
            linuxVrPath = joinPath(normalizeWinePosixPath(host.configHome, true), L"openvr\\openvrpaths.vrpath");
        } else if (const std::wstring configDir = wineHomeConfigDir(host.home); !configDir.empty()) {
            linuxVrPath = joinPath(configDir, L"openvr\\openvrpaths.vrpath");
        }
        std::string vrpathText;
        if (!linuxVrPath.empty() && readUtf8TextFile(linuxVrPath, &vrpathText)) {
            in.openVrDrivers = parseOpenVrExternalDrivers(vrpathText);
        }
    }

    // Layer 6: Out-of-process live OpenXR query ONLY when safe:
    // - allowed by caller and never while explicitly elevated (defense in depth: also check
    //   isElevatedForPlay(), the rule Play uses; a UAC-disabled admin is not refused)
    // - process snapshot succeeded and EliteDangerous64.exe is not running anywhere (fail-closed)
    // - local edup_openxr.ini is valid, runtime manifest is valid & library exists
    // - active runtime service is already running (never auto-boot SteamVR)
    // - signed release manifest is adopted (child re-verifies signature & loader SHA-256 itself)
    const bool elevated = options.isElevated || isElevatedForPlay();
    const VrPlatform activePlatform = classifyActiveRuntime(in, wineBridge);
    const bool manifestReadyForLive =
        in.activeManifest.jsonExists && in.activeManifest.valid &&
        (in.activeManifest.libraryPath.empty() || in.activeManifest.libraryExists);
    if (options.allowLiveProbe && options.hasSignedLoader && !elevated && procSnapshotOk &&
        !in.localConfigInvalid && manifestReadyForLive &&
        shouldRunLiveOpenXrProbe(activePlatform, in.runningProcesses, in.underWine,
                              in.activeRuntimeFromEnv && !wineBridge)) {
        const std::wstring selfExe = currentModulePath();
        if (!selfExe.empty()) {
            std::wstring cmdLine = quoteArg(selfExe) + L" --probe-openxr";
            if (!options.gameDir.empty()) cmdLine += L" --dir " + quoteArg(options.gameDir);
            if (!options.dataRoot.empty()) cmdLine += L" --data-root " + quoteArg(options.dataRoot);
            in.liveProbe = runOpenXrProbeSubprocess(selfExe, cmdLine, sel.childEnvAction, sel.childEnvRuntimePath,
                                                    options.liveProbeTimeoutMs, options.cancelEvent);
        }
    }

    return resolveVrHeadsetStatus(in);
}

}  // namespace edvr::installer
