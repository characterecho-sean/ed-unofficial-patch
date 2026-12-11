#include "fidelityfx_runtime.h"

#if EDVR_HAVE_FSR4
#include "load_proc.h"

#include <array>
#include <cstdio>
#include <cwchar>
#include <mutex>

namespace edvr {
namespace {

std::mutex g_loaderMutex;
FidelityFxApi g_api;
HMODULE g_loader = nullptr;  // deliberately mapped for the process lifetime

bool runtimePath(const wchar_t* name, wchar_t (&path)[MAX_PATH], char* why, size_t size) {
    HMODULE self = nullptr;
    if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                           reinterpret_cast<LPCWSTR>(&fidelityFxLoad), &self)) {
        std::snprintf(why, size, "ED-UP module for AMD's runtime could not be located");
        return false;
    }
    const DWORD length = GetModuleFileNameW(self, path, MAX_PATH);
    wchar_t* slash = length && length < MAX_PATH ? wcsrchr(path, L'\\') : nullptr;
    if (!slash || static_cast<size_t>(slash + 1 - path) + wcslen(name) >= MAX_PATH) {
        std::snprintf(why, size, "ED-UP module directory for AMD's runtime is unavailable or too long");
        return false;
    }
    slash[1] = L'\0';
    wcscat_s(path, name);
    return true;
}

bool inspect(const wchar_t* path, const wchar_t* name, char* why, size_t size) {
    const DWORD attributes = GetFileAttributesW(path);
    if (attributes != INVALID_FILE_ATTRIBUTES && !(attributes & FILE_ATTRIBUTE_DIRECTORY)) return true;
    std::snprintf(why, size, "%ls is missing or unreadable beside ED-UP", name);
    return false;
}

}  // namespace

bool fidelityFxRequireFile(const wchar_t* name, char* why, size_t size) {
    wchar_t path[MAX_PATH]{};
    return runtimePath(name, path, why, size) && inspect(path, name, why, size);
}

bool fidelityFxLoad(FidelityFxApi& api, char* why, size_t size) {
    std::lock_guard<std::mutex> lock(g_loaderMutex);
    if (g_api.create) { api = g_api; return true; }
    constexpr const wchar_t* name = L"amd_fidelityfx_loader_dx12.dll";
    wchar_t path[MAX_PATH]{};
    if (!runtimePath(name, path, why, size) || !inspect(path, name, why, size)) return false;
    // A failed initialization also keeps the mapping: loading a signed ML
    // provider and then unloading it has no proven safe detach path.
    if (!g_loader) g_loader = LoadLibraryExW(path, nullptr,
        LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_DEFAULT_DIRS);
    if (!g_loader) {
        std::snprintf(why, size, "AMD's loader could not be loaded (Win32=%lu)", GetLastError());
        return false;
    }
    wchar_t loaded[MAX_PATH]{};
    const DWORD length = GetModuleFileNameW(g_loader, loaded, MAX_PATH);
    if (!length || length >= MAX_PATH || _wcsicmp(loaded, path) != 0) {
        std::snprintf(why, size, "AMD's loader resolved to another module");
        return false;
    }
    FidelityFxApi found;
    if (!loadProc(g_loader, "ffxCreateContext", found.create) ||
        !loadProc(g_loader, "ffxDestroyContext", found.destroy) ||
        !loadProc(g_loader, "ffxConfigure", found.configure) ||
        !loadProc(g_loader, "ffxQuery", found.query) ||
        !loadProc(g_loader, "ffxDispatch", found.dispatch)) {
        std::snprintf(why, size, "AMD's loader lacks a required ffx-api export");
        return false;
    }
    HMODULE pinned = nullptr;
    if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_PIN,
                            reinterpret_cast<LPCWSTR>(found.create), &pinned) || pinned != g_loader) {
        std::snprintf(why, size, "AMD's loader could not be pinned for SR/FG context lifetime");
        return false;
    }
    api = g_api = found;
    return true;
}

bool fidelityFxProviders(const FidelityFxApi& api, ID3D12Device* device, uint64_t type,
                         std::vector<FidelityFxProvider>& providers, char* why, size_t size) {
    std::lock_guard<std::mutex> lock(g_loaderMutex);
    providers.clear();
    ffxQueryDescGetVersions query{};
    query.header.type = FFX_API_QUERY_DESC_TYPE_GET_VERSIONS;
    query.createDescType = type;
    query.device = device;
    uint64_t count = 0;
    query.outputCount = &count;
    ffxReturnCode_t rc = api.query(nullptr, &query.header);
    if (rc != FFX_API_RETURN_OK) {
        std::snprintf(why, size, "AMD provider count query failed (rc=%u, count=%llu)",
                      unsigned(rc), static_cast<unsigned long long>(count));
        return false;
    }
    if (count > 32) count = 32;  // preserve the SR owner's bounded query
    if (!count) return true;
    std::array<uint64_t, 32> ids{};
    std::array<const char*, 32> names{};
    const uint64_t capacity = count;
    query.versionIds = ids.data();
    query.versionNames = names.data();
    rc = api.query(nullptr, &query.header);
    if (rc != FFX_API_RETURN_OK) {
        std::snprintf(why, size, "AMD provider list query failed (rc=%u)", unsigned(rc));
        return false;
    }
    const uint64_t returned = count < capacity ? count : capacity;
    for (size_t i = 0; i < static_cast<size_t>(returned); ++i)
        providers.push_back({ids[i], names[i] ? names[i] : ""});
    return true;
}

}  // namespace edvr
#endif
