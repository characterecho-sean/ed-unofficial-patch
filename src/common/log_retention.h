// Old logs are removed as the game starts, so edup_logs stops growing (log.keep_sessions).
//
// WHY. Every launch writes new files and nothing removed them: a graphics log (up to log.max_mb with its tail segments,
// log_rotate.h) and, in VR, a runtime log of up to 8 MB (src\openxr\native_trace.h). log.max_mb bounds one session, not the folder.
//
// The graphics proxy is the one owner, for the runtime's logs too: it is loaded in every launch, before the runtime opens its own.
//
// Only names ED-UP writes are ever removed:
//
//   edvr_<gfx|openxr|vr>_YYYYMMDD_HHMMSS[_mmm_<pid>][.tail-NNN].log
//
// ("vr" is the kind builds before the OpenXR runtime wrote.) A session is that name without its tail, and its files go or stay
// together. The newest `keep` sessions of each kind stay, so a run of one kind cannot push out the other. Captures, dumps,
// subfolders and renamed logs are left alone.
#pragma once

#include <windows.h>

#include <algorithm>
#include <cstddef>
#include <functional>
#include <map>
#include <string>
#include <vector>

namespace edvr {

// The kind and the session of a log ED-UP wrote; false for any other name.
inline bool logSessionFromName(const std::wstring& name, std::wstring* kind, std::wstring* session) {
    size_t at = 0;
    const auto literal = [&](const wchar_t* text) {
        const std::wstring want(text);
        if (name.compare(at, want.size(), want) != 0) return false;
        at += want.size();
        return true;
    };
    // At least `least` and at most `most` digits.
    const auto digits = [&](size_t least, size_t most) {
        size_t n = 0;
        while (at < name.size() && n < most && name[at] >= L'0' && name[at] <= L'9') ++at, ++n;
        return n >= least;
    };
    if (!literal(L"edvr_")) return false;
    const wchar_t* found = nullptr;
    for (const wchar_t* k : {L"gfx", L"openxr", L"vr"}) {
        if (literal((std::wstring(k) + L"_").c_str())) {
            found = k;
            break;
        }
    }
    if (!found || !digits(8, 8) || !literal(L"_") || !digits(6, 6)) return false;
    if (literal(L"_") && (!digits(3, 3) || !literal(L"_") || !digits(1, 10))) return false;
    const size_t end = at;
    if (literal(L".tail-") && !digits(3, 10)) return false;
    if (!literal(L".log") || at != name.size()) return false;
    *kind = found;
    *session = name.substr(0, end);
    return true;
}

// Of these file names, the ones belonging to a session older than the newest `keep` of its kind. keep <= 0 removes nothing.
// Sessions are ordered by the stamp in the name, not the file time: a copied or touched log keeps its place.
inline std::vector<std::wstring> logFilesToRemove(const std::vector<std::wstring>& names, int keep) {
    std::vector<std::wstring> out;
    if (keep <= 0) return out;
    // kind -> session, newest first -> its files. Within a kind the stamps are fixed width, so the names sort by time.
    std::map<std::wstring, std::map<std::wstring, std::vector<std::wstring>, std::greater<std::wstring>>> kinds;
    for (const std::wstring& name : names) {
        std::wstring kind, session;
        if (logSessionFromName(name, &kind, &session)) kinds[kind][session].push_back(name);
    }
    for (const auto& kind : kinds) {
        int seen = 0;
        for (const auto& session : kind.second) {
            if (++seen <= keep) continue;
            out.insert(out.end(), session.second.begin(), session.second.end());
        }
    }
    return out;
}

struct LogPruneResult {
    unsigned removed = 0;
    unsigned failed = 0;   // in use or not permitted; tried again at the next start
};

// Removes them from one folder. A missing folder is nothing to do.
inline LogPruneResult pruneLogFolder(const std::wstring& dir, int keep) {
    LogPruneResult result;
    if (keep <= 0 || dir.empty()) return result;
    std::vector<std::wstring> names;
    WIN32_FIND_DATAW found{};
    const HANDLE find = FindFirstFileW((dir + L"\\edvr_*.log").c_str(), &found);
    if (find == INVALID_HANDLE_VALUE) return result;
    do {
        if (!(found.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) names.emplace_back(found.cFileName);
    } while (FindNextFileW(find, &found));
    FindClose(find);
    for (const std::wstring& name : logFilesToRemove(names, keep)) {
        if (DeleteFileW((dir + L"\\" + name).c_str()))
            ++result.removed;
        else
            ++result.failed;
    }
    return result;
}

}  // namespace edvr
