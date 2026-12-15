// installer_test -- the installer's decisions, over folders nobody can arrange
// on demand.
//
// Every interesting case this installer exists for is a state of somebody
// else's machine: EDHM already holding the d3d11.dll name, another mod's
// installer having overwritten ours, a game update that put the stock
// openvr_api.dll back over ours, an original OpenVR runtime lost to a double
// rename, an edup.ini full of values tuned in a headset that an update must not
// throw away. None of them can be produced to order on the machine doing the
// build, and every one of them is a folder somebody would have to repair by
// hand if the installer got it wrong.
//
// So the planner is a pure function of a Survey, and this builds the Surveys.
// The apply engine is exercised for real, in a scratch folder, including the
// case that matters most: a failure AFTER the game's openvr_api.dll has been
// renamed out of the way must put it back, because the alternative is a folder
// with no openvr_api.dll at all.
//
// Usage: installer_test.exe <repo root> <scratch dir>
#include <windows.h>
#include <shellapi.h>
#include <shlobj.h>
#include <tlhelp32.h>

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <cwctype>
#include <string>
#include <thread>
#include <vector>

#include "../../src/common/iniedit.h"
#include "../../src/installer/app.h"
#include "../../src/installer/apply.h"
#include "../../src/installer/edhm_d3dx.h"
#include "../../src/installer/plan.h"
#include "../../src/installer/probe.h"
#include "../../src/installer/logbundle.h"
#include "native_contract_cases.h"
#include "native_apply_cases.h"
#include "../../src/installer/mirror.h"
#include "../../src/installer/settings.h"

using namespace edvr::installer;
// The ini merge lives in common now (src/common/iniedit.h, shared with the
// in-headset menu), in the plain edvr namespace.
using namespace edvr;

static int g_fails = 0;

static void ok(const char* what) { printf("  ok    %s\n", what); }

static void fail(const char* what, const std::string& detail) {
    printf("  FAIL  %s -- %s\n", what, detail.c_str());
    ++g_fails;
}

static void check(bool condition, const char* what, const std::string& detail = std::string()) {
    if (condition)
        ok(what);
    else
        fail(what, detail.empty() ? "condition was false" : detail);
}

static void expectEq(const std::string& got, const std::string& want, const char* what) {
    if (got == want)
        ok(what);
    else
        fail(what, "got \"" + got + "\", wanted \"" + want + "\"");
}

// ---------------------------------------------------------------------------
// helpers
// ---------------------------------------------------------------------------

static std::string readAll(const std::wstring& path) { return readTextFile(path); }

static bool writeAll(const std::wstring& path, const std::string& text) {
    // Somebody else having the file open for a moment is a sharing violation here,
    // or an access denial where they had just deleted it: the real-time scanner and
    // the search indexer look at every file that was just written, and a helper
    // that gave up on the first one left the OLD bytes in the file for the case
    // that followed to trip over ("the original is exactly as it was -- got ''",
    // three runs in twenty under a stand-in scanner). Tried again for up to two
    // seconds; any other failure -- no such folder, a read-only file -- is final.
    HANDLE f = INVALID_HANDLE_VALUE;
    for (int i = 0; i < 400; ++i) {
        f = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
                        FILE_ATTRIBUTE_NORMAL, nullptr);
        if (f != INVALID_HANDLE_VALUE) break;
        const DWORD error = GetLastError();
        if (error != ERROR_SHARING_VIOLATION && error != ERROR_ACCESS_DENIED &&
            error != ERROR_LOCK_VIOLATION)
            break;
        Sleep(5);
    }
    if (f == INVALID_HANDLE_VALUE) return false;
    DWORD written = 0;
    const BOOL good = WriteFile(f, text.data(), static_cast<DWORD>(text.size()), &written, nullptr);
    CloseHandle(f);
    return good != FALSE;
}

static void makeTree(const std::wstring& path) {
    if (path.empty() || dirExists(path)) return;
    const size_t slash = path.find_last_of(L"\\/");
    if (slash != std::wstring::npos && slash > 2) makeTree(path.substr(0, slash));
    CreateDirectoryW(path.c_str(), nullptr);
}

static void removeTree(const std::wstring& path) {
    WIN32_FIND_DATAW fd{};
    HANDLE h = FindFirstFileW(joinPath(path, L"*").c_str(), &fd);
    if (h != INVALID_HANDLE_VALUE) {
        do {
            const std::wstring name = fd.cFileName;
            if (name == L"." || name == L"..") continue;
            const std::wstring child = joinPath(path, name);
            if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
                removeTree(child);
            } else {
                SetFileAttributesW(child.c_str(), FILE_ATTRIBUTE_NORMAL);
                DeleteFileW(child.c_str());
            }
        } while (FindNextFileW(h, &fd));
        FindClose(h);
    }
    RemoveDirectoryW(path.c_str());
}

static bool hasStep(const Plan& plan, Action action, const wchar_t* leafFrom,
                    const wchar_t* leafTo) {
    for (const Step& s : plan.steps) {
        if (s.action != action) continue;
        if (leafFrom && _wcsicmp(leafOf(s.from).c_str(), leafFrom) != 0) continue;
        if (leafTo && _wcsicmp(leafOf(s.to).c_str(), leafTo) != 0) continue;
        return true;
    }
    return false;
}

static bool notesMention(const Plan& plan, const char* needle) {
    for (const std::string& n : plan.notes) {
        if (n.find(needle) != std::string::npos) return true;
    }
    for (const std::string& p : plan.problems) {
        if (p.find(needle) != std::string::npos) return true;
    }
    return false;
}

static bool problemMentions(const Plan& plan, const char* needle) {
    for (const std::string& p : plan.problems) {
        if (p.find(needle) != std::string::npos) return true;
    }
    return false;
}

// The edup.ini text a plan would write, pulled back out of its steps.
static std::string plannedIni(const Plan& plan) {
    for (const Step& s : plan.steps) {
        if (s.action == Action::WriteText && _wcsicmp(leafOf(s.to).c_str(), L"edup.ini") == 0)
            return s.text;
    }
    return std::string();
}

static std::string plannedText(const Plan& plan, const wchar_t* leaf);   // defined with the flat-edition cases

static DllInfo fakeDll(DllKind kind, const std::wstring& path, const std::string& sha,
                       const wchar_t* product = nullptr) {
    DllInfo d;
    d.kind = kind;
    d.path = path;
    d.sha256 = sha;
    d.is64 = true;
    d.size = 1024 * 1024;
    if (product) d.product = product;
    return d;
}

// The edup-flat.ini a VR test payload carries beside its edup.ini (both editions carry it since the unified install).
static const char* kTestFlatIni = "[fix]\r\ntemporal_aa = off\r\n[advanced]\r\nreal_dll =\r\n";

// ---------------------------------------------------------------------------
// Payloads for the planner: a schema-2 manifest description and the bytes of each file, built here instead of by hand at every
// site. kTestTable mirrors tools\package_native.py's FILES, the one table a release is made from (testManifestFiles
// below reads that table and fails when the two differ), so a test payload has the same files, targets, conditions and behaviours as
// a real one. A file's bytes are synthetic; its hash is whatever the test sets, since the planner compares hashes, not bytes.
// ---------------------------------------------------------------------------
struct TestTableRow {
    const char* id;
    TargetRoot root;
    const char* path;
    unsigned profiles;     // when.profile bits, 0 for none
    bool nvidia;           // when.adapter = nvidia
    const char* option;    // when.option, nullptr for none
    ExistingMode existing;
};
static const TestTableRow kTestTable[] = {
    {"graphics", TargetRoot::Game, "d3d11.dll", kProfileAll, false, nullptr, ExistingMode::Chain},
    {"runtime", TargetRoot::Openvr, "openvr_api.dll", kProfileVr, false, nullptr, ExistingMode::Runtime},
    {"openxr_loader", TargetRoot::Openvr, "openxr_loader.dll", kProfileVr, false, nullptr, ExistingMode::Replace},
    {"openxr_license", TargetRoot::Openvr, "OPENXR-LOADER-LICENSE.txt", kProfileVr, false, nullptr, ExistingMode::Replace},
    {"settings_vr", TargetRoot::Game, "edvr.ini", kProfileVr, false, nullptr, ExistingMode::Settings},
    {"settings_flat", TargetRoot::Game, "edvr-flat.ini", kProfileFlat, false, nullptr, ExistingMode::Settings},
    {"dittosr_license", TargetRoot::Game, "DITTOSR-LICENSE.txt", kProfileAll, false, nullptr, ExistingMode::Owned},
    {"dittosr_gsr_license", TargetRoot::Game, "DITTOSR-GSR-LICENSE.txt", kProfileAll, false, nullptr, ExistingMode::Owned},
    {"dlss", TargetRoot::Game, "nvngx_dlss.dll", 0, true, nullptr, ExistingMode::Owned},
    {"xess", TargetRoot::Game, "libxess.dll", 0, false, nullptr, ExistingMode::Owned},
    {"xess_license", TargetRoot::Game, "INTEL-XESS-LICENSE.txt", 0, false, nullptr, ExistingMode::Owned},
    {"xess_third_party", TargetRoot::Game, "INTEL-XESS-THIRD-PARTY.txt", 0, false, nullptr, ExistingMode::Owned},
    {"xess_fg", TargetRoot::Game, "libxess_fg.dll", kProfileFlat, false, nullptr, ExistingMode::Owned},
    {"xess_ll", TargetRoot::Game, "libxell.dll", kProfileFlat, false, nullptr, ExistingMode::Owned},
    {"fsr4_loader", TargetRoot::Game, "amd_fidelityfx_loader_dx12.dll", 0, false, nullptr, ExistingMode::Owned},
    {"fsr4_upscaler", TargetRoot::Game, "amd_fidelityfx_upscaler_dx12.dll", 0, false, nullptr, ExistingMode::Owned},
    {"fsr_fg", TargetRoot::Game, "amd_fidelityfx_framegeneration_dx12.dll", 0, false, nullptr, ExistingMode::Owned},
    {"fsr4_license", TargetRoot::Game, "AMD-FIDELITYFX-LICENSE.txt", 0, false, nullptr, ExistingMode::Owned},
    {"edhm_2dmigoto", TargetRoot::Game, "d3d11_edhm.dll", 0, false, "edhm_2dmigoto", ExistingMode::OptIn},
    {"edhm_2dmigoto_license", TargetRoot::Game, "EDHM-2DMIGOTO-LICENSE.txt", 0, false, "edhm_2dmigoto", ExistingMode::Owned},
    {"edhm_2dmigoto_third_party", TargetRoot::Game, "EDHM-2DMIGOTO-THIRD-PARTY.txt", 0, false, "edhm_2dmigoto", ExistingMode::Owned},
};

static PayloadFileEntry* tfind(PayloadInfo& p, const std::string& id) {
    for (PayloadFileEntry& f : p.files) if (f.file.id == id) return &f;
    return nullptr;
}

// Gives `id` these bytes (and their hash unless `sha` says another), adding the file from the table when the payload has none.
static PayloadFileEntry& tfile(PayloadInfo& p, const std::string& id, const std::string& bytes, const std::string* sha = nullptr) {
    PayloadFileEntry* e = tfind(p, id);
    if (!e) {
        const TestTableRow* row = nullptr;
        for (const TestTableRow& r : kTestTable) if (id == r.id) row = &r;
        if (!row) { fprintf(stderr, "test payload: no table row for %s\n", id.c_str()); abort(); }
        PayloadFileEntry fresh;
        fresh.file.id = row->id;
        fresh.file.asset = "test";
        fresh.file.path = row->path;
        fresh.file.target.root = row->root;
        fresh.file.target.path = row->path;
        fresh.file.when.profiles = row->profiles;
        fresh.file.when.adapterNvidia = row->nvidia;
        if (row->option) fresh.file.when.option = row->option;
        fresh.file.when.present = row->profiles != 0 || row->nvidia || row->option != nullptr;
        fresh.file.existing = row->existing;
        p.files.push_back(std::move(fresh));
        e = &p.files.back();
    }
    e->owned = std::make_shared<const std::string>(bytes);
    e->data = e->owned->data();
    e->size = e->owned->size();
    e->sha = sha ? *sha : sha256Bytes(bytes.data(), bytes.size());
    return *e;
}
// The file's hash is `sha`; its bytes are placeholders. Most planner cases only compare hashes.
static void tset(PayloadInfo& p, const std::string& id, const std::string& sha) {
    tfile(p, id, "bytes of " + id, &sha);
}
// A settings file: its text is its bytes. Empty text means the payload does not carry it.
static void tsetText(PayloadInfo& p, const std::string& id, const std::string& text) {
    if (text.empty()) {
        p.files.erase(std::remove_if(p.files.begin(), p.files.end(), [&](const PayloadFileEntry& f) { return f.file.id == id; }), p.files.end());
        return;
    }
    tfile(p, id, text);
}
// The payload has no bytes for `id`, though its manifest lists it (a build without the DLSS runtime): an earlier install's copy stays.
static void tdrop(PayloadInfo& p, const std::string& id) {
    p.files.erase(std::remove_if(p.files.begin(), p.files.end(), [&](const PayloadFileEntry& f) { return f.file.id == id; }), p.files.end());
}
// The manifest no longer lists `id` at all: an install record for it is for a dropped file.
static void tremove(PayloadInfo& p, const std::string& id) {
    p.files.erase(std::remove_if(p.files.begin(), p.files.end(), [&](const PayloadFileEntry& f) { return f.file.id == id; }), p.files.end());
}
// An install record for `id` as the planner writes one: where the file goes and how it is treated come from the same table a test
// payload is built from, and the hash is what the test says was written.
static void trecord(InstallState& state, const std::string& id, const std::string& sha) {
    for (const TestTableRow& row : kTestTable) {
        if (id != row.id) continue;
        FileRecord r;
        r.id = row.id;
        r.root = targetRootName(row.root);
        r.path = row.path;
        r.existing = existingName(row.existing);
        r.sha256 = sha;
        state.put(r);
        return;
    }
    fprintf(stderr, "test record: no table row for %s\n", id.c_str());
    abort();
}
static std::string tsha(const PayloadInfo& p, const std::string& id) { return p.shaOf(id); }
static std::string ttext(const PayloadInfo& p, const std::string& id) {
    const PayloadFileEntry* f = p.find(id);
    return f ? f->text() : std::string();
}
static void tvalid(PayloadInfo& p, const std::string& id, bool valid) {
    if (PayloadFileEntry* e = tfind(p, id)) e->valid = valid;
}

// The VR installer's payload: the runtime, edup.ini and edup-flat.ini.
static PayloadInfo testPayload(const std::string& iniText) {
    PayloadInfo p;
    p.version = "v9.9.9-test";
    tset(p, "graphics", "aaaa-new-d3d11");
    tset(p, "runtime", "bbbb-new-openvr");
    tset(p, "openxr_loader", "cccc-loader");
    tset(p, "openxr_license", "dddd-license");
    tsetText(p, "settings_vr", iniText);
    tsetText(p, "settings_flat", kTestFlatIni);
    return p;
}

static const char kFlatGraphicsBytes[] = "TEST-FLAT-D3D11-PAYLOAD";

// A payload with no VR runtime: graphics and edup-flat.ini only. It can install scope flat and nothing that needs the runtime.
static PayloadInfo flatPayloadFor(const std::string& flatIniText) {
    PayloadInfo p = testPayload(std::string());
    tremove(p, "runtime"); tremove(p, "openxr_loader"); tremove(p, "openxr_license");
    tsetText(p, "settings_flat", flatIniText);
    tset(p, "graphics", sha256Bytes(kFlatGraphicsBytes, sizeof(kFlatGraphicsBytes) - 1));
    return p;
}

// The descriptor text a scope writes, and its digest: what the planner compares a file against.
static std::string descriptorShaFor(const char* scope) {
    const std::string text = std::string("[install]\r\nschema = 2\r\nscope = ") + scope + "\r\n";
    return sha256Bytes(text.data(), text.size());
}

static Survey baseSurvey(const std::wstring& gameDir) {
    Survey s;
    s.game.dir = gameDir;
    s.game.openvrDir = joinPath(gameDir, L"Openvr\\win64");
    s.game.source = L"Test";
    s.game.product = L"elite-dangerous-odyssey-64";
    s.game.odyssey = true;
    s.haveOpenvrDir = true;
    s.eliteKind = EliteExeKind::OdysseyQualified;
    s.gameRunningHere = false;
    s.d3d11 = fakeDll(DllKind::Absent, joinPath(gameDir, L"d3d11.dll"), "");
    s.openvrCurrent =
        fakeDll(DllKind::OpenVrRuntime, joinPath(s.game.openvrDir, L"openvr_api.dll"), "game-vr");
    s.openvrOrig =
        fakeDll(DllKind::Absent, joinPath(s.game.openvrDir, L"openvr_api_orig.dll"), "");
    return s;
}

static Options testOptions() {
    Options o;
    o.backupStamp = L"20260827-120000";
    o.nowUtc = "2026-08-27T12:00:00Z";
    return o;
}

// ---------------------------------------------------------------------------
// the shipped ini, in miniature: enough shape to exercise every merge rule
// ---------------------------------------------------------------------------

static const char* kBaseIni =
    "# EDVR settings.\r\n"
    "\r\n"
    "[fix]\r\n"
    "share_exposure = 1\r\n"
    "exposure_damping = 0\r\n"
    "black_void = 1\r\n"
    "# An expert setting, shown at its default.\r\n"
    "#fss_res = 0\r\n"
    "retired_thing = 3\r\n"
    "\r\n"
    "[advanced]\r\n"
    "real_dll =\r\n"
    "exposure_shader =            ; empty means find it\r\n";

static const char* kNextIni =
    "# EDVR settings.\r\n"
    "\r\n"
    "[fix]\r\n"
    "share_exposure = 1\r\n"
    "exposure_damping = 0\r\n"
    "black_void = 0\r\n"       // the default MOVED in this version
    "# An expert setting, shown at its default.\r\n"
    "#fss_res = 0\r\n"
    "sun_glare = vivid\r\n"    // and a new setting arrived
    "\r\n"
    "[advanced]\r\n"
    "real_dll =\r\n"
    "exposure_shader =            ; empty means find it\r\n";

static void testMerge() {
    printf("\nedup.ini merge\n");

    const std::string base = kBaseIni;
    const std::string next = kNextIni;

    // A user who has been in the headset: one value changed, one expert setting
    // enabled, one line deleted outright, one setting from a support thread
    // that this build has never heard of.
    std::string user = kBaseIni;
    user.replace(user.find("exposure_damping = 0"), strlen("exposure_damping = 0"),
                 "exposure_damping = 0.7");
    user.replace(user.find("#fss_res = 0"), strlen("#fss_res = 0"), "fss_res = 1");
    user.replace(user.find("share_exposure = 1\r\n"), strlen("share_exposure = 1\r\n"), "");
    user += "hand_added = 42\r\n";

    MergeReport report;
    const std::string merged = mergeIni(next, user, &base, {}, &report);

    expectEq(iniValue(merged, "fix.exposure_damping"), "0.7", "a changed value is kept");
    expectEq(iniValue(merged, "fix.fss_res"), "1", "an expert setting the user enabled stays on");
    expectEq(iniValue(merged, "fix.black_void"), "0",
             "a default that moved is adopted where the user had not touched it");
    expectEq(iniValue(merged, "fix.sun_glare"), "vivid", "a new setting arrives at its default");
    expectEq(iniValue(merged, "fix.share_exposure", "<absent>"), "<absent>",
             "a line the user deleted stays deleted");
    expectEq(iniValue(merged, "advanced.real_dll", "<absent>"), "",
             "a key shipped with an empty value is present and empty, not absent");
    expectEq(iniValue(merged, "fix.retired_thing"), "3",
             "a value for a setting this version dropped is carried, not discarded");
    // It went in at the end of the file, so it belongs to [advanced].
    expectEq(iniValue(merged, "advanced.hand_added"), "42", "a hand-added key is carried");
    check(!report.kept.empty(), "the report names what was kept");
    check(report.retired.size() == 1, "the retired setting is reported as retired");
    check(report.removed.size() == 1, "the deleted line is reported");
    check(!report.twoWay, "with a base copy this is a three-way merge");
    check(merged.find("# An expert setting, shown at its default.") != std::string::npos,
          "the new file's explanations survive");
    check(merged.find("\r\n") != std::string::npos && merged.find("\n\n") == std::string::npos,
          "line endings stay CRLF");

    // No edup.ini at all -- a first install. There are no opinions to preserve,
    // and inferring "deleted" from "absent" here once commented out the entire
    // shipped file: a settings file with nothing set, which the game reads
    // happily and which looks almost right in an editor.
    MergeReport fresh;
    expectEq(mergeIni(next, std::string(), nullptr, {}, &fresh), next,
             "with no existing ini the shipped file is written as it ships");
    check(fresh.removed.empty(), "and nothing is reported as removed");

    // A hand-installed rig whose ini predates several settings. Those must
    // arrive live, not commented out -- there is no base to prove they were
    // ever there to delete.
    MergeReport older;
    const std::string oldUser =
        "[fix]\r\n"
        "share_exposure = 1\r\n"
        "exposure_damping = 0.5\r\n";
    const std::string caughtUp = mergeIni(next, oldUser, nullptr, {}, &older);
    expectEq(iniValue(caughtUp, "fix.sun_glare"), "vivid",
             "a setting their old file never had arrives at its default");
    expectEq(iniValue(caughtUp, "fix.exposure_damping"), "0.5", "and their value is still kept");


    // A setting that moved section. The section is part of the key, so a move
    // renames it -- and a tuned value would be stranded under a name nothing
    // reads. The new file says where it came from, and the value follows.
    MergeReport moveReport;
    const std::string movedNext =
        "[fix]\r\n"
        "share_exposure = 1\r\n"
        "\r\n"
        "[experimental]\r\n"
        "# moved-from: fix.exposure_damping\r\n"
        "#exposure_damping = 0\r\n";
    const std::string movedUser =
        "[fix]\r\n"
        "share_exposure = 1\r\n"
        "exposure_damping = 0.7\r\n";
    const std::string movedOut = mergeIni(movedNext, movedUser, nullptr, {}, &moveReport);
    expectEq(iniValue(movedOut, "experimental.exposure_damping"), "0.7",
             "a tuned value follows its setting to a new section");
    expectEq(iniValue(movedOut, "fix.exposure_damping", "<absent>"), "<absent>",
             "and is not left behind under the old name");
    check(moveReport.followed.size() == 1, "the move is reported");
    check(moveReport.retired.empty(), "and not also reported as retired");

    // Somebody who already set the NEW key wins over the old one.
    MergeReport bothReport;
    const std::string bothUser =
        "[fix]\r\n"
        "exposure_damping = 0.7\r\n"
        "\r\n"
        "[experimental]\r\n"
        "exposure_damping = 0.4\r\n";
    const std::string bothOut = mergeIni(movedNext, bothUser, nullptr, {}, &bothReport);
    expectEq(iniValue(bothOut, "experimental.exposure_damping"), "0.4",
             "a value already under the new name is not overwritten by the old one");


    // A comment can never unset a live value. config.cpp skips any line
    // starting with # before it looks for a key, so this file reads
    // black_void = 0 -- and a merge that let the commented copy below it win
    // decided the user had DELETED the setting, commented the live line out,
    // and handed them the compiled default instead. Their value, reversed.
    MergeReport shadowReport;
    const std::string shadowNext =
        "[fix]\r\n"
        "black_void = 1\r\n";
    const std::string shadowUser =
        "[fix]\r\n"
        "black_void = 0\r\n"
        "#black_void = 1\r\n";
    const std::string shadowOut = mergeIni(shadowNext, shadowUser, &shadowNext, {}, &shadowReport);
    expectEq(iniValue(shadowOut, "fix.black_void"), "0",
             "a commented copy below a live line does not unset it");
    check(shadowReport.removed.empty(), "and is not reported as a deletion");

    // A key config.cpp would read must survive the merge even if it is not
    // spelled the way this file's own keys are. Dropping it lost a setting the
    // game was using, with nothing in the report to say so.
    MergeReport oddReport;
    const std::string oddUser =
        "[fix]\r\n"
        "black_void = 1\r\n"
        "my+key = 7\r\n";
    const std::string oddOut = mergeIni(shadowNext, oddUser, &shadowNext, {}, &oddReport);
    expectEq(iniValue(oddOut, "fix.my+key"), "7", "an unusual key is carried, not dropped");
    check(!oddReport.carried.empty(), "and the report says it was carried");

    // Prose is still prose: the test above must not have made every comment
    // containing '=' into a setting.
    MergeReport proseGuard;
    const std::string proseNext2 =
        "[fix]\r\n"
        "# 0.3, paired with panel_distance = 0.7, is a comfortable pairing\r\n"
        "panel_curvature = 0\r\n";
    expectEq(mergeIni(proseNext2, proseNext2, &proseNext2, {}, &proseGuard), proseNext2,
             "a comment containing = is still left as prose");

    // The identity that makes the whole thing trustworthy: merging a file with
    // itself changes nothing at all.
    MergeReport quiet;
    expectEq(mergeIni(next, next, &next, {}, &quiet), next, "merging a file with itself is a no-op");

    // No base copy: a hand-installed rig meeting this installer for the first
    // time. Anything differing from the new defaults is treated as the user's.
    MergeReport twoWay;
    const std::string mergedTwo = mergeIni(next, user, nullptr, {}, &twoWay);
    check(twoWay.twoWay, "without a base copy the report says so");
    expectEq(iniValue(mergedTwo, "fix.exposure_damping"), "0.7", "two-way keeps a changed value");
    expectEq(iniValue(mergedTwo, "fix.black_void"), "1",
             "two-way keeps the OLD default, because it cannot tell it from an edit");

    // A forced value beats whatever the user had -- this is how chaining is
    // written, and it must not be reported as one of their settings.
    MergeReport forcedReport;
    std::string userWithChain = base;
    userWithChain.replace(userWithChain.find("real_dll ="), strlen("real_dll ="),
                          "real_dll = stale.dll");
    const std::string chained =
        mergeIni(next, userWithChain, &base, {{"advanced.real_dll", "d3d11_edhm.dll"}},
                 &forcedReport);
    expectEq(iniValue(chained, "advanced.real_dll"), "d3d11_edhm.dll",
             "the installer's chain setting wins");
    check(forcedReport.forced.size() == 1, "the forced value is reported as the installer's");

    // The inline comment on exposure_shader is part of the shipped file's
    // documentation; rewriting a neighbouring value must not eat it.
    check(chained.find("; empty means find it") != std::string::npos,
          "inline comments are preserved");

    // Notepad writes a BOM. The game's reader skips it; so must this, or every
    // setting in the file is filed under the wrong section.
    MergeReport bomReport;
    const std::string bomUser = std::string("\xEF\xBB\xBF") + user;
    const std::string mergedBom = mergeIni(next, bomUser, &base, {}, &bomReport);
    expectEq(iniValue(mergedBom, "fix.exposure_damping"), "0.7",
             "a BOM at the front of the user's file changes nothing");

    // Prose that happens to contain '=' is not a setting.
    MergeReport proseReport;
    const std::string proseNext =
        "[fix]\r\n"
        "# 0.3, paired with panel_distance = 0.7, is a comfortable pairing\r\n"
        "panel_curvature = 0\r\n";
    const std::string proseMerged = mergeIni(proseNext, proseNext, &proseNext, {}, &proseReport);
    expectEq(proseMerged, proseNext, "a comment line containing = is left as prose");
}

static void testShippedIni(const std::wstring& root) {
    printf("\nthe shipped edup.ini\n");
    const std::string shipped = readAll(joinPath(root, L"edup.ini"));
    if (shipped.empty()) {
        fail("read the repository's edup.ini", "not found next to the repo root");
        return;
    }
    MergeReport report;
    expectEq(mergeIni(shipped, shipped, &shipped, {}, &report), shipped,
             "the real edup.ini merges with itself unchanged");

    // A user file made from the real one, tuned the way somebody in a headset
    // tunes it: the on-foot screen pulled closer, which is the pairing the
    // README documents with a 0.3 curve.
    std::string user = shipped;
    const size_t distance = user.find("panel_distance = 1.0");
    check(distance != std::string::npos, "the shipped ini still has the setting this tunes");
    if (distance != std::string::npos)
        user.replace(distance, strlen("panel_distance = 1.0"), "panel_distance = 0.7");

    MergeReport real;
    const std::string merged =
        mergeIni(shipped, user, &shipped, {{"advanced.real_dll", "d3d11_edhm.dll"}}, &real);
    expectEq(iniValue(merged, "fix.panel_distance"), "0.7",
             "a real tuned value survives a real merge");
    expectEq(iniValue(merged, "advanced.real_dll"), "d3d11_edhm.dll",
             "chaining is written into the real file");
    check(merged.size() > shipped.size() - 64,
          "the merged file is still the whole documented ini, not a stripped one");

    // The 2026-08-27 field scenario, against the REAL shipped file: a rig
    // whose ini predates the [fix] -> [experimental] move, with the two
    // values whose loss actually regressed in a headset -- the scanner
    // panel's stock-distance pin and the full-resolution body. Hand-installed
    // (no base copy), which is exactly the rig the move strands.
    const std::string oldLayout =
        "[fix]\r\n"
        "fss_panel_distance = 1.0\r\n"
        "fss_res = 1\r\n"
        "fss_eye_glue = stock\r\n"   // a key that never existed: carried, not eaten
        // The field-of-view trims (2026-09-29) were [fix] keys with menu rows
        // and are ini-only [experimental] keys now: a per-headset list tuned
        // for one headset and one for another, and one left as shipped (empty).
        "fov_trim_vertical = pimax-openxr/pimax-crystal-super:10, virtualdesktopxr/meta-quest-3:5\r\n"
        "fov_trim_outer = oculus/meta-quest-3:7\r\n"
        "fov_trim_nasal =\r\n"
        "[advanced]\r\n"
        "transition_flash_units = 1500\r\n";
    MergeReport moveRep;
    const std::string migrated = mergeIni(shipped, oldLayout, nullptr, {}, &moveRep);
    expectEq(iniValue(migrated, "experimental.fss_panel_distance"), "1.0",
             "the scanner panel's stock pin follows the section move");
    expectEq(iniValue(migrated, "experimental.fss_res"), "1",
             "the full-res body follows the section move");
    expectEq(iniValue(migrated, "fix.fss_panel_distance"), "",
             "nothing is left under the old name for the reader to shadow");
    expectEq(iniValue(migrated, "advanced.transition_flash_units"), "1500",
             "an unmoved tuned value still lands in its own section");
    check(iniValue(migrated, "fix.fss_eye_glue") == "stock",
          "a key this version never shipped is carried, with its note");
    check(moveRep.followed.size() >= 4,
          "the report says the values followed their settings");

    // The trims, against the same real file: the tuned lists arrive whole under
    // [experimental] (commas, slashes, colons and all), the one left empty
    // stays empty there, and nothing is left under [fix] to shadow them.
    const std::string tunedTrims =
        "pimax-openxr/pimax-crystal-super:10, virtualdesktopxr/meta-quest-3:5";
    expectEq(iniValue(migrated, "experimental.fov_trim_vertical", "<absent>"), tunedTrims,
             "a tuned per-headset trim list follows the section move whole");
    expectEq(iniValue(migrated, "experimental.fov_trim_outer", "<absent>"),
             "oculus/meta-quest-3:7", "and so does a single entry");
    expectEq(iniValue(migrated, "experimental.fov_trim_nasal", "<absent>"), "",
             "a trim left as shipped (empty) stays empty under its new name");
    for (const char* key : {"fix.fov_trim_vertical", "fix.fov_trim_outer", "fix.fov_trim_nasal"}) {
        expectEq(iniValue(migrated, key, "<absent>"), "<absent>",
                 (std::string("nothing is left under ") + key + " for the reader to shadow").c_str());
    }

    // CONTROL: the same merge over the shipped file with its three moved-from
    // annotations taken out (what a careless edit of the block would leave). The
    // tuned list is NOT under [experimental]; it is carried under [fix], with a
    // note, where nothing reads it -- which is what the assertions above would
    // report if the annotations were lost.
    std::string unannotated = shipped;
    for (const char* key : {"vertical", "outer", "nasal"}) {
        const std::string line = std::string("# moved-from: fix.fov_trim_") + key;
        const size_t at = unannotated.find(line);
        if (at != std::string::npos) unannotated.replace(at, line.size(), "# (annotation removed)");
    }
    check(unannotated != shipped && unannotated.find("moved-from: fix.fov_trim_") == std::string::npos,
          "the control's ini really lost its three annotations");
    MergeReport strandedRep;
    const std::string stranded = mergeIni(unannotated, oldLayout, nullptr, {}, &strandedRep);
    check(iniValue(stranded, "experimental.fov_trim_vertical", "<absent>") != tunedTrims,
          "control: without the annotation the tuned trim list does NOT arrive under [experimental]");
    expectEq(iniValue(stranded, "fix.fov_trim_vertical", "<absent>"), tunedTrims,
             "control: it is carried under the old name instead, where nothing reads it");

    // 2026-10-22: fix.intro_video moved to [visual] (edup.ini: `# moved-from: fix.intro_video (default screen)`), where the flat panel's
    // Visual tab and the new star_glow live. A file from before the move has the old [fix] line: a value somebody chose follows the key
    // (the older intro_video_size / _lock / _upscale annotations above the same key still carry theirs), the old shipped default is a
    // stale line, not a choice, and is consumed so the new line stands as shipped, and nothing is left under [fix] to shadow it.
    {
        MergeReport introRep, staleRep, olderRep;
        const std::string followed = mergeIni(shipped, "[fix]\r\nintro_video = skip\r\n", nullptr, {}, &introRep);
        expectEq(iniValue(followed, "visual.intro_video", "<absent>"), "skip", "a chosen intro_video = skip follows the key to [visual]");
        expectEq(iniValue(followed, "fix.intro_video", "<absent>"), "<absent>", "...and nothing is left under [fix] to shadow it");
        check(!introRep.followed.empty() && introRep.followed[0].find("fix.intro_video = skip  ->  visual.intro_video") != std::string::npos,
              "the report says the movie setting followed its key");
        const std::string stale = mergeIni(shipped, "[fix]\r\nintro_video = screen\r\n", nullptr, {}, &staleRep);
        expectEq(iniValue(stale, "visual.intro_video", "<absent>"), "screen", "the old shipped default is not a choice: [visual] stands as shipped");
        expectEq(iniValue(stale, "fix.intro_video", "<absent>"), "<absent>", "...and the stale line is consumed, not carried");
        const std::string older = mergeIni(shipped, "[fix]\r\nintro_video_lock = world\r\n", nullptr, {}, &olderRep);
        expectEq(iniValue(older, "visual.intro_video", "<absent>"), "world", "an older annotation above the same key still carries its value");
        // CONTROL: the same merge with the new annotation taken out. The chosen value is carried under [fix], where nothing reads it by that
        // name -- what the assertions above would report if the annotation were lost.
        std::string unannotated = shipped;
        const std::string line = "# moved-from: fix.intro_video (default screen)";
        const size_t at = unannotated.find(line);
        if (at != std::string::npos) unannotated.replace(at, line.size(), "# (annotation removed)");
        check(at != std::string::npos, "the control's ini really lost the intro_video annotation");
        MergeReport lostRep;
        const std::string lost = mergeIni(unannotated, "[fix]\r\nintro_video = skip\r\n", nullptr, {}, &lostRep);
        check(iniValue(lost, "visual.intro_video", "<absent>") != "skip", "control: without the annotation the chosen value does NOT arrive under [visual]");
        expectEq(iniValue(lost, "fix.intro_video", "<absent>"), "skip", "control: it is carried under the old name instead, where nothing reads it");
    }

    // F162: fix.native_on_foot_ads_sight_both_eyes (on | off) became fix.native_on_foot_ads_sight_eye (both | right | left)
    // (edup.ini: `# moved-from: fix.native_on_foot_ads_sight_both_eyes (default on) (values on=both, off=right)`). A file from before has the old
    // line: off is somebody's choice and arrives as right (the new key's word for it, not the old one), on is the old shipped default, a stale
    // line, not a choice, consumed so the new line stands as shipped (both), and nothing is left under the old name to shadow either.
    {
        MergeReport offRep, onRep, newRep;
        const std::string off = mergeIni(shipped, "[fix]\r\nnative_on_foot_ads_sight_both_eyes = off\r\n", nullptr, {}, &offRep);
        expectEq(iniValue(off, "fix.native_on_foot_ads_sight_eye", "<absent>"), "right", "a chosen ADS sight in both eyes = off arrives as the sight eye right");
        expectEq(iniValue(off, "fix.native_on_foot_ads_sight_both_eyes", "<absent>"), "<absent>", "...and nothing is left under the old name to shadow it");
        check(!offRep.followed.empty() && offRep.followed[0].find("fix.native_on_foot_ads_sight_both_eyes = off  ->  fix.native_on_foot_ads_sight_eye = right") != std::string::npos,
              "the report says the value followed its key and became right");
        const std::string on = mergeIni(shipped, "[fix]\r\nnative_on_foot_ads_sight_both_eyes = on\r\n", nullptr, {}, &onRep);
        expectEq(iniValue(on, "fix.native_on_foot_ads_sight_eye", "<absent>"), "both", "the old shipped default on is not a choice: the sight eye stands as shipped (both)");
        expectEq(iniValue(on, "fix.native_on_foot_ads_sight_both_eyes", "<absent>"), "<absent>", "...and the stale line is consumed, not carried");
        // an explicit new-key value wins over the old line, as for every moved key
        const std::string both = mergeIni(shipped, "[fix]\r\nnative_on_foot_ads_sight_both_eyes = off\r\nnative_on_foot_ads_sight_eye = left\r\n", nullptr, {}, &newRep);
        expectEq(iniValue(both, "fix.native_on_foot_ads_sight_eye", "<absent>"), "left", "a sight eye already chosen in the file wins over the old line");
        // CONTROL: the same merge with the annotation taken out. The old word is carried under the old name, where nothing reads it.
        std::string unannotated = shipped;
        const std::string line = "# moved-from: fix.native_on_foot_ads_sight_both_eyes (default on) (values on=both, off=right)";
        const size_t at = unannotated.find(line);
        if (at != std::string::npos) unannotated.replace(at, line.size(), "# (annotation removed)");
        check(at != std::string::npos, "the control's ini really lost the sight eye annotation");
        MergeReport lostRep;
        const std::string lost = mergeIni(unannotated, "[fix]\r\nnative_on_foot_ads_sight_both_eyes = off\r\n", nullptr, {}, &lostRep);
        expectEq(iniValue(lost, "fix.native_on_foot_ads_sight_eye", "<absent>"), "both", "control: without the annotation the sight eye stays as shipped");
        expectEq(iniValue(lost, "fix.native_on_foot_ads_sight_both_eyes", "<absent>"), "off", "control: the choice is carried under the old name instead, where nothing reads it");
    }

    // 2026-09-29: the flat camera path became always-on and its two switches,
    // fix.temporal_aa_camera and fix.temporal_aa_camera_trace, were removed. A
    // rig that flew the experiment has both lines, one or both "on". Neither may
    // be adopted (the shipped file no longer documents either, so nothing reads
    // them), neither may be eaten (a line somebody put there is how a support
    // thread starts), and neither may disturb the settings around them. The
    // base is the shipped file plus the two blocks the previous version carried
    // right after temporal_aa_model.
    check(shipped.find("temporal_aa_camera") == std::string::npos,
          "the shipped ini documents neither retired camera-path switch");
    // The checkout's line endings are whatever git gave it (LF here, CRLF on a
    // machine with autocrlf), so the fixture takes them from the file.
    const std::string eol = shipped.find("\r\n") != std::string::npos ? "\r\n" : "\n";
    const std::string anchor = "temporal_aa_model = k" + eol;
    const size_t at = shipped.find(anchor);
    check(at != std::string::npos, "the shipped ini still has the line the fixture anchors on");
    if (at != std::string::npos) {
        const size_t after = at + anchor.size();
        const std::string previous = shipped.substr(0, after) + eol +
            "# ui: Camera-path jitter (experimental) | choices off, on | live | menu performance" + eol +
            "temporal_aa_camera = off" + eol + eol +
            "# ui: Camera-path jitter trace logging (experimental) | choices off, on | live | menu performance" + eol +
            "temporal_aa_camera_trace = off" + eol +
            shipped.substr(after);
        std::string flown = previous;
        flown.replace(flown.find("temporal_aa_camera = off"), strlen("temporal_aa_camera = off"),
                      "temporal_aa_camera = on");
        flown.replace(flown.find("temporal_aa_camera_trace = off"),
                      strlen("temporal_aa_camera_trace = off"), "temporal_aa_camera_trace = on");
        const size_t modelAt = flown.find("temporal_aa_model = k");
        flown.replace(modelAt, strlen("temporal_aa_model = k"), "temporal_aa_model = l");

        MergeReport camRep;
        const std::string camMerged = mergeIni(shipped, flown, &previous, {}, &camRep);
        expectEq(iniValue(camMerged, "fix.temporal_aa_model"), "l",
                 "the setting next to the retired pair keeps its tuned value");
        expectEq(iniValue(camMerged, "fix.temporal_aa_camera"), "on",
                 "a retired camera-path switch is carried with its value, not eaten");
        expectEq(iniValue(camMerged, "fix.temporal_aa_camera_trace"), "on",
                 "...and so is the trace switch");
        check(camRep.retired.size() == 2 && camRep.carried.empty(),
              "both are reported as retired settings, neither as an unknown key");
        check(camMerged.find("temporal_aa_camera = on") != std::string::npos &&
                  camMerged.find("# carried over from your edup.ini; this version no longer uses it") !=
                      std::string::npos,
              "each carried line says this version no longer uses it");
        check(camMerged.find("# ui: Camera-path jitter") == std::string::npos,
              "the retired settings' menu rows are not resurrected");

        // The note names the file the user's text came from. The flat edition merges its own
        // edup-flat.ini (2026-09-30: a flat install read edup-flat.ini while every message said
        // edup.ini), so the caller says which, and the default stays the VR file's name.
        const std::string flatMerged = mergeIni(shipped, flown, &previous, {}, nullptr, "edup-flat.ini");
        check(flatMerged.find("# carried over from your edup-flat.ini; this version no longer uses it") !=
                      std::string::npos &&
                  flatMerged.find("carried over from your edup.ini") == std::string::npos,
              "a merge of edup-flat.ini says the retired line was carried over from edup-flat.ini");
        const std::string flatBare = mergeIni(shipped, flown, nullptr, {}, nullptr, "edup-flat.ini");
        check(flatBare.find("# carried over from your edup-flat.ini; not an ED-UP setting this version knows") !=
                  std::string::npos,
              "...and so does the note for a key this version never shipped");
        check(mergeIni(shipped, flown, nullptr, {}, nullptr, nullptr)
                      .find("# carried over from your edup.ini; not an ED-UP setting this version knows") !=
                  std::string::npos,
              "no file named: the VR file's name, as before");

        // Hand-installed, no base copy: the same two lines are still carried and
        // still inert, only the note differs (the merge cannot know they once
        // shipped).
        MergeReport bareRep;
        const std::string bare = mergeIni(shipped, flown, nullptr, {}, &bareRep);
        expectEq(iniValue(bare, "fix.temporal_aa_camera"), "on",
                 "with no base copy a retired switch is still carried");
        check(bareRep.carried.size() == 2,
              "and reported as a key this version never shipped");

        // The merge is idempotent on the carried lines: merging again with the
        // result as the user's file must not duplicate them.
        MergeReport again;
        const std::string twice = mergeIni(shipped, camMerged, &shipped, {}, &again);
        size_t seen = 0, from = 0;
        while ((from = twice.find("temporal_aa_camera = on", from)) != std::string::npos) {
            ++seen;
            from += 1;
        }
        check(seen == 1, "a second merge does not duplicate a carried line",
              std::to_string(seen) + " copies");
    }

    // 2026-10-01: advanced.terrain_motion retired (terrain takes the camera's motion; the per-patch hook is gone). A rig that
    // flew the lever's A/B has `terrain_motion = off` live under [advanced]. It is carried with its value, not eaten and
    // not adopted; it is reported as retired; the setting beside it keeps its tuned value; the lever's documentation block
    // is not resurrected. A rig that never touched it (the line still commented) carries nothing at all. At run time the
    // config audit names a carried line in the log (config.cpp: "name settings this build does not read ... a retired setting").
    check(shipped.find("terrain_motion") == std::string::npos,
          "the shipped ini no longer documents the terrain motion lever");
    {
        const std::string terrainAnchor = "#temporal_aa_jitter_phases = 8" + eol;
        const size_t terrainAt = shipped.find(terrainAnchor);
        check(terrainAt != std::string::npos, "the shipped ini still has the line the terrain-motion fixture anchors on");
        if (terrainAt != std::string::npos) {
            const size_t terrainAfter = terrainAt + terrainAnchor.size();
            // The previous version's file: the shipped one with the lever's block put back where it sat.
            const std::string previous = shipped.substr(0, terrainAfter) + eol +
                "# The motion DLSS, TAA and FSR are given for planetary terrain (every terrain" + eol +
                "# patch's own transform, recorded at its draw). Off hands those pixels the" + eol +
                "# camera's motion instead, which ghosts and smears on terrain that moves" + eol +
                "# against the camera -- a lever for pricing the hook against the frame time" + eol +
                "# over terrain, not a setting to fly with. Live." + eol +
                "#terrain_motion = on" + eol +
                shipped.substr(terrainAfter);
            std::string flown = previous;
            flown.replace(flown.find("#terrain_motion = on"), strlen("#terrain_motion = on"), "terrain_motion = off");
            flown.replace(flown.find("#temporal_aa_jitter_phases = 8"), strlen("#temporal_aa_jitter_phases = 8"),
                          "temporal_aa_jitter_phases = 12");

            MergeReport terrainRep;
            const std::string terrainMerged = mergeIni(shipped, flown, &previous, {}, &terrainRep);
            expectEq(iniValue(terrainMerged, "advanced.temporal_aa_jitter_phases"), "12",
                     "the setting next to the retired lever keeps its tuned value");
            expectEq(iniValue(terrainMerged, "advanced.terrain_motion"), "off",
                     "a retired terrain motion lever is carried with its value, not eaten");
            check(terrainRep.retired.size() == 1 && terrainRep.carried.empty(),
                  "it is reported as a retired setting, not as a key this version never shipped");
            check(terrainMerged.find("# carried over from your edup.ini; this version no longer uses it\n" +
                                     std::string("terrain_motion = off")) != std::string::npos ||
                      terrainMerged.find("# carried over from your edup.ini; this version no longer uses it\r\n" +
                                         std::string("terrain_motion = off")) != std::string::npos,
                  "the carried line follows a note saying this version no longer uses it");
            check(terrainMerged.find("planetary terrain (every terrain") == std::string::npos,
                  "the retired lever's documentation block is not resurrected");

            // Hand-installed, no base copy: still carried, still inert; only the note differs.
            MergeReport bareTerrain;
            const std::string bareMerged = mergeIni(shipped, flown, nullptr, {}, &bareTerrain);
            expectEq(iniValue(bareMerged, "advanced.terrain_motion"), "off", "with no base copy the lever is still carried");
            check(bareTerrain.carried.size() == 1, "and reported as a key this version never shipped");

            // The merge is idempotent on the carried line.
            MergeReport againTerrain;
            const std::string twiceTerrain = mergeIni(shipped, terrainMerged, &shipped, {}, &againTerrain);
            size_t copies = 0, from = 0;
            while ((from = twiceTerrain.find("terrain_motion = off", from)) != std::string::npos) {
                ++copies;
                from += 1;
            }
            check(copies == 1, "a second merge does not duplicate the carried lever", std::to_string(copies) + " copies");

            // A rig that never touched the lever has its line commented: nothing is carried and the new file stands.
            MergeReport untouchedTerrain;
            const std::string untouchedMerged = mergeIni(shipped, previous, &previous, {}, &untouchedTerrain);
            check(untouchedMerged.find("terrain_motion") == std::string::npos && untouchedTerrain.retired.empty(),
                  "a rig that left the lever commented carries nothing: the new file stands as shipped");
        }
    }

    // 2026-10-01: three experimental switches retired, each fixed at the behaviour it chose. The VR world route always jitters the
    // world it owns (only the global experimental.temporal_aa_jitter off stops it): experimental.temporal_aa_on_foot_world_jitter.
    // The depth-checked steady detail is always on, in the VR world route and in flat: experimental.temporal_aa_on_foot_world_steady_detail.
    // The jitter phases always follow the upscale ratio: experimental.temporal_aa_jitter_follows_upscale. All three shipped as LIVE
    // lines under [experimental], so every install of the previous version has them written out, and a rig that flew an A/B has one
    // of them on the other value. Each line is carried with its value (a line somebody put there is how a support thread starts),
    // reported as retired and not as a key this version never shipped, and not adopted (the shipped file documents none of the three);
    // the setting beside each keeps its tuned value; no documentation block is resurrected; a second merge adds no copy.
    check(shipped.find("temporal_aa_on_foot_world_jitter") == std::string::npos &&
              shipped.find("temporal_aa_on_foot_world_steady_detail") == std::string::npos &&
              shipped.find("temporal_aa_jitter_follows_upscale") == std::string::npos,
          "the shipped ini documents none of the three retired experimental switches");
    {
        // The previous version's file: the shipped one with the three blocks put back where each sat, right after its neighbour.
        // The three switches sat beside keys that were removed in the 2026-10 cull; the fixture now anchors on live neighbours.
        const std::string afterJitter = "\nnight_vision_realistic = 0" + eol;      // the jitter-phase switch followed it
        const std::string afterRoute = "\nnight_vision_brightness = 8.0" + eol;    // the world jitter followed the route's key
        const std::string afterMaps = "\nfov_trim_nasal =" + eol;                  // the steady detail followed the maps gate
        const size_t atJitter = shipped.find(afterJitter);
        const size_t atRoute = shipped.find(afterRoute);
        const size_t atMaps = shipped.find(afterMaps);
        const bool anchored = atJitter != std::string::npos && atRoute != std::string::npos && atMaps != std::string::npos &&
                              atJitter < atRoute && atRoute < atMaps;
        check(anchored, "the shipped ini still has the three lines the retired-switch fixture anchors on, in this order");
        if (anchored) {
            std::string previous = shipped;
            // Back to front, so the earlier offsets stay valid.
            previous.insert(atMaps + afterMaps.size(),
                eol + "# On foot: steadier fine detail on objects the game draws over (design doc" + eol +
                "# section 82, the depth-validated steady detail). on, the default, gives those" + eol +
                "# pixels the camera's motion instead, but only where last frame's depth confirms it." + eol +
                "# dev: choices on, off" + eol +
                "temporal_aa_on_foot_world_steady_detail = on" + eol);
            previous.insert(atRoute + afterRoute.size(),
                eol + "# VR on foot: jitter the world's own cameras while the world route owns the" + eol +
                "# world (design doc section 82, stage 2). on, the default, jitters the world" + eol +
                "# while the route owns it; off keeps the route and resolves an unjittered world." + eol +
                "# dev: choices on, off" + eol +
                "temporal_aa_on_foot_world_jitter = on" + eol);
            previous.insert(atJitter + afterJitter.size(),
                eol + "# TEMPORARY A/B SWITCH (2026-10-01): how many sub-pixel jitter phases the" + eol +
                "# jitter runs through before it repeats. off, the default, is the fixed eight." + eol +
                "temporal_aa_jitter_follows_upscale = off" + eol);

            // A user's file: the previous version's, with the setting beside each switch tuned and the switches at the given values.
            const auto setLine = [&](std::string text, const std::string& oldLine, const std::string& newLine) {
                const size_t p = text.find("\n" + oldLine + eol);
                if (p != std::string::npos) text.replace(p + 1, oldLine.size(), newLine);
                return text;
            };
            const auto userFile = [&](const char* jitter, const char* steady, const char* follows) {
                std::string text = setLine(previous, "night_vision_realistic = 0", "night_vision_realistic = 1");
                text = setLine(text, "night_vision_brightness = 8.0", "night_vision_brightness = 4.0");
                text = setLine(text, "fov_trim_nasal =", "fov_trim_nasal = 5");
                text = setLine(text, "temporal_aa_on_foot_world_jitter = on",
                               std::string("temporal_aa_on_foot_world_jitter = ") + jitter);
                text = setLine(text, "temporal_aa_on_foot_world_steady_detail = on",
                               std::string("temporal_aa_on_foot_world_steady_detail = ") + steady);
                text = setLine(text, "temporal_aa_jitter_follows_upscale = off",
                               std::string("temporal_aa_jitter_follows_upscale = ") + follows);
                return text;
            };
            const auto copies = [](const std::string& text, const std::string& needle) {
                size_t n = 0, from = 0;
                while ((from = text.find(needle, from)) != std::string::npos) {
                    ++n;
                    from += 1;
                }
                return n;
            };
            const std::string carriedNote = "# carried over from your edup.ini; this version no longer uses it";
            const auto carriedAs = [&](const std::string& merged, const std::string& line) {
                return merged.find(carriedNote + "\n" + line) != std::string::npos ||
                       merged.find(carriedNote + "\r\n" + line) != std::string::npos;
            };

            struct Variant { const char* what; const char* jitter; const char* steady; const char* follows; };
            const Variant variants[] = {
                {"the previous version's own values", "on", "on", "off"},
                {"a rig that flew the world jitter A/B and the jitter phases", "off", "on", "on"},
                {"a rig that flew the steady-detail A/B", "on", "off", "off"},
            };
            for (const Variant& v : variants) {
                const std::string tag = std::string(v.what) + ": ";
                const std::string jitterLine = std::string("temporal_aa_on_foot_world_jitter = ") + v.jitter;
                const std::string steadyLine = std::string("temporal_aa_on_foot_world_steady_detail = ") + v.steady;
                const std::string followsLine = std::string("temporal_aa_jitter_follows_upscale = ") + v.follows;
                MergeReport rep;
                const std::string switchMerged = mergeIni(shipped, userFile(v.jitter, v.steady, v.follows), &previous, {}, &rep);
                expectEq(iniValue(switchMerged, "experimental.temporal_aa_on_foot_world_jitter"), v.jitter,
                         (tag + "the retired world jitter switch is carried with its value, not eaten").c_str());
                expectEq(iniValue(switchMerged, "experimental.temporal_aa_on_foot_world_steady_detail"), v.steady,
                         (tag + "...and so is the steady-detail switch").c_str());
                expectEq(iniValue(switchMerged, "experimental.temporal_aa_jitter_follows_upscale"), v.follows,
                         (tag + "...and the jitter-phase switch").c_str());
                check(rep.retired.size() == 3 && rep.carried.empty(),
                      (tag + "all three are reported as retired settings, none as a key this version never shipped").c_str(),
                      std::to_string(rep.retired.size()) + " retired, " + std::to_string(rep.carried.size()) + " carried");
                check(carriedAs(switchMerged, jitterLine) && carriedAs(switchMerged, steadyLine) && carriedAs(switchMerged, followsLine),
                      (tag + "each carried line follows a note saying this version no longer uses it").c_str());
                expectEq(iniValue(switchMerged, "experimental.night_vision_brightness"), "4.0",
                         (tag + "the key beside the world jitter keeps its tuned value").c_str());
                expectEq(iniValue(switchMerged, "experimental.fov_trim_nasal"), "5",
                         (tag + "the key beside the steady detail keeps its tuned value").c_str());
                expectEq(iniValue(switchMerged, "experimental.night_vision_realistic"), "1",
                         (tag + "the key beside the jitter-phase switch keeps its tuned value").c_str());
                check(switchMerged.find("steadier fine detail on objects") == std::string::npos &&
                          switchMerged.find("jitter the world's own cameras while the world route owns") == std::string::npos &&
                          switchMerged.find("TEMPORARY A/B SWITCH") == std::string::npos,
                      (tag + "the retired switches' documentation blocks are not resurrected").c_str());

                // The merge is idempotent on the carried lines: merging again with the result as the user's file must not duplicate them.
                MergeReport again;
                const std::string twice = mergeIni(shipped, switchMerged, &shipped, {}, &again);
                check(copies(twice, jitterLine) == 1 && copies(twice, steadyLine) == 1 && copies(twice, followsLine) == 1,
                      (tag + "a second merge does not duplicate a carried line").c_str(),
                      std::to_string(copies(twice, jitterLine)) + "/" + std::to_string(copies(twice, steadyLine)) + "/" +
                          std::to_string(copies(twice, followsLine)) + " copies");
            }

            // Hand-installed, no base copy: the same three lines are still carried and still inert, only the note differs.
            MergeReport bareRep;
            const std::string bare = mergeIni(shipped, userFile("off", "off", "on"), nullptr, {}, &bareRep);
            check(iniValue(bare, "experimental.temporal_aa_on_foot_world_jitter") == "off" &&
                      iniValue(bare, "experimental.temporal_aa_on_foot_world_steady_detail") == "off" &&
                      iniValue(bare, "experimental.temporal_aa_jitter_follows_upscale") == "on",
                  "with no base copy the three retired switches are still carried with their values");
            check(bareRep.carried.size() == 3 && bareRep.retired.empty(),
                  "and reported as keys this version never shipped (the merge cannot know they once did)");

            // A file that has none of the lines (installed from this version, or the lines deleted) carries nothing: the new file stands.
            MergeReport freshRep;
            const std::string fresh = mergeIni(shipped, shipped, &previous, {}, &freshRep);
            check(fresh == shipped && freshRep.retired.empty() && freshRep.carried.empty(),
                  "a file without the three lines carries nothing: the new file stands as shipped");
        }
    }

    // 2026-10-08: the settlement LOD governor and the static prop gate removed, four keys: fix.settlement_detail (game | auto |
    // reduced; shipped LIVE as `game` in [fix], so every install of the previous version has the line written out),
    // advanced.settlement_detail_max and advanced.settlement_detail_observe (commented templates in [advanced]) and
    // fix.static_prop_updates (a commented template in [fix]). The game's own detail and its own prop updates are what run now. A
    // line somebody set is carried with its value, reported as retired and not as a key this version never shipped, and not
    // adopted; the setting beside each keeps its tuned value; no documentation block is resurrected; a second merge adds no copy;
    // a rig that left the templates commented carries only the live settlement_detail line. At run time the config audit names a
    // carried line in the log (config.cpp: "name settings this build does not read ... a retired setting").
    check(shipped.find("settlement_detail") == std::string::npos && shipped.find("static_prop_updates") == std::string::npos,
          "the shipped ini documents none of the four removed settlement detail and static prop keys");
    {
        // The previous version's file: the shipped one with the two [fix] blocks put back after wake_pulse and the two [advanced]
        // templates after the pixel probe, where each sat.
        const std::string afterWake = "\nwake_pulse = off" + eol;
        const std::string afterProbe = "\n#pixel_probe =" + eol;
        const size_t atWake = shipped.find(afterWake);
        const size_t atProbe = shipped.find(afterProbe);
        const bool anchored = atWake != std::string::npos && atProbe != std::string::npos && atWake < atProbe;
        check(anchored, "the shipped ini still has the two lines the removed-settlement-detail fixture anchors on, in this order");
        if (anchored) {
            std::string previous = shipped;
            // Back to front, so the earlier offset stays valid.
            previous.insert(atProbe + afterProbe.size(),
                eol + "# How far fix.settlement_detail may move the game's level-of-detail" + eol +
                "# distance, as a factor on the LOD scale the game holds: 1 changes nothing. Live." + eol +
                "#settlement_detail_max = 6.0" + eol +
                eol + "# Measurement mode for fix.settlement_detail (auto or reduced): 1 works out" + eol +
                "# the factor and logs what it would drop. 0, the default, lets the setting act. Live." + eol +
                "#settlement_detail_observe = 0" + eol);
            previous.insert(atWake + afterWake.size(),
                eol + "# Stop the engine re-composing settlement structures and props that have not" + eol +
                "# changed. 1 on, 0 off (the shipped state). Live." + eol +
                "#static_prop_updates = 0" + eol +
                eol + "# Settlement detail: a higher frame rate at busy settlements." + eol +
                "#   game    -- the default: the game's own detail, untouched." + eol +
                "# ui: Settlement detail | choices game, auto=Auto, reduced | live | menu performance" + eol +
                "settlement_detail = game" + eol);

            const auto setLine = [&](std::string text, const std::string& oldLine, const std::string& newLine) {
                const size_t p = text.find("\n" + oldLine + eol);
                if (p != std::string::npos) text.replace(p + 1, oldLine.size(), newLine);
                return text;
            };
            const auto copies = [](const std::string& text, const std::string& needle) {
                size_t n = 0, from = 0;
                while ((from = text.find(needle, from)) != std::string::npos) {
                    ++n;
                    from += 1;
                }
                return n;
            };
            const std::string carriedNote = "# carried over from your edup.ini; this version no longer uses it";
            const auto carriedAs = [&](const std::string& merged, const std::string& line) {
                return merged.find(carriedNote + "\n" + line) != std::string::npos ||
                       merged.find(carriedNote + "\r\n" + line) != std::string::npos;
            };
            // The settings beside the blocks, tuned, to show the merge leaves them alone.
            const auto tuned = [&](std::string text) {
                text = setLine(text, "wake_pulse = off", "wake_pulse = stock");
                text = setLine(text, "#pixel_probe =", "pixel_probe = 0.5,0.5");
                return text;
            };

            // 1. The previous version's own file: only the live settlement_detail line is there to carry.
            {
                MergeReport rep;
                const std::string merged = mergeIni(shipped, tuned(previous), &previous, {}, &rep);
                expectEq(iniValue(merged, "fix.settlement_detail"), "game",
                         "the previous version's own settlement detail line is carried, not eaten");
                check(rep.retired.size() == 1 && rep.carried.empty(),
                      "...reported as a retired setting, not as a key this version never shipped",
                      std::to_string(rep.retired.size()) + " retired, " + std::to_string(rep.carried.size()) + " carried");
                check(carriedAs(merged, "settlement_detail = game"),
                      "...after a note saying this version no longer uses it");
                expectEq(iniValue(merged, "fix.wake_pulse"), "stock", "the setting before the removed blocks keeps its tuned value");
                expectEq(iniValue(merged, "advanced.pixel_probe"), "0.5,0.5", "...and so does the one after them");
                check(iniValue(merged, "advanced.settlement_detail_max", "<unset>") == "<unset>" &&
                          iniValue(merged, "advanced.settlement_detail_observe", "<unset>") == "<unset>" &&
                          iniValue(merged, "fix.static_prop_updates", "<unset>") == "<unset>",
                      "the three commented templates carry nothing");
            }

            // 2. A rig that flew all four: every line is carried with its value.
            {
                std::string flown = tuned(previous);
                flown = setLine(flown, "settlement_detail = game", "settlement_detail = auto");
                flown = setLine(flown, "#static_prop_updates = 0", "static_prop_updates = 1");
                flown = setLine(flown, "#settlement_detail_max = 6.0", "settlement_detail_max = 4.5");
                flown = setLine(flown, "#settlement_detail_observe = 0", "settlement_detail_observe = 1");
                MergeReport rep;
                const std::string merged = mergeIni(shipped, flown, &previous, {}, &rep);
                expectEq(iniValue(merged, "fix.settlement_detail"), "auto", "a flown settlement detail setting is carried with its value");
                expectEq(iniValue(merged, "fix.static_prop_updates"), "1", "...and so is the static prop gate's");
                expectEq(iniValue(merged, "advanced.settlement_detail_max"), "4.5", "...and the ceiling");
                expectEq(iniValue(merged, "advanced.settlement_detail_observe"), "1", "...and the observe switch");
                check(rep.retired.size() == 4 && rep.carried.empty(),
                      "all four are reported as retired settings, none as a key this version never shipped",
                      std::to_string(rep.retired.size()) + " retired, " + std::to_string(rep.carried.size()) + " carried");
                check(carriedAs(merged, "settlement_detail = auto") && carriedAs(merged, "static_prop_updates = 1") &&
                          carriedAs(merged, "settlement_detail_max = 4.5") && carriedAs(merged, "settlement_detail_observe = 1"),
                      "each carried line follows a note saying this version no longer uses it");
                expectEq(iniValue(merged, "fix.wake_pulse"), "stock", "the setting before the removed blocks keeps its tuned value");
                expectEq(iniValue(merged, "advanced.pixel_probe"), "0.5,0.5", "...and so does the one after them");
                check(merged.find("Stop the engine re-composing") == std::string::npos &&
                          merged.find("a higher frame rate at busy settlements") == std::string::npos &&
                          merged.find("# ui: Settlement detail") == std::string::npos &&
                          merged.find("How far fix.settlement_detail may move") == std::string::npos &&
                          merged.find("Measurement mode for fix.settlement_detail") == std::string::npos,
                      "the removed settings' documentation blocks and menu row are not resurrected");

                // The merge is idempotent on the carried lines.
                MergeReport again;
                const std::string twice = mergeIni(shipped, merged, &shipped, {}, &again);
                check(copies(twice, "settlement_detail = auto") == 1 && copies(twice, "static_prop_updates = 1") == 1 &&
                          copies(twice, "settlement_detail_max = 4.5") == 1 && copies(twice, "settlement_detail_observe = 1") == 1,
                      "a second merge does not duplicate a carried line");

                // Hand-installed, no base copy: the same four lines are still carried and still inert, only the note differs.
                MergeReport bareRep;
                const std::string bare = mergeIni(shipped, flown, nullptr, {}, &bareRep);
                check(iniValue(bare, "fix.settlement_detail") == "auto" && iniValue(bare, "fix.static_prop_updates") == "1" &&
                          iniValue(bare, "advanced.settlement_detail_max") == "4.5" &&
                          iniValue(bare, "advanced.settlement_detail_observe") == "1",
                      "with no base copy the four removed settings are still carried with their values");
                check(bareRep.carried.size() == 4 && bareRep.retired.empty(),
                      "and reported as keys this version never shipped (the merge cannot know they once did)");
            }

            // A file with none of the lines (installed from this version, or the lines deleted) carries nothing.
            MergeReport freshRep;
            const std::string fresh = mergeIni(shipped, shipped, &previous, {}, &freshRep);
            check(fresh == shipped && freshRep.retired.empty() && freshRep.carried.empty(),
                  "a file without the four lines carries nothing: the new file stands as shipped");
        }
    }

    // 2026-10-09: the terrain guard removed, six keys: fix.cull_guard (off | symmetric | percent; shipped LIVE as `off` in [fix], so every
    // install of the previous version has the line written out), fix.cull_guard_fraction_h, _fraction_v, _headsets and _percent (commented
    // templates in [fix]) and advanced.cull_guard_channel (a commented template in [advanced]). The pose fix answers the cause, and Elite's
    // own culling is what runs. A line somebody set is carried with its value, reported as retired and not as a key this version never
    // shipped, and not adopted; the settings beside the blocks keep their tuned values; no documentation block is resurrected; a second
    // merge adds no copy. At run time the config audit names a carried line in the log (config.cpp: "name settings this build does not
    // read ... a retired setting").
    check(shipped.find("cull_guard") == std::string::npos,
          "the shipped ini documents none of the six removed terrain guard keys");
    {
        // The previous version's file: the shipped one with the [fix] block put back after the hologram setting and the [advanced]
        // template after the pixel probe, where each sat.
        const std::string afterHolo = "\nholo_pattern = steady" + eol;
        const std::string afterProbe = "\n#pixel_probe =" + eol;
        const size_t atHolo = shipped.find(afterHolo);
        const size_t atProbe = shipped.find(afterProbe);
        const bool anchored = atHolo != std::string::npos && atProbe != std::string::npos && atHolo < atProbe;
        check(anchored, "the shipped ini still has the two lines the removed-terrain-guard fixture anchors on, in this order");
        if (anchored) {
            std::string previous = shipped;
            // Back to front, so the earlier offset stays valid.
            previous.insert(atProbe + afterProbe.size(),
                eol + "# Developer instrument, and NOT a way to fly. Which of the game's two projection query channels the" + eol +
                "# terrain guard's widened frustum is told through. Live." + eol +
                "# dev: choices both, raw, matrix" + eol +
                "#cull_guard_channel = both" + eol);
            previous.insert(atHolo + afterHolo.size(),
                eol + "# The terrain fix" + eol +
                "# Fill in the black squares of missing planet terrain at the edges of view. Costs GPU time." + eol +
                "# ui: Fill terrain gaps at view edges | choices off, symmetric | menu" + eol +
                "cull_guard = off" + eol +
                eol + "# How much of the shortfall to cover, 0..1 per axis." + eol +
                "#cull_guard_fraction_h = 0.25" + eol +
                "#cull_guard_fraction_v = 0" + eol +
                eol + "# Run the guard only for these headsets: comma-separated FOV signatures." + eol +
                "#cull_guard_headsets =" + eol +
                eol + "# Percent mode's margin, in percent of every edge. Diagnostic." + eol +
                "#cull_guard_percent = 8.0" + eol);

            const auto setLine = [&](std::string text, const std::string& oldLine, const std::string& newLine) {
                const size_t p = text.find("\n" + oldLine + eol);
                if (p != std::string::npos) text.replace(p + 1, oldLine.size(), newLine);
                return text;
            };
            const auto copies = [](const std::string& text, const std::string& needle) {
                size_t n = 0, from = 0;
                while ((from = text.find(needle, from)) != std::string::npos) {
                    ++n;
                    from += 1;
                }
                return n;
            };
            const std::string carriedNote = "# carried over from your edup.ini; this version no longer uses it";
            const auto carriedAs = [&](const std::string& merged, const std::string& line) {
                return merged.find(carriedNote + "\n" + line) != std::string::npos ||
                       merged.find(carriedNote + "\r\n" + line) != std::string::npos;
            };
            // The settings beside the blocks, tuned, to show the merge leaves them alone.
            const auto tuned = [&](std::string text) {
                text = setLine(text, "holo_pattern = steady", "holo_pattern = stock");
                text = setLine(text, "#pixel_probe =", "pixel_probe = 0.5,0.5");
                return text;
            };

            // 1. The previous version's own file: only the live cull_guard line is there to carry.
            {
                MergeReport rep;
                const std::string merged = mergeIni(shipped, tuned(previous), &previous, {}, &rep);
                expectEq(iniValue(merged, "fix.cull_guard"), "off", "the previous version's own terrain guard line is carried, not eaten");
                check(rep.retired.size() == 1 && rep.carried.empty(),
                      "...reported as a retired setting, not as a key this version never shipped",
                      std::to_string(rep.retired.size()) + " retired, " + std::to_string(rep.carried.size()) + " carried");
                check(carriedAs(merged, "cull_guard = off"), "...after a note saying this version no longer uses it");
                expectEq(iniValue(merged, "fix.holo_pattern"), "stock", "the setting before the removed block keeps its tuned value");
                expectEq(iniValue(merged, "advanced.pixel_probe"), "0.5,0.5", "...and so does the one after it");
                check(iniValue(merged, "fix.cull_guard_fraction_h", "<unset>") == "<unset>" &&
                          iniValue(merged, "fix.cull_guard_headsets", "<unset>") == "<unset>" &&
                          iniValue(merged, "advanced.cull_guard_channel", "<unset>") == "<unset>",
                      "the commented templates carry nothing");
            }

            // 2. A rig that flew all six: every line is carried with its value.
            {
                std::string flown = tuned(previous);
                flown = setLine(flown, "cull_guard = off", "cull_guard = symmetric");
                flown = setLine(flown, "#cull_guard_fraction_h = 0.25", "cull_guard_fraction_h = 0.5");
                flown = setLine(flown, "#cull_guard_fraction_v = 0", "cull_guard_fraction_v = 0.25");
                flown = setLine(flown, "#cull_guard_headsets =", "cull_guard_headsets = 94x99");
                flown = setLine(flown, "#cull_guard_percent = 8.0", "cull_guard_percent = 12.0");
                flown = setLine(flown, "#cull_guard_channel = both", "cull_guard_channel = raw");
                MergeReport rep;
                const std::string merged = mergeIni(shipped, flown, &previous, {}, &rep);
                expectEq(iniValue(merged, "fix.cull_guard"), "symmetric", "a flown terrain guard mode is carried with its value");
                expectEq(iniValue(merged, "fix.cull_guard_fraction_h"), "0.5", "...and so is each margin");
                expectEq(iniValue(merged, "fix.cull_guard_fraction_v"), "0.25", "...both of them");
                expectEq(iniValue(merged, "fix.cull_guard_headsets"), "94x99", "...the headset list");
                expectEq(iniValue(merged, "fix.cull_guard_percent"), "12.0", "...the percent margin");
                expectEq(iniValue(merged, "advanced.cull_guard_channel"), "raw", "...and the channel probe");
                check(rep.retired.size() == 6 && rep.carried.empty(),
                      "all six are reported as retired settings, none as a key this version never shipped",
                      std::to_string(rep.retired.size()) + " retired, " + std::to_string(rep.carried.size()) + " carried");
                check(carriedAs(merged, "cull_guard = symmetric") && carriedAs(merged, "cull_guard_fraction_h = 0.5") &&
                          carriedAs(merged, "cull_guard_fraction_v = 0.25") && carriedAs(merged, "cull_guard_headsets = 94x99") &&
                          carriedAs(merged, "cull_guard_percent = 12.0") && carriedAs(merged, "cull_guard_channel = raw"),
                      "each carried line follows a note saying this version no longer uses it");
                expectEq(iniValue(merged, "fix.holo_pattern"), "stock", "the setting before the removed block keeps its tuned value");
                expectEq(iniValue(merged, "advanced.pixel_probe"), "0.5,0.5", "...and so does the one after it");
                check(merged.find("Fill in the black squares") == std::string::npos &&
                          merged.find("# ui: Fill terrain gaps") == std::string::npos &&
                          merged.find("Which of the game's two projection query channels") == std::string::npos,
                      "the removed settings' documentation blocks and menu row are not resurrected");

                // The merge is idempotent on the carried lines.
                MergeReport again;
                const std::string twice = mergeIni(shipped, merged, &shipped, {}, &again);
                check(copies(twice, "cull_guard = symmetric") == 1 && copies(twice, "cull_guard_fraction_h = 0.5") == 1 &&
                          copies(twice, "cull_guard_channel = raw") == 1,
                      "a second merge does not duplicate a carried line");

                // Hand-installed, no base copy: the same six lines are still carried and still inert, only the note differs.
                MergeReport bareRep;
                const std::string bare = mergeIni(shipped, flown, nullptr, {}, &bareRep);
                check(iniValue(bare, "fix.cull_guard") == "symmetric" && iniValue(bare, "fix.cull_guard_headsets") == "94x99" &&
                          iniValue(bare, "advanced.cull_guard_channel") == "raw",
                      "with no base copy the removed settings are still carried with their values");
                check(bareRep.carried.size() == 6 && bareRep.retired.empty(),
                      "and reported as keys this version never shipped (the merge cannot know they once did)");
            }

            // A file with none of the lines (installed from this version, or the lines deleted) carries nothing.
            MergeReport freshRep;
            const std::string fresh = mergeIni(shipped, shipped, &previous, {}, &freshRep);
            check(fresh == shipped && freshRep.retired.empty() && freshRep.carried.empty(),
                  "a file without the six lines carries nothing: the new file stands as shipped");
        }
    }

    // 2026-10-13: fix.transition_flash removed. The one-frame-flash hold is always on in the VR profile and has no setting; the key shipped LIVE
    // as `1` in [fix] (so every install of the previous version has the line written out), with a menu row ("Stop the one-frame flash on jumps").
    // A line somebody set (0 is the interesting one: it used to turn the hold off) is carried with its value under "this version no longer uses
    // it", reported as retired, not adopted, and the DLL never reads it -- at run time the config audit names it as a line this build does not
    // read. Nothing else in the file moves; a second merge adds no copy.
    check(shipped.find("transition_flash") == std::string::npos,
          "the shipped ini documents no fix.transition_flash line");
    {
        const std::string anchor = "\n# Stop the sun's glare riding your head";
        const size_t at = shipped.find(anchor);
        check(at != std::string::npos, "the shipped ini still has the line the removed-transition-flash fixture anchors on");
        if (at != std::string::npos) {
            std::string previous = shipped;
            previous.insert(at + 1,
                std::string("# Stop the one-frame flash of a wrong viewpoint when you jump, drop out of") + eol +
                "# supercruise, or close the galaxy map. 1 on, 0 off. Needs a game restart." + eol +
                "# ui: Stop the one-frame flash on jumps | menu" + eol +
                "transition_flash = 1" + eol + eol);
            const auto setLine = [&](std::string text, const std::string& oldLine, const std::string& newLine) {
                const size_t p = text.find("\n" + oldLine + eol);
                if (p != std::string::npos) text.replace(p + 1, oldLine.size(), newLine);
                return text;
            };
            const auto copies = [](const std::string& text, const std::string& needle) {
                size_t n = 0, from = 0;
                while ((from = text.find(needle, from)) != std::string::npos) {
                    ++n;
                    from += 1;
                }
                return n;
            };
            const std::string carriedNote = "# carried over from your edup.ini; this version no longer uses it";
            const auto carriedAs = [&](const std::string& merged, const std::string& line) {
                return merged.find(carriedNote + "\n" + line) != std::string::npos ||
                       merged.find(carriedNote + "\r\n" + line) != std::string::npos;
            };

            // 1. The previous version's own file: the live `1` is carried.
            {
                MergeReport rep;
                const std::string merged = mergeIni(shipped, previous, &previous, {}, &rep);
                expectEq(iniValue(merged, "fix.transition_flash"), "1", "the previous version's own transition_flash line is carried, not eaten");
                check(rep.retired.size() == 1 && rep.carried.empty(),
                      "...reported as a retired setting, not as a key this version never shipped",
                      std::to_string(rep.retired.size()) + " retired, " + std::to_string(rep.carried.size()) + " carried");
                check(carriedAs(merged, "transition_flash = 1"), "...after a note saying this version no longer uses it");
            }

            // 2. A rig that had turned the hold off: the 0 is carried too, and is inert (nothing reads it).
            {
                const std::string off = setLine(previous, "transition_flash = 1", "transition_flash = 0");
                MergeReport rep;
                const std::string merged = mergeIni(shipped, off, &previous, {}, &rep);
                expectEq(iniValue(merged, "fix.transition_flash"), "0", "a transition_flash = 0 line is carried with its value");
                check(rep.retired.size() == 1 && rep.carried.empty(), "...and reported as retired");
                check(carriedAs(merged, "transition_flash = 0"), "...after the note");
                check(merged.find("Stop the one-frame flash") == std::string::npos,
                      "the removed setting's documentation block and menu row are not resurrected");

                MergeReport again;
                const std::string twice = mergeIni(shipped, merged, &shipped, {}, &again);
                check(copies(twice, "transition_flash = 0") == 1, "a second merge does not duplicate the carried line");

                MergeReport bareRep;
                const std::string bare = mergeIni(shipped, off, nullptr, {}, &bareRep);
                check(iniValue(bare, "fix.transition_flash") == "0" && bareRep.carried.size() == 1 && bareRep.retired.empty(),
                      "with no base copy it is still carried, reported as a key this version never shipped");
            }

            // A file with no such line carries nothing.
            MergeReport freshRep;
            const std::string fresh = mergeIni(shipped, shipped, &previous, {}, &freshRep);
            check(fresh == shipped && freshRep.retired.empty() && freshRep.carried.empty(),
                  "a file without the transition_flash line carries nothing: the new file stands as shipped");
        }
    }
}

// A shipped default that CHANGED, against the real edup.ini: fix.ui_quality went
// from off to 100 on 2026-09-29. What an existing install does with it is a
// property of the merge, not of this key, and it is pinned here so a change of that
// behaviour is a decision. The previous version's file is the shipped one with the
// old default written back.
static void testChangedDefault(const std::wstring& root) {
    printf("\na shipped default that changed (fix.ui_quality: off -> 100), against the real edup.ini\n");
    const std::string shipped = readAll(joinPath(root, L"edup.ini"));
    if (shipped.empty()) {
        fail("read the repository's edup.ini", "not found next to the repo root");
        return;
    }
    expectEq(iniValue(shipped, "fix.ui_quality", "<absent>"), "100", "the shipped default is 100");
    std::string previous = shipped;
    const size_t at = previous.find("\nui_quality = 100");
    check(at != std::string::npos, "the shipped ini has the line this case reverts");
    if (at == std::string::npos) return;
    previous.replace(at, strlen("\nui_quality = 100"), "\nui_quality = off");
    expectEq(iniValue(previous, "fix.ui_quality", "<absent>"), "off", "the previous version's file ships off");

    // An install that never touched it, with the base copy the installer keeps: the
    // new default is adopted, and the report says so. Somebody who typed `off` on
    // purpose is the same bytes and gets the same answer: the merge cannot tell.
    MergeReport untouched;
    const std::string adopted = mergeIni(shipped, previous, &previous, {}, &untouched);
    expectEq(iniValue(adopted, "fix.ui_quality", "<absent>"), "100",
             "an install that never touched it (base copy kept) is moved to the new default");
    bool reported = false;
    for (const std::string& line : untouched.adopted) reported |= line.find("fix.ui_quality = 100") == 0;
    check(reported, "and the report says the default moved");

    // With no base copy (a hand-installed rig): compared against the NEW defaults, so
    // the old default reads as a choice and is kept. The merge over-preserves.
    MergeReport handInstalled;
    const std::string kept = mergeIni(shipped, previous, nullptr, {}, &handInstalled);
    expectEq(iniValue(kept, "fix.ui_quality", "<absent>"), "off",
             "with no base copy the same file keeps its off");
    check(handInstalled.twoWay, "and the report says it compared against the new defaults");

    // A value they chose is theirs either way.
    std::string chose125 = previous;
    chose125.replace(chose125.find("\nui_quality = off"), strlen("\nui_quality = off"), "\nui_quality = 125");
    MergeReport chosen;
    expectEq(iniValue(mergeIni(shipped, chose125, &previous, {}, &chosen), "fix.ui_quality", "<absent>"),
             "125", "a value somebody chose (125) survives");

    // A line they deleted stays deleted (commented out): the runtime then uses the
    // code's fallback, which is the shipped default (tools/config_test checks it).
    std::string deleted = previous;
    deleted.replace(deleted.find("\nui_quality = off"), strlen("\nui_quality = off"), "\n#ui_quality = off");
    MergeReport removed;
    expectEq(iniValue(mergeIni(shipped, deleted, &previous, {}, &removed), "fix.ui_quality", "<absent>"),
             "<absent>", "a line they commented out stays commented out");
}

// 2026-10: the advanced and experimental key cull. About seventy keys went, each fixed at the behaviour it shipped: the temporal pass's
// tuning and A/B switches, the foveated DLSS keys (a feature that shipped off), the closed-arc probes, the UI depth and intro/backdrop
// tuning levels, the flat copy and isolation switches, and the experimental routes' on/off keys (temporal_aa_on_foot_world, on_foot_maps_sharp,
// temporal_aa_before_post, temporal_aa_jitter, temporal_aa_partial, temporal_aa_movers, temporal_aa_blend, temporal_aa_clamp). A line somebody
// set is carried with its value under "this version no longer uses it", reported as retired and not adopted, the setting beside it keeps its
// tuned value, no documentation block is resurrected, and a second merge adds no copy. The shipped file defines none of them.
static void testCullRetiredKeys(const std::wstring& root) {
    printf("\nthe 2026-10 advanced and experimental key cull, against the real edup.ini\n");
    const std::string shipped = readAll(joinPath(root, L"edup.ini"));
    if (shipped.empty()) {
        fail("read the repository's edup.ini", "not found next to the repo root");
        return;
    }
    const char* const removed[] = {
        "temporal_aa_motion", "temporal_aa_current", "temporal_aa_history_sharp", "temporal_aa_jitter_sign", "temporal_aa_jitter_lag",
        "temporal_aa_ship_metres", "temporal_aa_debug", "temporal_aa_diagnostics", "temporal_aa_fsr_reactive", "temporal_aa_fsr_debug",
        "temporal_aa_warm", "temporal_aa_smoke_floor", "temporal_aa_smoke_reactive", "temporal_aa_menu_metres",
        "temporal_aa_movers_tolerance", "temporal_aa_movers_strength", "temporal_aa_hologram_families", "temporal_aa_hologram_floor",
        "temporal_aa_hologram_share", "temporal_aa_hologram_depth", "eye_run_paired", "eye_run_treated", "ui_depth_reactive",
        "ui_ghost_tolerance", "corona_smear_level", "temporal_aa_fovea", "temporal_aa_fovea_shape", "temporal_aa_fovea_edge",
        "temporal_aa_fovea_lead", "temporal_aa_fovea_distance", "temporal_aa_fovea_vertical", "temporal_aa_fovea_top",
        "temporal_aa_fovea_bottom", "temporal_aa_fovea_outer", "temporal_aa_fovea_nasal", "temporal_aa_periphery",
        "temporal_aa_periphery_scale", "temporal_aa_periphery_calm", "temporal_aa_jitter", "temporal_aa_partial", "temporal_aa_movers",
        "temporal_aa_blend", "temporal_aa_clamp", "temporal_aa_on_foot_world", "temporal_aa_before_post", "on_foot_maps_sharp",
        "sun_glare_variant", "sun_glare_probe", "target_indicator_vs", "target_indicator_scale_probe",
        "wake_pulse_indices", "fss_eye_dump", "fss_eye_series", "particle_probe", "intro_probe", "openvr_census", "ui_depth_eyes",
        "ui_depth_test", "dispatch_pair_sync", "dispatch_cb1_lend", "dispatch_cb1_strip", "ui_depth_menus", "ui_depth_variants",
        "ui_depth_alpha", "ui_depth_planes", "ui_depth_families", "ui_depth_exclude", "menu_backdrop_threshold", "menu_backdrop_dither",
        "intro_video_distance", "intro_video_deband", "intro_video_dither", "intro_video_sharpen", "holo_pattern_level",
        "loading_dim_level", "target_indicator_sharpen", "flat_cb_map_cache", "flat_context_isolation",
    };
    int stillDefined = 0;
    for (const char* name : removed) {
        const std::string live = std::string("\n") + name + " =";
        const std::string commented = std::string("\n#") + name + " =";
        if (shipped.find(live) != std::string::npos || shipped.find(commented) != std::string::npos) {
            ++stillDefined;
            fail("the shipped ini no longer defines a removed key", name);
        }
    }
    if (!stillDefined) check(true, "the shipped ini defines none of the removed keys, live or as a template");
    check(shipped.find("#temporal_aa_jitter_phases = 8") != std::string::npos, "the flat jitter cycle key, which stays, is still shipped");

    // The previous version's file: the shipped one with three live experimental lines put back after night_vision_brightness and a
    // commented advanced template after the jitter-phase key, each with a documentation line the new file must not resurrect.
    const std::string eol = shipped.find("\r\n") != std::string::npos ? "\r\n" : "\n";
    const std::string afterBrightness = "\nnight_vision_brightness = 8.0" + eol;
    const std::string afterPhases = "#temporal_aa_jitter_phases = 8" + eol;
    const size_t atBrightness = shipped.find(afterBrightness);
    const size_t atPhases = shipped.find(afterPhases);
    check(atBrightness != std::string::npos && atPhases != std::string::npos && atPhases < atBrightness,
          "the shipped ini has the two lines the cull fixture anchors on, in this order");
    if (atBrightness == std::string::npos || atPhases == std::string::npos || atPhases > atBrightness) return;
    std::string previous = shipped;
    previous.insert(atBrightness + afterBrightness.size(),
        eol + "# CULLED-FIXTURE-DOC-A history weight for the temporal pass." + eol +
        "temporal_aa_blend = 0.90" + eol +
        eol + "# CULLED-FIXTURE-DOC-B the VR world route." + eol +
        "on_foot_maps_sharp = on" + eol +
        eol + "# CULLED-FIXTURE-DOC-C the mover mask." + eol +
        "temporal_aa_movers = off" + eol);
    previous.insert(atPhases + afterPhases.size(),
        eol + "# CULLED-FIXTURE-DOC-D how many metres count as ship." + eol +
        "#temporal_aa_ship_metres = 10" + eol);
    std::string flown = previous;
    const auto setLine = [&](const std::string& oldLine, const std::string& newLine) {
        const size_t p = flown.find("\n" + oldLine + eol);
        if (p != std::string::npos) flown.replace(p + 1, oldLine.size(), newLine);
        else fail("the cull fixture's user file has the line it edits", oldLine.c_str());
    };
    setLine("temporal_aa_blend = 0.90", "temporal_aa_blend = 0.80");
    setLine("temporal_aa_movers = off", "temporal_aa_movers = on");
    setLine("night_vision_brightness = 8.0", "night_vision_brightness = 4.0");
    {
        const size_t p = flown.find("#temporal_aa_ship_metres = 10");
        if (p != std::string::npos) flown.replace(p, strlen("#temporal_aa_ship_metres = 10"), "temporal_aa_ship_metres = 40");
    }

    MergeReport rep;
    const std::string merged = mergeIni(shipped, flown, &previous, {}, &rep);
    expectEq(iniValue(merged, "experimental.night_vision_brightness"), "4.0", "the setting beside the removed keys keeps its tuned value");
    expectEq(iniValue(merged, "experimental.temporal_aa_blend"), "0.80", "a removed live setting is carried with its value, not eaten");
    expectEq(iniValue(merged, "experimental.temporal_aa_movers"), "on", "...and so is a removed switch");
    expectEq(iniValue(merged, "experimental.on_foot_maps_sharp"), "on", "...and a removed default-on key");
    expectEq(iniValue(merged, "advanced.temporal_aa_ship_metres"), "40", "...and a removed advanced template somebody uncommented");
    check(rep.retired.size() == 4 && rep.carried.empty(),
          "all four are reported as retired settings, none as a key this version never shipped",
          std::to_string(rep.retired.size()) + " retired, " + std::to_string(rep.carried.size()) + " carried");
    check(merged.find("this version no longer uses it") != std::string::npos, "each carried line says this version no longer uses it");
    check(merged.find("CULLED-FIXTURE-DOC") == std::string::npos, "the removed keys' documentation blocks are not resurrected");

    // Hand-installed, no base copy: the lines are still carried and still inert; only the note differs.
    MergeReport bareRep;
    const std::string bare = mergeIni(shipped, flown, nullptr, {}, &bareRep);
    expectEq(iniValue(bare, "experimental.temporal_aa_blend"), "0.80", "with no base copy a removed setting is still carried");
    check(bareRep.carried.size() == 4, "and reported as keys this version never shipped");

    // The merge is idempotent on the carried lines.
    MergeReport again;
    const std::string twice = mergeIni(shipped, merged, &shipped, {}, &again);
    size_t copies = 0;
    for (size_t from = 0; (from = twice.find("temporal_aa_blend = 0.80", from)) != std::string::npos; ++from) ++copies;
    check(copies == 1, "a second merge does not duplicate a carried line", std::to_string(copies) + " copies");

    // A file without the lines carries nothing: the new file stands.
    MergeReport quiet;
    const std::string quietMerged = mergeIni(shipped, shipped, &previous, {}, &quiet);
    check(quietMerged == shipped && quiet.retired.empty() && quiet.carried.empty(),
          "a file without the removed lines carries nothing: the new file stands as shipped");
}

// 2026-10-09: fix.scanner_body (the lend that gave the scanner's second-eye lighting draw the first eye's vertex buffer) went, replaced by the repair at the
// game's own input-assembler flush (docs/scanner-body.md), which has no key. A line somebody set is carried with its value under "this version no longer uses
// it", reported as retired and not adopted, its documentation block is not resurrected, and a second merge adds no copy. The shipped file defines none of it.
static void testScannerBodyRetiredKey(const std::wstring& root) {
    printf("\nthe retired scanned-body key, against the real edup.ini\n");
    const std::string shipped = readAll(joinPath(root, L"edup.ini"));
    if (shipped.empty()) {
        fail("read the repository's edup.ini", "not found next to the repo root");
        return;
    }
    check(shipped.find("\nscanner_body =") == std::string::npos && shipped.find("\n#scanner_body =") == std::string::npos,
          "the shipped ini defines no scanner_body, live or as a template");
    const std::string eol = shipped.find("\r\n") != std::string::npos ? "\r\n" : "\n";
    const std::string anchor = "\nnight_vision_stability = 1" + eol;
    const size_t at = shipped.find(anchor);
    check(at != std::string::npos, "the shipped ini has the line the scanned-body fixture anchors on");
    if (at == std::string::npos) return;
    std::string previous = shipped;
    previous.insert(at + anchor.size(), eol + "# SCANNED-FIXTURE-DOC make the scanned body render in both eyes." + eol + "scanner_body = on" + eol);
    std::string flown = previous;
    const size_t line = flown.find("\nscanner_body = on" + eol);
    check(line != std::string::npos, "the fixture's previous file has the line it edits");
    if (line == std::string::npos) return;
    flown.replace(line + 1, strlen("scanner_body = on"), "scanner_body = off");

    MergeReport rep;
    const std::string merged = mergeIni(shipped, flown, &previous, {}, &rep);
    expectEq(iniValue(merged, "fix.scanner_body"), "off", "the retired setting is carried with its value, not eaten");
    check(rep.retired.size() == 1 && rep.carried.empty(), "and reported as a retired setting, not as a key this version never shipped",
          std::to_string(rep.retired.size()) + " retired, " + std::to_string(rep.carried.size()) + " carried");
    check(merged.find("this version no longer uses it") != std::string::npos, "the carried line says this version no longer uses it");
    check(merged.find("SCANNED-FIXTURE-DOC") == std::string::npos, "its documentation block is not resurrected");

    MergeReport bareRep;
    const std::string bare = mergeIni(shipped, flown, nullptr, {}, &bareRep);
    expectEq(iniValue(bare, "fix.scanner_body"), "off", "with no base copy the setting is still carried");
    check(bareRep.carried.size() == 1, "and reported as a key this version never shipped");

    MergeReport again;
    const std::string twice = mergeIni(shipped, merged, &shipped, {}, &again);
    size_t copies = 0;
    for (size_t from = 0; (from = twice.find("scanner_body = off", from)) != std::string::npos; ++from) ++copies;
    check(copies == 1, "a second merge does not duplicate the carried line", std::to_string(copies) + " copies");

    MergeReport quiet;
    check(mergeIni(shipped, shipped, &previous, {}, &quiet) == shipped && quiet.retired.empty() && quiet.carried.empty(),
          "a file without the line carries nothing: the new file stands as shipped");
}

// ---------------------------------------------------------------------------
// the planner
// ---------------------------------------------------------------------------

static void testPlanner() {
    printf("\nthe planner\n");
    const std::wstring dir = L"C:\\Games\\ED\\Products\\elite-dangerous-odyssey-64";
    const PayloadInfo payload = testPayload(kNextIni);
    const Options options = testOptions();

    {   // A clean machine: nothing installed, the game's own runtime in place.
        const Survey s = baseSurvey(dir);
        const Plan plan = planInstall(s, options, payload);
        check(!plan.blocked, "a fresh install is not blocked");
        check(hasStep(plan, Action::WritePayload, nullptr, L"d3d11.dll"), "it writes d3d11.dll");
        check(hasStep(plan, Action::Rename, L"openvr_api.dll", L"openvr_api_orig.dll"),
              "it renames the game's runtime rather than overwriting it");
        check(hasStep(plan, Action::WritePayload, nullptr, L"openvr_api.dll"),
              "it writes our openvr_api.dll");
        check(hasStep(plan, Action::Backup, L"openvr_api.dll", L"openvr_api.dll"),
              "it backs the game's runtime up first");
        expectEq(iniValue(plannedIni(plan), "advanced.real_dll"), "",
                 "with no other mod there is nothing to chain to");
        check(hasStep(plan, Action::WriteText, nullptr, L"state.ini"), "it records what it did");
        check(hasStep(plan, Action::WriteText, nullptr, L"edup.ini.base"),
              "it keeps this version's default ini for the next merge");
    }

    {   // NVIDIA's DLSS runtime: placed only where an NVIDIA card is, and only
        // when the slot is empty or holds the copy we placed.
        PayloadInfo withNgx = payload;
        tset(withNgx, "dlss", "cccc-new-ngx");
        Survey s = baseSurvey(dir);
        s.nvidiaAdapter = true;
        Plan plan = planInstall(s, options, withNgx);
        check(hasStep(plan, Action::WritePayload, nullptr, L"nvngx_dlss.dll"),
              "with an NVIDIA card the DLSS runtime is placed");
        check(plan.nextState.shaOf("dlss") == "cccc-new-ngx",
              "and recorded as ours");
        s.nvidiaAdapter = false;
        plan = planInstall(s, options, withNgx);
        check(!hasStep(plan, Action::WritePayload, nullptr, L"nvngx_dlss.dll"),
              "without one it is not");
        check(notesMention(plan, "No NVIDIA"), "and the report says so");
        s.nvidiaAdapter = true;
        s.ngx = fakeDll(DllKind::Foreign, joinPath(dir, L"nvngx_dlss.dll"), "their-ngx");
        plan = planInstall(s, options, withNgx);
        check(!hasStep(plan, Action::WritePayload, nullptr, L"nvngx_dlss.dll"),
              "a copy that is not ours is left alone");
        check(plan.nextState.shaOf("dlss").empty(), "and not claimed");
        s.state.present = true;
        trecord(s.state, "dlss", "their-ngx");
        plan = planInstall(s, options, withNgx);
        check(hasStep(plan, Action::WritePayload, nullptr, L"nvngx_dlss.dll"),
              "an older copy of ours is updated");
        check(hasStep(plan, Action::Backup, L"nvngx_dlss.dll", L"nvngx_dlss.dll"),
              "and backed up first");
        s.ngx = fakeDll(DllKind::Foreign, joinPath(dir, L"nvngx_dlss.dll"), "cccc-new-ngx");
        plan = planInstall(s, options, withNgx);
        check(!hasStep(plan, Action::WritePayload, nullptr, L"nvngx_dlss.dll"),
              "this build's copy is left alone");
        check(!plan.nextState.shaOf("dlss").empty(), "and still recorded");
        s.ngx = fakeDll(DllKind::Foreign, joinPath(dir, L"nvngx_dlss.dll"), "their-ngx");
        const Plan un = planUninstall(s, options);
        check(hasStep(un, Action::Delete, L"nvngx_dlss.dll", nullptr),
              "uninstall removes the copy EDVR placed");
        trecord(s.state, "dlss", "some-other");
        const Plan un2 = planUninstall(s, options);
        check(!hasStep(un2, Action::Delete, L"nvngx_dlss.dll", nullptr),
              "but not one it did not place");
        const Plan none = planInstall(baseSurvey(dir), options, payload);
        check(!hasStep(none, Action::WritePayload, nullptr, L"nvngx_dlss.dll"),
              "an installer without the runtime never writes one");
    }

    {   // EDHM is already installed as d3d11.dll.
        Survey s = baseSurvey(dir);
        s.d3d11 = fakeDll(DllKind::D3d11Provider, joinPath(dir, L"d3d11.dll"), "edhm-sha",
                          L"3Dmigoto");
        const Plan plan = planInstall(s, options, payload);
        check(hasStep(plan, Action::Rename, L"d3d11.dll", L"d3d11_edhm.dll"),
              "EDHM is renamed aside, not overwritten");
        check(hasStep(plan, Action::Backup, L"d3d11.dll", L"d3d11.dll"), "and backed up first");
        expectEq(iniValue(plannedIni(plan), "advanced.real_dll"), "d3d11_edhm.dll",
                 "EDVR is pointed at it, so both mods run");
        check(notesMention(plan, "EDHM"), "the report names the mod it found");
    }

    {   // Another mod's installer has run since ours and taken the name back.
        Survey s = baseSurvey(dir);
        s.d3d11 = fakeDll(DllKind::D3d11Provider, joinPath(dir, L"d3d11.dll"), "reshade-sha",
                          L"ReShade");
        s.state.present = true;
        trecord(s.state, "graphics", "old-edvr-sha");
        const Plan plan = planInstall(s, options, payload);
        check(hasStep(plan, Action::Rename, L"d3d11.dll", L"d3d11_reshade.dll"),
              "the intruder is kept, under its own name");
        check(hasStep(plan, Action::WritePayload, nullptr, L"d3d11.dll"), "and ED-UP goes back");
        expectEq(iniValue(plannedIni(plan), "advanced.real_dll"), "d3d11_reshade.dll",
                 "with the chain pointed at it");
        check(notesMention(plan, "replaced ED-UP"), "the report says what happened");
    }

    {   // The same mod reinstalled itself over us twice: its older copy is
        // already parked under the name we want to use.
        Survey s = baseSurvey(dir);
        s.d3d11 = fakeDll(DllKind::D3d11Provider, joinPath(dir, L"d3d11.dll"), "edhm-new",
                          L"3Dmigoto");
        s.otherD3d11.push_back(
            fakeDll(DllKind::D3d11Provider, joinPath(dir, L"d3d11_edhm.dll"), "edhm-old",
                    L"3Dmigoto"));
        s.state.present = true;
        trecord(s.state, "graphics", "recorded-edvr-d3d11");
        s.state.chainTarget = L"d3d11_edhm.dll";
        s.state.chainMod = L"EDHM";
        const Plan plan = planInstall(s, options, payload);
        check(hasStep(plan, Action::Backup, L"d3d11_edhm.dll", L"d3d11_edhm.dll"),
              "the older parked copy is backed up before being replaced");
        check(hasStep(plan, Action::Rename, L"d3d11.dll", L"d3d11_edhm.dll"),
              "and the newer one takes its place in the chain");
    }

    {   // An update where nothing has changed at all.
        Survey s = baseSurvey(dir);
        s.d3d11 = fakeDll(DllKind::Edvr, joinPath(dir, L"d3d11.dll"), tsha(payload, "graphics"));
        s.openvrCurrent = fakeDll(DllKind::Edvr, joinPath(s.game.openvrDir, L"openvr_api.dll"),
                                  tsha(payload, "runtime"));
        s.openvrOrig = fakeDll(DllKind::OpenVrRuntime,
                               joinPath(s.game.openvrDir, L"openvr_api_orig.dll"), "game-vr");
        s.iniPresent = true;
        s.iniText = kNextIni;
        s.baseIniText = kNextIni;
        s.state.present = true;
        trecord(s.state, "graphics", tsha(payload, "graphics"));
        s.descriptorPresent = true;
        s.descriptorSha = descriptorShaFor("both");
        s.state.descriptorSha = descriptorShaFor("both");
        // Scope both is the default: its flat file and that file's base are in place too.
        s.flatIniPresent = true;
        s.flatIniText = ttext(payload, "settings_flat");
        s.flatBaseIniText = ttext(payload, "settings_flat");
        s.openxrLoader=fakeDll(DllKind::Foreign,joinPath(s.game.openvrDir,L"openxr_loader.dll"),tsha(payload, "openxr_loader"));
        s.openxrLicense=fakeDll(DllKind::Foreign,joinPath(s.game.openvrDir,L"OPENXR-LOADER-LICENSE.txt"),tsha(payload, "openxr_license"));
        const auto first=planInstall(s,options,payload);
        s.nativeConfig=fakeDll(DllKind::Foreign,joinPath(s.game.openvrDir,L"edup_openxr.ini"),first.nextState.nativeConfigSha);
        const Plan plan = planInstall(s, options, payload);
        check(plan.nothingToDo, "an install that would change nothing says so");
        check(plan.steps.empty(), "and does nothing");
    }

    {   // The same folder, but the user asked for a repair.
        Survey s = baseSurvey(dir);
        s.d3d11 = fakeDll(DllKind::Edvr, joinPath(dir, L"d3d11.dll"), tsha(payload, "graphics"));
        s.openvrCurrent = fakeDll(DllKind::Edvr, joinPath(s.game.openvrDir, L"openvr_api.dll"),
                                  tsha(payload, "runtime"));
        s.openvrOrig = fakeDll(DllKind::OpenVrRuntime,
                               joinPath(s.game.openvrDir, L"openvr_api_orig.dll"), "game-vr");
        s.iniPresent = true;
        s.iniText = kNextIni;
        s.baseIniText = kNextIni;
        Options repair = options;
        repair.repair = true;
        const Plan plan = planInstall(s, repair, payload);
        check(!plan.nothingToDo, "a repair writes even when everything looks right");
        check(hasStep(plan, Action::WritePayload, nullptr, L"d3d11.dll"),
              "a repair rewrites d3d11.dll");
        check(hasStep(plan, Action::WritePayload, nullptr, L"openvr_api.dll"),
              "a repair rewrites openvr_api.dll");
    }

    {   // EDHM's uninstaller ran `del d3d11.dll`, which after our install is
        // OUR file. The chain target is still on disk.
        Survey s = baseSurvey(dir);
        s.d3d11 = fakeDll(DllKind::Absent, joinPath(dir, L"d3d11.dll"), "");
        s.otherD3d11.push_back(fakeDll(DllKind::D3d11Provider, joinPath(dir, L"d3d11_edhm.dll"),
                                       "edhm-sha", L"3Dmigoto"));
        s.state.present = true;
        trecord(s.state, "graphics", "recorded-edvr-d3d11");
        s.state.chainTarget = L"d3d11_edhm.dll";
        s.state.chainMod = L"EDHM";
        const Plan plan = planInstall(s, options, payload);
        check(hasStep(plan, Action::WritePayload, nullptr, L"d3d11.dll"), "EDVR is put back");
        check(notesMention(plan, "Keeping the chain"), "and the chain to EDHM is kept");
        expectEq(iniValue(plannedIni(plan), "advanced.real_dll"), "d3d11_edhm.dll",
                 "and written to the new edup.ini, the one place both profiles read it from");
        expectEq(iniValue(plannedText(plan, L"edup-flat.ini"), "advanced.real_dll", "<absent>"), "",
                 "while the new edup-flat.ini holds no second copy");

        // An edup.ini that exists and was emptied on purpose is the user's: a kept chain does not write itself back.
        Survey emptied = s;
        emptied.iniPresent = true;
        emptied.iniText = std::string(kNextIni);
        emptied.baseIniText = kNextIni;
        const Plan quiet = planInstall(emptied, options, payload);
        expectEq(iniValue(plannedIni(quiet).empty() ? emptied.iniText : plannedIni(quiet), "advanced.real_dll", "<absent>"), "",
                 "an existing edup.ini whose chain was emptied is not refilled by a kept chain");
        // ...but a run that replaces the settings with the shipped defaults makes the file new, and the chain goes into it.
        Options fresh = options;
        fresh.keepSettings = false;
        const Plan replaced = planInstall(emptied, fresh, payload);
        expectEq(iniValue(plannedIni(replaced), "advanced.real_dll"), "d3d11_edhm.dll",
                 "settings replaced by the shipped defaults still carry the kept chain");
    }

    {   // The mod EDVR was chaining to has been uninstalled properly.
        Survey s = baseSurvey(dir);
        s.d3d11 = fakeDll(DllKind::Edvr, joinPath(dir, L"d3d11.dll"), "old-edvr");
        s.state.present = true;
        trecord(s.state, "graphics", "recorded-edvr-d3d11");
        s.state.chainTarget = L"d3d11_edhm.dll";
        s.state.chainMod = L"EDHM";
        s.iniPresent = true;
        s.iniText = std::string(kNextIni) + "\r\n[advanced]\r\nreal_dll = d3d11_edhm.dll\r\n";
        s.baseIniText = kNextIni;
        const Plan plan = planInstall(s, options, payload);
        expectEq(iniValue(plannedIni(plan), "advanced.real_dll", "<absent>"), "",
                 "a chain target that is gone is cleared rather than left dangling");
        check(notesMention(plan, "no longer there"), "and the report says why");
    }

    {   // The game restored its own openvr_api.dll over ours -- an update, or a
        // file verification in the launcher.
        Survey s = baseSurvey(dir);
        s.openvrCurrent = fakeDll(DllKind::OpenVrRuntime,
                                  joinPath(s.game.openvrDir, L"openvr_api.dll"), "game-vr-new");
        s.openvrOrig = fakeDll(DllKind::OpenVrRuntime,
                               joinPath(s.game.openvrDir, L"openvr_api_orig.dll"), "game-vr-old");
        const Plan plan = planInstall(s, options, payload);
        check(hasStep(plan, Action::Rename, L"openvr_api.dll", L"openvr_api_orig.dll"),
              "the current runtime becomes the original");
        check(hasStep(plan, Action::Backup, L"openvr_api_orig.dll", L"openvr_api_orig.dll"),
              "and the superseded one is kept in the backup folder");
        check(notesMention(plan, "newer original"), "the report explains it");
    }

    {   // The worst case: ours is installed and the game's original is gone.
        Survey s = baseSurvey(dir);
        s.openvrCurrent =
            fakeDll(DllKind::Edvr, joinPath(s.game.openvrDir, L"openvr_api.dll"), "old-edvr");
        s.openvrOrig = fakeDll(DllKind::Absent,
                               joinPath(s.game.openvrDir, L"openvr_api_orig.dll"), "");
        const Plan plan = planInstall(s, options, payload);
        check(!plan.blocked && hasStep(plan, Action::WritePayload, nullptr, L"openvr_api.dll"),
              "native update proceeds without an original runtime dependency");
        check(!hasStep(plan,Action::Rename,L"openvr_api.dll",L"openvr_api_orig.dll"),
              "an old EDVR DLL is never preserved as a stock original");
    }

    {   // The same, with one of our own backups to hand.
        Survey s = baseSurvey(dir);
        s.openvrCurrent =
            fakeDll(DllKind::Edvr, joinPath(s.game.openvrDir, L"openvr_api.dll"), "old-edvr");
        s.openvrOrig = fakeDll(DllKind::Absent,
                               joinPath(s.game.openvrDir, L"openvr_api_orig.dll"), "");
        s.openvrOrigInBackups.push_back(
            joinPath(dir, L"edup_backup\\20260101-000000\\openvr_api.dll"));
        const Plan plan = planInstall(s, options, payload);
        check(!hasStep(plan, Action::Backup, L"openvr_api.dll", L"openvr_api_orig.dll"),
              "native startup does not copy a legacy runtime back into use");
        check(hasStep(plan, Action::WritePayload, nullptr, L"openvr_api.dll"),
              "and ED-UP is reinstalled in front of it");
    }

    {   // No Openvr folder: create it and install the complete native package.
        Survey s = baseSurvey(dir);
        s.haveOpenvrDir = false;
        s.game.openvrDir.clear();
        s.openvrCurrent=DllInfo{};
        const Plan plan = planInstall(s, options, payload);
        check(hasStep(plan, Action::WritePayload, nullptr, L"d3d11.dll"),
              "graphics installs in a fresh folder");
        check(hasStep(plan,Action::WritePayload,nullptr,L"openvr_api.dll") &&
              hasStep(plan,Action::WritePayload,nullptr,L"openxr_loader.dll"),
              "the native runtime and loader always accompany graphics");
    }


    {   // openvrOrigName can be anything a caller puts on the Survey struct.
        // A value with a path in it would move the game's runtime out of the
        // folder and over another mod, while the report said "the game's own
        // copy is renamed openvr_api_orig.dll". Anything that is not a plain
        // filename is refused back to the default.
        Survey nested = baseSurvey(dir);
        nested.openvrOrigName = L"sub\\somewhere.dll";
        const Plan nestedPlan = planInstall(nested, options, payload);
        check(hasStep(nestedPlan, Action::Rename, L"openvr_api.dll", L"openvr_api_orig.dll"),
              "a name with a folder in it is refused back to the default name");

        Survey self = baseSurvey(dir);
        self.openvrOrigName = L"openvr_api.dll";   // the file it stands in for
        const Plan selfPlan = planInstall(self, options, payload);
        check(hasStep(selfPlan, Action::Rename, L"openvr_api.dll", L"openvr_api_orig.dll"),
              "and so is naming the file it is supposed to replace");

        Survey custom = baseSurvey(dir);
        custom.openvrOrigName = L"openvr_api_stock.dll";  // a legitimate hand install
        const Plan customPlan = planInstall(custom, options, payload);
        check(hasStep(customPlan, Action::Rename, L"openvr_api.dll", L"openvr_api_stock.dll"),
              "a plain filename is honoured, which is the point of the setting");
    }


    {   // Uninstalling when the game's original is gone must not delete the
        // only openvr_api.dll in the folder -- that leaves VR unable to start,
        // in the name of removing the thing that was making it work.
        Survey s = baseSurvey(dir);
        s.d3d11 = fakeDll(DllKind::Edvr, joinPath(dir, L"d3d11.dll"), tsha(payload, "graphics"));
        s.openvrCurrent = fakeDll(DllKind::Edvr, joinPath(s.game.openvrDir, L"openvr_api.dll"),
                                  tsha(payload, "runtime"));
        s.openvrOrig = fakeDll(DllKind::Absent,
                               joinPath(s.game.openvrDir, L"openvr_api_orig.dll"), "");
        const Plan plan = planUninstall(s, options);
        check(!hasStep(plan, Action::Delete, L"openvr_api.dll", nullptr),
              "uninstall leaves ours in place when there is nothing to put back");
        check(notesMention(plan, "no openvr_api.dll at all"), "and says why");

        // ...unless one of our own backups has the original, which is exactly
        // what that folder is for.
        Survey withBackup = s;
        withBackup.openvrOrigInBackups.push_back(
            joinPath(dir, L"edup_backup\\20260101-000000\\openvr_api.dll"));
        const Plan recovered = planUninstall(withBackup, options);
        // Copied OVER ours rather than deleting first: the folder is never
        // without an openvr_api.dll, not even for the moment between two steps.
        check(hasStep(recovered, Action::Backup, L"openvr_api.dll", L"openvr_api.dll"),
              "with a backup to hand, the game's own file is restored from it");
        check(!hasStep(recovered, Action::Delete, L"openvr_api.dll", nullptr),
              "and ours is replaced in place, never deleted first");
    }

    {   // A second mod taking the d3d11.dll slot means EDVR chains to the new
        // one -- and the old one is still on disk, loaded by nothing. Saying
        // nothing about that is how somebody's EDHM quietly stops working.
        Survey s = baseSurvey(dir);
        s.d3d11 = fakeDll(DllKind::D3d11Provider, joinPath(dir, L"d3d11.dll"), "reshade-sha",
                          L"ReShade");
        s.otherD3d11.push_back(fakeDll(DllKind::D3d11Provider, joinPath(dir, L"d3d11_edhm.dll"),
                                       "edhm-sha", L"3Dmigoto"));
        s.state.present = true;
        trecord(s.state, "graphics", "recorded-edvr-d3d11");
        s.state.chainTarget = L"d3d11_edhm.dll";
        s.state.chainMod = L"EDHM";
        const Plan plan = planInstall(s, options, payload);
        check(notesMention(plan, "can only chain to one"),
              "dropping a previous chain target is reported, not silent");
        check(notesMention(plan, "d3d11_edhm.dll"), "and the report names the one left behind");
    }

    {   // The game is running, out of this very folder.
        Survey s = baseSurvey(dir);
        s.gameRunningHere = true;
        const Plan plan = planInstall(s, options, payload);
        check(plan.blocked && plan.steps.empty(), "nothing is planned while the game is running");
        check(planUninstall(s, options).blocked, "and nothing is taken back out either");
    }

    {   // The process list could not be read. That is not "the game is stopped":
        // it used to be, and the installer went on into a folder the game may
        // have had open. Refused, in words of its own -- closing the game does
        // not cure a check that could not run.
        Survey s = baseSurvey(dir);
        s.gameRunStateUnknown = true;
        const Plan plan = planInstall(s, options, payload);
        check(plan.blocked && plan.steps.empty(),
              "nothing is planned when it cannot be told whether the game is running");
        check(notesMention(plan, "Could not tell whether Elite Dangerous is running"),
              "and the report says the check failed, not that the game is running");
        check(!notesMention(plan, "Elite Dangerous is running. Close it first"),
              "which is a different message from the one for a game that is");
        const Plan out = planUninstall(s, options);
        check(out.blocked && out.steps.empty(), "and nothing is taken back out either");
        check(notesMention(out, "Could not tell whether Elite Dangerous is running"),
              "with the same words on the way out");
        Options repair = options;
        repair.repair = true;
        check(planInstall(s, repair, payload).blocked, "a repair is refused the same way");
    }

    {   // The game is running out of the OTHER install. A machine with two of
        // them is somebody's actual setup, and a refusal that went by the
        // executable's name alone stopped the folder nobody was playing from.
        Survey s = baseSurvey(dir);
        s.gameRunningElsewhere = true;
        const Plan plan = planInstall(s, options, payload);
        check(!plan.blocked && !plan.steps.empty(),
              "a game running from a different folder does not stop this one");
        check(notesMention(plan, "different folder"),
              "and the report says so rather than leaving it unexplained");
        const Plan out = planUninstall(s, options);
        check(!out.blocked, "the same on the way back out");
        check(notesMention(out, "different folder"), "and it says so there too");
    }

    {   // A build made without EDVR's openvr_api.dll. Not a choice anybody can
        // make from the window any more -- both files are the patch -- so it
        // can only be a developer build, and it has to say so rather than
        // quietly installing half of one. package.bat refuses to ship it.
        Survey s = baseSurvey(dir);
        PayloadInfo halfBuild = payload;
        tdrop(halfBuild, "runtime");
        const Plan plan = planInstall(s, options, halfBuild);
        check(!hasStep(plan, Action::Rename, L"openvr_api.dll", L"openvr_api_orig.dll"),
              "a build without the VR half does not touch the game's runtime");
        check(plan.blocked && plan.steps.empty(), "a partial package cannot change any files");
    }

    {   // The elite gate, per case: the message names the game the folder
        // really holds, and only the pinned Odyssey revision gets through.
        Survey s = baseSurvey(dir);
        s.eliteKind = EliteExeKind::Legacy;
        Plan plan = planInstall(s, options, payload);
        check(plan.blocked && plan.steps.empty(), "legacy Elite Dangerous is refused");

        // The installs on offer leave legacy out, by the executable's own words: these are
        // what the two real executables say. A folder's name does not decide it.
        check(versionStringsNameLegacyElite(L"Elite:Dangerous", L"Elite:Dangerous Executable"), "the pre-Odyssey version strings read as legacy");
        check(!versionStringsNameLegacyElite(L"Elite Dangerous: Odyssey", L"Elite Dangerous: Odyssey Executable"), "Odyssey's version strings do not");
        check(!versionStringsNameLegacyElite(L"", L""), "an exe with no version strings is not called legacy");
        GameInstall odysseyInstall, legacyInstall;
        odysseyInstall.dir = L"C:\\Games\\ED\\Products\\elite-dangerous-odyssey-64";
        legacyInstall.dir = L"C:\\Games\\ED\\Products\\elite-dangerous-64";
        const std::vector<GameInstall> kept = withoutLegacyInstalls({legacyInstall, odysseyInstall}, [](const std::wstring& exe) {
            return exe == L"C:\\Games\\ED\\Products\\elite-dangerous-64\\EliteDangerous64.exe";
        });
        check(kept.size() == 1 && kept[0].dir == odysseyInstall.dir, "the list drops a legacy install, tested on its executable's path, and keeps the Odyssey one");
        check(notesMention(plan, "Elite Dangerous (Horizons)"), "and named as Horizons, not Odyssey");
        check(notesMention(plan, "no ED-UP build supports this game"),
              "with no pointer at some other build");

        s.eliteKind = EliteExeKind::OdysseyUnknown;
        s.eliteFileVersion = L"999999";
        plan = planInstall(s, options, payload);
        check(!plan.blocked && !plan.steps.empty(), "an unknown Odyssey revision installs");
        check(problemMentions(plan, "is not the one this ED-UP build was checked against"),
              "with a warning that says why");
        check(problemMentions(plan, "fixes tied to the game build stand down"),
              "and says what stands down");
        check(problemMentions(plan, "999999"), "and names the revision the game reports");
        {   // The plan proceeds exactly as it does for the pinned revision.
            Survey q = s;
            q.eliteKind = EliteExeKind::OdysseyQualified;
            Plan qualified = planInstall(q, options, payload);
            check(!qualified.blocked && plan.steps.size() == qualified.steps.size(),
                  "with the same steps as the pinned revision");
        }

        s.eliteKind = EliteExeKind::Unreadable;
        plan = planInstall(s, options, payload);
        check(plan.blocked && plan.steps.empty(), "an unreadable executable is refused");
        check(notesMention(plan, "could not be read"),
              "and the refusal says the executable could not be read");
    }

    {   // Uninstall, with a chained mod and the original runtime in place.
        Survey s = baseSurvey(dir);
        s.d3d11 = fakeDll(DllKind::Edvr, joinPath(dir, L"d3d11.dll"), tsha(payload, "graphics"));
        s.otherD3d11.push_back(fakeDll(DllKind::D3d11Provider, joinPath(dir, L"d3d11_edhm.dll"),
                                       "edhm-sha", L"3Dmigoto"));
        s.openvrCurrent = fakeDll(DllKind::Edvr, joinPath(s.game.openvrDir, L"openvr_api.dll"),
                                  tsha(payload, "runtime"));
        s.openvrOrig = fakeDll(DllKind::OpenVrRuntime,
                               joinPath(s.game.openvrDir, L"openvr_api_orig.dll"), "game-vr");
        s.iniPresent = true;
        s.iniText = kNextIni;
        s.state.present = true;
        s.state.chainTarget = L"d3d11_edhm.dll";
        s.state.chainMod = L"EDHM";

        const Plan plan = planUninstall(s, options);
        check(hasStep(plan, Action::Delete, L"d3d11.dll", nullptr), "EDVR's d3d11.dll is removed");
        check(hasStep(plan, Action::Rename, L"d3d11_edhm.dll", L"d3d11.dll"),
              "and EDHM gets its name back -- otherwise uninstalling EDVR silently uninstalls it");
        check(hasStep(plan, Action::Rename, L"openvr_api_orig.dll", L"openvr_api.dll"),
              "the game's runtime is put back");
        check(!hasStep(plan, Action::Delete, L"edup.ini", nullptr),
              "settings are left in place by default");

        Options withSettings = options;
        withSettings.removeSettings = true;
        const Plan plan2 = planUninstall(s, withSettings);
        check(hasStep(plan2, Action::Delete, L"edup.ini", nullptr),
              "and removed when that is asked for");
        check(hasStep(plan2, Action::Backup, L"edup.ini", L"edup.ini"),
              "after a copy goes to the backup folder");
    }
}

static void testNativePlanner() {
    printf("\nnative planner\n");
    const std::wstring dir = L"C:\\Games\\ED\\Products\\elite-dangerous-odyssey-64";
    Options o = testOptions();
    PayloadInfo p = testPayload("[fix]\r\nblack_void = 1\r\n"); p.version="native-test";
    tset(p, "graphics", "graphics");
    tset(p, "runtime", "runtime"); tset(p, "openxr_loader", "loader");
    tset(p, "openxr_license", "license");
    Survey s=baseSurvey(dir); s.openxrLoader=fakeDll(DllKind::Absent,joinPath(s.game.openvrDir,L"openxr_loader.dll"),"");
    s.eliteKind=EliteExeKind::OdysseyQualified;
    Plan fresh=planInstall(s,o,p);
    check(!fresh.blocked,"complete native payload plans");
    check(hasStep(fresh,Action::WritePayload,nullptr,L"d3d11.dll"),"native graphics is installed beside Elite");
    check(hasStep(fresh,Action::WritePayload,nullptr,L"openvr_api.dll"),"native runtime is installed in Openvr");
    check(hasStep(fresh,Action::WritePayload,nullptr,L"openxr_loader.dll"),"bundled Khronos loader is installed");
    check(hasStep(fresh,Action::WriteText,nullptr,L"edup_openxr.ini"),"native startup config is written");
    bool systemConfig=false; for(const Step& st:fresh.steps) if(st.action==Action::WriteText && leafOf(st.to)==L"edup_openxr.ini") systemConfig=st.text.find("runtime=system")!=std::string::npos;
    check(systemConfig,"config selects the system runtime");
    PayloadInfo half=p; tvalid(half, "runtime", false);
    check(planInstall(s,o,half).blocked,"missing one native payload rejects the whole plan");
    s.openvrCurrent=fakeDll(DllKind::Foreign,joinPath(s.game.openvrDir,L"openvr_api.dll"),"old-opencomposite",L"OpenComposite");
    Plan upgrade=planInstall(s,o,p);
    check(!upgrade.blocked && hasStep(upgrade,Action::Backup,L"openvr_api.dll",L"openvr_api.dll"),"upgrade preserves a stock or OpenComposite runtime");
    trecord(s.state, "runtime", tsha(p, "runtime")); s.state.nativeOriginalSha="old-opencomposite";
    s.openxrLoader=fakeDll(DllKind::Edvr,joinPath(s.game.openvrDir,L"openxr_loader.dll"),tsha(p, "openxr_loader"));
    trecord(s.state, "openxr_loader", tsha(p, "openxr_loader")); trecord(s.state, "openxr_license", tsha(p, "openxr_license"));
    s.openvrCurrent=fakeDll(DllKind::Edvr,joinPath(s.game.openvrDir,L"openvr_api.dll"),tsha(p, "runtime"));
    s.openvrOrig=fakeDll(DllKind::OpenVrRuntime,joinPath(s.game.openvrDir,L"openvr_api_orig.dll"),"old-opencomposite");
    s.d3d11=fakeDll(DllKind::Edvr,joinPath(dir,L"d3d11.dll"),tsha(p, "graphics"));
    Plan out=planUninstall(s,o);
    check(hasStep(out,Action::Delete,L"openxr_loader.dll",nullptr),"uninstall removes the bundled loader");
    check(hasStep(out,Action::Rename,L"openvr_api_orig.dll",L"openvr_api.dll"),"uninstall restores the original runtime");
}

static void testFlatPlanner() {
    printf("\nflat profile planner\n");
    const std::wstring dir = L"C:\\Games\\ED\\Products\\elite-dangerous-odyssey-64";
    PayloadInfo flat = flatPayloadFor("[fix]\r\ntemporal_aa = off\r\n[advanced]\r\nreal_dll =\r\n");
    Survey s = baseSurvey(dir);
    s.haveOpenvrDir = false;
    Options o = testOptions();
    // The default scope is both, and a payload with no VR runtime refuses it rather than
    // quietly installing flat. Asking for scope flat is the way to install this payload.
    check(planInstall(s, o, flat).blocked, "a payload with no VR runtime refuses the default scope both");
    Options flatOptions = o;
    flatOptions.scope = "flat";
    Plan fresh = planInstall(s, flatOptions, flat);
    check(!fresh.blocked, "flat accepts graphics without the native runtime pair");
    check(fresh.nextState.scope == "flat", "a payload with no runtime installs scope flat when asked");
    check(hasStep(fresh, Action::WritePayload, nullptr, L"d3d11.dll"), "flat installs graphics");
    check(hasStep(fresh, Action::WriteText, nullptr, L"edup_profile.ini"), "flat installs its descriptor");
    check(!hasStep(fresh, Action::WritePayload, nullptr, L"openvr_api.dll"), "flat omits the VR runtime");
    bool makesOpenvr = false;
    for (const Step& step : fresh.steps)
        if (step.action == Action::MakeDir && leafOf(step.to) == L"win64") makesOpenvr = true;
    check(!makesOpenvr, "fresh flat does not create Openvr\\win64");

    Survey markerOnly = s;
    markerOnly.descriptorPresent = true;
    markerOnly.descriptorSha = descriptorShaFor("flat");
    check(installedProfile(markerOnly) == "flat", "canonical flat marker identifies edition without GUI state");
    PayloadInfo vr = testPayload("[fix]\r\ntemporal_aa = off\r\n");
    Plan stays = planInstall(markerOnly, o, vr);
    check(!stays.blocked && stays.nextState.scope == "flat" && !hasStep(stays, Action::WritePayload, nullptr, L"openvr_api.dll"),
          "the VR installer leaves a descriptor-only flat install flat by default: nothing widens");
    Options explicitBoth = o; explicitBoth.scope = "both";
    Plan widened = planInstall(markerOnly, explicitBoth, vr);
    check(!widened.blocked && hasStep(widened, Action::WritePayload, nullptr, L"openvr_api.dll"),
          "explicit scope both over a descriptor-only flat install installs the native runtime");
    check(widened.nextState.profile == "vr" && widened.nextState.scope == "both",
          "that widening records the VR edition and scope both");
    markerOnly.descriptorSha = "unrecognized-marker";
    check(planInstall(markerOnly, explicitBoth, vr).blocked,
          "unknown descriptor is never treated as permission to install VR");

    s.d3d11 = fakeDll(DllKind::D3d11Provider, joinPath(dir, L"d3d11.dll"), "edhm", L"3Dmigoto");
    Plan chained = planInstall(s, flatOptions, flat);
    check(!chained.blocked && hasStep(chained, Action::Rename, L"d3d11.dll", L"d3d11_edhm.dll"),
          "flat uses the existing EDHM chain planner");

    s = baseSurvey(dir);
    s.state.present = true; s.state.profile = "vr";
    trecord(s.state, "runtime", "installed-vr");
    s.state.openvrOrigSha = "game-vr";
    s.openvrCurrent = fakeDll(DllKind::Edvr, joinPath(s.game.openvrDir, L"openvr_api.dll"), "installed-vr");
    s.openvrOrig = fakeDll(DllKind::OpenVrRuntime, joinPath(s.game.openvrDir, L"openvr_api_orig.dll"), "game-vr");
    check(planInstall(s, o, flat).blocked,
          "a flat payload over a VR record defaults to scope both, which it cannot install");
    o.scope = "flat";
    Plan conversion = planInstall(s, o, flat);
    check(!conversion.blocked, "owned VR to flat conversion plans");
    check(hasStep(conversion, Action::Rename, L"openvr_api_orig.dll", L"openvr_api.dll"),
          "conversion restores the game's original runtime");
    s.openvrOrig = fakeDll(DllKind::Absent, joinPath(s.game.openvrDir, L"openvr_api_orig.dll"), "");
    check(planInstall(s, o, flat).blocked, "missing original blocks VR to flat conversion");
}

// ---------------------------------------------------------------------------
// the flat edition's own settings file (edup-flat.ini)
//
// The flat runtime reads edup-flat.ini first and falls back to edup.ini only
// while there is none (config.cpp). The installer used to merge into and edit
// edup.ini for a flat install: it reported success while the game went on
// reading the old flat file, and where there was no flat file it changed the VR
// profile's tuning. Every case here holds one rule: an operation of an edition
// changes the file THAT edition's runtime reads, and the other edition's file
// is left byte for byte as it was.
// ---------------------------------------------------------------------------

// What each shipped edition's defaults look like, in miniature, and the two files
// a folder can hold: the VR profile's edup.ini and the flat profile's own, chosen
// to differ from each other in every way a wrong-file merge could show.
static const char* kFlatTemplate =
    "# EDVR flat settings.\r\n"
    "\r\n"
    "[fix]\r\n"
    "temporal_aa = off\r\n"
    "temporal_aa_model = k\r\n"
    "\r\n"
    "[advanced]\r\n"
    "real_dll =\r\n";

// The same file a version later: one default moved and one setting arrived.
static const char* kFlatTemplateNewer =
    "# EDVR flat settings.\r\n"
    "\r\n"
    "[fix]\r\n"
    "temporal_aa = off\r\n"
    "temporal_aa_model = l\r\n"
    "render_sharpness = 0\r\n"
    "\r\n"
    "[advanced]\r\n"
    "real_dll =\r\n";

// The VR profile's edup.ini -- or, in a folder from before the profiles had files
// of their own, the one file both read. It carries a section and a value that no
// flat file above has.
static const char* kSharedIni =
    "[fix]\r\n"
    "temporal_aa = dlaa\r\n"
    "temporal_aa_model = k\r\n"
    "black_void = 0\r\n"
    "\r\n"
    "[hotkey]\r\n"
    "menu = F5\r\n"
    "\r\n"
    "[advanced]\r\n"
    "real_dll =\r\n";

// The flat profile's own edup-flat.ini, tuned differently.
static const char* kFlatOwnIni =
    "# EDVR flat settings.\r\n"
    "\r\n"
    "[fix]\r\n"
    "temporal_aa = fsr\r\n"
    "temporal_aa_model = k\r\n"
    "\r\n"
    "[advanced]\r\n"
    "real_dll =\r\n";

// What a dry run says when advanced.real_dll is in edup-flat.ini alone and edup.ini has none (installer.md quotes it).
static const char* kMoveNote =
    "Moving advanced.real_dll (d3d11_edhm.dll) from edup-flat.ini to edup.ini, so it is set once and applies to both the VR and flat "
    "profiles. Both files are backed up first; edup-flat.ini keeps no value for it (write real_dll = none there to run flat without "
    "the chain).";

// The payload the flat installer carries, for an apply on real files.
static PayloadProvider flatProvider() {
    return [](const std::string& item, const void** data, size_t* size) {
        static const char kProfile[] = "[install]\r\nschema = 2\r\nscope = flat\r\n";
        if (item == "graphics") {
            *data = kFlatGraphicsBytes;
            *size = sizeof(kFlatGraphicsBytes) - 1;
            return true;
        }
        if (item == "profile") {
            *data = kProfile;
            *size = sizeof(kProfile) - 1;
            return true;
        }
        return false;
    };
}

// The live file `leaf` in `dir` named by any step -- read, replaced, moved,
// removed. A backup's copy under edup_backup\ is a different path and does not
// count: what is asked is whether the plan reaches the file the game reads.
static bool touchesLive(const Plan& plan, const std::wstring& dir, const wchar_t* leaf) {
    const std::wstring live = joinPath(dir, leaf);
    for (const Step& step : plan.steps) {
        if (_wcsicmp(step.from.c_str(), live.c_str()) == 0 ||
            _wcsicmp(step.to.c_str(), live.c_str()) == 0)
            return true;
    }
    return false;
}

// The text a plan would write to the live file `leaf`.
static std::string plannedText(const Plan& plan, const wchar_t* leaf) {
    for (const Step& step : plan.steps) {
        if (step.action == Action::WriteText && _wcsicmp(leafOf(step.to).c_str(), leaf) == 0)
            return step.text;
    }
    return std::string();
}

// A flat edition installed here already, a version ago: its d3d11.dll, its
// descriptor, its record, and the shipped defaults it was installed with as the
// base of the next merge.
static Survey installedFlatSurvey(const std::wstring& dir, const PayloadInfo& installedWith) {
    Survey s = baseSurvey(dir);
    s.haveOpenvrDir = false;
    s.d3d11 = fakeDll(DllKind::Edvr, joinPath(dir, L"d3d11.dll"), "an-older-flat-d3d11");
    s.descriptorPresent = true;
    s.descriptorSha = descriptorShaFor("flat");
    s.state.present = true;
    s.state.profile = "flat";
    s.state.scope = "flat";
    s.state.descriptorSha = descriptorShaFor("flat");
    trecord(s.state, "graphics", "an-older-flat-d3d11");
    s.flatBaseIniText = ttext(installedWith, "settings_flat");
    return s;
}

// ---------------------------------------------------------------------------
// the unified descriptor (schema 2) against the planner
//
// install_edup.py writes `scope = both` with no installer record. The installer
// must take that folder as the VR edition it is: update it, keep its descriptor
// when it already says that, upgrade a schema-1 or record-less copy in place,
// and convert it to flat only through the runtime ownership proofs. A modified
// or unknown descriptor is still refused.
// ---------------------------------------------------------------------------

static std::string unifiedProblems(const Plan& plan) {
    std::string out;
    for (const std::string& problem : plan.problems) out += problem + " ";
    return out;
}

// A `both` folder install_edup.py wrote: EDVR's runtime and graphics in place,
// the game's original runtime kept in a backup, its descriptor, and no record.
static Survey toolBothSurvey(const std::wstring& dir, const PayloadInfo& vr) {
    Survey s = baseSurvey(dir);
    s.d3d11 = fakeDll(DllKind::Edvr, joinPath(dir, L"d3d11.dll"), tsha(vr, "graphics"));
    s.openvrCurrent = fakeDll(DllKind::Edvr, joinPath(s.game.openvrDir, L"openvr_api.dll"), tsha(vr, "runtime"));
    s.openvrOrig = fakeDll(DllKind::Absent, joinPath(s.game.openvrDir, L"openvr_api_orig.dll"), "");
    s.openvrOrigInBackups.push_back(L"C:\\Games\\ED\\backup\\openvr_api_stock.dll");
    s.openxrLoader = fakeDll(DllKind::Edvr, joinPath(s.game.openvrDir, L"openxr_loader.dll"), tsha(vr, "openxr_loader"));
    s.openxrLicense = fakeDll(DllKind::Edvr, joinPath(s.game.openvrDir, L"OPENXR-LOADER-LICENSE.txt"), tsha(vr, "openxr_license"));
    s.descriptorPresent = true;
    s.descriptorSha = descriptorShaFor("both");
    return s;
}

static void testUnifiedDescriptor() {
    printf("\nunified descriptor (schema 2)\n");
    const std::wstring dir = L"C:\\Games\\ED\\Products\\elite-dangerous-odyssey-64";
    const std::string both2 = "[install]\r\nschema = 2\r\nscope = both\r\n";
    const std::string vr2 = "[install]\r\nschema = 2\r\nscope = vr\r\n";
    const std::string flat2 = "[install]\r\nschema = 2\r\nscope = flat\r\n";
    const std::string vr1 = "[install]\r\nschema = 1\r\nprofile = vr\r\n";
    const std::string flat1 = "[install]\r\nschema = 1\r\nprofile = flat\r\n";
    auto shaOf = [](const std::string& text) { return sha256Bytes(text.data(), text.size()); };
    const Options o = testOptions();
    Options convert = o;
    convert.scope = "flat";
    const PayloadInfo vr = testPayload("[fix]\r\ntemporal_aa = off\r\n");
    const PayloadInfo flat = flatPayloadFor("[fix]\r\ntemporal_aa = off\r\n");
    check(descriptorShaFor("both") == shaOf(both2), "the scope both descriptor is the canonical schema-2 text");
    {   // A fresh install writes the canonical text of the scope it installs, whatever the payload carries.
        const Plan fresh = planInstall(baseSurvey(dir), o, vr);
        check(plannedText(fresh, L"edup_profile.ini") == both2, "a fresh VR-payload install writes scope = both");
        check(fresh.nextState.scope == "both", "and records scope both");
        const Plan freshFlat = planInstall(baseSurvey(dir), convert, vr);
        check(plannedText(freshFlat, L"edup_profile.ini") == flat2, "scope flat writes scope = flat, from the planner");
    }

    {   // The review's repro: a folder with no descriptor, given the tool's bytes.
        Survey clean = baseSurvey(dir);
        check(!planInstall(clean, o, vr).blocked, "baseline: a fresh folder plans");
        clean.descriptorPresent = true;
        clean.descriptorSha = shaOf(both2);
        const Plan migrated = planInstall(clean, o, vr);
        check(!migrated.blocked, "a tool-written scope = both descriptor is not refused", unifiedProblems(migrated));
    }
    {   // (a) A tool-written both install, no installer record: the update proceeds and keeps the descriptor.
        const Survey s = toolBothSurvey(dir, vr);
        check(installedProfile(s) == "vr", "a scope = both descriptor identifies the VR edition");
        const Plan plan = planInstall(s, o, vr);
        check(!plan.blocked, "a tool-written both install updates without an installer record", unifiedProblems(plan));
        check(plan.nextState.descriptorSha == shaOf(both2), "the update leaves scope = both");
        check(!hasStep(plan, Action::WriteText, nullptr, L"edup_profile.ini"),
              "and does not rewrite a descriptor that already says both");
    }
    {   // (b) The same folder with an older record holding the schema-1 hash: still proceeds.
        Survey s = toolBothSurvey(dir, vr);
        s.state.present = true;
        s.state.profile = "vr";
        s.state.descriptorSha = shaOf(vr1);
        trecord(s.state, "runtime", tsha(vr, "runtime"));
        const Plan plan = planInstall(s, o, vr);
        check(!plan.blocked, "an older schema-1 record does not block a tool-written both install",
              unifiedProblems(plan));
        check(plan.nextState.descriptorSha == shaOf(both2), "that update records scope = both");
    }
    {   // (b') A schema-1 descriptor the record names is upgraded in place to scope = both.
        Survey s = toolBothSurvey(dir, vr);
        s.descriptorSha = shaOf(vr1);
        s.state.present = true;
        s.state.profile = "vr";
        s.state.descriptorSha = shaOf(vr1);
        const Plan plan = planInstall(s, o, vr);
        check(!plan.blocked, "a schema-1 vr descriptor the record names is upgraded in place", unifiedProblems(plan));
        check(hasStep(plan, Action::WriteText, nullptr, L"edup_profile.ini"),
              "the upgrade rewrites the descriptor");
        check(plan.nextState.descriptorSha == shaOf(both2), "and records scope = both");
    }
    {   // (b'') A schema-1 vr descriptor with no record at all is upgraded in place too.
        Survey s = toolBothSurvey(dir, vr);
        s.descriptorSha = shaOf(vr1);
        const Plan plan = planInstall(s, o, vr);
        check(!plan.blocked, "a schema-1 vr descriptor with no record is upgraded, not refused", unifiedProblems(plan));
    }
    {   // (c) Conversion of a tool-written both install to flat.
        // Without any record nothing proves the runtime is EDVR's, so the conversion stays refused.
        const Plan refused = planInstall(toolBothSurvey(dir, vr), convert, flat);
        check(refused.blocked, "a both install with no record cannot convert: the runtime is unproven");
        // After the GUI update has recorded the install, the conversion goes through the proofs.
        Survey after = toolBothSurvey(dir, vr);
        const Plan update = planInstall(after, o, vr);
        check(!update.blocked, "the GUI update of a tool-written both install plans", unifiedProblems(update));
        after.state = update.nextState;
        after.openxrLoader = fakeDll(DllKind::Edvr, joinPath(after.game.openvrDir, L"openxr_loader.dll"), tsha(vr, "openxr_loader"));
        after.openxrLicense = fakeDll(DllKind::Edvr, joinPath(after.game.openvrDir, L"OPENXR-LOADER-LICENSE.txt"), tsha(vr, "openxr_license"));
        after.nativeConfig = fakeDll(DllKind::Edvr, joinPath(after.game.openvrDir, L"edup_openxr.ini"), update.nextState.nativeConfigSha);
        const Plan conversion = planInstall(after, convert, flat);
        check(!conversion.blocked, "a recorded both install converts to flat through the runtime proofs", unifiedProblems(conversion));
        check(hasStep(conversion, Action::Delete, L"openvr_api.dll", nullptr), "the conversion retires ED-UP's runtime");
        check(hasStep(conversion, Action::Backup, L"openvr_api_stock.dll", L"openvr_api.dll"),
              "the conversion restores the game's original runtime");
        check(conversion.nextState.profile == "flat", "the conversion records the flat edition");
        check(conversion.nextState.descriptorSha == shaOf(flat2), "and ends with scope = flat");
    }
    {   // (d) A modified descriptor is still refused, whatever it nearly says.
        const std::string modified[] = {
            "[install]\r\nschema = 2\r\nscope = bot\r\n",              // one byte changed
            both2 + "note = edited\r\n",                               // an unknown key
            "[install]\nschema = 2\nscope = both\n",                   // LF endings, which no writer produces
        };
        for (const std::string& text : modified) {
            Survey s = toolBothSurvey(dir, vr);
            s.descriptorSha = shaOf(text);
            const Plan plan = planInstall(s, o, vr);
            bool named = false;
            for (const std::string& problem : plan.problems)
                if (problem.find("differs from the recorded file") != std::string::npos) named = true;
            check(plan.blocked && named, "a modified descriptor is refused with the existing message");
        }
    }
    {   // (e) schema-2 vr and flat are recognised; a payload declaring the retired schema 1 is refused.
        Survey markerVr = baseSurvey(dir);
        markerVr.descriptorPresent = true;
        markerVr.descriptorSha = shaOf(vr2);
        check(installedProfile(markerVr) == "vr", "a scope = vr descriptor identifies the VR edition");
        check(!planInstall(markerVr, o, vr).blocked, "a scope = vr install takes the VR payload as an update");

        Survey markerFlat = baseSurvey(dir);
        markerFlat.haveOpenvrDir = false;
        markerFlat.descriptorPresent = true;
        markerFlat.descriptorSha = shaOf(flat2);
        check(installedProfile(markerFlat) == "flat", "a scope = flat descriptor identifies the flat edition");
        const Plan stays = planInstall(markerFlat, o, vr);
        check(!stays.blocked && stays.nextState.scope == "flat",
              "the VR payload updates a scope = flat install and does not widen it");
        Options both = o;
        both.scope = "both";
        check(!planInstall(markerFlat, both, vr).blocked, "an explicit scope both over a scope = flat install installs VR");
        check(!planInstall(markerFlat, o, flat).blocked, "the flat payload updates a scope = flat install");

        // The payload carries no descriptor: the planner writes its own text for the scope, whatever an older installer shipped.
        PayloadInfo retired = vr;
        check(!planInstall(baseSurvey(dir), o, retired).blocked && plannedText(planInstall(baseSurvey(dir), o, retired), L"edup_profile.ini") == both2,
              "a payload carrying a schema-1 descriptor does not change what the planner writes");
    }
    {   // A schema-1 flat install with an older record: the flat update upgrades it to scope = flat.
        Survey fs = installedFlatSurvey(dir, flat);
        fs.descriptorSha = shaOf(flat1);
        fs.state.descriptorSha = shaOf(flat1);
        const Plan plan = planInstall(fs, o, flat);
        check(!plan.blocked, "a schema-1 flat descriptor is upgraded by the flat update", unifiedProblems(plan));
        check(plan.nextState.descriptorSha == shaOf(flat2), "and the flat update records scope = flat");
    }
}

// An older flat install wrote its flat defaults into edup.ini.base. A newer both install changes the descriptor and leaves that record
// behind. The VR customization that equals a flat default must survive the upgrade: the base does not describe the VR file.
static void testStaleRecordBase() {
    printf("\na stale flat record does not vouch for the VR base\n");
    const std::wstring dir = L"C:\\Games\\ED\\Products\\elite-dangerous-odyssey-64";
    const std::string vrDefault = "[fix]\r\ntemporal_aa = off\r\n[hotkey]\r\nmenu = F8\r\n#dump_draws =\r\n[log]\r\nenabled = 1\r\n";
    const std::string flatBase = "[fix]\r\ntemporal_aa = off\r\n[hotkey]\r\nmenu = F8\r\ndump_draws = NUMLOCK\r\n[log]\r\nenabled = 1\r\n";
    std::string userVr = vrDefault;
    const size_t hotkey = userVr.find("#dump_draws =");
    check(hotkey != std::string::npos, "the VR default has the hotkey to customise");
    if (hotkey == std::string::npos) return;
    userVr.replace(hotkey, sizeof("#dump_draws =") - 1, "dump_draws = NUMLOCK");

    const PayloadInfo vr = testPayload(vrDefault);
    Survey s = toolBothSurvey(dir, vr);
    s.openvrOrigInBackups.clear();
    s.state.present = true; s.state.profile = "flat"; s.state.scope = "flat";
    s.state.descriptorSha = descriptorShaFor("flat");
    s.iniPresent = true;
    s.iniText = userVr;
    s.baseIniText = flatBase;
    s.flatIniPresent = true;
    s.flatIniText = kTestFlatIni;
    const Plan plan = planInstall(s, testOptions(), vr);
    check(!plan.blocked, "a both descriptor over a stale flat record is not blocked", unifiedProblems(plan));
    // A plan with no edup.ini write leaves the file as the user has it, which is the outcome asserted.
    const std::string planned = plannedIni(plan);
    expectEq(iniValue(planned.empty() ? userVr : planned, "hotkey.dump_draws", "<absent>"), "NUMLOCK",
             "the edup.ini the install leaves keeps the VR customization equal to a flat default");
}

static void testXessPlanner() {
    printf("\noptional XeSS files: planning and ownership\n");
    const std::wstring dir = L"C:\\Games\\ED\\Products\\elite-dangerous-odyssey-64";
    PayloadInfo p = flatPayloadFor(kFlatTemplate);
    tset(p, "xess", "xess-runtime-new");
    tset(p, "xess_license", "xess-license-new");
    tset(p, "xess_third_party", "xess-third-party-new");
    const Options options = testOptions();
    auto current = [&](const wchar_t* leaf, const std::string& hash, DllKind kind = DllKind::Foreign) {
        return fakeDll(kind, joinPath(dir, leaf), hash);
    };
    auto installed = [&]() {
        Survey s = installedFlatSurvey(dir, p);
        s.d3d11.sha256 = tsha(p, "graphics");
        trecord(s.state, "graphics", tsha(p, "graphics"));
        s.flatIniPresent = true;
        s.flatIniText = ttext(p, "settings_flat");
        s.flatBaseIniText = ttext(p, "settings_flat");
        s.xess = current(L"libxess.dll", tsha(p, "xess"));
        s.xessLicense = current(L"INTEL-XESS-LICENSE.txt", tsha(p, "xess_license"));
        s.xessThirdParty = current(L"INTEL-XESS-THIRD-PARTY.txt", tsha(p, "xess_third_party"));
        return s;
    };

    {   // All three identical files can have arrived manually. Record their
        // ownership without replacing any payload, settings, or base INI.
        Survey s = installed();
        const Plan plan = planInstall(s, options, p);
        check(!plan.blocked && !plan.nothingToDo, "identical XeSS files need a metadata-only adoption");
        check(plan.steps.size() == 2 &&
              hasStep(plan, Action::MakeDir, nullptr, L"edup_install") &&
              hasStep(plan, Action::WriteText, nullptr, L"state.ini") &&
              !hasStep(plan, Action::WriteText, nullptr, L"edup.ini.base") &&
              !hasStep(plan, Action::WriteText, nullptr, L"edup-flat.ini") &&
              !hasStep(plan, Action::WritePayload, nullptr, L"libxess.dll"),
              "adoption writes only the ownership record, not existing files");
        check(notesMention(plan, "libxess.dll (Intel's XeSS-SR runtime) is already this build's"),
              "the report says the XeSS runtime is already this build's");
        const InstallState adopted = parseState(plannedText(plan, L"state.ini"));
        check(adopted.shaOf("xess") == tsha(p, "xess") && adopted.shaOf("xess_license") == tsha(p, "xess_license") &&
              adopted.shaOf("xess_third_party") == tsha(p, "xess_third_party"),
              "[xess] hashes survive the planned state round-trip");
        s.state = adopted;
        const Plan removal = planUninstall(s, options);
        check(hasStep(removal, Action::Delete, L"libxess.dll", nullptr) &&
              hasStep(removal, Action::Delete, L"INTEL-XESS-LICENSE.txt", nullptr) &&
              hasStep(removal, Action::Delete, L"INTEL-XESS-THIRD-PARTY.txt", nullptr),
              "uninstall removes each adopted file by its recorded hash");
    }
    {   // A foreign runtime is left alone, even when the notices are ours.
        Survey s = installed();
        s.xess.sha256 = "foreign-runtime";
        trecord(s.state, "xess", "old-ours");
        const Plan plan = planInstall(s, options, p);
        check(!plan.blocked && !hasStep(plan, Action::WritePayload, nullptr, L"libxess.dll") &&
              notesMention(plan, "different libxess.dll"), "foreign XeSS runtime is preserved");
        check(plan.nextState.shaOf("xess").empty() && plan.nextState.shaOf("xess_license") == tsha(p, "xess_license"),
              "foreign runtime ownership is cleared while identical notice is adopted");
        s.state = plan.nextState;
        const Plan removal = planUninstall(s, options);
        check(!hasStep(removal, Action::Delete, L"libxess.dll", nullptr),
              "uninstall leaves the foreign runtime alone");
    }
    {   // An old runtime whose hash matches our record can be replaced.
        Survey s = installed();
        s.xess.sha256 = "old-ours";
        trecord(s.state, "xess", "old-ours");
        const Plan plan = planInstall(s, options, p);
        check(hasStep(plan, Action::Backup, L"libxess.dll", L"libxess.dll") &&
              hasStep(plan, Action::WritePayload, nullptr, L"libxess.dll") &&
              plan.nextState.shaOf("xess") == tsha(p, "xess"),
              "stale XeSS file that EDVR placed is backed up and updated");
        check(notesMention(plan, "Updating libxess.dll"), "the report says the XeSS runtime is being updated");
    }
    {   // A scanner may make only the optional runtime unreadable. Core
        // graphics and other XeSS files must still proceed.
        Survey s = installed();
        s.d3d11.sha256 = "old-graphics";
        trecord(s.state, "graphics", "old-graphics");
        s.xess = current(L"libxess.dll", "", DllKind::Unreadable);
        trecord(s.state, "xess", "previous-ownership");
        const Plan plan = planInstall(s, options, p);
        check(!plan.blocked && hasStep(plan, Action::WritePayload, nullptr, L"d3d11.dll") &&
              !hasStep(plan, Action::WritePayload, nullptr, L"libxess.dll") &&
              notesMention(plan, "libxess.dll cannot be read"),
              "unreadable optional runtime does not block graphics update");
        check(plan.nextState.shaOf("xess") == "previous-ownership",
              "unreadable destination retains previous ownership evidence");
    }
    {   // The flat payload can carry the frame generation pair without XeSS-SR.
        PayloadInfo fg = flatPayloadFor("[fix]\r\ntemporal_aa = fsr4\r\nxess_frame_generation = on\r\n");
        tset(fg, "xess_fg", "xess-fg-new");
        tset(fg, "xess_ll", "xess-ll-new");
        tset(fg, "xess_license", "xess-license-new");
        tset(fg, "xess_third_party", "xess-third-party-new");
        Options flatOptions = options;
        flatOptions.scope = "flat";
        const Plan plan = planInstall(baseSurvey(dir), flatOptions, fg);
        check(!plan.blocked && hasStep(plan, Action::WritePayload, nullptr, L"libxess_fg.dll") &&
              hasStep(plan, Action::WritePayload, nullptr, L"libxell.dll") &&
              hasStep(plan, Action::WritePayload, nullptr, L"INTEL-XESS-LICENSE.txt") &&
              hasStep(plan, Action::WritePayload, nullptr, L"INTEL-XESS-THIRD-PARTY.txt") &&
              !hasStep(plan, Action::WritePayload, nullptr, L"libxess.dll"),
              "a flat FSR 4 install places both XeSS-FG DLLs and notices without XeSS-SR", unifiedProblems(plan));
        tdrop(fg, "xess_third_party");
        const Plan missing = planInstall(baseSurvey(dir), flatOptions, fg);
        check(missing.blocked && missing.steps.empty() && notesMention(missing, "license notices"),
              "a flat XeSS-FG payload missing a license notice is rejected before staging", unifiedProblems(missing));
    }
    {   // A broken installer payload is still rejected before any writes.
        PayloadInfo missing = p;
        tdrop(missing, "xess_license");
        const Plan plan = planInstall(installed(), options, missing);
        check(plan.blocked && plan.steps.empty() && notesMention(plan, "license notices"),
              "XeSS payload missing a license notice is rejected");
    }
    {   // The VR edition carries the same three files: its edup.ini selects XeSS-SR too.
        PayloadInfo vr = testPayload(kNextIni);
        tset(vr, "xess", "xess-runtime-new");
        tset(vr, "xess_license", "xess-license-new");
        tset(vr, "xess_third_party", "xess-third-party-new");
        const Plan plan = planInstall(baseSurvey(dir), options, vr);
        check(!plan.blocked && hasStep(plan, Action::WritePayload, nullptr, L"libxess.dll") &&
              hasStep(plan, Action::WritePayload, nullptr, L"INTEL-XESS-LICENSE.txt") &&
              hasStep(plan, Action::WritePayload, nullptr, L"INTEL-XESS-THIRD-PARTY.txt"),
              "a VR install carries libxess.dll and both license notices");
        check(notesMention(plan, "Placing libxess.dll"), "the report says the XeSS runtime is being placed");
        check(plan.nextState.shaOf("xess") == tsha(vr, "xess") && plan.nextState.shaOf("xess_license") == tsha(vr, "xess_license") &&
              plan.nextState.shaOf("xess_third_party") == tsha(vr, "xess_third_party"),
              "a VR install records the XeSS files it placed");
    }
}

// ---------------------------------------------------------------------------
// EDVR's files proved by their content when the record does not list them
//
// A record from an older install, or a tool's install whose record is gone, leaves EDVR's files in the folder with nothing to say so.
// Each is EDVR's by what it is: the descriptor by its canonical bytes, the loader, licence and XeSS files by the bytes the payload
// carries, the startup config by its text naming this folder's loader and graphics. A file that matches none of these is kept.
// ---------------------------------------------------------------------------

static const char kTestLoaderBytes[] = "TEST-OPENXR-LOADER-PAYLOAD";
static const char kTestLoaderChanged[] = "TEST-OPENXR-LOADER-PAYLOAD!";   // one byte longer: a different file
static const char kTestLicenseBytes[] = "TEST-OPENXR-LICENSE-PAYLOAD";
static const char kTestXessBytes[] = "TEST-XESS-PAYLOAD";
static const char kTestXessLicenseBytes[] = "TEST-XESS-LICENSE-PAYLOAD";
static const char kTestXessThirdBytes[] = "TEST-XESS-THIRD-PAYLOAD";

static std::string shaOfText(const std::string& text) { return sha256Bytes(text.data(), text.size()); }

// The VR edition's payload with the native and XeSS files it carries, each by the bytes this test gives it.
static PayloadInfo contentPayload() {
    PayloadInfo p = testPayload(kNextIni);
    tset(p, "openxr_loader", shaOfText(kTestLoaderBytes));
    tset(p, "openxr_license", shaOfText(kTestLicenseBytes));
    tset(p, "xess", shaOfText(kTestXessBytes));
    tset(p, "xess_license", shaOfText(kTestXessLicenseBytes));
    tset(p, "xess_third_party", shaOfText(kTestXessThirdBytes));
    return p;
}

// The startup config the planner writes for a folder: the text install_edup.py and the installer both produce.
static std::string startupConfigFor(const std::wstring& dir) {
    return "[openxr]\r\nversion=1\r\nloader=" + toUtf8(joinPath(joinPath(dir, L"Openvr\\win64"), L"openxr_loader.dll")) +
           "\r\ngraphics=" + toUtf8(joinPath(dir, L"d3d11.dll")) + "\r\nruntime=system\r\nseparate_device=1\r\n";
}

// A VR install's leftovers with no record: a `scope = both` descriptor, the OpenXR files and the XeSS trio in EDVR's bytes, and the
// runtime either EDVR's (runtimeIsEdvr) or the game's own openvr_api.dll.
static Survey leftoverSurvey(const std::wstring& dir, const PayloadInfo& p, bool runtimeIsEdvr, const std::string& loaderSha) {
    Survey s = baseSurvey(dir);
    const std::wstring nativeDir = s.game.openvrDir;
    const std::string config = startupConfigFor(dir);
    s.openvrCurrent = runtimeIsEdvr
        ? fakeDll(DllKind::Edvr, joinPath(nativeDir, L"openvr_api.dll"), tsha(p, "runtime"))
        : fakeDll(DllKind::OpenVrRuntime, joinPath(nativeDir, L"openvr_api.dll"), "game-vr");
    s.openxrLoader = fakeDll(DllKind::Foreign, joinPath(nativeDir, L"openxr_loader.dll"), loaderSha);
    s.openxrLicense = fakeDll(DllKind::Foreign, joinPath(nativeDir, L"OPENXR-LOADER-LICENSE.txt"), tsha(p, "openxr_license"));
    s.nativeConfig = fakeDll(DllKind::Foreign, joinPath(nativeDir, L"edup_openxr.ini"), shaOfText(config));
    s.nativeConfigText = config;
    s.xess = fakeDll(DllKind::Foreign, joinPath(dir, L"libxess.dll"), tsha(p, "xess"));
    s.xessLicense = fakeDll(DllKind::Foreign, joinPath(dir, L"INTEL-XESS-LICENSE.txt"), tsha(p, "xess_license"));
    s.xessThirdParty = fakeDll(DllKind::Foreign, joinPath(dir, L"INTEL-XESS-THIRD-PARTY.txt"), tsha(p, "xess_third_party"));
    s.descriptorPresent = true;
    s.descriptorSha = descriptorShaFor("both");
    return s;
}

// The game's own runtime kept beside EDVR's, as the tool and the installer leave it.
static void keepOriginalRuntime(Survey& s) {
    s.openvrOrig = fakeDll(DllKind::OpenVrRuntime, joinPath(s.game.openvrDir, L"openvr_api_orig.dll"), "game-vr");
}

static std::string listing(const std::wstring& dir);   // defined with the scratch-folder tests below

static void testContentOwnership(const std::wstring& scratch) {
    printf("\nEDVR's files proved by content when the record does not list them\n");
    const std::wstring dir = L"C:\\Games\\ED\\Products\\elite-dangerous-odyssey-64";
    const std::string flat2 = "[install]\r\nschema = 2\r\nscope = flat\r\n";
    const PayloadInfo p = contentPayload();
    Options flatOpt = testOptions();
    flatOpt.scope = "flat";

    {   // (a) The folder after an Uninstall that left the both descriptor and the OpenXR files: a flat install is not blocked.
        const Plan plan = planInstall(leftoverSurvey(dir, p, false, shaOfText(kTestLoaderBytes)), flatOpt, p);
        check(!plan.blocked, "a flat install over a both descriptor with no record and the game's original runtime is not blocked",
              unifiedProblems(plan));
        check(hasStep(plan, Action::Delete, L"openxr_loader.dll", nullptr) &&
              hasStep(plan, Action::Delete, L"OPENXR-LOADER-LICENSE.txt", nullptr) &&
              hasStep(plan, Action::Delete, L"edup_openxr.ini", nullptr),
              "and removes the loader, licence and startup config, proved by their content");
        check(hasStep(plan, Action::Backup, L"openxr_loader.dll", nullptr) &&
              hasStep(plan, Action::Backup, L"edup_openxr.ini", nullptr),
              "each of those is backed up before it is removed");
        check(!hasStep(plan, Action::Delete, L"openvr_api.dll", nullptr) &&
              !hasStep(plan, Action::Rename, nullptr, L"openvr_api.dll") &&
              !hasStep(plan, Action::Backup, L"openvr_api.dll", nullptr) &&
              !hasStep(plan, Action::WritePayload, nullptr, L"openvr_api.dll"),
              "and leaves the game's openvr_api.dll alone");
        check(!hasStep(plan, Action::Delete, L"libxess.dll", nullptr) &&
              !hasStep(plan, Action::Delete, L"INTEL-XESS-LICENSE.txt", nullptr),
              "the XeSS files stay: a flat install uses them");
        check(plan.nextState.scope == "flat" && plannedText(plan, L"edup_profile.ini") == flat2,
              "and writes scope = flat");
    }
    {   // (b) The state before an Uninstall: EDVR's runtime, a both descriptor, a stale flat record. The uninstall removes what EDVR
        // placed, and the runtime follows the rules it always has.
        Survey s = leftoverSurvey(dir, p, true, shaOfText(kTestLoaderBytes));
        keepOriginalRuntime(s);
        s.state.present = true; s.state.profile = "flat"; s.state.scope = "flat";
        s.state.descriptorSha = descriptorShaFor("flat");
        const Plan plan = planUninstall(s, testOptions(), p);
        check(!plan.blocked, "an uninstall of that state is not blocked", unifiedProblems(plan));
        check(hasStep(plan, Action::Delete, L"edup_profile.ini", nullptr),
              "removes the both descriptor, though the record says flat");
        check(hasStep(plan, Action::Delete, L"openxr_loader.dll", nullptr) &&
              hasStep(plan, Action::Delete, L"OPENXR-LOADER-LICENSE.txt", nullptr) &&
              hasStep(plan, Action::Delete, L"edup_openxr.ini", nullptr),
              "removes the loader, licence and startup config without a record");
        // Payload-identical, with no record or receipt listing them: nothing shows EDVR placed them, so they are kept.
        check(!hasStep(plan, Action::Delete, L"libxess.dll", nullptr) &&
              !hasStep(plan, Action::Delete, L"INTEL-XESS-LICENSE.txt", nullptr) &&
              !hasStep(plan, Action::Delete, L"INTEL-XESS-THIRD-PARTY.txt", nullptr) &&
              notesMention(plan, "nothing shows ED-UP placed it"),
              "keeps the XeSS trio: a payload match with no record or receipt is not proof");
        check(hasStep(plan, Action::Delete, L"openvr_api.dll", nullptr) &&
              hasStep(plan, Action::Rename, L"openvr_api_orig.dll", L"openvr_api.dll"),
              "and puts the game's own openvr_api.dll back, as before");
    }
    {   // (c) A loader with one byte changed matches neither proof: nothing removes it, install or uninstall, and it is said so.
        const std::string changed = shaOfText(kTestLoaderChanged);
        Survey s = leftoverSurvey(dir, p, true, changed);
        keepOriginalRuntime(s);
        const Plan removal = planUninstall(s, testOptions(), p);
        check(!hasStep(removal, Action::Delete, L"openxr_loader.dll", nullptr) &&
              notesMention(removal, "Keeping a changed OpenXR file"),
              "uninstall keeps a loader that matches neither the record nor the payload, with a note");
        check(hasStep(removal, Action::Delete, L"OPENXR-LOADER-LICENSE.txt", nullptr),
              "the licence beside it is still removed");
        const Plan flatPlan = planInstall(leftoverSurvey(dir, p, false, changed), flatOpt, p);
        check(!flatPlan.blocked && !hasStep(flatPlan, Action::Delete, L"openxr_loader.dll", nullptr) &&
              notesMention(flatPlan, "Keeping a changed OpenXR file"),
              "a flat install keeps it too, with a note");
    }
    {   // (d) A startup config naming another folder's loader is not this folder's EDVR config; a descriptor edited by hand is not EDVR's.
        Survey s = leftoverSurvey(dir, p, true, shaOfText(kTestLoaderBytes));
        keepOriginalRuntime(s);
        s.nativeConfigText = "[openxr]\r\nversion=1\r\nloader=D:\\Other\\openxr_loader.dll\r\ngraphics=" +
                             toUtf8(joinPath(dir, L"d3d11.dll")) + "\r\nruntime=system\r\nseparate_device=1\r\n";
        s.nativeConfig.sha256 = shaOfText(s.nativeConfigText);
        s.descriptorSha = shaOfText("[install]\r\nschema = 2\r\nscope = both\r\n# edited by hand\r\n");
        const Plan plan = planUninstall(s, testOptions(), p);
        check(!hasStep(plan, Action::Delete, L"edup_openxr.ini", nullptr) &&
              notesMention(plan, "Keeping a changed OpenXR file"),
              "a startup config naming another loader is kept, with a note");
        check(!hasStep(plan, Action::Delete, L"edup_profile.ini", nullptr) &&
              notesMention(plan, "Keeping an unverified edup_profile.ini"),
              "a descriptor that is not one of ED-UP's texts is kept, with a note");
    }
    {   // Planning writes nothing: the cases above are planned over real files, and the folder is listed before and after.
        const std::wstring cdir = joinPath(scratch, L"content-ownership");
        removeTree(cdir);
        makeTree(joinPath(cdir, L"Openvr\\win64"));
        writeAll(joinPath(cdir, L"Openvr\\win64\\openxr_loader.dll"), kTestLoaderBytes);
        writeAll(joinPath(cdir, L"Openvr\\win64\\OPENXR-LOADER-LICENSE.txt"), kTestLicenseBytes);
        writeAll(joinPath(cdir, L"Openvr\\win64\\edup_openxr.ini"), startupConfigFor(cdir));
        writeAll(joinPath(cdir, L"Openvr\\win64\\openvr_api.dll"), "game-vr");
        writeAll(joinPath(cdir, L"edup_profile.ini"), "[install]\r\nschema = 2\r\nscope = both\r\n");
        writeAll(joinPath(cdir, L"libxess.dll"), kTestXessBytes);
        const std::string before = listing(cdir) + listing(joinPath(cdir, L"Openvr\\win64"));
        planInstall(leftoverSurvey(cdir, p, false, shaOfText(kTestLoaderBytes)), flatOpt, p);
        planUninstall(leftoverSurvey(cdir, p, true, shaOfText(kTestLoaderBytes)), testOptions(), p);
        planUninstall(leftoverSurvey(cdir, p, false, shaOfText(kTestLoaderChanged)), testOptions(), p);
        check((listing(cdir) + listing(joinPath(cdir, L"Openvr\\win64"))) == before,
              "and planning the three cases over real files changed nothing in the folder");
    }
}

// A file whose bytes are EDVR's is removed only with provenance: the record, or the tool's receipt, lists it. Another mod's identical
// copy of a Khronos loader, or of the XeSS runtime, is someone else's and stays where it is.
static void testSharedFilesKept() {
    printf("\na shared file is removed only with EDVR provenance\n");
    const std::wstring dir = L"C:\\Games\\ED\\Products\\elite-dangerous-odyssey-64";
    const PayloadInfo p = contentPayload();
    const std::wstring loaderPath = joinPath(joinPath(dir, L"Openvr\\win64"), L"openxr_loader.dll");
    const char* kept = "matches ED-UP's copy but nothing shows ED-UP placed it; left alone";
    {   // A fresh flat install, stock runtime, no record, no descriptor: another mod's loader matching the payload is kept.
        Survey s = baseSurvey(dir);
        s.openxrLoader = fakeDll(DllKind::Foreign, loaderPath, tsha(p, "openxr_loader"));
        Options o = testOptions();
        o.scope = "flat";
        const Plan plan = planInstall(s, o, p);
        check(!plan.blocked, "a fresh flat install over a stock runtime is not blocked", unifiedProblems(plan));
        check(!hasStep(plan, Action::Delete, L"openxr_loader.dll", nullptr) &&
              !hasStep(plan, Action::Backup, L"openxr_loader.dll", nullptr),
              "the matching loader is neither backed up nor removed");
        check(notesMention(plan, kept), "and the report says nothing shows ED-UP placed it");
    }
    {   // The same bytes with the record listing them: the file is EDVR's, and goes.
        Survey s = baseSurvey(dir);
        s.openxrLoader = fakeDll(DllKind::Foreign, loaderPath, tsha(p, "openxr_loader"));
        s.state.present = true; s.state.profile = "vr"; s.state.scope = "both";
        trecord(s.state, "openxr_loader", tsha(p, "openxr_loader"));
        Options o = testOptions();
        o.scope = "flat";
        check(hasStep(planInstall(s, o, p), Action::Delete, L"openxr_loader.dll", nullptr),
              "a loader the record lists is removed by a flat install");
    }
    {   // The same bytes with the tool's receipt listing them as placed: EDVR's, and removed.
        Survey s = baseSurvey(dir);
        s.openxrLoader = fakeDll(DllKind::Foreign, loaderPath, tsha(p, "openxr_loader"));
        ToolReceiptFile placed;
        placed.key = "loader"; placed.target = loaderPath; placed.installedSha = tsha(p, "openxr_loader");
        ToolReceipt receipt;
        receipt.native = true; receipt.files.push_back(placed);
        s.toolReceipts.push_back(receipt);
        Options o = testOptions();
        o.scope = "flat";
        check(hasStep(planInstall(s, o, p), Action::Delete, L"openxr_loader.dll", nullptr),
              "a loader the tool's receipt lists as placed is removed");
    }
    {   // XeSS: payload-identical libxess.dll and no record or receipt entry is kept on uninstall; a record or a receipt removes it.
        const std::wstring xess = joinPath(dir, L"libxess.dll");
        Survey bare = baseSurvey(dir);
        bare.xess = fakeDll(DllKind::Foreign, xess, tsha(p, "xess"));
        const Plan kept1 = planUninstall(bare, testOptions(), p);
        check(!hasStep(kept1, Action::Delete, L"libxess.dll", nullptr) && notesMention(kept1, kept),
              "uninstall keeps a payload-identical libxess.dll with no record or receipt entry");
        Survey recorded = bare;
        recorded.state.present = true; trecord(recorded.state, "xess", tsha(p, "xess"));
        check(hasStep(planUninstall(recorded, testOptions(), p), Action::Delete, L"libxess.dll", nullptr),
              "uninstall removes it when the record lists it");
        Survey listed = bare;
        ToolReceiptFile placed;
        placed.key = "xess"; placed.target = xess; placed.installedSha = tsha(p, "xess");
        ToolReceipt receipt;
        receipt.native = true; receipt.files.push_back(placed);
        listed.toolReceipts.push_back(receipt);
        check(hasStep(planUninstall(listed, testOptions(), p), Action::Delete, L"libxess.dll", nullptr),
              "and when the tool's receipt lists it as placed");
    }
}

static std::string jsonString(const std::wstring& path) {
    std::string out = "\"";
    for (const char c : toUtf8(path)) {
        if (c == '\\') out += "\\\\";
        else out += c;
    }
    return out + "\"";
}

// A version 2 native receipt as install_edup.py writes it, with one entry: the loader it placed. The key carries a \u escape.
static std::string receiptText(const std::wstring& target, const char* state, const std::string& loaderSha) {
    return std::string("{\"version\": 2, \"kind\": \"edvr-native-openxr\", \"target\": ") + jsonString(target) +
           ", \"state\": \"" + state + "\", \"files\": [{\"key\": \"lo\\u0061der\", \"target\": " +
           jsonString(joinPath(target, L"Openvr\\win64\\openxr_loader.dll")) +
           ", \"backup\": null, \"before_sha256\": null, \"installed_sha256\": \"" + loaderSha + "\"}]}";
}

// A plain receipt's last write, as a local time: install_edup.py ranks the plain receipt by its last write against the stamps in its
// siblings' names (local), and stamps a rotated receipt with that write.
static void receiptWrittenAt(const std::wstring& path, WORD year, WORD month, WORD day, WORD hour) {
    SYSTEMTIME local{}, utc{};
    local.wYear = year; local.wMonth = month; local.wDay = day; local.wHour = hour;
    FILETIME ft{};
    HANDLE h = CreateFileW(path.c_str(), FILE_WRITE_ATTRIBUTES, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
    const bool ok = h != INVALID_HANDLE_VALUE && TzSpecificLocalTimeToSystemTime(nullptr, &local, &utc) &&
                    SystemTimeToFileTime(&utc, &ft) && SetFileTime(h, nullptr, nullptr, &ft);
    if (h != INVALID_HANDLE_VALUE) CloseHandle(h);
    check(ok, "the receipt fixture's write time is set");
}

static void testToolReceipts(const std::wstring& scratch) {
    printf("\nthe tool's receipts: which one is read, and what it proves\n");
    const std::wstring root = joinPath(scratch, L"tool-receipts");
    auto fresh = [&](const wchar_t* name) {
        const std::wstring dir = joinPath(root, name);
        removeTree(dir);
        makeTree(dir);
        return dir;
    };
    {   // The current receipt is read, and its escaped key is decoded.
        const std::wstring dir = fresh(L"current");
        writeAll(joinPath(dir, L"edvr_native_receipt.json"), receiptText(dir, "installed", "now"));
        const std::vector<ToolReceipt> got = readToolReceipts(dir);
        check(got.size() == 1 && got[0].native && got[0].files.size() == 1 && got[0].files[0].key == "loader" &&
              got[0].files[0].installedSha == "now" && got[0].files[0].backup.empty(),
              "the installed native receipt is read, its \\u-escaped key decoded");
    }
    const auto writtenAt = receiptWrittenAt;
    {   // Named before the rotation: the plain receipt is the FIRST install's and the oldest. Of the backup-named siblings the newest
        // stamp wins, then the highest counter, as install_edup.py picks its current receipt.
        const std::wstring dir = fresh(L"siblings");
        writeAll(joinPath(dir, L"edvr_native_receipt.json"), receiptText(dir, "installed", "base"));
        writtenAt(joinPath(dir, L"edvr_native_receipt.json"), 2026, 10, 1, 8);
        writeAll(joinPath(dir, L"edvr_native_receipt.json.pre-a-20261012-090000.bak"), receiptText(dir, "installed", "older"));
        writeAll(joinPath(dir, L"edvr_native_receipt.json.pre-a-20261013-120000.bak"), receiptText(dir, "installed", "same-stamp-0"));
        writeAll(joinPath(dir, L"edvr_native_receipt.json.pre-a-20261013-120000.bak.2"), receiptText(dir, "installed", "newest"));
        const std::vector<ToolReceipt> got = readToolReceipts(dir);
        check(got.size() == 1 && got[0].files.size() == 1 && got[0].files[0].installedSha == "newest",
              "the newest backup-named sibling is the current receipt, the highest counter breaking the tie");
    }
    {   // Named by the rotation: the plain receipt is the newest, its predecessors carry stamps of their own last writes.
        const std::wstring dir = fresh(L"rotated");
        writeAll(joinPath(dir, L"edvr_native_receipt.json.pre-b-20261012-090000.bak"), receiptText(dir, "installed", "older"));
        writeAll(joinPath(dir, L"edvr_native_receipt.json.pre-b-20261013-120000.bak"), receiptText(dir, "installed", "previous"));
        writeAll(joinPath(dir, L"edvr_native_receipt.json"), receiptText(dir, "installed", "plain"));
        writtenAt(joinPath(dir, L"edvr_native_receipt.json"), 2026, 10, 14, 9);
        const std::vector<ToolReceipt> got = readToolReceipts(dir);
        check(got.size() == 1 && got[0].files.size() == 1 && got[0].files[0].installedSha == "plain",
              "a plain receipt written after its rotated predecessors is the current receipt");
        const std::vector<ToolReceipt> history = readNativeReceiptHistory(dir);
        check(history.size() == 2 && history[0].files[0].installedSha == "previous" && history[1].files[0].installedSha == "older",
              "the rotated receipts are the history, newest first");
    }
    {   // A receipt for another folder, one still staging, and one that does not parse prove nothing and are not read.
        const std::wstring dir = fresh(L"refused");
        writeAll(joinPath(dir, L"edvr_native_receipt.json"), receiptText(L"C:\\Games\\Elsewhere", "installed", "x"));
        check(readToolReceipts(dir).empty(), "a receipt for another folder is not read");
        writeAll(joinPath(dir, L"edvr_native_receipt.json"), receiptText(dir, "staging", "x"));
        check(readToolReceipts(dir).empty(), "a receipt still staging is not read");
        writeAll(joinPath(dir, L"edvr_native_receipt.json"), receiptText(dir, "installed", "x").substr(0, 60));
        check(readToolReceipts(dir).empty(), "a receipt that does not parse is not read");
    }
    {   // The flat receipt is read beside the native one: each family has its own newest receipt.
        const std::wstring dir = fresh(L"both-kinds");
        writeAll(joinPath(dir, L"edvr_native_receipt.json"), receiptText(dir, "installed", "n"));
        writeAll(joinPath(dir, L"edvr_flat_receipt.json"),
                 "{\"version\": 2, \"kind\": \"edvr-flat\", \"target\": " + jsonString(dir) +
                 ", \"state\": \"installed\", \"files\": [{\"key\": \"graphics\", \"target\": " +
                 jsonString(joinPath(dir, L"d3d11.dll")) +
                 ", \"backup\": null, \"before_sha256\": null, \"installed_sha256\": \"g\"}]}");
        const std::vector<ToolReceipt> got = readToolReceipts(dir);
        check(got.size() == 2 && got[0].native && !got[1].native && got[1].files[0].key == "graphics",
              "the native and the flat receipt are both read");
    }
    {   // The current (edup_) plain receipt, written after the legacy backup-named siblings, is the current receipt; they are history.
        const std::wstring dir = fresh(L"edup-plain");
        writeAll(joinPath(dir, L"edvr_native_receipt.json.pre-c-20261012-090000.bak"), receiptText(dir, "installed", "legacy-older"));
        writeAll(joinPath(dir, L"edvr_native_receipt.json.pre-c-20261013-120000.bak"), receiptText(dir, "installed", "legacy-previous"));
        writeAll(joinPath(dir, L"edup_native_receipt.json"), receiptText(dir, "installed", "edup-plain"));
        receiptWrittenAt(joinPath(dir, L"edup_native_receipt.json"), 2026, 10, 14, 9);
        const std::vector<ToolReceipt> got = readToolReceipts(dir);
        check(got.size() == 1 && got[0].files.size() == 1 && got[0].files[0].installedSha == "edup-plain",
              "an edup plain receipt written after its legacy siblings is the current receipt");
        const std::vector<ToolReceipt> history = readNativeReceiptHistory(dir);
        check(history.size() == 2 && history[0].files[0].installedSha == "legacy-previous" && history[1].files[0].installedSha == "legacy-older",
              "the legacy receipts are the history, newest first");
    }
    {   // A folder mixing the spellings: a legacy sibling newer than the edup plain receipt is the current one; with equal stamps
        // the edup spelling wins the tie.
        const std::wstring dir = fresh(L"mixed");
        writeAll(joinPath(dir, L"edup_native_receipt.json"), receiptText(dir, "installed", "edup-plain"));
        receiptWrittenAt(joinPath(dir, L"edup_native_receipt.json"), 2026, 10, 1, 8);
        writeAll(joinPath(dir, L"edvr_native_receipt.json.pre-d-20261013-120000.bak"), receiptText(dir, "installed", "legacy-sibling"));
        const std::vector<ToolReceipt> got = readToolReceipts(dir);
        check(got.size() == 1 && got[0].files[0].installedSha == "legacy-sibling",
              "a legacy sibling newer than the edup plain receipt is the current receipt");
        writeAll(joinPath(dir, L"edup_native_receipt.json.pre-d-20261013-120000.bak"), receiptText(dir, "installed", "edup-sibling"));
        const std::vector<ToolReceipt> tied = readToolReceipts(dir);
        check(tied.size() == 1 && tied[0].files[0].installedSha == "edup-sibling",
              "with equal stamps the edup spelling wins the tie over the legacy one");
    }
    {   // Only legacy names, the plain one oldest by its write time: the newest legacy sibling is read.
        const std::wstring dir = fresh(L"legacy-only");
        writeAll(joinPath(dir, L"edvr_native_receipt.json"), receiptText(dir, "installed", "plain-old"));
        receiptWrittenAt(joinPath(dir, L"edvr_native_receipt.json"), 2026, 10, 1, 8);
        writeAll(joinPath(dir, L"edvr_native_receipt.json.pre-e-20261013-120000.bak"), receiptText(dir, "installed", "newest-sibling"));
        const std::vector<ToolReceipt> got = readToolReceipts(dir);
        check(got.size() == 1 && got[0].files[0].installedSha == "newest-sibling",
              "a folder with only legacy receipts still reads its newest sibling");
    }
}

// A minimal x64 PE whose export directory names the functions given: enough for probeDll to read the file as the OpenVR runtime
// (VR_InitInternal) or as EDVR's (an edvr* export). It is never loaded or run.
static std::string syntheticPe(const std::vector<std::string>& exports) {
    const DWORD sectionRva = 0x1000, sectionRaw = 0x200, sectionSize = 0x800;
    const DWORD exportSize = 0x600;   // the directory and its tables; the code sits past it
    const DWORD codeOffset = 0x600;
    std::string img(sectionRaw + sectionSize, '\0');
    IMAGE_DOS_HEADER dos{};
    dos.e_magic = IMAGE_DOS_SIGNATURE;
    dos.e_lfanew = 0x40;
    memcpy(&img[0], &dos, sizeof dos);
    IMAGE_NT_HEADERS64 nt{};
    nt.Signature = IMAGE_NT_SIGNATURE;
    nt.FileHeader.Machine = IMAGE_FILE_MACHINE_AMD64;
    nt.FileHeader.NumberOfSections = 1;
    nt.FileHeader.SizeOfOptionalHeader = sizeof(IMAGE_OPTIONAL_HEADER64);
    nt.FileHeader.Characteristics = IMAGE_FILE_EXECUTABLE_IMAGE | IMAGE_FILE_DLL;
    nt.OptionalHeader.Magic = IMAGE_NT_OPTIONAL_HDR64_MAGIC;
    nt.OptionalHeader.SectionAlignment = 0x1000;
    nt.OptionalHeader.FileAlignment = 0x200;
    nt.OptionalHeader.SizeOfImage = sectionRva + sectionSize;
    nt.OptionalHeader.SizeOfHeaders = sectionRaw;
    nt.OptionalHeader.NumberOfRvaAndSizes = IMAGE_NUMBEROF_DIRECTORY_ENTRIES;
    nt.OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_EXPORT].VirtualAddress = sectionRva;
    nt.OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_EXPORT].Size = exportSize;
    memcpy(&img[dos.e_lfanew], &nt, sizeof nt);
    IMAGE_SECTION_HEADER section{};
    memcpy(section.Name, ".edata", 6);
    section.Misc.VirtualSize = sectionSize;
    section.VirtualAddress = sectionRva;
    section.SizeOfRawData = sectionSize;
    section.PointerToRawData = sectionRaw;
    section.Characteristics = IMAGE_SCN_CNT_INITIALIZED_DATA | IMAGE_SCN_MEM_READ | IMAGE_SCN_MEM_EXECUTE;
    memcpy(&img[dos.e_lfanew + sizeof nt], &section, sizeof section);

    const DWORD n = static_cast<DWORD>(exports.size());
    const DWORD functions = 0x40, names = functions + 4 * n, ordinals = names + 4 * n, text = ordinals + 2 * n;
    IMAGE_EXPORT_DIRECTORY dir{};
    dir.Base = 1;
    dir.NumberOfFunctions = n;
    dir.NumberOfNames = n;
    dir.AddressOfFunctions = sectionRva + functions;
    dir.AddressOfNames = sectionRva + names;
    dir.AddressOfNameOrdinals = sectionRva + ordinals;
    memcpy(&img[sectionRaw], &dir, sizeof dir);
    const DWORD code = sectionRva + codeOffset;
    DWORD cursor = text;
    for (DWORD i = 0; i < n; ++i) {
        const DWORD nameRva = sectionRva + cursor;
        const WORD ordinal = static_cast<WORD>(i);
        memcpy(&img[sectionRaw + functions + 4 * i], &code, sizeof code);
        memcpy(&img[sectionRaw + names + 4 * i], &nameRva, sizeof nameRva);
        memcpy(&img[sectionRaw + ordinals + 2 * i], &ordinal, sizeof ordinal);
        memcpy(&img[sectionRaw + cursor], exports[i].c_str(), exports[i].size() + 1);
        cursor += static_cast<DWORD>(exports[i].size() + 1);
    }
    img[sectionRaw + codeOffset] = '\xC3';
    return img;
}

// The tool's layout over a stock game, as install_edup.py leaves it: EDVR's runtime in place, the game's own runtime in the tool's backup
// beside it, and the receipt naming both. Each step runs over real files: survey, update, re-survey, then either flat conversion or uninstall.
static void testToolAdoption(const std::wstring& scratch) {
    printf("\nthe original runtime the tool backed up, over real files\n");
    const std::wstring gameDir = joinPath(scratch, L"tool-adoption\\game");
    const std::wstring openvr = joinPath(gameDir, L"Openvr\\win64");
    const std::wstring backup = joinPath(openvr, L"openvr_api.dll.pre-tool-20261013-101500.bak");
    const std::string stock = syntheticPe({"VR_InitInternal", "VR_GetGenericInterface"});
    const std::string edvr = syntheticPe({"VR_InitInternal", "edvrConfigureNativeRuntime"});
    const std::string graphics = syntheticPe({"edvrAcquireNativeGraphics"});
    // probeDll reads a file's hash only from a PE image, so the loader is one, as the real Khronos loader is.
    const std::string loader = syntheticPe({"xrGetInstanceProcAddr"});
    const std::string license(kTestLicenseBytes, sizeof kTestLicenseBytes - 1);

    PayloadInfo vr = testPayload(kNextIni);
    tset(vr, "runtime", shaOfText(edvr));
    tset(vr, "graphics", shaOfText(graphics));
    tset(vr, "openxr_loader", shaOfText(loader));
    tset(vr, "openxr_license", shaOfText(license));
    PayloadInfo flat = flatPayloadFor(kTestFlatIni);
    tset(flat, "graphics", shaOfText(graphics));
    Options flatOptions = testOptions();
    flatOptions.scope = "flat";
    const PayloadProvider provide = [&](const std::string& item, const void** data, size_t* size) {
        const std::string* bytes = item == "runtime" ? &edvr : item == "graphics" ? &graphics
                                 : item == "openxr_loader" ? &loader : item == "openxr_license" ? &license : nullptr;
        if (!bytes) return false;
        *data = bytes->data();
        *size = bytes->size();
        return true;
    };
    const GameInstall game = baseSurvey(gameDir).game;
    auto survey = [&]() {
        Survey s = surveyTarget(game);
        s.eliteKind = EliteExeKind::OdysseyQualified;
        s.gameRunningHere = s.gameRunningElsewhere = s.gameRunStateUnknown = false;
        return s;
    };
    // The tool's receipt for this layout; `beforeSha` is what it records for the backup.
    auto lay = [&](const std::string& beforeSha) {
        removeTree(gameDir);
        makeTree(openvr);
        writeAll(joinPath(gameDir, L"EliteDangerous64.exe"), "not really the game");
        writeAll(joinPath(openvr, L"openvr_api.dll"), edvr);
        writeAll(backup, stock);
        writeAll(joinPath(gameDir, L"edvr_native_receipt.json"),
                 "{\"version\": 2, \"kind\": \"edvr-native-openxr\", \"target\": " + jsonString(gameDir) +
                 ", \"state\": \"installed\", \"files\": [{\"key\": \"runtime\", \"target\": " +
                 jsonString(joinPath(openvr, L"openvr_api.dll")) + ", \"backup\": " + jsonString(backup) +
                 ", \"before_sha256\": \"" + beforeSha + "\", \"installed_sha256\": \"" + shaOfText(edvr) +
                 "\"}]}");
    };
    // The update over the tool's layout, applied: the game's original is copied to the name the GUI keeps it under.
    auto update = [&]() {
        const Survey s = survey();
        const Plan plan = planInstall(s, testOptions(), vr);
        check(!plan.blocked, "the update over the tool's layout is not blocked", unifiedProblems(plan));
        check(applyPlan(plan, provide).ok, "the update over the tool's layout applies");
    };

    lay(shaOfText(stock));
    {
        const Survey s = survey();
        check(s.toolOriginal.kind == DllKind::OpenVrRuntime && s.toolOriginal.sha256 == shaOfText(stock) &&
              s.openvrOrigInBackups.size() == 1,
              "the receipt, its backup's hash and the file's identity prove the original: it is adopted");
        const Plan plan = planInstall(s, testOptions(), vr);
        check(plan.nextState.openvrOrigSha == shaOfText(stock),
              "the update records the adopted original's hash, so the GUI can restore it later");
    }
    update();
    {   // Re-survey: the GUI finds the original where it keeps it, and flat conversion puts it back.
        const Survey s = survey();
        check(s.state.present && s.openvrOrig.kind == DllKind::OpenVrRuntime,
              "after the update the original is found at the GUI's own name");
        expectEq(readAll(joinPath(openvr, L"openvr_api_orig.dll")), stock, "and it holds the game's own bytes");
        const Plan conversion = planInstall(s, flatOptions, flat);
        check(!conversion.blocked, "flat conversion over the adopted original is not blocked", unifiedProblems(conversion));
        check(hasStep(conversion, Action::Rename, L"openvr_api_orig.dll", L"openvr_api.dll"),
              "and it renames the original back into place");
        check(applyPlan(conversion, provide).ok, "the flat conversion applies");
        expectEq(readAll(joinPath(openvr, L"openvr_api.dll")), stock, "the game's own openvr_api.dll is back after conversion");
    }

    lay(shaOfText(stock));   // again, for the uninstall path
    update();
    {
        const Survey s = survey();
        const Plan removal = planUninstall(s, testOptions(), vr);
        check(!removal.blocked, "uninstall over the adopted original is not blocked", unifiedProblems(removal));
        check(applyPlan(removal, provide).ok, "the uninstall applies");
        expectEq(readAll(joinPath(openvr, L"openvr_api.dll")), stock, "the game's own openvr_api.dll is back after uninstall");
    }

    // A receipt whose hash is not the backup's does not vouch for it: nothing is adopted, and conversion and uninstall stay blocked.
    lay(shaOfText("a runtime the receipt never recorded"));
    {
        const Survey s = survey();
        check(s.toolOriginal.kind != DllKind::OpenVrRuntime && s.openvrOrigInBackups.empty(),
              "a backup whose hash the receipt does not record is not adopted");
    }
    update();
    {
        const Survey s = survey();
        const Plan conversion = planInstall(s, flatOptions, flat);
        check(conversion.blocked && notesMention(conversion, "Cannot prove ED-UP's VR runtime and the game's original"),
              "and flat conversion is still blocked with today's message");
        check(planUninstall(s, testOptions(), vr).blocked, "and uninstall is still blocked");
    }

    // Two tool installs, as install_edup.py left them before it rotated receipts: the first receipt (plain name, written at the first
    // install) backs up the game's runtime, the second (a backup-named sibling, the current one) backs up the first EDVR runtime. The
    // stock runtime is in the older receipt's backup only.
    const std::wstring firstBackup = joinPath(openvr, L"openvr_api.dll.pre-first-20261012-101500.bak");
    const std::wstring secondBackup = joinPath(openvr, L"openvr_api.dll.pre-second-20261013-101500.bak");
    const std::string firstEdvr = syntheticPe({"VR_InitInternal", "edvrFirstVersion"});
    auto layTwo = [&](const std::string& olderBeforeSha) {
        removeTree(gameDir);
        makeTree(openvr);
        writeAll(joinPath(gameDir, L"EliteDangerous64.exe"), "not really the game");
        writeAll(joinPath(openvr, L"openvr_api.dll"), edvr);
        writeAll(firstBackup, stock);
        writeAll(secondBackup, firstEdvr);
        auto receipt = [&](const std::wstring& bak, const std::string& before, const std::string& installed) {
            return "{\"version\": 2, \"kind\": \"edvr-native-openxr\", \"target\": " + jsonString(gameDir) +
                   ", \"state\": \"installed\", \"files\": [{\"key\": \"runtime\", \"target\": " +
                   jsonString(joinPath(openvr, L"openvr_api.dll")) + ", \"backup\": " + jsonString(bak) +
                   ", \"before_sha256\": \"" + before + "\", \"installed_sha256\": \"" + installed + "\"}]}";
        };
        writeAll(joinPath(gameDir, L"edvr_native_receipt.json"), receipt(firstBackup, olderBeforeSha, shaOfText(firstEdvr)));
        receiptWrittenAt(joinPath(gameDir, L"edvr_native_receipt.json"), 2026, 10, 12, 10);
        writeAll(joinPath(gameDir, L"edvr_native_receipt.json.pre-second-20261013-101500.bak"),
                 receipt(secondBackup, shaOfText(firstEdvr), shaOfText(edvr)));
    };
    layTwo(shaOfText(stock));
    {
        const Survey s = survey();
        check(s.toolReceipts.size() == 1 && s.toolReceipts[0].path.find(L".pre-second-") != std::wstring::npos,
              "after two tool installs the newest receipt is still the one read as the current receipt");
        check(s.toolOriginal.kind == DllKind::OpenVrRuntime && s.toolOriginal.sha256 == shaOfText(stock) &&
              s.toolOriginal.path == firstBackup,
              "the original is recovered from the older receipt's backup, not the current one's");
        check(s.toolReceiptHistory.size() == 1, "and the older receipt is kept apart as history, not as ownership evidence");
    }
    {   // After the rename the plain receipt has the edup name. Written after the rotated legacy sibling, it is the current receipt.
        layTwo(shaOfText(stock));
        check(MoveFileExW(joinPath(gameDir, L"edvr_native_receipt.json").c_str(), joinPath(gameDir, L"edup_native_receipt.json").c_str(), 0) != 0,
              "the legacy plain receipt is renamed to the edup name for the fixture");
        receiptWrittenAt(joinPath(gameDir, L"edup_native_receipt.json"), 2026, 10, 14, 9);
        const Survey s = survey();
        check(s.toolReceipts.size() == 1 && s.toolReceipts[0].path == joinPath(gameDir, L"edup_native_receipt.json"),
              "an edup plain receipt written after its legacy sibling is the current receipt");
        check(s.toolReceiptHistory.size() == 1 && s.toolReceiptHistory[0].path.find(L"edvr_native_receipt.json.pre-second-") != std::wstring::npos,
              "the legacy sibling is kept as history");
        layTwo(shaOfText(stock));
    }
    update();
    {
        const Survey s = survey();
        check(s.state.present && s.openvrOrig.kind == DllKind::OpenVrRuntime && s.state.openvrOrigSha == shaOfText(stock),
              "after the update over two tool installs the state records the original's hash");
        const Plan conversion = planInstall(s, flatOptions, flat);
        check(!conversion.blocked, "switching to flat-only after the update is not blocked", unifiedProblems(conversion));
        check(applyPlan(conversion, provide).ok, "and the flat conversion applies");
        expectEq(readAll(joinPath(openvr, L"openvr_api.dll")), stock, "the game's own openvr_api.dll is back after conversion");
    }
    layTwo(shaOfText(stock));
    update();
    {
        const Survey s = survey();
        const Plan removal = planUninstall(s, testOptions(), vr);
        check(!removal.blocked, "uninstall after the update over two tool installs is not blocked", unifiedProblems(removal));
        check(applyPlan(removal, provide).ok, "and the uninstall applies");
        expectEq(readAll(joinPath(openvr, L"openvr_api.dll")), stock, "the game's own openvr_api.dll is back after uninstall");
    }
    // The older receipt gets no softer proofs: a backup whose hash it does not record, or one that is an EDVR runtime, adopts nothing.
    layTwo(shaOfText("a runtime the older receipt never recorded"));
    {
        const Survey s = survey();
        check(s.toolOriginal.kind != DllKind::OpenVrRuntime && s.openvrOrigInBackups.empty(),
              "an older receipt whose recorded hash is not its backup's adopts nothing");
    }
    layTwo(shaOfText(firstEdvr));
    writeAll(firstBackup, firstEdvr);
    {
        const Survey s = survey();
        check(s.toolOriginal.kind != DllKind::OpenVrRuntime && s.openvrOrigInBackups.empty(),
              "an older receipt whose backup is an EDVR runtime adopts nothing");
    }
}

static void testFlatSettingsPlanner() {
    printf("\nthe flat edition's settings file: planning\n");
    const std::wstring dir = L"C:\\Games\\ED\\Products\\elite-dangerous-odyssey-64";
    const PayloadInfo flatOld = flatPayloadFor(kFlatTemplate);
    const PayloadInfo flatNew = flatPayloadFor(kFlatTemplateNewer);
    // Every case here plans a payload with no VR runtime, which the default scope (both) refuses:
    // these ask for scope flat, and the VR cases below ask for their own scope.
    Options options = testOptions();
    options.scope = "flat";
    Options bothScope = testOptions();   // the VR payload's default scope, for the chain cases that need both files
    bothScope.scope = "both";

    {   // The legacy shared-INI install: a flat install from before edup-flat.ini
        // existed has only edup.ini. The flat runtime has been reading it, so its
        // settings carry over into a file of the flat edition's own -- and edup.ini
        // itself is not touched by anything the plan does.
        Survey s = installedFlatSurvey(dir, flatOld);
        s.iniPresent = true;
        s.iniText = kSharedIni;
        const Plan plan = planInstall(s, options, flatNew);
        check(!plan.blocked, "a flat update over a legacy shared edup.ini plans");
        expectEq(plan.settingsFile, "edup-flat.ini", "and says the file it works on is edup-flat.ini");
        check(hasStep(plan, Action::WriteText, nullptr, L"edup-flat.ini"),
              "it writes the flat edition's own edup-flat.ini");
        check(!touchesLive(plan, dir, L"edup.ini"),
              "and nothing in the plan reads, backs up, replaces or removes edup.ini");
        const std::string seeded = plannedText(plan, L"edup-flat.ini");
        expectEq(iniValue(seeded, "fix.temporal_aa"), "dlaa",
                 "the setting the flat runtime was reading carries over");
        expectEq(iniValue(seeded, "fix.render_sharpness"), "0",
                 "and the setting that arrived in this version is adopted beside it");
        check(!hasStep(plan, Action::Backup, L"edup-flat.ini", nullptr),
              "a file that is new has nothing to back up");
        check(notesMention(plan, "Creating edup-flat.ini from your edup.ini"),
              "the report says where the new file came from");
        check(plan.nextState.iniSha == sha256Bytes(seeded.data(), seeded.size()),
              "the record names the hash of the flat file it writes");
        check(!plan.nothingToDo, "and a run that has only the seeding to do is not 'nothing to do'");
    }

    {   // The same, asked for fresh defaults: the shared file is not read into the
        // new one, and is still not touched.
        Survey s = installedFlatSurvey(dir, flatOld);
        s.iniPresent = true;
        s.iniText = kSharedIni;
        Options fresh = options;
        fresh.keepSettings = false;
        const std::wstring saved = joinPath(dir, L"presets\\flat\\default.ini");
        const std::wstring activeName = activePresetNamePath(dir, "flat");
        const std::wstring activeApplied = activePresetAppliedPath(dir, "flat");
        makeTree(joinPath(dir, L"presets\\flat"));
        check(writeAll(saved, "[fix]\ntemporal_aa = dlaa\n") &&
                  writeAll(activeName, "FlatPreset") &&
                  writeAll(activeApplied, kFlatOwnIni),
              "save a Flat Default and active preset markers from before the reset");
        const Plan plan = planInstall(s, fresh, flatNew);
        const std::string written = plannedText(plan, L"edup-flat.ini");
        expectEq(iniValue(written, "fix.temporal_aa"), "off",
                 "--replace-settings gives the flat file the shipped defaults, not edup.ini's");
        check(!touchesLive(plan, dir, L"edup.ini"), "and still leaves edup.ini alone");
        check(notesMention(plan, "every setting at its default"), "and says so");
        auto deletes = [&](const std::wstring& path) {
            return std::any_of(plan.steps.begin(), plan.steps.end(), [&](const Step& step) {
                return step.action == Action::Delete && step.from == path;
            });
        };
        check(deletes(saved) && deletes(activeName) && deletes(activeApplied),
              "replacing settings also retires the superseded Flat Default and active preset markers");
        DeleteFileW(saved.c_str());
        DeleteFileW(activeName.c_str());
        DeleteFileW(activeApplied.c_str());
    }

    {   // Upgrading settings while a named preset is active refreshes active.ini when live still
        // matches the applied preset (no false F8 prompt), and leaves active.ini untouched when
        // live already carries an F8 edit (preserving the prompt).
        Survey s = installedFlatSurvey(dir, flatOld);
        s.iniPresent = true;
        s.iniText = kSharedIni;
        s.flatIniPresent = true;
        s.flatIniText = kFlatOwnIni;
        const std::wstring activeApplied = activePresetAppliedPath(dir, "flat");
        makeTree(joinPath(dir, L"presets\\flat"));
        check(writeAll(activeApplied, kFlatOwnIni), "write matching active.ini before upgrade");
        const Plan cleanPlan = planInstall(s, options, flatNew);
        const auto cleanWrite = std::find_if(cleanPlan.steps.begin(), cleanPlan.steps.end(), [&](const Step& step) {
            return step.action == Action::WriteText && step.to == activeApplied;
        });
        check(cleanWrite != cleanPlan.steps.end() &&
                  cleanWrite->text == plannedText(cleanPlan, L"edup-flat.ini"),
              "a clean upgrade keeps active.ini aligned with the migrated live file");

        check(writeAll(activeApplied, "[fix]\ntemporal_aa = dlss\n"), "write diverged active.ini (pre-upgrade F8 edit)");
        const Plan editedPlan = planInstall(s, options, flatNew);
        const bool touchesActive = std::any_of(editedPlan.steps.begin(), editedPlan.steps.end(), [&](const Step& step) {
            return step.action == Action::WriteText && step.to == activeApplied;
        });
        check(!touchesActive, "an upgrade after an F8 edit leaves active.ini diverged so Play still prompts");
        DeleteFileW(activeApplied.c_str());
    }

    {   // Two deliberately different files. The flat update merges the FLAT one
        // and the VR profile's tuning is not read into it, let alone written.
        Survey s = installedFlatSurvey(dir, flatOld);
        s.iniPresent = true;
        s.iniText = kSharedIni;
        s.flatIniPresent = true;
        s.flatIniText = kFlatOwnIni;
        const Plan plan = planInstall(s, options, flatNew);
        check(!plan.blocked, "a flat update over two different files plans");
        const std::string merged = plannedText(plan, L"edup-flat.ini");
        expectEq(iniValue(merged, "fix.temporal_aa"), "fsr", "the flat file's own setting is kept");
        expectEq(iniValue(merged, "fix.temporal_aa_model"), "l",
                 "a default the flat file had not changed moves with the new version");
        expectEq(iniValue(merged, "fix.render_sharpness"), "0", "and the new setting arrives");
        expectEq(iniValue(merged, "hotkey.menu", "<absent>"), "<absent>",
                 "nothing of the VR profile's tuning is merged into it");
        expectEq(iniValue(merged, "fix.black_void", "<absent>"), "<absent>",
                 "not a single one of its values");
        check(hasStep(plan, Action::Backup, L"edup-flat.ini", L"edup-flat.ini"),
              "the flat file is backed up before it is changed");
        check(!touchesLive(plan, dir, L"edup.ini"), "and edup.ini is not in the plan at all");
    }

    {   // A setting this version does not know is carried to the end of its section under a note
        // that names the file it came from. The flat edition's own file is edup-flat.ini, and a
        // note saying "your edup.ini" (the flight of 2026-09-30 read edup-flat.ini while every
        // message said edup.ini) points at a file the flat edition never reads. Seeded from the
        // shared file, naming edup.ini is right: that is where the lines were.
        Survey s = installedFlatSurvey(dir, flatOld);
        s.iniPresent = true;
        s.iniText = kSharedIni;
        s.flatIniPresent = true;
        s.flatIniText = std::string(kFlatOwnIni) + "stale_line = 1\r\n";
        const std::string merged = plannedText(planInstall(s, options, flatNew), L"edup-flat.ini");
        check(merged.find("stale_line = 1") != std::string::npos &&
                  merged.find("# carried over from your edup-flat.ini; not an ED-UP setting this version knows") !=
                      std::string::npos,
              "a flat update carries an unknown line under a note naming edup-flat.ini");
        check(merged.find("carried over from your edup.ini") == std::string::npos,
              "and never one naming edup.ini, which it did not come from");

        Survey seed = installedFlatSurvey(dir, flatOld);
        seed.iniPresent = true;
        seed.iniText = kSharedIni;
        const std::string seeded = plannedText(planInstall(seed, options, flatNew), L"edup-flat.ini");
        check(seeded.find("# carried over from your edup.ini; not an ED-UP setting this version knows") !=
                  std::string::npos,
              "a seed from the shared file names edup.ini for the lines it carries over");
    }

    {   // A file written by 0.21 (the carried-line note and the file's own header say EDVR) merges again without
        // a second note for the same line, and the note it carries from then on is the ED-UP wording.
        const std::string shippedIni = "# ED-UP settings.\r\n\r\n[fix]\r\nblack_void = 1\r\n";
        const std::string oldWording =
            "# EDVR settings.\r\n\r\n[fix]\r\nblack_void = 0\r\n"
            "# carried over from your edup.ini; not an EDVR setting this version knows\r\n"
            "stale_line = 7\r\n";
        const std::string merged = mergeIni(shippedIni, oldWording, &shippedIni, {}, nullptr);
        const std::string oldNote = "not an EDVR setting this version knows";
        const std::string newNote = "# carried over from your edup.ini; not an ED-UP setting this version knows";
        size_t notes = 0, lines = 0;
        for (size_t at = merged.find("carried over from your"); at != std::string::npos;
             at = merged.find("carried over from your", at + 1)) ++notes;
        for (size_t at = merged.find("stale_line = 7"); at != std::string::npos; at = merged.find("stale_line = 7", at + 1)) ++lines;
        check(notes == 1 && lines == 1 && merged.find(newNote) != std::string::npos &&
                  merged.find(oldNote) == std::string::npos,
              "a 0.21 file's carried line gets one note, in the ED-UP wording, and no second one",
              merged);
        const std::string again = mergeIni(shippedIni, merged, &shippedIni, {}, nullptr);
        check(again == merged, "and merging that result again changes nothing");
    }

    {   // Asked for fresh defaults with two files: the flat one is replaced, after
        // a backup of it, and only that one.
        Survey s = installedFlatSurvey(dir, flatOld);
        s.iniPresent = true;
        s.iniText = kSharedIni;
        s.flatIniPresent = true;
        s.flatIniText = kFlatOwnIni;
        Options fresh = options;
        fresh.keepSettings = false;
        const Plan plan = planInstall(s, fresh, flatNew);
        expectEq(iniValue(plannedText(plan, L"edup-flat.ini"), "fix.temporal_aa"), "off",
                 "the flat file is replaced by the shipped defaults");
        check(hasStep(plan, Action::Backup, L"edup-flat.ini", L"edup-flat.ini"),
              "after a copy of it goes to the backup folder");
        check(!touchesLive(plan, dir, L"edup.ini"), "and edup.ini is not touched");
    }

    {   // Nothing installed and no settings at all: the defaults go to the flat
        // file, and edup.ini is not created.
        Survey s = baseSurvey(dir);
        s.haveOpenvrDir = false;
        const Plan plan = planInstall(s, options, flatOld);
        check(hasStep(plan, Action::WriteText, nullptr, L"edup-flat.ini"),
              "a fresh flat install writes edup-flat.ini");
        check(!touchesLive(plan, dir, L"edup.ini"), "and does not create edup.ini");
        expectEq(iniValue(plannedText(plan, L"edup-flat.ini"), "fix.temporal_aa_model"), "k",
                 "with the shipped defaults in it");
    }

    {   // A flat file that already says what it should: left alone, and said once.
        Survey s = installedFlatSurvey(dir, flatOld);
        s.d3d11.sha256 = tsha(flatOld, "graphics");
        trecord(s.state, "graphics", tsha(flatOld, "graphics"));
        s.flatIniPresent = true;
        s.flatIniText = kFlatTemplate;
        s.iniPresent = true;
        s.iniText = kSharedIni;
        const Plan plan = planInstall(s, options, flatOld);
        check(plan.nothingToDo, "an up-to-date flat install has nothing to do");
        check(!hasStep(plan, Action::WriteText, nullptr, L"edup-flat.ini"),
              "it does not rewrite edup-flat.ini");
        check(notesMention(plan, "edup-flat.ini already says what it should"),
              "and names the file that needed nothing");
    }

    {   // A graphics mod in the d3d11.dll slot: the chain decision is ONE value, kept in the shared
        // edup.ini (both profiles read it from there; the flat runtime reads edup-flat.ini first
        // only for an override or `none`). The flat file gets none, and edup.ini is changed in
        // that one key alone, after a copy of it goes to the backup folder.
        Survey s = baseSurvey(dir);
        s.haveOpenvrDir = false;
        s.d3d11 = fakeDll(DllKind::D3d11Provider, joinPath(dir, L"d3d11.dll"), "edhm", L"3Dmigoto");
        s.iniPresent = true;
        s.iniText = kSharedIni;
        const Plan plan = planInstall(s, options, flatOld);
        check(hasStep(plan, Action::Rename, L"d3d11.dll", L"d3d11_edhm.dll"),
              "a flat install chains to the mod already in the slot");
        expectEq(iniValue(plannedText(plan, L"edup.ini"), "advanced.real_dll"),
                 "d3d11_edhm.dll", "and the chain target is kept once, in the shared edup.ini");
        expectEq(plannedText(plan, L"edup.ini"),
                 std::string(kSharedIni).substr(0, std::string(kSharedIni).rfind("real_dll =")) +
                     "real_dll = d3d11_edhm.dll\r\n",
                 "changing that one line of it and nothing else");
        check(hasStep(plan, Action::Backup, L"edup.ini", L"edup.ini"),
              "after a copy of edup.ini goes to the backup folder");
        expectEq(iniValue(plannedText(plan, L"edup-flat.ini"), "advanced.real_dll", "<absent>"), "",
                 "while edup-flat.ini holds no second copy");
    }

    {   // The same flat install with no edup.ini at all: the shared place is made, holding only the chain.
        Survey s = baseSurvey(dir);
        s.haveOpenvrDir = false;
        s.d3d11 = fakeDll(DllKind::D3d11Provider, joinPath(dir, L"d3d11.dll"), "edhm", L"3Dmigoto");
        const Plan plan = planInstall(s, options, flatOld);
        expectEq(iniValue(plannedText(plan, L"edup.ini"), "advanced.real_dll"), "d3d11_edhm.dll",
                 "a flat install with no edup.ini creates one for the chain");
        expectEq(iniValue(plannedText(plan, L"edup.ini"), "fix.temporal_aa", "<absent>"), "<absent>",
                 "holding nothing else");
        check(!hasStep(plan, Action::Backup, L"edup.ini", L"edup.ini"), "and a new file has nothing to back up");
        expectEq(iniValue(plannedText(plan, L"edup-flat.ini"), "advanced.real_dll", "<absent>"), "",
                 "while edup-flat.ini holds no second copy");
    }

    {   // THE USER'S CASE. A hand- or earlier-installer-made layout: advanced.real_dll only in
    // edup-flat.ini, edup.ini empty. The install moves it: edup.ini gets the value, edup-flat.ini
    // is emptied of it, both are backed up, and the plan says so.
        const PayloadInfo vr = testPayload(kNextIni);
        Survey s = baseSurvey(dir);
        s.iniPresent = true;
        s.iniText = kSharedIni;                                    // real_dll empty
        s.flatIniPresent = true;
        s.flatIniText = std::string(kFlatOwnIni).substr(0, std::string(kFlatOwnIni).rfind("real_dll =")) +
                        "real_dll = d3d11_edhm.dll\r\n";            // the value, here alone
        const Plan plan = planInstall(s, bothScope, vr);
        check(!plan.blocked, "an install over the split layout plans");
        expectEq(iniValue(plannedText(plan, L"edup.ini"), "advanced.real_dll"), "d3d11_edhm.dll",
                 "edup.ini receives the chain");
        expectEq(iniValue(plannedText(plan, L"edup-flat.ini"), "advanced.real_dll", "<absent>"), "",
                 "edup-flat.ini is emptied of it");
        expectEq(iniValue(plannedText(plan, L"edup-flat.ini"), "fix.temporal_aa"), "fsr",
                 "and keeps the rest of the person's flat settings");
        check(hasStep(plan, Action::Backup, L"edup.ini", L"edup.ini") &&
                  hasStep(plan, Action::Backup, L"edup-flat.ini", L"edup-flat.ini"),
              "both files are backed up first");
        check(notesMention(plan, kMoveNote),
              "the dry-run report says what moved, from where to where, and how to opt flat out");
        check(std::string(planSummary(plan)).find(std::string("  - ") + kMoveNote + "\r\n") != std::string::npos,
              "word for word, as the installer prints it");

        // Run again over the result: nothing left to move.
        Survey after = s;
        after.iniText = plannedText(plan, L"edup.ini");
        after.flatIniText = plannedText(plan, L"edup-flat.ini");
        const Plan second = planInstall(after, bothScope, vr);
        check(!notesMention(second, "Moving advanced.real_dll"), "a second run moves nothing");
        check(!touchesLive(second, dir, L"edup.ini") || plannedText(second, L"edup.ini") == after.iniText,
              "and does not change edup.ini");
    }

    {   // Values that are somebody's decision are not migrated or overwritten.
        const PayloadInfo vr = testPayload(kNextIni);
        auto withChain = [&](const char* sharedValue, const char* flatValue) {
            Survey s = baseSurvey(dir);
            s.iniPresent = true;
            s.iniText = std::string("[advanced]\r\nreal_dll = ") + sharedValue + "\r\n";
            s.flatIniPresent = true;
            s.flatIniText = std::string("[advanced]\r\nreal_dll = ") + flatValue + "\r\n";
            return planInstall(s, bothScope, vr);
        };
        Plan p = withChain("d3d11_reshade.dll", "d3d11_edhm.dll");
        check(!notesMention(p, "Moving advanced.real_dll"), "edup.ini already names a mod: a flat override is not moved");
        expectEq(iniValue(plannedText(p, L"edup-flat.ini"), "advanced.real_dll", "<kept>"), "d3d11_edhm.dll",
                 "and stays as the flat override");
        expectEq(iniValue(plannedText(p, L"edup.ini"), "advanced.real_dll", "<kept>"), "d3d11_reshade.dll",
                 "while edup.ini keeps its own");
        p = withChain("", "none");
        check(!notesMention(p, "Moving advanced.real_dll"), "`none` in edup-flat.ini is not moved");
        expectEq(iniValue(plannedText(p, L"edup-flat.ini"), "advanced.real_dll", "<kept>"), "none",
                 "and is kept");
        p = withChain("none", "d3d11_edhm.dll");
        check(!notesMention(p, "Moving advanced.real_dll"), "`none` in edup.ini is not overwritten from the flat file");
    }

    {   // A VR-only install does not manage edup-flat.ini: it copies the value to edup.ini and leaves the flat file as it is.
        const PayloadInfo vr = testPayload(kNextIni);
        Survey s = baseSurvey(dir);
        s.iniPresent = true;
        s.iniText = kSharedIni;
        s.flatIniPresent = true;
        s.flatIniText = "[advanced]\r\nreal_dll = d3d11_edhm.dll\r\n";
        Options vrOnly = options;
        vrOnly.scope = "vr";
        const Plan plan = planInstall(s, vrOnly, vr);
        expectEq(iniValue(plannedText(plan, L"edup.ini"), "advanced.real_dll"), "d3d11_edhm.dll",
                 "a VR install copies the flat file's chain to edup.ini");
        check(!touchesLive(plan, dir, L"edup-flat.ini"), "and leaves edup-flat.ini, outside its scope, alone");
    }

    {   // Flat-only over a flat file that holds it, with edup.ini present but empty: edup.ini gets the value in that line alone.
        Survey s = installedFlatSurvey(dir, flatOld);
        s.d3d11.sha256 = tsha(flatOld, "graphics");
        trecord(s.state, "graphics", tsha(flatOld, "graphics"));
        s.flatIniPresent = true;
        s.flatIniText = "[advanced]\r\nreal_dll = d3d11_edhm.dll\r\n";
        s.iniPresent = true;
        s.iniText = kSharedIni;
        const Plan plan = planInstall(s, options, flatOld);
        expectEq(iniValue(plannedText(plan, L"edup.ini"), "advanced.real_dll"), "d3d11_edhm.dll",
                 "a flat-only install moves it into the shared edup.ini too");
        expectEq(iniValue(plannedText(plan, L"edup.ini"), "fix.black_void"), "0",
                 "leaving the rest of edup.ini as it was");
        expectEq(iniValue(plannedText(plan, L"edup-flat.ini"), "advanced.real_dll", "<absent>"), "",
                 "and emptying edup-flat.ini of it");
    }

    {   // A flat file made new from the shared one (the seed) carries no second copy of the chain.
        Survey s = baseSurvey(dir);
        s.haveOpenvrDir = false;
        s.iniPresent = true;
        s.iniText = "[advanced]\r\nreal_dll = d3d11_edhm.dll\r\n";
        const Plan plan = planInstall(s, options, flatOld);
        expectEq(iniValue(plannedText(plan, L"edup-flat.ini"), "advanced.real_dll", "<absent>"), "",
                 "a seeded edup-flat.ini keeps no copy of the shared chain value");
        check(!touchesLive(plan, dir, L"edup.ini"), "and edup.ini is not touched");
    }

    {   // The mirror image: the VR edition works on edup.ini and leaves the flat
        // profile's file exactly as it is.
        const PayloadInfo vr = testPayload(kNextIni);
        Survey s = baseSurvey(dir);
        s.iniPresent = true;
        s.iniText = kSharedIni;
        s.flatIniPresent = true;
        s.flatIniText = kFlatOwnIni;
        Options vrOnly = options;
        vrOnly.scope = "vr";
        const Plan plan = planInstall(s, vrOnly, vr);
        check(!plan.blocked, "a VR install beside a flat profile's file plans");
        expectEq(plan.settingsFile, "edup.ini", "and says its file is edup.ini");
        check(hasStep(plan, Action::WriteText, nullptr, L"edup.ini"), "it writes edup.ini");
        check(!touchesLive(plan, dir, L"edup-flat.ini"),
              "and the flat profile's edup-flat.ini is not in the plan at all");
    }

    {   // A base is the defaults of the file the record's edition wrote. Merging
        // into the OTHER edition's own file it is no base at all: here the record
        // says flat while the VR file has black_void = 0, which the flat defaults
        // in the base happen to say too. Read as a base, that would call the
        // person's choice untouched and hand back the VR default of 1.
        const PayloadInfo vr = testPayload("[fix]\r\nblack_void = 1\r\n");
        Survey s = baseSurvey(dir);
        s.state.present = true;
        s.state.profile = "flat";
        s.baseIniText = "[fix]\r\nblack_void = 0\r\n";
        s.iniPresent = true;
        s.iniText = "[fix]\r\nblack_void = 0\r\n";
        Options convert = options;
        convert.scope = "vr";
        const Plan plan = planInstall(s, convert, vr);
        check(!plan.blocked, "a flat to VR conversion plans");
        // Kept means the plan either leaves the file alone or writes it with the
        // person's value; what it must not do is write the VR default over it.
        const std::string written = plannedText(plan, L"edup.ini");
        expectEq(iniValue(written.empty() ? s.iniText : written, "fix.black_void"), "0",
                 "the VR file's value is kept, not read against the flat edition's defaults");
        check(plan.merge.twoWay, "the merge says it had no base to go on");
    }

    {   // ...but the shared file a flat install seeds from IS described by the base
        // whichever edition the record names: it is the one file every edition
        // before this wrote. Here the record says VR, the base holds the VR
        // defaults, and the person's one real choice (black_void) is the only
        // thing that carries over from it.
        const PayloadInfo flat = flatPayloadFor("[fix]\r\nblack_void = 5\r\ntemporal_aa = off\r\n");
        Survey s = baseSurvey(dir);
        s.state.present = true;
        s.state.profile = "vr";
        s.baseIniText = "[fix]\r\nblack_void = 1\r\ntemporal_aa = dlaa\r\n";
        s.iniPresent = true;
        s.iniText = "[fix]\r\nblack_void = 0\r\ntemporal_aa = dlaa\r\n";   // black_void is theirs; temporal_aa the VR default
        Options convert = options;
        convert.scope = "flat";
        trecord(s.state, "runtime", "installed-vr");
        s.state.openvrOrigSha = "game-vr";
        s.openvrCurrent = fakeDll(DllKind::Edvr, joinPath(s.game.openvrDir, L"openvr_api.dll"), "installed-vr");
        s.openvrOrig = fakeDll(DllKind::OpenVrRuntime, joinPath(s.game.openvrDir, L"openvr_api_orig.dll"), "game-vr");
        const Plan plan = planInstall(s, convert, flat);
        check(!plan.blocked, "a VR to flat conversion over a shared edup.ini plans",
              plan.problems.empty() ? std::string() : plan.problems.front());
        const std::string seeded = plannedText(plan, L"edup-flat.ini");
        expectEq(iniValue(seeded, "fix.black_void"), "0", "what the person chose in edup.ini carries into edup-flat.ini");
        expectEq(iniValue(seeded, "fix.temporal_aa"), "off",
                 "and what they never chose is the flat edition's default, not the VR one");
        check(!touchesLive(plan, dir, L"edup.ini"), "with edup.ini itself untouched");
    }

    // ---- uninstall: each edition removes its own file and no other ----
    auto installedFlat = [&](bool sharedToo, bool flatToo) {
        Survey s = baseSurvey(dir);
        s.haveOpenvrDir = false;
        s.d3d11 = fakeDll(DllKind::Edvr, joinPath(dir, L"d3d11.dll"), tsha(flatOld, "graphics"));
        s.descriptorPresent = true;
        s.descriptorSha = descriptorShaFor("flat");
        s.state.present = true;
        s.state.profile = "flat";
        s.state.descriptorSha = descriptorShaFor("flat");
        s.iniPresent = sharedToo;
        s.iniText = sharedToo ? kSharedIni : "";
        s.flatIniPresent = flatToo;
        s.flatIniText = flatToo ? kFlatOwnIni : "";
        return s;
    };
    Options withSettings = options;
    withSettings.removeSettings = true;

    {
        const Survey s = installedFlat(true, true);
        const Plan kept = planUninstall(s, options);
        check(!hasStep(kept, Action::Delete, L"edup-flat.ini", nullptr) &&
                  !hasStep(kept, Action::Delete, L"edup.ini", nullptr),
              "a flat uninstall removes neither settings file by default");
        check(notesMention(kept, "Leaving edup-flat.ini in place"), "and names the flat one it left");

        const Plan removed = planUninstall(s, withSettings);
        check(hasStep(removed, Action::Delete, L"edup-flat.ini", nullptr),
              "asked to remove settings, a flat uninstall removes edup-flat.ini");
        check(hasStep(removed, Action::Backup, L"edup-flat.ini", L"edup-flat.ini"),
              "after a copy of it goes to the backup folder");
        check(!touchesLive(removed, dir, L"edup.ini"),
              "and never touches the VR profile's edup.ini");
    }

    {   // A flat install that never got a file of its own was reading the shared
        // edup.ini, which the VR profile uses too: not the flat edition's to remove.
        const Survey s = installedFlat(true, false);
        const Plan plan = planUninstall(s, withSettings);
        check(!hasStep(plan, Action::Delete, L"edup.ini", nullptr),
              "a legacy flat install's shared edup.ini is not removed with it");
        check(notesMention(plan, "edup.ini was left in place"), "and the report says why");
        check(hasStep(plan, Action::Delete, L"d3d11.dll", nullptr), "the rest of the uninstall still happens");
    }

    {   // The VR edition's uninstall removes edup.ini and leaves the flat file.
        Survey s = baseSurvey(dir);
        s.d3d11 = fakeDll(DllKind::Edvr, joinPath(dir, L"d3d11.dll"), "vr-graphics");
        s.openvrCurrent = fakeDll(DllKind::Edvr, joinPath(s.game.openvrDir, L"openvr_api.dll"), "vr-runtime");
        s.openvrOrig = fakeDll(DllKind::OpenVrRuntime, joinPath(s.game.openvrDir, L"openvr_api_orig.dll"), "game-vr");
        s.state.present = true;
        s.state.scope = "vr";
        s.iniPresent = true;
        s.iniText = kSharedIni;
        s.flatIniPresent = true;
        s.flatIniText = kFlatOwnIni;
        const Plan plan = planUninstall(s, withSettings);
        check(hasStep(plan, Action::Delete, L"edup.ini", nullptr),
              "a VR uninstall asked to remove settings removes edup.ini");
        check(!touchesLive(plan, dir, L"edup-flat.ini"),
              "and never touches the flat profile's edup-flat.ini");
    }

    {   // Without a record of the chain, a flat uninstall finds the mod it moved
        // aside by reading the file the flat runtime reads.
        Survey s = installedFlat(true, true);
        s.iniText = kSharedIni;   // real_dll is empty here
        s.flatIniText = "[advanced]\r\nreal_dll = d3d11_edhm.dll\r\n";
        s.otherD3d11.push_back(fakeDll(DllKind::D3d11Provider, joinPath(dir, L"d3d11_edhm.dll"),
                                       "edhm-sha", L"3Dmigoto"));
        const Plan plan = planUninstall(s, options);
        check(hasStep(plan, Action::Rename, L"d3d11_edhm.dll", L"d3d11.dll"),
              "the mod the flat file names is put back under its own name");
        Survey vr = baseSurvey(dir);
        vr.d3d11 = fakeDll(DllKind::Edvr, joinPath(dir, L"d3d11.dll"), "vr-graphics");
        vr.iniPresent = true;
        vr.iniText = "[advanced]\r\nreal_dll = d3d11_edhm.dll\r\n";
        vr.flatIniPresent = true;
        vr.flatIniText = kFlatOwnIni;   // real_dll empty in the flat file
        vr.otherD3d11.push_back(s.otherD3d11.front());
        check(hasStep(planUninstall(vr, options), Action::Rename, L"d3d11_edhm.dll", L"d3d11.dll"),
              "a VR uninstall reads edup.ini for it, whatever the flat file says");

        // The chain lives in edup.ini now: a flat uninstall finds it there when the flat file holds none, and honours `none`.
        Survey shared = installedFlat(true, true);
        shared.iniText = "[advanced]\r\nreal_dll = d3d11_edhm.dll\r\n";
        shared.flatIniText = kFlatOwnIni;
        shared.otherD3d11.push_back(s.otherD3d11.front());
        check(hasStep(planUninstall(shared, options), Action::Rename, L"d3d11_edhm.dll", L"d3d11.dll"),
              "a flat uninstall puts back the mod edup.ini names, the flat file holding none");
        shared.flatIniText = "[advanced]\r\nreal_dll = none\r\n";
        check(hasStep(planUninstall(shared, options), Action::Rename, L"d3d11_edhm.dll", L"d3d11.dll"),
              "and still puts it back when the flat file says none: that only switched the chain off for flat");
    }
}

// ---------------------------------------------------------------------------
// apply, for real, in a scratch folder
// ---------------------------------------------------------------------------

static PayloadProvider provider(bool failOpenvr) {
    return [failOpenvr](const std::string& item, const void** data, size_t* size) {
        static const char kD3d11[] = "TEST-D3D11-PAYLOAD";
        static const char kOpenvr[] = "TEST-OPENVR-PAYLOAD";
        static const char kLoader[] = "TEST-OPENXR-LOADER";
        static const char kLicense[] = "Khronos OpenXR Loader license";
        static const char kProfile[] = "[install]\r\nschema = 2\r\nscope = both\r\n";
        if (item == "graphics") {
            *data = kD3d11;
            *size = sizeof(kD3d11) - 1;
            return true;
        }
        if (item == "runtime" && !failOpenvr) {
            *data = kOpenvr;
            *size = sizeof(kOpenvr) - 1;
            return true;
        }
        if (item == "openxr_loader") { *data=kLoader; *size=sizeof(kLoader)-1; return true; }
        if (item == "openxr_license") { *data=kLicense; *size=sizeof(kLicense)-1; return true; }
        if (item == "profile") { *data=kProfile; *size=sizeof(kProfile)-1; return true; }
        return false;
    };
}

// The hashes here are the REAL ones, taken off the files just written.
//
// applyPlan checks, before it touches anything, that the files are still the
// ones the plan was made for -- so a survey carrying invented hashes describes
// a folder that does not exist, and the run is refused. Which is the check
// doing its job; this is how a test says "and the folder really is like that".
static Survey scratchSurvey(const std::wstring& gameDir) {
    Survey s = baseSurvey(gameDir);
    s.d3d11 = fakeDll(DllKind::Absent, joinPath(gameDir, L"d3d11.dll"), "");
    const std::wstring runtime = joinPath(s.game.openvrDir, L"openvr_api.dll");
    s.openvrCurrent = fakeDll(DllKind::OpenVrRuntime, runtime, sha256File(runtime));
    return s;
}

static void layOutScratchGame(const std::wstring& gameDir) {
    removeTree(gameDir);
    makeTree(joinPath(gameDir, L"Openvr\\win64"));
    writeAll(joinPath(gameDir, L"EliteDangerous64.exe"), "not really the game");
    writeAll(joinPath(gameDir, L"Openvr\\win64\\openvr_api.dll"), "THE-GAMES-OWN-RUNTIME");
}

// Whether the run got as far as writing a file: a step that completed is the run's
// own account of it, and `overwrote` is what that account must agree with.
static bool wroteAFile(const ApplyResult& result) {
    for (const std::string& line : result.done)
        if (line.rfind("wrote ", 0) == 0) return true;
    return false;
}

// The rig's stand-ins for the renames are defined with the writer's cases, further
// down (see "stand-ins for the renames"); the case here that needs them is earlier.
static unsigned long placeFile(const wchar_t* from, const wchar_t* to);
static void realRenames();

static void testApply(const std::wstring& scratch) {
    printf("\napplying a plan\n");
    const std::wstring gameDir = joinPath(scratch, L"game");
    const PayloadInfo payload = testPayload(kNextIni);
    const Options options = testOptions();

    {   // The whole thing, on real files.
        layOutScratchGame(gameDir);
        const Survey s = scratchSurvey(gameDir);
        const Plan plan = planInstall(s, options, payload);
        const ApplyResult result = applyPlan(plan, provider(false));
        check(result.ok, "the plan applies", result.error);

        expectEq(readAll(joinPath(gameDir, L"d3d11.dll")), "TEST-D3D11-PAYLOAD",
                 "d3d11.dll is ours afterwards");
        expectEq(readAll(joinPath(gameDir, L"Openvr\\win64\\openvr_api_orig.dll")),
                 "THE-GAMES-OWN-RUNTIME", "the game's runtime survived under its new name");
        expectEq(readAll(joinPath(gameDir, L"Openvr\\win64\\openvr_api.dll")),
                 "TEST-OPENVR-PAYLOAD", "and ours is in its place");
        check(fileExists(joinPath(gameDir, L"edup.ini")), "edup.ini is written");
        check(fileExists(joinPath(gameDir, L"edup_install\\state.ini")), "the record is written");
        check(fileExists(joinPath(gameDir, L"edup_install\\edup.ini.base")),
              "and this version's default ini is kept for the next merge");
        check(fileExists(joinPath(gameDir,
                                  L"edup_backup\\20260827-120000\\openvr_api.dll")),
              "the game's runtime is also in the backup folder");

        // Read the folder back the way a second run would.
        const InstallState state = readState(gameDir);
        check(state.present, "the record parses back");
        expectEq(state.edvrVersion, payload.version, "and names the version installed");
    }

    {   // advanced.real_dll in edup-flat.ini alone, on real files: planning (what --dry-run does) writes
        // nothing at all; applying moves the value to edup.ini, backs up both, and changes nothing else.
        layOutScratchGame(gameDir);
        const std::string sharedBefore = "[fix]\r\nblack_void = 0\r\n\r\n[advanced]\r\nreal_dll =\r\nexposure_shader =\r\n";
        const std::string flatBefore = "[fix]\r\ntemporal_aa = fsr\r\n\r\n[advanced]\r\nreal_dll = d3d11_edhm.dll\r\n";
        writeAll(joinPath(gameDir, L"edup.ini"), sharedBefore);
        writeAll(joinPath(gameDir, L"edup-flat.ini"), flatBefore);
        Survey s = scratchSurvey(gameDir);
        s.iniPresent = true;
        s.iniText = sharedBefore;
        s.flatIniPresent = true;
        s.flatIniText = flatBefore;
        const Plan plan = planInstall(s, options, payload);
        check(notesMention(plan, kMoveNote), "the plan names the move");
        expectEq(readAll(joinPath(gameDir, L"edup.ini")), sharedBefore, "planning leaves edup.ini as it was");
        expectEq(readAll(joinPath(gameDir, L"edup-flat.ini")), flatBefore, "and edup-flat.ini");
        check(!fileExists(joinPath(gameDir, L"d3d11.dll")) && !fileExists(joinPath(gameDir, L"edup_backup")) &&
                  !fileExists(joinPath(gameDir, L"edup_install")),
              "and writes no file, backup or folder anywhere (a --dry-run stops here)");
        const ApplyResult result = applyPlan(plan, provider(false));
        check(result.ok, "the plan applies", result.error);
        const std::string sharedAfter = readAll(joinPath(gameDir, L"edup.ini"));
        const std::string flatAfter = readAll(joinPath(gameDir, L"edup-flat.ini"));
        expectEq(iniValue(sharedAfter, "advanced.real_dll"), "d3d11_edhm.dll", "edup.ini now holds the chain");
        expectEq(iniValue(sharedAfter, "fix.black_void"), "0", "beside the person's own settings");
        expectEq(iniValue(flatAfter, "advanced.real_dll", "<absent>"), "", "edup-flat.ini holds none");
        expectEq(iniValue(flatAfter, "fix.temporal_aa"), "fsr", "and keeps the person's own settings");
        expectEq(readAll(joinPath(gameDir, L"edup_backup\\20260827-120000\\edup.ini")), sharedBefore,
                 "edup.ini is in the backup folder as it was");
        expectEq(readAll(joinPath(gameDir, L"edup_backup\\20260827-120000\\edup-flat.ini")), flatBefore,
                 "and so is edup-flat.ini");
    }

    {   // The failure that matters: the rename has happened, then the write
        // fails. The folder must not be left without an openvr_api.dll.
        layOutScratchGame(gameDir);
        const Survey s = scratchSurvey(gameDir);
        const Plan plan = planInstall(s, options, payload);
        const ApplyResult result = applyPlan(plan, provider(true));
        check(!result.ok, "a failing payload fails the run");
        check(result.rolledBack, "and the run is rolled back");
        expectEq(readAll(joinPath(gameDir, L"Openvr\\win64\\openvr_api.dll")),
                 "THE-GAMES-OWN-RUNTIME",
                 "the game's own openvr_api.dll is back under its own name");
        check(!fileExists(joinPath(gameDir, L"Openvr\\win64\\openvr_api_orig.dll")),
              "with no half-renamed leftover");
        check(!fileExists(joinPath(gameDir, L"d3d11.dll")),
              "and the file this run had already written is gone again");
    }


    {   // The folder changing between the plan and the yes. Another installer
        // window, a game update, a second copy of this one -- executing the
        // stale plan is how the game's original gets renamed onto itself.
        layOutScratchGame(gameDir);
        const Survey s = scratchSurvey(gameDir);
        const Plan plan = planInstall(s, options, payload);

        // Somebody else replaces the runtime after the plan was made.
        writeAll(joinPath(gameDir, L"Openvr\\win64\\openvr_api.dll"), "SOMEBODY-ELSES-FILE");

        const ApplyResult stale = applyPlan(plan, provider(false));
        check(!stale.ok, "a plan made for a folder that has since changed is refused");
        check(stale.done.empty(), "and nothing at all was done");
        expectEq(readAll(joinPath(gameDir, L"Openvr\\win64\\openvr_api.dll")),
                 "SOMEBODY-ELSES-FILE", "the file that changed is left exactly as it was");
        check(!fileExists(joinPath(gameDir, L"d3d11.dll")),
              "and no half-install was left behind");
    }

    {   // A failure after a file has been replaced. The backups are the only
        // way back, so the rollback must not take them with it -- and the
        // result must not claim the folder is as it was.
        layOutScratchGame(gameDir);
        Survey s = scratchSurvey(gameDir);
        check(applyPlan(planInstall(s, options, payload), provider(false)).ok, "installed once");

        // A file where the record directory has to go: every step succeeds
        // until the record is written.
        removeTree(joinPath(gameDir, L"edup_install"));
        writeAll(joinPath(gameDir, L"edup_install"), "not a directory");

        PayloadInfo newer = payload;
        tset(newer, "graphics", "dddd-newer");
        Survey again = scratchSurvey(gameDir);
        const std::wstring ours = joinPath(gameDir, L"d3d11.dll");
        again.d3d11 = fakeDll(DllKind::Edvr, ours, sha256File(ours));
        const std::wstring vr = joinPath(gameDir, L"Openvr\\win64\\openvr_api.dll");
        const std::wstring orig = joinPath(gameDir, L"Openvr\\win64\\openvr_api_orig.dll");
        again.openvrCurrent = fakeDll(DllKind::Edvr, vr, sha256File(vr));
        again.openvrOrig = fakeDll(DllKind::OpenVrRuntime, orig, sha256File(orig));
        again.iniPresent = true;
        again.iniText = readAll(joinPath(gameDir, L"edup.ini"));

        Options second = options;
        second.backupStamp = L"20260827-121500";
        second.repair = true;   // force the writes even though little changed

        // This case is about what the result says once a file HAS been replaced,
        // so it needs the run to get that far and to fail at the record and not
        // before. The replaces are therefore stood in for by renames that a
        // scanner cannot refuse (placeFile waits one out): with the real ones, a
        // real-time scanner that had d3d11.dll open at the instant of the first
        // replace made the classic rename fail with "access denied", the run
        // stopped there with nothing replaced -- `overwrote` false, correctly --
        // and this check failed 2 runs in 80. That the engine waits such a refusal
        // out is testApplyPatience's, scripted and on the real files; this case
        // must not depend on it.
        replaceHooksForTest(placeFile, placeFile);
        const ApplyResult result = applyPlan(planInstall(again, second, newer), provider(false));
        realRenames();
        check(!result.ok, "a run that cannot finish fails");
        check(fileExists(joinPath(gameDir, L"edup_backup\\20260827-121500\\d3d11.dll")),
              "the backups it took are still there afterwards");
        check(wroteAFile(result), "having replaced files before it did", result.error);
        check(result.overwrote, "and it admits a file had already been replaced");
    }

    {   // Install, then uninstall, and the folder should be as it started.
        layOutScratchGame(gameDir);
        Survey s = scratchSurvey(gameDir);
        check(applyPlan(planInstall(s, options, payload), provider(false)).ok, "installed");

        const std::wstring ourD3d11 = joinPath(gameDir, L"d3d11.dll");
        const std::wstring ourVr = joinPath(s.game.openvrDir, L"openvr_api.dll");
        const std::wstring theirVr = joinPath(s.game.openvrDir, L"openvr_api_orig.dll");
        s.d3d11 = fakeDll(DllKind::Edvr, ourD3d11, sha256File(ourD3d11));
        s.openvrCurrent = fakeDll(DllKind::Edvr, ourVr, sha256File(ourVr));
        s.openvrOrig = fakeDll(DllKind::OpenVrRuntime, theirVr, sha256File(theirVr));
        s.iniPresent = true;
        s.iniText = readAll(joinPath(gameDir, L"edup.ini"));
        s.state = readState(gameDir);

        Options removeAll = options;
        removeAll.removeSettings = true;
        removeAll.backupStamp = L"20260827-120100";
        const ApplyResult result = applyPlan(planUninstall(s, removeAll), provider(false));
        check(result.ok, "uninstalled", result.error);
        check(!fileExists(joinPath(gameDir, L"d3d11.dll")), "d3d11.dll is gone");
        check(!fileExists(joinPath(gameDir, L"edup.ini")), "edup.ini is gone");
        expectEq(readAll(joinPath(gameDir, L"Openvr\\win64\\openvr_api.dll")),
                 "THE-GAMES-OWN-RUNTIME", "and the game's runtime is back under its own name");
        check(!fileExists(joinPath(gameDir, L"Openvr\\win64\\openvr_api_orig.dll")),
              "with nothing renamed left behind");
    }

    {   // A second install must keep what the user changed in between.
        layOutScratchGame(gameDir);
        Survey s = scratchSurvey(gameDir);
        check(applyPlan(planInstall(s, options, payload), provider(false)).ok, "installed once");

        std::string tuned = readAll(joinPath(gameDir, L"edup.ini"));
        const size_t at = tuned.find("black_void = 0");
        check(at != std::string::npos, "the installed ini has the setting to tune");
        if (at != std::string::npos) tuned.replace(at, strlen("black_void = 0"), "black_void = 1");
        writeAll(joinPath(gameDir, L"edup.ini"), tuned);

        // A new version arrives with a different d3d11.dll and a new default.
        PayloadInfo newer = payload;
        newer.version = "v9.9.10-test";
        tset(newer, "graphics", "cccc-newer-d3d11");
        std::string newerIni = kNextIni;
        newerIni += "\r\n[fix]\r\nbrand_new = 7\r\n";
        tsetText(newer, "settings_vr", newerIni);

        Survey again = surveyTarget(s.game);
        again.eliteKind=EliteExeKind::OdysseyQualified;
        again.d3d11.kind=DllKind::Edvr;
        again.openvrCurrent.kind=DllKind::Edvr;
        again.openvrOrig.kind=DllKind::OpenVrRuntime;
        again.openxrLoader.kind=DllKind::Foreign;
        // The build machine may well have Elite running -- it did the day this
        // was written. It cannot be running from this scratch folder, so the
        // survey reads it as somebody else's and plans anyway; all three flags
        // are cleared regardless (the third is a process list Windows would not
        // give), because this case is about the ini merge over a folder a
        // previous run really wrote and nothing else.
        again.gameRunningHere = false;
        again.gameRunningElsewhere = false;
        again.gameRunStateUnknown = false;
        Options second = options;
        second.backupStamp = L"20260827-120200";
        const Plan plan = planInstall(again, second, newer);
        // surveyTarget reads the real folder, where our payload is not a real
        // PE -- so the planner sees "not ours" and would chain. What is being
        // checked here is the ini, which is read from the same real folder.
        const std::string merged = plannedIni(plan);
        expectEq(iniValue(merged, "fix.black_void"), "1", "the tuned value survives the update");
        expectEq(iniValue(merged, "fix.brand_new"), "7", "and the new setting arrives");
    }
}

// ---------------------------------------------------------------------------
// the mirror kept outside the game folder
// ---------------------------------------------------------------------------

// The leaf of a matching subfolder under `dir`, or empty. Used only to find
// the restore-<stamp> folder restoreFromMirror creates, whose exact name is
// the clock at the moment the test runs.
static std::wstring firstSubdirLike(const std::wstring& dir, const std::wstring& pattern) {
    WIN32_FIND_DATAW fd{};
    HANDLE h = FindFirstFileW(joinPath(dir, pattern).c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE) return std::wstring();
    std::wstring name;
    do {
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
            name = fd.cFileName;
            break;
        }
    } while (FindNextFileW(h, &fd));
    FindClose(h);
    return name;
}

#include "epic_detection_cases.h"
#include "product_detection_cases.h"

static void testMirror(const std::wstring& scratch) {
    printf("\nthe mirror kept outside the game folder\n");

    // A real install, laid out and applied exactly like testApply does --
    // the mirror is worth testing against real files, not hand-placed ones.
    const std::wstring gameDir = joinPath(scratch, L"mirrorgame");
    layOutScratchGame(gameDir);
    const PayloadInfo payload = testPayload(kNextIni);
    const Options options = testOptions();
    const Survey s = scratchSurvey(gameDir);
    Options vrOnly = options;   // a VR-only folder: the mirror's settings-window case is about edup.ini alone
    vrOnly.scope = "vr";
    const Plan plan = planInstall(s, vrOnly, payload);
    const ApplyResult applied = applyPlan(plan, provider(false));
    check(applied.ok, "the scratch install this test mirrors applies", applied.error);

    const std::wstring mirrorDir = joinPath(scratch, L"mirrorroot\\mirrorgame-test");
    removeTree(joinPath(scratch, L"mirrorroot"));

    {
        const MirrorResult m = updateMirror(gameDir, plan.backupDir, mirrorDir);
        check(m.ok, "updateMirror succeeds against a real install");
        check(fileExists(joinPath(mirrorDir, L"edup.ini")), "edup.ini is mirrored");
        check(fileExists(joinPath(mirrorDir, L"edup.ini.base")), "edup.ini.base is mirrored");
        check(!fileExists(joinPath(mirrorDir, L"edup-flat.ini.base")),
              "a VR install writes no flat base, so none is mirrored");
        check(fileExists(joinPath(mirrorDir, L"state.ini")), "state.ini is mirrored");
        check(fileExists(joinPath(mirrorDir, L"backup\\openvr_api.dll")),
              "the backed-up openvr_api.dll is mirrored -- the game had no d3d11.dll of its own "
              "to back up, so only this half of the pair exists here, same as in edup_backup\\");
        expectEq(readAll(joinPath(mirrorDir, L"edup.ini")), readAll(joinPath(gameDir, L"edup.ini")),
                 "the mirrored edup.ini matches the live one");
    }

    {
        const MirrorInfo info = readMirror(mirrorDir);
        check(info.hasIni, "readMirror sees the ini");
        check(info.hasBaseIni, "and the base ini");
        check(info.hasState, "and the state");
        check(info.hasBackupPair, "and the backup pair");
        check(!info.savedUtc.empty(), "and a saved-at time for it");
    }

    {   // A settings-window save only ever touches edup.ini -- re-copying the
        // record and the DLLs on every toggle would be pointless disk I/O for
        // files that provably did not change.
        writeAll(joinPath(gameDir, L"edup.ini"), "[fix]\r\nshare_exposure = 0\r\n");
        const MirrorResult m = updateMirrorIni(gameDir, mirrorDir);
        check(m.ok, "updateMirrorIni succeeds");
        check(m.saved.size() == 1 && m.saved[0] == "edup.ini",
              "and reports only the ini as saved");
        expectEq(readAll(joinPath(mirrorDir, L"edup.ini")), "[fix]\r\nshare_exposure = 0\r\n",
                 "the mirrored ini picks up the settings-only change");
        check(fileExists(joinPath(mirrorDir, L"backup\\openvr_api.dll")),
              "the backup pair mirrored earlier is untouched");
    }

    {   // The disaster this exists for: the game folder is wiped -- by a game
        // update, same as 2026-09-02 -- and the mirror outside it is all that
        // is left.
        const std::wstring wiped = joinPath(scratch, L"mirrorgame-wiped");
        removeTree(wiped);
        makeTree(wiped);
        const MirrorInfo info = readMirror(mirrorDir);
        std::vector<std::string> notes;
        check(restoreFromMirror(wiped, info, "vr", &notes), "restoreFromMirror succeeds");
        check(fileExists(joinPath(wiped, L"edup.ini")), "edup.ini comes back");
        check(fileExists(joinPath(wiped, L"edup_install\\edup.ini.base")),
              "so does edup.ini.base");
        check(fileExists(joinPath(wiped, L"edup_install\\state.ini")), "so does state.ini");
        check(!notes.empty(), "and it says what it did");

        const std::wstring backupRoot = joinPath(wiped, L"edup_backup");
        const std::wstring stamp = firstSubdirLike(backupRoot, L"restored-*");
        check(!stamp.empty(), "the backup pair lands in its own restored-<stamp> folder");
        check(fileExists(joinPath(joinPath(backupRoot, stamp), L"openvr_api.dll")),
              "which is exactly where the installer's own recovery scan for a genuine original "
              "openvr_api.dll already looks");
    }

    {   // Nothing to restore is not an error; it is the ordinary case of a
        // folder that was never mirrored at all.
        MirrorInfo empty;
        std::vector<std::string> notes;
        check(!restoreFromMirror(joinPath(scratch, L"nowhere"), empty, "both", &notes),
              "restoreFromMirror refuses a mirror with no settings");
        check(notes.empty(), "and adds no notes when it does");
    }

    {   // Frontier's own Products\ folder name is identical whether the game
        // came from the Frontier launcher or Steam, so the leaf alone cannot
        // be the mirror's name on a machine -- like this one -- with both.
        GameInstall steam;
        steam.dir = L"C:\\Games\\steamapps\\common\\Elite Dangerous\\Products\\"
                    L"elite-dangerous-odyssey-64";
        steam.source = L"Steam";
        GameInstall frontier = steam;
        frontier.source = L"Frontier launcher";
        const std::wstring root = L"C:\\fake\\EDUP";

        const std::wstring steamDir = mirrorDirFor(steam, root);
        const std::wstring frontierDir = mirrorDirFor(frontier, root);
        check(!steamDir.empty() && !frontierDir.empty(), "both installs resolve to a folder");
        check(steamDir != frontierDir,
              "two storefronts sharing a leaf folder name get two different mirrors");
        check(mirrorDirFor(steam, root) == steamDir,
              "and the same install resolves to the same mirror every time");
    }

    {   // No root at all -- LOCALAPPDATA unreadable, in practice never -- must
        // be a quiet no-op everywhere, not a crash or a write into "".
        GameInstall g;
        g.dir = L"C:\\Games\\ed";
        g.source = L"Steam";
        check(mirrorDirFor(g, L"").empty(), "no root means no mirror path");
        const MirrorResult m = updateMirror(gameDir, plan.backupDir, L"");
        check(!m.ok, "updateMirror with no mirror directory is a safe no-op");
        const MirrorResult mi = updateMirrorIni(gameDir, L"");
        check(!mi.ok, "so is updateMirrorIni");
    }
}

// ---------------------------------------------------------------------------
// the one writer of a live file (iniedit.h: writeFileAtomic)
// ---------------------------------------------------------------------------

// The files in `dir`, by leaf name, sorted and comma-joined: what a write left
// beside its target.
static std::string listing(const std::wstring& dir) {
    std::vector<std::string> names;
    WIN32_FIND_DATAW fd{};
    HANDLE h = FindFirstFileW(joinPath(dir, L"*").c_str(), &fd);
    if (h != INVALID_HANDLE_VALUE) {
        do {
            if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
            names.push_back(toUtf8(fd.cFileName));
        } while (FindNextFileW(h, &fd));
        FindClose(h);
    }
    std::sort(names.begin(), names.end());
    std::string out;
    for (const std::string& n : names) {
        if (!out.empty()) out += ", ";
        out += n;
    }
    return out;
}

// `path` held open by a handle of this test's own, as a reader would. With
// `shareDelete` it is how Config's read opens edup.ini now: the POSIX-semantics
// replace goes through under it (the classic one is refused while ANY handle is
// open, share mode or not -- measured on Windows 11 build 26200). Without, it is
// how that read used to open it, and how an editor holding a file mid-save does:
// both kinds of rename are refused for as long as it is open.
static HANDLE holdOpen(const std::wstring& path, bool shareDelete) {
    const DWORD share = FILE_SHARE_READ | FILE_SHARE_WRITE | (shareDelete ? FILE_SHARE_DELETE : 0);
    return CreateFileW(path.c_str(), GENERIC_READ, share, nullptr, OPEN_EXISTING,
                       FILE_ATTRIBUTE_NORMAL, nullptr);
}

// What the file behind an open handle says, from its start: the file the reader
// opened, whatever has been done to its name since.
static std::string readThrough(HANDLE h) {
    std::string out;
    LARGE_INTEGER zero{};
    if (h == INVALID_HANDLE_VALUE || !SetFilePointerEx(h, zero, nullptr, FILE_BEGIN)) return out;
    char buffer[256];
    DWORD got = 0;
    while (ReadFile(h, buffer, sizeof(buffer), &got, nullptr) && got) out.append(buffer, got);
    return out;
}

// ---------------------------------------------------------------------------
// stand-ins for the renames (iniedit.h, replaceHooksForTest)
//
// A rig that counts renames must not let the real file system into the count.
// The real-time scanner and the search indexer have every file that was just
// written open for a few milliseconds, and the classic rename is refused with a
// real "access denied" for as long as ANY handle to its target is open: the
// writer tries again, as it should, and an exact total of two comes out as three.
// That failed a full build once (2026-09-29), and it reproduces on demand with a
// process that opens the rig's files and lets go (17 runs in 20). So the cases
// that count script the answers, and the cases that use the real renames assert
// what holds however many times a scanner made the writer try.

// What a stand-in does when it is to put the file in place: the real move, tried
// again until nothing else has the file open, so that a scanner looking at it in
// the middle of a case costs a few milliseconds and not a count.
static unsigned long placeFile(const wchar_t* from, const wchar_t* to) {
    DWORD last = ERROR_SUCCESS;
    for (int i = 0; i < 400; ++i) {   // two seconds at the most
        if (MoveFileExW(from, to, MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH))
            return ERROR_SUCCESS;
        last = GetLastError();
        Sleep(5);
    }
    return last;
}

// A stand-in that answers from a script: each call takes the next reply -- 0 puts
// the file in place, anything else is the Windows error it refuses with -- and
// once the script is spent every call puts the file in place.
struct Replies {
    std::vector<unsigned long> script;
    size_t                     next = 0;
};
static Replies g_posixReplies;
static Replies g_classicReplies;

static unsigned long reply(Replies& r, const wchar_t* from, const wchar_t* to) {
    const unsigned long code = r.next < r.script.size() ? r.script[r.next++] : 0;
    return code != 0 ? code : placeFile(from, to);
}
static unsigned long posixReply(const wchar_t* from, const wchar_t* to) {
    return reply(g_posixReplies, from, to);
}
static unsigned long classicReply(const wchar_t* from, const wchar_t* to) {
    return reply(g_classicReplies, from, to);
}

// Installs the two scripts, and clears whatever an earlier case left in the counts
// or in a remembered refusal.
static void script(const std::vector<unsigned long>& posix,
                   const std::vector<unsigned long>& classic) {
    g_posixReplies = Replies();
    g_posixReplies.script = posix;
    g_classicReplies = Replies();
    g_classicReplies.script = classic;
    replaceHooksForTest(posixReply, classicReply);
}

// The stand-ins off and the counts cleared: the real renames.
static void realRenames() { replaceHooksForTest(nullptr, nullptr); }

// `code`, `n` times: a rename that stays refused.
static std::vector<unsigned long> repeated(unsigned long code, size_t n) {
    return std::vector<unsigned long>(n, code);
}

// Two stand-ins for the real-file-system cases that need one of the two renames
// to answer in a fixed way and the other to be real.
static unsigned long posixUnsupported(const wchar_t*, const wchar_t*) {
    return ERROR_INVALID_PARAMETER;
}
// A busy answer on every other call: a case where each replace meets one.
static int g_calls = 0;
static unsigned long posixEveryOtherBusy(const wchar_t* from, const wchar_t* to) {
    return (++g_calls % 2) ? ERROR_SHARING_VIOLATION : placeFile(from, to);
}

// One write, with the numbers a scripted case is asked about. The backoff is a
// millisecond: nothing scripted waits on a real reader.
struct Wrote {
    bool         ok = false;
    int          tries = -1;
    std::wstring why;
};
static Wrote writeWith(const std::wstring& target, const std::string& bytes, int retries = 5) {
    AtomicWriteOptions options;
    options.retries = retries;
    options.backoffMs = 1;
    Wrote w;
    w.ok = writeFileAtomic(target, bytes, &w.why, options, &w.tries);
    return w;
}

static std::string counts(int tries) {
    return std::to_string(tries) + " tries, " + std::to_string(posixReplaceAttempts()) +
           " POSIX calls, " + std::to_string(classicReplaceAttempts()) + " classic calls, " +
           (posixReplaceRefused() ? "refusal remembered" : "no refusal remembered");
}

// The write's tries and the counts since the scripts went in, against what the
// case says they must be. One line, so a failing case prints all four numbers.
static void expectCounts(const char* what, const Wrote& w, int tries, int posix, int classic,
                         bool refused) {
    const bool good = w.tries == tries && posixReplaceAttempts() == posix &&
                      classicReplaceAttempts() == classic && posixReplaceRefused() == refused;
    check(good, what,
          "got " + counts(w.tries) + "; wanted " + std::to_string(tries) + " tries, " +
              std::to_string(posix) + " POSIX calls, " + std::to_string(classic) +
              " classic calls, " + (refused ? "refusal remembered" : "no refusal remembered"));
}

static void testAtomicWrite(const std::wstring& scratch) {
    printf("\nwriting a live file whole\n");

    const std::wstring dir = joinPath(scratch, L"atomic");
    removeTree(dir);
    makeTree(dir);
    const std::wstring target = joinPath(dir, L"edup.ini");
    realRenames();   // no stand-in, nothing remembered, nothing counted

    // What follows uses the REAL renames, and so asserts what holds however many
    // times a scanner made the writer try: the outcome, the temp file's absence,
    // and that every attempt asked the POSIX-semantics rename first. The exact
    // attempt counts of the retry logic are testReplaceScripts', scripted.

    {   // The plain cases: the bytes given, none of the old ones, nothing left over.
        std::wstring why;
        int tries = -1;
        check(writeFileAtomic(target, "first\r\n", &why, AtomicWriteOptions(), &tries),
              "a new file is written", toUtf8(why));
        expectEq(readAll(target), "first\r\n", "with exactly the bytes given");
        check(tries >= 1, "by a replace that was actually made", std::to_string(tries) + " tries");
        expectEq(listing(dir), "edup.ini", "and nothing else is left beside it");

        check(writeFileAtomic(target, "second, and longer than the first\r\n", &why),
              "an existing file is replaced", toUtf8(why));
        expectEq(readAll(target), "second, and longer than the first\r\n",
                 "with the new bytes");
        check(writeFileAtomic(target, "3\r\n", &why), "a shorter file replaces a longer one",
              toUtf8(why));
        expectEq(readAll(target), "3\r\n", "and leaves no tail of the longer one");

        std::string bytes(2500000, 'x');   // past the one-megabyte write chunk
        for (size_t i = 0; i < bytes.size(); i += 4093) bytes[i] = static_cast<char>('a' + i % 26);
        check(writeFileAtomic(target, bytes, &why), "a file of several megabytes is written",
              toUtf8(why));
        check(readAll(target) == bytes, "and reads back byte for byte");

        check(writeFileAtomic(target, std::string(), &why), "an empty file can be written",
              toUtf8(why));
        std::string got = "not empty";
        check(readFileBytes(target, &got) && got.empty(), "and reads back as empty");
        expectEq(listing(dir), "edup.ini", "with nothing left beside it after all of that");
    }

    {   // A reader that holds the target open and does NOT share DELETE refuses
        // the replace -- either kind of rename -- for as long as it holds on. The
        // writer tries again as it was told to, gives up, and leaves both the
        // original and the folder as it found them. The reader never lets go, so
        // every attempt fails and the count of them is fixed: no scanner can
        // change it.
        writeAll(target, "original\r\n");
        HANDLE reader = holdOpen(target, false);
        check(reader != INVALID_HANDLE_VALUE, "a reader not sharing DELETE can hold the target open");
        AtomicWriteOptions quick;
        quick.retries = 3;
        quick.backoffMs = 1;
        std::wstring why;
        int tries = 0;
        realRenames();
        const bool wrote = writeFileAtomic(target, "never lands\r\n", &why, quick, &tries);
        printf("  info  reader not sharing DELETE: wrote=%d after %d tries; the message: %s\n",
               wrote ? 1 : 0, tries, toUtf8(why).c_str());
        check(!wrote, "a replace that reader refuses fails when the retries are spent");
        check(tries == 4, "the first try and the three it was allowed were spent",
              std::to_string(tries) + " tries");
        check(!why.empty(), "and the failure says why", "no message");
        expectEq(readAll(target), "original\r\n", "the original is exactly as it was");
        expectEq(listing(dir), "edup.ini", "and no temporary file is left");
        check(posixReplaceAttempts() == tries, "every attempt asked the POSIX-semantics rename, once",
              std::to_string(posixReplaceAttempts()) + " calls in " + std::to_string(tries) + " tries");
        check(!posixReplaceRefused(),
              "the refusal was of this rename, not of POSIX-semantics renames: nothing is remembered");
        if (reader != INVALID_HANDLE_VALUE) CloseHandle(reader);
        check(writeFileAtomic(target, "lands now\r\n", &why),
              "once the reader lets go, the same write goes through", toUtf8(why));
        expectEq(readAll(target), "lands now\r\n", "with the new bytes");
    }

    {   // A reader that holds the target open and DOES share DELETE -- which is how
        // Config's read opens edup.ini -- is replaced under by the POSIX-semantics
        // rename, and goes on reading the file it opened. (The classic rename is
        // refused here: measured with cmd's move /Y on Windows 11 build 26200,
        // which is why this rename exists.)
        //
        // The reader never lets go, so a write that lands has landed under it,
        // and no number of retries could have done that for a rename the reader
        // refuses. How many attempts it took is therefore not what this asserts (a
        // scanner that has the temp file or the target open for a moment costs
        // one, and did fail a build); that every attempt asked the POSIX-semantics
        // rename, and that none needed the classic one, is.
        writeAll(target, "held open\r\n");
        HANDLE reader = holdOpen(target, true);
        check(reader != INVALID_HANDLE_VALUE, "a reader sharing DELETE can hold the target open");
        AtomicWriteOptions patient;
        patient.retries = 100;   // half a second, for a scanner; the reader itself costs none
        patient.backoffMs = 5;
        std::wstring why;
        int tries = 0;
        realRenames();
        const bool wrote =
            writeFileAtomic(target, "replaced under the reader\r\n", &why, patient, &tries);
        printf("  info  reader sharing DELETE: wrote=%d after %d tries; POSIX calls %d, classic %d; "
               "the message: %s\n",
               wrote ? 1 : 0, tries, posixReplaceAttempts(), classicReplaceAttempts(),
               toUtf8(why).c_str());
        check(wrote, "the replace succeeds while a reader that shares DELETE holds the file",
              toUtf8(why));
        check(posixReplaceAttempts() == tries, "every attempt asked the POSIX-semantics rename, once",
              std::to_string(posixReplaceAttempts()) + " calls in " + std::to_string(tries) + " tries");
        check(classicReplaceAttempts() == 0,
              "and none fell back to the classic rename, which cannot replace under this reader",
              std::to_string(classicReplaceAttempts()) + " classic calls");
        check(!posixReplaceRefused(),
              "which this volume took: nothing was remembered as unsupported");
        expectEq(readAll(target), "replaced under the reader\r\n", "and the path holds the new bytes");
        expectEq(readThrough(reader), "held open\r\n", "while the reader still sees the file it opened");
        if (reader != INVALID_HANDLE_VALUE) CloseHandle(reader);
        expectEq(listing(dir), "edup.ini", "with nothing left beside it");
    }

    {   // The default policy is the one that was asked for: five tries after the
        // first, and it is what a caller who says nothing gets.
        const AtomicWriteOptions defaults{};
        check(defaults.retries == 5 && defaults.backoffMs == 20,
              "the default is five retries, twenty milliseconds apart");
    }

    {   // A read-only target is somebody's decision, not a transient: it is
        // refused, the retries are spent on it (access denied is one of the
        // codes that can pass), and nothing changes. It never reaches the
        // POSIX-semantics rename: the classic one is what has been measured to
        // refuse it, and the attribute is not something to test that one on.
        // Every attempt is refused whatever a scanner does, so the counts are
        // fixed.
        writeAll(target, "protected\r\n");
        SetFileAttributesW(target.c_str(), FILE_ATTRIBUTE_READONLY);
        AtomicWriteOptions quick;
        quick.retries = 2;
        quick.backoffMs = 1;
        std::wstring why;
        int tries = 0;
        realRenames();
        const bool wrote = writeFileAtomic(target, "overwritten\r\n", &why, quick, &tries);
        check(!wrote, "a read-only file is not replaced");
        check(tries == 3, "the retries were spent on it", std::to_string(tries) + " tries");
        check(posixReplaceAttempts() == 0,
              "without the POSIX-semantics rename having been asked to",
              std::to_string(posixReplaceAttempts()) + " calls");
        check(classicReplaceAttempts() == tries, "every attempt going straight to the classic one",
              std::to_string(classicReplaceAttempts()) + " calls in " + std::to_string(tries) + " tries");
        expectEq(readAll(target), "protected\r\n", "the file is untouched");
        expectEq(listing(dir), "edup.ini", "and no temporary file is left");
        SetFileAttributesW(target.c_str(), FILE_ATTRIBUTE_NORMAL);
    }

    {   // A reader that does not share DELETE and lets go while the retries are
        // running: the write lands. This is what the retry is for.
        writeAll(target, "before\r\n");
        HANDLE reader = holdOpen(target, false);
        std::thread letGo([reader] {
            Sleep(60);
            if (reader != INVALID_HANDLE_VALUE) CloseHandle(reader);
        });
        AtomicWriteOptions patient;
        patient.retries = 200;   // up to a second: this is not about the default policy
        patient.backoffMs = 5;
        std::wstring why;
        int tries = 0;
        realRenames();
        const bool wrote = writeFileAtomic(target, "after\r\n", &why, patient, &tries);
        letGo.join();
        check(wrote, "a reader that lets go while the retries run does not fail the write",
              toUtf8(why));
        expectEq(readAll(target), "after\r\n", "and the write landed");
        check(posixReplaceAttempts() == tries, "every attempt asking the POSIX-semantics rename, once",
              std::to_string(posixReplaceAttempts()) + " calls in " + std::to_string(tries) + " tries");
        expectEq(listing(dir), "edup.ini", "with nothing left beside it");
        printf("  info  it landed on try %d\n", tries);
    }

    {   // Where the POSIX-semantics rename is refused as unsupported the classic
        // rename does the replace, for real. Only that rename's own answer is
        // stood in for (the refusal); the replace itself is the operating
        // system's.
        writeAll(target, "before the fallback\r\n");
        AtomicWriteOptions patient;
        patient.retries = 100;
        patient.backoffMs = 5;
        std::wstring why;
        int tries = 0;
        replaceHooksForTest(posixUnsupported, nullptr);
        check(writeFileAtomic(target, "by the classic rename\r\n", &why, patient, &tries),
              "a write whose POSIX-semantics rename is refused as unsupported still lands",
              toUtf8(why));
        expectEq(readAll(target), "by the classic rename\r\n", "with the new bytes");
        check(posixReplaceAttempts() == 1 && posixReplaceRefused(),
              "the POSIX-semantics rename was asked once, and the refusal is remembered",
              counts(tries));
        check(classicReplaceAttempts() == tries, "every attempt being the classic rename's",
              counts(tries));

        int again = 0;
        check(writeFileAtomic(target, "and again\r\n", &why, patient, &again),
              "the next write lands too", toUtf8(why));
        expectEq(readAll(target), "and again\r\n", "with its bytes");
        check(posixReplaceAttempts() == 1,
              "without the POSIX-semantics rename being asked again: a refusal is not retried on every write",
              std::to_string(posixReplaceAttempts()) + " calls");
        check(classicReplaceAttempts() == tries + again, "the classic one having done both",
              counts(again));

        // The classic rename is what runs now, so a reader that shares DELETE
        // holds it off, as it always did. Where an operating system has taught
        // MoveFileExW POSIX semantics that is not so, and either answer is fine;
        // what matters is that the POSIX-semantics call is not made.
        HANDLE reader = holdOpen(target, true);
        AtomicWriteOptions quick;
        quick.retries = 3;
        quick.backoffMs = 1;
        int heldTries = 0;
        const bool wrote = writeFileAtomic(target, "under the reader\r\n", &why, quick, &heldTries);
        printf("  info  classic rename under a reader sharing DELETE: wrote=%d after %d tries\n",
               wrote ? 1 : 0, heldTries);
        if (!wrote) {
            check(heldTries == 4, "the classic rename spent the first try and the three it was allowed",
                  std::to_string(heldTries) + " tries");
            expectEq(readAll(target), "and again\r\n", "and left the file as it was");
        }
        check(posixReplaceAttempts() == 1, "and the POSIX-semantics rename was still not asked for");
        if (reader != INVALID_HANDLE_VALUE) CloseHandle(reader);
        expectEq(listing(dir), "edup.ini", "with no temporary file left");
        realRenames();
    }

    {   // A folder that is not there is not a folder to create, and not a failure
        // to retry: it fails without reaching the replace.
        const std::wstring missing = joinPath(joinPath(dir, L"no-such-folder"), L"edup.ini");
        std::wstring why;
        int tries = -1;
        check(!writeFileAtomic(missing, "x", &why, AtomicWriteOptions(), &tries),
              "a target in a folder that is not there fails");
        check(tries == 0, "before it reaches the replace", std::to_string(tries) + " tries");
        check(!why.empty(), "and says why", "no message");
        check(!dirExists(joinPath(dir, L"no-such-folder")), "and does not make the folder");
    }
    realRenames();
}

// ---------------------------------------------------------------------------
// the retry logic, scripted
//
// Every case here stands in for BOTH renames (replaceHooksForTest), so the real
// file system is in none of the counts. Each states exactly what the writer must
// do -- how many tries, how many times each rename is asked, whether a refusal is
// remembered -- and each is a case a mutation of the writer must break: retrying
// on any error, skipping the POSIX-semantics rename, not asking it again on a
// retry, remembering what it should not, forgetting what it should not.

static void testReplaceScripts(const std::wstring& scratch) {
    printf("\nthe writer's retries, scripted\n");

    const std::wstring dir = joinPath(scratch, L"scripted");
    removeTree(dir);
    makeTree(dir);
    const std::wstring target = joinPath(dir, L"edup.ini");
    const unsigned long kBadPath = ERROR_BAD_PATHNAME;   // an answer nobody recognises

    {   // A clean write asks the POSIX-semantics rename once and never the classic one.
        script({}, {});
        writeAll(target, "before\r\n");
        const Wrote w = writeWith(target, "clean\r\n");
        check(w.ok, "a clean write lands", toUtf8(w.why));
        expectCounts("and asked the POSIX-semantics rename once and the classic one never", w, 1, 1,
                     0, false);
        expectEq(readAll(target), "clean\r\n", "with the new bytes");
        expectEq(listing(dir), "edup.ini", "and no temporary file is left");
    }

    // Every answer that means "this OS or volume does not do POSIX-semantics
    // renames": the classic rename does that attempt, the refusal is remembered,
    // and the next write does not ask again.
    for (const unsigned long code : {ERROR_INVALID_PARAMETER, ERROR_NOT_SUPPORTED,
                                     ERROR_INVALID_FUNCTION, ERROR_CALL_NOT_IMPLEMENTED,
                                     ERROR_INVALID_LEVEL}) {
        const std::string which = "error " + std::to_string(code) + ": ";
        script({code}, {});
        writeAll(target, "before\r\n");
        const Wrote first = writeWith(target, "by the classic rename\r\n");
        check(first.ok, (which + "the write lands").c_str(), toUtf8(first.why));
        expectCounts((which + "refused as unsupported: the classic rename does that attempt, "
                              "and the refusal is remembered").c_str(),
                     first, 1, 1, 1, true);
        expectEq(readAll(target), "by the classic rename\r\n", "with the new bytes");
        const Wrote second = writeWith(target, "and again\r\n");
        check(second.ok, "the next write lands", toUtf8(second.why));
        expectCounts((which + "and the next write does not ask the POSIX-semantics rename again")
                         .c_str(),
                     second, 1, 1, 2, true);
    }

    {   // Refused as unsupported, and then the classic rename is busy once: the
        // retry goes straight to the classic rename.
        script({ERROR_INVALID_PARAMETER}, {ERROR_ACCESS_DENIED});
        writeAll(target, "before\r\n");
        const Wrote w = writeWith(target, "after one busy answer\r\n");
        check(w.ok, "a write whose classic rename is busy once lands", toUtf8(w.why));
        expectCounts("on the second try, without asking the POSIX-semantics rename again", w, 2, 1, 2,
                     true);
        expectEq(readAll(target), "after one busy answer\r\n", "with the new bytes");
    }

    // The documented transient answers, from the POSIX-semantics rename: exactly
    // one retry, through that same rename, and never the classic one.
    for (const unsigned long code :
         {ERROR_SHARING_VIOLATION, ERROR_ACCESS_DENIED, ERROR_LOCK_VIOLATION}) {
        const std::string which = "error " + std::to_string(code) + ": ";
        script({code}, {});
        writeAll(target, "before\r\n");
        const Wrote w = writeWith(target, "after one busy answer\r\n");
        check(w.ok, (which + "a busy answer does not fail the write").c_str(), toUtf8(w.why));
        expectCounts((which + "exactly one retry, through the POSIX-semantics rename, and no "
                              "classic rename at all").c_str(),
                     w, 2, 2, 0, false);
        expectEq(readAll(target), "after one busy answer\r\n", "with the new bytes");
        expectEq(listing(dir), "edup.ini", "and no temporary file is left");
    }

    {   // An answer the writer does not recognise: the classic rename decides that
        // attempt, and the next write asks again -- it is not a refusal.
        script({kBadPath, kBadPath}, {});
        writeAll(target, "before\r\n");
        const Wrote first = writeWith(target, "by the classic rename\r\n");
        check(first.ok, "a failure the writer does not recognise still lets the write land",
              toUtf8(first.why));
        expectCounts("in one attempt, and not remembered as a refusal", first, 1, 1, 1, false);
        const Wrote second = writeWith(target, "and again\r\n");
        check(second.ok, "the next write lands", toUtf8(second.why));
        expectCounts("having asked the POSIX-semantics rename each time", second, 1, 2, 2, false);
        expectEq(readAll(target), "and again\r\n", "with the new bytes");
    }

    {   // The same answer, and the classic rename busy once: the retry asks the
        // POSIX-semantics rename AGAIN, because nothing was remembered.
        script({kBadPath, kBadPath}, {ERROR_ACCESS_DENIED});
        writeAll(target, "before\r\n");
        const Wrote w = writeWith(target, "after one busy answer\r\n");
        check(w.ok, "an unrecognised answer and a busy classic rename still land", toUtf8(w.why));
        expectCounts("the retry asking the POSIX-semantics rename again", w, 2, 2, 2, false);
        expectEq(readAll(target), "after one busy answer\r\n", "with the new bytes");
    }

    // Only the documented transient answers are retried. Every other answer from
    // the classic rename -- there being nothing to replace, no such folder, a full
    // disk, a file mapped into a process -- fails the write on the spot.
    for (const unsigned long code : {ERROR_SHARING_VIOLATION, ERROR_ACCESS_DENIED,
                                     ERROR_LOCK_VIOLATION}) {
        const std::string which = "classic error " + std::to_string(code) + ": ";
        script({ERROR_INVALID_PARAMETER}, {code});
        writeAll(target, "before\r\n");
        const Wrote w = writeWith(target, "after one busy answer\r\n");
        check(w.ok, (which + "a transient answer is retried and the write lands").c_str(),
              toUtf8(w.why));
        expectCounts((which + "exactly one retry").c_str(), w, 2, 1, 2, true);
    }
    for (const unsigned long code : {ERROR_FILE_NOT_FOUND, ERROR_PATH_NOT_FOUND, ERROR_DISK_FULL,
                                     ERROR_USER_MAPPED_FILE, ERROR_INVALID_PARAMETER,
                                     ERROR_NOT_SUPPORTED}) {
        const std::string which = "classic error " + std::to_string(code) + ": ";
        script({ERROR_INVALID_PARAMETER}, {code});
        writeAll(target, "before\r\n");
        const Wrote w = writeWith(target, "never lands\r\n");
        check(!w.ok, (which + "an answer that does not pass fails the write").c_str());
        expectCounts((which + "at once: one try, no retry").c_str(), w, 1, 1, 1, true);
        check(!w.why.empty(), "and says why", "no message");
        expectEq(readAll(target), "before\r\n", "the original is exactly as it was");
        expectEq(listing(dir), "edup.ini", "and no temporary file is left");
    }

    {   // The POSIX-semantics rename refused for a reason that passes, every time:
        // the retries are spent on it, and the classic rename is never asked.
        script(repeated(ERROR_SHARING_VIOLATION, 4), {});
        writeAll(target, "before\r\n");
        const Wrote w = writeWith(target, "never lands\r\n", 3);
        check(!w.ok, "a POSIX-semantics rename that stays busy fails the write");
        expectCounts("after the first try and the three it was allowed, never asking the classic "
                     "rename", w, 4, 4, 0, false);
        expectEq(readAll(target), "before\r\n", "the original is exactly as it was");
        expectEq(listing(dir), "edup.ini", "and no temporary file is left");
    }

    {   // The classic rename refused for a reason that passes, every time.
        script({ERROR_INVALID_PARAMETER}, repeated(ERROR_ACCESS_DENIED, 4));
        writeAll(target, "before\r\n");
        const Wrote w = writeWith(target, "never lands\r\n", 3);
        check(!w.ok, "a classic rename that stays busy fails the write");
        expectCounts("after the first try and the three it was allowed, the POSIX-semantics rename "
                     "asked only once", w, 4, 1, 4, true);
        expectEq(readAll(target), "before\r\n", "the original is exactly as it was");
        expectEq(listing(dir), "edup.ini", "and no temporary file is left");
    }

    {   // A read-only target never reaches the POSIX-semantics rename, whatever it
        // would have said.
        script({}, repeated(ERROR_ACCESS_DENIED, 3));
        writeAll(target, "protected\r\n");
        SetFileAttributesW(target.c_str(), FILE_ATTRIBUTE_READONLY);
        const Wrote w = writeWith(target, "overwritten\r\n", 2);
        check(!w.ok, "a read-only file is not replaced");
        expectCounts("every attempt going straight to the classic rename", w, 3, 0, 3, false);
        expectEq(readAll(target), "protected\r\n", "the file is untouched");
        SetFileAttributesW(target.c_str(), FILE_ATTRIBUTE_NORMAL);
    }

    {   // The replace on its own, for a caller that staged its file (the apply
        // engine): it renames and nothing else, reports what the writer reports --
        // the tries, and the Windows error of the last refusal -- and on failure
        // leaves the staged file where it was for its owner to delete.
        const std::wstring staged = joinPath(dir, L"staged.tmp");
        AtomicWriteOptions quick;
        quick.retries = 3;
        quick.backoffMs = 1;
        int tries = -1;
        unsigned long code = 99;

        writeAll(target, "before\r\n");
        writeAll(staged, "staged\r\n");
        script({ERROR_ACCESS_DENIED}, {});
        check(replaceFileAtomic(staged, target, quick, &tries, &code),
              "a staged file is put in place over the target after one busy answer");
        check(tries == 2 && code == ERROR_SUCCESS, "having made two tries, and reporting no error",
              std::to_string(tries) + " tries, error " + std::to_string(code));
        expectCounts("asking the POSIX-semantics rename twice and the classic one never",
                     Wrote{true, tries, {}}, 2, 2, 0, false);
        expectEq(readAll(target), "staged\r\n", "the target holds the staged bytes");
        check(!fileExists(staged), "and the staged file is gone: it was renamed, not copied");

        writeAll(target, "before\r\n");
        writeAll(staged, "staged\r\n");
        script(repeated(ERROR_SHARING_VIOLATION, 4), {});
        tries = -1;
        code = ERROR_SUCCESS;
        check(!replaceFileAtomic(staged, target, quick, &tries, &code),
              "a target that stays busy is not replaced");
        check(tries == 4 && code == ERROR_SHARING_VIOLATION,
              "after the first try and the three it was allowed, reporting the last error",
              std::to_string(tries) + " tries, error " + std::to_string(code));
        expectEq(readAll(target), "before\r\n", "the target is exactly as it was");
        expectEq(readAll(staged), "staged\r\n", "and the staged file is where it was");

        script({ERROR_INVALID_PARAMETER}, {ERROR_FILE_NOT_FOUND});
        tries = -1;
        code = ERROR_SUCCESS;
        check(!replaceFileAtomic(staged, target, quick, &tries, &code),
              "an answer that is not a hold fails at once");
        check(tries == 1 && code == ERROR_FILE_NOT_FOUND,
              "in one try, reporting the classic rename's error",
              std::to_string(tries) + " tries, error " + std::to_string(code));

        script({}, {});
        check(replaceFileAtomic(staged, target, quick), "the tries and the error are optional");
        expectEq(readAll(target), "staged\r\n", "and the file still lands");
        expectEq(listing(dir), "edup.ini", "with nothing left beside it");
    }

    {   // A rotation of the mirror's generations under retries: every replace it
        // makes meets one busy answer first, and the generations are still right.
        // Nine replaces -- 1 for the first copy, 2 for the second, 3 for each of
        // the third and the fourth -- each asked twice.
        const std::wstring gdir = joinPath(scratch, L"scripted-generations");
        removeTree(gdir);
        makeTree(gdir);
        const std::wstring name = L"edup.ini";
        std::wstring why;
        g_calls = 0;
        replaceHooksForTest(posixEveryOtherBusy, nullptr);
        check(writeGenerations(gdir, name, "A\r\n", true, &why), "a first copy is written",
              toUtf8(why));
        check(writeGenerations(gdir, name, "B\r\n", true, &why), "a second copy rotates in",
              toUtf8(why));
        check(writeGenerations(gdir, name, "C\r\n", true, &why), "a third copy rotates in",
              toUtf8(why));
        check(writeGenerations(gdir, name, "D\r\n", true, &why), "a fourth copy rotates in",
              toUtf8(why));
        check(posixReplaceAttempts() == 18 && classicReplaceAttempts() == 0,
              "each of the nine replaces asked the POSIX-semantics rename twice, the classic one never",
              std::to_string(posixReplaceAttempts()) + " POSIX calls, " +
                  std::to_string(classicReplaceAttempts()) + " classic calls");
        expectEq(readAll(generationPath(gdir, name, 0)), "D\r\n", "the newest is the fourth");
        expectEq(readAll(generationPath(gdir, name, 1)), "C\r\n", ".1 is the third");
        expectEq(readAll(generationPath(gdir, name, 2)), "B\r\n", ".2 is the second");
        check(!fileExists(generationPath(gdir, name, 3)), "and the first is dropped");
        expectEq(listing(gdir), "edup.ini, edup.ini.1, edup.ini.2", "with no temporary file left");
    }
    realRenames();
}

// ---------------------------------------------------------------------------
// the apply engine's replaces (apply.h: replacePatienceForTest)
//
// The engine writes a DLL by staging it beside the target and replacing the
// target, and it moves the game's runtime aside with a rename over whatever is at
// the new name. Both are iniedit's replace, so a file that something else has open
// for a moment is waited out and does not fail the run. The classic rename is
// refused with "access denied" while ANY handle to its target is open, and the
// engine used to give up on the first refusal, roll the run back and report that
// it could not finish: under a stand-in for a real-time scanner it lost the first
// replace of the pair in 2 runs in 80 (2026-09-29), and a person's antivirus
// holds a file it has just looked at in the same way.
//
// The scripted cases stand in for BOTH renames, so the real file system is in none
// of their counts, and each is one that a mutation of the engine must break:
// replacing by the classic rename, not waiting, waiting on an answer that is not a
// hold, reporting the wrong file, forgetting a file that was replaced. The two at
// the end use the real renames on the real files and assert what holds however
// often a scanner made the engine try.

// The plan a repair makes of the pair: the graphics DLL and the runtime, each
// written over the one that is there.
static Plan pairPlan(const std::wstring& dir) {
    Plan plan;
    plan.backupDir = joinPath(dir, L"edup_backup");
    Step graphics;
    graphics.action = Action::WritePayload;
    graphics.item = "graphics";
    graphics.to = joinPath(dir, L"d3d11.dll");
    plan.steps.push_back(graphics);
    Step runtime;
    runtime.action = Action::WritePayload;
    runtime.item = "runtime";
    runtime.to = joinPath(dir, L"openvr_api.dll");
    plan.steps.push_back(runtime);
    return plan;
}

// An install's first move: the game's runtime renamed aside, and, with `thenOurs`,
// ours written where it was.
static Plan asidePlan(const std::wstring& dir, bool thenOurs) {
    Plan plan;
    plan.backupDir = joinPath(dir, L"edup_backup");
    Step aside;
    aside.action = Action::Rename;
    aside.from = joinPath(dir, L"openvr_api.dll");
    aside.to = joinPath(dir, L"openvr_api_orig.dll");
    aside.required = true;
    plan.steps.push_back(aside);
    if (thenOurs) {
        Step ours;
        ours.action = Action::WritePayload;
        ours.item = "runtime";
        ours.to = joinPath(dir, L"openvr_api.dll");
        plan.steps.push_back(ours);
    }
    return plan;
}

// An uninstall's move: the game's runtime renamed back over ours, which is a file
// that is there.
static Plan restorePlan(const std::wstring& dir) {
    Plan plan;
    plan.backupDir = joinPath(dir, L"edup_backup");
    Step back;
    back.action = Action::Rename;
    back.from = joinPath(dir, L"openvr_api_orig.dll");
    back.to = joinPath(dir, L"openvr_api.dll");
    back.required = true;
    plan.steps.push_back(back);
    return plan;
}

// The pair an install would replace; `withOrig` adds the game's own runtime under
// the name it is kept by, as it stands when there is something to put back.
static void layOutPair(const std::wstring& dir, bool withOrig = false) {
    removeTree(dir);
    makeTree(dir);
    writeAll(joinPath(dir, L"d3d11.dll"), "OLD-GRAPHICS");
    writeAll(joinPath(dir, L"openvr_api.dll"), "OLD-RUNTIME");
    if (withOrig) writeAll(joinPath(dir, L"openvr_api_orig.dll"), "THE-GAMES-OWN-RUNTIME");
}

// How often each rename was asked since the scripts went in, against what the case
// says. One line, so a failing case prints all three numbers.
static void expectAttempts(const std::string& what, int posix, int classic, bool refused) {
    const auto shown = [](int p, int c, bool r) {
        return std::to_string(p) + " POSIX calls, " + std::to_string(c) + " classic calls, " +
               (r ? "refusal remembered" : "no refusal remembered");
    };
    check(posixReplaceAttempts() == posix && classicReplaceAttempts() == classic &&
              posixReplaceRefused() == refused,
          what.c_str(),
          "got " + shown(posixReplaceAttempts(), classicReplaceAttempts(), posixReplaceRefused()) +
              "; wanted " + shown(posix, classic, refused));
}

static bool mentions(const std::string& text, const char* needle) {
    return text.find(needle) != std::string::npos;
}

// The operating system's words for `code`, which is what the engine's failure says
// when it says why. Asked of the same API in the same way, so that a language other
// than English changes both sides of the comparison and not the answer.
static std::string windowsText(unsigned long code) {
    char* message = nullptr;
    const DWORD n = FormatMessageA(
        FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS,
        nullptr, code, MAKELANGID(LANG_NEUTRAL, SUBLANG_DEFAULT), reinterpret_cast<char*>(&message),
        0, nullptr);
    std::string out;
    if (n && message) out.assign(message, n);
    if (message) LocalFree(message);
    while (!out.empty() && (out.back() == '\r' || out.back() == '\n' || out.back() == ' '))
        out.pop_back();
    return out;
}

static void testApplyPatience(const std::wstring& scratch) {
    printf("\nthe apply engine's replaces\n");

    const std::wstring dir = joinPath(scratch, L"apply-patience");
    const std::wstring d3d11 = joinPath(dir, L"d3d11.dll");
    const std::wstring runtime = joinPath(dir, L"openvr_api.dll");
    const std::wstring orig = joinPath(dir, L"openvr_api_orig.dll");
    const std::string newGraphics = "TEST-D3D11-PAYLOAD";
    const std::string newRuntime = "TEST-OPENVR-PAYLOAD";
    const std::string pairListing = "d3d11.dll, openvr_api.dll";

    // A refusal that is never lifted must not cost the rig two seconds a case:
    // three tries after the first, a millisecond apart. (The product's own numbers
    // are what the two real-file cases at the end run with.)
    replacePatienceForTest(3, 1);

    {   // Nothing in the way: each of the two writes asks the POSIX-semantics rename
        // once, and the classic one is never asked.
        layOutPair(dir);
        script({}, {});
        const ApplyResult r = applyPlan(pairPlan(dir), provider(false));
        check(r.ok, "a pair that nothing holds is replaced", r.error);
        expectEq(readAll(d3d11), newGraphics, "with the new graphics DLL");
        expectEq(readAll(runtime), newRuntime, "and the new runtime");
        expectAttempts("each write asked the POSIX-semantics rename once and the classic one never",
                       2, 0, false);
        expectEq(listing(dir), pairListing, "and no staged file is left beside them");
    }

    // The answers that mean "held for a moment", on the first replace: it is asked
    // again, through the same rename, and the run lands. "Access denied" is the
    // one the real rename gives under a scanner.
    for (const unsigned long code :
         {ERROR_ACCESS_DENIED, ERROR_SHARING_VIOLATION, ERROR_LOCK_VIOLATION}) {
        const std::string which = "error " + std::to_string(code) + ": ";
        layOutPair(dir);
        script({code}, {});
        const ApplyResult r = applyPlan(pairPlan(dir), provider(false));
        check(r.ok, (which + "a file that is busy once does not fail the run").c_str(), r.error);
        expectAttempts(which + "one retry of the first replace, through the POSIX-semantics "
                               "rename, and no classic rename at all",
                       3, 0, false);
        expectEq(readAll(d3d11), newGraphics, "the new graphics DLL is in place");
        expectEq(readAll(runtime), newRuntime, "and so is the new runtime");
        expectEq(listing(dir), pairListing, "with no staged file left");
    }

    {   // Where the volume does not do POSIX-semantics renames the classic rename
        // does them, and its busy answers are waited out in the same way.
        layOutPair(dir);
        script({ERROR_INVALID_PARAMETER}, {ERROR_ACCESS_DENIED});
        const ApplyResult r = applyPlan(pairPlan(dir), provider(false));
        check(r.ok, "without POSIX-semantics renames a busy classic rename is waited out", r.error);
        expectAttempts("the POSIX-semantics rename asked once and remembered as unsupported; the "
                       "classic one refused once, then twice more for the two writes",
                       1, 3, true);
        expectEq(readAll(d3d11), newGraphics, "the new graphics DLL is in place");
        expectEq(readAll(runtime), newRuntime, "and so is the new runtime");
    }

    {   // The first file held for good: three tries after the first are all the rig
        // allows. The run fails, names the file, is rolled back, never gets to the
        // second, and does not claim a file was replaced -- because none was.
        layOutPair(dir);
        script(repeated(ERROR_ACCESS_DENIED, 8), {});
        const ApplyResult r = applyPlan(pairPlan(dir), provider(false));
        check(!r.ok, "a file that stays held fails the run");
        check(r.rolledBack, "which is rolled back", r.error);
        check(!r.overwrote, "and does not claim that a file had been replaced: none had");
        check(mentions(r.error, "d3d11.dll"), "the failure names the file", r.error);
        check(mentions(r.error, windowsText(ERROR_ACCESS_DENIED).c_str()),
              "and says what the operating system said", r.error);
        expectAttempts("the first try and the three it was allowed, and the second file never reached",
                       4, 0, false);
        expectEq(readAll(d3d11), "OLD-GRAPHICS", "the graphics DLL is exactly as it was");
        expectEq(readAll(runtime), "OLD-RUNTIME", "and so is the runtime");
        expectEq(listing(dir), pairListing, "with no staged file left");
    }

    {   // An answer that is not a hold -- the disk is full -- fails the run at once:
        // waiting on it would only be slow.
        layOutPair(dir);
        script({ERROR_DISK_FULL}, {ERROR_DISK_FULL});
        const ApplyResult r = applyPlan(pairPlan(dir), provider(false));
        check(!r.ok, "a replace refused for a reason that does not pass fails the run");
        check(r.rolledBack, "which is rolled back", r.error);
        check(!r.overwrote, "and does not claim that a file had been replaced");
        check(mentions(r.error, windowsText(ERROR_DISK_FULL).c_str()),
              "saying what the operating system said", r.error);
        expectAttempts("after one try of each rename, without waiting", 1, 1, false);
        expectEq(readAll(d3d11), "OLD-GRAPHICS", "the graphics DLL is exactly as it was");
        expectEq(listing(dir), pairListing, "with no staged file left");
    }

    {   // The second file held for good, after the first was replaced: the first is
        // put back, and the result says a file had already been replaced.
        layOutPair(dir);
        script({0, ERROR_SHARING_VIOLATION, ERROR_SHARING_VIOLATION, ERROR_SHARING_VIOLATION,
                ERROR_SHARING_VIOLATION},
               {});
        const ApplyResult r = applyPlan(pairPlan(dir), provider(false));
        check(!r.ok, "a second file that stays held fails the run");
        check(r.rolledBack, "which is rolled back", r.error);
        check(r.overwrote, "and admits that the first file had already been replaced");
        check(wroteAFile(r), "which the steps it completed agree with");
        check(mentions(r.error, "openvr_api.dll"), "the failure names the second file", r.error);
        check(mentions(r.error, windowsText(ERROR_SHARING_VIOLATION).c_str()),
              "and says what the operating system said", r.error);
        expectAttempts("one try for the first file, and the first and the three allowed for the second",
                       5, 0, false);
        expectEq(readAll(d3d11), "OLD-GRAPHICS", "the graphics DLL is back to what it was");
        expectEq(readAll(runtime), "OLD-RUNTIME", "and the runtime never left");
        expectEq(listing(dir), pairListing, "with no staged file left");
    }

    {   // The rename that moves the game's runtime aside waits in the same way.
        layOutPair(dir);
        script({ERROR_ACCESS_DENIED}, {});
        const ApplyResult r = applyPlan(asidePlan(dir, true), provider(false));
        check(r.ok, "a rename that is busy once does not fail the run", r.error);
        expectAttempts("one retry of the rename, and one try for the write after it", 3, 0, false);
        expectEq(readAll(orig), "OLD-RUNTIME", "the game's runtime is under its new name");
        expectEq(readAll(runtime), newRuntime, "and ours is in its place");
        expectEq(listing(dir), "d3d11.dll, openvr_api.dll, openvr_api_orig.dll",
                 "with no staged file left");
    }

    {   // The same rename refused for good, and nothing after it: nothing moved, and
        // nothing is claimed.
        layOutPair(dir);
        script(repeated(ERROR_SHARING_VIOLATION, 8), {});
        const ApplyResult r = applyPlan(asidePlan(dir, false), provider(false));
        check(!r.ok, "a rename that stays refused fails the run");
        check(r.rolledBack, "which is rolled back", r.error);
        check(!r.overwrote, "and does not claim that a file had been replaced");
        check(mentions(r.error, "openvr_api.dll"), "the failure names the file it could not move",
              r.error);
        check(mentions(r.error, windowsText(ERROR_SHARING_VIOLATION).c_str()),
              "and says what the operating system said", r.error);
        expectAttempts("the first try and the three it was allowed", 4, 0, false);
        expectEq(readAll(runtime), "OLD-RUNTIME", "the game's runtime is where it was");
        check(!fileExists(orig), "with nothing under the new name");
    }

    {   // An uninstall's rename puts the game's runtime back over ours, which is a
        // file that is there: a replace, and it waits in the same way.
        layOutPair(dir, true);
        script({ERROR_ACCESS_DENIED}, {});
        const ApplyResult r = applyPlan(restorePlan(dir), provider(false));
        check(r.ok, "a rename over an existing file that is busy once does not fail the run",
              r.error);
        expectAttempts("one retry, through the POSIX-semantics rename", 2, 0, false);
        expectEq(readAll(runtime), "THE-GAMES-OWN-RUNTIME", "the game's runtime is back");
        check(!fileExists(orig), "and is no longer under the other name");
    }

    // The product's own patience from here on, for the real files.
    replacePatienceForTest(-1, 0);

    {   // A reader that shares DELETE has the graphics DLL open for the whole run,
        // as a real-time scanner or the indexer does. The classic rename is refused
        // for as long as it holds on (measured: Windows 11 build 26200), so the
        // engine used to fail here at once; the POSIX-semantics rename goes through
        // under it, and the reader goes on seeing the file it opened. The reader
        // never lets go, so this asserts the outcome and not how often the engine
        // tried.
        layOutPair(dir);
        realRenames();
        HANDLE reader = holdOpen(d3d11, true);
        check(reader != INVALID_HANDLE_VALUE, "a reader sharing DELETE can hold the graphics DLL open");
        const ApplyResult r = applyPlan(pairPlan(dir), provider(false));
        check(r.ok, "the pair is replaced under a reader that shares DELETE", r.error);
        expectEq(readAll(d3d11), newGraphics, "the path holds the new graphics DLL");
        expectEq(readThrough(reader), "OLD-GRAPHICS", "while the reader still sees the file it opened");
        expectEq(readAll(runtime), newRuntime, "and the runtime is replaced");
        check(!posixReplaceRefused(), "which this volume took: nothing was remembered as unsupported");
        if (reader != INVALID_HANDLE_VALUE) CloseHandle(reader);
        expectEq(listing(dir), pairListing, "with no staged file left");
    }

    {   // The same hold on the other kind of replace: the uninstall's rename of the
        // game's runtime back over ours, while a reader that shares DELETE has ours
        // open.
        layOutPair(dir, true);
        realRenames();
        HANDLE reader = holdOpen(runtime, true);
        check(reader != INVALID_HANDLE_VALUE, "a reader sharing DELETE can hold our runtime open");
        const ApplyResult r = applyPlan(restorePlan(dir), provider(false));
        check(r.ok, "the game's runtime is renamed back over ours under such a reader", r.error);
        expectEq(readAll(runtime), "THE-GAMES-OWN-RUNTIME", "the path holds the game's runtime");
        expectEq(readThrough(reader), "OLD-RUNTIME", "while the reader still sees the file it opened");
        check(!fileExists(orig), "and it is no longer under the other name");
        if (reader != INVALID_HANDLE_VALUE) CloseHandle(reader);
    }

    {   // A reader that does NOT share DELETE refuses both kinds of rename until it
        // lets go, and here it lets go while the engine is waiting: the run lands.
        // That is what the wait is for. The reader is released once the engine has
        // asked a second time, so the case waits on the engine and not on a clock
        // (the bound is only so that an engine that never asks again fails this
        // case and does not hang it), and the engine runs with the product's own
        // patience.
        layOutPair(dir);
        realRenames();
        HANDLE reader = holdOpen(d3d11, false);
        check(reader != INVALID_HANDLE_VALUE, "a reader not sharing DELETE can hold the graphics DLL open");
        std::thread letGo([reader] {
            for (int i = 0; i < 3000 && posixReplaceAttempts() < 2; ++i) Sleep(1);
            Sleep(20);
            if (reader != INVALID_HANDLE_VALUE) CloseHandle(reader);
        });
        const ApplyResult r = applyPlan(pairPlan(dir), provider(false));
        letGo.join();
        check(r.ok, "a reader that lets go while the engine waits does not fail the run", r.error);
        check(posixReplaceAttempts() >= 3,
              "after the first replace was refused at least once, and the second one asked",
              std::to_string(posixReplaceAttempts()) + " calls");
        expectEq(readAll(d3d11), newGraphics, "the graphics DLL is replaced");
        expectEq(readAll(runtime), newRuntime, "and so is the runtime");
        expectEq(listing(dir), pairListing, "with no staged file left");
    }

    replacePatienceForTest(-1, 0);
    realRenames();
}

// ---------------------------------------------------------------------------
// the mirror's generations
// ---------------------------------------------------------------------------

static void testGenerations(const std::wstring& scratch) {
    printf("\nthe mirror's generations\n");

    const std::wstring dir = joinPath(scratch, L"generations");
    removeTree(dir);
    makeTree(dir);
    const std::wstring name = L"edup.ini";
    auto gen = [&](int g) { return readAll(generationPath(dir, name, g)); };
    auto leafOfNewest = [&]() { return toUtf8(leafOf(newestGeneration(dir, name))); };
    std::wstring why;

    check(writeGenerations(dir, name, "A\r\n", true, &why), "a first copy is written", toUtf8(why));
    expectEq(gen(0), "A\r\n", "as the newest");
    check(!fileExists(generationPath(dir, name, 1)), "with nothing behind it yet");

    check(writeGenerations(dir, name, "B\r\n", true, &why), "a second copy rotates in",
          toUtf8(why));
    expectEq(gen(0), "B\r\n", "the newest is the second");
    expectEq(gen(1), "A\r\n", "and the first is kept as .1");

    check(writeGenerations(dir, name, "C\r\n", true, &why), "a third copy rotates in",
          toUtf8(why));
    expectEq(gen(0), "C\r\n", "the newest is the third");
    expectEq(gen(1), "B\r\n", "the second moved to .1");
    expectEq(gen(2), "A\r\n", "and the first to .2");

    check(writeGenerations(dir, name, "D\r\n", true, &why), "a fourth copy rotates in",
          toUtf8(why));
    expectEq(gen(0), "D\r\n", "the newest is the fourth");
    expectEq(gen(1), "C\r\n", "the third is .1");
    expectEq(gen(2), "B\r\n", "the second is .2");
    check(!fileExists(generationPath(dir, name, 3)),
          "and there is no .3: three generations, the oldest dropped");
    expectEq(listing(dir), "edup.ini, edup.ini.1, edup.ini.2",
             "nothing else is in the folder, no temporary file among it");

    // An install that changed nothing must not age the history out.
    check(writeGenerations(dir, name, "D\r\n", true, &why), "the same copy again succeeds",
          toUtf8(why));
    expectEq(gen(1), "C\r\n", "and pushes nothing down");
    expectEq(gen(2), "B\r\n", "so the oldest is still there");

    // A change made a moment ago replaces the newest and leaves the history.
    check(writeGenerations(dir, name, "E\r\n", false, &why), "a change replaces the newest in place",
          toUtf8(why));
    expectEq(gen(0), "E\r\n", "the newest is the change");
    expectEq(gen(1), "C\r\n", "and .1 is what it was");
    expectEq(gen(2), "B\r\n", "and .2");
    check(writeGenerations(dir, name, "F\r\n", false, &why), "and another",
          toUtf8(why));
    check(gen(0) == "F\r\n" && gen(1) == "C\r\n" && gen(2) == "B\r\n",
          "still one newest copy and the same two behind it: a generation per tweak would lose them");

    // Which generation a restore reads.
    expectEq(leafOfNewest(), "edup.ini", "the newest generation is the newest copy");
    DeleteFileW(generationPath(dir, name, 0).c_str());
    expectEq(leafOfNewest(), "edup.ini.1",
             "with the newest gone -- a crash between two writes -- the one behind it is read");
    writeAll(generationPath(dir, name, 0), "");
    expectEq(leafOfNewest(), "edup.ini.1", "an empty newest is passed over too");
    DeleteFileW(generationPath(dir, name, 1).c_str());
    expectEq(leafOfNewest(), "edup.ini.2", "and so is a missing .1");
    DeleteFileW(generationPath(dir, name, 2).c_str());
    check(newestGeneration(dir, name).empty(), "with nothing but an empty file there is nothing to read");
    check(generationPath(dir, name, 0) == joinPath(dir, name) &&
              generationPath(dir, name, 2) == joinPath(dir, name) + L".2",
          "and the paths are <name>, <name>.1, <name>.2");
    check(generationPath(dir + L"\\", name, 1) == joinPath(dir, name) + L".1",
          "whether or not the folder ends in a separator");

    // A rotation that cannot finish changes nothing. .2 is made read-only, so the
    // move of .1 up onto it is refused: the new copy has been written by then,
    // and it must not be in the way of a single generation.
    removeTree(dir);
    makeTree(dir);
    writeGenerations(dir, name, "P\r\n", true);
    writeGenerations(dir, name, "Q\r\n", true);
    writeGenerations(dir, name, "R\r\n", true);
    SetFileAttributesW(generationPath(dir, name, 2).c_str(), FILE_ATTRIBUTE_READONLY);
    check(!writeGenerations(dir, name, "S\r\n", true, &why),
          "a rotation that cannot move an older copy fails");
    check(gen(0) == "R\r\n" && gen(1) == "Q\r\n" && gen(2) == "P\r\n",
          "with every generation exactly as it was");
    expectEq(listing(dir), "edup.ini, edup.ini.1, edup.ini.2", "and the staged copy is gone");
    SetFileAttributesW(generationPath(dir, name, 2).c_str(), FILE_ATTRIBUTE_NORMAL);
    check(writeGenerations(dir, name, "S\r\n", true, &why),
          "and once the older copy can be moved the same write goes through", toUtf8(why));
    check(gen(0) == "S\r\n" && gen(1) == "R\r\n" && gen(2) == "Q\r\n", "as three generations");

    // The LAST step of a rotation being refused -- the newest is read-only, so the
    // new copy cannot take its place -- has already kept the copy being replaced
    // as .1. The same write tried again must not push another real copy out to
    // make room for that duplicate.
    removeTree(dir);
    makeTree(dir);
    writeGenerations(dir, name, "P\r\n", true);
    writeGenerations(dir, name, "Q\r\n", true);
    writeGenerations(dir, name, "R\r\n", true);
    SetFileAttributesW(generationPath(dir, name, 0).c_str(), FILE_ATTRIBUTE_READONLY);
    check(!writeGenerations(dir, name, "S\r\n", true, &why),
          "a write whose last step is refused fails");
    check(gen(0) == "R\r\n" && gen(1) == "R\r\n" && gen(2) == "Q\r\n",
          "leaving the newest intact, with the copy it kept and the one behind that");
    SetFileAttributesW(generationPath(dir, name, 0).c_str(), FILE_ATTRIBUTE_NORMAL);
    check(writeGenerations(dir, name, "S\r\n", true, &why),
          "and once the newest can be replaced the same write goes through", toUtf8(why));
    check(gen(0) == "S\r\n" && gen(1) == "R\r\n" && gen(2) == "Q\r\n",
          "without pushing a real copy out for the duplicate");
    expectEq(listing(dir), "edup.ini, edup.ini.1, edup.ini.2", "and no temporary file is left");

    // A folder that is not there fails cleanly.
    check(!writeGenerations(joinPath(dir, L"no-such-folder"), name, "x", true, &why),
          "a mirror folder that is not there is a failure");
}

static void testMirrorGenerations(const std::wstring& scratch) {
    printf("\nthe mirror survives what overwrote it\n");

    const std::wstring gameDir = joinPath(scratch, L"mirrorgen-game");
    const std::wstring root = joinPath(scratch, L"mirrorgen-root");
    const std::wstring mirrorDir = joinPath(root, L"mirrorgen-test");
    removeTree(gameDir);
    removeTree(root);
    makeTree(gameDir);
    const std::wstring liveIni = joinPath(gameDir, L"edup.ini");
    auto mirrored = [&](int g) { return readAll(generationPath(mirrorDir, L"edup.ini", g)); };

    const std::string tuned = "[fix]\r\nshare_exposure = 0\r\nblack_void = 0\r\n";
    const std::string defaults = "[fix]\r\nshare_exposure = 1\r\nblack_void = 1\r\n";

    // An earlier install mirrored the settings somebody tuned.
    writeAll(liveIni, tuned);
    check(updateMirror(gameDir, L"", mirrorDir).ok, "the tuned settings are mirrored");
    expectEq(mirrored(0), tuned, "as the newest copy");

    // A game update wipes the folder. The person declines the restore -- or it
    // fails -- and the install writes a fresh ini, which the mirror then takes.
    // This is the sequence that used to erase the only saved copy.
    DeleteFileW(liveIni.c_str());
    writeAll(liveIni, defaults);
    const MirrorResult afterInstall = updateMirror(gameDir, L"", mirrorDir);
    check(afterInstall.ok && !afterInstall.saved.empty(), "the fresh install is mirrored");
    expectEq(mirrored(0), defaults, "the newest copy is what the fresh install wrote");
    expectEq(mirrored(1), tuned, "and the settings it replaced are still there, as edup.ini.1");

    // The same install run again, changing nothing, ages nothing.
    check(updateMirror(gameDir, L"", mirrorDir).ok, "an install that changes nothing is mirrored");
    expectEq(mirrored(1), tuned, "without pushing the kept copy down");

    // A setting changed afterwards -- the settings window, the in-game menu --
    // replaces the newest and leaves the kept copy where it is.
    const std::string touched = defaults + "\r\n[hotkey]\r\nmenu = F8\r\n";
    writeAll(liveIni, touched);
    check(updateMirrorIni(gameDir, mirrorDir).ok, "a settings change is mirrored");
    expectEq(mirrored(0), touched, "as the newest copy");
    expectEq(mirrored(1), tuned, "and the tuned settings are still edup.ini.1");
    check(!fileExists(generationPath(mirrorDir, L"edup.ini", 2)),
          "with no generation made for the tweak");

    // The restore reads the newest.
    {
        const std::wstring wiped = joinPath(scratch, L"mirrorgen-wiped");
        removeTree(wiped);
        makeTree(wiped);
        const MirrorInfo info = readMirror(mirrorDir);
        check(info.hasIni, "the mirror offers a restore");
        std::vector<std::string> notes;
        check(restoreFromMirror(wiped, info, "vr", &notes), "and it restores");
        expectEq(readAll(joinPath(wiped, L"edup.ini")), touched, "the newest copy comes back");
    }

    // Two more installs that change the ini: three generations, the oldest gone.
    writeAll(liveIni, "[fix]\r\nshare_exposure = 2\r\n");
    check(updateMirror(gameDir, L"", mirrorDir).ok, "a later install is mirrored");
    writeAll(liveIni, "[fix]\r\nshare_exposure = 3\r\n");
    check(updateMirror(gameDir, L"", mirrorDir).ok, "and another");
    expectEq(mirrored(0), "[fix]\r\nshare_exposure = 3\r\n", "the newest is the last");
    expectEq(mirrored(1), "[fix]\r\nshare_exposure = 2\r\n", ".1 is the one before it");
    expectEq(mirrored(2), touched, ".2 is the copy from before that");
    check(!fileExists(generationPath(mirrorDir, L"edup.ini", 3)),
          "and the copy before those is dropped: three generations");

    // A restore after a crash between two writes, or a half-written newest, reads
    // the copy behind it rather than offering nothing.
    {
        DeleteFileW(generationPath(mirrorDir, L"edup.ini", 0).c_str());
        const MirrorInfo info = readMirror(mirrorDir);
        check(info.hasIni, "with the newest missing the mirror still offers a restore");
        const std::wstring wiped = joinPath(scratch, L"mirrorgen-wiped2");
        removeTree(wiped);
        makeTree(wiped);
        std::vector<std::string> notes;
        check(restoreFromMirror(wiped, info, "vr", &notes), "and restores");
        expectEq(readAll(joinPath(wiped, L"edup.ini")), "[fix]\r\nshare_exposure = 2\r\n",
                 "from the newest copy that is there");
        writeAll(generationPath(mirrorDir, L"edup.ini", 0), "");
        check(readMirror(mirrorDir).hasIni, "an empty newest does not hide the ones behind it");
    }

    // The flat profile's settings file is kept the same way.
    {
        const std::wstring flat = joinPath(gameDir, L"edup-flat.ini");
        writeAll(flat, "[fix]\r\nflat = 1\r\n");
        check(updateMirror(gameDir, L"", mirrorDir).ok, "a flat ini is mirrored");
        writeAll(flat, "[fix]\r\nflat = 2\r\n");
        check(updateMirror(gameDir, L"", mirrorDir).ok, "and again");
        expectEq(readAll(generationPath(mirrorDir, L"edup-flat.ini", 0)), "[fix]\r\nflat = 2\r\n",
                 "the flat ini's newest copy");
        expectEq(readAll(generationPath(mirrorDir, L"edup-flat.ini", 1)), "[fix]\r\nflat = 1\r\n",
                 "and the one it replaced");
    }

    // Read-only on a mirrored copy -- a launcher's verification does that to
    // files it thinks are its own -- is cleared, as the copy always did.
    {
        SetFileAttributesW(generationPath(mirrorDir, L"edup.ini", 0).c_str(),
                           FILE_ATTRIBUTE_READONLY);
        SetFileAttributesW(generationPath(mirrorDir, L"edup.ini", 2).c_str(),
                           FILE_ATTRIBUTE_READONLY);
        writeAll(liveIni, "[fix]\r\nshare_exposure = 4\r\n");
        check(updateMirror(gameDir, L"", mirrorDir).ok, "a mirror with read-only copies is updated");
        expectEq(mirrored(0), "[fix]\r\nshare_exposure = 4\r\n", "with the new newest copy");
    }

    // No temporary file is left in the mirror by any of that.
    {
        const std::string files = listing(mirrorDir);
        check(files.find("edvr-tmp") == std::string::npos, "the mirror holds no temporary file",
              files);
    }
}

// ---------------------------------------------------------------------------
// the demoted field-of-view trims, through the mirror and an install
// ---------------------------------------------------------------------------

// A value somebody tuned under the OLD name has to survive the whole road an
// update walks: mirrored outside the game folder, restored after a game update
// wiped it, and merged into the NEW shipped file by the install that follows
// (which is the only thing that moves it, edup.ini's `# moved-from:`). Run end to
// end against the real shipped file, with the shipped file's annotations taken out
// as the control.
static void testDemotedTrims(const std::wstring& root, const std::wstring& scratch) {
    printf("\nthe demoted field-of-view trims through the mirror, a restore and an install\n");

    const std::string shipped = readAll(joinPath(root, L"edup.ini"));
    if (shipped.empty()) {
        fail("read the repository's edup.ini", "not found next to the repo root");
        return;
    }
    const std::string tuned =
        "pimax-openxr/pimax-crystal-super:10, virtualdesktopxr/meta-quest-3:5";
    // Yesterday's install, as the previous version wrote it: the trims under
    // [fix], the base copy holding the shipped (empty) defaults, and the tuning
    // somebody did on top of them.
    const std::string oldBase =
        "[fix]\r\nfov_trim_vertical =\r\nfov_trim_outer =\r\nfov_trim_nasal =\r\n"
        "black_void = 1\r\n";
    const std::string oldUser =
        "[fix]\r\nfov_trim_vertical = " + tuned + "\r\n"
        "fov_trim_outer = oculus/meta-quest-3:7\r\nfov_trim_nasal =\r\n"
        "black_void = 0\r\n";

    const std::wstring gameDir = joinPath(scratch, L"trims-game");
    const std::wstring mirrorDir = joinPath(scratch, L"trims-mirror\\trims-test");
    removeTree(joinPath(scratch, L"trims-mirror"));
    layOutScratchGame(gameDir);
    makeTree(joinPath(gameDir, L"edup_install"));
    writeAll(joinPath(gameDir, L"edup.ini"), oldUser);
    writeAll(baseIniPath(gameDir), oldBase);
    check(updateMirror(gameDir, L"", mirrorDir).ok, "the old-layout settings are mirrored");
    expectEq(readAll(joinPath(mirrorDir, L"edup.ini")), oldUser,
             "the mirror keeps them verbatim, under their old names");

    // Ran twice: once with the shipped file, once with its annotations removed.
    std::string unannotated = shipped;
    for (const char* key : {"vertical", "outer", "nasal"}) {
        const std::string line = std::string("# moved-from: fix.fov_trim_") + key;
        const size_t at = unannotated.find(line);
        if (at != std::string::npos) unannotated.replace(at, line.size(), "# (annotation removed)");
    }
    check(unannotated != shipped && unannotated.find("moved-from: fix.fov_trim_") == std::string::npos,
          "the control's ini really lost its three annotations");

    struct Road { const char* name; const std::string* nextIni; bool annotated; };
    const Road roads[] = {{"shipped edup.ini", &shipped, true},
                          {"control, annotations removed", &unannotated, false}};
    for (const Road& road : roads) {
        const std::string label = std::string(road.annotated ? "" : "control: ") +
                                  (road.annotated ? "" : "without the annotation, ");
        // A game update wipes the folder; only the mirror is left. The restore
        // puts the old ini and its base back, and the install that follows
        // merges them into the new file (a plan, and then the real apply).
        const std::wstring wiped = joinPath(scratch, road.annotated ? L"trims-wiped" : L"trims-wiped-control");
        layOutScratchGame(wiped);
        const MirrorInfo info = readMirror(mirrorDir);
        std::vector<std::string> notes;
        check(restoreFromMirror(wiped, info, "vr", &notes), (label + "the restore succeeds").c_str());
        expectEq(readAll(joinPath(wiped, L"edup.ini")), oldUser,
                 (label + "the restored ini is the old layout, verbatim").c_str());
        expectEq(readAll(baseIniPath(wiped)), oldBase,
                 (label + "and its base copy comes back beside it").c_str());

        Survey s = scratchSurvey(wiped);
        s.iniPresent = true;
        s.iniText = readAll(joinPath(wiped, L"edup.ini"));
        s.baseIniText = readAll(baseIniPath(wiped));
        const PayloadInfo payload = testPayload(*road.nextIni);
        const Plan plan = planInstall(s, testOptions(), payload);
        const std::string planned = plannedIni(plan);
        check(!planned.empty(), (label + "the install plans to write an ini").c_str());
        const ApplyResult applied = applyPlan(plan, provider(false));
        check(applied.ok, (label + "the install applies").c_str(), applied.error);
        const std::string installed = readAll(joinPath(wiped, L"edup.ini"));
        expectEq(installed, planned, (label + "and writes what it planned").c_str());

        expectEq(iniValue(installed, "fix.black_void"), "0",
                 (label + "another tuned value lands too (the merge ran)").c_str());
        if (road.annotated) {
            expectEq(iniValue(installed, "experimental.fov_trim_vertical", "<absent>"), tuned,
                     "the tuned trim list is under [experimental] after the install");
            expectEq(iniValue(installed, "experimental.fov_trim_outer", "<absent>"),
                     "oculus/meta-quest-3:7", "and so is the single entry");
            expectEq(iniValue(installed, "experimental.fov_trim_nasal", "<absent>"), "",
                     "the one left empty is still empty there");
            for (const char* key : {"fix.fov_trim_vertical", "fix.fov_trim_outer", "fix.fov_trim_nasal"}) {
                expectEq(iniValue(installed, key, "<absent>"), "<absent>",
                         (std::string("nothing is left under ") + key).c_str());
            }
            check(plan.merge.followed.size() >= 3, "the install's report says the trims followed");
        } else {
            check(iniValue(installed, "experimental.fov_trim_vertical", "<absent>") != tuned,
                  "control: the tuned trim list does NOT reach [experimental] without the annotation");
            expectEq(iniValue(installed, "fix.fov_trim_vertical", "<absent>"), tuned,
                     "control: it is carried under the old name, where nothing reads it");
        }
    }
}

// ---------------------------------------------------------------------------
// the flat edition's settings file, on real files
// ---------------------------------------------------------------------------

static void layOutFlatGame(const std::wstring& dir) {
    removeTree(dir);
    makeTree(dir);
    writeAll(joinPath(dir, L"EliteDangerous64.exe"), "not really the game");
}

// The file the flat runtime reads (config.cpp): edup-flat.ini first, edup.ini only
// while there is none.
static std::wstring flatRuntimeReads(const std::wstring& dir) {
    const std::wstring flat = joinPath(dir, L"edup-flat.ini");
    return fileExists(flat) ? flat : joinPath(dir, L"edup.ini");
}

// A survey of a scratch folder as a later run would take it -- what is on disk --
// with the facts that depend on the machine (is Elite running, which revision the
// executable is) fixed by the case.
static Survey diskSurvey(const std::wstring& dir) {
    Survey s = baseSurvey(dir);
    s.haveOpenvrDir = false;
    const std::wstring graphics = joinPath(dir, L"d3d11.dll");
    s.d3d11 = fileExists(graphics) ? fakeDll(DllKind::Edvr, graphics, sha256File(graphics))
                                   : fakeDll(DllKind::Absent, graphics, "");
    const std::wstring ini = joinPath(dir, L"edup.ini");
    const std::wstring flatIni = joinPath(dir, L"edup-flat.ini");
    s.iniPresent = fileExists(ini);
    if (s.iniPresent) s.iniText = readAll(ini);
    s.flatIniPresent = fileExists(flatIni);
    if (s.flatIniPresent) s.flatIniText = readAll(flatIni);
    s.baseIniText = readAll(baseIniPath(dir));
    s.flatBaseIniText = readAll(flatBaseIniPath(dir));
    s.state = readState(dir);
    const std::wstring descriptor = joinPath(dir, L"edup_profile.ini");
    s.descriptorPresent = fileExists(descriptor);
    if (s.descriptorPresent) s.descriptorSha = sha256File(descriptor);
    return s;
}

static void testFlatSettingsFiles(const std::wstring& scratch) {
    printf("\nthe flat edition's settings file, on real files\n");
    const PayloadInfo flatOld = flatPayloadFor(kFlatTemplate);
    const PayloadInfo flatNew = flatPayloadFor(kFlatTemplateNewer);
    // The flat payload has no VR runtime, so its cases ask for scope flat (the default, both, refuses it).
    Options options = testOptions();
    options.scope = "flat";
    auto gameAt = [](const std::wstring& dir) {
        GameInstall game;
        game.dir = dir;
        game.source = L"Test";
        game.product = L"elite-dangerous-odyssey-64";
        game.odyssey = true;
        return game;
    };

    {   // The survey reads both files, each as itself.
        const std::wstring dir = joinPath(scratch, L"flatset-survey");
        layOutFlatGame(dir);
        writeAll(joinPath(dir, L"edup.ini"), kSharedIni);
        writeAll(joinPath(dir, L"edup-flat.ini"), kFlatOwnIni);
        const Survey both = surveyTarget(gameAt(dir));
        check(both.iniPresent && both.iniText == kSharedIni, "the survey reads edup.ini as itself");
        check(both.flatIniPresent && both.flatIniText == kFlatOwnIni,
              "and edup-flat.ini as itself");
        check(hasSettingsFor(both, "vr") && hasSettingsFor(both, "flat"),
              "each edition finds its settings");

        DeleteFileW(joinPath(dir, L"edup-flat.ini").c_str());
        const Survey legacy = surveyTarget(gameAt(dir));
        check(legacy.iniPresent && !legacy.flatIniPresent && legacy.flatIniText.empty(),
              "a folder from before edup-flat.ini has only the shared file");
        check(hasSettingsFor(legacy, "vr") && hasSettingsFor(legacy, "flat"),
              "which both editions read");

        DeleteFileW(joinPath(dir, L"edup.ini").c_str());
        writeAll(joinPath(dir, L"edup-flat.ini"), kFlatOwnIni);
        const Survey flatOnly = surveyTarget(gameAt(dir));
        check(!flatOnly.iniPresent && flatOnly.flatIniPresent, "a flat-only folder is read as one");
        check(!hasSettingsFor(flatOnly, "vr") && hasSettingsFor(flatOnly, "flat"),
              "and has settings for the flat edition alone");

        DeleteFileW(joinPath(dir, L"edup-flat.ini").c_str());
        const Survey empty = surveyTarget(gameAt(dir));
        check(!hasSettingsFor(empty, "vr") && !hasSettingsFor(empty, "flat"),
              "an empty folder has settings for neither");
    }

    {   // A legacy shared-INI flat install, end to end: survey, plan, apply, and a
        // later update and uninstall. The flat runtime read edup.ini until now;
        // from here on it reads edup-flat.ini, and edup.ini -- the VR profile's --
        // is byte for byte what it was throughout.
        const std::wstring dir = joinPath(scratch, L"flatset-legacy");
        layOutFlatGame(dir);
        writeAll(joinPath(dir, L"edup.ini"), kSharedIni);
        Survey s = surveyTarget(gameAt(dir));
        s.eliteKind = EliteExeKind::OdysseyQualified;
        s.gameRunningHere = s.gameRunningElsewhere = s.gameRunStateUnknown = false;
        const Plan plan = planInstall(s, options, flatOld);
        check(!plan.blocked, "a flat install over a legacy shared edup.ini plans",
              plan.problems.empty() ? std::string() : plan.problems.front());
        const ApplyResult result = applyPlan(plan, flatProvider());
        check(result.ok, "and applies", result.error);
        expectEq(readAll(joinPath(dir, L"edup.ini")), kSharedIni,
                 "edup.ini is exactly as the VR profile left it");
        const std::string flatText = readAll(joinPath(dir, L"edup-flat.ini"));
        expectEq(iniValue(flatText, "fix.temporal_aa"), "dlaa",
                 "edup-flat.ini carries the setting the flat runtime was reading");
        check(flatRuntimeReads(dir) == joinPath(dir, L"edup-flat.ini"),
              "and it is the file the flat runtime reads from now on");
        const InstallState state = readState(dir);
        check(state.present && state.profile == "flat", "the record says flat");
        check(state.iniSha == sha256Bytes(flatText.data(), flatText.size()),
              "and holds the hash of edup-flat.ini, the file that was written");
        expectEq(readAll(flatBaseIniPath(dir)), kFlatTemplate,
                 "the kept base is the flat edition's shipped file, in edup-flat.ini.base");

        // A later update, with defaults that moved: the flat file merges.
        Options second = options;
        second.backupStamp = L"20260827-121500";
        const Plan update = planInstall(diskSurvey(dir), second, flatNew);
        check(!update.blocked && !touchesLive(update, dir, L"edup.ini"),
              "a later flat update plans without touching edup.ini");
        check(applyPlan(update, flatProvider()).ok, "and applies");
        expectEq(readAll(joinPath(dir, L"edup.ini")), kSharedIni, "edup.ini is still exactly as it was");
        const std::string updated = readAll(joinPath(dir, L"edup-flat.ini"));
        expectEq(iniValue(updated, "fix.render_sharpness"), "0", "the flat file took the new setting");
        expectEq(iniValue(updated, "fix.temporal_aa"), "dlaa", "and kept the one it carried over");
        expectEq(readAll(joinPath(dir, L"edup_backup\\20260827-121500\\edup-flat.ini")), flatText,
                 "with the flat file as it was in the backup folder");
        check(!fileExists(joinPath(dir, L"edup_backup\\20260827-121500\\edup.ini")),
              "and no copy of edup.ini, which nothing replaced");

        // The uninstall, asked to remove settings, removes the flat edition's.
        Options gone = options;
        gone.backupStamp = L"20260827-123000";
        gone.removeSettings = true;
        const ApplyResult removed = applyPlan(planUninstall(diskSurvey(dir), gone), flatProvider());
        check(removed.ok, "the flat uninstall applies", removed.error);
        check(!fileExists(joinPath(dir, L"edup-flat.ini")), "edup-flat.ini goes with the flat edition");
        expectEq(readAll(joinPath(dir, L"edup_backup\\20260827-123000\\edup-flat.ini")), updated,
                 "after a copy of it went to the backup folder");
        expectEq(readAll(joinPath(dir, L"edup.ini")), kSharedIni,
                 "and edup.ini, which is the VR profile's, is left exactly as it was");
        check(!fileExists(joinPath(dir, L"d3d11.dll")), "the rest of the flat edition is gone too");
    }

    {   // Two deliberately different files, end to end: the flat install merges the
        // flat file, and replacing settings replaces that one and only that one.
        const std::wstring dir = joinPath(scratch, L"flatset-two");
        layOutFlatGame(dir);
        writeAll(joinPath(dir, L"edup.ini"), kSharedIni);
        writeAll(joinPath(dir, L"edup-flat.ini"), kFlatOwnIni);
        const Plan plan = planInstall(diskSurvey(dir), options, flatOld);
        check(!plan.blocked && applyPlan(plan, flatProvider()).ok,
              "a flat install over two different files applies");
        expectEq(readAll(joinPath(dir, L"edup.ini")), kSharedIni, "edup.ini is byte for byte the same");
        const std::string merged = readAll(joinPath(dir, L"edup-flat.ini"));
        expectEq(iniValue(merged, "fix.temporal_aa"), "fsr", "the flat file keeps its own setting");
        expectEq(iniValue(merged, "hotkey.menu", "<absent>"), "<absent>",
                 "and takes nothing from edup.ini");

        Options fresh = options;
        fresh.backupStamp = L"20260827-124500";
        fresh.keepSettings = false;
        check(applyPlan(planInstall(diskSurvey(dir), fresh, flatOld), flatProvider()).ok,
              "asked for fresh defaults, the run applies");
        expectEq(iniValue(readAll(joinPath(dir, L"edup-flat.ini")), "fix.temporal_aa"), "off",
                 "the flat file has the shipped defaults");
        expectEq(readAll(joinPath(dir, L"edup_backup\\20260827-124500\\edup-flat.ini")), merged,
                 "with what it held in the backup folder");
        expectEq(readAll(joinPath(dir, L"edup.ini")), kSharedIni, "and edup.ini is still untouched");
    }

    {   // The VR edition beside a flat profile's file: it updates edup.ini and the
        // flat file is exactly what it was.
        const std::wstring dir = joinPath(scratch, L"flatset-vr");
        layOutScratchGame(dir);
        writeAll(joinPath(dir, L"edup.ini"), kBaseIni);
        writeAll(joinPath(dir, L"edup-flat.ini"), kFlatOwnIni);
        Survey s = scratchSurvey(dir);
        s.iniPresent = true;
        s.iniText = readAll(joinPath(dir, L"edup.ini"));
        s.flatIniPresent = true;
        s.flatIniText = readAll(joinPath(dir, L"edup-flat.ini"));
        Options vrOnly = options;
        vrOnly.scope = "vr";
        const ApplyResult result = applyPlan(planInstall(s, vrOnly, testPayload(kNextIni)), provider(false));
        check(result.ok, "a VR install beside a flat profile's file applies", result.error);
        expectEq(iniValue(readAll(joinPath(dir, L"edup.ini")), "fix.sun_glare"), "vivid",
                 "the VR file took the new setting");
        expectEq(readAll(joinPath(dir, L"edup-flat.ini")), kFlatOwnIni,
                 "and the flat file is byte for byte the same");
    }
}

// The settings window: it reads and writes the file its edition's runtime reads.
static void testFlatSettingsWindow(const std::wstring& root, const std::wstring& scratch) {
    printf("\nthe settings window and the flat edition's file\n");
    const std::string shipped = readAll(joinPath(root, L"edup.ini"));
    if (shipped.empty()) {
        fail("read the repository edup.ini", "not found");
        return;
    }
    // Rows by dotted key ("fix.ui_quality"), so a key in two sections is never mistaken for another.
    auto rowFor = [](const SettingsModel& model, const char* key) {
        for (size_t i = 0; i < model.rows().size(); ++i) {
            const SettingDef* def = model.rows()[i].def;
            if (std::string(def->section) + "." + def->key == key) return i;
        }
        return static_cast<size_t>(-1);
    };
    // The flat view shows the keys the flat profile reads (flat_profile_keys.h): fix.ui_quality is one of them, and
    // fix.black_void is a VR-only row it refuses. The shipped edup.ini carries ui_quality = 100.
    const std::string flatOwn = "[fix]\r\nui_quality = 0\r\n";

    {   // Two files: the flat model shows the flat file's value and writes only
        // there; the VR model beside it does the reverse.
        const std::wstring dir = joinPath(scratch, L"flatset-window-two");
        removeTree(dir);
        makeTree(dir);
        writeAll(joinPath(dir, L"edup.ini"), shipped);
        writeAll(joinPath(dir, L"edup-flat.ini"), flatOwn);

        SettingsModel flat;
        flat.load(dir, "flat");
        const size_t toggle = rowFor(flat, "fix.ui_quality");
        if (toggle == static_cast<size_t>(-1)) {
            fail("find the setting to exercise", "fix.ui_quality is not exposed");
            return;
        }
        check(flat.iniPath() == joinPath(dir, L"edup-flat.ini"), "the flat window's file is edup-flat.ini");
        expectEq(flat.rows()[toggle].value, "0", "it shows the flat file's value, not edup.ini's");
        check(flat.set(toggle, "1"), "a change in the flat window is written", flat.lastError());
        expectEq(iniValue(readAll(joinPath(dir, L"edup-flat.ini")), "fix.ui_quality"), "1",
                 "to edup-flat.ini");
        expectEq(readAll(joinPath(dir, L"edup.ini")), shipped, "and edup.ini is byte for byte the same");
        const std::wstring backups = joinPath(dir, L"edup_backup");
        const std::wstring stamp = firstSubdirLike(backups, L"settings-*");
        check(!stamp.empty() && readAll(joinPath(joinPath(backups, stamp), L"edup-flat.ini")) == flatOwn,
              "with the flat file as it was in the settings backup");

        SettingsModel vr;
        vr.load(dir);
        check(vr.iniPath() == joinPath(dir, L"edup.ini"), "the VR window's file is edup.ini");
        const std::string flatAfter = readAll(joinPath(dir, L"edup-flat.ini"));
        check(vr.set(rowFor(vr, "fix.black_void"), "0"), "a change in the VR window is written", vr.lastError());
        expectEq(iniValue(readAll(joinPath(dir, L"edup.ini")), "fix.black_void"), "0", "to edup.ini");
        expectEq(readAll(joinPath(dir, L"edup-flat.ini")), flatAfter,
                 "and edup-flat.ini is exactly what the flat window left");
    }

    {   // A legacy folder: only the shared edup.ini. The flat window shows what the
        // flat runtime is reading, and the first change starts edup-flat.ini from
        // it, leaving edup.ini as it is.
        const std::wstring dir = joinPath(scratch, L"flatset-window-legacy");
        removeTree(dir);
        makeTree(dir);
        writeAll(joinPath(dir, L"edup.ini"), shipped);
        SettingsModel flat;
        flat.load(dir, "flat");
        const size_t toggle = rowFor(flat, "fix.ui_quality");
        if (toggle == static_cast<size_t>(-1)) {
            fail("find the setting to exercise", "fix.ui_quality is not exposed");
            return;
        }
        expectEq(flat.rows()[toggle].value, iniValue(shipped, "fix.ui_quality"),
                 "with no edup-flat.ini yet the window shows the shared file's value");
        check(flat.set(toggle, "0"), "the first change succeeds", flat.lastError());
        check(fileExists(joinPath(dir, L"edup-flat.ini")), "and starts edup-flat.ini");
        const std::string started = readAll(joinPath(dir, L"edup-flat.ini"));
        expectEq(iniValue(started, "fix.ui_quality"), "0", "with the change in it");
        check(started.find("ui_quality = 0") != std::string::npos,
              "and the shared file's line is changed in place, in the new file");
        expectEq(readAll(joinPath(dir, L"edup.ini")), shipped, "while edup.ini is exactly as it was");
        check(firstSubdirLike(joinPath(dir, L"edup_backup"), L"settings-*").empty(),
              "a file that did not exist has nothing to back up");
        check(flat.set(toggle, "1"), "the next change succeeds too", flat.lastError());
        expectEq(iniValue(readAll(joinPath(dir, L"edup-flat.ini")), "fix.ui_quality"), "1",
                 "and lands in the flat file");
        expectEq(readAll(joinPath(dir, L"edup.ini")), shipped, "with edup.ini untouched again");
    }

    {   // Nothing at all: the window says which file is missing.
        const std::wstring dir = joinPath(scratch, L"flatset-window-none");
        removeTree(dir);
        makeTree(dir);
        SettingsModel flat;
        flat.load(dir, "flat");
        const size_t toggle = rowFor(flat, "fix.ui_quality");
        if (toggle == static_cast<size_t>(-1)) return;
        check(!flat.set(toggle, "0"), "a change with no settings file anywhere fails");
        check(flat.lastError().find("edup-flat.ini is not there yet") != std::string::npos,
              "and names edup-flat.ini, the file that is missing", flat.lastError());
        check(!fileExists(joinPath(dir, L"edup-flat.ini")) && !fileExists(joinPath(dir, L"edup.ini")),
              "without creating either");
    }

    {   // Which rows each view shows: the flat view offers the keys the flat runtime reads and nothing that only the VR
        // runtime reads; the VR view offers the VR-only row.
        const std::wstring dir = joinPath(scratch, L"flatset-window-rows");
        removeTree(dir);
        makeTree(dir);
        writeAll(joinPath(dir, L"edup.ini"), shipped);
        SettingsModel flat;
        flat.load(dir, "flat");
        SettingsModel vr;
        vr.load(dir, "vr");
        check(rowFor(flat, "fix.ui_quality") != static_cast<size_t>(-1), "the flat view shows fix.ui_quality");
        check(rowFor(flat, "fix.temporal_aa") != static_cast<size_t>(-1), "the flat view shows fix.temporal_aa");
        check(rowFor(flat, "visual.intro_video") != static_cast<size_t>(-1), "the flat view shows visual.intro_video (skip works in flat)");
        check(rowFor(flat, "visual.star_glow") != static_cast<size_t>(-1), "the flat view shows visual.star_glow (the flat edition's Visual tab)");
        check(rowFor(flat, "fix.black_void") == static_cast<size_t>(-1), "a VR-only row is hidden under Flat");
        check(rowFor(vr, "visual.intro_video") != static_cast<size_t>(-1), "and the VR view shows visual.intro_video");
        check(rowFor(vr, "fix.black_void") != static_cast<size_t>(-1), "and shown under VR");
        check(rowFor(vr, "fix.ui_quality") != static_cast<size_t>(-1), "and VR shows the rows flat shows");
    }

    {   // A file from before the movie setting moved to [visual]: the window reads it the way the runtime does, through the moved-from map
        // (settings.cpp kMovedSettings, generated from edup.ini), in both views.
        const std::wstring dir = joinPath(scratch, L"flatset-window-moved");
        removeTree(dir);
        makeTree(dir);
        writeAll(joinPath(dir, L"edup.ini"), "[fix]\r\nintro_video = skip\r\n");
        for (const char* profile : {"vr", "flat"}) {
            SettingsModel model;
            model.load(dir, profile);
            const size_t row = rowFor(model, "visual.intro_video");
            check(row != static_cast<size_t>(-1), (std::string("the ") + profile + " view shows visual.intro_video for an old-layout file").c_str());
            if (row != static_cast<size_t>(-1))
                expectEq(model.rows()[row].value, "skip", (std::string("the ") + profile + " view reads the old [fix] intro_video as the movie setting").c_str());
        }
    }
}

// ---------------------------------------------------------------------------
// the mirror, when only the flat edition's settings were saved
//
// A flat install (or a menu edit under one) mirrors edup-flat.ini alone, and
// after a game update wipes the folder that file is all there is to recover. The
// offer, and the copy back, used to look for edup.ini and pass by a mirror that
// held only this one; a flat copy that failed was ignored, and the restore could
// report success after putting back only the shared file.
// ---------------------------------------------------------------------------

static bool noteHas(const std::vector<std::string>& notes, const char* needle) {
    for (const std::string& note : notes)
        if (note.find(needle) != std::string::npos) return true;
    return false;
}

static void testFlatMirror(const std::wstring& scratch) {
    printf("\nthe mirror, when only the flat edition's settings were saved\n");

    // A fresh flat install on real files, the one this mirrors: edup-flat.ini, the
    // record and the base, and no edup.ini anywhere.
    const std::wstring dir = joinPath(scratch, L"flatmirror-game");
    layOutFlatGame(dir);
    const PayloadInfo flat = flatPayloadFor(kFlatTemplate);
    Options flatOptions = testOptions();
    flatOptions.scope = "flat";   // the flat payload has no VR runtime; the default scope, both, refuses it
    const Plan plan = planInstall(diskSurvey(dir), flatOptions, flat);
    check(!plan.blocked && applyPlan(plan, flatProvider()).ok,
          "a fresh flat install, the one this test mirrors, applies");
    check(fileExists(joinPath(dir, L"edup-flat.ini")) && !fileExists(joinPath(dir, L"edup.ini")),
          "it leaves edup-flat.ini and no edup.ini");

    const std::wstring root = joinPath(scratch, L"flatmirror-root");
    removeTree(root);
    const std::wstring mirrorDir = joinPath(root, L"flatmirror-test");
    const MirrorResult saved = updateMirror(dir, plan.backupDir, mirrorDir);
    check(saved.ok && !saved.saved.empty() && saved.saved.front() == "edup-flat.ini",
          "updateMirror saves the flat settings");
    check(!fileExists(joinPath(mirrorDir, L"edup.ini")), "and there is no edup.ini in the mirror");
    const std::string mirroredFlat = readAll(joinPath(mirrorDir, L"edup-flat.ini"));
    expectEq(mirroredFlat, readAll(joinPath(dir, L"edup-flat.ini")), "the mirrored copy matches");

    const MirrorInfo info = readMirror(mirrorDir);
    check(!info.hasIni && info.hasFlatIni, "readMirror sees the flat settings alone");
    check(!info.savedUtc.empty(), "and it says when they were saved");
    // The flat install writes its own merge base, and the mirror keeps it beside the record (P3-4).
    check(info.hasState && !info.hasBaseIni && info.hasFlatBaseIni,
          "with the record and the flat base beside them, and no edup.ini base");

    {   // The offer, asked as both installers ask it: each file the scope installs that the folder lacks and the mirror holds.
        const std::wstring wipedDir = joinPath(scratch, L"flatmirror-wiped");
        layOutFlatGame(wipedDir);
        check(settingsToRestore(wipedDir, info, "flat") == std::vector<std::string>{"edup-flat.ini"},
              "a wiped flat folder is offered a mirror that holds only edup-flat.ini, and names that file");
        check(settingsToRestore(wipedDir, info, "both") == std::vector<std::string>{"edup-flat.ini"},
              "a both install of it is offered the same file: edup.ini is not in the mirror");
        check(settingsToRestore(wipedDir, info, "vr").empty(),
              "a VR install of it is not: the VR scope installs no edup-flat.ini");
        check(settingsToRestore(dir, info, "flat").empty(),
              "a folder that still has its settings is offered nothing");

        writeAll(joinPath(wipedDir, L"edup.ini"), kSharedIni);
        check(settingsToRestore(wipedDir, info, "flat") == std::vector<std::string>{"edup-flat.ini"},
              "a flat scope is offered edup-flat.ini even with the shared edup.ini there: its own file is what is missing");

        const MirrorInfo none;
        check(settingsToRestore(wipedDir, none, "flat").empty() && settingsToRestore(wipedDir, none, "vr").empty() &&
                  settingsToRestore(wipedDir, none, "both").empty(),
              "an empty mirror is offered to nobody");
        MirrorInfo vrOnly;
        vrOnly.hasIni = true;
        const std::wstring bareDir = joinPath(scratch, L"flatmirror-bare");
        removeTree(bareDir);
        makeTree(bareDir);
        check(settingsToRestore(bareDir, vrOnly, "vr") == std::vector<std::string>{"edup.ini"},
              "a mirror of edup.ini is offered to a VR install");
        check(settingsToRestore(bareDir, vrOnly, "flat").empty(),
              "and not to a flat one, whose own file the mirror does not hold");
    }

    {   // The copy, with the flat file alone in the mirror, and the flat base beside it.
        const std::wstring wipedDir = joinPath(scratch, L"flatmirror-restore");
        removeTree(wipedDir);
        makeTree(wipedDir);
        std::vector<std::string> notes;
        check(restoreFromMirror(wipedDir, info, "flat", &notes), "a flat-only mirror is restored");
        expectEq(readAll(joinPath(wipedDir, L"edup-flat.ini")), mirroredFlat,
                 "edup-flat.ini comes back byte for byte");
        check(!fileExists(joinPath(wipedDir, L"edup.ini")), "and no edup.ini is made up");
        check(noteHas(notes, "Restored edup-flat.ini"), "the notes say what was restored");
        check(fileExists(joinPath(wipedDir, L"edup_install\\state.ini")), "with the record");
        check(fileExists(flatBaseIniPath(wipedDir)) && !fileExists(baseIniPath(wipedDir)),
              "and the flat base comes back to edup_install\\edup-flat.ini.base, and no edup.ini base is made up");
    }

    {   // A present settings file is never restored over: the flat file is the one the folder lacks, the shared one is its own.
        const std::wstring keepDir = joinPath(scratch, L"flatmirror-keep");
        removeTree(keepDir);
        makeTree(keepDir);
        writeAll(joinPath(keepDir, L"edup-flat.ini"), "[keep]\r\nthis = 1\r\n");
        std::vector<std::string> notes;
        check(!restoreFromMirror(keepDir, info, "flat", &notes),
              "a folder whose flat file is present has nothing for a flat restore to do");
        expectEq(readAll(joinPath(keepDir, L"edup-flat.ini")), "[keep]\r\nthis = 1\r\n",
                 "and its edup-flat.ini is left exactly as it was");
    }

    {   // A flat copy that fails is a restore that failed: with a directory where the
        // file has to go, nothing can replace it.
        const std::wstring blocked = joinPath(scratch, L"flatmirror-blocked");
        removeTree(blocked);
        makeTree(joinPath(blocked, L"edup-flat.ini"));
        std::vector<std::string> notes;
        check(!restoreFromMirror(blocked, info, "flat", &notes), "a failed flat copy fails a flat-only restore");
        check(noteHas(notes, "Could not restore edup-flat.ini"), "and the notes say which file it was");
        check(!fileExists(joinPath(blocked, L"edup_install\\state.ini")),
              "nothing else of a mirror whose settings did not come back is put into the folder");
    }

    // A mirror holding both files, made by hand: the shared file and the flat one.
    const std::wstring bothDir = joinPath(root, L"both-mirror");
    makeTree(bothDir);
    writeAll(joinPath(bothDir, L"edup.ini"), kSharedIni);
    writeAll(joinPath(bothDir, L"edup-flat.ini"), kFlatOwnIni);
    writeAll(joinPath(bothDir, L"state.ini"), "[edvr]\r\nversion = 1\r\n");
    const MirrorInfo both = readMirror(bothDir);
    check(both.hasIni && both.hasFlatIni, "a mirror can hold both files");

    {
        const std::wstring wipedDir = joinPath(scratch, L"flatmirror-both");
        removeTree(wipedDir);
        makeTree(wipedDir);
        std::vector<std::string> notes;
        check(restoreFromMirror(wipedDir, both, "both", &notes), "a mirror of both files restores");
        expectEq(readAll(joinPath(wipedDir, L"edup.ini")), kSharedIni, "edup.ini comes back");
        expectEq(readAll(joinPath(wipedDir, L"edup-flat.ini")), kFlatOwnIni, "and edup-flat.ini");
    }

    {   // The shared file's success must not hide the flat file's failure.
        const std::wstring blocked = joinPath(scratch, L"flatmirror-flatblocked");
        removeTree(blocked);
        makeTree(joinPath(blocked, L"edup-flat.ini"));
        std::vector<std::string> notes;
        check(!restoreFromMirror(blocked, both, "both", &notes),
              "edup.ini restored and edup-flat.ini not is not a successful restore");
        expectEq(readAll(joinPath(blocked, L"edup.ini")), kSharedIni, "the shared file did come back");
        check(noteHas(notes, "Restored edup.ini") && noteHas(notes, "Could not restore edup-flat.ini"),
              "and the notes name both the one that did and the one that did not");
        check(fileExists(joinPath(blocked, L"edup_install\\state.ini")),
              "the record is restored, since some settings came back");
    }

    {   // And the other way round.
        const std::wstring blocked = joinPath(scratch, L"flatmirror-sharedblocked");
        removeTree(blocked);
        makeTree(joinPath(blocked, L"edup.ini"));
        std::vector<std::string> notes;
        check(!restoreFromMirror(blocked, both, "both", &notes),
              "edup-flat.ini restored and edup.ini not is not a successful restore either");
        expectEq(readAll(joinPath(blocked, L"edup-flat.ini")), kFlatOwnIni, "the flat file did come back");
        check(noteHas(notes, "Could not restore edup.ini"), "and the notes say edup.ini did not");
    }

    {   // A both install's two merge bases go to the mirror and come back, each to its own name, in one restore.
        const std::wstring basesGame = joinPath(scratch, L"bases-game");
        removeTree(basesGame);
        makeTree(joinPath(basesGame, L"edup_install"));
        writeAll(joinPath(basesGame, L"edup.ini"), kSharedIni);
        writeAll(joinPath(basesGame, L"edup-flat.ini"), kFlatOwnIni);
        writeAll(joinPath(basesGame, L"edup_install\\edup.ini.base"), "[base]\r\nshared = 1\r\n");
        writeAll(joinPath(basesGame, L"edup_install\\edup-flat.ini.base"), "[base]\r\nflat = 1\r\n");
        writeAll(joinPath(basesGame, L"edup_install\\state.ini"), "[edvr]\r\nversion = 1\r\n");
        const std::wstring basesMirror = joinPath(root, L"bases-mirror");
        check(updateMirror(basesGame, L"", basesMirror).ok, "the both install's bases are mirrored");
        check(fileExists(joinPath(basesMirror, L"edup.ini.base")) && fileExists(joinPath(basesMirror, L"edup-flat.ini.base")),
              "both bases are in the mirror");
        const MirrorInfo basesInfo = readMirror(basesMirror);
        check(basesInfo.hasBaseIni && basesInfo.hasFlatBaseIni, "readMirror sees both bases");

        const std::wstring wipedDir = joinPath(scratch, L"bases-wiped");
        removeTree(wipedDir);
        makeTree(wipedDir);
        std::vector<std::string> notes;
        check(restoreFromMirror(wipedDir, basesInfo, "both", &notes), "a both restore of the bases succeeds");
        expectEq(readAll(baseIniPath(wipedDir)), "[base]\r\nshared = 1\r\n", "edup.ini.base comes back");
        expectEq(readAll(flatBaseIniPath(wipedDir)), "[base]\r\nflat = 1\r\n", "and edup-flat.ini.base");

        // A folder missing only edup.ini, with its record and both bases present: the mirror's older copies of those are not put over
        // the current ones; only the missing settings file comes back.
        const std::wstring partialDir = joinPath(scratch, L"bases-partial");
        removeTree(partialDir);
        makeTree(joinPath(partialDir, L"edup_install"));
        writeAll(joinPath(partialDir, L"edup-flat.ini"), kFlatOwnIni);
        writeAll(joinPath(partialDir, L"edup_install\\edup.ini.base"), "[base]\r\ncurrent = 1\r\n");
        writeAll(joinPath(partialDir, L"edup_install\\edup-flat.ini.base"), "[base]\r\ncurrent flat = 1\r\n");
        writeAll(joinPath(partialDir, L"edup_install\\state.ini"), "[edvr]\r\nversion = current\r\n");
        std::vector<std::string> partialNotes;
        check(restoreFromMirror(partialDir, basesInfo, "both", &partialNotes),
              "a both restore into a folder missing only edup.ini succeeds");
        expectEq(readAll(joinPath(partialDir, L"edup.ini")), kSharedIni, "edup.ini comes back");
        expectEq(readAll(statePath(partialDir)), "[edvr]\r\nversion = current\r\n", "a present state.ini is kept byte for byte");
        expectEq(readAll(baseIniPath(partialDir)), "[base]\r\ncurrent = 1\r\n", "a present edup.ini.base is kept byte for byte");
        expectEq(readAll(flatBaseIniPath(partialDir)), "[base]\r\ncurrent flat = 1\r\n", "a present edup-flat.ini.base is kept byte for byte");
        expectEq(readAll(joinPath(partialDir, L"edup-flat.ini")), kFlatOwnIni, "and the present edup-flat.ini is untouched");
    }
}

// ---------------------------------------------------------------------------
// reading a DLL to find out whose it is
// ---------------------------------------------------------------------------

static void testProbe(const std::wstring& scratch) {
    printf("\nreading DLLs\n");

    wchar_t system[MAX_PATH]{};
    GetSystemDirectoryW(system, MAX_PATH);
    const DllInfo d3d11 = probeDll(joinPath(system, L"d3d11.dll"));
    check(d3d11.kind == DllKind::D3d11Provider,
          "Windows' own d3d11.dll reads as a d3d11 provider");
    check(d3d11.is64, "and as 64-bit");
    check(!d3d11.hasEdvrExports, "and not as ours");
    check(d3d11.sha256.size() == 64, "its hash is computed");

    const DllInfo missing = probeDll(joinPath(scratch, L"nothing-here.dll"));
    check(missing.kind == DllKind::Absent, "a file that is not there reads as absent");

    const std::wstring junk = joinPath(scratch, L"junk.dll");
    writeAll(junk, "this is not a PE file at all");
    const DllInfo notPe = probeDll(junk);
    check(notPe.kind == DllKind::Unreadable, "a file that is not a PE reads as unreadable");
    DeleteFileW(junk.c_str());

    // Naming a mod from its version information is what turns "another
    // d3d11.dll" into "EDHM" in the report, and picks the name it is renamed to.
    DllInfo edhm = fakeDll(DllKind::D3d11Provider, L"C:\\x\\d3d11.dll", "x", L"3Dmigoto");
    expectEq(toUtf8(modNameOf(edhm)), "EDHM", "3Dmigoto is recognised as EDHM");
    expectEq(toUtf8(chainNameFor(edhm)), "d3d11_edhm.dll", "and gets a name that says so");
    DllInfo unknown = fakeDll(DllKind::D3d11Provider, L"C:\\x\\d3d11.dll", "x", L"Something Else");
    expectEq(toUtf8(chainNameFor(unknown)), "d3d11_other.dll",
             "an unrecognised mod still gets a name of its own");
}

// ---------------------------------------------------------------------------
// which install is running
// ---------------------------------------------------------------------------

static void testRunState() {
    printf("\nwho is running\n");

    // Elite is not running on a build machine, and no test can make it. This
    // process is running, and it is the same shape: a name that matches, and a
    // folder that either is or is not the one being asked about, which is the
    // whole of the question.
    wchar_t self[1024]{};
    const DWORD n = GetModuleFileNameW(nullptr, self, 1024);
    check(n > 0 && n < 1024, "the test can find its own executable");
    const std::wstring path(self, n);
    const size_t slash = path.find_last_of(L"\\/");
    check(slash != std::wstring::npos, "and that path has a folder in it");
    if (slash == std::wstring::npos) return;
    const std::wstring dir = path.substr(0, slash);
    const std::wstring name = path.substr(slash + 1);

    check(runStateOf(name.c_str(), dir) == GameRunState::ThisFolder,
          "a process running from the folder asked about is that folder's");
    check(runStateOf(name.c_str(), joinPath(dir, L"somewhere-else")) == GameRunState::OtherFolder,
          "the same name from another folder is not -- the two-install refusal");
    check(runStateOf(L"a-name-nothing-on-this-machine-has.exe", dir) == GameRunState::NotRunning,
          "a name nobody is running is not running");
    check(runStateOf(name.c_str(), std::wstring()) == GameRunState::ThisFolder,
          "with no folder to compare against, a match is still a refusal");

    // Spellings Windows treats as one folder have to read as one folder here,
    // or the refusal misses the install it exists for.
    std::wstring shouty = dir;
    for (wchar_t& c : shouty) c = static_cast<wchar_t>(towupper(c));
    check(runStateOf(name.c_str(), shouty + L"\\") == GameRunState::ThisFolder,
          "case and a trailing separator are not a different folder");
    check(runStateOf(name.c_str(), joinPath(joinPath(dir, L"down"), L"..")) ==
              GameRunState::ThisFolder,
          "nor is a path that goes down and comes back up");

    // A process list that could not be taken is not "nobody is running". It
    // returned NotRunning for years: a failed CreateToolhelp32Snapshot read as
    // a machine with no game on it. It cannot be made to fail on demand, so the
    // snapshot is handed in.
    check(runStateOfSnapshot(INVALID_HANDLE_VALUE, name.c_str(), dir) == GameRunState::Unknown,
          "a snapshot that could not be taken is not provably stopped");
    check(runStateOfSnapshot(nullptr, name.c_str(), dir) == GameRunState::Unknown,
          "nor is a null one");
    check(runStateOfSnapshot(INVALID_HANDLE_VALUE, L"a-name-nothing-on-this-machine-has.exe",
                             dir) == GameRunState::Unknown,
          "whatever name was asked about: with no list there is no answer");
    check(runStateOfSnapshot(CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0), name.c_str(), dir) ==
              GameRunState::ThisFolder,
          "and a snapshot that was taken answers exactly as runStateOf does");
}

// ---------------------------------------------------------------------------
// the settings window's write path
// ---------------------------------------------------------------------------

static bool makeJunction(const std::wstring& link, const std::wstring& target);

static void testSettingsPresets(const std::wstring& scratch) {
    printf("\nsettings presets\n");
    const std::wstring dir = joinPath(scratch, L"settings-presets");
    const std::wstring game = joinPath(dir, L"game");
    const std::wstring mirror = joinPath(dir, L"mirror");
    // Start empty: an earlier run's presets would refuse this run's saves as duplicates. The one junction the test makes
    // (linked-presets\presets\vr) points at outside-presets, inside this folder, so the removal stays here.
    removeTree(dir);
    makeTree(game);
    makeTree(mirror);
    const std::wstring vr = settingsPathFor(mirror, "vr");
    const std::wstring flat = settingsPathFor(mirror, "flat");
    const char* vrDefault = "[fix]\nsun_glare = stock\n[advanced]\nreal_dll = chain-old.dll\n";
    check(writeAll(vr, vrDefault), "write a VR settings fixture");

    SettingsModel model;
    check(model.load(game, "vr", mirror) && model.savePreset(L"Low glare"), "save VR settings as a preset", model.lastError());
    check(!model.savePreset(L"low glare") && !model.savePreset(L"Default") && !model.savePreset(L"../outside"),
          "reject duplicate, reserved and invalid preset names");
    check(SettingsModel::listPresets(mirror, "vr") == std::vector<std::wstring>{L"Low glare"} &&
              SettingsModel::listPresets(mirror, "flat").empty(),
          "VR and flat list separate presets");
    check(model.load(game, "vr", mirror, L"Low glare"), "open the saved preset");
    size_t glare = 0;
    while (glare < model.rows().size() && std::string(model.rows()[glare].def->key) != "sun_glare") ++glare;
    check(model.set(glare, "realistic"), "edit the named preset", model.lastError());
    expectEq(readAll(model.iniPath()), vrDefault, "editing a named preset keeps the saved preset intact");
    expectEq(readAll(vr), vrDefault, "preset edits leave live settings alone");
    check(model.savePreset(L"Low glare copy"), "save the edited settings as a new preset", model.lastError());
    SettingsModel copy;
    check(copy.load(game, "vr", mirror, L"Low glare copy"), "open the copy");
    expectEq(iniValue(readAll(copy.iniPath()), "fix.sun_glare"), "realistic", "the copy includes the draft edit");
    expectEq(readAll(model.iniPath()), vrDefault, "saving a copy leaves the original preset intact");
    check(model.saveChanges() && !model.hasUnsavedChanges(), "save changes to the selected preset", model.lastError());
    expectEq(iniValue(readAll(model.iniPath()), "fix.sun_glare"), "realistic", "saving updates the selected preset");

    check(copy.set(glare, "vivid"), "start editing the copy", copy.lastError());
    check(!copy.savePreset(L"low glare copy"), "saving as new rejects an existing name");
    expectEq(iniValue(readAll(copy.iniPath()), "fix.sun_glare"), "realistic", "a duplicate name keeps its saved values");
    const char* external = "[fix]\nsun_glare = stock\n";
    check(writeAll(copy.iniPath(), external), "change the saved copy outside the draft");
    check(!copy.saveChanges() && copy.hasUnsavedChanges(), "a stale draft cannot overwrite the updated file");
    expectEq(readAll(copy.iniPath()), external, "the external change is preserved");
    copy.discardChanges();
    check(!copy.hasUnsavedChanges() && copy.rows()[glare].value == "realistic", "discard restores the draft baseline");
    check(writeAll(vr, "[fix]\nsun_glare = stock\n[advanced]\nreal_dll = chain-new.dll\n"),
          "the install's shared mod chain changed since the preset was saved");
    check(SetFileAttributesW(vr.c_str(), FILE_ATTRIBUTE_READONLY) != 0, "mark the live INI read-only");
    check(!model.activatePreset() && iniValue(readAll(vr), "fix.sun_glare") == "stock",
          "a read-only live INI rejects activation and retains its settings");
    check(!fileExists(joinPath(mirror, L"presets\\vr\\default.ini")), "failed activation leaves no Default snapshot");
    check(SetFileAttributesW(vr.c_str(), FILE_ATTRIBUTE_NORMAL) != 0, "allow normal writes again");
    check(model.activatePreset(), "apply the selected VR preset", model.lastError());
    expectEq(iniValue(readAll(vr), "fix.sun_glare"), "realistic", "the game will read the named VR values");
    expectEq(iniValue(readAll(vr), "advanced.real_dll"), "chain-new.dll", "a preset retains the current mod chain");
    check(SettingsModel::activePreset(mirror, "vr") == L"Low glare", "activating a named preset records it as active");

    // Default writes immediately while a named preset is active, updating presets\vr\default.ini
    // without disturbing the active preset in live edup.ini.
    SettingsModel liveDefaultModel;
    check(liveDefaultModel.load(game, "vr", mirror) && !liveDefaultModel.editsInDraft() &&
              !liveDefaultModel.writesLive(),
          "Default loads for immediate writes into saved Default while a named preset is active");
    check(liveDefaultModel.set(glare, "vivid"), "editing Default writes immediately to saved Default",
          liveDefaultModel.lastError());
    expectEq(iniValue(readAll(savedDefaultPath(mirror, "vr")), "fix.sun_glare"), "vivid",
             "saved Default reflects the immediate edit");
    expectEq(iniValue(readAll(vr), "fix.sun_glare"), "realistic",
             "live edup.ini keeps the active named preset until Play with Default");
    check(liveDefaultModel.set(glare, "stock"), "restore saved Default back to stock for the following checks",
          liveDefaultModel.lastError());

    SettingsModel flatModel;
    check(flatModel.load(game, "flat", mirror) && flatModel.savePreset(L"Low glare"),
          "the other mode can save a preset with the same name");
    check(flatModel.activatePreset(), "play flat with its inherited Default", flatModel.lastError());
    expectEq(iniValue(readAll(flat), "fix.sun_glare"), "stock", "flat inherits VR Default ahead of the active VR preset");
    expectEq(iniValue(readAll(flat), "advanced.real_dll", ""), "", "flat keeps inheriting the shared mod chain");
    expectEq(iniValue(readAll(vr), "fix.sun_glare"), "realistic", "applying flat leaves live VR settings alone");

    SettingsModel reopened;
    check(reopened.load(game, "vr", mirror) && reopened.removePreset(L"Low glare"),
          "remove the saved VR preset after reopening Settings", reopened.lastError());
    check(!reopened.load(game, "vr", mirror, L"Low glare") && !reopened.activatePreset(),
          "a deleted preset cannot fall back to any other settings on Play");
    expectEq(iniValue(readAll(vr), "fix.sun_glare"), "realistic", "removal leaves the running configuration alone");
    check(reopened.load(game, "vr", mirror) && reopened.activatePreset(), "choose VR Default again", reopened.lastError());
    expectEq(iniValue(readAll(vr), "fix.sun_glare"), "stock", "VR Default restores the original tuning");
    check(SettingsModel::activePreset(mirror, "vr").empty() &&
              !fileExists(activePresetNamePath(mirror, "vr")) &&
              !fileExists(activePresetAppliedPath(mirror, "vr")),
          "restoring Default clears active preset tracking");

    // Default loads live (no draft) once active again and writes straight to edup.ini.
    check(reopened.load(game, "vr", mirror) && !reopened.editsInDraft() && reopened.writesLive(),
          "Default loads live when active");
    check(reopened.set(glare, "vivid"), "editing active Default writes directly to live edup.ini",
          reopened.lastError());
    expectEq(iniValue(readAll(vr), "fix.sun_glare"), "vivid", "live edup.ini reflects the immediate Default edit");
    check(reopened.set(glare, "stock"), "reset live Default back to stock", reopened.lastError());

    check(reopened.load(game, "vr", mirror, {}, true) && reopened.set(glare, "vivid"), "edit Default as an explicit draft");
    expectEq(iniValue(readAll(vr), "fix.sun_glare"), "stock", "explicit draft mode leaves live settings alone");
    check(reopened.saveChanges() && reopened.activatePreset(), "save and apply explicit Default draft", reopened.lastError());
    expectEq(iniValue(readAll(vr), "fix.sun_glare"), "vivid", "the game will read the saved Default values");
    check(SettingsModel::listPresets(mirror, "flat") == std::vector<std::wstring>{L"Low glare"},
          "removing the VR preset keeps the flat preset");

    // F8 in-game live-change protection: apply preset A -> modify live (F8) -> play again.
    {
        const std::wstring f8Dir = joinPath(dir, L"f8-live-edits");
        makeTree(f8Dir);
        const std::wstring f8Live = settingsPathFor(f8Dir, "vr");
        const char* baseVr = "[fix]\nsun_glare = stock\n[advanced]\nreal_dll = chain-1.dll\n";
        check(writeAll(f8Live, baseVr), "write base VR settings for F8 test");
        SettingsModel f8;
        check(f8.load(f8Dir) && f8.savePreset(L"Preset A") && f8.savePreset(L"Preset B"),
              "create Preset A and Preset B", f8.lastError());
        check(f8.load(f8Dir, "vr", {}, L"Preset A") && f8.set(glare, "realistic") && f8.saveChanges(),
              "customize Preset A", f8.lastError());
        check(f8.activatePreset(), "activate Preset A before F8 edit", f8.lastError());
        expectEq(iniValue(readAll(f8Live), "fix.sun_glare"), "realistic", "Preset A is active in live edup.ini");
        check(!SettingsModel::liveChangesSinceApplied(f8Dir, "vr"), "no live changes detected before F8 edit");

        // Changing only advanced.real_dll (installer chain update) must not look like an F8 edit.
        check(writeAll(f8Live, "[fix]\nsun_glare = realistic\n[advanced]\nreal_dll = chain-2.dll\n"),
              "update only advanced.real_dll while Preset A is active");
        check(!SettingsModel::liveChangesSinceApplied(f8Dir, "vr"),
              "chain-only update does not trigger live-edit detection");
        check(f8.activatePreset(), "replaying Preset A after chain update succeeds without prompting", f8.lastError());
        expectEq(iniValue(readAll(f8Live), "advanced.real_dll"), "chain-2.dll",
                 "replaying Preset A preserves the updated chain");

        // Simulate an in-game F8 menu edit while Preset A is active.
        check(writeAll(f8Live, "[fix]\nsun_glare = vivid\n[advanced]\nreal_dll = chain-2.dll\n"),
              "simulate an in-game F8 edit while Preset A is active");
        std::wstring detectedName;
        check(SettingsModel::liveChangesSinceApplied(f8Dir, "vr", {}, &detectedName) && detectedName == L"Preset A",
              "liveChangesSinceApplied detects F8 edits and names the active preset");
        check(!f8.activatePreset(), "activatePreset without resolver refuses to silently overwrite F8 edits");
        expectEq(iniValue(readAll(f8Live), "fix.sun_glare"), "vivid", "refusal leaves F8 edit intact");
        check(!f8.activatePreset(nullptr, [](const std::wstring&, const std::wstring&) {
                  return SettingsModel::LiveChangesAction::Cancel;
              }), "Cancel stops launch and keeps F8 edit intact");
        expectEq(iniValue(readAll(f8Live), "fix.sun_glare"), "vivid", "Cancel preserves live F8 edit");
        expectEq(iniValue(readAll(f8.iniPath()), "fix.sun_glare"), "realistic", "Cancel leaves Preset A unchanged");

        // KeepInPreset + failed launch (finish(false)) rolls back preset and tracking cleanly.
        std::function<void(bool)> finish;
        check(f8.activatePreset(&finish, [](const std::wstring&, const std::wstring&) {
                  return SettingsModel::LiveChangesAction::KeepInPreset;
              }), "KeepInPreset succeeds with deferred finish", f8.lastError());
        expectEq(iniValue(readAll(f8.iniPath()), "fix.sun_glare"), "vivid", "Preset A receives F8 edit before launch");
        finish(false);
        expectEq(iniValue(readAll(f8.iniPath()), "fix.sun_glare"), "realistic",
                 "failed launch rolls back Preset A to its pre-launch contents");
        check(SettingsModel::liveChangesSinceApplied(f8Dir, "vr"),
              "failed launch keeps live divergence detectable for the next Play");

        // KeepInPreset + successful launch on same preset saves F8 edit into Preset A and keeps live at vivid.
        check(f8.activatePreset(nullptr, [](const std::wstring& active, const std::wstring& next) {
                  return active == L"Preset A" && next == L"Preset A"
                             ? SettingsModel::LiveChangesAction::KeepInPreset
                             : SettingsModel::LiveChangesAction::Cancel;
              }), "KeepInPreset saves F8 edit into Preset A and replays it", f8.lastError());
        expectEq(iniValue(readAll(f8.iniPath()), "fix.sun_glare"), "vivid", "Preset A now holds the F8 edit");
        expectEq(iniValue(readAll(f8Live), "fix.sun_glare"), "vivid", "live edup.ini keeps the F8 edit");
        check(!SettingsModel::liveChangesSinceApplied(f8Dir, "vr"), "live matches active.ini after KeepInPreset");

        // Another F8 edit -> switch to Default with KeepInPreset saves F8 edit to Preset A and restores Default.
        check(writeAll(f8Live, "[fix]\nsun_glare = stock\n[advanced]\nreal_dll = chain-2.dll\n"),
              "simulate a second F8 edit before returning to Default");
        SettingsModel backToDefault;
        check(backToDefault.load(f8Dir, "vr") &&
                  backToDefault.activatePreset(nullptr, [](const std::wstring& active, const std::wstring& next) {
                      return active == L"Preset A" && next.empty()
                                 ? SettingsModel::LiveChangesAction::KeepInPreset
                                 : SettingsModel::LiveChangesAction::Cancel;
                  }),
              "KeepInPreset while returning to Default saves F8 edit to Preset A", backToDefault.lastError());
        expectEq(iniValue(readAll(f8.iniPath()), "fix.sun_glare"), "stock",
                 "Preset A saved the second F8 edit before restoring Default");
        expectEq(iniValue(readAll(f8Live), "fix.sun_glare"), "stock", "Default restored to live");
        check(SettingsModel::activePreset(f8Dir, "vr").empty(), "Default is active again");

        // Discard overwrites F8 edit and leaves Preset A untouched.
        check(f8.load(f8Dir, "vr", {}, L"Preset A") && f8.set(glare, "realistic") && f8.saveChanges() &&
                  f8.activatePreset(), "re-activate Preset A for Discard test", f8.lastError());
        check(writeAll(f8Live, "[fix]\nsun_glare = vivid\n[advanced]\nreal_dll = chain-2.dll\n"),
              "make F8 edit for Discard test");
        check(f8.activatePreset(nullptr, [](const std::wstring&, const std::wstring&) {
                  return SettingsModel::LiveChangesAction::Discard;
              }), "Discard overwrites F8 edit with saved Preset A", f8.lastError());
        expectEq(iniValue(readAll(f8Live), "fix.sun_glare"), "realistic", "Discard reapplies saved Preset A");
        expectEq(iniValue(readAll(f8.iniPath()), "fix.sun_glare"), "realistic", "Discard leaves Preset A unchanged");

        // KeepInPreset still works if the active preset file was removed before Play.
        check(writeAll(f8Live, "[fix]\nsun_glare = vivid\n[advanced]\nreal_dll = chain-2.dll\n") &&
                  f8.removePreset(L"Preset A"),
              "make F8 edit and remove active Preset A");
        check(backToDefault.load(f8Dir, "vr") &&
                  backToDefault.activatePreset(nullptr, [](const std::wstring& active, const std::wstring&) {
                      return active == L"Preset A" ? SettingsModel::LiveChangesAction::KeepInPreset
                                                   : SettingsModel::LiveChangesAction::Cancel;
                  }),
              "KeepInPreset recreates a removed active preset with the F8 edits", backToDefault.lastError());
        expectEq(iniValue(readAll(f8.iniPath()), "fix.sun_glare"), "vivid",
                 "recreated Preset A preserves the F8 edits");
    }

    // Flat without edup-flat.ini must keep following edup.ini unless a named VR preset is active,
    // even if a stale presets\vr\default.ini exists without active.txt.
    {
        const std::wstring flatFollow = joinPath(dir, L"flat-follows-vr-default");
        makeTree(joinPath(flatFollow, L"presets\\vr"));
        check(writeAll(settingsPathFor(flatFollow, "vr"), vrDefault) &&
                  writeAll(savedDefaultPath(flatFollow, "vr"), "[fix]\nsun_glare = vivid\n"),
              "create VR INI with a stale default.ini but no active VR preset");
        SettingsModel flatFollowModel;
        check(flatFollowModel.load(flatFollow, "flat") && flatFollowModel.activatePreset(),
              "activating Flat Default without an active VR preset succeeds", flatFollowModel.lastError());
        check(!fileExists(settingsPathFor(flatFollow, "flat")),
              "Flat does not create edup-flat.ini when no named VR preset is active");
    }

    const std::wstring newerGame = joinPath(dir, L"template-update");
    makeTree(stateDirPath(newerGame));
    const std::wstring live = settingsPathFor(newerGame, "vr");
    const char* olderPreset = "[fix]\nexposure_damping = 0.4\n";
    check(writeAll(live, olderPreset), "write settings from before the key moved");
    SettingsModel older;
    check(older.load(newerGame) && older.savePreset(L"Space"), "save a preset on the old version");
    check(writeAll(live, "[fix]\nexposure_damping = 0.2\n") &&
          older.load(newerGame, "vr", {}, L"Space") && older.activatePreset(),
          "use a preset on the old version and preserve its Default");

    const char* newBase = "[experimental]\n# moved-from: fix.exposure_damping\n#exposure_damping = 0\n"
                          "[fix]\nsun_glare = vivid\n";
    check(writeAll(baseIniPath(newerGame), newBase) &&
          writeAll(live, "[experimental]\nexposure_damping = 0.7\n[fix]\nsun_glare = vivid\n"),
          "install a version with a moved key and a new setting");
    check(!older.activatePreset(), "diverged live file after direct edit refuses silent overwrite");
    check(older.activatePreset(nullptr, [](const std::wstring&, const std::wstring&) {
              return SettingsModel::LiveChangesAction::Discard;
          }), "use the saved preset after the update when discarding live edits", older.lastError());
    expectEq(iniValue(readAll(live), "experimental.exposure_damping"), "0.4", "the preset setting follows its new key");
    expectEq(iniValue(readAll(live), "fix.sun_glare"), "vivid", "the new setting keeps its installed default");
    expectEq(readAll(older.iniPath()), olderPreset, "playing leaves the saved snapshot intact");
    check(older.load(newerGame) && older.activatePreset(), "use the preserved Default after the update", older.lastError());
    expectEq(iniValue(readAll(live), "experimental.exposure_damping"), "0.2", "Default restores its own migrated value");

    check(writeAll(live, "[fix]\nsun_glare = realistic\n"), "change Default in the running game's settings");
    check(older.load(newerGame) && older.activatePreset(), "reopen Default after a live edit");
    expectEq(iniValue(readAll(live), "fix.sun_glare"), "realistic", "Default keeps the live edit");

    const std::wstring inherited = joinPath(dir, L"inherited-flat");
    makeTree(inherited);
    check(writeAll(settingsPathFor(inherited, "vr"), vrDefault), "seed Flat from VR with a shared mod chain");
    SettingsModel inheritedFlat;
    check(inheritedFlat.load(inherited, "flat", {}, {}, true) && inheritedFlat.set(glare, "vivid") &&
          inheritedFlat.saveChanges(), "save an inherited Flat Default");
    expectEq(iniValue(readAll(settingsPathFor(inherited, "flat")), "advanced.real_dll"), "",
             "saving Flat leaves its mod chain inherited");

    const std::wstring linked = joinPath(dir, L"linked-presets");
    const std::wstring outside = joinPath(dir, L"outside-presets");
    makeTree(joinPath(linked, L"presets"));
    makeTree(outside);
    check(writeAll(settingsPathFor(linked, "vr"), vrDefault), "write settings for the linked presets fixture");
    if (makeJunction(joinPath(linked, L"presets\\vr"), outside)) {
        SettingsModel redirected;
        redirected.load(linked);
        check(!redirected.savePreset(L"Linked") && !fileExists(joinPath(outside, L"preset-Linked.ini")),
              "saving a preset refuses redirection outside the settings folder");
    } else if (runningUnderWine()) {
        printf("  skip  create a preset directory junction: unavailable under this Wine build\n");
    } else {
        check(false, "create a preset directory junction");
    }

    const std::wstring invalidDefault = joinPath(dir, L"invalid-default");
    makeTree(joinPath(invalidDefault, L"presets\\vr\\default.ini"));
    check(writeAll(settingsPathFor(invalidDefault, "vr"), vrDefault), "write live settings beside an invalid Default");
    SettingsModel invalid;
    check(!invalid.load(invalidDefault), "an invalid Default is rejected instead of silently opening the live settings");
    const std::wstring emptyDefault = savedDefaultPath(invalidDefault, "vr");
    check(RemoveDirectoryW(emptyDefault.c_str()) != 0 && writeAll(emptyDefault, "") && !invalid.load(invalidDefault),
          "an empty saved Default cannot be edited as if it were loaded");
    const std::wstring emptyNamed = joinPath(invalidDefault, L"presets\\vr\\preset-Empty.ini");
    check(writeAll(emptyNamed, "") && !invalid.load(invalidDefault, "vr", {}, L"Empty") &&
              invalid.removePreset(L"Empty") && !fileExists(emptyNamed) && fileExists(emptyDefault),
          "an unreadable named preset can be removed without affecting Default");
}

static void testSettings(const std::wstring& root, const std::wstring& scratch) {
    printf("\nsettings\n");

    const std::wstring dir = joinPath(scratch, L"settings");
    removeTree(dir);
    makeTree(dir);
    const std::string shipped = readAll(joinPath(root, L"edup.ini"));
    if (shipped.empty()) {
        fail("read the repository edup.ini", "not found");
        return;
    }
    writeAll(joinPath(dir, L"edup.ini"), shipped);

    SettingsModel model;
    model.load(dir);
    check(!model.rows().empty(), "the generated schema has settings in it");

    size_t toggle = SIZE_MAX;
    size_t choice = SIZE_MAX;
    for (size_t i = 0; i < model.rows().size(); ++i) {
        const std::string key = model.rows()[i].def->key;
        if (key == "black_void") toggle = i;
        if (key == "sun_glare") choice = i;
    }
    if (toggle == SIZE_MAX || choice == SIZE_MAX) {
        fail("find the settings to exercise", "black_void or sun_glare is not exposed");
        return;
    }
    expectEq(model.rows()[toggle].value, "1", "a toggle reads its shipped value");
    check(model.rows()[toggle].isRecommended, "and starts at the recommended value");

    check(model.set(toggle, "0"), "writing a toggle succeeds", model.lastError());
    const std::string after = readAll(joinPath(dir, L"edup.ini"));
    expectEq(iniValue(after, "fix.black_void"), "0", "the new value is in the file");
    check(!model.rows()[toggle].isRecommended,
          "and the row now says it is away from the recommended value");

    // The property that matters: writing one setting moves nothing else. This
    // file is somebody's tuning, and a settings window that rewrites values it
    // was not asked about is worse than no settings window.
    int drifted = 0;
    for (const SettingRow& row : model.rows()) {
        const std::string dotted = std::string(row.def->section) + "." + row.def->key;
        if (dotted == "fix.black_void") continue;
        if (iniValue(after, dotted, "<absent>") != iniValue(shipped, dotted, "<absent>")) ++drifted;
    }
    check(drifted == 0, "no other setting changed");
    check(after.size() == shipped.size(),
          "the file is the same size: one character replaced, no reformatting");
    check(after.find("# Make the space around the on-foot screen pure black") != std::string::npos,
          "the comments are still there");

    check(model.set(choice, "realistic"), "writing a choice succeeds", model.lastError());
    expectEq(iniValue(readAll(joinPath(dir, L"edup.ini")), "fix.sun_glare"), "realistic",
             "the choice landed");

    // Every exposed setting must be readable from the shipped file, or the
    // window would show "(not set)" for something the game is using.
    int unreadable = 0;
    for (const SettingRow& row : model.rows()) {
        if (row.value.empty() && std::string(row.def->shipped) != "") ++unreadable;
    }
    check(unreadable == 0, "every exposed setting has a value to show");

    // A percentage row round-trips what is typed into it. Sharpening shipped
    // as a TEXT row for three releases: the schema typed it off the menu's
    // getString echo of the file rather than the pass's getFloat, and a text
    // row hands typing to the file verbatim while the display multiplies a
    // percent row by 100 whatever its kind -- so "10%" was shown, "20" was
    // typed, 20 was written and "2000%" came back (issue 35). The curve row
    // beside it, read only as a float, always worked. Both are held to the
    // same round trip here, against the table the build just generated.
    int textPercent = 0;
    for (const SettingRow& row : model.rows()) {
        if (row.def->percent && row.def->kind != SettingKind::Number) ++textPercent;
    }
    check(textPercent == 0, "every percentage row is a number row");

    for (const char* key : {"render_sharpness", "panel_curvature"}) {
        size_t at = SIZE_MAX;
        for (size_t i = 0; i < model.rows().size(); ++i) {
            if (std::string(model.rows()[i].def->key) == key) at = i;
        }
        if (at == SIZE_MAX) {
            fail("find the percentage row to exercise", key);
            continue;
        }
        const SettingRow& row = model.rows()[at];
        std::string label = std::string(key) + ": ";
        check(row.def->percent && row.def->kind == SettingKind::Number,
              (label + "is a number shown as a percentage").c_str());
        std::string file;
        check(row.parseTyped(L"20", &file) && file == "0.2",
              (label + "typing 20 means twenty percent, 0.2 in the file").c_str(), file);
        check(row.parseTyped(L"20%", &file) && file == "0.2",
              (label + "and so does typing 20%").c_str(), file);
        check(row.parseTyped(L"0.2", &file) && file == "0.2",
              (label + "a fraction typed as the file holds it is left alone").c_str(), file);
        check(!row.parseTyped(L"lots", &file), (label + "a word is refused").c_str());
        check(model.set(at, "0.2"), (label + "writing the parsed value succeeds").c_str(),
              model.lastError());
        expectEq(toUtf8(model.rows()[at].shown()), "20%",
                 (label + "and the row shows it as 20%").c_str());
    }

    // The on-foot width's bounds come from edup.ini's own `| range` annotation
    // now: fix.vscreen_res_width is "auto" or a width, read with getString by
    // every consumer (the panel patch and the intro upscaler both resolve it
    // through resolveVScreenTargetResolution), so no typed, bounded read is
    // left for the generator to detect on its own -- see apply_annotation's
    // fallback in gen_settings_schema.py.
    for (const SettingRow& row : model.rows()) {
        if (std::string(row.def->key) != "vscreen_res_width") continue;
        expectEq(std::string(row.def->lo) + ".." + row.def->hi, "640..8192",
                 "vscreen_res_width: carries the range the code clamps to");
    }
}

// ---------------------------------------------------------------------------
// the log bundle
// ---------------------------------------------------------------------------

// The entry names in a zip, read back out of its central directory. Enough of
// a reader to prove the writer produced something a reader can open.
static std::vector<std::string> zipEntryNames(const std::wstring& path) {
    std::vector<std::string> names;
    const std::string data = readAll(path);
    if (data.size() < 22) return names;

    // "PK" then two bytes: 05 06 ends the central directory, 01 02 heads an
    // entry in it. Compared byte by byte rather than against a string literal,
    // because those two bytes are not printable characters.
    auto signature = [&](size_t at, unsigned char third, unsigned char fourth) {
        return at + 4 <= data.size() && data[at] == 0x50 && data[at + 1] == 0x4B &&
               static_cast<unsigned char>(data[at + 2]) == third &&
               static_cast<unsigned char>(data[at + 3]) == fourth;
    };

    size_t eocd = std::string::npos;
    for (size_t i = data.size() - 22; i + 1 > 0; --i) {
        if (signature(i, 5, 6)) {
            eocd = i;
            break;
        }
        if (i == 0) break;
    }
    if (eocd == std::string::npos) return names;

    auto read16 = [&](size_t at) {
        return static_cast<unsigned>(static_cast<unsigned char>(data[at])) |
               (static_cast<unsigned>(static_cast<unsigned char>(data[at + 1])) << 8);
    };
    auto read32 = [&](size_t at) {
        return static_cast<unsigned long>(read16(at)) |
               (static_cast<unsigned long>(read16(at + 2)) << 16);
    };

    const unsigned count = read16(eocd + 10);
    size_t at = static_cast<size_t>(read32(eocd + 16));
    for (unsigned i = 0; i < count && at + 46 <= data.size(); ++i) {
        if (!signature(at, 1, 2)) break;
        const unsigned nameLength = read16(at + 28);
        const unsigned extra = read16(at + 30);
        const unsigned comment = read16(at + 32);
        names.push_back(data.substr(at + 46, nameLength));
        at += 46 + nameLength + extra + comment;
    }
    return names;
}

static bool bundleHas(const std::vector<std::string>& names, const char* wanted) {
    for (const std::string& name : names) {
        if (name == wanted) return true;
    }
    return false;
}

// Independent stored-ZIP reader checks the local payload and its CRC, rather
// than accepting a central directory full of names as evidence of a valid ZIP.
static bool zipPayloadEquals(const std::wstring& path,const std::string& wanted,const std::string& expected) {
    const auto data=readAll(path);
    auto u16=[&](size_t at){return unsigned(static_cast<unsigned char>(data[at])) |
        (unsigned(static_cast<unsigned char>(data[at+1]))<<8);};
    auto u32=[&](size_t at){return u16(at)|(static_cast<unsigned long>(u16(at+2))<<16);};
    size_t at=0;
    while(at+30<=data.size() && u32(at)==0x04034b50) {
        const auto size=u32(at+18);const auto length=u16(at+26);const auto extra=u16(at+28);
        const size_t start=at+30+length+extra;
        if(start>data.size()||size>data.size()-start||u16(at+8)!=0)return false;
        const auto body=data.substr(start,size);
        unsigned long crc=0xffffffffu;
        for(unsigned char byte:body){crc^=byte;for(unsigned bit=0;bit<8;++bit)crc=(crc&1)?(crc>>1)^0xedb88320u:crc>>1;}
        if((crc^0xffffffffu)!=u32(at+14))return false;
        if(data.substr(at+30,length)==wanted)return body==expected;
        at=start+size;
    }
    return false;
}

static void bundleStamp(const std::wstring& path,WORD day,WORD minute,WORD second=0) {
    SYSTEMTIME st{};st.wYear=2026;st.wMonth=8;st.wDay=day;st.wHour=14;st.wMinute=minute;st.wSecond=second;
    FILETIME stamp{};SystemTimeToFileTime(&st,&stamp);
    HANDLE file=CreateFileW(path.c_str(),FILE_WRITE_ATTRIBUTES,FILE_SHARE_READ|FILE_SHARE_WRITE,nullptr,OPEN_EXISTING,FILE_ATTRIBUTE_NORMAL,nullptr);
    check(file!=INVALID_HANDLE_VALUE,"capture fixture timestamp file opens");
    if(file!=INVALID_HANDLE_VALUE){check(SetFileTime(file,nullptr,nullptr,&stamp)!=0,"capture fixture timestamp is set");CloseHandle(file);}
}

static bool bundleSparse(const std::wstring& path,unsigned long long size) {
    HANDLE file=CreateFileW(path.c_str(),GENERIC_WRITE,0,nullptr,CREATE_ALWAYS,FILE_ATTRIBUTE_NORMAL,nullptr);
    if(file==INVALID_HANDLE_VALUE)return false;
    DWORD returned=0;
    // FSCTL_SET_SPARSE, kept numeric to avoid changing the rig's include set.
    const bool sparse=DeviceIoControl(file,0x000900c4,nullptr,0,nullptr,0,&returned,nullptr)!=0;
    LARGE_INTEGER end{};end.QuadPart=static_cast<LONGLONG>(size);
    const bool ok=sparse&&SetFilePointerEx(file,end,nullptr,FILE_BEGIN)&&SetEndOfFile(file);
    CloseHandle(file);return ok;
}

static void testLogBundle(const std::wstring& scratch) {
    printf("\nthe log bundle\n");

    const std::wstring dir = joinPath(scratch, L"logs");
    removeTree(dir);
    makeTree(joinPath(dir, L"edup_logs"));
    writeAll(joinPath(dir, L"EliteDangerous64.exe"), "not really the game");
    writeAll(joinPath(dir, L"edup.ini"), "[fix]\r\nshare_exposure = 1\r\n");
    writeAll(joinPath(dir, L"edup_breadcrumbs.txt"), "d3d11 attached");
    writeAll(joinPath(dir, L"edup_FATAL.txt"), "could not load the real openvr");
    // The native runtime's startup file sits beside its openvr_api.dll.
    const std::string nativeIni = "[openxr]\r\nversion=1\r\nseparate_device=1\r\npose_cache=off\r\n";
    makeTree(joinPath(dir, L"Openvr\\win64"));
    writeAll(joinPath(dir, L"Openvr\\win64\\openvr_api.dll"), "not really a runtime");
    writeAll(joinPath(dir, L"Openvr\\win64\\edup_openxr.ini"), nativeIni);

    // Two sessions: an old pair and a new pair. Only the new pair belongs in
    // the zip -- an attachment with six launches in it is harder to read, not
    // more informative.
    const std::wstring logs = joinPath(dir, L"edup_logs");
    writeAll(joinPath(logs, L"edvr_gfx_20260101_100000.log"), "an old session");
    writeAll(joinPath(logs, L"edvr_vr_20260101_100003.log"), "an old session");
    Sleep(1100);  // the newest-file test is by write time, so they must differ
    writeAll(joinPath(logs, L"edvr_gfx_20260827_140000.log"), "the session that matters");
    writeAll(joinPath(logs, L"edvr_vr_20260827_140003.log"), "the session that matters");
    writeAll(joinPath(logs, L"edvr_openxr_20260827_140004_123_4567.log"), "the native session that matters");
    // A second gfx log opened in the same second as another takes the native
    // trace's _mmm_pid suffix. Its stamp must still be read off its name: by
    // write time it would be the newest log by weeks, alone in its session,
    // and the three above would be left out.
    writeAll(joinPath(logs, L"edvr_gfx_20260827_140000_500_9.log"), "a second process, same second");
    // A long session's tail segments (log.max_mb; src\common\log_rotate.h) sit beside their head and are part of its session: bundled with it, in
    // either name form, and never taken for the newest log. The orphan one names a head (absent) that would be the newest by its stamp; if a segment
    // could be the newest log, the session above would be left out as "older" and this lone segment bundled instead.
    writeAll(joinPath(logs, L"edvr_gfx_20260827_140000.tail-001.log"), "segment 1 of the session that matters");
    writeAll(joinPath(logs, L"edvr_gfx_20260827_140000.tail-002.log"), "segment 2 of the session that matters");
    writeAll(joinPath(logs, L"edvr_gfx_20260827_140000_500_9.tail-001.log"), "segment 1 of the second process");
    writeAll(joinPath(logs, L"edvr_gfx_20260101_100000.tail-001.log"), "segment of an old session");
    writeAll(joinPath(logs, L"edvr_gfx_20260828_090000.tail-001.log"), "an orphan segment, its head gone");

    for(const auto* name:{L"edvr_gfx_20260827_140000.log",L"edvr_vr_20260827_140003.log",
                          L"edvr_openxr_20260827_140004_123_4567.log",L"edvr_gfx_20260827_140000_500_9.log",
                          L"edvr_gfx_20260827_140000.tail-001.log",L"edvr_gfx_20260827_140000.tail-002.log",L"edvr_gfx_20260827_140000_500_9.tail-001.log"})
        bundleStamp(joinPath(logs,name),27,12);
    const auto packetRoot=joinPath(logs,L"flat_draw_packets");
    auto packetFixture=[&](const wchar_t* folder,WORD minute,bool manifest=true){
        const auto group=joinPath(packetRoot,folder);makeTree(group);
        writeAll(joinPath(group,L"payload.bin"),std::string((1u<<20)+37,'p'));
        bundleStamp(joinPath(group,L"payload.bin"),27,minute);
        if(manifest){writeAll(joinPath(group,L"manifest.json"),"{\"complete\":false}");bundleStamp(joinPath(group,L"manifest.json"),27,minute);}
        return group;
    };
    const auto late=packetFixture(L"late",10);
    const auto resolveRoot=joinPath(logs,L"flat_pixels");
    const auto resolveLate=joinPath(resolveRoot,L"resolve_inputs_late");makeTree(resolveLate);
    writeAll(joinPath(resolveLate,L"manifest.json"),"{\"stage\":\"prebackend\",\"backend_status\":\"not-run\"}");
    writeAll(joinPath(resolveLate,L"inputs_frame_1.json"),"{\"complete\":true}");
    writeAll(joinPath(resolveLate,L"overlay.bin"),"full-plane-mask");
    bundleStamp(joinPath(resolveLate,L"manifest.json"),27,10);
    bundleStamp(joinPath(resolveLate,L"inputs_frame_1.json"),27,10);
    bundleStamp(joinPath(resolveLate,L"overlay.bin"),27,2);
    const auto resolveMissing=joinPath(resolveRoot,L"resolve_inputs_missing");makeTree(resolveMissing);
    writeAll(joinPath(resolveMissing,L"overlay.bin"),"orphan");bundleStamp(joinPath(resolveMissing,L"overlay.bin"),27,10);
    // Member straddles the old three-minute boundary while the manifest is
    // ten minutes into a session. The selected folder must retain both.
    bundleStamp(joinPath(late,L"payload.bin"),27,2);
    packetFixture(L"missing_manifest",11,false);
    packetFixture(L"within_grace",14);
    packetFixture(L"after_grace",16);
    const auto oversized=packetFixture(L"oversized_member",11);
    const auto oversizedFile=joinPath(oversized,L"oversized.bin");
    check(bundleSparse(oversizedFile,(64ull<<20)+1),"per-file capture limit fixture is sparse");
    bundleStamp(oversizedFile,27,11);
    const auto prior=packetFixture(L"previous",0);bundleStamp(joinPath(prior,L"manifest.json"),26,0);
    const auto budget=packetFixture(L"over_budget",11);
    for(unsigned i=0;i<25;++i){const auto path=joinPath(budget,L"chunk_"+std::to_wstring(i)+L".bin");
        check(bundleSparse(path,64ull<<20),"atomic-budget fixture is sparse");bundleStamp(path,27,11);}

    // Hermetic: a run must never pick up a dump from whatever this machine crashed on last.
    const DumpSearch noDumps{joinPath(scratch, L"nodumps_local"), joinPath(scratch, L"nodumps_temp")};
    const LogBundle bundle = collectLogs(dir, scratch, &noDumps);
    check(bundle.ok, "the bundle is written", bundle.error);
    if (!bundle.ok) return;
    check(fileExists(bundle.zipPath), "the zip is on disk");

    const std::vector<std::string> names = zipEntryNames(bundle.zipPath);
    check(!names.empty(), "the zip has a readable central directory");
    check(bundleHas(names, "edvr_gfx_20260827_140000.log"), "the newest session's gfx log is in");
    check(bundleHas(names, "edvr_vr_20260827_140003.log"), "and its vr log");
    check(bundleHas(names, "edvr_openxr_20260827_140004_123_4567.log"), "and its native OpenXR log");
    check(bundleHas(names, "edvr_gfx_20260827_140000_500_9.log"),
          "and the same-second gfx log, dated by its name not its write time");
    check(!bundleHas(names, "edvr_gfx_20260101_100000.log"),
          "the previous session is left out");
    check(bundleHas(names, "edvr_gfx_20260827_140000.tail-001.log") && bundleHas(names, "edvr_gfx_20260827_140000.tail-002.log") &&
              bundleHas(names, "edvr_gfx_20260827_140000_500_9.tail-001.log"),
          "a session's tail segments are bundled with their head, in both name forms");
    check(!bundleHas(names, "edvr_gfx_20260101_100000.tail-001.log") && !bundleHas(names, "edvr_gfx_20260828_090000.tail-001.log"),
          "a segment is dated by its head's name: the old session's is left out, and a segment that would be the newest by its stamp is not taken for the newest log");
    {
        bool segmentNote = false, countNote = false;
        for (const std::string& note : bundle.notes) {
            segmentNote = segmentNote || note.find("3 tail segments of those logs") != std::string::npos;
            countNote = countNote || note.find("4 logs from the most recent session (of 6 in the folder)") != std::string::npos;
        }
        check(segmentNote, "the bundle says how many tail segments it carries");
        check(countNote, "and its log count is of session logs only: segments are not logs of their own");
    }
    check(bundleHas(names, "edup_breadcrumbs.txt"), "the breadcrumbs are in");
    check(bundleHas(names, "edup_FATAL.txt"), "the fatal note is in");
    check(bundleHas(names, "edup.ini"), "the settings file is in");
    check(zipPayloadEquals(bundle.zipPath, "edup_openxr.ini", nativeIni),
          "the native runtime's startup file is in, byte for byte (its pose_cache and overlap keys are in no log)");
    check(bundleHas(names,"flat_draw_packets/late/manifest.json")&&bundleHas(names,"flat_draw_packets/late/payload.bin"),
          "packet capture ten minutes into a flight retains its whole folder across member timestamp boundaries");
    check(bundleHas(names,"flat_pixels/resolve_inputs_late/manifest.json") &&
          bundleHas(names,"flat_pixels/resolve_inputs_late/inputs_frame_1.json") &&
          zipPayloadEquals(bundle.zipPath,"flat_pixels/resolve_inputs_late/overlay.bin","full-plane-mask"),
          "prebackend input capture remains atomic ten minutes into a flight with intact mask CRC");
    check(!bundleHas(names,"flat_pixels/resolve_inputs_missing/overlay.bin"),"prebackend input folder without manifest is omitted atomically");
    check(!bundleHas(names,"flat_draw_packets/missing_manifest/payload.bin"),"packet folder without manifest is omitted atomically");
    check(!bundleHas(names,"flat_draw_packets/over_budget/manifest.json")&&!bundleHas(names,"flat_draw_packets/over_budget/payload.bin"),"over-budget packet group retains no misleading manifest or partial payload");
    check(!bundleHas(names,"flat_draw_packets/previous/manifest.json"),"packet from earlier session is omitted");
    check(bundleHas(names,"flat_draw_packets/within_grace/manifest.json")&&!bundleHas(names,"flat_draw_packets/after_grace/manifest.json"),
          "packet folder selection permits three minutes after actual log end and rejects later evidence");
    check(!bundleHas(names,"flat_draw_packets/oversized_member/manifest.json"),"one oversized member omits the entire packet capture");
    check(zipPayloadEquals(bundle.zipPath,"flat_draw_packets/late/payload.bin",std::string((1u<<20)+37,'p')),
          "streamed ZIP payload crossing one MiB extracts exactly and has an independently verified CRC");
    bool missingNote=false,budgetNote=false;
    for(const auto& note:bundle.notes){missingNote|=note.find("manifest missing")!=std::string::npos;budgetNote|=note.find("bundle budget")!=std::string::npos;}
    check(missingNote&&budgetNote,"atomic capture omissions state manifest and budget reasons");
    {
        const auto huge=joinPath(scratch,L"zip32-sparse.bin");const auto out=joinPath(scratch,L"zip32-rejected.zip");
        check(bundleSparse(huge,0xF0000001ull),"ZIP32 boundary fixture uses sparse disk storage");
        std::string error;std::vector<std::wstring> skipped;
        check(!writeZip(out,{huge},{L"huge.bin"},&error,&skipped)&&error.find("ZIP32")!=std::string::npos,
              "ZIP32 bound fails before reading or allocating a multi-GiB payload");
        check(!fileExists(out),"failed ZIP32 write deletes its partial output");
        const auto missing=joinPath(scratch,L"absent-packet.bin");
        check(!writeZip(out,{joinPath(late,L"manifest.json"),missing},
              {L"flat_draw_packets/late/manifest.json",L"flat_draw_packets/late/payload.bin"},&error,&skipped),
              "packet member disappearing during bundling fails the whole ZIP");
        check(!fileExists(out),"packet read failure removes ZIP after an earlier member was written");
    }

    {   // The game's crash dump. The session ended at 14:12:30 (the breadcrumbs'
        // last write, a half minute after the logs' last). Elite's reporter and
        // Windows Error Reporting each wrote one inside the window; older and
        // later ones, and an older one of the same kind inside the window, are
        // not the session's.
        const std::wstring local = joinPath(scratch, L"dumplocal");
        removeTree(local);
        const std::wstring elite = joinPath(local, L"Temp\\Frontier Developments\\EliteDangerous\\CrashDumps");
        const std::string body(3u << 20, 'd');   // compresses to almost nothing
        auto dumpFile = [&](const std::wstring& path, WORD minute, WORD second) {
            makeTree(path.substr(0, path.find_last_of(L'\\')));
            writeAll(path, body);
            bundleStamp(path, 27, minute, second);
        };
        dumpFile(joinPath(elite, L"111\\20260827_140000_MiniDump.dmp"), 0, 0);       // an older crash
        dumpFile(joinPath(elite, L"222\\20260827_141245_MiniDump.dmp"), 12, 45);     // this one
        dumpFile(joinPath(elite, L"333\\20260827_141232_MiniDump.dmp"), 12, 32);     // older, in the window
        dumpFile(joinPath(local, L"CrashDumps\\EliteDangerous64.exe.4242.dmp"), 12, 44);
        dumpFile(joinPath(local, L"CrashDumps\\EliteDangerous64.exe.99.dmp"), 20, 0);  // a later session's
        dumpFile(joinPath(local, L"CrashDumps\\ctl.exe.7.dmp"), 12, 40);               // not the game
        bundleStamp(joinPath(dir, L"edup_breadcrumbs.txt"), 27, 12, 30);

        SYSTEMTIME at{}; at.wYear = 2026; at.wMonth = 8; at.wDay = 27; at.wHour = 14; at.wMinute = 12; at.wSecond = 30;
        FILETIME around{}; SystemTimeToFileTime(&at, &around);
        std::vector<std::string> left;
        const std::vector<CrashDump> found = findCrashDumps(local, joinPath(scratch, L"no_such_temp"), around, 180, 64ull << 20, &left);
        check(found.size() == 2 && found[0].eliteOwn && found[0].zipName == L"20260827_141245_MiniDump.dmp" &&
                  !found[1].eliteOwn && found[1].zipName == L"EliteDangerous64.exe.4242.dmp",
              "the newest dump of each kind inside the session's window is found, and no other");
        check(left.empty(), "and none is reported as left out");
        std::vector<std::string> big;
        check(findCrashDumps(local, L"", around, 180, 1u << 20, &big).empty() && big.size() == 2 &&
                  big[0].find("over the") != std::string::npos,
              "a dump over the size limit is named, not taken");
        check(!findCrashDumps(local, L"", around, 20, 64ull << 20).empty() &&
                  findCrashDumps(local, L"", around, 1, 64ull << 20).empty(),
              "the window is the caller's: a tighter one finds nothing");

        const DumpSearch search{local, joinPath(scratch, L"no_such_temp")};
        const LogBundle crashed = collectLogs(dir, scratch, &search);
        check(crashed.ok && !crashed.dumpZipPath.empty() && fileExists(crashed.dumpZipPath),
              "a session that ended in a crash writes the dump zip beside the logs");
        check(crashed.dumpEntries.size() == 2, "with both dumps in it");
        const std::vector<std::string> dumpNames = zipEntryNames(crashed.dumpZipPath);
        check(bundleHas(dumpNames, "20260827_141245_MiniDump.dmp") && bundleHas(dumpNames, "EliteDangerous64.exe.4242.dmp"),
              "named by their own file names");
        const std::vector<std::string> logNames = zipEntryNames(crashed.zipPath);
        check(!bundleHas(logNames, "20260827_141245_MiniDump.dmp") && !bundleHas(logNames, "EliteDangerous64.exe.4242.dmp"),
              "and absent from the log zip, which stays the one safe to post");
        check(crashed.dumpZipPath != crashed.zipPath, "the two zips are two files");
        bool noteSaid = false;
        for (const std::string& note : crashed.notes) noteSaid |= note.find("crash dump") != std::string::npos && note.find("privately") != std::string::npos;
        check(noteSaid, "the notes say a dump was saved and that it is private");

        bool deflated = false;
        std::string zipError;
        const std::wstring packed = joinPath(scratch, L"deflate-probe.zip");
        DeleteFileW(packed.c_str());
        check(writeDumpZip(packed, {joinPath(elite, L"222\\20260827_141245_MiniDump.dmp")}, {L"20260827_141245_MiniDump.dmp"}, &zipError, &deflated),
              "a dump zip is written", zipError);
        check(bundleHas(zipEntryNames(packed), "20260827_141245_MiniDump.dmp"), "with the entry in its central directory");
        WIN32_FILE_ATTRIBUTE_DATA packedInfo{};
        GetFileAttributesExW(packed.c_str(), GetFileExInfoStandard, &packedInfo);
        check(deflated ? packedInfo.nFileSizeLow < body.size() / 4 : packedInfo.nFileSizeLow > body.size(),
              "it is deflated when tar.exe did it and stored when it did not");
        // Names that are not the files' own cannot go through tar; they are stored.
        const std::wstring renamed = joinPath(scratch, L"rename-probe.zip");
        DeleteFileW(renamed.c_str());
        bool renamedDeflated = true;
        check(writeDumpZip(renamed, {joinPath(elite, L"222\\20260827_141245_MiniDump.dmp")}, {L"other.dmp"}, &zipError, &renamedDeflated) &&
                  !renamedDeflated && bundleHas(zipEntryNames(renamed), "other.dmp"),
              "an entry under another name falls back to a stored zip rather than being mislabelled");

        const DumpSearch none{joinPath(scratch, L"nobody_home"), joinPath(scratch, L"nobody_home_temp")};
        check(collectLogs(dir, scratch, &none).dumpZipPath.empty(), "no dump on the machine, no dump zip");
    }

    {   // A flat install's logs are found where ITS settings file says: edup-flat.ini
        // (edup.ini only while it has none). The VR profile's log.dir, which the
        // flat runtime never reads, does not send the bundle to the wrong folder.
        const std::wstring flat = joinPath(scratch, L"flatlogs");
        const std::wstring flatLogs = joinPath(flat, L"flat_logs_here");
        removeTree(flat);
        makeTree(flatLogs);
        writeAll(joinPath(flat, L"EliteDangerous64.exe"), "not really the game");
        writeAll(joinPath(flat, L"edup_profile.ini"), "[install]\r\nschema = 2\r\nscope = flat\r\n");
        writeAll(joinPath(flat, L"edup.ini"), "[log]\r\ndir = " + toUtf8(joinPath(flat, L"vr_logs_nowhere")) + "\r\n");
        writeAll(joinPath(flat, L"edup-flat.ini"), "[log]\r\ndir = " + toUtf8(flatLogs) + "\r\n");
        writeAll(joinPath(flatLogs, L"edvr_gfx_20260827_140000.log"), "the flat session");
        const LogBundle flatBundle = collectLogs(flat, scratch, &noDumps);
        check(flatBundle.ok, "a flat install's bundle is written", flatBundle.error);
        const std::vector<std::string> flatNames = zipEntryNames(flatBundle.zipPath);
        check(bundleHas(flatNames, "edvr_gfx_20260827_140000.log"),
              "with the log from the folder edup-flat.ini names");
        check(bundleHas(flatNames, "edup-flat.ini"), "and the flat settings file");

        // Without a flat file yet, the flat runtime is reading edup.ini, so that is
        // where log.dir comes from.
        DeleteFileW(joinPath(flat, L"edup-flat.ini").c_str());
        writeAll(joinPath(flat, L"edup.ini"), "[log]\r\ndir = " + toUtf8(flatLogs) + "\r\n");
        const LogBundle legacyBundle = collectLogs(flat, scratch, &noDumps);
        check(legacyBundle.ok, "a legacy flat install's bundle is written", legacyBundle.error);
        check(bundleHas(zipEntryNames(legacyBundle.zipPath), "edvr_gfx_20260827_140000.log"),
              "with the log from the folder the shared edup.ini names");
    }

    {   // The two settings files may name two log folders: both are swept, and a folder both name is swept once. The scope the
        // bundle states is the canonical descriptor's, over the record an older install left behind (a flat one, here).
        const std::wstring two = joinPath(scratch, L"twologs");
        const std::wstring folderA = joinPath(two, L"vr_here");
        const std::wstring folderB = joinPath(two, L"flat_here");
        removeTree(two);
        makeTree(folderA);
        makeTree(folderB);
        makeTree(joinPath(two, L"edup_install"));
        writeAll(joinPath(two, L"EliteDangerous64.exe"), "not really the game");
        writeAll(joinPath(two, L"edup_profile.ini"), "[install]\r\nschema = 2\r\nscope = both\r\n");
        writeAll(joinPath(two, L"edup_install\\state.ini"), "[edvr]\r\nversion = v0.19.0\r\nprofile = flat\r\n");
        writeAll(joinPath(two, L"edup.ini"), "[log]\r\ndir = " + toUtf8(folderA) + "\r\n");
        writeAll(joinPath(two, L"edup-flat.ini"), "[log]\r\ndir = " + toUtf8(folderB) + "\r\n");
        // Both folders hold a log of one name: the first keeps it, the second's copy goes in under its folder's prefix.
        writeAll(joinPath(folderA, L"edvr_gfx_20260827_140000.log"), "the vr session");
        writeAll(joinPath(folderB, L"edvr_gfx_20260827_140000.log"), "the flat session");
        writeAll(joinPath(folderB, L"edvr_vr_20260827_140003.log"), "a flat-only log");

        const LogBundle split = collectLogs(two, scratch, &noDumps);
        check(split.ok, "a bundle over two log folders is written", split.error);
        if (split.ok) {
            const std::vector<std::string> splitNames = zipEntryNames(split.zipPath);
            check(bundleHas(splitNames, "edvr_gfx_20260827_140000.log"), "the log in the folder edup.ini names is in, by its own name");
            check(bundleHas(splitNames, "log-folder-2/edvr_gfx_20260827_140000.log"),
                  "the same name in the folder edup-flat.ini names is in under its own prefix, not lost");
            check(bundleHas(splitNames, "edvr_vr_20260827_140003.log"), "and a log only that folder holds keeps its own name");
            bool scopeSaid = false;
            for (const std::string& note : split.notes) scopeSaid |= note == "Install scope: both";
            check(scopeSaid, "the bundle states the scope the canonical descriptor names, not the record's flat");
        }

        writeAll(joinPath(two, L"edup-flat.ini"), "[log]\r\ndir = " + toUtf8(folderA) + "\r\n");
        const LogBundle once = collectLogs(two, scratch, &noDumps);
        check(once.ok, "a bundle over one log folder named twice is written", once.error);
        if (once.ok) {
            int copies = 0;
            for (const std::string& name : zipEntryNames(once.zipPath)) copies += (name == "edvr_gfx_20260827_140000.log");
            check(copies == 1, "a folder both settings files name is swept once");
        }
    }

    {   // The runtime's startup file is read from the folder the installer resolves for
        // the runtime, for the VR edition only, and its absence is not a fault.
        auto makeGame = [&](const wchar_t* leaf) {
            const std::wstring game = joinPath(scratch, leaf);
            removeTree(game);
            makeTree(joinPath(game, L"edup_logs"));
            writeAll(joinPath(game, L"EliteDangerous64.exe"), "not really the game");
            writeAll(joinPath(game, L"edup_logs\\edvr_gfx_20260827_140000.log"), "a session");
            return game;
        };
        auto namesFor = [&](const std::wstring& game, LogBundle* out) {
            *out = collectLogs(game, scratch, &noDumps);
            check(out->ok, "the bundle is written", out->error);
            return out->ok ? zipEntryNames(out->zipPath) : std::vector<std::string>();
        };
        LogBundle b;

        // The older layout, Openvr\ with the renamed original as the only openvr file.
        const std::wstring older = makeGame(L"nativeini_older");
        makeTree(joinPath(older, L"Openvr"));
        writeAll(joinPath(older, L"Openvr\\openvr_api_orig.dll"), "the game's own");
        writeAll(joinPath(older, L"Openvr\\edup_openxr.ini"), "older layout");
        check(bundleHas(namesFor(older, &b), "edup_openxr.ini") &&
                  zipPayloadEquals(b.zipPath, "edup_openxr.ini", "older layout"),
              "the startup file is found beside the runtime in the older Openvr\\ layout");

        // No openvr dll to search by: the installer's own default folder.
        const std::wstring noDll = makeGame(L"nativeini_nodll");
        makeTree(joinPath(noDll, L"Openvr\\win64"));
        writeAll(joinPath(noDll, L"Openvr\\win64\\edup_openxr.ini"), "default folder");
        check(bundleHas(namesFor(noDll, &b), "edup_openxr.ini") &&
                  zipPayloadEquals(b.zipPath, "edup_openxr.ini", "default folder"),
              "with no openvr dll to go by, the startup file is taken from Openvr\\win64");

        // A VR install on the packaged defaults has no such file; that is not reported as a fault.
        const std::wstring absent = makeGame(L"nativeini_absent");
        const std::vector<std::string> absentNames = namesFor(absent, &b);
        bool absentNoted = false;
        for (const std::string& note : b.notes) absentNoted |= note.find("openxr") != std::string::npos;
        check(!bundleHas(absentNames, "edup_openxr.ini") && !absentNoted,
              "a VR install without the startup file adds no entry and no note");

        // A flat install has no such runtime: a leftover file is not collected.
        const std::wstring flatGame = makeGame(L"nativeini_flat");
        writeAll(joinPath(flatGame, L"edup_profile.ini"), "[install]\r\nschema = 1\r\nprofile = flat\r\n");
        makeTree(joinPath(flatGame, L"Openvr\\win64"));
        writeAll(joinPath(flatGame, L"Openvr\\win64\\openvr_api.dll"), "a leftover");
        writeAll(joinPath(flatGame, L"Openvr\\win64\\edup_openxr.ini"), "a leftover");
        check(!bundleHas(namesFor(flatGame, &b), "edup_openxr.ini"),
              "a flat install does not collect a leftover startup file");
    }

    // A folder with nothing to collect says so rather than writing an empty zip.
    const std::wstring bare = joinPath(scratch, L"barelogs");
    removeTree(bare);
    makeTree(bare);
    const LogBundle nothing = collectLogs(bare, scratch, &noDumps);
    check(!nothing.ok, "a folder with no logs and no settings collects nothing");

    // The clipboard half of Save logs. The bytes are read back with the shell's own parser, the one
    // Explorer and a file-drop target use. The clipboard itself is left alone: a run of this rig must not
    // overwrite the clipboard of whoever is building.
    {
        const std::wstring zip = L"C:\\Users\\Jos\u00e9 N\\Desktop\\edvr logs 20260827.zip";
        const std::vector<unsigned char> block = dropFilesBlock(zip);
        check(block.size() == sizeof(DROPFILES) + (zip.size() + 2) * sizeof(wchar_t),
              "the clipboard block is the header, the path and the list's closing empty string");
        const DROPFILES* header = reinterpret_cast<const DROPFILES*>(block.data());
        check(header->pFiles == sizeof(DROPFILES) && header->fWide,
              "the file list starts after the header and is wide");
        const size_t n = block.size();
        check(n >= 4 && block[n - 1] == 0 && block[n - 2] == 0 && block[n - 3] == 0 && block[n - 4] == 0,
              "the list ends in two wide NULs, which is where a reader stops");
        HGLOBAL memory = GlobalAlloc(GMEM_MOVEABLE, block.size());
        void* bytes = memory ? GlobalLock(memory) : nullptr;
        check(bytes != nullptr, "the clipboard block fixture is allocated");
        if (bytes) {
            memcpy(bytes, block.data(), block.size());
            GlobalUnlock(memory);
            HDROP drop = reinterpret_cast<HDROP>(memory);
            check(DragQueryFileW(drop, 0xFFFFFFFF, nullptr, 0) == 1, "the shell reads one file from it");
            wchar_t back[MAX_PATH]{};
            const UINT length = DragQueryFileW(drop, 0, back, MAX_PATH);
            check(length == zip.size() && zip == back,
                  "and that file is the zip's path, spaces and a non-ASCII letter intact");
            GlobalFree(memory);
        }
        std::string copyError;
        check(!copyFileToClipboard(nullptr, std::wstring(), &copyError) && !copyError.empty(),
              "copying no file says so rather than clearing the clipboard");
    }

    // Wine's WINEHOMEDIR, as the pure string function reads it.
    {
        check(hostHomeFromWineHomeDir(L"\\??\\Z:\\home\\deck") == L"Z:\\home\\deck", "the Z: form loses its NT prefix");
        check(hostHomeFromWineHomeDir(L"\\??\\z:\\home\\deck") == L"z:\\home\\deck", "a lower-case drive is a drive");
        check(hostHomeFromWineHomeDir(L"\\??\\Z:\\home\\deck\\") == L"Z:\\home\\deck", "a trailing backslash is trimmed");
        check(hostHomeFromWineHomeDir(L"\\??\\Z:\\") == L"Z:\\", "a bare drive root keeps its backslash");
        check(hostHomeFromWineHomeDir(L"\\??\\unix\\home\\deck").empty(), "the \\??\\unix form names no drive");
        check(hostHomeFromWineHomeDir(L"").empty(), "an empty value is an unknown home");
        check(hostHomeFromWineHomeDir(L"\\??\\Z:\\Users\\sean") == L"Z:\\Users\\sean", "a Mac-style home");
        check(hostHomeFromWineHomeDir(L"Z:\\home\\deck") == L"Z:\\home\\deck", "a value without the prefix still works");
        // Not Wine here: the folder is the Desktop, as before, and a host path is the Windows path.
        if (!runningUnderWine()) {
            check(logSaveFolder(true) == desktopFolder(), "on Windows the logs go to the Desktop");
            check(hostPathFor(L"C:\\a\\b.zip") == "C:\\a\\b.zip", "on Windows the path is shown as it is");
        }
    }
}

// ---------------------------------------------------------------------------
// scopes (phase 3, P3-2): each scope fresh, each old record upgraded, each
// scope change, the two merge bases, and planning writes nothing
// ---------------------------------------------------------------------------

static bool deletesLeaf(const Plan& plan, const wchar_t* leaf) {
    for (const Step& st : plan.steps) {
        if (st.action == Action::Delete && _wcsicmp(leafOf(st.from).c_str(), leaf) == 0) return true;
    }
    return false;
}

static bool writesLeaf(const Plan& plan, const wchar_t* leaf) {
    return hasStep(plan, Action::WriteText, nullptr, leaf) || hasStep(plan, Action::WritePayload, nullptr, leaf);
}

// A both install as the installer records it: the runtime in place, both settings files, and a record that says scope both.
static Survey recordedBothSurvey(const std::wstring& dir, const PayloadInfo& vr) {
    Survey s = toolBothSurvey(dir, vr);
    s.state.present = true;
    s.state.profile = "vr";
    s.state.scope = "both";
    s.state.descriptorSha = descriptorShaFor("both");
    trecord(s.state, "graphics", tsha(vr, "graphics"));
    trecord(s.state, "runtime", tsha(vr, "runtime"));
    trecord(s.state, "openxr_loader", tsha(vr, "openxr_loader"));
    trecord(s.state, "openxr_license", tsha(vr, "openxr_license"));
    trecord(s.state, "runtime", tsha(vr, "runtime"));
    s.state.nativeConfigSha = "config-sha";
    s.nativeConfig = fakeDll(DllKind::Edvr, joinPath(s.game.openvrDir, L"edup_openxr.ini"), "config-sha");
    s.iniPresent = true;
    s.iniText = kNextIni;
    s.baseIniText = kNextIni;
    s.flatIniPresent = true;
    s.flatIniText = kFlatOwnIni;
    s.flatBaseIniText = kFlatTemplate;
    return s;
}

static void testScopes(const std::wstring& scratch) {
    printf("\nscopes: fresh installs, upgrades, scope changes, bases\n");
    const std::wstring dir = L"C:\\Games\\ED\\Products\\elite-dangerous-odyssey-64";
    const std::string both2 = "[install]\r\nschema = 2\r\nscope = both\r\n";
    const std::string vr2 = "[install]\r\nschema = 2\r\nscope = vr\r\n";
    const std::string flat2 = "[install]\r\nschema = 2\r\nscope = flat\r\n";
    const std::string vr1 = "[install]\r\nschema = 1\r\nprofile = vr\r\n";
    const Options o = testOptions();
    const PayloadInfo vr = testPayload(kNextIni);
    const PayloadInfo flat = flatPayloadFor(kFlatTemplateNewer);

    {   // Fresh: each scope writes the files it covers, and its descriptor.
        const Plan both = planInstall(baseSurvey(dir), o, vr);
        check(!both.blocked && both.nextState.scope == "both" && both.nextState.profile == "vr",
              "a fresh VR installer installs scope both by default", unifiedProblems(both));
        check(writesLeaf(both, L"edup.ini") && writesLeaf(both, L"edup-flat.ini") &&
              writesLeaf(both, L"edup.ini.base") && writesLeaf(both, L"edup-flat.ini.base"),
              "scope both writes both settings files and both bases");
        check(hasStep(both, Action::WritePayload, nullptr, L"openvr_api.dll"), "and the VR runtime");
        expectEq(plannedText(both, L"edup_profile.ini"), both2, "with the scope both descriptor");
        expectEq(plannedText(both, L"edup.ini.base"), kNextIni, "edup.ini.base is the payload's edup.ini");
        expectEq(plannedText(both, L"edup-flat.ini.base"), kTestFlatIni,
                 "edup-flat.ini.base is the payload's edup-flat.ini");
        expectEq(iniValue(plannedText(both, L"edup-flat.ini"), "fix.temporal_aa"), "off",
                 "the flat file it writes is the payload's, at its defaults");
    }
    {
        Options vrOpt = o;
        vrOpt.scope = "vr";
        const Plan plan = planInstall(baseSurvey(dir), vrOpt, vr);
        check(!plan.blocked && plan.nextState.scope == "vr" && plan.nextState.profile == "vr",
              "a fresh scope vr install takes the VR runtime and edup.ini", unifiedProblems(plan));
        check(writesLeaf(plan, L"edup.ini") && writesLeaf(plan, L"edup.ini.base") &&
              hasStep(plan, Action::WritePayload, nullptr, L"openvr_api.dll"), "and its base");
        check(!writesLeaf(plan, L"edup-flat.ini") && !writesLeaf(plan, L"edup-flat.ini.base"),
              "and writes neither flat file");
        expectEq(plannedText(plan, L"edup_profile.ini"), vr2, "with the scope vr descriptor");
    }
    {
        Survey s = baseSurvey(dir);
        s.haveOpenvrDir = false;
        Options flatOpt = o;
        flatOpt.scope = "flat";
        const Plan plan = planInstall(s, flatOpt, flat);
        check(!plan.blocked && plan.nextState.scope == "flat" && plan.nextState.profile == "flat",
              "a fresh flat installer installs scope flat", unifiedProblems(plan));
        check(writesLeaf(plan, L"edup-flat.ini") && writesLeaf(plan, L"edup-flat.ini.base"),
              "and writes edup-flat.ini with its base");
        check(!writesLeaf(plan, L"edup.ini") && !writesLeaf(plan, L"edup.ini.base") &&
              !hasStep(plan, Action::WritePayload, nullptr, L"openvr_api.dll"),
              "and nothing VR: no edup.ini, no base, no runtime");
        expectEq(plannedText(plan, L"edup_profile.ini"), flat2, "with the scope flat descriptor");
    }

    {   // Upgrades: a record with no scope reads its profile.
        Survey s = baseSurvey(dir);
        s.state.present = true;
        s.state.profile = "vr";
        s.iniPresent = true;
        s.iniText = kSharedIni;
        s.descriptorPresent = true;
        s.descriptorSha = sha256Bytes(vr1.data(), vr1.size());
        s.state.descriptorSha = s.descriptorSha;
        const Plan plan = planInstall(s, o, vr);
        check(!plan.blocked && plan.nextState.scope == "both", "an old VR record with no scope upgrades to scope both",
              unifiedProblems(plan));
        check(writesLeaf(plan, L"edup-flat.ini"), "and its flat settings file is seeded from edup.ini");
        check(notesMention(plan, "Creating edup-flat.ini from your edup.ini"), "the report says where it came from");
        expectEq(plannedText(plan, L"edup_profile.ini"), both2, "and the descriptor becomes scope both");
    }
    {
        Survey s = installedFlatSurvey(dir, flat);
        s.state.scope.clear();
        const Plan plan = planInstall(s, o, flat);
        check(!plan.blocked && plan.nextState.scope == "flat", "an old flat record with no scope upgrades to scope flat",
              unifiedProblems(plan));
    }

    {   // Scope changes. Both to flat goes through the runtime proofs, and no settings file is deleted.
        Options toFlat = o;
        toFlat.scope = "flat";
        const Plan plan = planInstall(recordedBothSurvey(dir, vr), toFlat, flat);
        check(!plan.blocked, "a recorded both install converts to flat through the proofs", unifiedProblems(plan));
        check(hasStep(plan, Action::Delete, L"openvr_api.dll", nullptr), "and the VR runtime is retired");
        check(!deletesLeaf(plan, L"edup.ini") && !deletesLeaf(plan, L"edup-flat.ini"),
              "no settings file is deleted by the scope change");
        check(plan.nextState.scope == "flat", "and records scope flat");
    }
    {   // Flat to both installs the runtime; edup-flat.ini stays.
        Survey s = installedFlatSurvey(dir, flat);
        s.flatIniPresent = true;
        s.flatIniText = kFlatOwnIni;
        s.flatBaseIniText = kFlatTemplate;
        Options both = o;
        both.scope = "both";
        const Plan plan = planInstall(s, both, vr);
        check(!plan.blocked && plan.nextState.scope == "both", "a flat install widens to scope both", unifiedProblems(plan));
        check(hasStep(plan, Action::WritePayload, nullptr, L"openvr_api.dll"), "and installs the VR runtime");
        check(writesLeaf(plan, L"edup.ini"), "and writes edup.ini beside the flat file");
        check(!deletesLeaf(plan, L"edup-flat.ini") && !deletesLeaf(plan, L"edup.ini"),
              "edup-flat.ini is kept, and nothing is deleted");
    }
    {   // Both to vr leaves edup-flat.ini and its base exactly where they are.
        Options vrOpt = o;
        vrOpt.scope = "vr";
        const Plan plan = planInstall(recordedBothSurvey(dir, vr), vrOpt, vr);
        check(!plan.blocked && plan.nextState.scope == "vr", "scope both narrows to vr", unifiedProblems(plan));
        check(!writesLeaf(plan, L"edup-flat.ini") && !writesLeaf(plan, L"edup-flat.ini.base") &&
              !deletesLeaf(plan, L"edup-flat.ini"),
              "edup-flat.ini and its base are left where they are");
        expectEq(plannedText(plan, L"edup_profile.ini"), vr2, "and the descriptor says vr");
    }
    {   // Vr to both seeds edup-flat.ini from edup.ini and writes its base.
        Survey s = recordedBothSurvey(dir, vr);
        s.state.scope = "vr";
        s.state.descriptorSha = sha256Bytes(vr2.data(), vr2.size());
        s.descriptorSha = s.state.descriptorSha;
        s.flatIniPresent = false;
        s.flatIniText.clear();
        s.flatBaseIniText.clear();
        Options both = o;
        both.scope = "both";
        const Plan plan = planInstall(s, both, vr);
        check(!plan.blocked && plan.nextState.scope == "both", "scope vr widens to both", unifiedProblems(plan));
        check(writesLeaf(plan, L"edup-flat.ini") && writesLeaf(plan, L"edup-flat.ini.base"),
              "the flat file is created from edup.ini, with its base");
        expectEq(plannedText(plan, L"edup_profile.ini"), both2, "and the descriptor says both");
    }
    {   // An older flat install's single base is no base for edup.ini: the VR merge is two-way.
        Survey s = installedFlatSurvey(dir, flat);
        s.state.scope.clear();
        s.baseIniText = kFlatTemplate;
        s.iniPresent = true;
        s.iniText = kSharedIni;
        s.flatIniPresent = true;
        s.flatIniText = kFlatOwnIni;
        Options both = o;
        both.scope = "both";
        const Plan plan = planInstall(s, both, vr);
        check(!plan.blocked, "a legacy flat record widens to both", unifiedProblems(plan));
        check(plan.merge.twoWay, "edup.ini merges two-way: the old flat-written base is not its base");
    }

    {   // Uninstall: the scope's settings files go with --remove-settings, and both bases always.
        const std::wstring udir = joinPath(scratch, L"scopes-uninstall");
        removeTree(udir);
        makeTree(joinPath(udir, L"edup_install"));
        writeAll(joinPath(udir, L"edup_install\\edup.ini.base"), kNextIni);
        writeAll(joinPath(udir, L"edup_install\\edup-flat.ini.base"), kFlatTemplate);
        Options gone = o;
        gone.removeSettings = true;
        const Plan removedBoth = planUninstall(recordedBothSurvey(udir, vr), gone);
        check(deletesLeaf(removedBoth, L"edup.ini") && deletesLeaf(removedBoth, L"edup-flat.ini"),
              "scope both: --remove-settings removes both settings files");
        check(deletesLeaf(removedBoth, L"edup.ini.base") && deletesLeaf(removedBoth, L"edup-flat.ini.base"),
              "and both bases");
        Survey vrOnly = recordedBothSurvey(udir, vr);
        // The descriptor on disk names the scope, so the scope vr install says so in both places.
        vrOnly.state.scope = "vr";
        vrOnly.descriptorSha = descriptorShaFor("vr");
        vrOnly.state.descriptorSha = descriptorShaFor("vr");
        const Plan removedVr = planUninstall(vrOnly, gone);
        check(deletesLeaf(removedVr, L"edup.ini") && !deletesLeaf(removedVr, L"edup-flat.ini"),
              "scope vr: --remove-settings removes edup.ini and leaves edup-flat.ini");
        check(deletesLeaf(removedVr, L"edup.ini.base") && deletesLeaf(removedVr, L"edup-flat.ini.base"),
              "and both bases still go");
    }
    {   // Planning writes nothing: every scope, both payloads and an uninstall are planned over real files.
        const std::wstring pdir = joinPath(scratch, L"scopes-plan");
        removeTree(pdir);
        makeTree(pdir);
        writeAll(joinPath(pdir, L"edup.ini"), kSharedIni);
        writeAll(joinPath(pdir, L"edup-flat.ini"), kFlatOwnIni);
        const std::string before = listing(pdir);
        const Survey s = diskSurvey(pdir);
        size_t steps = 0;
        for (const char* scope : {"both", "vr", "flat"}) {
            Options so = o;
            so.scope = scope;
            steps += planInstall(s, so, vr).steps.size();
            steps += planInstall(s, so, flat).steps.size();
        }
        Options gone = o;
        gone.removeSettings = true;
        steps += planUninstall(s, gone).steps.size();
        check(steps > 0, "the plans have steps to take");
        check(listing(pdir) == before, "and planning changed nothing in the folder", listing(pdir));
    }
}

static void testState() {
    printf("\nthe install record\n");
    InstallState state;
    state.edvrVersion = "v0.10.1";
    state.installedUtc = "2026-08-27T12:00:00Z";
    state.storeSource = L"Epic";
    state.openvrDir = L"Openvr\\win64";
    trecord(state, "graphics", "1234");
    state.chainTarget = L"d3d11_edhm.dll";
    state.chainMod = L"EDHM";
    trecord(state, "runtime", "5678");
    state.openvrOrigName = L"openvr_api_orig.dll";
    state.openvrOrigSha = "9abc";
    state.iniSha = "def0";
    trecord(state, "xess", "xess-runtime");
    trecord(state, "xess_license", "xess-license");
    trecord(state, "xess_third_party", "xess-notices");

    const InstallState back = parseState(serializeState(state));
    check(back.present, "a written record reads back as present");
    expectEq(back.edvrVersion, state.edvrVersion, "the version survives");
    check(back.storeSource == L"Epic", "the recorded store survives serialization and parsing");
    check(parseState("[edvr]\r\nversion = test\r\nstore_source = another-store\r\n").storeSource.empty(),
          "an unknown store is not accepted as authoritative install metadata");
    state.storeSource = L"another-store";
    check(serializeState(state).find("store_source") == std::string::npos,
          "an unknown store is not written into the install record");
    state.storeSource = L"Frontier launcher";
    check(parseState(serializeState(state)).storeSource == L"Frontier launcher",
          "the canonical Frontier launcher source survives serialization and parsing");
    expectEq(toUtf8(back.chainTarget), "d3d11_edhm.dll", "the chain target survives");
    expectEq(toUtf8(back.openvrDir), "Openvr\\win64", "the openvr folder survives");
    expectEq(back.openvrOrigSha, "9abc", "the original runtime's hash survives");
    expectEq(back.shaOf("xess"), state.shaOf("xess"), "the XeSS runtime ownership survives");
    expectEq(back.shaOf("xess_license"), state.shaOf("xess_license"), "the XeSS license ownership survives");
    expectEq(back.shaOf("xess_third_party"), state.shaOf("xess_third_party"), "the XeSS third-party ownership survives");
    check(!parseState("").present, "an empty record is not a record");
    check(!parseState("[edvr]\r\nsomething = else\r\n").present,
          "a file that merely parses is not a record either");
}

// Two plans are the same when their steps (action, paths, item, text) and notes are.
static bool samePlan(const Plan& a, const Plan& b) {
    if (a.steps.size() != b.steps.size() || a.notes != b.notes || a.problems != b.problems) {
        printf("  (plans differ: %zu/%zu steps, %zu/%zu notes)\n", a.steps.size(), b.steps.size(), a.notes.size(), b.notes.size());
        return false;
    }
    for (size_t i = 0; i < a.steps.size(); ++i) {
        const Step& x = a.steps[i];
        const Step& y = b.steps[i];
        // The install record's own text may differ: a migrated record also keeps the original runtime it was found beside.
        const bool record = _wcsicmp(leafOf(x.to).c_str(), L"state.ini") == 0;
        if (x.action != y.action || x.from != y.from || x.to != y.to || x.item != y.item || (!record && x.text != y.text)) {
            printf("  (step %zu differs: %s | %s)\n", i, toUtf8(x.to).c_str(), x.why.c_str());
            return false;
        }
    }
    return true;
}

// Install records keyed by file id: round trip, migration of a record-less state.ini, refusal of an unsafe path, removal of a dropped
// id, and an uninstall that needs no payload.
static void testInstallRecords() {
    printf("\ninstall records keyed by file id\n");
    const std::wstring dir = L"C:\\Games\\ED\\Products\\elite-dangerous-odyssey-64";

    {   // Round trip: every field of a record survives serialize and parse.
        InstallState st;
        st.edvrVersion = "v9";
        st.scope = "both";
        trecord(st, "graphics", "g-sha");
        FileRecord r;
        r.id = "runtime"; r.root = "openvr"; r.path = "openvr_api.dll"; r.existing = "runtime";
        r.sha256 = "r-sha"; r.beforeSha256 = "orig-sha"; r.backup = L"edup_backup\\20261112-101010\\openvr_api.dll";
        st.put(r);
        const InstallState back = parseState(serializeState(st));
        const FileRecord* g = back.file("graphics");
        const FileRecord* rt = back.file("runtime");
        check(g && g->root == "game" && g->path == "d3d11.dll" && g->existing == "chain" && g->sha256 == "g-sha",
              "a record's root, path, behaviour and hash round-trip");
        check(rt && rt->beforeSha256 == "orig-sha" && rt->backup == r.backup && rt->root == "openvr",
              "and so do the displaced file's hash and its backup");
        check(back.refusedRecords.empty(), "nothing is refused");
    }
    {   // The legacy sections written beside the records agree with the migration table: stripped of [file.*], they read back the same.
        InstallState st;
        st.edvrVersion = "v9"; st.scope = "both"; st.openvrDir = L"Openvr\\win64";
        const char* ids[] = {"graphics", "runtime", "openxr_loader", "openxr_license", "dlss", "xess", "xess_license", "xess_third_party"};
        for (const char* id : ids) trecord(st, id, std::string("sha-") + id);
        std::string text = serializeState(st), stripped;
        size_t pos = 0; bool skip = false;
        while (pos < text.size()) {
            size_t end = text.find('\n', pos);
            end = end == std::string::npos ? text.size() : end + 1;
            const std::string line = text.substr(pos, end - pos);
            if (line.compare(0, 1, "[") == 0) skip = line.compare(0, 6, "[file.") == 0;
            if (!skip) stripped += line;
            pos = end;
        }
        const InstallState migrated = parseState(stripped);
        bool all = true;
        for (const char* id : ids) all &= migrated.shaOf(id) == std::string("sha-") + id;
        check(all, "the compatibility sections read back as the same records");
    }
    {   // An installer 0.22 state.ini, as a literal: no file sections, hashes in component fields.
        const std::string old =
            "[edvr]\r\nversion = v0.22.0\r\nprofile = vr\r\nscope = both\r\ndescriptor_sha256 = dd\r\nopenvr_dir = Openvr\\win64\r\n"
            "[d3d11]\r\nsha256 = gg\r\nchain_target = d3d11_edhm.dll\r\nchain_mod = EDHM\r\n"
            "[openvr]\r\nsha256 = rr\r\norig_name = openvr_api_orig.dll\r\norig_sha256 = oo\r\n"
            "[ngx]\r\nsha256 = nn\r\n[xess]\r\nsha256 = xx\r\nlicense_sha256 = xl\r\nthird_party_sha256 = xt\r\n"
            "[ini]\r\nsha256 = ii\r\n[native]\r\ngraphics_sha256 = gg\r\nruntime_sha256 = rr\r\nloader_sha256 = ll\r\n"
            "license_sha256 = cc\r\nconfig_sha256 = ff\r\n";
        const InstallState m = parseState(old);
        check(m.present && m.files.size() == 9, "an old state.ini is read into nine records");
        const FileRecord* rt = m.file("runtime");
        check(rt && rt->root == "openvr" && rt->path == "openvr_api.dll" && rt->existing == "runtime" && rt->sha256 == "rr" &&
              rt->beforeSha256 == "oo" && toUtf8(rt->backup) == "Openvr\\win64\\openvr_api_orig.dll",
              "the runtime record keeps the original kept beside it");
        check(m.file("openxr_loader") && m.file("openxr_loader")->existing == "replace" && m.file("dlss")->existing == "owned" &&
              m.file("settings_vr") && m.file("settings_vr")->sha256 == "ii",
              "behaviours and the settings file come from the historical layout");
        // The same plan as a state built record by record.
        const PayloadInfo p = testPayload(kNextIni);
        Survey a = baseSurvey(dir), b = baseSurvey(dir);
        for (Survey* s : {&a, &b}) {
            s->openvrCurrent = fakeDll(DllKind::Edvr, joinPath(s->game.openvrDir, L"openvr_api.dll"), "rr");
            s->openvrOrig = fakeDll(DllKind::OpenVrRuntime, joinPath(s->game.openvrDir, L"openvr_api_orig.dll"), "oo");
            s->d3d11 = fakeDll(DllKind::Edvr, joinPath(dir, L"d3d11.dll"), "gg");
            s->openxrLoader = fakeDll(DllKind::Foreign, joinPath(s->game.openvrDir, L"openxr_loader.dll"), "ll");
            s->ngx = fakeDll(DllKind::Foreign, joinPath(dir, L"nvngx_dlss.dll"), "nn");
            s->descriptorPresent = true; s->descriptorSha = descriptorShaFor("both");
        }
        a.state = m;
        b.state.present = true; b.state.scope = "both"; b.state.profile = "vr"; b.state.openvrDir = L"Openvr\\win64";
        b.state.openvrOrigName = L"openvr_api_orig.dll"; b.state.openvrOrigSha = "oo";
        b.state.edvrVersion = m.edvrVersion; b.state.descriptorSha = m.descriptorSha; b.state.iniSha = m.iniSha;
        b.state.chainTarget = m.chainTarget; b.state.chainMod = m.chainMod; b.state.nativeConfigSha = m.nativeConfigSha;
        b.state.nativeOriginalName = m.nativeOriginalName; b.state.nativeOriginalSha = m.nativeOriginalSha;
        trecord(b.state, "settings_vr", "ii");
        trecord(b.state, "graphics", "gg"); trecord(b.state, "runtime", "rr"); trecord(b.state, "openxr_loader", "ll");
        trecord(b.state, "openxr_license", "cc"); trecord(b.state, "dlss", "nn"); trecord(b.state, "xess", "xx");
        trecord(b.state, "xess_license", "xl"); trecord(b.state, "xess_third_party", "xt");
        check(samePlan(planUninstall(a, testOptions()), planUninstall(b, testOptions())),
              "an old-format record plans the same uninstall as the records it migrates to");
        check(samePlan(planInstall(a, testOptions(), p), planInstall(b, testOptions(), p)),
              "and the same update");
    }
    {   // A hand-edited path that leaves its root is refused on load and again in the planner, and nothing outside is touched.
        const std::string text =
            "[edvr]\r\nversion = v9\r\nscope = both\r\n[file.evil]\r\nroot = game\r\npath = ../../Windows/x.dll\r\nexisting = replace\r\nsha256 = aa\r\n"
            "[file.worse]\r\nroot = nowhere\r\npath = x.dll\r\nexisting = replace\r\nsha256 = aa\r\n"
            "[file.drive]\r\nroot = game\r\npath = C:/x.dll\r\nexisting = replace\r\nsha256 = aa\r\n";
        const InstallState st = parseState(text);
        check(st.files.empty() && st.refusedRecords.size() == 3, "an escaping path, an unknown root and a drive are refused on load");
        Survey s = baseSurvey(dir);
        FileRecord bad;
        bad.id = "evil"; bad.root = "game"; bad.path = "../evil.dll"; bad.existing = "replace"; bad.sha256 = "aa";
        s.state.present = true; s.state.put(bad);
        const Plan un = planUninstall(s, testOptions());
        bool touched = false;
        for (const Step& st2 : un.steps) touched |= st2.from.find(L"evil") != std::wstring::npos || st2.to.find(L"evil") != std::wstring::npos;
        check(!touched && notesMention(un, "outside its folder"), "a record that escapes its root is not followed by the planner, and says so");
    }
    {   // Uninstall from the records alone: no payload loaded.
        Survey s = baseSurvey(dir);
        s.state.present = true; s.state.scope = "both";
        trecord(s.state, "openxr_loader", "ll"); trecord(s.state, "openxr_license", "cc");
        trecord(s.state, "dlss", "nn"); trecord(s.state, "xess", "xx");
        s.openxrLoader = fakeDll(DllKind::Foreign, joinPath(s.game.openvrDir, L"openxr_loader.dll"), "ll");
        s.openxrLicense = fakeDll(DllKind::Foreign, joinPath(s.game.openvrDir, L"OPENXR-LOADER-LICENSE.txt"), "edited");
        s.ngx = fakeDll(DllKind::Foreign, joinPath(dir, L"nvngx_dlss.dll"), "nn");
        s.xess = fakeDll(DllKind::Foreign, joinPath(dir, L"libxess.dll"), "xx");
        const Plan un = planUninstall(s, testOptions());
        check(hasStep(un, Action::Delete, L"openxr_loader.dll", nullptr) && hasStep(un, Action::Backup, L"openxr_loader.dll", nullptr),
              "uninstall with no payload removes a recorded file whose hash still matches, backed up first");
        check(hasStep(un, Action::Delete, L"nvngx_dlss.dll", nullptr) && hasStep(un, Action::Delete, L"libxess.dll", nullptr),
              "and the vendor files it placed");
        check(!hasStep(un, Action::Delete, L"OPENXR-LOADER-LICENSE.txt", nullptr) && notesMention(un, "Keeping a changed OpenXR file"),
              "an edited copy is kept, with a note");
    }
    {   // Update: an id the manifest dropped is backed up and removed when its hash matches, kept (and said so) when it was edited.
        const PayloadInfo p = testPayload(kNextIni);
        FileRecord legacy;
        legacy.id = "old_tool"; legacy.root = "game"; legacy.path = "old_tool.dll"; legacy.existing = "replace"; legacy.sha256 = "ot";
        Survey s = baseSurvey(dir);
        s.state.present = true; s.state.scope = "both"; s.state.profile = "vr"; s.state.put(legacy);
        s.targets.push_back(fakeDll(DllKind::Foreign, joinPath(dir, L"old_tool.dll"), "ot"));
        const Plan removed = planInstall(s, testOptions(), p);
        check(!removed.blocked && hasStep(removed, Action::Backup, L"old_tool.dll", nullptr) &&
              hasStep(removed, Action::Delete, L"old_tool.dll", nullptr) && removed.nextState.shaOf("old_tool").empty(),
              "a dropped id whose file still matches its record is backed up, removed on update, and leaves the record");
        s.targets.back().sha256 = "edited";
        const Plan kept = planInstall(s, testOptions(), p);
        check(!hasStep(kept, Action::Delete, L"old_tool.dll", nullptr) && notesMention(kept, "no longer places it") &&
              !notesMention(kept, "Keeping a changed") && kept.nextState.shaOf("old_tool").empty(),
              "an edited copy of a dropped id is kept, with a note of its own");
        // A vendor file this payload has no bytes for stays: a build without the SDK leaves it out of its manifest entirely.
        Survey u = baseSurvey(dir);
        u.state.present = true; u.state.scope = "both"; u.state.profile = "vr";
        trecord(u.state, "dlss", "nn");
        u.ngx = fakeDll(DllKind::Foreign, joinPath(dir, L"nvngx_dlss.dll"), "nn");
        const Plan stays = planInstall(u, testOptions(), testPayload(kNextIni));
        check(!hasStep(stays, Action::Delete, L"nvngx_dlss.dll", nullptr) && !stays.nextState.shaOf("dlss").empty(),
              "a vendor file the payload has no bytes for stays, and stays recorded");
    }
    {   // What a plan records: where, how, what was written, and the foreign file it displaced.
        PayloadInfo p = testPayload(kNextIni);
        Survey s = baseSurvey(dir);
        s.openvrCurrent = fakeDll(DllKind::Foreign, joinPath(s.game.openvrDir, L"openxr_loader.dll"), "x");  // keeps the survey simple
        s.openxrLoader = fakeDll(DllKind::Foreign, joinPath(s.game.openvrDir, L"openxr_loader.dll"), "their-loader");
        const Plan plan = planInstall(s, testOptions(), p);
        const FileRecord* l = plan.nextState.file("openxr_loader");
        check(l && l->root == "openvr" && l->path == "openxr_loader.dll" && l->existing == "replace" && l->sha256 == tsha(p, "openxr_loader") &&
              l->beforeSha256 == "their-loader" && toUtf8(l->backup).find("edup_backup") == 0,
              "a replaced file's record names its place, behaviour, hash, and the backup of what it displaced");
        check(plan.nextState.file("graphics") && plan.nextState.file("settings_vr") && plan.nextState.file("settings_flat"),
              "every placed file has a record, settings included");
    }
}

static void taddExtra(PayloadInfo& p, const std::string& id, TargetRoot root, const std::string& path, ExistingMode existing,
                      unsigned profiles, bool nvidia, const std::string& sha);   // defined with the manifest-as-payload cases

// A junction at `link` to `target`, made the way a user would (mklink /J), or false when the rig could not make one.
static bool makeJunction(const std::wstring& link, const std::wstring& target) {
    wchar_t systemDir[MAX_PATH]{};
    GetSystemDirectoryW(systemDir, MAX_PATH);
    std::wstring command = L"\"" + joinPath(systemDir, L"cmd.exe") + L"\" /c mklink /J \"" + link + L"\" \"" + target + L"\"";
    std::vector<wchar_t> buffer(command.begin(), command.end());
    buffer.push_back(0);
    STARTUPINFOW si{};
    si.cb = sizeof(si);
    PROCESS_INFORMATION pi{};
    if (!CreateProcessW(nullptr, buffer.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi)) return false;
    WaitForSingleObject(pi.hProcess, 15000);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    const DWORD attributes = GetFileAttributesW(link.c_str());
    return attributes != INVALID_FILE_ATTRIBUTES && (attributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0;
}

static bool makeEdhmFileLink(const std::wstring& link, const std::wstring& target, const char* what) {
    const bool linked = CreateSymbolicLinkW(link.c_str(), target.c_str(),
                                           SYMBOLIC_LINK_FLAG_ALLOW_UNPRIVILEGED_CREATE) != FALSE;
    const DWORD error = linked ? ERROR_SUCCESS : GetLastError();
    const bool ci = GetEnvironmentVariableW(L"CI", nullptr, 0) != 0 ||
                    GetEnvironmentVariableW(L"GITHUB_ACTIONS", nullptr, 0) != 0;
    if (!linked && error == ERROR_PRIVILEGE_NOT_HELD && !ci) {
        printf("  skip  %s: file symlink privilege is unavailable (required in CI)\n", what);
        return false;
    }
    check(linked, what, "CreateSymbolicLinkW error " + std::to_string(error));
    return linked;
}

static void testEdhmLinkedIncludes(const std::wstring& scratch) {
    const std::wstring game = joinPath(scratch, L"linked_include_game");
    const std::wstring configs = joinPath(scratch, L"linked_include_configs");
    const std::wstring dirLink = joinPath(game, L"EDHM-ini");
    const std::wstring cycle = joinPath(configs, L"back");
    const std::wstring source = joinPath(configs, L"settings.txt");
    const std::wstring first = joinPath(configs, L"a.ini");
    const std::wstring compatible = joinPath(configs, L"b.ini");
    const std::wstring alias = joinPath(configs, L"c.ini");
    const std::wstring user = joinPath(game, L"d3dx_user.ini");
    makeTree(game);
    makeTree(configs);
    const std::string root = "[Include]\r\ninclude_recursive = EDHM-ini\r\n"
                             "[Device]\r\nupscaling = 0\r\nupscaling = 1\r\n";
    check(writeAll(joinPath(game, L"d3dx.ini"), root) &&
              writeAll(source, "[System]\r\nallow_platform_update = 0\r\n") &&
              writeAll(first, "[System]\r\nallow_platform_update = 0\r\n"),
          "linked includes: write the root and outside-game settings");
    const bool linkedDir = makeJunction(dirLink, configs);
    check(linkedDir, "linked includes: create a directory junction");
    if (linkedDir) {
        const auto linked = evaluateEdhmD3dxCompat(game, root);
        check(linked.complete() && !linked.satisfied && linked.upscalingOk &&
                  linked.allowPlatformUpdateOverrideFile == "EDHM-ini\\a.ini",
              "linked includes: read settings through a junction outside the game",
              linked.incompleteReason);

        const bool linkedCycle = makeJunction(cycle, game);
        check(linkedCycle, "linked includes: create a junction back to the game root");
        if (linkedCycle) {
            const auto cyclic = evaluateEdhmD3dxCompat(game, root);
            check(cyclic.complete() && cyclic.upscalingOk &&
                      cyclic.allowPlatformUpdateOverrideFile == "EDHM-ini\\a.ini",
                  "linked includes: a directory cycle terminates without re-parsing root d3dx.ini",
                  cyclic.incompleteReason);
            RemoveDirectoryW(cycle.c_str());
        }

        check(DeleteFileW(first.c_str()) != FALSE, "linked includes: replace the ordinary include with a file symlink");
        if (makeEdhmFileLink(first, source, "linked includes: create a file symlink")) {
            const auto fileLinked = evaluateEdhmD3dxCompat(game, root);
            check(fileLinked.complete() && !fileLinked.satisfied &&
                      fileLinked.allowPlatformUpdateOverrideFile == "EDHM-ini\\a.ini",
                  "linked includes: read settings through a file symlink", fileLinked.incompleteReason);

            check(writeAll(compatible, "[System]\r\nallow_platform_update = 1\r\n"),
                  "linked includes: put a compatible override between two aliases of the same file");
            if (makeEdhmFileLink(alias, source, "linked includes: create a second file alias")) {
                const auto aliased = evaluateEdhmD3dxCompat(game, root);
                check(aliased.complete() && aliased.satisfied,
                      "linked includes: a later alias cannot reapply the same include", aliased.incompleteReason);
            }

            if (makeEdhmFileLink(user, compatible, "linked includes: create the default user-config symlink")) {
                const std::string ordered = "[Include]\r\ninclude = EDHM-ini\\b.ini\r\ninclude = EDHM-ini\\a.ini\r\n";
                const auto userLast = evaluateEdhmD3dxCompat(game, ordered);
                check(userLast.complete() && userLast.satisfied,
                      "linked includes: a user-config symlink still applies last", userLast.incompleteReason);

                check(DeleteFileW(compatible.c_str()) != FALSE, "linked includes: remove the user-config target");
                const auto dangling = evaluateEdhmD3dxCompat(game, "");
                check(!dangling.complete() && dangling.incompleteReason.find("d3dx_user.ini: ") == 0,
                      "linked includes: a dangling user-config symlink fails closed and names the link",
                      dangling.incompleteReason);
            }
        }
    }
    DeleteFileW(user.c_str());
    DeleteFileW(alias.c_str());
    DeleteFileW(first.c_str());
    RemoveDirectoryW(dirLink.c_str());
    removeTree(game);
    removeTree(configs);
}

// Fixes from the schema-2 review (docs\design-manifest-schema2-2026-11-12.md): vendor files a build lacks, nested targets, containment,
// backup names, a file placed at a new target, and the proofs a flat conversion accepts.
static void testSchemaReviewFixes(const std::wstring& scratch) {
    printf("\nschema 2 review fixes\n");
    const std::wstring dir = L"C:\\Games\\ED\\Products\\elite-dangerous-odyssey-64";

    {   // A build with no DLSS or XeSS bytes leaves them out of its manifest altogether; an update must not take an earlier install's
        // copies away. The payload here is built that way: the ids are absent, not listed.
        const PayloadInfo p = testPayload(kNextIni);
        check(!p.find("dlss") && !p.find("xess") && !p.find("xess_license") && !p.find("xess_third_party"),
              "the SDK-less payload does not mention the vendor files");
        Survey s = baseSurvey(dir);
        s.state.present = true; s.state.scope = "both"; s.state.profile = "vr";
        trecord(s.state, "dlss", "nn"); trecord(s.state, "xess", "xx"); trecord(s.state, "xess_license", "xl");
        trecord(s.state, "xess_third_party", "xt");
        s.ngx = fakeDll(DllKind::Foreign, joinPath(dir, L"nvngx_dlss.dll"), "nn");
        s.xess = fakeDll(DllKind::Foreign, joinPath(dir, L"libxess.dll"), "xx");
        s.xessLicense = fakeDll(DllKind::Foreign, joinPath(dir, L"INTEL-XESS-LICENSE.txt"), "xl");
        s.xessThirdParty = fakeDll(DllKind::Foreign, joinPath(dir, L"INTEL-XESS-THIRD-PARTY.txt"), "xt");
        const Plan plan = planInstall(s, testOptions(), p);
        check(!plan.blocked, "an update from an SDK-less build plans", unifiedProblems(plan));
        bool deletes = false;
        for (const Step& st : plan.steps) deletes |= st.action == Action::Delete && st.from.find(dir) == 0 && leafOf(st.from) != L"edup_profile.ini";
        check(!deletes, "and deletes none of the vendor files an earlier install placed");
        check(!plan.nextState.shaOf("dlss").empty() && !plan.nextState.shaOf("xess").empty() &&
              !plan.nextState.shaOf("xess_license").empty() && !plan.nextState.shaOf("xess_third_party").empty(),
              "each stays recorded");
        check(notesMention(plan, "carries no DLSS runtime") && notesMention(plan, "left where it is"), "and the plan says it is left where it is");
        const Plan un = planUninstall(s, testOptions());
        check(hasStep(un, Action::Delete, L"nvngx_dlss.dll", nullptr) && hasStep(un, Action::Delete, L"libxess.dll", nullptr),
              "an uninstall still removes them, by the hash rule");
    }

    {   // AMD's FSR 4 runtime travels as XeSS's does: placed with its notice, a foreign copy left alone, removed by the hash rule,
        // and refused whole without its notice.
        PayloadInfo p = testPayload(kNextIni);
        tset(p, "fsr4_loader", "amd-loader-new");
        tset(p, "fsr4_upscaler", "amd-upscaler-new");
        tset(p, "fsr4_license", "amd-license-new");
        Survey s = baseSurvey(dir);
        s.state.present = true; s.state.scope = "both"; s.state.profile = "vr";
        const Plan fresh = planInstall(s, testOptions(), p);
        check(!fresh.blocked && hasStep(fresh, Action::WritePayload, nullptr, L"amd_fidelityfx_loader_dx12.dll") &&
              hasStep(fresh, Action::WritePayload, nullptr, L"amd_fidelityfx_upscaler_dx12.dll") &&
              hasStep(fresh, Action::WritePayload, nullptr, L"AMD-FIDELITYFX-LICENSE.txt") &&
              fresh.nextState.shaOf("fsr4_loader") == tsha(p, "fsr4_loader") && !fresh.nextState.shaOf("fsr4_license").empty(),
              "the FSR 4 runtime and its licence are placed and recorded", unifiedProblems(fresh));
        Survey foreign = s;
        foreign.targets.push_back(fakeDll(DllKind::Foreign, joinPath(dir, L"amd_fidelityfx_loader_dx12.dll"), "someone-elses"));
        const Plan kept = planInstall(foreign, testOptions(), p);
        check(!kept.blocked && !hasStep(kept, Action::WritePayload, nullptr, L"amd_fidelityfx_loader_dx12.dll") &&
              notesMention(kept, "A different amd_fidelityfx_loader_dx12.dll is present; left alone") && kept.nextState.shaOf("fsr4_loader").empty(),
              "a foreign FSR 4 loader is left alone and not recorded");
        Survey ours = s;
        trecord(ours.state, "fsr4_loader", "amd-loader-new");
        trecord(ours.state, "fsr4_upscaler", "amd-upscaler-new");
        trecord(ours.state, "fsr4_license", "amd-license-new");
        ours.targets.push_back(fakeDll(DllKind::Foreign, joinPath(dir, L"amd_fidelityfx_loader_dx12.dll"), "amd-loader-new"));
        ours.targets.push_back(fakeDll(DllKind::Foreign, joinPath(dir, L"amd_fidelityfx_upscaler_dx12.dll"), "amd-upscaler-new"));
        ours.targets.push_back(fakeDll(DllKind::Foreign, joinPath(dir, L"AMD-FIDELITYFX-LICENSE.txt"), "amd-license-new"));
        const Plan un = planUninstall(ours, testOptions());
        check(hasStep(un, Action::Delete, L"amd_fidelityfx_loader_dx12.dll", nullptr) &&
              hasStep(un, Action::Delete, L"amd_fidelityfx_upscaler_dx12.dll", nullptr) &&
              hasStep(un, Action::Delete, L"AMD-FIDELITYFX-LICENSE.txt", nullptr),
              "an uninstall removes the FSR 4 files ED-UP placed, by the hash rule");
        PayloadInfo noNotice = p;
        tdrop(noNotice, "fsr4_license");
        const Plan refused = planInstall(s, testOptions(), noNotice);
        check(refused.blocked && refused.steps.empty() && notesMention(refused, "FSR 4 runtime lacks its license notice"),
              "an FSR 4 runtime without AMD's licence is not installed");

        // A full FidelityFX payload with frame generation places and names amd_fidelityfx_framegeneration_dx12.dll,
        // leaves a foreign copy alone, removes ED-UP's copy by hash, keeps it on older manifests without fsr_fg,
        // and refuses fsr_fg without the loader or licence it ships with.
        PayloadInfo withFg = p;
        tset(withFg, "fsr_fg", "amd-fg-new");
        const Plan freshFg = planInstall(s, testOptions(), withFg);
        check(!freshFg.blocked && hasStep(freshFg, Action::WritePayload, nullptr, L"amd_fidelityfx_framegeneration_dx12.dll") &&
              freshFg.nextState.shaOf("fsr_fg") == tsha(withFg, "fsr_fg") &&
              notesMention(freshFg, "Placing amd_fidelityfx_framegeneration_dx12.dll (AMD's FidelityFX Frame Generation runtime, for FSR frame generation)."),
              "FidelityFX frame generation is placed, recorded and named in the plan notes", unifiedProblems(freshFg));
        Survey foreignFg = s;
        foreignFg.targets.push_back(fakeDll(DllKind::Foreign, joinPath(dir, L"amd_fidelityfx_framegeneration_dx12.dll"), "someone-elses-fg"));
        const Plan keptFg = planInstall(foreignFg, testOptions(), withFg);
        check(!keptFg.blocked && !hasStep(keptFg, Action::WritePayload, nullptr, L"amd_fidelityfx_framegeneration_dx12.dll") &&
              notesMention(keptFg, "A different amd_fidelityfx_framegeneration_dx12.dll is present; left alone") &&
              keptFg.nextState.shaOf("fsr_fg").empty(),
              "a foreign FidelityFX frame generation DLL is left alone and not recorded");
        Survey oursFg = ours;
        trecord(oursFg.state, "fsr_fg", "amd-fg-new");
        oursFg.targets.push_back(fakeDll(DllKind::Foreign, joinPath(dir, L"amd_fidelityfx_framegeneration_dx12.dll"), "amd-fg-new"));
        const Plan unFg = planUninstall(oursFg, testOptions());
        check(hasStep(unFg, Action::Delete, L"amd_fidelityfx_framegeneration_dx12.dll", nullptr) &&
              notesMention(unFg, "Removing amd_fidelityfx_framegeneration_dx12.dll (AMD's FidelityFX Frame Generation runtime, which ED-UP placed)."),
              "an uninstall removes ED-UP's FidelityFX frame generation DLL by hash with its blurb");
        const Plan olderManifestKeepFg = planInstall(oursFg, testOptions(), p);
        check(!olderManifestKeepFg.blocked && !hasStep(olderManifestKeepFg, Action::Delete, L"amd_fidelityfx_framegeneration_dx12.dll", nullptr) &&
              olderManifestKeepFg.nextState.shaOf("fsr_fg") == "amd-fg-new" &&
              notesMention(olderManifestKeepFg, "This installer carries no FSR 4 runtime; the amd_fidelityfx_framegeneration_dx12.dll a previous one placed is left where it is."),
              "an older manifest without fsr_fg leaves an earlier install's frame generation DLL and record intact",
              unifiedProblems(olderManifestKeepFg));
        PayloadInfo fgNoLoader = testPayload(kNextIni);
        tset(fgNoLoader, "fsr_fg", "amd-fg-new");
        tset(fgNoLoader, "fsr4_license", "amd-license-new");
        const Plan refusedNoLoader = planInstall(s, testOptions(), fgNoLoader);
        check(refusedNoLoader.blocked && refusedNoLoader.steps.empty() &&
              problemMentions(refusedNoLoader, "FSR frame generation runtime lacks the FSR 4 loader or its license notice"),
              "FidelityFX frame generation without the FSR 4 loader is not installed");
        PayloadInfo fgAlone = testPayload(kNextIni);
        tset(fgAlone, "fsr_fg", "amd-fg-new");
        const Plan refusedAlone = planInstall(s, testOptions(), fgAlone);
        check(refusedAlone.blocked && refusedAlone.steps.empty() &&
              problemMentions(refusedAlone, "FSR frame generation runtime lacks the FSR 4 loader or its license notice"),
              "FidelityFX frame generation alone without loader or licence is not installed");
        PayloadInfo fgNoNotice = withFg;
        tdrop(fgNoNotice, "fsr4_license");
        const Plan refusedFgNoNotice = planInstall(s, testOptions(), fgNoNotice);
        check(refusedFgNoNotice.blocked && refusedFgNoNotice.steps.empty() &&
              problemMentions(refusedFgNoNotice, "FSR 4 runtime lacks its license notice"),
              "a full FidelityFX runtime with frame generation is refused without AMD's licence");
    }

    {   // A target below the root: the planner makes its folder, and the plan applies.
        PayloadInfo p = testPayload(kNextIni);
        taddExtra(p, "nested", TargetRoot::Game, "sub/deeper/x.dll", ExistingMode::Replace, 0, false, "nested-sha");
        const Plan fake = planInstall(baseSurvey(dir), testOptions(), p);
        check(hasStep(fake, Action::MakeDir, nullptr, L"deeper"), "a nested target gets a MakeDir for its folder");
        const std::wstring game = joinPath(joinPath(scratch, L"schema-review"), L"nested");
        layOutScratchGame(game);
        const Plan plan = planInstall(scratchSurvey(game), testOptions(), p);
        const ApplyResult result = applyPlan(plan, [&](const std::string& item, const void** data, size_t* size) {
            const PayloadFileEntry* e = p.find(item);
            if (!e) return false;
            *data = e->data;
            *size = e->size;
            return true;
        });
        check(result.ok, "a plan with a nested target applies", result.error);
        expectEq(readAll(joinPath(game, L"sub\\deeper\\x.dll")), "bytes of nested", "and the file is where the manifest said");
    }

    {   // The resolved path stays inside its root: a junction between the root and the file refuses the file, for the manifest and
        // for a record. The root itself may be a junction.
        const std::wstring root = joinPath(scratch, L"schema-review");
        removeTree(root);
        const std::wstring game = joinPath(root, L"game");
        const std::wstring elsewhere = joinPath(root, L"elsewhere");
        layOutScratchGame(game);
        makeTree(elsewhere);
        writeAll(joinPath(elsewhere, L"y.dll"), "RECORDED-COPY");
        const std::wstring link = joinPath(game, L"link");
        const bool linked = makeJunction(link, elsewhere);
        check(linked, "the rig made a junction to test with");
        if (linked) {
            PayloadInfo p = testPayload(kNextIni);
            taddExtra(p, "through", TargetRoot::Game, "link/x.dll", ExistingMode::Replace, 0, false, "through-sha");
            const Plan plan = planInstall(scratchSurvey(game), testOptions(), p);
            check(!hasStep(plan, Action::WritePayload, nullptr, L"x.dll") && problemMentions(plan, "leaves its folder"),
                  "a manifest target through a junction is refused with a problem, and not written");
            check(hasStep(plan, Action::WritePayload, nullptr, L"d3d11.dll"), "while the other files are placed");

            Survey s = scratchSurvey(game);
            s.state.present = true; s.state.scope = "both";
            FileRecord r;
            r.id = "through"; r.root = "game"; r.path = "link/y.dll"; r.existing = "replace";
            r.sha256 = sha256File(joinPath(elsewhere, L"y.dll"));
            s.state.put(r);
            const Plan un = planUninstall(s, testOptions());
            bool touched = false;
            for (const Step& st : un.steps) touched |= st.from.find(L"y.dll") != std::wstring::npos || st.to.find(L"y.dll") != std::wstring::npos;
            check(!touched && notesMention(un, "outside its folder"), "a record whose path runs through a junction is not followed");
            const Plan update = planInstall(s, testOptions(), testPayload(kNextIni));
            touched = false;
            for (const Step& st : update.steps) touched |= st.from.find(L"y.dll") != std::wstring::npos || st.to.find(L"y.dll") != std::wstring::npos;
            check(!touched, "nor by an update");

            // The root itself reached through a junction is fine.
            const std::wstring rootLink = joinPath(root, L"rootlink");
            if (makeJunction(rootLink, game)) {
                const Plan viaRoot = planInstall(scratchSurvey(rootLink), testOptions(), testPayload(kNextIni));
                check(hasStep(viaRoot, Action::WritePayload, nullptr, L"d3d11.dll") && !problemMentions(viaRoot, "leaves its folder"),
                      "a game folder that is itself a junction still takes its files");
                RemoveDirectoryW(rootLink.c_str());
            } else {
                check(false, "the rig made a junction for the root");
            }
            RemoveDirectoryW(link.c_str());
        }
    }

    {   // Two records sharing a leaf are backed up under different names on an uninstall.
        Survey s = baseSurvey(dir);
        s.state.present = true; s.state.scope = "both";
        FileRecord a, b;
        a.id = "shared_a"; a.root = "game"; a.path = "x.dll"; a.existing = "replace"; a.sha256 = "aa";
        b.id = "shared_b"; b.root = "openvr"; b.path = "x.dll"; b.existing = "replace"; b.sha256 = "bb";
        s.state.put(a);
        s.state.put(b);
        s.targets.push_back(fakeDll(DllKind::Foreign, joinPath(dir, L"x.dll"), "aa"));
        s.targets.push_back(fakeDll(DllKind::Foreign, joinPath(s.game.openvrDir, L"x.dll"), "bb"));
        const Plan un = planUninstall(s, testOptions());
        std::vector<std::wstring> targets;
        for (const Step& st : un.steps) if (st.action == Action::Backup && leafOf(st.from) == L"x.dll") targets.push_back(st.to);
        check(targets.size() == 2 && _wcsicmp(targets[0].c_str(), targets[1].c_str()) != 0,
              "two files with one name are backed up to two different copies on uninstall");
    }

    {   // A recorded id placed at a new target: the old copy goes by the hash rule, or stays with a note when it was edited.
        PayloadInfo p = testPayload(kNextIni);
        taddExtra(p, "movable", TargetRoot::Game, "new/x.dll", ExistingMode::Replace, 0, false, "mv-new");
        FileRecord r;
        r.id = "movable"; r.root = "game"; r.path = "old/x.dll"; r.existing = "replace"; r.sha256 = "mv-old";
        Survey s = baseSurvey(dir);
        s.state.present = true; s.state.scope = "both"; s.state.profile = "vr";
        s.state.put(r);
        s.targets.push_back(fakeDll(DllKind::Foreign, joinPath(dir, L"old\\x.dll"), "mv-old"));
        const Plan plan = planInstall(s, testOptions(), p);
        bool oldDeleted = false, oldBackedUp = false;
        for (const Step& st : plan.steps) {
            oldDeleted |= st.action == Action::Delete && st.from == joinPath(dir, L"old\\x.dll");
            oldBackedUp |= st.action == Action::Backup && st.from == joinPath(dir, L"old\\x.dll");
        }
        check(!plan.blocked && oldDeleted && oldBackedUp && hasStep(plan, Action::WritePayload, nullptr, L"x.dll"),
              "the copy at a recorded id's old target is backed up and removed, and the new one is written");
        check(plan.nextState.file("movable") && plan.nextState.file("movable")->path == "new/x.dll", "and the record names the new target");
        s.targets.back().sha256 = "edited";
        const Plan kept = planInstall(s, testOptions(), p);
        oldDeleted = false;
        for (const Step& st : kept.steps) oldDeleted |= st.action == Action::Delete && st.from == joinPath(dir, L"old\\x.dll");
        check(!oldDeleted && notesMention(kept, "Keeping the old x.dll") && !kept.blocked, "an edited old copy is kept, with a note");
    }

    {   // A flat conversion accepts the payload's own bytes as a proof, as the old loader and licence ownership did, and a dropped id
        // with an edited copy has its own note and blocks nothing.
        const PayloadInfo vr = testPayload(kNextIni);
        Survey s = baseSurvey(dir);
        s.state.present = true; s.state.profile = "vr";
        trecord(s.state, "runtime", "installed-vr");
        trecord(s.state, "openxr_loader", "stale-recorded-hash");
        s.state.openvrOrigSha = "game-vr";
        s.openvrCurrent = fakeDll(DllKind::Edvr, joinPath(s.game.openvrDir, L"openvr_api.dll"), "installed-vr");
        s.openvrOrig = fakeDll(DllKind::OpenVrRuntime, joinPath(s.game.openvrDir, L"openvr_api_orig.dll"), "game-vr");
        s.openxrLoader = fakeDll(DllKind::Foreign, joinPath(s.game.openvrDir, L"openxr_loader.dll"), tsha(vr, "openxr_loader"));
        FileRecord gone;
        gone.id = "old_tool"; gone.root = "game"; gone.path = "old_tool.dll"; gone.existing = "replace"; gone.sha256 = "ot";
        s.state.put(gone);
        s.targets.push_back(fakeDll(DllKind::Foreign, joinPath(dir, L"old_tool.dll"), "edited-by-user"));
        Options o = testOptions();
        o.scope = "flat";
        const Plan plan = planInstall(s, o, vr);
        check(!plan.blocked, "a loader that is the payload's own bytes does not block flat conversion", unifiedProblems(plan));
        check(hasStep(plan, Action::Delete, L"openxr_loader.dll", nullptr), "and is retired");
        check(!hasStep(plan, Action::Delete, L"old_tool.dll", nullptr) && notesMention(plan, "Keeping old_tool.dll"),
              "an edited copy of a dropped id is kept with its own note, and does not block the conversion");
        s.openxrLoader.sha256 = "edited-loader";
        check(planInstall(s, o, vr).blocked, "while an edited OpenXR file still blocks it, as before");
    }
}

// Fixes from the second schema-2 review: a path this plan places is never retired, a delete re-checks its hash, a notice goes with its
// runtime, a refused target keeps its record, and a record is held to the manifest's own target check.
static void testReviewFollowUps(const std::wstring& scratch) {
    printf("\nschema 2 review follow-ups\n");
    const std::wstring dir = L"C:\\Games\\ED\\Products\\elite-dangerous-odyssey-64";
    const std::wstring base = joinPath(scratch, L"review-followups");
    auto provide = [](const PayloadInfo& p) {
        return [&p](const std::string& item, const void** data, size_t* size) {
            const PayloadFileEntry* e = p.find(item);
            if (!e) return false;
            *data = e->data;
            *size = e->size;
            return true;
        };
    };
    auto sha = [](const std::string& bytes) { return sha256Bytes(bytes.data(), bytes.size()); };
    auto deletes = [](const Plan& plan, const std::wstring& path) {
        for (const Step& st : plan.steps)
            if (st.action == Action::Delete && _wcsicmp(st.from.c_str(), path.c_str()) == 0) return true;
        return false;
    };

    {   // An id renamed at an unchanged target: the record's old id is not placed any more, but its path is, so it is not retired.
        const std::wstring game = joinPath(base, L"renamed");
        layOutScratchGame(game);
        const std::wstring lib = joinPath(game, L"Openvr\\win64\\helper.dll");
        writeAll(lib, "OLD-HELPER-BYTES");
        PayloadInfo p = testPayload(kNextIni);
        taddExtra(p, "helper", TargetRoot::Openvr, "helper.dll", ExistingMode::Replace, kProfileVr, false, sha("bytes of helper"));
        Survey s = scratchSurvey(game);
        s.state.present = true; s.state.scope = "both"; s.state.profile = "vr";
        FileRecord r;
        r.id = "old_helper"; r.root = "openvr"; r.path = "helper.dll"; r.existing = "replace"; r.sha256 = sha256File(lib);
        s.state.put(r);
        const Plan plan = planInstall(s, testOptions(), p);
        check(!plan.blocked, "a renamed id at the same target plans", unifiedProblems(plan));
        check(hasStep(plan, Action::WritePayload, nullptr, L"helper.dll") && !deletes(plan, lib),
              "the new file is written and the old id's copy at that path is not deleted");
        check(plan.nextState.file("helper") && !plan.nextState.file("old_helper"), "and the record follows the id");
        const ApplyResult result = applyPlan(plan, provide(p));
        check(result.ok, "the plan applies", result.error);
        expectEq(readAll(lib), "bytes of helper", "and the new file is still there afterwards");
    }

    {   // An id moves while another id takes its old path.
        const std::wstring game = joinPath(base, L"swapped");
        layOutScratchGame(game);
        makeTree(joinPath(game, L"old"));
        const std::wstring oldPath = joinPath(game, L"old\\x.dll");
        writeAll(oldPath, "OLD-COPY-OF-MOVER");
        PayloadInfo p = testPayload(kNextIni);
        taddExtra(p, "mover", TargetRoot::Game, "new/x.dll", ExistingMode::Replace, 0, false, sha("bytes of mover"));
        taddExtra(p, "taker", TargetRoot::Game, "old/x.dll", ExistingMode::Replace, 0, false, sha("bytes of taker"));
        Survey s = scratchSurvey(game);
        s.state.present = true; s.state.scope = "both"; s.state.profile = "vr";
        FileRecord r;
        r.id = "mover"; r.root = "game"; r.path = "old/x.dll"; r.existing = "replace"; r.sha256 = sha256File(oldPath);
        s.state.put(r);
        const Plan plan = planInstall(s, testOptions(), p);
        check(!plan.blocked && !deletes(plan, oldPath), "a path another id takes is not retired with the moved id's old copy", unifiedProblems(plan));
        const ApplyResult result = applyPlan(plan, provide(p));
        check(result.ok, "the plan applies", result.error);
        expectEq(readAll(oldPath), "bytes of taker", "the id that took the old path has its file there");
        expectEq(readAll(joinPath(game, L"new\\x.dll")), "bytes of mover", "and the moved id has its file at the new one");
    }

    {   // The delete re-checks its hash: a step that wrote the file earlier in the same plan has changed what the delete was made for.
        const std::wstring game = joinPath(base, L"delete-recheck");
        layOutScratchGame(game);
        const std::wstring path = joinPath(game, L"thing.dll");
        writeAll(path, "OLD");
        PayloadInfo p;
        tfile(p, "settings_vr", "NEW-BYTES");
        Plan plan;
        plan.backupDir = joinPath(game, L"edup_backup\\recheck");
        Step write;
        write.action = Action::WritePayload; write.item = "settings_vr"; write.to = path; write.why = "writes";
        Step del;
        del.action = Action::Delete; del.from = path; del.expectSha = sha("OLD"); del.why = "deletes the old bytes";
        plan.steps = {write, del};
        const ApplyResult result = applyPlan(plan, provide(p));
        check(!result.ok, "a delete made for other bytes than the file now holds stops the plan");
        check(!readAll(path).empty(), "and the file is not deleted");
    }

    {   // The XeSS notices travel with the runtime: neither is placed alone, and an earlier install's records stay.
        PayloadInfo p = testPayload(kNextIni);
        tset(p, "xess_license", "xl-new");
        tset(p, "xess_third_party", "xt-new");
        Survey s = baseSurvey(dir);
        s.state.present = true; s.state.scope = "both"; s.state.profile = "vr";
        trecord(s.state, "xess_license", "xl-old");
        const Plan plan = planInstall(s, testOptions(), p);
        check(!plan.blocked, "notices without the runtime plan", unifiedProblems(plan));
        check(!hasStep(plan, Action::WritePayload, nullptr, L"INTEL-XESS-LICENSE.txt") &&
              !hasStep(plan, Action::WritePayload, nullptr, L"INTEL-XESS-THIRD-PARTY.txt"),
              "neither notice is placed when the payload carries no XeSS runtime");
        check(plan.nextState.file("xess_license"), "and a record an earlier install made for one stays");
        tset(p, "xess", "xs-new");
        const Plan with = planInstall(baseSurvey(dir), testOptions(), p);
        check(hasStep(with, Action::WritePayload, nullptr, L"INTEL-XESS-LICENSE.txt") &&
              hasStep(with, Action::WritePayload, nullptr, L"INTEL-XESS-THIRD-PARTY.txt") &&
              hasStep(with, Action::WritePayload, nullptr, L"libxess.dll"),
              "with the runtime, all three are placed as before");
    }

    {   // A target the junction check refuses keeps the record of the file that is still on disk.
        const std::wstring root = joinPath(base, L"refused");
        removeTree(root);
        const std::wstring game = joinPath(root, L"game");
        const std::wstring elsewhere = joinPath(root, L"elsewhere");
        layOutScratchGame(game);
        makeTree(elsewhere);
        writeAll(joinPath(elsewhere, L"x.dll"), "STILL-THERE");
        const std::wstring link = joinPath(game, L"link");
        const bool linked = makeJunction(link, elsewhere);
        check(linked, "the rig made a junction to test with");
        if (linked) {
            PayloadInfo p = testPayload(kNextIni);
            taddExtra(p, "through", TargetRoot::Game, "link/x.dll", ExistingMode::Replace, 0, false, sha("bytes of through"));
            Survey s = scratchSurvey(game);
            s.state.present = true; s.state.scope = "both"; s.state.profile = "vr";
            FileRecord r;
            r.id = "through"; r.root = "game"; r.path = "link/x.dll"; r.existing = "replace"; r.sha256 = sha("STILL-THERE");
            s.state.put(r);
            const Plan plan = planInstall(s, testOptions(), p);
            check(problemMentions(plan, "leaves its folder") && !hasStep(plan, Action::WritePayload, nullptr, L"x.dll"),
                  "the target through a junction is refused");
            check(plan.nextState.file("through") && plan.nextState.file("through")->sha256 == sha("STILL-THERE"),
                  "and the record of the file that stays on disk is kept");
            RemoveDirectoryW(link.c_str());
        }
    }

    {   // A record is held to the manifest's target check: reserved names and the pins of chain, runtime and settings.
        InstallState st;
        st.edvrVersion = "v9"; st.scope = "both";
        auto record = [&](const char* id, const char* root, const char* path, ExistingMode mode) {
            FileRecord r;
            r.id = id; r.root = root; r.path = path; r.existing = existingName(mode); r.sha256 = "ab";
            st.put(r);
        };
        record("graphics", "game", "d3d11.dll", ExistingMode::Chain);                 // legal
        record("runtime", "openvr", "openvr_api.dll", ExistingMode::Runtime);        // legal
        record("settings_flat", "game", "edup-flat.ini", ExistingMode::Settings);    // legal
        record("plain", "game", "sub/x.dll", ExistingMode::Replace);                  // legal
        record("badchain", "game", "EliteDangerous64.exe", ExistingMode::Chain);
        record("badruntime", "game", "openvr_api.dll", ExistingMode::Runtime);
        record("badsettings", "game", "other.ini", ExistingMode::Settings);
        record("badsettingsroot", "openvr", "edup.ini", ExistingMode::Settings);
        record("reserved", "game", "edup_profile.ini", ExistingMode::Replace);
        record("reservedchain", "game", "d3d11_edhm.dll", ExistingMode::Replace);
        record("backupdir", "game", "edup_backup/a.dll", ExistingMode::Owned);
        const InstallState back = parseState(serializeState(st));
        check(back.file("graphics") && back.file("runtime") && back.file("settings_flat") && back.file("plain"),
              "records that satisfy the manifest's target check load");
        check(!back.file("badchain") && !back.file("badruntime") && !back.file("badsettings") && !back.file("badsettingsroot") &&
              !back.file("reserved") && !back.file("reservedchain") && !back.file("backupdir"),
              "records that a manifest could not carry are refused on load");
        check(back.refusedRecords.size() == 7, "and are counted as refused", std::to_string(back.refusedRecords.size()));
        FileRecord hand;
        hand.id = "graphics"; hand.root = "game"; hand.path = "EliteDangerous64.exe"; hand.existing = "chain"; hand.sha256 = "ab";
        std::string why;
        check(!recordTargetIsSafe(hand, &why) && !why.empty(), "a hand-edited chain record naming the game exe is unsafe", why);
    }
}

// The command line's scope and the default one. --scope takes both, vr or flat and refuses anything else; --convert-profile is
// accepted and changes nothing; with no --scope the run installs the folder's own scope, else both.
static void testScopeArgs() {
    printf("\nscope on the command line and the default scope\n");
    auto parse = [](std::vector<const wchar_t*> words) {
        std::vector<wchar_t*> argv{const_cast<wchar_t*>(L"edvr-installer.exe")};
        for (const wchar_t* word : words) argv.push_back(const_cast<wchar_t*>(word));
        return parseArgs(static_cast<int>(argv.size()), argv.data());
    };
    AppArgs a = parse({L"--install", L"--scope", L"vr"});
    check(!a.badArg && a.scope == "vr", "--scope vr is read");
    a = parse({L"--scope=flat"});
    check(!a.badArg && a.scope == "flat", "--scope=flat is read");
    a = parse({L"--scope", L"both"});
    check(!a.badArg && a.scope == "both", "--scope both is read");
    a = parse({L"--scope", L"bogus"});
    check(a.badArg && a.scope.empty(), "--scope bogus is refused");
    a = parse({L"--scope"});
    check(a.badArg, "--scope with no value is refused");
    a = parse({L"--install"});
    check(!a.badArg && a.scope.empty(), "with no --scope the scope is left for the default");
    a = parse({L"--install", L"--convert-profile"});
    check(!a.badArg && a.convertProfile, "--convert-profile is accepted");
    check(optionsFor(parse({L"--install", L"--scope", L"flat"}), false).scope == "flat",
          "the scope from the command line reaches the planner's options");

    // The default: the folder's own scope when it has one, else both.
    const std::wstring dir = L"C:\\installer_test_no_such_folder";
    Survey fresh = baseSurvey(dir);
    check(defaultScope(fresh) == "both", "a folder with no install defaults to scope both");
    Survey recorded = baseSurvey(dir);
    recorded.state.present = true;
    recorded.state.scope = "flat";
    check(defaultScope(recorded) == "flat", "a folder recorded as scope flat defaults to flat");
    Survey vrOnly = baseSurvey(dir);
    vrOnly.state.present = true;
    vrOnly.state.scope = "vr";
    check(defaultScope(vrOnly) == "vr", "a folder recorded as scope vr defaults to vr");
    Options defaults = testOptions();
    check(defaults.scope.empty(), "the options carry no scope unless one was asked for");
    check(!planInstall(baseSurvey(dir), defaults, testPayload("[fix]\r\n")).blocked &&
              planInstall(baseSurvey(dir), defaults, testPayload("[fix]\r\n")).nextState.scope == "both",
          "a fresh install with no scope asked for installs both");

    // The descriptor on disk is the install's scope. A record left by an earlier flat GUI install is older than
    // the files: it must neither name the scope nor trigger the flat conversion when the update is planned.
    {
        const std::wstring stale = L"C:\\installer_test_stale_record";
        const PayloadInfo vr = testPayload("[fix]\r\n");
        Survey s = toolBothSurvey(stale, vr);
        check(installedScope(s) == "both" && !installRecordStale(s),
              "a both descriptor with no record: scope both, and no record to be stale");
        s.state.present = true;
        s.state.profile = "flat";
        s.state.scope = "flat";
        s.state.descriptorSha = descriptorShaFor("flat");
        s.state.edvrVersion = "v0.19.0";
        check(installedScope(s) == "both", "a both descriptor outvotes a stale flat record");
        check(installedProfile(s) == "vr", "and the edition is vr");
        check(installRecordStale(s), "the flat record is older than the files: installRecordStale");
        const Plan plan = planInstall(s, testOptions(), vr);
        check(!plan.blocked, "an update over the stale record plans", unifiedProblems(plan));
        check(plan.nextState.scope == "both" && plan.nextState.profile == "vr",
              "the update records scope both");
        check(!hasStep(plan, Action::Rename, L"openvr_api_orig.dll", L"openvr_api.dll"),
              "and plans no flat conversion: the game's runtime is not restored");
    }
}

// ---------------------------------------------------------------------------
// The payload is a manifest: what the planner does with a file it was not written for
// (docs\design-manifest-schema2-2026-11-12.md, "One engine")
// ---------------------------------------------------------------------------

// A file the packager's table does not have, with the behaviour, target and condition the test gives it.
static void taddExtra(PayloadInfo& p, const std::string& id, TargetRoot root, const std::string& path, ExistingMode existing,
                      unsigned profiles, bool nvidia, const std::string& sha) {
    PayloadFileEntry e;
    e.file.id = id;
    e.file.asset = "test";
    e.file.path = path;
    e.file.target.root = root;
    e.file.target.path = path;
    e.file.when.profiles = profiles;
    e.file.when.adapterNvidia = nvidia;
    e.file.when.present = profiles != 0 || nvidia;
    e.file.existing = existing;
    e.owned = std::make_shared<const std::string>("bytes of " + id);
    e.data = e.owned->data();
    e.size = e.owned->size();
    e.sha = sha;
    p.files.push_back(std::move(e));
}

static void testManifestFiles(const std::wstring& root) {
    printf("\nthe payload is a manifest: files the planner was not written for\n");

    {   // The test table is the packager's table: same ids, targets, conditions and behaviours, so a test payload is a real one's shape.
        const std::string text = readTextFile(joinPath(root, L"tools\\package_native.py"));
        check(!text.empty(), "tools\\package_native.py is readable from the root");
        size_t count = 0;
        for (size_t at = text.find("PackagedFile(\""); at != std::string::npos; at = text.find("PackagedFile(\"", at + 1)) ++count;
        check(count == sizeof(kTestTable) / sizeof(kTestTable[0]), "the test table has one row per packager file");
        for (const TestTableRow& row : kTestTable) {
            const size_t at = text.find(std::string("PackagedFile(\"") + row.id + "\"");
            check(at != std::string::npos, (std::string("the packager declares ") + row.id).c_str());
            if (at == std::string::npos) continue;
            std::string decl = text.substr(at, text.find("),", at) - at + 2);
            const char* when = row.option ? "_EDHM_OPT" : row.nvidia ? "_NVIDIA" : row.profiles == kProfileAll ? "_EITHER" : row.profiles == kProfileVr ? "_VR"
                              : row.profiles == kProfileFlat ? "_FLAT" : "None";
            const std::string tail = std::string("\"") + (row.root == TargetRoot::Game ? "game" : "openvr") + "\", \"" + row.path + "\"";
            std::string flattened;
            for (char c : decl) if (c != '\n' && c != '\r') flattened += c;
            std::string squeezed;
            for (char c : flattened) if (!(c == ' ' && !squeezed.empty() && squeezed.back() == ' ')) squeezed += c;
            check(squeezed.find(tail) != std::string::npos && squeezed.find(std::string(", ") + when + ", \"" + existingName(row.existing) + "\"") != std::string::npos,
                  (std::string("the test table row ") + row.id + " is the packager's").c_str());
        }
    }

    const std::wstring dir = L"C:\\Games\\ED\\Products\\elite-dangerous-odyssey-64";
    const Options options = testOptions();

    {   // A file this planner was never written for: id extra_dll, game root, replace, flat profile only. It is placed and backed up by
        // the manifest's word alone.
        PayloadInfo flat = flatPayloadFor(kTestFlatIni);
        taddExtra(flat, "extra_dll", TargetRoot::Game, "extra/x.dll", ExistingMode::Replace, kProfileFlat, false, "extra-new");
        Options flatOptions = options;
        flatOptions.scope = "flat";
        Survey s = baseSurvey(dir);
        const std::wstring target = joinPath(dir, L"extra\\x.dll");

        Plan fresh = planInstall(s, flatOptions, flat);
        check(!fresh.blocked && hasStep(fresh, Action::WritePayload, nullptr, L"x.dll"), "a file the planner never heard of is placed on a fresh install");
        bool itemIsId = false;
        for (const Step& st : fresh.steps) if (st.action == Action::WritePayload && st.to == target && st.item == "extra_dll") itemIsId = true;
        check(itemIsId, "its step names the manifest id and resolves the target under the game folder");
        check(!hasStep(fresh, Action::Backup, L"x.dll", nullptr), "and, with nothing there, backs nothing up");

        s.targets.push_back(fakeDll(DllKind::Foreign, target, "someone-elses"));
        Plan replaced = planInstall(s, flatOptions, flat);
        check(hasStep(replaced, Action::Backup, L"x.dll", L"x.dll") && hasStep(replaced, Action::WritePayload, nullptr, L"x.dll"),
              "a copy already there is backed up first, then replaced");
        s.targets.back().sha256 = "extra-new";
        Plan current = planInstall(s, flatOptions, flat);
        check(!hasStep(current, Action::WritePayload, nullptr, L"x.dll") && !hasStep(current, Action::Backup, L"x.dll", nullptr),
              "a copy that is already this build's is left alone");
        flatOptions.repair = true;
        check(hasStep(planInstall(s, flatOptions, flat), Action::WritePayload, nullptr, L"x.dll"), "and repair writes it again");

        Options vrOptions = options;
        vrOptions.scope = "vr";
        PayloadInfo vrWith = testPayload(kNextIni);
        taddExtra(vrWith, "extra_dll", TargetRoot::Game, "extra/x.dll", ExistingMode::Replace, kProfileFlat, false, "extra-new");
        vrOptions.scope = "vr";
        check(!hasStep(planInstall(baseSurvey(dir), vrOptions, vrWith), Action::WritePayload, nullptr, L"x.dll"),
              "a file for the flat profile only is not placed by a vr install");
        vrOptions.scope = "both";
        check(hasStep(planInstall(baseSurvey(dir), vrOptions, vrWith), Action::WritePayload, nullptr, L"x.dll"),
              "and is placed by an install of both profiles");
    }

    {   // `when` adapter: a file for NVIDIA machines is skipped without one (any behaviour but owned), and placed with one.
        PayloadInfo p = testPayload(kNextIni);
        taddExtra(p, "nv_extra", TargetRoot::Game, "nv_extra.dll", ExistingMode::Replace, 0, true, "nv-new");
        taddExtra(p, "nv_owned", TargetRoot::Game, "nv_owned.dll", ExistingMode::Owned, 0, true, "nvo-new");
        Survey s = baseSurvey(dir);
        s.nvidiaAdapter = false;
        Plan none = planInstall(s, options, p);
        check(!hasStep(none, Action::WritePayload, nullptr, L"nv_extra.dll") && !hasStep(none, Action::WritePayload, nullptr, L"nv_owned.dll"),
              "without an NVIDIA adapter neither adapter-conditioned file is placed");
        check(notesMention(none, "No NVIDIA") && notesMention(none, "nv_owned.dll"), "and the owned one says why");
        check(!notesMention(none, "nv_extra.dll"), "while the replace one is skipped in silence");
        s.nvidiaAdapter = true;
        Plan some = planInstall(s, options, p);
        check(hasStep(some, Action::WritePayload, nullptr, L"nv_extra.dll") && hasStep(some, Action::WritePayload, nullptr, L"nv_owned.dll"),
              "with one both are placed");
        s.targets.push_back(fakeDll(DllKind::Foreign, joinPath(dir, L"nv_owned.dll"), "theirs"));
        check(!hasStep(planInstall(s, options, p), Action::WritePayload, nullptr, L"nv_owned.dll") && notesMention(planInstall(s, options, p), "A different nv_owned.dll"),
              "an owned file that somebody else's copy holds is left alone, whatever the adapter");
    }

    {   // A file under the openvr root lands in the surveyed Openvr folder, wherever that is, and its backup does not collide with a
        // game-folder file of the same name.
        PayloadInfo p = testPayload(kNextIni);
        taddExtra(p, "native_extra", TargetRoot::Openvr, "sub/native_extra.dll", ExistingMode::Replace, kProfileVr, false, "ne-new");
        taddExtra(p, "game_shared", TargetRoot::Game, "shared.dll", ExistingMode::Replace, 0, false, "gs-new");
        taddExtra(p, "native_shared", TargetRoot::Openvr, "shared.dll", ExistingMode::Replace, kProfileVr, false, "ns-new");
        Survey s = baseSurvey(dir);
        s.game.openvrDir = joinPath(dir, L"Openvr");   // a surveyed folder other than the default Openvr\win64
        s.openvrCurrent.path = joinPath(s.game.openvrDir, L"openvr_api.dll");
        s.openxrLoader.path = joinPath(s.game.openvrDir, L"openxr_loader.dll");
        s.openxrLicense.path = joinPath(s.game.openvrDir, L"OPENXR-LOADER-LICENSE.txt");
        s.targets.push_back(fakeDll(DllKind::Foreign, joinPath(dir, L"shared.dll"), "game-old"));
        s.targets.push_back(fakeDll(DllKind::Foreign, joinPath(s.game.openvrDir, L"shared.dll"), "openvr-old"));
        const Plan plan = planInstall(s, options, p);
        bool landed = false;
        for (const Step& st : plan.steps)
            if (st.action == Action::WritePayload && st.item == "native_extra" && st.to == joinPath(s.game.openvrDir, L"sub\\native_extra.dll")) landed = true;
        check(landed, "an openvr-root file is written into the surveyed Openvr folder, under its path");
        std::vector<std::wstring> backups;
        for (const Step& st : plan.steps)
            if (st.action == Action::Backup && leafOf(st.from) == L"shared.dll") backups.push_back(st.to);
        check(backups.size() == 2 && _wcsicmp(backups[0].c_str(), backups[1].c_str()) != 0,
              "two targets with one file name get two backup names, so neither overwrites the other");
        check(hasStep(plan, Action::WritePayload, nullptr, L"openvr_api.dll") && hasStep(plan, Action::WritePayload, nullptr, L"openxr_loader.dll"),
              "and the runtime and loader land beside it");
    }

    {   // The planner reads an unlisted target from the disk when the survey has not: a plan never overwrites a file it did not look at.
        const std::wstring scratch = joinPath(root, L"build\\insttest_scratch\\manifest_files");
        removeTree(scratch);
        makeTree(scratch);
        writeAll(joinPath(scratch, L"unlisted.dll"), "the user's own");
        PayloadInfo p = testPayload(kNextIni);
        taddExtra(p, "unlisted", TargetRoot::Game, "unlisted.dll", ExistingMode::Replace, 0, false, "u-new");
        Survey s = baseSurvey(scratch);
        const Plan plan = planInstall(s, options, p);
        check(hasStep(plan, Action::Backup, L"unlisted.dll", L"unlisted.dll"),
              "a file the survey never listed but the disk has is backed up before it is replaced");
        removeTree(scratch);
    }
}

int wmain(int argc, wchar_t** argv) {
    setvbuf(stdout, nullptr, _IONBF, 0);
    SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX);
    const std::wstring root = argc > 1 ? argv[1] : L".";
    const std::wstring scratch = argc > 2 ? argv[2] : joinPath(root, L"build\\insttest_scratch");
    makeTree(scratch);
    edvr::installer::test::nativeContractCases([](bool ok, const char* what) { check(ok, what); });
    edvr::installer::test::nativeBuiltContractCases([](bool ok,const char* what){check(ok,what);},root);
    edvr::installer::native_apply_cases::run([](bool ok, const char* what) { check(ok, what); }, joinPath(scratch, L"native_apply"), placeFile);

    printf("installer_test: root %ls\n", root.c_str());

    testEdhmLinkedIncludes(scratch);
    testMerge();
    testShippedIni(root);
    testChangedDefault(root);
    testCullRetiredKeys(root);
    testScannerBodyRetiredKey(root);
    testPlanner();
    testNativePlanner();
    testFlatPlanner();
    testUnifiedDescriptor();
    testStaleRecordBase();
    testXessPlanner();
    testManifestFiles(root);
    testContentOwnership(scratch);
    testSharedFilesKept();
    testToolReceipts(scratch);
    testToolAdoption(scratch);
    testFlatSettingsPlanner();
    testApply(scratch);
    testMirror(scratch);
    testEpicDetection(scratch);
    testProductDetectionAndRanking(scratch);
    testEpicRuntimeMirrors(scratch);
    testRelabelledLegacyMirror(scratch);
    testLegacyMirrorOwnership(scratch);
    testLegacyRuntimeHint(scratch);
    testAtomicWrite(scratch);
    testReplaceScripts(scratch);
    testApplyPatience(scratch);
    testGenerations(scratch);
    testMirrorGenerations(scratch);
    testDemotedTrims(root, scratch);
    testFlatSettingsFiles(scratch);
    testScopes(scratch);
    testFlatSettingsWindow(root, scratch);
    testFlatMirror(scratch);
    testProbe(scratch);
    testRunState();
    testSettings(root, scratch);
    testSettingsPresets(scratch);
    testLogBundle(scratch);
    testState();
    testInstallRecords();
    testSchemaReviewFixes(scratch);
    testReviewFollowUps(scratch);
    testScopeArgs();

    {   // Clean purge uninstall: removes ED-UP binaries, both INIs, logs, backups, install record,
        // and crash files, restores openvr_api_orig.dll, leaves game files intact, and still blocks
        // when the game's original OpenVR runtime cannot be proved.
        printf("\nclean purge uninstall\n");
        const std::wstring dir = joinPath(scratch, L"purge-uninstall");
        removeTree(dir);
        const std::wstring openvr = joinPath(dir, L"Openvr\\win64");
        makeTree(openvr);
        makeTree(joinPath(dir, L"edup_logs"));
        makeTree(joinPath(dir, L"edup_backup\\old"));
        makeTree(joinPath(dir, L"edup_install"));
        const std::string stock = syntheticPe({"VR_InitInternal", "VR_GetGenericInterface"});
        const std::string edvrRt = syntheticPe({"VR_InitInternal", "edvrConfigureNativeRuntime"});
        const std::string edvrGfx = syntheticPe({"edvrAcquireNativeGraphics"});
        writeAll(joinPath(dir, L"EliteDangerous64.exe"), "game");
        writeAll(joinPath(dir, L"d3d11.dll"), edvrGfx);
        writeAll(joinPath(openvr, L"openvr_api.dll"), edvrRt);
        writeAll(joinPath(openvr, L"openvr_api_orig.dll"), stock);
        writeAll(joinPath(dir, L"edup.ini"), "[fix]\n");
        writeAll(joinPath(dir, L"edup-flat.ini"), "[fix]\n");
        writeAll(joinPath(dir, L"edup_breadcrumbs.txt"), "crumb");
        writeAll(joinPath(dir, L"edup_FATAL.txt"), "fatal");
        writeAll(joinPath(dir, L"edup_logs\\session.log"), "log");
        writeAll(joinPath(dir, L"edup_backup\\old\\d3d11.dll"), "bak");
        writeAll(joinPath(dir, L"edup_install\\state.ini"), "[edvr]\r\nversion = 0.22.0\r\nprofile = vr\r\nscope = both\r\n");

        PayloadInfo p = testPayload(kNextIni);
        Survey s = surveyTarget(baseSurvey(dir).game);
        s.eliteKind = EliteExeKind::OdysseyQualified;
        s.gameRunningHere = s.gameRunningElsewhere = s.gameRunStateUnknown = false;

        Options purgeOpts = testOptions();
        purgeOpts.purge = true;
        purgeOpts.removeSettings = true;
        const Plan plan = planUninstall(s, purgeOpts, p);
        check(!plan.blocked && !plan.nothingToDo, "clean purge plan is not blocked");
        check(!hasStep(plan, Action::Backup, nullptr, nullptr), "clean purge creates no new backups");
        check(hasStep(plan, Action::Delete, L"edup.ini", nullptr) &&
              hasStep(plan, Action::Delete, L"edup-flat.ini", nullptr),
              "clean purge deletes both edup.ini and edup-flat.ini");
        check(hasStep(plan, Action::RemoveDir, L"edup_logs", nullptr) &&
              hasStep(plan, Action::RemoveDir, L"edup_backup", nullptr) &&
              hasStep(plan, Action::RemoveDir, L"edup_install", nullptr),
              "clean purge removes edup_logs, edup_backup and edup_install");
        // edup_backup\ must be the last RemoveDir so rollback snapshots stay intact if an earlier step fails.
        int installIdx = -1, backupIdx = -1;
        for (size_t i = 0; i < plan.steps.size(); ++i) {
            if (plan.steps[i].action == Action::RemoveDir) {
                if (leafOf(plan.steps[i].from) == L"edup_install") installIdx = static_cast<int>(i);
                if (leafOf(plan.steps[i].from) == L"edup_backup") backupIdx = static_cast<int>(i);
            }
        }
        check(installIdx >= 0 && backupIdx > installIdx,
              "clean purge removes edup_backup after edup_install");

        // Flat-scope clean purge must leave VR's edup.ini intact while deleting edup-flat.ini.
        {
            Survey flatS = s;
            flatS.state.profile = "flat";
            flatS.state.scope = "flat";
            const Plan flatPlan = planUninstall(flatS, purgeOpts, p);
            check(!hasStep(flatPlan, Action::Delete, L"edup.ini", nullptr) &&
                  hasStep(flatPlan, Action::Delete, L"edup-flat.ini", nullptr),
                  "flat-scope clean purge removes edup-flat.ini without deleting VR's edup.ini");
        }

        const ApplyResult applied = applyPlan(plan, [](const std::string&, const void**, size_t*) { return false; });
        check(applied.ok, "clean purge applies cleanly", applied.error);
        check(!fileExists(joinPath(dir, L"d3d11.dll")) &&
              !fileExists(joinPath(dir, L"edup.ini")) &&
              !fileExists(joinPath(dir, L"edup-flat.ini")) &&
              !fileExists(joinPath(dir, L"edup_breadcrumbs.txt")) &&
              !fileExists(joinPath(dir, L"edup_FATAL.txt")) &&
              !dirExists(joinPath(dir, L"edup_logs")) &&
              !dirExists(joinPath(dir, L"edup_backup")) &&
              !dirExists(joinPath(dir, L"edup_install")),
              "all ED-UP files and directories are removed");
        check(fileExists(joinPath(dir, L"EliteDangerous64.exe")) &&
              readAll(joinPath(openvr, L"openvr_api.dll")) == stock,
              "game executable stays intact and stock openvr_api.dll is restored");

        // Safety gate still holds when openvr_api_orig.dll is missing.
        Survey unsafe = baseSurvey(dir);
        unsafe.openvrCurrent = fakeDll(DllKind::Edvr, joinPath(openvr, L"openvr_api.dll"), "rt");
        unsafe.openvrCurrent.nativeRuntimeExports = true;
        unsafe.openvrOrig.kind = DllKind::Absent;
        check(planUninstall(unsafe, purgeOpts, p).blocked,
              "clean purge still refuses when openvr_api_orig.dll is missing");
    }

    {   // hotkey.menu is exposed in the desktop settings schema and validated by SettingRow::parseTyped.
        printf("\nhotkey setting exposure and validation\n");
        const SettingDef* menuKey = nullptr;
        for (const SettingDef& d : settingDefs()) {
            if (strcmp(d.section, "hotkey") == 0 && strcmp(d.key, "menu") == 0) {
                menuKey = &d;
                break;
            }
        }
        check(menuKey != nullptr, "hotkey.menu is exposed in settings_schema.inc");
        if (menuKey) {
            SettingRow row;
            row.def = menuKey;
            std::string parsed;
            check(row.parseTyped(L"f8", &parsed) && parsed == "F8", "lowercase key canonicalises to F8");
            check(row.parseTyped(L"ctrl+shift+f9", &parsed) && parsed == "CTRL+SHIFT+F9", "modifier chord canonicalises");
            check(!row.parseTyped(L"   ", &parsed), "blank is rejected for hotkey.menu (cannot clear menu key from UI)");
            check(row.parseTyped(L"gamepad_back", &parsed) && parsed == "GamePad_Back", "gamepad button canonicalises");
            check(row.parseTyped(L"231d0200:joy_12", &parsed) && parsed == "231D0200:Joy_12", "joystick button canonicalises");
            check(row.parseTyped(L"0x77", &parsed) && parsed == "F8", "raw hex VK_F8 canonicalises through hotkey.cpp to F8");
            check(row.parseTyped(L"0x88", &parsed) && parsed == "0x88", "unnamed raw hex virtual key round-trips");
            check(!row.parseTyped(L"PGUP", &parsed), "PGUP is rejected to match src/common/hotkey_text.cpp");
            check(!row.parseTyped(L"INS", &parsed), "INS is rejected to match src/common/hotkey_text.cpp");
            check(row.parseTyped(L"pageup", &parsed) && parsed == "PAGEUP", "PAGEUP canonicalises cleanly");
            check(!row.parseTyped(L"notakey", &parsed), "unknown key name is rejected");
            check(!row.parseTyped(L"CTRL+", &parsed), "dangling modifier is rejected");
            check(!row.parseTyped(L"231D0200:Joy_999", &parsed), "out-of-range joystick button is rejected");
        }
    }

    {   // Per-user %LOCALAPPDATA%\EDUP settings storage (Option 2) and safe legacy edvr migration.
        printf("\nper-user settings storage and legacy edvr->edup migration\n");
        const std::wstring migRoot = joinPath(scratch, L"edup_migration_test");
        removeTree(migRoot);
        const std::wstring fakeLocal = joinPath(migRoot, L"local");
        const std::wstring edupRoot = joinPath(fakeLocal, L"EDUP");
        const std::wstring edvrRoot = joinPath(fakeLocal, L"EDVR");
        const std::wstring gameDir = joinPath(migRoot, L"elite-dangerous-odyssey-64");
        const std::wstring openvr = joinPath(gameDir, L"Openvr\\win64");
        makeTree(openvr);
        makeTree(joinPath(edvrRoot, L"launcher"));
        makeTree(joinPath(edvrRoot, L"payload"));
        const std::wstring legacyMirror = joinPath(edvrRoot, L"elite-dangerous-odyssey-64-steam");
        const std::wstring userSettingsDir = joinPath(edupRoot, L"elite-dangerous-odyssey-64-steam");
        makeTree(legacyMirror);

        // Seed legacy %LOCALAPPDATA%\EDVR artifacts to verify non-destructive data-root migration.
        writeAll(joinPath(edvrRoot, L"launcher\\launcher.ini"), "channel=rc\r\n");
        writeAll(joinPath(edvrRoot, L"launcher\\ed-up-launcher.exe"), "old-exe");
        writeAll(joinPath(edvrRoot, L"payload\\cached.zip"), "zipbytes");
        writeAll(joinPath(edvrRoot, L"game_vram.txt"), "vram-record");
        writeAll(joinPath(edvrRoot, L"last-station.txt"), "station-record");
        writeAll(joinPath(legacyMirror, L"seat.txt"), "edvr-seat 1\n");
        const std::string staleMirrorIni = "[fix]\r\nblack_void = 0\r\n";
        writeAll(joinPath(legacyMirror, L"edvr.ini"), staleMirrorIni);
        // Backdate stale mirror so newer game-dir edits win timestamp comparison.
        {
            HANDLE h = CreateFileW(joinPath(legacyMirror, L"edvr.ini").c_str(), FILE_WRITE_ATTRIBUTES,
                                   FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr);
            if (h != INVALID_HANDLE_VALUE) {
                FILETIME oldFt{0x10000000u, 0x01D80000u};
                SetFileTime(h, &oldFt, &oldFt, &oldFt);
                CloseHandle(h);
            }
        }

        check(migrateLegacyDataRoot(edupRoot), "migrateLegacyDataRoot migrates legacy %LOCALAPPDATA%\\EDVR tree");
        check(readAll(joinPath(edupRoot, L"launcher\\launcher.ini")) == "channel=rc\r\n" &&
              readAll(joinPath(edupRoot, L"payload\\cached.zip")) == "zipbytes" &&
              readAll(joinPath(edupRoot, L"game_vram.txt")) == "vram-record" &&
              readAll(joinPath(edupRoot, L"last-station.txt")) == "station-record" &&
              readAll(joinPath(userSettingsDir, L"seat.txt")) == "edvr-seat 1\n" &&
              !fileExists(joinPath(edupRoot, L"launcher\\ed-up-launcher.exe")) &&
              !fileExists(joinPath(userSettingsDir, L"edup.ini")),
              "data-root migration copies state/cache/seat, skips launcher exe, and leaves edvr.ini for timestamp-aware migration");

        // Existing older install: user-edited edvr.ini / edvr-flat.ini in gameDir + legacy edvr_install / edvr_profile / edvr_openxr.
        const std::string stockOvr = syntheticPe({"VR_InitInternal", "VR_GetGenericInterface"});
        const std::string userVrIni = "[fix]\r\nblack_void = 1\r\npanel_distance = 0.77\r\n";
        const std::string userFlatIni = "[fix]\r\ntemporal_aa = xess\r\n";
        const std::string shippedVrIni = "[fix]\r\nblack_void = 1\r\npanel_distance = 0.0\r\nnew_opt = 1\r\n";
        const std::string shippedFlatIni = "[fix]\r\ntemporal_aa = off\r\nui_quality = 100\r\n";
        writeAll(joinPath(gameDir, L"EliteDangerous64.exe"), "stub");
        writeAll(joinPath(openvr, L"openvr_api.dll"), stockOvr);
        writeAll(joinPath(gameDir, L"edvr.ini"), userVrIni);
        writeAll(joinPath(gameDir, L"edvr-flat.ini"), userFlatIni);
        writeAll(joinPath(gameDir, L"edvr_profile.ini"), "[install]\r\nschema = 2\r\nscope = both\r\n");
        writeAll(joinPath(openvr, L"edvr_openxr.ini"), "[openxr]\r\nversion=1\r\nloader=x\r\ngraphics=y\r\nruntime=system\r\nseparate_device=1\r\n");
        makeTree(joinPath(gameDir, L"edvr_install"));
        writeAll(joinPath(gameDir, L"edvr_install\\edvr.ini.base"), "[fix]\r\nblack_void = 1\r\npanel_distance = 0.0\r\n");
        writeAll(joinPath(gameDir, L"edvr_install\\state.ini"), "[edvr]\r\nversion = 0.22.0\r\nscope = both\r\nstore_source = Steam\r\n");

        GameInstall gi;
        gi.dir = gameDir;
        gi.openvrDir = openvr;
        gi.source = L"Steam";
        Survey migSurvey = surveyTarget(gi, userSettingsDir);
        migSurvey.eliteKind = EliteExeKind::OdysseyQualified;
        migSurvey.gameRunningHere = migSurvey.gameRunningElsewhere = migSurvey.gameRunStateUnknown = false;
        check(migSurvey.iniPresent && migSurvey.iniFromLegacy && migSurvey.iniText == userVrIni,
              "surveyTarget selects newer game-dir edvr.ini over stale legacy EDVR mirror");
        check(migSurvey.flatIniPresent && migSurvey.flatIniFromLegacy && migSurvey.flatIniText == userFlatIni,
              "surveyTarget picks up legacy game-dir edvr-flat.ini");
        check(!migSurvey.legacyIniPaths.empty() && !migSurvey.legacyFlatIniPaths.empty() &&
              !migSurvey.legacyDescriptorPath.empty() && !migSurvey.legacyNativeConfigPath.empty(),
              "surveyTarget finds the legacy edvr files it copies from");

        PayloadInfo migPayload = testPayload(shippedVrIni);
        tsetText(migPayload, "settings_flat", shippedFlatIni);
        Options migOpts = testOptions();
        migOpts.scope = "both";
        migOpts.settingsDir = userSettingsDir;
        const Plan migPlan = planInstall(migSurvey, migOpts, migPayload);
        check(!migPlan.blocked && !migPlan.nothingToDo, "legacy migration install plan succeeds");
        const ApplyResult migApplied = applyPlan(migPlan, [&](const std::string& id, const void** data, size_t* size) {
            const PayloadFileEntry* e = migPayload.find(id);
            if (!e) return false;
            *data = e->data; *size = e->size;
            return true;
        });
        check(migApplied.ok, "legacy migration plan applies cleanly", migApplied.error);

        const std::string migratedVr = readAll(joinPath(userSettingsDir, L"edup.ini"));
        const std::string migratedFlat = readAll(joinPath(userSettingsDir, L"edup-flat.ini"));
        check(iniValue(migratedVr, "fix.panel_distance") == "0.77" &&
              iniValue(migratedVr, "fix.new_opt") == "1",
              "migrated per-user edup.ini preserves user edits and adopts new defaults");
        check(iniValue(migratedFlat, "fix.temporal_aa") == "xess" &&
              iniValue(migratedFlat, "fix.ui_quality") == "100",
              "migrated per-user edup-flat.ini preserves user edits and adopts new defaults");
        // The game folder's files are copied, never removed: an older DLL or runtime (a release installed with --payload
        // or from the cache) reads only those names, and other Windows users read them until they save their own copy.
        check(readAll(joinPath(gameDir, L"edvr.ini")) == userVrIni &&
              readAll(joinPath(gameDir, L"edvr-flat.ini")) == userFlatIni &&
              !fileExists(joinPath(gameDir, L"edup.ini")) &&
              !fileExists(joinPath(gameDir, L"edup-flat.ini")),
              "the legacy edvr.ini and edvr-flat.ini stay in the game directory, untouched, and no edup*.ini is written there");
        check(fileExists(joinPath(gameDir, L"edup_profile.ini")) &&
              readAll(joinPath(gameDir, L"edvr_profile.ini")) == readAll(joinPath(gameDir, L"edup_profile.ini")) &&
              fileExists(joinPath(openvr, L"edup_openxr.ini")) &&
              fileExists(joinPath(openvr, L"edvr_openxr.ini")) &&
              fileExists(statePath(gameDir)) &&
              dirExists(legacyStateDirPath(gameDir)),
              "edup_* descriptor, OpenXR config and record are written; the legacy edvr_profile.ini is kept in step, "
              "edvr_openxr.ini and edvr_install\\ are left for older versions");

        {   // A game-folder edvr.ini edited after the live file (an older DLL kept saving there) wins at the next install,
            // and the live file it replaces is backed up first.
            const std::string newerGameIni = std::string(userVrIni) + "\r\n[fix]\r\nlater_edit = 1\r\n";
            writeAll(joinPath(gameDir, L"edvr.ini"), newerGameIni);
            HANDLE h = CreateFileW(joinPath(gameDir, L"edvr.ini").c_str(), FILE_WRITE_ATTRIBUTES, FILE_SHARE_READ, nullptr,
                                   OPEN_EXISTING, 0, nullptr);
            if (h != INVALID_HANDLE_VALUE) {
                FILETIME later{};
                GetSystemTimeAsFileTime(&later);
                ULARGE_INTEGER t;
                t.LowPart = later.dwLowDateTime; t.HighPart = later.dwHighDateTime;
                t.QuadPart += 10ull * 60ull * 10000000ull;   // ten minutes after now: newer than the live file
                later.dwLowDateTime = t.LowPart; later.dwHighDateTime = t.HighPart;
                SetFileTime(h, nullptr, nullptr, &later);
                CloseHandle(h);
            }
            const Survey again = surveyTarget(gi, userSettingsDir);
            check(again.iniPresent && again.iniFromLegacy && again.iniText == newerGameIni,
                  "a game-folder edvr.ini newer than the live edup.ini is the one the next install merges");
        }

        // SettingsModel edits the per-user edup.ini directly without writing to gameDir.
        SettingsModel userModel;
        check(userModel.load(gameDir, "vr", userSettingsDir) &&
              _wcsicmp(userModel.iniPath().c_str(), joinPath(userSettingsDir, L"edup.ini").c_str()) == 0,
              "SettingsModel targets %LOCALAPPDATA%\\EDUP\\<install>\\edup.ini");
        removeTree(migRoot);
    }

    {   // Linux (Proton): the per-game settings folder follows Elite's own prefix, where the game's DLL reads it.
        printf("\nsettings folder under Proton follows Elite's prefix\n");
        const std::wstring lib = joinPath(scratch, L"proton_root\\steamapps");
        const std::wstring gameDir = joinPath(lib, L"common\\Elite Dangerous\\Products\\elite-dangerous-odyssey-64");
        const std::wstring pfxLocal = joinPath(lib, L"compatdata\\359320\\pfx\\drive_c\\users\\steamuser\\AppData\\Local");
        makeTree(gameDir);
        check(protonLocalAppDataForGame(gameDir).empty(), "no compatdata prefix yet: no Proton folder is named");
        makeTree(pfxLocal);
        check(_wcsicmp(protonLocalAppDataForGame(gameDir).c_str(), pfxLocal.c_str()) == 0,
              "a game under a Steam library names its compatdata 359320 prefix's AppData\\Local");
        const std::wstring own = defaultMirrorRoot();
        check(_wcsicmp(settingsRootForGame(gameDir, own, true).c_str(), joinPath(pfxLocal, L"EDUP").c_str()) == 0,
              "under Wine the launcher's default root becomes the game prefix's EDUP folder");
        check(settingsRootForGame(gameDir, own, false) == own, "on Windows the default root is used as it is");
        const std::wstring chosen = joinPath(scratch, L"chosen_data_root");
        check(settingsRootForGame(gameDir, chosen, true) == chosen, "a --data-root the caller chose is used as given, even under Wine");
        check(settingsRootForGame(joinPath(scratch, L"not_steam\\game"), own, true) == own,
              "a game outside a Steam library keeps the default root");
        removeTree(joinPath(scratch, L"proton_root"));
    }

    {   // Optional tailored 2DMigoto runtime for EDHM: backup on opt-in, upgrade preservation,
        // exact opt-out restore, antivirus-missing restore, player-update respect, tampered-backup
        // refusal, no-prior-DLL removal, non-EDHM safety, missing-notices block, and uninstall restore.
        printf("\noptional tailored 2DMigoto runtime for EDHM\n");
        const std::wstring edhmRoot = joinPath(scratch, L"edhm_2dmigoto");
        removeTree(edhmRoot);
        const std::wstring gameDir = joinPath(edhmRoot, L"game");
        const std::wstring openvr = joinPath(gameDir, L"Openvr\\win64");
        const std::wstring userSettingsDir = joinPath(edhmRoot, L"user_settings");
        makeTree(openvr);
        makeTree(userSettingsDir);
        const std::string stockOpenvr = syntheticPe({"VR_InitInternal", "VR_GetGenericInterface"});
        const std::string edupGfx = syntheticPe({"edvrAcquireNativeGraphics"});
        const std::string edupRt = syntheticPe({"VR_InitInternal", "edvrConfigureNativeRuntime"});
        const std::string loaderBytes = syntheticPe({"xrGetInstanceProcAddr"});
        const std::string stdEdhmV1 = syntheticPe({"D3D11CreateDevice"}) + "3Dmigoto_STD_EDHM_V1";
        const std::string stdEdhmV2 = syntheticPe({"D3D11CreateDevice"}) + "3Dmigoto_STD_EDHM_V2_PLAYER_UPDATE";
        const std::string migotoV1 = syntheticPe({"D3D11CreateDevice"}) + "2DMigoto_V1";
        const std::string migotoV2 = syntheticPe({"D3D11CreateDevice"}) + "2DMigoto_V2";
        const std::string gplText = "GNU GENERAL PUBLIC LICENSE Version 3\n";
        const std::string thirdPartyText = "EDHM_2DMigoto PCRE2 DirectXTK notices\n";

        auto makeEdhmPayload = [&](const std::string& migotoBytes, bool includeNotices) {
            PayloadInfo p;
            p.version = "v0.99.0";
            auto add = [&](const char* id, TargetRoot root, const char* path, ExistingMode mode,
                           unsigned profiles, const char* opt, const std::string& bytes) {
                PayloadFileEntry e;
                e.file.id = id;
                e.file.target.root = root;
                e.file.target.path = path;
                e.file.existing = mode;
                e.file.when.profiles = profiles;
                if (opt) { e.file.when.option = opt; e.file.when.present = true; }
                else if (profiles) e.file.when.present = true;
                e.owned = std::make_shared<const std::string>(bytes);
                e.data = e.owned->data();
                e.size = e.owned->size();
                e.sha = sha256Bytes(e.data, e.size);
                e.file.sha256 = e.sha;
                e.file.size = e.size;
                e.valid = true;
                p.files.push_back(std::move(e));
            };
            add("graphics", TargetRoot::Game, "d3d11.dll", ExistingMode::Chain, kProfileAll, nullptr, edupGfx);
            add("runtime", TargetRoot::Openvr, "openvr_api.dll", ExistingMode::Runtime, kProfileVr, nullptr, edupRt);
            add("openxr_loader", TargetRoot::Openvr, "openxr_loader.dll", ExistingMode::Replace, kProfileVr, nullptr, loaderBytes);
            add("openxr_license", TargetRoot::Openvr, "OPENXR-LOADER-LICENSE.txt", ExistingMode::Replace, kProfileVr, nullptr, "Apache-2.0\n");
            add("settings_vr", TargetRoot::Game, "edvr.ini", ExistingMode::Settings, kProfileVr, nullptr, "[fix]\r\n[advanced]\r\nreal_dll =\r\n");
            add("settings_flat", TargetRoot::Game, "edvr-flat.ini", ExistingMode::Settings, kProfileFlat, nullptr, "[fix]\r\n");
            if (!migotoBytes.empty()) {
                add("edhm_2dmigoto", TargetRoot::Game, "d3d11_edhm.dll", ExistingMode::OptIn, 0, "edhm_2dmigoto", migotoBytes);
                if (includeNotices) {
                    add("edhm_2dmigoto_license", TargetRoot::Game, "EDHM-2DMIGOTO-LICENSE.txt", ExistingMode::Owned, 0, "edhm_2dmigoto", gplText);
                    add("edhm_2dmigoto_third_party", TargetRoot::Game, "EDHM-2DMIGOTO-THIRD-PARTY.txt", ExistingMode::Owned, 0, "edhm_2dmigoto", thirdPartyText);
                }
            }
            return p;
        };
        auto providerFor = [](const PayloadInfo& p) {
            return [&p](const std::string& id, const void** data, size_t* size) {
                const PayloadFileEntry* f = p.find(id);
                if (!f) return false;
                *data = f->data;
                *size = f->size;
                return true;
            };
        };

        writeAll(joinPath(gameDir, L"EliteDangerous64.exe"), "stub");
        writeAll(joinPath(openvr, L"openvr_api.dll"), stockOpenvr);
        GameInstall gi;
        gi.dir = gameDir;
        gi.openvrDir = openvr;
        gi.source = L"Steam";
        auto surveyEdhm = [&]() {
            Survey s = surveyTarget(gi, userSettingsDir);
            s.eliteKind = EliteExeKind::OdysseyQualified;
            s.gameRunningHere = s.gameRunningElsewhere = s.gameRunStateUnknown = false;
            return s;
        };

        // 1. Non-EDHM folder: turning option ON drops no orphan d3d11_edhm.dll or notices.
        const PayloadInfo p1 = makeEdhmPayload(migotoV1, true);
        Options opt;
        opt.scope = "both";
        opt.backupStamp = L"t1";
        opt.nowUtc = "2026-11-22T00:00:00Z";
        opt.settingsDir = userSettingsDir;
        opt.edhm2dMigoto = true;
        {
            const Survey s0 = surveyEdhm();
            const Plan plan = planInstall(s0, opt, p1);
            check(!plan.blocked, "non-EDHM folder with edhm2dMigoto=true is not blocked");
            const ApplyResult r = applyPlan(plan, providerFor(p1));
            check(r.ok, "non-EDHM install applies", r.error);
            check(!fileExists(joinPath(gameDir, L"d3d11_edhm.dll")) &&
                  !fileExists(joinPath(gameDir, L"EDHM-2DMIGOTO-LICENSE.txt")) &&
                  !fileExists(joinPath(gameDir, L"EDHM-2DMIGOTO-THIRD-PARTY.txt")),
                  "non-EDHM folder gets no orphan d3d11_edhm.dll or notices");
        }

        // 2. Missing notices blocks install when option is ON.
        writeAll(joinPath(gameDir, L"d3d11_edhm.dll"), stdEdhmV1);
        {
            const PayloadInfo noNotices = makeEdhmPayload(migotoV1, false);
            const Survey s1 = surveyEdhm();
            const Plan blocked = planInstall(s1, opt, noNotices);
            check(blocked.blocked, "edhm_2dmigoto without license notices is blocked");
        }

        // 3. Opt-in over standard d3d11_edhm.dll: backs up standard DLL, writes 2DMigoto + notices.
        opt.backupStamp = L"t2";
        {
            const Survey s1 = surveyEdhm();
            const Plan plan = planInstall(s1, opt, p1);
            check(!plan.blocked && !plan.nothingToDo, "opt-in over standard d3d11_edhm.dll produces work");
            const ApplyResult r = applyPlan(plan, providerFor(p1));
            check(r.ok, "opt-in applies cleanly", r.error);
            check(readAll(joinPath(gameDir, L"d3d11_edhm.dll")) == migotoV1, "d3d11_edhm.dll is now 2DMigoto v1");
            check(readAll(joinPath(gameDir, L"EDHM-2DMIGOTO-LICENSE.txt")) == gplText &&
                  readAll(joinPath(gameDir, L"EDHM-2DMIGOTO-THIRD-PARTY.txt")) == thirdPartyText,
                  "both 2DMigoto license notices were placed");
            const InstallState st = readState(gameDir);
            const FileRecord* rec = st.file("edhm_2dmigoto");
            check(rec != nullptr && rec->existing == "opt_in" &&
                  rec->sha256 == sha256Bytes(migotoV1.data(), migotoV1.size()) &&
                  rec->beforeSha256 == sha256Bytes(stdEdhmV1.data(), stdEdhmV1.size()) && !rec->backup.empty(),
                  "state.ini records 2DMigoto hash, original standard before_sha256 and backup path");
            check(readAll(joinPath(gameDir, rec->backup)) == stdEdhmV1,
                  "recorded backup holds exact original standard d3d11_edhm.dll bytes");
        }

        // 4. Upgrade 2DMigoto v1 -> v2 preserves original standard d3d11_edhm.dll backup & before_sha256.
        const PayloadInfo p2 = makeEdhmPayload(migotoV2, true);
        opt.backupStamp = L"t3";
        {
            const Survey s2 = surveyEdhm();
            const Plan plan = planInstall(s2, opt, p2);
            check(!plan.blocked && !plan.nothingToDo, "2DMigoto v1->v2 upgrade produces work");
            const ApplyResult r = applyPlan(plan, providerFor(p2));
            check(r.ok, "2DMigoto upgrade applies", r.error);
            check(readAll(joinPath(gameDir, L"d3d11_edhm.dll")) == migotoV2, "d3d11_edhm.dll upgraded to 2DMigoto v2");
            const InstallState st = readState(gameDir);
            const FileRecord* rec = st.file("edhm_2dmigoto");
            check(rec != nullptr && rec->beforeSha256 == sha256Bytes(stdEdhmV1.data(), stdEdhmV1.size()) &&
                  readAll(joinPath(gameDir, rec->backup)) == stdEdhmV1,
                  "2DMigoto upgrade preserves original standard d3d11_edhm.dll backup");
        }

        // 5. Antivirus interference: 2DMigoto d3d11_edhm.dll deleted from disk -> opt-out restores original!
        DeleteFileW(joinPath(gameDir, L"d3d11_edhm.dll").c_str());
        check(!fileExists(joinPath(gameDir, L"d3d11_edhm.dll")), "simulated AV removed d3d11_edhm.dll");
        opt.edhm2dMigoto = false;
        opt.backupStamp = L"t4";
        {
            const Survey sAv = surveyEdhm();
            const Plan plan = planInstall(sAv, opt, p2);
            check(!plan.blocked && !plan.nothingToDo, "AV-missing fallback restore plan is not blocked");
            const ApplyResult r = applyPlan(plan, providerFor(p2));
            check(r.ok, "AV-missing fallback restore applies", r.error);
            check(readAll(joinPath(gameDir, L"d3d11_edhm.dll")) == stdEdhmV1,
                  "AV-missing fallback restored original standard d3d11_edhm.dll");
            check(!fileExists(joinPath(gameDir, L"EDHM-2DMIGOTO-LICENSE.txt")) &&
                  !fileExists(joinPath(gameDir, L"EDHM-2DMIGOTO-THIRD-PARTY.txt")),
                  "AV-missing fallback removed 2DMigoto notices");
            check(readState(gameDir).file("edhm_2dmigoto") == nullptr, "edhm_2dmigoto record cleared after restore");
        }

        // 6. Re-enable, then tamper with backup -> opt-out MUST block rather than claim Standard.
        opt.edhm2dMigoto = true;
        opt.backupStamp = L"t5";
        {
            const Survey sRe = surveyEdhm();
            check(applyPlan(planInstall(sRe, opt, p2), providerFor(p2)).ok, "re-enabled 2DMigoto v2");
            const InstallState st = readState(gameDir);
            const std::wstring bakPath = joinPath(gameDir, st.file("edhm_2dmigoto")->backup);
            const std::string savedBak = readAll(bakPath);
            writeAll(bakPath, "CORRUPTED_BACKUP");
            opt.edhm2dMigoto = false;
            opt.backupStamp = L"t6";
            const Plan blocked = planInstall(surveyEdhm(), opt, p2);
            check(blocked.blocked, "opt-out blocks when standard backup hash no longer matches");
            // Restore valid backup, then verify exact normal opt-out restores standard DLL cleanly.
            writeAll(bakPath, savedBak);
            const Plan restorePlan = planInstall(surveyEdhm(), opt, p2);
            check(!restorePlan.blocked && applyPlan(restorePlan, providerFor(p2)).ok, "exact opt-out succeeds once backup is intact");
            check(readAll(joinPath(gameDir, L"d3d11_edhm.dll")) == stdEdhmV1, "exact opt-out restored standard d3d11_edhm.dll");
        }

        // 7. Player updates EDHM themselves while option is ON -> NOT silently overwritten!
        opt.edhm2dMigoto = true;
        opt.backupStamp = L"t7";
        check(applyPlan(planInstall(surveyEdhm(), opt, p1), providerFor(p1)).ok, "enabled 2DMigoto v1");
        writeAll(joinPath(gameDir, L"d3d11_edhm.dll"), stdEdhmV2);  // player ran EDHM updater!
        opt.backupStamp = L"t8";
        {
            const Plan plan = planInstall(surveyEdhm(), opt, p2);
            check(!plan.blocked, "player-updated EDHM install plan is not blocked");
            check(applyPlan(plan, providerFor(p2)).ok, "player-updated EDHM install finishes");
            check(readAll(joinPath(gameDir, L"d3d11_edhm.dll")) == stdEdhmV2,
                  "player's newer standard d3d11_edhm.dll was kept, NOT silently overwritten");
            check(readState(gameDir).file("edhm_2dmigoto") == nullptr, "ownership cleared after player updated EDHM");
            check(!fileExists(joinPath(gameDir, L"EDHM-2DMIGOTO-LICENSE.txt")), "leftover 2DMigoto notices cleaned up");
        }

        // 8. Next explicit opt-in backs up the player's NEW stdEdhmV2, and uninstall (--purge) restores stdEdhmV2 as d3d11.dll!
        opt.edhm2dMigoto = true;
        opt.backupStamp = L"t9";
        {
            // Ensure chainTarget points at d3d11_edhm.dll for unchain test.
            InstallState st = readState(gameDir);
            st.chainTarget = L"d3d11_edhm.dll";
            st.chainMod = L"EDHM";
            writeAll(statePath(gameDir), serializeState(st));
            check(applyPlan(planEdhmToggle(surveyEdhm(), opt, p2), providerFor(p2)).ok,
                  "re-enabling backs up player's newer stdEdhmV2");
            check(readAll(joinPath(gameDir, L"d3d11_edhm.dll")) == migotoV2, "2DMigoto v2 installed over stdEdhmV2");
            Options uopt;
            uopt.purge = true;
            uopt.removeSettings = true;
            uopt.settingsDir = userSettingsDir;
            const Plan uplan = planUninstall(surveyEdhm(), uopt, p2);
            check(!uplan.blocked, "purge uninstall with active 2DMigoto is not blocked");
            const ApplyResult ur = applyPlan(uplan, providerFor(p2));
            check(ur.ok, "purge uninstall applies", ur.error);
            check(readAll(joinPath(gameDir, L"d3d11.dll")) == stdEdhmV2,
                  "uninstall restored player's backed-up stdEdhmV2 back to d3d11.dll before purging backups");
            check(!fileExists(joinPath(gameDir, L"d3d11_edhm.dll")) &&
                  !fileExists(joinPath(gameDir, L"EDHM-2DMIGOTO-LICENSE.txt")),
                  "uninstall removed 2DMigoto d3d11_edhm.dll and its notices");
        }

        // 9. Fresh EDHM sitting in d3d11.dll + edhm2dMigoto=true in ONE pass:
        //    chains d3d11.dll, backs up original stdEdhmV2, places 2DMigoto in d3d11_edhm.dll,
        //    and later opt-out restores stdEdhmV2 into d3d11_edhm.dll!
        {
            check(readAll(joinPath(gameDir, L"d3d11.dll")) == stdEdhmV2, "fresh EDHM sits in d3d11.dll");
            opt.edhm2dMigoto = true;
            opt.backupStamp = L"t9b";
            Survey sFresh = surveyEdhm();
            sFresh.d3d11.kind = DllKind::Foreign;
            sFresh.d3d11.product = L"3Dmigoto";
            const Plan onePass = planInstall(sFresh, opt, p2);
            check(!onePass.blocked, "fresh EDHM in d3d11.dll + edhm2dMigoto=true plans in one pass");
            const ApplyResult rOne = applyPlan(onePass, providerFor(p2));
            check(rOne.ok, "fresh EDHM one-pass install applies", rOne.error);
            check(readAll(joinPath(gameDir, L"d3d11.dll")) == edupGfx &&
                  readAll(joinPath(gameDir, L"d3d11_edhm.dll")) == migotoV2,
                  "one-pass install placed ED-UP d3d11.dll and 2DMigoto d3d11_edhm.dll");
            const InstallState st = readState(gameDir);
            const FileRecord* rec = st.file("edhm_2dmigoto");
            check(rec != nullptr && rec->beforeSha256 == sha256Bytes(stdEdhmV2.data(), stdEdhmV2.size()) &&
                  readAll(joinPath(gameDir, rec->backup)) == stdEdhmV2,
                  "one-pass install backed up original d3d11.dll bytes for opt-out restore");
            opt.edhm2dMigoto = false;
            opt.backupStamp = L"t9c";
            const ApplyResult rOff = applyPlan(planInstall(surveyEdhm(), opt, p2), providerFor(p2));
            check(rOff.ok && readAll(joinPath(gameDir, L"d3d11_edhm.dll")) == stdEdhmV2,
                  "opt-out after one-pass install restores original standard EDHM into d3d11_edhm.dll", rOff.error);
        }

        // 10. No-prior-DLL opt-in (only d3dx.ini present) -> exact opt-out deletes our d3d11_edhm.dll.
        DeleteFileW(joinPath(gameDir, L"d3d11_edhm.dll").c_str());
        {
            InstallState st = readState(gameDir);
            st.chainTarget.clear();
            st.chainMod.clear();
            writeAll(statePath(gameDir), serializeState(st));
        }
        writeAll(joinPath(gameDir, L"d3dx.ini"), "[Loader]\n");
        opt.edhm2dMigoto = true;
        opt.backupStamp = L"t10";
        {
            const ApplyResult r = applyPlan(planInstall(surveyEdhm(), opt, p2), providerFor(p2));
            check(r.ok, "opt-in with d3dx.ini only applies", r.error);
            check(readAll(joinPath(gameDir, L"d3d11_edhm.dll")) == migotoV2, "2DMigoto placed when d3dx.ini present");
            check(readState(gameDir).file("edhm_2dmigoto")->beforeSha256.empty(), "no prior DLL recorded");
            opt.edhm2dMigoto = false;
            opt.backupStamp = L"t11";
            const Plan offPlan = planInstall(surveyEdhm(), opt, p2);
            const ApplyResult rOff = applyPlan(offPlan, providerFor(p2));
            check(!offPlan.blocked && rOff.ok, "opt-out with no prior DLL applies", rOff.error);
            check(!fileExists(joinPath(gameDir, L"d3d11_edhm.dll")) &&
                  !fileExists(joinPath(gameDir, L"EDHM-2DMIGOTO-LICENSE.txt")),
                  "opt-out removed 2DMigoto d3d11_edhm.dll and notices cleanly");
        }

        // 11. EDHM d3dx.ini compatibility backup/patch/restore + [Logging] hide toggles.
        {
            const std::string sampleD3dx =
                "\xEF\xBB\xBF; EDHM d3dx.ini sample\r\n"
                "[Logging]\r\n"
                "show_warnings = 1 ; keep inline comment\r\n"
                "; show_reload_message = 1\r\n"
                "\r\n"
                "[System]\r\n"
                "load_library_redirect = 2 ; standard default\r\n"
                "; disabled in sample\r\n"
                "allow_platform_update = 0\r\n"
                "\r\n"
                "[Device]\r\n"
                "upscaling = 1\r\n"
                "full_screen = 0\r\n";

            // Pure helpers: effective-value checks, read, snapshot, apply, logging toggles, and surgical restore.
            check(!readEdhmHideReloadMessages(sampleD3dx),
                  "commented show_reload_message reads as Off (shown)");
            check(!readEdhmHideWarnings(sampleD3dx),
                  "show_warnings = 1 reads as Off (shown)");
            check(!edhmD3dxCompatSatisfied(sampleD3dx),
                  "edhmD3dxCompatSatisfied rejects explicit allow_platform_update = 0 and upscaling = 1");

            // Effective-value checks (Sean final review #2): stock EDHM with load_library_redirect = 2,
            // absent or truthy allow_platform_update (1/true/yes/on, even with trailing whitespace),
            // and absent or 0 upscaling is already satisfied and left byte-identical without backup.
            {
                const std::string stockD3dx =
                    "[System]\r\n"
                    "load_library_redirect = 2\r\n"
                    "; allow_platform_update = 0\r\n"
                    "[Device]\r\n"
                    "upscaling = 0\r\n";
                check(edhmD3dxCompatSatisfied(stockD3dx) &&
                          applyEdhmD3dxCompat(stockD3dx) == stockD3dx &&
                          !snapshotEdhmD3dxCompat(stockD3dx).anySaved(),
                      "stock d3dx.ini with load_library_redirect=2, absent allow_platform_update, upscaling=0 is satisfied untouched");
                const std::string truthyWsD3dx =
                    "[System]\r\n"
                    "load_library_redirect = 2\r\n"
                    "allow_platform_update = true   \r\n"
                    "[Device]\r\n"
                    "full_screen = 0\r\n";
                check(edhmD3dxCompatSatisfied(truthyWsD3dx) &&
                          applyEdhmD3dxCompat(truthyWsD3dx) == truthyWsD3dx &&
                          !snapshotEdhmD3dxCompat(truthyWsD3dx).anySaved(),
                      "allow_platform_update = true with trailing whitespace and absent upscaling is satisfied untouched");
                const std::string yesOnD3dx =
                    "[System]\r\nallow_platform_update = YES\r\n[Device]\r\nupscaling = 0\r\n";
                const std::string onD3dx =
                    "[System]\r\nallow_platform_update = on\r\n";
                check(edhmD3dxCompatSatisfied(yesOnD3dx) && edhmD3dxCompatSatisfied(onD3dx),
                      "allow_platform_update = YES / on are recognized as truthy");
                // Only one key incompatible: snapshot and edit ONLY that key, leaving the satisfied key untouched.
                const std::string onlyUpscalingBad =
                    "[System]\r\nload_library_redirect = 2\r\nallow_platform_update = true\r\n[Device]\r\nupscaling = 2\r\n";
                const EdhmD3dxBackup partialSnap = snapshotEdhmD3dxCompat(onlyUpscalingBad);
                const std::string partialPatched = applyEdhmD3dxCompat(onlyUpscalingBad);
                check(!partialSnap.allowPlatformUpdateSaved && partialSnap.upscalingSaved &&
                          partialSnap.upscaling.present && partialSnap.upscaling.value == "2" &&
                          readD3dxKey(partialPatched, "System", "load_library_redirect").value == "2" &&
                          readD3dxKey(partialPatched, "System", "allow_platform_update").value == "true" &&
                          readD3dxKey(partialPatched, "Device", "upscaling").value == "0",
                      "partial incompatibility backs up and patches only the failing key");
            }

            const EdhmD3dxBackup snap = snapshotEdhmD3dxCompat(sampleD3dx);
            check(snap.compatSaved() && snap.allowPlatformUpdateSaved && snap.allowPlatformUpdate.present &&
                      snap.allowPlatformUpdate.value == "0" && snap.upscalingSaved &&
                      snap.upscaling.present && snap.upscaling.value == "1",
                  "snapshotEdhmD3dxCompat captures only failing compatibility keys");

            const std::string patched = applyEdhmD3dxCompat(sampleD3dx);
            check(readD3dxKey(patched, "System", "load_library_redirect").value == "2" &&
                      readD3dxKey(patched, "System", "allow_platform_update").value == "1" &&
                      readD3dxKey(patched, "Device", "upscaling").value == "0" &&
                      edhmD3dxCompatSatisfied(patched),
                  "applyEdhmD3dxCompat leaves load_library_redirect=2 untouched and sets allow_platform_update=1, upscaling=0");
            check(patched.find("; standard default") != std::string::npos &&
                      patched.find("; disabled in sample") != std::string::npos &&
                      readD3dxKey(patched, "Device", "full_screen").value == "0" &&
                      patched.size() >= 3 && static_cast<unsigned char>(patched[0]) == 0xEF,
                  "applyEdhmD3dxCompat preserves BOM, comments, inline comments, and unrelated keys");

            std::string withLogging = setEdhmHideReloadMessages(patched, true);
            withLogging = setEdhmHideWarnings(withLogging, true);
            check(readEdhmHideReloadMessages(withLogging) &&
                      readD3dxKey(withLogging, "Logging", "show_reload_message").value == "0",
                  "setEdhmHideReloadMessages(true) sets [Logging] show_reload_message = 0");
            check(readEdhmHideWarnings(withLogging) &&
                      readD3dxKey(withLogging, "Logging", "show_warnings").value == "0" &&
                      withLogging.find("; keep inline comment") != std::string::npos,
                  "setEdhmHideWarnings(true) sets [Logging] show_warnings = 0 while preserving inline comment");

            const std::string restored = restoreEdhmD3dxCompat(withLogging, snap);
            check(readD3dxKey(restored, "System", "load_library_redirect").value == "2" &&
                      readD3dxKey(restored, "System", "allow_platform_update").value == "0" &&
                      readD3dxKey(restored, "Device", "upscaling").value == "1",
                  "restoreEdhmD3dxCompat restores original compatibility values without touching load_library_redirect");
            check(readEdhmHideReloadMessages(restored) && readEdhmHideWarnings(restored),
                  "restoreEdhmD3dxCompat preserves user [Logging] hide toggles");

            const std::string unhidden = setEdhmHideWarnings(setEdhmHideReloadMessages(restored, false), false);
            check(!readEdhmHideReloadMessages(unhidden) &&
                      readD3dxKey(unhidden, "Logging", "show_reload_message").value == "1" &&
                      !readEdhmHideWarnings(unhidden) &&
                      readD3dxKey(unhidden, "Logging", "show_warnings").value == "1",
                  "toggling hide flags Off writes 1 for both show_reload_message and show_warnings");

            // End-to-end planInstall -> idempotent repair -> opt-out -> planEdhmRestore -> planUninstall.
            writeAll(joinPath(gameDir, L"d3d11_edhm.dll"), stdEdhmV2);
            writeAll(joinPath(gameDir, L"d3dx.ini"), sampleD3dx);
            {
                InstallState st = readState(gameDir);
                st.chainTarget = L"d3d11_edhm.dll";
                st.chainMod = L"EDHM";
                st.edhmD3dxBackup = EdhmD3dxBackup{};
                writeAll(statePath(gameDir), serializeState(st));
            }
            opt.edhm2dMigoto = true;
            opt.repair = false;
            opt.backupStamp = L"t12a";
            {
                const ApplyResult r = applyPlan(planInstall(surveyEdhm(), opt, p2), providerFor(p2));
                check(r.ok, "opt-in with d3dx.ini applies", r.error);
                const std::string diskIni = readAll(joinPath(gameDir, L"d3dx.ini"));
                check(readD3dxKey(diskIni, "System", "load_library_redirect").value == "2" &&
                          readD3dxKey(diskIni, "System", "allow_platform_update").value == "1" &&
                          readD3dxKey(diskIni, "Device", "upscaling").value == "0",
                      "planInstall opt-in leaves load_library_redirect=2 untouched and sets allow_platform_update=1, upscaling=0");
                const InstallState st = readState(gameDir);
                check(st.edhmD3dxBackup.allowPlatformUpdateSaved &&
                          st.edhmD3dxBackup.allowPlatformUpdate.present &&
                          st.edhmD3dxBackup.allowPlatformUpdate.value == "0" &&
                          st.edhmD3dxBackup.upscalingSaved &&
                          st.edhmD3dxBackup.upscaling.present &&
                          st.edhmD3dxBackup.upscaling.value == "1",
                      "state.ini persists original d3dx.ini compatibility key backup");
            }
            // Repair / re-run with edhm2dMigoto=true MUST NOT overwrite saved originals with 1/0.
            opt.repair = true;
            opt.backupStamp = L"t12b";
            {
                const ApplyResult r = applyPlan(planInstall(surveyEdhm(), opt, p2), providerFor(p2));
                check(r.ok, "repair while edhm2dMigoto=true succeeds", r.error);
                const InstallState st = readState(gameDir);
                check(st.edhmD3dxBackup.allowPlatformUpdateSaved &&
                          st.edhmD3dxBackup.allowPlatformUpdate.value == "0" &&
                          st.edhmD3dxBackup.upscalingSaved &&
                          st.edhmD3dxBackup.upscaling.value == "1",
                      "repair preserves original d3dx.ini backup rather than clobbering with applied values");
            }
            // User edits show_reload_message=0 & show_warnings=0 while 2DMigoto is enabled; opt-out restores only compat keys.
            writeAll(joinPath(gameDir, L"d3dx.ini"),
                     setEdhmHideWarnings(setEdhmHideReloadMessages(readAll(joinPath(gameDir, L"d3dx.ini")), true), true));
            opt.repair = false;
            opt.edhm2dMigoto = false;
            opt.backupStamp = L"t12c";
            {
                const ApplyResult r = applyPlan(planInstall(surveyEdhm(), opt, p2), providerFor(p2));
                check(r.ok, "opt-out restores d3dx.ini compatibility keys", r.error);
                const std::string diskIni = readAll(joinPath(gameDir, L"d3dx.ini"));
                check(readD3dxKey(diskIni, "System", "load_library_redirect").value == "2" &&
                          readD3dxKey(diskIni, "System", "allow_platform_update").value == "0" &&
                          readD3dxKey(diskIni, "Device", "upscaling").value == "1" &&
                          readEdhmHideReloadMessages(diskIni) && readEdhmHideWarnings(diskIni),
                      "opt-out restored exact d3dx.ini compat keys while keeping [Logging] toggles");
                check(!readState(gameDir).edhmD3dxBackup.compatSaved(),
                      "opt-out cleared [edhm_d3dx_backup] in state.ini");
            }
            // Re-enable, then exercise offline planEdhmRestore (AV fallback) -> restores d3dx.ini too!
            opt.edhm2dMigoto = true;
            opt.backupStamp = L"t12d";
            check(applyPlan(planInstall(surveyEdhm(), opt, p2), providerFor(p2)).ok,
                  "re-enable before planEdhmRestore applies");
            {
                Options ropt;
                ropt.nowUtc = "2026-11-22T09:00:00Z";
                const Plan rplan = planEdhmRestore(surveyEdhm(), ropt);
                const ApplyResult rr = applyPlan(rplan, nullptr);
                check(!rplan.blocked && rr.ok, "planEdhmRestore restores DLL and d3dx.ini", rr.error);
                const std::string diskIni = readAll(joinPath(gameDir, L"d3dx.ini"));
                check(readD3dxKey(diskIni, "System", "load_library_redirect").value == "2" &&
                          readD3dxKey(diskIni, "System", "allow_platform_update").value == "0" &&
                          readD3dxKey(diskIni, "Device", "upscaling").value == "1" &&
                          !readState(gameDir).edhmD3dxBackup.compatSaved(),
                      "planEdhmRestore restored backed-up d3dx.ini keys and cleared backup state");
            }
            // Re-enable, then uninstall -> restores d3dx.ini too!
            opt.edhm2dMigoto = true;
            opt.backupStamp = L"t12e";
            check(applyPlan(planInstall(surveyEdhm(), opt, p2), providerFor(p2)).ok,
                  "re-enable before planUninstall applies");
            // Finding #4: d3dx.ini-only drift is repaired on normal (non-repair) planInstall.
            writeAll(joinPath(gameDir, L"d3dx.ini"),
                     setD3dxKey(readAll(joinPath(gameDir, L"d3dx.ini")), "Device", "upscaling", "1"));
            opt.repair = false;
            opt.backupStamp = L"t12f";
            {
                const Plan fixIniPlan = planInstall(surveyEdhm(), opt, p2);
                check(!fixIniPlan.nothingToDo, "d3dx.ini-only drift is NOT dropped as nothingToDo on normal reinstall");
                const ApplyResult fr = applyPlan(fixIniPlan, providerFor(p2));
                check(fr.ok && readD3dxKey(readAll(joinPath(gameDir, L"d3dx.ini")), "Device", "upscaling").value == "0",
                      "normal reinstall restored d3dx.ini upscaling = 0", fr.error);
            }
            // Finding #2: editing d3dx.ini after planning causes applyPlan to refuse rather than overwrite user edits.
            {
                writeAll(joinPath(gameDir, L"d3dx.ini"),
                         setD3dxKey(readAll(joinPath(gameDir, L"d3dx.ini")), "Device", "upscaling", "1"));
                const Plan stalePlan = planInstall(surveyEdhm(), opt, p2);
                const std::string concurrentEdit =
                    setD3dxKey(readAll(joinPath(gameDir, L"d3dx.ini")), "Logging", "custom_user_edit", "42");
                writeAll(joinPath(gameDir, L"d3dx.ini"), concurrentEdit);
                const ApplyResult sr = applyPlan(stalePlan, providerFor(p2));
                check(!sr.ok && readAll(joinPath(gameDir, L"d3dx.ini")) == concurrentEdit,
                      "stale plan refuses to overwrite concurrent d3dx.ini edits");
                // Re-apply cleanly from fresh survey so state is consistent for uninstall tests below.
                check(applyPlan(planInstall(surveyEdhm(), opt, p2), providerFor(p2)).ok,
                      "fresh plan after concurrent edit applies cleanly");
            }
            // Finding #3: unreadable d3dx.ini blocks uninstall rather than discarding backup state.
            {
                Survey sUnreadable = surveyEdhm();
                sUnreadable.d3dxIniPresent = true;
                sUnreadable.d3dxIniUnreadable = true;
                Options uopt;
                uopt.backupStamp = L"t12unr";
                const Plan blockedU = planUninstall(sUnreadable, uopt, p2);
                check(blockedU.blocked, "planUninstall blocks when d3dx.ini is unreadable and backup is saved");
            }
            // Finding #1 (P1): same-second backupStamp on non-purge uninstall must NOT overwrite recorded EDHM backup.
            {
                Options uopt;
                uopt.backupStamp = L"t12e";  // exact same stamp as the opt-in that created the backup!
                const Plan uplan = planUninstall(surveyEdhm(), uopt, p2);
                const ApplyResult ur = applyPlan(uplan, providerFor(p2));
                check(ur.ok, "same-stamp non-purge planUninstall succeeds without clobbering original EDHM backup", ur.error);
                check(readAll(joinPath(gameDir, L"d3d11.dll")) == stdEdhmV2,
                      "same-stamp non-purge uninstall restored exact original stdEdhmV2 bytes");
                const std::string diskIni = readAll(joinPath(gameDir, L"d3dx.ini"));
                check(readD3dxKey(diskIni, "System", "load_library_redirect").value == "2" &&
                          readD3dxKey(diskIni, "System", "allow_platform_update").value == "0" &&
                          readD3dxKey(diskIni, "Device", "upscaling").value == "1",
                      "planUninstall restored backed-up d3dx.ini compatibility keys");
            }
            // Finding #6: planEdhmToggle on unpatched folder (no ED-UP) is nothingToDo (never silently installs ED-UP).
            {
                Options topt;
                topt.edhm2dMigoto = true;
                topt.backupStamp = L"t12t0";
                const Plan tplan = planEdhmToggle(surveyEdhm(), topt, p2);
                check(tplan.nothingToDo && !tplan.blocked,
                      "planEdhmToggle does not install core ED-UP into an unpatched folder");
            }
            // Finding #7: player's external EDHM update stays protected across TWO consecutive ED-UP installs,
            // while explicit planEdhmToggle can still re-apply 2DMigoto.
            {
                opt.edhm2dMigoto = true;
                opt.backupStamp = L"t12g1";
                Survey sFresh7 = surveyEdhm();
                sFresh7.d3d11.kind = DllKind::Foreign;
                sFresh7.d3d11.product = L"3Dmigoto";
                check(applyPlan(planInstall(sFresh7, opt, p2), providerFor(p2)).ok,
                      "install before external EDHM update test applies");
                const std::string stdEdhmV3 = syntheticPe({"D3D11CreateDevice"}) + "STD-EDHM-V3-PLAYER";
                writeAll(joinPath(gameDir, L"d3d11_edhm.dll"), stdEdhmV3);
                opt.backupStamp = L"t12g2";
                check(applyPlan(planInstall(surveyEdhm(), opt, p2), providerFor(p2)).ok,
                      "1st install after player EDHM update applies");
                check(readAll(joinPath(gameDir, L"d3d11_edhm.dll")) == stdEdhmV3,
                      "1st install kept player's newer EDHM DLL");
                {
                    const std::string stoodDownIni = readAll(joinPath(gameDir, L"d3dx.ini"));
                    check(readD3dxKey(stoodDownIni, "System", "load_library_redirect").value == "2" &&
                              readD3dxKey(stoodDownIni, "System", "allow_platform_update").value == "0" &&
                              readD3dxKey(stoodDownIni, "Device", "upscaling").value == "1" &&
                              !readState(gameDir).edhmD3dxBackup.anySaved(),
                          "external EDHM update stand-down immediately restores d3dx.ini compat keys");
                }
                opt.backupStamp = L"t12g3";
                opt.repair = true;
                check(applyPlan(planInstall(surveyEdhm(), opt, p2), providerFor(p2)).ok,
                      "2nd install/repair after player EDHM update applies");
                check(readAll(joinPath(gameDir, L"d3d11_edhm.dll")) == stdEdhmV3,
                      "2nd install/repair STILL kept player's newer EDHM DLL via edhmExternalSha");
                // A second independent player EDHM update (new hash) also stays protected once stood down.
                const std::string stdEdhmV4 = syntheticPe({"D3D11CreateDevice"}) + "STD-EDHM-V4-SECOND-UPDATE";
                writeAll(joinPath(gameDir, L"d3d11_edhm.dll"), stdEdhmV4);
                opt.backupStamp = L"t12g3b";
                opt.repair = false;
                check(applyPlan(planInstall(surveyEdhm(), opt, p2), providerFor(p2)).ok,
                      "install after 2nd player EDHM update applies");
                check(readAll(joinPath(gameDir, L"d3d11_edhm.dll")) == stdEdhmV4,
                      "install keeps 2nd player EDHM update without overwriting it");
                // Even if the player's DLL is temporarily absent while stood down, planInstall must not re-arm 2DMigoto.
                DeleteFileW(joinPath(gameDir, L"d3d11_edhm.dll").c_str());
                opt.backupStamp = L"t12g3c";
                check(applyPlan(planInstall(surveyEdhm(), opt, p2), providerFor(p2)).ok &&
                          !fileExists(joinPath(gameDir, L"d3d11_edhm.dll")) &&
                          !readState(gameDir).edhmExternalSha.empty(),
                      "install stays stood down when external EDHM DLL goes absent instead of silently re-arming");
                writeAll(joinPath(gameDir, L"d3d11_edhm.dll"), stdEdhmV4);
                Options topt;
                topt.edhm2dMigoto = true;
                topt.backupStamp = L"t12g4";
                const ApplyResult tr = applyPlan(planEdhmToggle(surveyEdhm(), topt, p2), providerFor(p2));
                check(tr.ok && readAll(joinPath(gameDir, L"d3d11_edhm.dll")) == migotoV2,
                      "explicit planEdhmToggle re-applies 2DMigoto after external EDHM update", tr.error);
            }
            // Finding #8: uninstall when ED-UP is chained to another mod (ReShade) still restores d3d11_edhm.dll!
            {
                const std::string reshadeDll = syntheticPe({"D3D11CreateDevice"}) + "RESHADE-DLL";
                writeAll(joinPath(gameDir, L"d3d11_reshade.dll"), reshadeDll);
                InstallState st = readState(gameDir);
                st.chainTarget = L"d3d11_reshade.dll";
                st.chainMod = L"ReShade";
                writeAll(statePath(gameDir), serializeState(st));
                Options uopt;
                uopt.backupStamp = L"t12rs";
                const ApplyResult ur = applyPlan(planUninstall(surveyEdhm(), uopt, p2), providerFor(p2));
                check(ur.ok, "uninstall when chained to ReShade with active 2DMigoto succeeds", ur.error);
                check(readAll(joinPath(gameDir, L"d3d11.dll")) == reshadeDll,
                      "uninstall restored chained ReShade to d3d11.dll");
                check(readAll(joinPath(gameDir, L"d3d11_edhm.dll")) != migotoV2,
                      "uninstall also restored standard d3d11_edhm.dll even when chained to another mod");
            }
            // Sean #9: only d3dx.ini present while ED-UP is chained to another mod (ReShade) must NOT
            // drop an unchained d3d11_edhm.dll that ED-UP will never load.
            {
                DeleteFileW(joinPath(gameDir, L"d3d11_edhm.dll").c_str());
                // d3d11.dll is currently ReShade from the uninstall above; install ED-UP with opt-in ON.
                Options rsOpt;
                rsOpt.edhm2dMigoto = true;
                rsOpt.backupStamp = L"t12rs2";
                const ApplyResult rsIns = applyPlan(planInstall(surveyEdhm(), rsOpt, p2), providerFor(p2));
                check(rsIns.ok, "install with ReShade + stray d3dx.ini succeeds", rsIns.error);
                check(!fileExists(joinPath(gameDir, L"d3d11_edhm.dll")),
                      "planInstall does not place unchained d3d11_edhm.dll when chained to ReShade");
                Options rsTog;
                rsTog.edhm2dMigoto = true;
                rsTog.backupStamp = L"t12rs3";
                const Plan togPlan = planEdhmToggle(surveyEdhm(), rsTog, p2);
                check(togPlan.nothingToDo && !fileExists(joinPath(gameDir, L"d3d11_edhm.dll")),
                      "planEdhmToggle does not place unchained d3d11_edhm.dll when chained to ReShade");
                // Even if an old d3d11_edhm.dll is parked beside ReShade, neither planInstall nor
                // planEdhmToggle modifies it or patches d3dx.ini.
                writeAll(joinPath(gameDir, L"d3d11_edhm.dll"), stdEdhmV2);
                const std::string preIni = readAll(joinPath(gameDir, L"d3dx.ini"));
                rsOpt.backupStamp = L"t12rs4";
                check(applyPlan(planInstall(surveyEdhm(), rsOpt, p2), providerFor(p2)).ok,
                      "install with ReShade + parked d3d11_edhm.dll succeeds");
                check(readAll(joinPath(gameDir, L"d3d11_edhm.dll")) == stdEdhmV2 &&
                          readAll(joinPath(gameDir, L"d3dx.ini")) == preIni,
                      "planInstall leaves parked d3d11_edhm.dll and d3dx.ini untouched while chained to ReShade");
                check(planEdhmToggle(surveyEdhm(), rsTog, p2).nothingToDo,
                      "planEdhmToggle refuses to modify parked d3d11_edhm.dll while chained to ReShade");
            }
            // Sean #6b + Kilo #8: uninstall warns AND keeps 2DMigoto notices whenever unverified backup leaves 2DMigoto in place.
            {
                writeAll(joinPath(gameDir, L"d3d11_edhm.dll"), migotoV2);
                writeAll(joinPath(gameDir, L"EDHM-2DMIGOTO-LICENSE.txt"), gplText);
                writeAll(joinPath(gameDir, L"EDHM-2DMIGOTO-THIRD-PARTY.txt"), thirdPartyText);
                const std::wstring badBak = joinPath(gameDir, L"d3d11_edhm.dll.edup-backup-badsha");
                writeAll(badBak, "CORRUPT-BACKUP");
                InstallState st = readState(gameDir);
                FileRecord rec;
                rec.id = "edhm_2dmigoto";
                rec.root = "game";
                rec.path = "d3d11_edhm.dll";
                rec.sha256 = sha256Bytes(migotoV2.data(), migotoV2.size());
                rec.existing = existingName(ExistingMode::OptIn);
                rec.backup = L"d3d11_edhm.dll.edup-backup-badsha";
                rec.beforeSha256 = std::string(64, 'a');
                st.put(rec);
                for (const auto& pair : std::vector<std::pair<const char*, std::pair<const char*, std::string>>>{
                         {"edhm_2dmigoto_license", {"EDHM-2DMIGOTO-LICENSE.txt", gplText}},
                         {"edhm_2dmigoto_third_party", {"EDHM-2DMIGOTO-THIRD-PARTY.txt", thirdPartyText}}}) {
                    FileRecord nr;
                    nr.id = pair.first;
                    nr.root = "game";
                    nr.path = pair.second.first;
                    nr.existing = existingName(ExistingMode::Owned);
                    nr.sha256 = sha256Bytes(pair.second.second.data(), pair.second.second.size());
                    st.put(nr);
                }
                writeAll(statePath(gameDir), serializeState(st));
                // Also verify Repair under ReShade chain preserves existing edhm_2dmigoto recovery record!
                Options rsRep;
                rsRep.edhm2dMigoto = true;
                rsRep.repair = true;
                rsRep.backupStamp = L"t12rs5";
                check(applyPlan(planInstall(surveyEdhm(), rsRep, p2), providerFor(p2)).ok,
                      "repair under ReShade chain succeeds");
                check(readState(gameDir).file("edhm_2dmigoto") != nullptr,
                      "repair under ReShade chain preserves existing edhm_2dmigoto recovery record");
                Options uopt;
                uopt.backupStamp = L"t12badbak";
                const Plan uplan = planUninstall(surveyEdhm(), uopt, p2);
                bool sawWarning = false;
                for (const std::string& p : uplan.problems) {
                    if (p.find("d3d11_edhm.dll") != std::string::npos && p.find("backup") != std::string::npos)
                        sawWarning = true;
                }
                check(sawWarning, "planUninstall emits problem note when EDHM backup fails verification under non-EDHM chain");
                const ApplyResult ures = applyPlan(uplan, providerFor(p2));
                check(ures.ok && fileExists(joinPath(gameDir, L"EDHM-2DMIGOTO-LICENSE.txt")) &&
                          fileExists(joinPath(gameDir, L"EDHM-2DMIGOTO-THIRD-PARTY.txt")),
                      "planUninstall keeps 2DMigoto license notices when tailored DLL is retained");
            }
            // Kilo #3: planEdhmDismiss persists declining restore when d3d11_edhm.dll is missing,
            // so later Install/Repair/Uninstall never recreate the deleted DLL.
            {
                DeleteFileW(joinPath(gameDir, L"d3d11_edhm.dll").c_str());
                writeAll(joinPath(gameDir, L"d3d11.dll"), stdEdhmV2);
                Survey sD = surveyEdhm();
                sD.d3d11.kind = DllKind::Foreign;
                sD.d3d11.product = L"3Dmigoto";
                Options dOpt;
                dOpt.edhm2dMigoto = true;
                dOpt.backupStamp = L"t12dis1";
                check(applyPlan(planInstall(sD, dOpt, p2), providerFor(p2)).ok,
                      "setup EDHM 2DMigoto before dismiss test");
                DeleteFileW(joinPath(gameDir, L"d3d11_edhm.dll").c_str());
                Options disOpt;
                disOpt.nowUtc = "2026-11-22T12:00:00Z";
                const Plan disPlan = planEdhmDismiss(surveyEdhm(), disOpt);
                check(!disPlan.blocked && !disPlan.nothingToDo, "planEdhmDismiss produces work");
                check(applyPlan(disPlan, PayloadProvider{}).ok, "planEdhmDismiss applies cleanly");
                check(!fileExists(joinPath(gameDir, L"d3d11_edhm.dll")) &&
                          readState(gameDir).file("edhm_2dmigoto") == nullptr,
                      "planEdhmDismiss clears edhm_2dmigoto state without recreating d3d11_edhm.dll");
                Options afterOpt;
                afterOpt.edhm2dMigoto = false;
                afterOpt.repair = true;
                afterOpt.backupStamp = L"t12dis2";
                check(applyPlan(planInstall(surveyEdhm(), afterOpt, p2), providerFor(p2)).ok &&
                          !fileExists(joinPath(gameDir, L"d3d11_edhm.dll")),
                      "subsequent repair after dismiss does not recreate deleted d3d11_edhm.dll");
                Options afterUn;
                afterUn.backupStamp = L"t12dis3";
                check(applyPlan(planUninstall(surveyEdhm(), afterUn, p2), providerFor(p2)).ok &&
                          !fileExists(joinPath(gameDir, L"d3d11.dll")) &&
                          !fileExists(joinPath(gameDir, L"d3d11_edhm.dll")),
                      "subsequent uninstall after dismiss does not restore deleted EDHM DLL");
            }
            // Sean #5 + follow-up #1: conditional restore preserves later user edits, and duplicate keys/sections
            // read/set/remove ONLY the first active key in the first section (matching 2DMigoto's IniHandler.cpp).
            {
                const std::string dupIni =
                    "[System]\r\n"
                    "load_library_redirect = 2\r\n"
                    "allow_platform_update = false\r\n"
                    "allow_platform_update = 7\r\n"
                    "[Device]\r\n"
                    "upscaling = 1\r\n"
                    "[Device]\r\n"
                    "upscaling = 9\r\n";
                check(readD3dxKey(dupIni, "System", "allow_platform_update").value == "false" &&
                          readD3dxKey(dupIni, "Device", "upscaling").value == "1",
                      "readD3dxKey reads the first active key in the first matching section");
                const EdhmD3dxBackup dupSnap = snapshotEdhmD3dxCompat(dupIni);
                const std::string dupPatched = applyEdhmD3dxCompat(dupIni);
                check(readD3dxKey(dupPatched, "System", "load_library_redirect").value == "2" &&
                          dupPatched.find("allow_platform_update = 7") != std::string::npos &&
                          dupPatched.find("upscaling = 9") != std::string::npos &&
                          readD3dxKey(dupPatched, "System", "allow_platform_update").value == "1" &&
                          readD3dxKey(dupPatched, "Device", "upscaling").value == "0",
                      "setD3dxKey updates only the first active key in the first matching section without touching duplicates or load_library_redirect");
                // Player edits upscaling from 0 -> 2 in the first [Device]; restore must keep 2, restore untouched keys.
                const std::string playerEdited = setD3dxKey(dupPatched, "Device", "upscaling", "2");
                const std::string condRestored = restoreEdhmD3dxCompat(playerEdited, dupSnap);
                check(readD3dxKey(condRestored, "System", "load_library_redirect").value == "2" &&
                          readD3dxKey(condRestored, "System", "allow_platform_update").value == "false" &&
                          readD3dxKey(condRestored, "Device", "upscaling").value == "2" &&
                          condRestored.find("allow_platform_update = 7") != std::string::npos &&
                          condRestored.find("upscaling = 9") != std::string::npos,
                      "conditional restore keeps later user edit to upscaling while restoring untouched first-section keys");
                // Without player edit, restore puts back 1 in the first [Device] and keeps second [Device] upscaling = 9.
                const std::string cleanRestored = restoreEdhmD3dxCompat(dupPatched, dupSnap);
                check(readD3dxKey(cleanRestored, "Device", "upscaling").value == "1" &&
                          cleanRestored.find("upscaling = 9") != std::string::npos,
                      "restore on duplicate sections restores only the first section's first occurrence");
            }
            // Sean #8 + follow-up #3 + final #1: UTF-16 d3dx.ini stands 2DMigoto down in planInstall
            // without blocking core ED-UP, blocks explicit planEdhmToggle(true), and never mutates bytes.
            {
                const std::string utf16Le = std::string("\xFF\xFE[\0S\0y\0s\0t\0e\0m\0]\0\r\0\n\0", 22);
                const std::string utf16Be = std::string("\xFE\xFF\0[\0S\0y\0s\0t\0e\0m\0]", 18);
                const std::string utf16NoBom = std::string("[\0S\0y\0s\0t\0e\0m\0]", 16);
                check(isUtf16D3dx(utf16Le) && isUtf16D3dx(utf16Be) && isUtf16D3dx(utf16NoBom) &&
                          !isUtf16D3dx(sampleD3dx),
                      "isUtf16D3dx detects UTF-16 LE/BE BOM and embedded NULs, accepts UTF-8");
                check(applyEdhmD3dxCompat(utf16Le) == utf16Le && !edhmD3dxCompatSatisfied(utf16Le),
                      "UTF-16 d3dx.ini fails compat check and leaves bytes untouched");
                writeAll(joinPath(gameDir, L"d3d11.dll"), stdEdhmV2);
                writeAll(joinPath(gameDir, L"d3dx.ini"), utf16Le);
                Survey sU16 = surveyEdhm();
                sU16.d3d11.kind = DllKind::Foreign;
                sU16.d3d11.product = L"3Dmigoto";
                check(sU16.d3dxIniUtf16, "surveyTarget flags UTF-16 d3dx.ini");
                Options u16Opt;
                u16Opt.edhm2dMigoto = true;
                u16Opt.backupStamp = L"t12u16";
                const Plan u16Plan = planInstall(sU16, u16Opt, p2);
                check(!u16Plan.blocked && !u16Plan.problems.empty(),
                      "planInstall stands 2DMigoto down with a problem note instead of blocking core ED-UP on UTF-16 d3dx.ini");
                check(applyPlan(u16Plan, providerFor(p2)).ok &&
                          readAll(joinPath(gameDir, L"d3d11_edhm.dll")) == stdEdhmV2 &&
                          !fileExists(joinPath(gameDir, L"EDHM-2DMIGOTO-LICENSE.txt")) &&
                          readAll(joinPath(gameDir, L"d3dx.ini")) == utf16Le,
                      "core install succeeds beside UTF-16 d3dx.ini while standing 2DMigoto down");
                Options togU16;
                togU16.edhm2dMigoto = true;
                togU16.backupStamp = L"t12u16t";
                check(planEdhmToggle(surveyEdhm(), togU16, p2).blocked &&
                          readAll(joinPath(gameDir, L"d3d11_edhm.dll")) == stdEdhmV2 &&
                          readAll(joinPath(gameDir, L"d3dx.ini")) == utf16Le,
                      "planEdhmToggle still blocks placing 2DMigoto when d3dx.ini is UTF-16");
                Options logOpt;
                logOpt.nowUtc = "2026-11-22T12:10:00Z";
                check(planEdhmLogging(surveyEdhm(), logOpt, "show_reload_message", true).blocked,
                      "planEdhmLogging blocks on UTF-16 d3dx.ini");
                Options unU16;
                unU16.backupStamp = L"t12u16u";
                check(applyPlan(planUninstall(surveyEdhm(), unU16, p2), providerFor(p2)).ok &&
                          readAll(joinPath(gameDir, L"d3dx.ini")) == utf16Le,
                      "planUninstall leaves UTF-16 d3dx.ini untouched");
            }
            // Sean #1 + follow-up #2 & #3 + final #1/#2/#3/#4 + smaller #1:
            // read-only d3dx.ini is never unlocked; incompatible read-only stands 2DMigoto down in planInstall
            // (including restoring standard if 2DMigoto was already installed) without blocking core ED-UP,
            // blocks explicit planEdhmToggle(true), preserves edhmD3dxBackup when restore is skipped,
            // clears backup if d3dx.ini is deleted, and names original values on skipped uninstall restore.
            {
                const std::wstring d3dxPath = joinPath(gameDir, L"d3dx.ini");
                writeAll(joinPath(gameDir, L"d3d11.dll"), stdEdhmV2);
                writeAll(d3dxPath, sampleD3dx);
                SetFileAttributesW(d3dxPath.c_str(), FILE_ATTRIBUTE_READONLY);
                Survey sRo = surveyEdhm();
                sRo.d3d11.kind = DllKind::Foreign;
                sRo.d3d11.product = L"3Dmigoto";
                check(sRo.d3dxIniReadOnly, "surveyTarget flags read-only d3dx.ini");
                Options roOpt;
                roOpt.edhm2dMigoto = true;
                roOpt.backupStamp = L"t12ro1";
                const Plan roPlan = planInstall(sRo, roOpt, p2);
                check(!roPlan.blocked && !roPlan.problems.empty(),
                      "planInstall stands 2DMigoto down instead of blocking core ED-UP when read-only d3dx.ini is incompatible");
                check(applyPlan(roPlan, providerFor(p2)).ok &&
                          readAll(joinPath(gameDir, L"d3d11_edhm.dll")) == stdEdhmV2 &&
                          !fileExists(joinPath(gameDir, L"EDHM-2DMIGOTO-LICENSE.txt")),
                      "core install succeeds while standing 2DMigoto down beside incompatible read-only d3dx.ini");
                const DWORD attrsAfter = GetFileAttributesW(d3dxPath.c_str());
                check(attrsAfter != INVALID_FILE_ATTRIBUTES && (attrsAfter & FILE_ATTRIBUTE_READONLY) != 0 &&
                          readAll(d3dxPath) == sampleD3dx,
                      "read-only d3dx.ini stayed read-only and byte-identical after stood-down opt-in install");
                Options roTog;
                roTog.edhm2dMigoto = true;
                roTog.backupStamp = L"t12ro1t";
                check(planEdhmToggle(surveyEdhm(), roTog, p2).blocked &&
                          readAll(joinPath(gameDir, L"d3d11_edhm.dll")) == stdEdhmV2,
                      "planEdhmToggle still blocks placing 2DMigoto when read-only d3dx.ini is incompatible");
                Options logOpt;
                logOpt.nowUtc = "2026-11-22T12:20:00Z";
                check(planEdhmLogging(surveyEdhm(), logOpt, "show_reload_message", true).blocked,
                      "planEdhmLogging blocks on read-only d3dx.ini");
                // Directly verify applyPlan refuses a WriteText step marked refuseReadOnly on a read-only file.
                {
                    Plan directRo;
                    Step stRo;
                    stRo.action = Action::WriteText;
                    stRo.to = d3dxPath;
                    stRo.text = "should not overwrite";
                    stRo.refuseReadOnly = true;
                    directRo.steps.push_back(stRo);
                    const ApplyResult directRes = applyPlan(directRo, PayloadProvider{});
                    const DWORD attrsDirect = GetFileAttributesW(d3dxPath.c_str());
                    check(!directRes.ok &&
                              attrsDirect != INVALID_FILE_ATTRIBUTES &&
                              (attrsDirect & FILE_ATTRIBUTE_READONLY) != 0 &&
                              readAll(d3dxPath) == sampleD3dx,
                          "applyPlan refuses to unlock or overwrite a read-only file when refuseReadOnly is set");
                }
                // Unlock -> enable 2DMigoto -> re-lock read-only -> opt out: DLL restores, d3dx.ini stays untouched
                // AND edhmD3dxBackup is KEPT until unlocked and restored!
                SetFileAttributesW(d3dxPath.c_str(), FILE_ATTRIBUTE_NORMAL);
                check(applyPlan(planEdhmToggle(surveyEdhm(), roTog, p2), providerFor(p2)).ok &&
                          readState(gameDir).edhmD3dxBackup.compatSaved(),
                      "planEdhmToggle succeeds once d3dx.ini is writable and records backup");
                // Also verify that if 2DMigoto is ALREADY installed and d3dx.ini later becomes incompatible + read-only,
                // core planInstall stands 2DMigoto down (restores standard DLL, removes notices) without blocking core ED-UP!
                writeAll(d3dxPath, sampleD3dx);
                SetFileAttributesW(d3dxPath.c_str(), FILE_ATTRIBUTE_READONLY);
                {
                    Options sdOpt;
                    sdOpt.edhm2dMigoto = true;
                    sdOpt.repair = true;
                    sdOpt.backupStamp = L"t12rosd";
                    const Plan sdPlan = planInstall(surveyEdhm(), sdOpt, p2);
                    check(!sdPlan.blocked && !sdPlan.problems.empty() &&
                              applyPlan(sdPlan, providerFor(p2)).ok &&
                              readAll(joinPath(gameDir, L"d3d11_edhm.dll")) == stdEdhmV2 &&
                              !fileExists(joinPath(gameDir, L"EDHM-2DMIGOTO-LICENSE.txt")) &&
                              readAll(d3dxPath) == sampleD3dx,
                          "planInstall with incompatible read-only d3dx.ini stands down existing 2DMigoto and restores standard DLL");
                }
                // A player's own EDHM update found while standing down for d3dx.ini stays theirs: once
                // d3dx.ini is fixed, the next install must not back it up and overwrite it with 2DMigoto.
                {
                    const std::string stdEdhmV5 = syntheticPe({"D3D11CreateDevice"}) + "STD-EDHM-V5-UPDATE-DURING-STAND-DOWN";
                    SetFileAttributesW(d3dxPath.c_str(), FILE_ATTRIBUTE_NORMAL);
                    check(applyPlan(planEdhmToggle(surveyEdhm(), roTog, p2), providerFor(p2)).ok,
                          "re-enable 2DMigoto before the stand-down external update test");
                    writeAll(joinPath(gameDir, L"d3d11_edhm.dll"), stdEdhmV5);
                    writeAll(d3dxPath, sampleD3dx);
                    SetFileAttributesW(d3dxPath.c_str(), FILE_ATTRIBUTE_READONLY);
                    Options extOpt;
                    extOpt.edhm2dMigoto = true;
                    extOpt.backupStamp = L"t12rox1";
                    const Plan extPlan = planInstall(surveyEdhm(), extOpt, p2);
                    check(!extPlan.blocked && applyPlan(extPlan, providerFor(p2)).ok &&
                              readAll(joinPath(gameDir, L"d3d11_edhm.dll")) == stdEdhmV5 &&
                              !readState(gameDir).edhmExternalSha.empty(),
                          "stand-down over a player's EDHM update keeps their DLL and records it as external");
                    SetFileAttributesW(d3dxPath.c_str(), FILE_ATTRIBUTE_NORMAL);
                    extOpt.backupStamp = L"t12rox2";
                    check(applyPlan(planInstall(surveyEdhm(), extOpt, p2), providerFor(p2)).ok &&
                              readAll(joinPath(gameDir, L"d3d11_edhm.dll")) == stdEdhmV5,
                          "install after d3dx.ini is fixed keeps the player's EDHM update from the stand-down");
                    writeAll(joinPath(gameDir, L"d3d11_edhm.dll"), stdEdhmV2);
                }
                // Re-enable cleanly so we can test pending restore, missing-d3dx clear, and read-only uninstall wording.
                SetFileAttributesW(d3dxPath.c_str(), FILE_ATTRIBUTE_NORMAL);
                check(applyPlan(planEdhmToggle(surveyEdhm(), roTog, p2), providerFor(p2)).ok &&
                          readState(gameDir).edhmD3dxBackup.compatSaved(),
                      "re-enable 2DMigoto after stand-down succeeds");
                const std::string patchedBytes = readAll(d3dxPath);
                SetFileAttributesW(d3dxPath.c_str(), FILE_ATTRIBUTE_READONLY);
                {
                    Options roRestOpt;
                    roRestOpt.nowUtc = "2026-11-22T12:22:00Z";
                    const Plan roRest = planEdhmRestore(surveyEdhm(), roRestOpt);
                    check(!roRest.blocked && !roRest.problems.empty() &&
                              applyPlan(roRest, PayloadProvider{}).ok,
                          "planEdhmRestore restores standard DLL while skipping read-only d3dx.ini");
                    check(readAll(joinPath(gameDir, L"d3d11_edhm.dll")) == stdEdhmV2 &&
                              readAll(d3dxPath) == patchedBytes &&
                              (GetFileAttributesW(d3dxPath.c_str()) & FILE_ATTRIBUTE_READONLY) != 0 &&
                              readState(gameDir).edhmD3dxBackup.compatSaved(),
                          "refused d3dx.ini restore keeps edhmD3dxBackup record in state.ini");
                    // Calling planEdhmRestore again while only d3dx.ini restore remains and file is still read-only blocks.
                    check(planEdhmRestore(surveyEdhm(), roRestOpt).blocked,
                          "planEdhmRestore blocks when only read-only d3dx.ini restore remains");
                    // Unlocking d3dx.ini lets planEdhmRestore finish restoring originals and clear the backup record.
                    SetFileAttributesW(d3dxPath.c_str(), FILE_ATTRIBUTE_NORMAL);
                    check(applyPlan(planEdhmRestore(surveyEdhm(), roRestOpt), PayloadProvider{}).ok &&
                              readD3dxKey(readAll(d3dxPath), "System", "load_library_redirect").value == "2" &&
                              readD3dxKey(readAll(d3dxPath), "System", "allow_platform_update").value == "0" &&
                              readD3dxKey(readAll(d3dxPath), "Device", "upscaling").value == "1" &&
                              !readState(gameDir).edhmD3dxBackup.anySaved(),
                          "unlocking d3dx.ini lets pending planEdhmRestore restore originals and clear backup");
                }
                // Smaller #1: deleting d3dx.ini clears the backed-up record cleanly in planEdhmRestore and planInstall
                // instead of leaving the launcher stuck in "d3dx.ini restore pending".
                {
                    check(applyPlan(planEdhmToggle(surveyEdhm(), roTog, p2), providerFor(p2)).ok &&
                              readState(gameDir).edhmD3dxBackup.compatSaved(),
                          "re-enable 2DMigoto before missing-d3dx.ini backup-clear test");
                    DeleteFileW(d3dxPath.c_str());
                    Options missOpt;
                    missOpt.nowUtc = "2026-11-22T12:24:00Z";
                    const Plan missRest = planEdhmRestore(surveyEdhm(), missOpt);
                    check(!missRest.blocked && applyPlan(missRest, PayloadProvider{}).ok &&
                              !readState(gameDir).edhmD3dxBackup.anySaved(),
                          "planEdhmRestore clears edhmD3dxBackup cleanly when d3dx.ini is gone");
                    // Same for planInstall opt-out when d3dx.ini was removed.
                    writeAll(d3dxPath, sampleD3dx);
                    check(applyPlan(planEdhmToggle(surveyEdhm(), roTog, p2), providerFor(p2)).ok &&
                              readState(gameDir).edhmD3dxBackup.compatSaved(),
                          "re-enable 2DMigoto before planInstall missing-d3dx.ini opt-out test");
                    DeleteFileW(d3dxPath.c_str());
                    Options missOff;
                    missOff.edhm2dMigoto = false;
                    missOff.backupStamp = L"t12miss";
                    const Plan missOffPlan = planInstall(surveyEdhm(), missOff, p2);
                    check(!missOffPlan.blocked && applyPlan(missOffPlan, providerFor(p2)).ok &&
                              !readState(gameDir).edhmD3dxBackup.anySaved(),
                          "planInstall opt-out clears edhmD3dxBackup cleanly when d3dx.ini is gone");
                }
                // Smaller #4: planUninstall skipping a read-only d3dx.ini keeps bytes identical AND names the
                // original backed-up keys/values in plan.problems before dropping state.ini.
                {
                    writeAll(d3dxPath, sampleD3dx);
                    check(applyPlan(planEdhmToggle(surveyEdhm(), roTog, p2), providerFor(p2)).ok &&
                              readState(gameDir).edhmD3dxBackup.compatSaved(),
                          "re-enable 2DMigoto before read-only uninstall original-values test");
                    const std::string roPatchedBytes = readAll(d3dxPath);
                    SetFileAttributesW(d3dxPath.c_str(), FILE_ATTRIBUTE_READONLY);
                    Options unRoWarn;
                    unRoWarn.backupStamp = L"t12ro2w";
                    const Plan unRoWarnPlan = planUninstall(surveyEdhm(), unRoWarn, p2);
                    bool namesOriginals = false;
                    for (const std::string& prob : unRoWarnPlan.problems) {
                        if (prob.find("[System] allow_platform_update = 0") != std::string::npos &&
                            prob.find("[Device] upscaling = 1") != std::string::npos) {
                            namesOriginals = true;
                        }
                    }
                    check(!unRoWarnPlan.blocked && namesOriginals &&
                              applyPlan(unRoWarnPlan, providerFor(p2)).ok &&
                              readAll(d3dxPath) == roPatchedBytes &&
                              (GetFileAttributesW(d3dxPath.c_str()) & FILE_ATTRIBUTE_READONLY) != 0,
                          "planUninstall skips read-only d3dx.ini untouched and names backed-up original values in problems");
                    SetFileAttributesW(d3dxPath.c_str(), FILE_ATTRIBUTE_NORMAL);
                }
                // Main #2: read-only stock d3dx.ini with load_library_redirect=2, allow_platform_update=true (trailing ws),
                // and upscaling=0 allows installing 2DMigoto via planInstall & planEdhmToggle without writing or backup!
                {
                    const std::string stockRoIni =
                        "[System]\r\n"
                        "load_library_redirect = 2\r\n"
                        "allow_platform_update = true   \r\n"
                        "[Device]\r\n"
                        "upscaling = 0\r\n";
                    writeAll(joinPath(gameDir, L"d3d11.dll"), stdEdhmV2);
                    writeAll(d3dxPath, stockRoIni);
                    SetFileAttributesW(d3dxPath.c_str(), FILE_ATTRIBUTE_READONLY);
                    Survey sStockRo = surveyEdhm();
                    sStockRo.d3d11.kind = DllKind::Foreign;
                    sStockRo.d3d11.product = L"3Dmigoto";
                    Options sroOpt;
                    sroOpt.edhm2dMigoto = true;
                    sroOpt.backupStamp = L"t12ro3";
                    check(applyPlan(planInstall(sStockRo, sroOpt, p2), providerFor(p2)).ok &&
                              readAll(joinPath(gameDir, L"d3d11_edhm.dll")) == migotoV2 &&
                              readAll(d3dxPath) == stockRoIni &&
                              !readState(gameDir).edhmD3dxBackup.anySaved() &&
                              (GetFileAttributesW(d3dxPath.c_str()) & FILE_ATTRIBUTE_READONLY) != 0,
                          "read-only stock d3dx.ini (2/true/0) allows 2DMigoto without editing or recording backup");
                    Options unRo;
                    unRo.backupStamp = L"t12ro4";
                    check(applyPlan(planUninstall(surveyEdhm(), unRo, p2), providerFor(p2)).ok &&
                              readAll(d3dxPath) == stockRoIni &&
                              (GetFileAttributesW(d3dxPath.c_str()) & FILE_ATTRIBUTE_READONLY) != 0,
                          "planUninstall leaves read-only d3dx.ini byte-identical and still read-only");
                    SetFileAttributesW(d3dxPath.c_str(), FILE_ATTRIBUTE_NORMAL);
                }
            }
            // Sean #7: planEdhmLogging requires active 2DMigoto, blocks while Elite runs, and restores on uncheck/opt-out/uninstall.
            {
                const std::wstring d3dxPath = joinPath(gameDir, L"d3dx.ini");
                writeAll(joinPath(gameDir, L"d3d11.dll"), stdEdhmV2);
                writeAll(d3dxPath, sampleD3dx);
                Options logOpt;
                logOpt.nowUtc = "2026-11-22T12:30:00Z";
                check(planEdhmLogging(surveyEdhm(), logOpt, "show_reload_message", true).blocked,
                      "planEdhmLogging blocks when 2DMigoto is not active");
                // Install with 2DMigoto enabled.
                Survey sLog = surveyEdhm();
                sLog.d3d11.kind = DllKind::Foreign;
                sLog.d3d11.product = L"3Dmigoto";
                Options lIns;
                lIns.edhm2dMigoto = true;
                lIns.backupStamp = L"t12log1";
                check(applyPlan(planInstall(sLog, lIns, p2), providerFor(p2)).ok,
                      "install 2DMigoto before logging toggle test");
                {
                    Survey sRun = surveyEdhm();
                    sRun.gameRunningHere = true;
                    check(planEdhmLogging(sRun, logOpt, "show_reload_message", true).blocked,
                          "planEdhmLogging blocks while Elite is running");
                }
                check(applyPlan(planEdhmLogging(surveyEdhm(), logOpt, "show_reload_message", true), PayloadProvider{}).ok &&
                          applyPlan(planEdhmLogging(surveyEdhm(), logOpt, "show_warnings", true), PayloadProvider{}).ok,
                      "planEdhmLogging sets both [Logging] hide toggles when 2DMigoto is active");
                {
                    const std::string ini = readAll(d3dxPath);
                    const InstallState st = readState(gameDir);
                    check(readEdhmHideReloadMessages(ini) && readEdhmHideWarnings(ini) &&
                              st.edhmD3dxBackup.loggingReloadSaved && !st.edhmD3dxBackup.showReloadMessage.present &&
                              st.edhmD3dxBackup.loggingWarningsSaved && st.edhmD3dxBackup.showWarnings.present &&
                              st.edhmD3dxBackup.showWarnings.value == "1",
                          "planEdhmLogging records original absent/present [Logging] values in state.ini");
                }
                // Unchecking show_reload_message restores its original absence (rather than leaving = 1).
                check(applyPlan(planEdhmLogging(surveyEdhm(), logOpt, "show_reload_message", false), PayloadProvider{}).ok,
                      "planEdhmLogging uncheck succeeds");
                {
                    const std::string ini = readAll(d3dxPath);
                    const InstallState st = readState(gameDir);
                    check(!readD3dxKey(ini, "Logging", "show_reload_message").present &&
                              !st.edhmD3dxBackup.loggingReloadSaved &&
                              st.edhmD3dxBackup.loggingWarningsSaved,
                          "unchecking show_reload_message restored original absence and cleared only its backup");
                }
                // Re-enable show_reload_message, then opt-out: BOTH logging keys restore to originals!
                check(applyPlan(planEdhmLogging(surveyEdhm(), logOpt, "show_reload_message", true), PayloadProvider{}).ok,
                      "re-enable show_reload_message before opt-out");
                lIns.edhm2dMigoto = false;
                lIns.backupStamp = L"t12log2";
                check(applyPlan(planInstall(surveyEdhm(), lIns, p2), providerFor(p2)).ok,
                      "opt-out with saved [Logging] backups succeeds");
                {
                    const std::string ini = readAll(d3dxPath);
                    const InstallState st = readState(gameDir);
                    check(!readD3dxKey(ini, "Logging", "show_reload_message").present &&
                              readD3dxKey(ini, "Logging", "show_warnings").value == "1" &&
                              !st.edhmD3dxBackup.anySaved(),
                          "opt-out restored both [Logging] keys to originals and cleared backup state");
                }
                // Re-enable 2DMigoto + logging toggle, then uninstall: also restores logging keys!
                lIns.edhm2dMigoto = true;
                lIns.backupStamp = L"t12log3";
                check(applyPlan(planInstall(surveyEdhm(), lIns, p2), providerFor(p2)).ok &&
                          applyPlan(planEdhmLogging(surveyEdhm(), logOpt, "show_warnings", true), PayloadProvider{}).ok,
                      "re-enable 2DMigoto and show_warnings hide before uninstall");
                Options unLog;
                unLog.backupStamp = L"t12log4";
                check(applyPlan(planUninstall(surveyEdhm(), unLog, p2), providerFor(p2)).ok &&
                          readD3dxKey(readAll(d3dxPath), "Logging", "show_warnings").value == "1",
                      "planUninstall restored backed-up [Logging] key to original value");
            }
            // Issue #258 follow-ups:
            // 1) Legacy [edhm_d3dx_backup] saved = 1 migration (with load_library_redirect).
            {
                const std::string legacyStateText =
                    "[edvr]\r\nversion = v0.25.0\r\n"
                    "[edhm_d3dx_backup]\r\n"
                    "saved = 1\r\n"
                    "load_library_redirect_present = 1\r\n"
                    "load_library_redirect = 2\r\n"
                    "allow_platform_update_present = 1\r\n"
                    "allow_platform_update = 0\r\n"
                    "upscaling_present = 1\r\n"
                    "upscaling = 1\r\n";
                const InstallState parsed = parseState(legacyStateText);
                check(parsed.edhmD3dxBackup.compatSaved() &&
                          parsed.edhmD3dxBackup.allowPlatformUpdateSaved &&
                          parsed.edhmD3dxBackup.allowPlatformUpdate.present &&
                          parsed.edhmD3dxBackup.allowPlatformUpdate.value == "0" &&
                          parsed.edhmD3dxBackup.upscalingSaved &&
                          parsed.edhmD3dxBackup.upscaling.present &&
                          parsed.edhmD3dxBackup.upscaling.value == "1",
                      "issue258-1: parseState migrates legacy [edhm_d3dx_backup] saved = 1 records");
                const std::string patchedLegacy =
                    "[System]\r\nload_library_redirect = 0\r\nallow_platform_update = 1\r\n"
                    "[Device]\r\nupscaling = 0\r\n";
                const std::string restoredLegacy = restoreEdhmD3dxCompat(patchedLegacy, parsed.edhmD3dxBackup);
                check(readD3dxKey(restoredLegacy, "System", "load_library_redirect").value == "2" &&
                          readD3dxKey(restoredLegacy, "System", "allow_platform_update").value == "0" &&
                          readD3dxKey(restoredLegacy, "Device", "upscaling").value == "1",
                      "issue258-1: restoreEdhmD3dxCompat restores migrated legacy load_library_redirect, allow_platform_update, and upscaling");
                // Re-serializing and re-parsing preserves the migrated backup across intermediate installs.
                const InstallState roundTripped = parseState(serializeState(parsed));
                const std::string restoredRt = restoreEdhmD3dxCompat(patchedLegacy, roundTripped.edhmD3dxBackup);
                check(readD3dxKey(restoredRt, "System", "load_library_redirect").value == "2" &&
                          readD3dxKey(restoredRt, "System", "allow_platform_update").value == "0" &&
                          readD3dxKey(restoredRt, "Device", "upscaling").value == "1",
                      "issue258-1: migrated legacy backup survives serializeState/parseState round-trip");
                // Legacy backup where load_library_redirect was originally absent removes it only while still "0".
                const InstallState parsedAbsent = parseState(
                    "[edvr]\r\nversion = v0.25.0\r\n"
                    "[edhm_d3dx_backup]\r\nsaved = 1\r\n"
                    "load_library_redirect_present = 0\r\n"
                    "allow_platform_update_present = 1\r\nallow_platform_update = 0\r\n"
                    "upscaling_present = 1\r\nupscaling = 1\r\n");
                const std::string restoredAbsent = restoreEdhmD3dxCompat(patchedLegacy, parsedAbsent.edhmD3dxBackup);
                check(!readD3dxKey(restoredAbsent, "System", "load_library_redirect").present,
                      "issue258-1: legacy load_library_redirect_present = 0 removes load_library_redirect = 0 on restore");
                const std::string userChangedLlr = setD3dxKey(patchedLegacy, "System", "load_library_redirect", "1");
                const std::string restoredKeepUser = restoreEdhmD3dxCompat(userChangedLlr, parsed.edhmD3dxBackup);
                check(readD3dxKey(restoredKeepUser, "System", "load_library_redirect").value == "1",
                      "issue258-1: legacy restore preserves later user edit to load_library_redirect");
            }
            // 2) Effective check matches 2DMigoto IniHandler.cpp (empty values, 2, 0x0, mid-line ';').
            {
                const std::string emptyVals =
                    "[System]\r\nallow_platform_update =\r\n[Device]\r\nupscaling =\r\n";
                check(edhmD3dxCompatSatisfied(emptyVals) && applyEdhmD3dxCompat(emptyVals) == emptyVals,
                      "issue258-2: empty allow_platform_update and upscaling fall back to 2DMigoto defaults (satisfied)");
                const std::string emptyThenFalse =
                    "[System]\r\nallow_platform_update =\r\nallow_platform_update = 0\r\n";
                check(!edhmD3dxCompatSatisfied(emptyThenFalse),
                      "issue258-2: empty allow_platform_update line is skipped by 2DMigoto so later 0 takes effect");
                const std::string boolTwoHexZero =
                    "[System]\r\nallow_platform_update = 2\r\n[Device]\r\nupscaling = 0x0\r\n";
                check(edhmD3dxCompatSatisfied(boolTwoHexZero) && applyEdhmD3dxCompat(boolTwoHexZero) == boolTwoHexZero,
                      "issue258-2: allow_platform_update = 2 and upscaling = 0x0 are accepted by 2DMigoto");
                const std::string midlineSemicolon =
                    "[System]\r\nallow_platform_update = 0 ; comment\r\n[Device]\r\nupscaling = 1 ; comment\r\n";
                check(edhmD3dxCompatSatisfied(midlineSemicolon) &&
                          applyEdhmD3dxCompat(midlineSemicolon) == midlineSemicolon,
                      "issue258-2: mid-line semicolon fails 2DMigoto parse and falls back to defaults (true / 0)");
                const std::string hexFalseAndHexOne =
                    "[System]\r\nallow_platform_update = 0x0\r\n[Device]\r\nupscaling = 0x1\r\n";
                check(!edhmD3dxCompatSatisfied(hexFalseAndHexOne),
                      "issue258-2: allow_platform_update = 0x0 and upscaling = 0x1 are rejected as incompatible");
                check(edhmD3dxCompatSatisfied("[System]\r\nallow_platform_update = 1e-1\r\n") &&
                          edhmD3dxCompatSatisfied("[Device]\r\nupscaling = -1e-1\r\n") &&
                          !edhmD3dxCompatSatisfied("[Device]\r\nupscaling = 1e1\r\n"),
                      "issue258-2: scientific literals use float truthiness or integer truncation according to the key");
                const std::string expression = "[System]\r\nallow_platform_update = 1 << 0\r\n";
                check(!edhmD3dxCompatSatisfied(expression),
                      "issue258-2: an unresolved compatibility expression cannot validate d3dx.ini");
                const std::string incompatibleExpression = "[Device]\r\nupscaling = 2 ** 0\r\n";
                check(applyEdhmD3dxCompat(incompatibleExpression) == incompatibleExpression,
                      "issue258-2: an unresolved compatibility expression cannot be rewritten");
                // Section header with trailing text & mid-line ';' on restored compat key stay consistent across read/apply/restore.
                {
                    const std::string trailingHdr =
                        "[System] # global settings\r\nallow_platform_update = 0\r\n";
                    const EdhmD3dxBackup thSnap = snapshotEdhmD3dxCompat(trailingHdr);
                    const std::string thPatched = applyEdhmD3dxCompat(trailingHdr);
                    check(!edhmD3dxCompatSatisfied(trailingHdr) && edhmD3dxCompatSatisfied(thPatched) &&
                              thPatched.find("[System] # global settings") != std::string::npos &&
                              thPatched.find("\r\n[System]\r\n") == std::string::npos,
                          "issue258-2: applyEdhmD3dxCompat edits [System] with trailing text in place instead of appending a duplicate section");
                    const std::string userAnnotated =
                        "[System] # global settings\r\nallow_platform_update = 1 ; user note\r\n";
                    check(restoreEdhmD3dxCompat(userAnnotated, thSnap) == userAnnotated,
                          "issue258-2: restoreEdhmD3dxCompat does not clobber a compat key after the user adds a mid-line semicolon");
                    check(restoreEdhmD3dxCompat(thPatched, thSnap) == trailingHdr,
                          "issue258-2: restoreEdhmD3dxCompat cleanly restores [System] with trailing text");
                }
                // Read-only d3dx.ini with these 2DMigoto-accepted values must NOT cause stand-down.
                const std::wstring d3dxPath = joinPath(gameDir, L"d3dx.ini");
                const std::string roAccepted =
                    "[System]\r\nallow_platform_update = 2\r\n[Device]\r\nupscaling = 0x0\r\n";
                writeAll(joinPath(gameDir, L"d3d11.dll"), stdEdhmV2);
                writeAll(d3dxPath, roAccepted);
                SetFileAttributesW(d3dxPath.c_str(), FILE_ATTRIBUTE_READONLY);
                Survey sAcc = surveyEdhm();
                sAcc.d3d11.kind = DllKind::Foreign;
                sAcc.d3d11.product = L"3Dmigoto";
                Options accOpt;
                accOpt.edhm2dMigoto = true;
                accOpt.backupStamp = L"t258ro";
                const Plan accPlan = planInstall(sAcc, accOpt, p2);
                check(!accPlan.blocked && accPlan.problems.empty() &&
                          applyPlan(accPlan, providerFor(p2)).ok &&
                          readAll(joinPath(gameDir, L"d3d11_edhm.dll")) == migotoV2 &&
                          readAll(d3dxPath) == roAccepted,
                      "issue258-2: read-only d3dx.ini with allow_platform_update=2 and upscaling=0x0 installs 2DMigoto without stand-down");
                SetFileAttributesW(d3dxPath.c_str(), FILE_ATTRIBUTE_NORMAL);
                Options unAcc;
                unAcc.backupStamp = L"t258rou";
                applyPlan(planUninstall(surveyEdhm(), unAcc, p2), providerFor(p2));
            }
            // 3) Included files ([Include] include / include_recursive / exclude_recursive) and d3dx_user.ini.
            {
                const std::wstring d3dxPath = joinPath(gameDir, L"d3dx.ini");
                const std::wstring userIniPath = joinPath(gameDir, L"d3dx_user.ini");
                const std::wstring incDir = joinPath(gameDir, L"EDHM-ini");
                const std::wstring incSub = joinPath(incDir, L"sub");
                makeTree(incSub);
                writeAll(joinPath(gameDir, L"d3d11.dll"), stdEdhmV2);
                writeAll(d3dxPath,
                         "[Include]\r\n"
                         "include_recursive = EDHM-ini\r\n"
                         "exclude_recursive = disabled*\r\n"
                         "[System]\r\nallow_platform_update = 1\r\n"
                         "[Device]\r\nupscaling = 0\r\n");
                writeAll(userIniPath, "[System]\r\nallow_platform_update = 0\r\n");
                Survey sUser = surveyEdhm();
                sUser.d3d11.kind = DllKind::Foreign;
                sUser.d3d11.product = L"3Dmigoto";
                Options incOpt;
                incOpt.edhm2dMigoto = true;
                incOpt.backupStamp = L"t258inc1";
                const Plan pUser = planInstall(sUser, incOpt, p2);
                bool mentionsUserIni = false;
                for (const std::string& prob : pUser.problems) {
                    if (prob.find("d3dx_user.ini") != std::string::npos) mentionsUserIni = true;
                }
                check(!pUser.blocked && mentionsUserIni &&
                          applyPlan(pUser, providerFor(p2)).ok &&
                          readAll(joinPath(gameDir, L"d3d11_edhm.dll")) == stdEdhmV2,
                      "issue258-3: d3dx_user.ini overriding allow_platform_update = 0 stands down 2DMigoto in planInstall");
                check(planEdhmToggle(surveyEdhm(), incOpt, p2).blocked,
                      "issue258-3: d3dx_user.ini overriding allow_platform_update = 0 blocks planEdhmToggle");
                // Removing d3dx_user.ini and placing an incompatible recursive include triggers stand-down/block too.
                DeleteFileW(userIniPath.c_str());
                writeAll(joinPath(incDir, L"disabled_bad.ini"), "[System]\r\nallow_platform_update = 0\r\n");
                check(!planEdhmToggle(surveyEdhm(), incOpt, p2).blocked,
                      "issue258-3: exclude_recursive = disabled* skips disabled_bad.ini");
                writeAll(joinPath(incSub, L"override.ini"), "[Device]\r\nupscaling = 1\r\n");
                const Plan pRec = planEdhmToggle(surveyEdhm(), incOpt, p2);
                bool mentionsSub = false;
                for (const std::string& prob : pRec.problems) {
                    if (prob.find("override.ini") != std::string::npos) mentionsSub = true;
                }
                check(pRec.blocked && mentionsSub,
                      "issue258-3: recursive include overriding upscaling = 1 blocks planEdhmToggle and names file");
                // d3dx_user.ini overriding upscaling back to 0 wins (loaded last) and satisfies compat!
                writeAll(userIniPath, "[Device]\r\nupscaling = 0\r\n");
                check(!planEdhmToggle(surveyEdhm(), incOpt, p2).blocked,
                      "issue258-3: d3dx_user.ini loaded last overrides incompatible include back to compatible");
                // Preamble `condition = 0` skips an incompatible included file; direct `include = ...` is followed.
                DeleteFileW(userIniPath.c_str());
                DeleteFileW(joinPath(incSub, L"override.ini").c_str());
                writeAll(joinPath(incDir, L"cond_off.ini"),
                         "condition = 0\r\n[System]\r\nallow_platform_update = 0\r\n");
                check(!planEdhmToggle(surveyEdhm(), incOpt, p2).blocked,
                      "issue258-3: preamble condition = 0 skips incompatible included file");
                writeAll(d3dxPath,
                         "[Include]\r\n"
                         "include = EDHM-ini\\direct.ini\r\n"
                         "[System]\r\nallow_platform_update = 1\r\n");
                writeAll(joinPath(incDir, L"direct.ini"), "[System]\r\nallow_platform_update = false\r\n");
                check(planEdhmToggle(surveyEdhm(), incOpt, p2).blocked,
                      "issue258-3: direct [Include] include = ... override blocks planEdhmToggle");
                // Path traversal, trailing space/dot segments, and DOS device names are refused.
                const std::wstring outsideIni = joinPath(edhmRoot, L"outside_bad.ini");
                writeAll(outsideIni, "[System]\r\nallow_platform_update = 0\r\n");
                writeAll(d3dxPath,
                         "[Include]\r\n"
                         "include = ..\\outside_bad.ini\r\n"
                         "include = CON\r\n"
                         "include = EDHM-ini\\CON.ini\r\n"
                         "include_recursive = .. /\r\n"
                         "user_config = ..\\outside_bad.ini\r\n"
                         "[System]\r\nallow_platform_update = 1\r\n");
                const Plan unsafeInclude = planEdhmToggle(surveyEdhm(), incOpt, p2);
                check(unsafeInclude.blocked && problemMentions(unsafeInclude, "..\\outside_bad.ini") &&
                          problemMentions(unsafeInclude, "unsafe"),
                      "issue258-3: compatibility checks report the first unsafe include path without following it");
                DeleteFileW(outsideIni.c_str());
                const std::string partialRoot = "[Include]\r\ninclude = EDHM-ini\\partial.ini\r\n"
                                                "[System]\r\nallow_platform_update = 0\r\n";
                const std::wstring partialPath = joinPath(incDir, L"partial.ini");
                writeAll(d3dxPath, partialRoot);
                writeAll(partialPath, std::string("\xff\xfeh\0", 4));
                Options partialOptions = incOpt;
                partialOptions.repair = true;
                const Plan partial = planInstall(surveyEdhm(), partialOptions, p2);
                check(!partial.blocked && problemMentions(partial, "EDHM-ini\\partial.ini") &&
                          problemMentions(partial, "UTF-16") &&
                          !hasStep(partial, Action::WriteText, nullptr, L"d3dx.ini") &&
                          hasStep(partial, Action::WritePayload, nullptr, L"d3d11.dll") &&
                          !partial.nextState.file("edhm_2dmigoto"),
                      "issue258-3: a UTF-16 include stands down 2DMigoto and its INI edits while allowing core ED-UP");
                writeAll(partialPath, "condition = 0 + 0\r\n[Device]\r\nupscaling = 1\r\n");
                const Plan condition = planEdhmToggle(surveyEdhm(), incOpt, p2);
                check(condition.blocked && problemMentions(condition, "partial.ini") && problemMentions(condition, "condition"),
                      "issue258-3: a preamble expression prevents the toggle and identifies the include");
                const HANDLE held = CreateFileW(partialPath.c_str(), GENERIC_READ, 0, nullptr, OPEN_EXISTING,
                                                FILE_ATTRIBUTE_NORMAL, nullptr);
                check(held != INVALID_HANDLE_VALUE, "issue258-3: the rig locked an included config file");
                if (held != INVALID_HANDLE_VALUE) {
                    const Plan locked = planEdhmToggle(surveyEdhm(), incOpt, p2);
                    check(locked.blocked && problemMentions(locked, "partial.ini") && problemMentions(locked, "read"),
                          "issue258-3: a locked include prevents the toggle and identifies the unreadable file");
                    CloseHandle(held);
                }
                writeAll(partialPath, std::string(4 * 1024 * 1024 + 1, ';'));
                const Plan oversized = planEdhmToggle(surveyEdhm(), incOpt, p2);
                check(oversized.blocked && problemMentions(oversized, "partial.ini") && problemMentions(oversized, "limit"),
                      "issue258-3: an oversized include prevents the toggle and identifies the limit");
                DeleteFileW(partialPath.c_str());
                check(!planEdhmToggle(surveyEdhm(), incOpt, p2).blocked,
                      "issue258-3: a missing direct include and default d3dx_user.ini contribute no settings");
                // include_recursive = . scans gameDir itself (without re-parsing d3dx.ini as an override).
                {
                    const std::wstring dotDir = joinPath(edhmRoot, L"dot_inc_test");
                    makeTree(dotDir);
                    const std::string dotRootIni =
                        "[Include]\r\n"
                        "include_recursive = .\r\n"
                        "[System]\r\nallow_platform_update = 1\r\n";
                    writeAll(joinPath(dotDir, L"d3dx.ini"), dotRootIni);
                    writeAll(joinPath(dotDir, L"root_extra.ini"), "[Device]\r\nupscaling = 1\r\n");
                    const EdhmD3dxEffectiveCompat dotCompat = evaluateEdhmD3dxCompat(dotDir, dotRootIni);
                    check(!dotCompat.satisfied && dotCompat.upscalingOverrideFile == "root_extra.ini",
                          "issue258-3: include_recursive = . detects incompatible sibling ini in gameDir");
                    removeTree(dotDir);
                }
                {
                    const std::wstring cappedDir = joinPath(edhmRoot, L"capped_inc_test");
                    const std::wstring childDir = joinPath(cappedDir, L"configs");
                    makeTree(childDir);
                    bool wroteFiles = true;
                    for (int i = 0; i < 2048; ++i) {
                        wroteFiles &= writeAll(joinPath(childDir, std::to_wstring(i) + L".ini"), "");
                    }
                    const std::string cappedRoot = "[Include]\r\ninclude_recursive = configs\r\n"
                                                   "include = absent.ini\r\n";
                    check(wroteFiles && evaluateEdhmD3dxCompat(cappedDir, cappedRoot).satisfied,
                          "issue258-3: the exact file-count limit succeeds when no further include exists");
                    const bool wroteExtra = writeAll(joinPath(childDir, L"overflow.ini"), "");
                    check(wroteExtra && !evaluateEdhmD3dxCompat(cappedDir, cappedRoot).satisfied,
                          "issue258-3: one more include beyond the file-count limit prevents validation");
                    removeTree(cappedDir);
                }
                // Read-only incompatible main d3dx.ini overridden to compatible by d3dx_user.ini installs cleanly!
                writeAll(d3dxPath, "[System]\r\nallow_platform_update = 0\r\n");
                writeAll(userIniPath, "[System]\r\nallow_platform_update = 1\r\n");
                SetFileAttributesW(d3dxPath.c_str(), FILE_ATTRIBUTE_READONLY);
                check(!planEdhmToggle(surveyEdhm(), incOpt, p2).blocked &&
                          applyPlan(planEdhmToggle(surveyEdhm(), incOpt, p2), providerFor(p2)).ok &&
                          readAll(joinPath(gameDir, L"d3d11_edhm.dll")) == migotoV2,
                      "issue258-3: read-only d3dx.ini made compatible by d3dx_user.ini allows 2DMigoto without editing d3dx.ini");
                SetFileAttributesW(d3dxPath.c_str(), FILE_ATTRIBUTE_NORMAL);
                DeleteFileW(userIniPath.c_str());
                removeTree(incDir);
                Options unInc;
                unInc.backupStamp = L"t258incu";
                applyPlan(planUninstall(surveyEdhm(), unInc, p2), providerFor(p2));
            }
            // 4) Stand-down with unverified backup keeps 2DMigoto DLL on disk, so edhm2dMigotoActive()
            //    must return false while d3dx.ini (or an included override) is incompatible.
            {
                const std::wstring d3dxPath = joinPath(gameDir, L"d3dx.ini");
                const std::wstring userIniPath = joinPath(gameDir, L"d3dx_user.ini");
                writeAll(joinPath(gameDir, L"d3d11.dll"), stdEdhmV2);
                writeAll(d3dxPath, "[System]\r\nallow_platform_update = 1\r\n[Device]\r\nupscaling = 0\r\n");
                Survey s4 = surveyEdhm();
                s4.d3d11.kind = DllKind::Foreign;
                s4.d3d11.product = L"3Dmigoto";
                Options opt4;
                opt4.edhm2dMigoto = true;
                opt4.backupStamp = L"t258s4";
                check(applyPlan(planInstall(s4, opt4, p2), providerFor(p2)).ok,
                      "issue258-4: install 2DMigoto cleanly before stand-down backup failure test");
                {
                    const Survey okSurvey = surveyEdhm();
                    check(edhm2dMigotoDllActive(okSurvey) && edhm2dMigotoActive(okSurvey),
                          "issue258-4: edhm2dMigotoActive is true when 2DMigoto DLL and d3dx.ini are compatible");
                }
                writeAll(userIniPath, std::string("\xff\xfe[\0", 4));
                const Plan partialLogging = planEdhmLogging(surveyEdhm(), opt4, "show_reload_message", true);
                check(partialLogging.blocked && problemMentions(partialLogging, "d3dx_user.ini") &&
                          problemMentions(partialLogging, "UTF-16") && partialLogging.steps.empty(),
                      "issue258-4: an unreadable default user config blocks EDHM banner edits");
                DeleteFileW(userIniPath.c_str());
                // Corrupt the recorded standard backup, then make d3dx.ini incompatible + read-only.
                const InstallState stBefore = readState(gameDir);
                const FileRecord* recBefore = stBefore.file("edhm_2dmigoto");
                check(recBefore && !recBefore->backup.empty(),
                      "issue258-4: recorded standard backup exists before corruption");
                if (recBefore && !recBefore->backup.empty()) {
                    writeAll(joinPath(gameDir, recBefore->backup), "CORRUPTED-BACKUP-BYTES");
                }
                writeAll(d3dxPath, "[System]\r\nallow_platform_update = 0\r\n");
                SetFileAttributesW(d3dxPath.c_str(), FILE_ATTRIBUTE_READONLY);
                opt4.backupStamp = L"t258s4b";
                const Plan sdBadBak = planInstall(surveyEdhm(), opt4, p2);
                check(!sdBadBak.blocked && !sdBadBak.problems.empty() &&
                          applyPlan(sdBadBak, providerFor(p2)).ok,
                      "issue258-4: stand-down with corrupt backup succeeds for core ED-UP with problems");
                {
                    const Survey afterSd = surveyEdhm();
                    check(edhm2dMigotoDllActive(afterSd) && !edhm2dMigotoActive(afterSd),
                          "issue258-4: 2DMigoto DLL stayed on disk after failed backup verification, and edhm2dMigotoActive is false while d3dx.ini is incompatible");
                }
                // Also verify an incompatible d3dx_user.ini makes edhm2dMigotoActive false even when d3dx.ini itself is compatible.
                SetFileAttributesW(d3dxPath.c_str(), FILE_ATTRIBUTE_NORMAL);
                writeAll(d3dxPath, "[System]\r\nallow_platform_update = 1\r\n");
                writeAll(userIniPath, "[Device]\r\nupscaling = 1\r\n");
                {
                    const Survey withBadUser = surveyEdhm();
                    check(edhm2dMigotoDllActive(withBadUser) && !edhm2dMigotoActive(withBadUser),
                          "issue258-4: edhm2dMigotoActive is false when d3dx_user.ini overrides compat incompatibly");
                    Options logOpt4;
                    logOpt4.nowUtc = "2026-11-24T00:00:00Z";
                    check(planEdhmLogging(withBadUser, logOpt4, "show_reload_message", true).blocked,
                          "issue258-4: planEdhmLogging blocks when d3dx_user.ini overrides compat incompatibly");
                }
                DeleteFileW(userIniPath.c_str());
                check(edhm2dMigotoActive(surveyEdhm()),
                      "issue258-4: edhm2dMigotoActive returns true once incompatible override is removed");
                Options un4;
                un4.backupStamp = L"t258s4u";
                applyPlan(planUninstall(surveyEdhm(), un4, p2), providerFor(p2));
            }
        }

        removeTree(edhmRoot);
    }

    printf("\n%s\n", g_fails == 0 ? "installer_test: all good" : "installer_test: FAILURES");
    return g_fails == 0 ? 0 : 1;
}
