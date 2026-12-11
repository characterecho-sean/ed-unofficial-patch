// launcher_test -- the launcher's update core, over fixtures nobody can arrange by hand.
//
// What it proves, and how it would fail if the code under test never ran: every
// check below reads a value the code produced (bytes extracted from a zip, a
// verdict on a signed manifest, a file in a cache folder, a header the server
// received), so a stubbed or skipped function turns checks red, and the loops
// over fixture rows assert how many rows they saw.
//
//   json         the strict parser: depth, trailing bytes, duplicate keys, escapes
//   signing      Python-signed manifests accepted by BCrypt, every tampering refused
//   shapes       every shape tools\sign_manifest.py rejects is rejected here too
//   versions     compareVersions
//   zip          inflate over stored, fixed and dynamic blocks; corrupt and bomb input
//   cache        only missing assets fetched, tampering refused before the zip opens
//   state        launcher.ini
//   updater      GitHub scripted: 304, 403, 429, 5xx, bad signature, tag, issued, ...
//   http         WinHttpClient against a loopback server thread in this process
//   payload      usePayloadFiles
//   core         roots, --payload folders, the stored manifest, the developer-install check
//   register     the Start menu shortcut and the HKCU entry, and taking them away
//   selfupdate   downloading the launcher, the two renames and their rollback, on a running exe
//   planfile     the plan and result files, and the elevated copy's work (this rig is the copy)
//   route        the store addresses and EDLaunch's flags, recorded and never opened
//   watcher      the game watcher against fake programs: EDLaunch asked to close, left alone
//   session      the window's behaviour without a window: payload, check, update, self-update, Play
//   machine id   the machine ID Frontier is told, from fixed strings and a registry subkey this rig makes
//   layout dpi   the scale the window is laid out at when the real one would not fit the screen
//   direct       direct launch: Frontier scripted by hand, Steam a fake library the real loader loads,
//                every row of the fallback table, the order of the ticket, the sign-in and the start
//   dry run      --direct-dry-run's masked output
//   frontier login file       the stored Frontier-store login: DPAPI round trip, damage, entropy
//   frontier store: session   the three-call sign-in, a later launch, a denied login, a refused code, every
//                             cancel, every fallback to Frontier's own route, unticking
//   frontier dialogs          the two real windows, hidden and driven by posted keys
//   log bundle and the login  a bundle never holds the stored login or a launcher log
//   frontier store: dry run   the stored login only, never asked, never changed
//   args         the launcher's command line
//
// Nothing here touches the real %LOCALAPPDATA%\EDVR, a game folder or any host but
// 127.0.0.1: the updater sections use a scripted client, and the http section
// speaks only to a listener this process opens on the loopback address.
//
// Usage: launcher_test.exe <repo root> <fixtures dir> <scratch dir> <fakes dir>
//   fixtures are written by tools\launcher_fixtures.py; the fakes are build.bat's
//   (tools\launcher_test\fake_proc.cpp, built as ed_up_fake_game.exe and ed_up_fake_edlaunch.exe).
//   launcher_test.exe --apply-plan <file> --key <hex> is the elevated copy's work, run unelevated.
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <wincrypt.h>
#include <shellapi.h>
#include <shlobj.h>
#include <shobjidl.h>

#include <algorithm>
#include <atomic>
#include <cctype>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <map>
#include <mutex>
#include <set>
#include <string>
#include <thread>
#include <vector>

#include "../../src/installer/app.h"
#include "../../src/installer/detect.h"
#include "../../src/installer/direct_launch.h"
#include "../../src/installer/edhm_d3dx.h"
#include "../../src/installer/game_language.h"
#include "../../src/installer/frontier_api.h"
#include "../../src/installer/frontier_login.h"
#include "../../src/installer/launch_route.h"
#include "../../src/installer/launcher_core.h"
#include "../../src/installer/launcher_l10n.h"
#include "../../src/installer/launcher_login_dialog.h"
#include "../../src/installer/launcher_main.h"
#include "../../src/installer/launcher_plan.h"
#include "../../src/installer/launcher_register.h"
#include "../../src/installer/launcher_session.h"
#include "../../src/installer/launcher_state.h"
#include "../../src/installer/settings.h"
#include "../../src/installer/layout_dpi.h"
#include "../../src/installer/logbundle.h"
#include "../../src/installer/machine_id.h"
#include "../../src/installer/mirror.h"
#include "../../src/installer/selfupdate.h"
#include "../../src/installer/payload.h"
#include "../../src/installer/probe.h"
#include "../../src/installer/steam_ticket.h"
#include "../../src/installer/ui.h"
#include "../../src/installer/update_cache.h"
#include "../../src/installer/update_http.h"
#include "../../src/installer/update_json.h"
#include "../../src/installer/update_keys.h"
#include "../../src/installer/update_manifest.h"
#include "../../src/installer/update_util.h"
#include "../../src/installer/update_zip.h"
#include "../../src/installer/updater.h"
#include "../../src/installer/vr_headset.h"

using namespace edvr::installer;

namespace {

int g_checks = 0;
int g_fails = 0;
std::wstring g_fixtures;
std::wstring g_repo;
std::wstring g_scratch;
std::string g_testKey, g_otherKey;
const char* g_testKeys[2] = {nullptr, nullptr};

void check(bool ok, const std::string& what) {
    ++g_checks;
    if (!ok) {
        ++g_fails;
        std::printf("  FAIL: %s\n", what.c_str());
    }
}

void section(const char* name) { std::printf("[launcher_test] %s\n", name); }

bool contains(const std::string& text, const std::string& part) { return text.find(part) != std::string::npos; }

// ---- files ---------------------------------------------------------------------

std::wstring P(const std::wstring& a, const std::wstring& b) { return joinPath(a, b); }
std::wstring P(const std::wstring& a, const std::string& b) { return joinPath(a, widenUtf8(b)); }

std::string readAll(const std::wstring& path) {
    std::string bytes;
    readFileBytes(path, &bytes, 1ull << 31, nullptr);
    return bytes;
}

bool exists(const std::wstring& path) { return GetFileAttributesW(path.c_str()) != INVALID_FILE_ATTRIBUTES; }

bool writeAll(const std::wstring& path, const std::string& data) {
    createDirectories(path.substr(0, path.find_last_of(L"\\/")));
    HANDLE f = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (f == INVALID_HANDLE_VALUE) return false;
    size_t done = 0;
    while (done < data.size()) {
        DWORD wrote = 0;
        const DWORD want = static_cast<DWORD>(std::min<size_t>(data.size() - done, 1u << 20));
        if (!WriteFile(f, data.data() + done, want, &wrote, nullptr) || wrote == 0) break;
        done += wrote;
    }
    CloseHandle(f);
    return done == data.size();
}

void rmtree(const std::wstring& dir) {
    WIN32_FIND_DATAW find;
    HANDLE h = FindFirstFileW(P(dir, L"*").c_str(), &find);
    if (h != INVALID_HANDLE_VALUE) {
        do {
            const std::wstring name = find.cFileName;
            if (name == L"." || name == L"..") continue;
            const std::wstring full = P(dir, name);
            if (find.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) rmtree(full);
            else {
                SetFileAttributesW(full.c_str(), FILE_ATTRIBUTE_NORMAL);
                DeleteFileW(full.c_str());
            }
        } while (FindNextFileW(h, &find));
        FindClose(h);
    }
    RemoveDirectoryW(dir.c_str());
}

std::vector<std::string> names(const std::wstring& dir) {
    std::vector<std::string> out;
    WIN32_FIND_DATAW find;
    HANDLE h = FindFirstFileW(P(dir, L"*").c_str(), &find);
    if (h == INVALID_HANDLE_VALUE) return out;
    do {
        if (!(find.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) out.push_back(narrowUtf8(find.cFileName));
    } while (FindNextFileW(h, &find));
    FindClose(h);
    std::sort(out.begin(), out.end());
    return out;
}

std::wstring fresh(const std::string& name) {
    const std::wstring dir = P(g_scratch, name);
    rmtree(dir);
    createDirectories(dir);
    return dir;
}

std::vector<std::string> lines(const std::string& text) {
    std::vector<std::string> out;
    size_t start = 0;
    while (start < text.size()) {
        size_t end = text.find('\n', start);
        if (end == std::string::npos) end = text.size();
        std::string line = text.substr(start, end - start);
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (!line.empty()) out.push_back(line);
        start = end + 1;
    }
    return out;
}

std::vector<std::string> split(const std::string& line, char sep) {
    std::vector<std::string> out;
    size_t start = 0;
    for (;;) {
        const size_t end = line.find(sep, start);
        out.push_back(line.substr(start, end == std::string::npos ? std::string::npos : end - start));
        if (end == std::string::npos) break;
        start = end + 1;
    }
    return out;
}

std::string sha(const std::string& bytes) { return sha256Bytes(bytes.data(), bytes.size()); }

const unsigned char* U(const std::string& s) { return reinterpret_cast<const unsigned char*>(s.data()); }

unsigned long u32At(const std::string& s, size_t pos) {
    return static_cast<unsigned long>(static_cast<unsigned char>(s[pos])) |
           (static_cast<unsigned long>(static_cast<unsigned char>(s[pos + 1])) << 8) |
           (static_cast<unsigned long>(static_cast<unsigned char>(s[pos + 2])) << 16) |
           (static_cast<unsigned long>(static_cast<unsigned char>(s[pos + 3])) << 24);
}

// ---- json ----------------------------------------------------------------------

void testJson() {
    section("json");
    JsonValue v;
    std::string err;
    check(parseJson("{\"a\": [1, -0, 2.5, true, null, \"x\"], \"b\": {\"c\": 1e2}}", &v, &err), "a plain document parses: " + err);
    check(v.isObject() && v.find("a") && v.find("a")->items.size() == 6, "the array has six elements");
    check(v.find("a")->items[0].isInt() && v.find("a")->items[0].integer == 1, "1 is an integer");
    check(v.find("a")->items[1].isInt() && v.find("a")->items[1].integer == 0, "-0 is the integer 0");
    check(v.find("a")->items[2].type == JsonValue::Type::Float, "2.5 is a float, not an integer");
    check(v.find("b")->find("c")->type == JsonValue::Type::Float, "1e2 is a float, not an integer");
    check(v.find("zz") == nullptr, "a missing key is null");

    check(parseJson("\"caf\\u00e9 \\ud83d\\ude00 \\\" \\\\ \\/\"", &v, &err), "escapes parse");
    check(v.text == "caf\xC3\xA9 \xF0\x9F\x98\x80 \" \\ /", "\\u escapes decode to UTF-8, pairs join");
    check(parseJson("\"\\ud800\"", &v, &err) && v.text == "\xED\xA0\x80", "a lone high surrogate is kept as its own three bytes, as Python does");
    check(parseJson("\"\\udc00x\"", &v, &err) && v.text == "\xED\xB0\x80x", "a lone low surrogate is kept as its own three bytes");
    check(parseJson("\"\\ud800\\u0041\"", &v, &err) && v.text == "\xED\xA0\x80" "A", "a high surrogate then a plain escape stay separate");
    check(!parseJson("\"\\ud800\\u00zz\"", &v, &err), "a bad escape after a high surrogate is still refused");
    check(!parseJson("\"\\x41\"", &v, &err), "an unknown escape is refused");
    check(!parseJson(std::string("\"a\tb\""), &v, &err), "a raw control character in a string is refused");
    check(!parseJson("\"\xC0\x80\"", &v, &err), "an overlong UTF-8 form is refused");
    check(!parseJson("\"\xED\xA0\x80\"", &v, &err), "an encoded surrogate is refused");
    check(!parseJson("\"\xC3\"", &v, &err), "a cut UTF-8 sequence is refused");
    check(parseJson("\"\xC3\xA9\"", &v, &err) && v.text == "\xC3\xA9", "valid UTF-8 passes through");

    check(!parseJson("{\"a\": 1, \"a\": 2}", &v, &err) && contains(err, "repeated"), "a repeated key is refused");
    check(!parseJson("{\"a\": 1, \"\\u0061\": 2}", &v, &err), "a repeated key written with an escape is refused");
    check(parseJson("[{\"a\":1},{\"a\":2}]", &v, &err), "the same key in two objects is fine");
    check(!parseJson("{} x", &v, &err) && contains(err, "follow"), "bytes after the value are refused");
    check(!parseJson("[] []", &v, &err), "a second value is refused");
    check(parseJson(" \t\r\n[ ] \n", &v, &err), "white space around the value is fine");
    check(!parseJson("", &v, &err), "empty input is refused");
    check(!parseJson("[1,]", &v, &err), "a trailing comma is refused");
    check(!parseJson("01", &v, &err), "a leading zero is refused");
    check(!parseJson("NaN", &v, &err), "NaN is refused");
    check(!parseJson("1.", &v, &err), "a number with no fraction digits is refused");
    check(!parseJson("-", &v, &err), "a bare minus is refused");
    check(!parseJson("9223372036854775808", &v, &err), "an integer past 64 bits is refused");
    check(parseJson("9223372036854775807", &v, &err) && v.integer == 9223372036854775807ll, "the largest integer is kept exactly");
    check(!parseJson("{'a': 1}", &v, &err), "single quotes are refused");
    check(!parseJson("[tru]", &v, &err), "a misspelt literal is refused");

    std::string deep32(32, '[');
    deep32 += std::string(32, ']');
    check(parseJson(deep32, &v, &err), "nesting of 32 is accepted");
    std::string deep33(33, '[');
    deep33 += std::string(33, ']');
    check(!parseJson(deep33, &v, &err) && contains(err, "deep"), "nesting of 33 is refused");
    std::string mixed;
    for (int i = 0; i < 33; ++i) mixed += (i % 2 ? "[" : "{\"k\":");
    mixed += "0";
    for (int i = 32; i >= 0; --i) mixed += (i % 2 ? "]" : "}");
    check(!parseJson(mixed, &v, &err), "33 levels of mixed arrays and objects are refused");
    check(v.type == JsonValue::Type::Null && v.items.empty(), "a refused parse leaves the output empty");
}

// ---- signing and keys ------------------------------------------------------------

bool loadWith(const char* const* keys, const std::string& bytes, const std::string& sig, Manifest* m, std::string* err) {
    return loadVerifiedManifest(bytes, sig, keys, m, err);
}

void testSigning() {
    section("signing");
    check(g_testKey.size() == 128 && g_otherKey.size() == 128, "the fixture keys are 128 hex characters");

    // The embedded keys: two, well formed, and never a test key.
    size_t embedded = 0;
    for (const char* const* k = kUpdatePublicKeys; *k; ++k) {
        ++embedded;
        std::string key = *k;
        check(key.size() == 128, "an embedded key is 128 characters");
        std::string lowerKey = key, lowerTest = g_testKey, lowerOther = g_otherKey;
        for (char& c : lowerKey) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        check(lowerKey != lowerTest, "an embedded key is the RFC 6979 test key");
        check(lowerKey != lowerOther, "an embedded key is the rig's other key");
    }
    check(embedded == 2, "update_keys.h holds the main and the recovery key");

    const std::wstring dir = P(g_fixtures, L"signing");
    const auto rows = lines(readAll(P(g_fixtures, L"signing.txt")));
    check(rows.size() >= 20, "the signing fixture lists its cases");
    int accepted = 0, refused = 0;
    for (const std::string& row : rows) {
        const auto f = split(row, '\t');
        if (f.size() != 4) { check(false, "a signing row has four fields: " + row); continue; }
        Manifest m;
        std::string err;
        const bool ok = loadWith(g_testKeys, readAll(P(dir, f[1])), readAll(P(dir, f[2])), &m, &err);
        check(ok == (f[3] == "accept"), "signing case " + f[0] + " expected " + f[3] + (ok ? ", accepted" : ", refused: " + err));
        (ok ? accepted : refused)++;
    }
    check(accepted >= 3 && refused >= 15, "the signing cases include accepts and refusals");

    const std::string good = readAll(P(dir, L"good.json")), goodSig = readAll(P(dir, L"good.sig"));
    Manifest m;
    std::string err;
    check(loadWith(g_testKeys, good, goodSig, &m, &err), "the Python-signed manifest is accepted by BCrypt");
    check(m.version == "1.0.0" && m.tag == "v1.0.0" && m.build == "v1.0.0" && m.issued == 1794000000 &&
              !m.hasLauncher && m.assets.size() == 1 && m.files.size() == 3,
          "the accepted manifest's fields are read");
    check(m.files[0].id == "graphics" && m.files[0].asset == m.assets[0].name && m.files[0].sha256.size() == 64 &&
              m.files[0].target.root == TargetRoot::Game && m.files[0].target.path == "d3d11.dll" &&
              m.files[0].when.profiles == (kProfileVr | kProfileFlat) && !m.files[0].when.adapterNvidia &&
              m.files[0].existing == ExistingMode::Chain,
          "a file entry is read whole, with its target, when and existing");
    check(m.files[1].id == "runtime" && m.files[1].target.root == TargetRoot::Openvr && m.files[1].existing == ExistingMode::Runtime &&
              m.files[2].id == "settings_vr" && m.files[2].existing == ExistingMode::Settings && m.files[2].when.profiles == kProfileVr,
          "the other two entries keep their root, profile and behaviour");

    // Either listed key may sign; a list with neither refuses; the real keys refuse a test-signed manifest.
    const char* second[3] = {g_otherKey.c_str(), g_testKey.c_str(), nullptr};
    check(loadWith(second, good, goodSig, &m, &err), "the second listed key may be the one that signed");
    const char* none[1] = {nullptr};
    check(!loadWith(none, good, goodSig, &m, &err), "an empty key list refuses everything");
    check(!loadWith(nullptr, good, goodSig, &m, &err), "a null key list refuses everything");
    check(!loadWith(kUpdatePublicKeys, good, goodSig, &m, &err), "the embedded keys refuse a test-signed manifest");
    const char* wrong[2] = {g_otherKey.c_str(), nullptr};
    check(!loadWith(wrong, good, goodSig, &m, &err), "a stranger's key does not verify the signature");
    const std::string notAKey(128, 'z'), shortKey(100, 'a');
    const char* junkThenGood[4] = {notAKey.c_str(), shortKey.c_str(), g_testKey.c_str(), nullptr};
    check(loadWith(junkThenGood, good, goodSig, &m, &err), "a key that is not a point is skipped, the next is tried");
    const char* offCurve[2] = {"0000000000000000000000000000000000000000000000000000000000000001"
                               "0000000000000000000000000000000000000000000000000000000000000001", nullptr};
    check(!loadWith(offCurve, good, goodSig, &m, &err), "a key that is not on the curve verifies nothing");

    // The signature is checked before anything is parsed: a bad signature over
    // text that is not JSON reports the signature, and a good one reports the JSON.
    check(!loadWith(g_testKeys, "not json {", goodSig, &m, &err) && contains(err, "signature") && !contains(err, "JSON"),
          "a bad signature is reported before the parser runs: " + err);
    const auto shapes = lines(readAll(P(g_fixtures, L"shapes.txt")));
    for (const std::string& row : shapes) {
        const auto f = split(row, '\t');
        if (f.size() == 2 && f[0].size() > 4 && f[0].substr(4) == "not-json") {
            const std::wstring base = P(P(g_fixtures, L"shapes"), f[0]);
            check(!loadWith(g_testKeys, readAll(base + L".json"), readAll(base + L".sig"), &m, &err) && contains(err, "JSON"),
                  "a good signature over non-JSON reaches the parser: " + err);
        }
    }
    check(loadWith(g_testKeys, good, goodSig, &m, &err) && m.files.size() == 3, "a refused load does not disturb a later one");
    Manifest untouched;
    untouched.version = "keep";
    check(!loadWith(g_testKeys, good + " ", goodSig, &untouched, &err) && untouched.version == "keep", "a refused load leaves the output alone");
}

// ---- schema shapes -----------------------------------------------------------------

void testShapes() {
    section("shapes");
    const auto rows = lines(readAll(P(g_fixtures, L"shapes.txt")));
    check(rows.size() == 288, "the shape fixture lists its cases");
    std::map<std::string, std::string> verdictByName;
    int accepted = 0, refused = 0, mismatched = 0, tooNew = 0;
    for (const std::string& row : rows) {
        const auto f = split(row, '\t');
        if (f.size() != 2) { check(false, "a shape row has two fields: " + row); continue; }
        const std::wstring base = P(P(g_fixtures, L"shapes"), f[0]);
        Manifest m;
        std::string err;
        ManifestFailure failure;
        const bool ok = loadVerifiedManifest(readAll(base + L".json"), readAll(base + L".sig"), g_testKeys, &m, &err, &failure);
        const bool pythonAccepts = f[1] == "accept";
        if (ok != pythonAccepts) ++mismatched;
        check(ok == pythonAccepts, "shape " + f[0] + ": sign_manifest.py says " + f[1] + ", the launcher " + (ok ? "accepts" : "refuses: " + err));
        (ok ? accepted : refused)++;
        const std::string name = f[0].substr(4);
        verdictByName[name] = ok ? "accept" : "refuse";
        // A schema above ours is the one refusal that is told apart from a malformed manifest, by the
        // number, and nothing else in the file was looked at.
        const bool newer = name.compare(0, 8, "schema-4") == 0 || name.compare(0, 8, "schema-5") == 0;
        check(failure.schemaTooNew == newer, "shape " + f[0] + (newer ? " is recognised as a newer schema" : " is not a newer schema"));
        if (newer) {
            ++tooNew;
            const long long expected = name[7] == '4' ? 4 : 5;
            check(!ok && failure.schema == expected && err == "manifest schema " + std::to_string(expected) + ", launcher reads 3",
                  "shape " + f[0] + " says which schema it is: " + err);
        }
    }
    check(mismatched == 0, "the C++ and Python validators agree on every shape");
    check(accepted == 55 && refused == 233, "the shapes include both accepted and refused manifests");
    check(tooNew == 4, "four shapes are of a newer schema");
    for (const char* name : {"schema-1", "schema-0", "schema-missing", "schema-true", "schema-float", "schema-text", "schema-null",
                             "when-v2-rejects-option", "existing-v2-rejects-opt-in",
                             "constraint-opt-in-no-option", "constraint-opt-in-wrong-target", "constraint-second-opt-in",
                             "min-launcher-present", "id-missing", "id-old-item-key", "id-upper", "id-too-long", "id-duplicate",
                             "target-missing", "target-extra-key", "target-root-settings", "target-path-dotdot", "target-path-absolute",
                             "target-path-drive", "target-path-nul", "target-path-con-txt", "target-path-ads", "target-path-trailing-dot",
                             "target-path-aux-multi-ext", "target-path-backslash", "when-empty", "when-route", "when-profile-unknown",
                             "when-profile-dup", "when-adapter-amd", "existing-unknown", "existing-missing", "constraint-second-chain",
                             "constraint-second-runtime", "constraint-runtime-in-game-root", "constraint-settings-no-when",
                             "constraint-settings-both-profiles", "constraint-second-settings-same-profile", "overlap-same-path",
                             "overlap-case-folded", "overlap-one-without-when", "overlap-adapter-does-not-exclude", "overlap-shared-profile",
                             "unknown-key", "launcher-extra-key", "asset-extra-key", "file-extra-key", "path-6", "path-14", "path-2", "path-9",
                             "file-sha-not-hex", "asset-sha-upper", "asset-name-5", "asset-name-6", "launcher-asset-dots", "bom", "non-ascii-raw",
                             "duplicate-key"}) {
        check(verdictByName.count(name) && verdictByName[name] == "refuse", std::string("the launcher refuses ") + name);
    }
    for (const char* name : {"valid", "valid-launcher", "valid-escaped-version", "valid-escaped-path", "valid-minus-zero-size",
                             "schema-2", "when-option-edhm", "existing-opt-in",
                             "valid-package-table", "path-nested-ok", "existing-replace", "existing-owned", "existing-chain",
                             "existing-runtime", "existing-settings", "when-absent", "when-profile-vr", "when-profile-flat",
                             "when-profile-both", "when-adapter", "when-both-keys", "id-longest-ok", "target-path-ok-nested",
                             "target-path-ok-console", "target-path-ok-com10", "constraint-settings-per-profile-ok",
                             "overlap-other-root-ok", "overlap-other-path-ok", "overlap-disjoint-profiles-ok"}) {
        check(verdictByName.count(name) && verdictByName[name] == "accept", std::string("the launcher accepts ") + name);
    }

    // A parsed shape keeps what the file said.
    const std::wstring base = P(P(g_fixtures, L"shapes"), L"001-valid-launcher");
    Manifest m;
    std::string err;
    check(loadVerifiedManifest(readAll(base + L".json"), readAll(base + L".sig"), g_testKeys, &m, &err) && m.hasLauncher &&
              m.launcher.asset == "ed-up-launcher.exe" && m.launcher.size == 1 && m.launcher.version == "0.1.0",
          "the launcher entry is read");
    // The packager's own table: every file read with the target, condition and behaviour it declares.
    std::string tableLabel;
    for (const std::string& row : rows) {
        const auto f = split(row, '\t');
        if (f.size() == 2 && f[0].substr(4) == "valid-package-table") tableLabel = f[0];
    }
    const std::wstring tableBase = P(P(g_fixtures, L"shapes"), widenUtf8(tableLabel));
    Manifest table;
    check(loadVerifiedManifest(readAll(tableBase + L".json"), readAll(tableBase + L".sig"), g_testKeys, &table, &err) && table.files.size() == 21,
          "the packager's file table is read whole: " + err);
    auto byId = [&](const char* id) -> const ManifestFile* {
        for (const ManifestFile& f : table.files) if (f.id == id) return &f;
        return nullptr;
    };
    const ManifestFile* fsrFg = byId("fsr_fg");
    check(fsrFg && fsrFg->asset == "fsr4.zip" && !fsrFg->when.present &&
              fsrFg->existing == ExistingMode::Owned && fsrFg->target.root == TargetRoot::Game &&
              fsrFg->target.path == "amd_fidelityfx_framegeneration_dx12.dll",
          "FidelityFX frame generation is an owned game-root file in the fsr4 package");
    const ManifestFile* edhmDll = byId("edhm_2dmigoto");
    check(edhmDll && edhmDll->when.option == "edhm_2dmigoto" && edhmDll->existing == ExistingMode::OptIn &&
              edhmDll->target.root == TargetRoot::Game && edhmDll->target.path == "d3d11_edhm.dll",
          "edhm_2dmigoto is opt_in for the edhm_2dmigoto option at game/d3d11_edhm.dll");
    for (const char* id : {"edhm_2dmigoto_license", "edhm_2dmigoto_third_party"}) {
        const ManifestFile* f = byId(id);
        check(f && f->when.option == "edhm_2dmigoto" && f->existing == ExistingMode::Owned && f->target.root == TargetRoot::Game,
              std::string(id) + " is placed with edhm_2dmigoto and owned");
    }
    const ManifestFile* dlss = byId("dlss");
    const ManifestFile* flat = byId("settings_flat");
    const ManifestFile* xess = byId("xess");
    check(dlss && dlss->when.adapterNvidia && dlss->when.profiles == 0 && dlss->existing == ExistingMode::Owned && dlss->target.root == TargetRoot::Game,
          "dlss is placed only for an NVIDIA adapter, and owned");
    check(flat && flat->when.profiles == kProfileFlat && flat->existing == ExistingMode::Settings && xess && !xess->when.present && xess->existing == ExistingMode::Owned,
          "the flat settings file is for the flat profile, and XeSS has no condition");
    for (const char* id : {"dittosr_license", "dittosr_gsr_license"}) {
        const ManifestFile* f = byId(id);
        check(f && f->when.profiles == (kProfileVr | kProfileFlat) && !f->when.adapterNvidia && f->existing == ExistingMode::Owned &&
                  f->target.root == TargetRoot::Game,
              std::string(id) + " is placed with d3d11.dll for both profiles, and owned");
    }
    for (const char* id : {"xess_fg", "xess_ll"}) {
        const ManifestFile* f = byId(id);
        check(f && f->when.profiles == kProfileFlat && !f->when.adapterNvidia && f->existing == ExistingMode::Owned && f->target.root == TargetRoot::Game,
              std::string(id) + " is placed for the flat profile only, and owned");
    }

    // The `when` evaluation: the installed profiles and the survey's adapter.
    ManifestWhen always;
    ManifestWhen vrOnly;
    vrOnly.present = true;
    vrOnly.profiles = kProfileVr;
    ManifestWhen nvidiaOnly;
    nvidiaOnly.present = true;
    nvidiaOnly.adapterNvidia = true;
    ManifestWhen flatNvidia;
    flatNvidia.present = true;
    flatNvidia.profiles = kProfileFlat;
    flatNvidia.adapterNvidia = true;
    check(whenHolds(always, kProfileVr, false) && whenHolds(always, kProfileFlat, false), "no `when` always holds");
    check(whenHolds(vrOnly, kProfileVr, false) && whenHolds(vrOnly, kProfileVr | kProfileFlat, false) && !whenHolds(vrOnly, kProfileFlat, true),
          "a profile condition holds when the install covers that profile, whichever else it covers");
    check(whenHolds(nvidiaOnly, kProfileFlat, true) && !whenHolds(nvidiaOnly, kProfileVr, false), "an adapter condition follows the survey");
    check(whenHolds(flatNvidia, kProfileFlat, true) && !whenHolds(flatNvidia, kProfileFlat, false) && !whenHolds(flatNvidia, kProfileVr, true),
          "every key present must match");
    check(whensCanOverlap(always, vrOnly) && whensCanOverlap(vrOnly, nvidiaOnly) && !whensCanOverlap(vrOnly, flatNvidia) && whensCanOverlap(nvidiaOnly, flatNvidia),
          "two conditions overlap unless their profile lists are disjoint; an adapter never excludes");
    std::string why;
    check(isTargetPath("a/b-c_d.e/f.dll", &why) && !isTargetPath("a/", &why) && !why.empty() && !isTargetPath("Nul.txt", nullptr) && !isTargetPath("x:y", nullptr),
          "isTargetPath answers the path rule directly");
}

// ---- versions -------------------------------------------------------------------

void testVersions() {
    section("versions");
    struct Case { const char* a; const char* b; int sign; };
    const Case cases[] = {
        {"0.1.0", "0.1.0", 0}, {"0.1.0", "0.2.0", -1}, {"0.10.0", "0.9.0", 1}, {"1.0.0-rc.1", "1.0.0", -1},
        {"1.0.0", "1.0.0-rc.7", 1}, {"0.17.0-rc.6", "0.17.0-rc.7", -1}, {"0.17.0-rc.10", "0.17.0-rc.9", 1},
        {"v1.2.3", "1.2.3", 0}, {"1.2", "1.2.0", 0}, {"1.0.0-rc.7", "0.99.9", 1}, {"2.0.0", "1.99.99", 1},
        {"1.0.0-alpha", "1.0.0-1", 1}, {"1.0.0-rc", "1.0.0-rc.1", -1}, {"0.1.0", "0.1.1", -1}, {"10.0.0", "9.99.99", 1},
    };
    for (const Case& c : cases) {
        const int got = compareVersions(c.a, c.b);
        const int back = compareVersions(c.b, c.a);
        check((got < 0 ? -1 : got > 0 ? 1 : 0) == c.sign, std::string("compareVersions(") + c.a + ", " + c.b + ")");
        check((back < 0 ? -1 : back > 0 ? 1 : 0) == -c.sign, std::string("compareVersions(") + c.b + ", " + c.a + ") is the mirror");
    }
}

// ---- zip and inflate ----------------------------------------------------------------

struct InflateRow {
    std::string name;
    unsigned long long size;
    std::string sha;
    std::string kind;
};

void testZip() {
    section("zip");
    std::vector<InflateRow> rows;
    for (const std::string& line : lines(readAll(P(g_fixtures, L"inflate\\entries.txt")))) {
        const auto f = split(line, '\t');
        if (f.size() == 4) rows.push_back({f[0], std::strtoull(f[1].c_str(), nullptr, 10), f[2], f[3]});
    }
    check(rows.size() == 8, "the inflate fixture has eight entries");
    const std::wstring zipPath = P(g_fixtures, L"inflate\\inflate.zip");
    ZipReader zip;
    std::string err;
    check(zip.openFile(zipPath, &err), "the fixture zip opens from a file: " + err);
    check(zip.entryCount() == 8, "the directory lists eight entries");
    InflateStats stats;
    for (const InflateRow& row : rows) {
        std::vector<unsigned char> bytes;
        const bool ok = zip.extract(row.name, row.size, &bytes, &err, &stats);
        check(ok, "extract " + row.name + ": " + err);
        check(ok && bytes.size() == row.size && sha256Bytes(bytes.data(), bytes.size()) == row.sha,
              "the bytes of " + row.name + " match the hash Python recorded");
    }
    check(stats.storedBlocks >= 1, "inflate met a stored block");
    check(stats.fixedBlocks >= 1, "inflate met a fixed-Huffman block");
    check(stats.dynamicBlocks >= 3, "inflate met dynamic-Huffman blocks");
    check(zip.has("stored.bin") && !zip.has("STORED.BIN") && !zip.has("stored.bi") && !zip.has("../stored.bin"), "entries are found by exact name only");

    std::vector<unsigned char> out;
    check(!zip.extract("no-such-entry", 1, &out, &err), "an unknown entry fails");
    check(!zip.extract("stored.bin", 299, &out, &err) && !zip.extract("stored.bin", 301, &out, &err), "a size other than the recorded one fails");
    check(!zip.extract("dynamic.txt", 5, &out, &err), "a smaller expected size than the entry's fails");
    check(zip.extract("empty-stored.bin", 0, &out, &err) && out.empty(), "an empty stored entry extracts");
    check(zip.extract("empty-deflate.bin", 0, &out, &err) && out.empty(), "an empty deflated entry extracts");

    // The same archive from memory, then damaged in ways a hostile server could.
    const std::string original = readAll(zipPath);
    check(original.size() > 5000000, "the fixture zip was read whole");
    {
        ZipReader memory;
        std::vector<unsigned char> bytes;
        check(memory.openMemory(U(original), original.size(), &err) && memory.extract("fixed.txt", rows[3].size, &bytes, &err),
              "the zip opens and extracts from memory");
    }
    auto mutated = [&](const std::function<void(std::string&)>& change) {
        std::string copy = original;
        change(copy);
        return copy;
    };
    auto opens = [&](const std::string& bytes, std::string* why) {
        ZipReader r;
        return r.openMemory(U(bytes), bytes.size(), why);
    };
    const size_t eocd = original.size() - 22;
    check(u32At(original, eocd) == 0x06054b50ul, "the fixture has no zip comment");
    std::string why;
    check(!opens(original.substr(0, original.size() / 2), &why), "a truncated zip does not open");
    check(!opens(original.substr(0, 10), &why) && !opens(std::string(), &why), "a tiny file does not open");
    check(!opens(mutated([&](std::string& b) { b[eocd + 10] = '\xff'; b[eocd + 11] = '\xff'; b[eocd + 8] = '\xff'; b[eocd + 9] = '\xff'; }), &why) &&
              contains(why, "zip64"), "a zip64 marker is refused: " + why);
    check(!opens(mutated([&](std::string& b) { b[eocd + 4] = 1; }), &why) && contains(why, "disks"), "a multi-disk archive is refused: " + why);
    check(!opens(mutated([&](std::string& b) { b[eocd + 16] = '\xff'; b[eocd + 17] = '\xff'; b[eocd + 18] = '\xff'; b[eocd + 19] = '\xff'; }), &why),
          "a directory offset of 0xffffffff is refused");
    check(!opens(mutated([&](std::string& b) { b[eocd + 12] = '\xff'; b[eocd + 13] = '\xff'; b[eocd + 14] = '\x7f'; }), &why),
          "a directory size past the file is refused");
    check(!opens(mutated([&](std::string& b) { b[eocd + 20] = 5; }), &why), "a comment length that does not reach the end is refused");

    // The first entry is stored.bin: its local header is at 0 and its central header opens the directory.
    const size_t storedLocal = 0;
    const size_t header = u32At(original, eocd + 16);
    check(u32At(original, storedLocal) == 0x04034b50ul && original.compare(storedLocal + 30, 10, "stored.bin") == 0, "the stored entry's local header is first");
    check(u32At(original, header) == 0x02014b50ul && original.compare(header + 46, 10, "stored.bin") == 0, "its central header opens the directory");
    {
        std::string encrypted = mutated([&](std::string& b) { b[header + 8] = static_cast<char>(b[header + 8] | 1); });
        ZipReader r;
        std::vector<unsigned char> bytes;
        check(r.openMemory(U(encrypted), encrypted.size(), &why), "an archive with one encrypted entry still opens");
        check(!r.extract("stored.bin", 300, &bytes, &why) && contains(why, "encrypted"), "the encrypted entry is refused: " + why);
        check(r.extract("fixed.txt", rows[3].size, &bytes, &why), "its neighbours still extract");
    }
    {
        std::string odd = mutated([&](std::string& b) { b[header + 10] = 9; });
        ZipReader r;
        std::vector<unsigned char> bytes;
        check(r.openMemory(U(odd), odd.size(), &why) && !r.extract("stored.bin", 300, &bytes, &why) && contains(why, "method"),
              "an unsupported method is refused: " + why);
    }
    {
        std::string renamed = mutated([&](std::string& b) { b[storedLocal + 32] = 'X'; });
        ZipReader r;
        std::vector<unsigned char> bytes;
        check(r.openMemory(U(renamed), renamed.size(), &why) && !r.extract("stored.bin", 300, &bytes, &why) && contains(why, "names another"),
              "a local header that names another file is refused: " + why);
    }
    {
        std::string outside = mutated([&](std::string& b) { b[header + 23] = '\x7f'; });
        ZipReader r;
        std::vector<unsigned char> bytes;
        check(r.openMemory(U(outside), outside.size(), &why) && !r.extract("stored.bin", 300, &bytes, &why),
              "a compressed size past the file is refused");
    }
    {
        std::string flippedCrc = mutated([&](std::string& b) { b[header + 16] ^= 1; });
        ZipReader r;
        std::vector<unsigned char> bytes;
        check(r.openMemory(U(flippedCrc), flippedCrc.size(), &why) && !r.extract("stored.bin", 300, &bytes, &why) && contains(why, "checksum"),
              "a wrong CRC is refused: " + why);
    }

    // Corrupt and truncated deflate streams fail cleanly, and nothing is written
    // past the output buffer.
    const InflateRow* dynamicRow = nullptr;
    for (const InflateRow& r : rows) if (r.name == "dynamic.txt") dynamicRow = &r;
    const size_t nameAt = original.find("dynamic.txt");
    const unsigned long compressedSize = u32At(original, nameAt - 30 + 18);
    const size_t dataAt = nameAt + 11;
    check(dynamicRow && compressedSize > 1000 && dataAt + compressedSize < original.size(), "the dynamic entry's stream is located");
    {
        std::vector<unsigned char> buffer(dynamicRow->size + 64, 0xA5);
        std::string e;
        check(inflateRaw(U(original) + dataAt, compressedSize, buffer.data(), dynamicRow->size, nullptr, nullptr, &e), "the stream inflates directly: " + e);
        check(buffer[dynamicRow->size] == 0xA5 && buffer[dynamicRow->size + 63] == 0xA5, "inflate wrote nothing past the output size");
        std::fill(buffer.begin(), buffer.end(), static_cast<unsigned char>(0xA5));
        check(!inflateRaw(U(original) + dataAt, compressedSize / 2, buffer.data(), dynamicRow->size, nullptr, nullptr, &e), "half a stream fails");
        check(!inflateRaw(U(original) + dataAt, 0, buffer.data(), dynamicRow->size, nullptr, nullptr, &e), "no stream fails");
        check(!inflateRaw(U(original) + dataAt, compressedSize, buffer.data(), dynamicRow->size - 1, nullptr, nullptr, &e) && contains(e, "larger"),
              "an output buffer one byte short stops the stream: " + e);
        check(!inflateRaw(U(original) + dataAt, compressedSize, buffer.data(), dynamicRow->size + 1, nullptr, nullptr, &e) && contains(e, "shorter"),
              "an output buffer one byte long is not filled: " + e);
        check(buffer[dynamicRow->size + 1] == 0xA5, "the failed runs left the sentinel alone");
    }
    int failedFlips = 0, flips = 0, wrongSuccesses = 0;
    for (int i = 0; i < 60; ++i) {
        std::string copy = original;
        copy[dataAt + static_cast<size_t>(i) * (compressedSize / 60)] ^= static_cast<char>(1 << (i % 8));
        ZipReader r;
        std::vector<unsigned char> bytes;
        if (!r.openMemory(U(copy), copy.size(), &why)) continue;
        ++flips;
        if (r.extract("dynamic.txt", dynamicRow->size, &bytes, &why)) {
            if (sha256Bytes(bytes.data(), bytes.size()) != dynamicRow->sha) ++wrongSuccesses;
        } else {
            ++failedFlips;
        }
    }
    check(flips == 60 && failedFlips >= 45, "single-bit flips in the stream fail the extract, not crash it");
    check(wrongSuccesses == 0, "no flip yields success with different bytes");
    unsigned seed = 12345;
    int garbageSurvived = 0;
    for (int trial = 0; trial < 300; ++trial) {
        std::string noise(200 + trial, '\0');
        for (char& c : noise) { seed = seed * 1664525u + 1013904223u; c = static_cast<char>(seed >> 24); }
        std::vector<unsigned char> buffer(1064, 0xCC);
        std::string e;
        inflateRaw(U(noise), noise.size(), buffer.data(), 1000, nullptr, nullptr, &e);
        bool sentinel = true;
        for (size_t i = 1000; i < buffer.size(); ++i) sentinel = sentinel && buffer[i] == 0xCC;
        garbageSurvived += sentinel ? 1 : 0;
    }
    check(garbageSurvived == 300, "300 streams of noise never wrote past the output buffer");

    // The bomb: the archive records 1000 bytes and the stream inflates to 100 MB.
    {
        ZipReader bomb;
        std::vector<unsigned char> bytes;
        check(bomb.openFile(P(g_fixtures, L"inflate\\bomb.zip"), &err), "the bomb archive opens: " + err);
        const DWORD before = GetTickCount();
        check(!bomb.extract("bomb.bin", 1000, &bytes, &why) && contains(why, "larger"), "the bomb stops at the recorded size: " + why);
        check(bytes.empty(), "no bomb output is handed back");
        check(GetTickCount() - before < 20000, "the bomb is refused without inflating its 100 MB");
        check(!bomb.extract("bomb.bin", 100u << 20, &bytes, &why), "asking for the bomb's real size fails: the archive records 1000");
    }
    // A hand-made stream: a stored block that claims more than it holds.
    {
        const unsigned char bad[] = {0x01, 0x10, 0x00, 0xef, 0xff, 'a', 'b'};
        unsigned char out16[16];
        std::string e;
        check(!inflateRaw(bad, sizeof(bad), out16, 16, nullptr, nullptr, &e), "a stored block longer than its input fails");
        const unsigned char badLen[] = {0x01, 0x02, 0x00, 0x00, 0x00, 'a', 'b'};
        check(!inflateRaw(badLen, sizeof(badLen), out16, 2, nullptr, nullptr, &e) && contains(e, "length check"), "a stored block with a bad length check fails");
        const unsigned char reserved[] = {0x07};
        check(!inflateRaw(reserved, sizeof(reserved), out16, 1, nullptr, nullptr, &e) && contains(e, "unknown type"), "block type 3 fails");
        const unsigned char tooFar[] = {0x03, 0x02};  // fixed block: a match with nothing before it
        check(!inflateRaw(tooFar, sizeof(tooFar), out16, 16, nullptr, nullptr, &e), "a back-reference before the start fails");
    }
}

// ---- the cache ---------------------------------------------------------------------

struct Rel {
    std::wstring dir;
    Manifest manifest;
    std::string manifestBytes, sigText;
    std::string name;
};

// `parse` false for a release the launcher cannot read (the schema-4 one): only its files are read.
Rel loadRel(const char* name, bool parse = true) {
    Rel r;
    r.name = name;
    r.dir = P(P(g_fixtures, L"releases"), name);
    r.manifestBytes = readAll(P(r.dir, L"ed-up-manifest-v3.json"));
    r.sigText = readAll(P(r.dir, L"ed-up-manifest-v3.json.sig"));
    std::string err;
    if (parse && !loadVerifiedManifest(r.manifestBytes, r.sigText, g_testKeys, &r.manifest, &err)) {
        check(false, std::string("release fixture ") + name + " loads: " + err);
    }
    return r;
}

using Tamper = std::function<void(const std::string& assetName, std::string* bytes)>;

AssetFetcher serveFrom(const Rel& rel, std::vector<std::string>* log, Tamper tamper = nullptr) {
    return [dir = rel.dir, log, tamper](const ManifestAsset& asset, const std::wstring& dest, std::string* error) {
        log->push_back(asset.name);
        std::string bytes;
        if (!readFileBytes(P(dir, asset.name), &bytes, 1ull << 30, nullptr)) {
            *error = "the fixture has no such asset";
            return false;
        }
        if (tamper) tamper(asset.name, &bytes);
        return writeAll(dest, bytes);
    };
}

bool onlyHashNames(const std::wstring& dir, size_t expected) {
    const auto found = names(dir);
    if (found.size() != expected) return false;
    for (const std::string& n : found) if (!isLowerHex(n, 64)) return false;
    return true;
}

void testCache() {
    section("cache");
    const Rel a = loadRel("relA"), b = loadRel("relB");
    std::string err;
    std::vector<std::string> log;

    // Fetch only what is missing.
    {
        const std::wstring root = P(fresh("cache1"), L"payload");
        PayloadCache cache(root);
        std::vector<std::string> fetched;
        check(cache.ensureFiles(a.manifest, serveFrom(a, &log), &err, &fetched), "a fresh cache fills: " + err);
        check(fetched.size() == 2 && log.size() == 2, "both assets were fetched into an empty cache");
        check(cache.hasAll(a.manifest), "every file of release A is cached and verified");
        check(onlyHashNames(root, 4), "the cache folder holds four files, named by hash, and no temporary");
        for (const ManifestFile& f : a.manifest.files) {
            check(cache.hasVerified(f.sha256, f.size) && readAll(cache.pathFor(f.sha256)).size() == f.size, "cached file " + f.path + " is whole");
        }
        log.clear();
        fetched.clear();
        check(cache.ensureFiles(a.manifest, serveFrom(a, &log), &err, &fetched) && log.empty() && fetched.empty(), "a second fill fetches nothing");
        check(cache.ensureFiles(b.manifest, serveFrom(b, &log), &err, &fetched), "release B fills: " + err);
        check(log.size() == 1 && log[0] == "ed-up-core-1.1.0.zip", "only B's changed asset was fetched; the shared DLSS zip was not");
        check(cache.hasAll(b.manifest) && cache.hasAll(a.manifest), "both releases are now complete");
        check(onlyHashNames(root, 7), "the shared DLSS file is stored once");

        // Offline reads.
        check(cache.hasVerified(a.manifest.files[0].sha256, a.manifest.files[0].size) && !cache.hasVerified(a.manifest.files[0].sha256, a.manifest.files[0].size + 1),
              "hasVerified checks the size");
        check(cache.pathFor("../x").empty() && cache.pathFor("").empty() && cache.pathFor(std::string(64, 'G')).empty() &&
                  cache.pathFor(std::string(64, 'A')).empty() && !cache.pathFor(std::string(64, 'a')).empty(),
              "only a lower-case 64-digit hash names a cache file");
        // A file changed on disk no longer verifies, and the next fill repairs it.
        const std::wstring victim = cache.pathFor(a.manifest.files[0].sha256);
        std::string damaged = readAll(victim);
        damaged[0] ^= 1;
        check(writeAll(victim, damaged) && !cache.hasVerified(a.manifest.files[0].sha256, a.manifest.files[0].size), "a damaged cached file is not trusted");
        log.clear();
        check(cache.ensureFiles(a.manifest, serveFrom(a, &log), &err) && log.size() == 1 && cache.hasAll(a.manifest), "a damaged file is re-fetched and repaired: " + err);

        // Prune keeps what is kept.
        writeAll(P(root, L"junk.tmp"), "x");
        writeAll(P(root, L"notes.txt"), "keep me");
        writeAll(P(root, std::string(64, 'c')), "an unreferenced cached file");
        cache.prune({b.manifest});
        check(!exists(P(root, L"junk.tmp")), "prune removes a leftover temporary");
        check(!exists(P(root, std::string(64, 'c'))), "prune removes an unreferenced hash-named file");
        check(exists(P(root, L"notes.txt")), "prune leaves a file that is not a hash alone");
        check(cache.hasAll(b.manifest) && !cache.hasAll(a.manifest), "prune keeps B's files and drops A's alone");
        int stillA = 0;
        for (const ManifestFile& f : a.manifest.files) stillA += exists(cache.pathFor(f.sha256)) ? 1 : 0;
        check(stillA == 1, "of A's four files only the one B shares (the DLSS file) remains");
        cache.prune({});
        check(names(root).size() == 1, "pruning with nothing kept empties the cache of cached files");
    }

    // A leftover temporary is removed at the start of a fill.
    {
        const std::wstring root = P(fresh("cache2"), L"payload");
        createDirectories(root);
        writeAll(P(root, L"asset-1.tmp"), "half a download");
        writeAll(P(root, L"file-abc.tmp"), "half a file");
        PayloadCache cache(root);
        log.clear();
        check(cache.ensureFiles(a.manifest, serveFrom(a, &log), &err), "a fill over leftovers works: " + err);
        check(onlyHashNames(root, 4), "the leftover temporaries are gone");
    }

    // A tampered asset is refused before its zip is opened.
    {
        const std::wstring root = P(fresh("cache3"), L"payload");
        PayloadCache cache(root);
        log.clear();
        // One byte inside the compressed data: the zip itself would still open.
        Tamper flip = [](const std::string& name, std::string* bytes) {
            if (name.find("core") != std::string::npos) (*bytes)[60] ^= 1;
        };
        std::vector<std::string> fetched;
        check(!cache.ensureFiles(a.manifest, serveFrom(a, &log, flip), &err, &fetched), "a tampered asset fails the fill");
        check(contains(err, "hash") && !contains(err, "checksum") && !contains(err, "invalid"), "it is refused on the asset's hash, before the zip is read: " + err);
        check(names(root).empty(), "nothing is left in the cache, not even a temporary");

        // Same for a wrong size, even with a matching start.
        log.clear();
        Tamper cut = [](const std::string& name, std::string* bytes) {
            if (name.find("dlss") != std::string::npos) bytes->resize(bytes->size() - 3);
        };
        check(!cache.ensureFiles(a.manifest, serveFrom(a, &log, cut), &err) && contains(err, "size"), "a truncated asset is refused on its size: " + err);
        // The core zip came first and was fine: its files are whole, and no partial file exists.
        const auto left = names(root);
        bool allWhole = true;
        for (const std::string& n : left) allWhole = allWhole && isLowerHex(n, 64) && sha256File(P(root, n)) == n;
        check(allWhole && left.size() == 3, "after a failure on the second asset, only whole verified files remain (the first asset's three)");
        // And the next honest fill completes it without refetching what is cached.
        log.clear();
        check(cache.ensureFiles(a.manifest, serveFrom(a, &log), &err) && log.size() == 1 && cache.hasAll(a.manifest), "a later honest fill fetches only the missing asset: " + err);
    }

    // A file inside a good zip that does not match the manifest.
    {
        const std::wstring root = P(fresh("cache4"), L"payload");
        PayloadCache cache(root);
        Manifest lie = a.manifest;
        lie.files[1].sha256 = std::string(64, 'e');
        log.clear();
        check(!cache.ensureFiles(lie, serveFrom(a, &log), &err) && contains(err, lie.files[1].path), "a member that does not match its listed hash fails: " + err);
        check(!exists(cache.pathFor(std::string(64, 'e'))), "nothing is stored under the hash the manifest wrongly promised");
        bool noTemp = true;
        for (const std::string& n : names(root)) noTemp = noTemp && n.size() >= 4 && n.compare(n.size() - 4, 4, ".tmp") != 0;
        check(noTemp, "no temporary file remains");
        Manifest wrongPath = a.manifest;
        wrongPath.files[0].path = "no/such/entry.dll";
        PayloadCache second(P(fresh("cache4b"), L"payload"));
        check(!second.ensureFiles(wrongPath, serveFrom(a, &log), &err) && contains(err, "no entry"), "a manifest path the zip lacks fails: " + err);
        Manifest wrongSize = a.manifest;
        wrongSize.files[0].size += 1;
        PayloadCache third(P(fresh("cache4c"), L"payload"));
        check(!third.ensureFiles(wrongSize, serveFrom(a, &log), &err) && contains(err, "size"), "a manifest size the zip disagrees with fails: " + err);
    }

    // A fetcher that fails leaves nothing behind.
    {
        const std::wstring root = P(fresh("cache5"), L"payload");
        PayloadCache cache(root);
        const AssetFetcher failing = [](const ManifestAsset&, const std::wstring& dest, std::string* error) {
            writeAll(dest, "half");
            *error = "the network went away";
            return false;
        };
        check(!cache.ensureFiles(a.manifest, failing, &err) && contains(err, "network"), "a failing fetch fails the fill with its reason: " + err);
        check(names(root).empty(), "a failed fetch leaves no file");
    }
}

// ---- launcher.ini ---------------------------------------------------------------------

// Stand-ins for describeDir and eliteExeIsLegacy: a folder is a game when its path says Game or Legacy, one
// that says Launcher describes into the Game folder beside it, and Legacy in the path makes it legacy.
bool fakeDescribe(const std::wstring& dir, const std::wstring& source, GameInstall* out) {
    const size_t launcher = dir.find(L"Launcher");
    if (launcher != std::wstring::npos) {
        out->dir = dir.substr(0, launcher) + L"Game";
    } else if (dir.find(L"Game") != std::wstring::npos || dir.find(L"Legacy") != std::wstring::npos) {
        out->dir = dir;
    } else {
        return false;
    }
    out->source = source;
    return true;
}
bool fakeIsLegacy(const std::wstring& exe) { return exe.find(L"Legacy") != std::wstring::npos; }

void testRememberedChoice() {
    section("remembered install");
    std::vector<GameInstall> installs(2);
    installs[0].dir = L"C:\\Steam\\Game";
    installs[0].source = L"Steam";
    installs[1].dir = L"D:\\Frontier\\Game";
    installs[1].source = L"Frontier launcher";
    GameInstall restored;
    check(rememberedInstallChoice(installs, L"", fakeDescribe, fakeIsLegacy, &restored) == kNoRememberedInstall, "nothing remembered: no choice");
    check(rememberedInstallChoice(installs, L"d:/frontier/game/", fakeDescribe, fakeIsLegacy, &restored) == 1,
          "a listed install is chosen, whatever the case or separators");
    restored = GameInstall();
    check(rememberedInstallChoice(installs, L"E:\\Browsed\\Game", fakeDescribe, fakeIsLegacy, &restored) == 2 && restored.dir == L"E:\\Browsed\\Game" &&
              restored.source == L"Folder you chose",
          "a browsed folder that still holds a game comes back as a new entry, labelled as Browse labels it");
    check(rememberedInstallChoice(installs, L"E:\\Browsed\\Legacy", fakeDescribe, fakeIsLegacy, &restored) == kNoRememberedInstall,
          "a browsed folder holding the legacy game does not come back");
    check(rememberedInstallChoice(installs, L"E:\\Gone\\Nothing", fakeDescribe, fakeIsLegacy, &restored) == kNoRememberedInstall,
          "nor one that holds no game any more");
    check(rememberedInstallChoice(installs, L"D:\\Frontier\\Launcher", fakeDescribe, fakeIsLegacy, &restored) == 1,
          "a folder that describes into a listed install is that install, not a second entry");
    restored = GameInstall();
    check(rememberedInstallChoice({}, L"E:\\Browsed\\Game", fakeDescribe, fakeIsLegacy, &restored) == 0 && restored.dir == L"E:\\Browsed\\Game",
          "with nothing found by the scan, a browsed game is still restored");
    check(std::string(onlyLegacyInstallsText()).find("Odyssey only") != std::string::npos,
          "the scan's legacy-only line says what the planner says: Odyssey only");
}

void testState() {
    section("state");
    const std::wstring dir = fresh("state");
    const std::wstring path = P(dir, L"launcher.ini");
    LauncherState s;
    std::string err;
    check(s.load(path, &err) && s.channel() == "stable" && s.currentManifest().empty() && s.highestIssued() == 0, "a missing file is an empty state");
    s.setChannel("rc");
    s.setCurrentManifest(std::string(64, 'a'));
    s.raiseHighestIssued(1794000100);
    s.raiseHighestIssued(1794000000);
    check(s.highestIssued() == 1794000100, "highest_issued is never lowered");
    s.setMode(L"C:\\Games\\Elite", "flat");
    check(s.save(&err), "saving works: " + err);
    LauncherState t;
    check(t.load(path, &err) && t.channel() == "rc" && t.currentManifest() == std::string(64, 'a') && t.highestIssued() == 1794000100,
          "the keys round-trip");
    check(t.mode(L"C:\\Games\\Elite") == "flat" && t.mode(L"c:/games/elite/") == "flat" && t.mode(L"C:\\GAMES\\ELITE\\\\") == "flat",
          "a mode is found by folder, whatever the case or separators");
    check(t.mode(L"C:\\Games\\Other").empty(), "another folder has no mode");
    check(LauncherState::modeKey(L"C:\\Games\\Elite") == "mode.3d6b05c4d8ea02f1", "the mode key is the first 16 hex of the SHA-256 of the lower-cased folder");

    // last_install: the folder Play was last pressed for, kept as a path and matched as the mode keys are.
    {
        const std::wstring lastPath = P(fresh("state-last"), L"launcher.ini");
        LauncherState a;
        check(a.load(lastPath, &err) && a.lastInstall().empty(), "no install is remembered at first");
        const std::wstring folder = L"D:\\Spiele\\\x00c9lite \x5b89\\Products\\elite-dangerous-odyssey-64";
        a.setLastInstall(folder);
        check(a.save(&err), "saving last_install works: " + err);
        LauncherState b;
        check(b.load(lastPath, &err) && b.lastInstall() == folder, "last_install round-trips, non-ASCII included");
        const std::vector<std::wstring> folders = {L"C:\\Steam\\Products\\elite-dangerous-odyssey-64",
                                                   L"c:/users/me/appdata/local/frontier_developments/products/elite-dangerous-odyssey-64/"};
        check(rememberedInstallIndex(folders, L"C:\\Users\\Me\\AppData\\Local\\Frontier_Developments\\Products\\elite-dangerous-odyssey-64") == 1,
              "the remembered install is found in the list whatever the case or separators");
        check(rememberedInstallIndex(folders, L"C:\\Steam\\Products") == folders.size(), "a folder not in the list is not found");
        check(rememberedInstallIndex(folders, L"") == folders.size(), "nothing remembered finds nothing");
        check(rememberedInstallIndex({}, L"C:\\Steam") == 0, "an empty list finds nothing");
        check(!LauncherState::sameInstall(L"", L""), "two empty paths are not the same install");
    }

    // direct_launch: off unless the file says exactly "on".
    check(!t.directLaunch(), "direct launch is off when the key is missing");
    t.setDirectLaunch(true);
    check(t.directLaunch() && t.get("direct_launch") == "on", "setDirectLaunch(true) writes on");
    check(t.save(&err), "and saves: " + err);
    LauncherState direct;
    check(direct.load(path, &err) && direct.directLaunch() && direct.channel() == "rc", "on survives a reload, beside the other keys");
    direct.setDirectLaunch(false);
    check(!direct.directLaunch() && direct.get("direct_launch") == "off", "setDirectLaunch(false) writes off");

    // close_after_start: off unless the file says exactly "on", and it survives a reload beside direct_launch.
    check(!direct.closeAfterStart(), "close-after-start is off when the key is missing");
    direct.setCloseAfterStart(true);
    check(direct.closeAfterStart() && direct.get("close_after_start") == "on", "setCloseAfterStart(true) writes on");
    check(direct.save(&err), "and saves: " + err);
    LauncherState closing;
    check(closing.load(path, &err) && closing.closeAfterStart() && !closing.directLaunch(),
          "on survives a reload, and does not change direct_launch");
    closing.setCloseAfterStart(false);
    check(!closing.closeAfterStart() && closing.get("close_after_start") == "off", "setCloseAfterStart(false) writes off");
    int notOn = 0;
    for (const char* value : {"", "off", "ON", "On", "yes", "true", "1", " on", "on "}) {
        direct.set("direct_launch", value);
        notOn += direct.directLaunch() ? 0 : 1;
    }
    check(notOn == 9, "anything but on is off (" + std::to_string(notOn) + " of 9 values)");

    // Unknown lines survive, in place.
    check(writeAll(path, "# kept comment\nfuture_key=7\nchannel=stable\nweird line\nhighest_issued=5\n"), "the rig writes a hand-made file");
    LauncherState u;
    check(u.load(path, &err), "it loads");
    u.set("channel", "rc");
    u.raiseHighestIssued(9);
    u.set("new_key", "1");
    check(u.save(&err), "it saves");
    check(readAll(path) == "# kept comment\nfuture_key=7\nchannel=rc\nweird line\nhighest_issued=9\nnew_key=1\n", "unknown lines are preserved in place and new keys are appended: " + readAll(path));
    check(!contains(readAll(path), "\r"), "the file is written with plain line feeds");
    bool noTemp = true;
    for (const std::string& n : names(dir)) noTemp = noTemp && n == "launcher.ini";
    check(noTemp, "the atomic write left no temporary beside the file");
    LauncherState v;
    v.load(path, &err);
    v.set("channel", "nonsense");
    check(v.channel() == "stable", "an unknown channel reads as stable");
    v.setCurrentManifest("not-a-hash");
    check(v.currentManifest().empty(), "a malformed manifest hash reads as none");
    v.set("highest_issued", "12x");
    check(v.highestIssued() == 0, "a malformed highest_issued reads as zero");
    v.set("channel", "rc\nevil=1");
    check(v.get("evil").empty(), "a value cannot start a new line");
    LauncherState w;
    check(!w.load(dir, &err), "a path that is a folder does not load as a state file");
}

// ---- the scripted GitHub -----------------------------------------------------------------

struct Reply {
    bool transportOk = true;
    int status = 200;
    std::string body;
    std::string etag;
    std::string error;
};

class ScriptedHttp : public HttpClient {
public:
    std::map<std::string, Reply> replies;
    std::vector<HttpRequest> requests;

    HttpResponse get(const HttpRequest& request) override {
        requests.push_back(request);
        Reply reply;
        const auto found = replies.find(request.url);
        if (found != replies.end()) reply = found->second;
        else reply.status = 404;
        HttpResponse out;
        out.transportOk = reply.transportOk;
        out.status = reply.status;
        out.error = reply.error;
        out.etag = reply.etag;
        if (!reply.transportOk) return out;
        if (!reply.etag.empty() && reply.status == 200) {
            for (const auto& h : request.headers) {
                if (h.first == "If-None-Match" && h.second == reply.etag) out.status = 304;
            }
        }
        if (out.status != 200) return out;
        if (request.maxBytes && reply.body.size() > request.maxBytes) {
            out.transportOk = false;
            out.error = "the reply is larger than allowed";
            return out;
        }
        if (!request.toFile.empty()) {
            if (!writeAll(request.toFile, reply.body)) {
                out.transportOk = false;
                out.error = "cannot write";
            }
            if (request.progress) request.progress(reply.body.size(), reply.body.size());
        } else {
            out.body = reply.body;
        }
        out.bytes = reply.body.size();
        return out;
    }

    int count(const std::string& part) const {
        int n = 0;
        for (const auto& r : requests) n += contains(r.url, part) ? 1 : 0;
        return n;
    }
    bool sentHeader(size_t index, const std::string& name, const std::string& value) const {
        for (const auto& h : requests[index].headers) if (h.first == name && h.second == value) return true;
        return false;
    }
    bool hasHeader(size_t index, const std::string& name) const {
        for (const auto& h : requests[index].headers) if (h.first == name) return true;
        return false;
    }
};

const char* kApi = "https://api.example.invalid/repos/p";
const char* kDownloads = "https://dl.example.invalid/";

std::string q(const std::string& s) { return "\"" + s + "\""; }

struct ApiOptions {
    bool includeSig = true;
    bool digests = true;
    std::string tag;       // empty: the release's own tag
    bool draft = false;
    std::string odd;       // a digest string to use instead of "sha256:<hex>"
    bool onlyManifestAssets = false;
};

std::string releaseTag(const Rel& r) { return "v" + r.manifest.version; }

std::string releaseJson(const Rel& r, const ApiOptions& o = ApiOptions()) {
    std::string assets;
    auto add = [&](const std::string& name, const std::string& bytes, bool digest) {
        if (!assets.empty()) assets += ",";
        assets += "{\"name\":" + q(name) + ",\"browser_download_url\":" + q(kDownloads + r.name + "/" + name) +
                  ",\"size\":" + std::to_string(bytes.size());
        if (o.digests && digest) assets += ",\"digest\":" + q(o.odd.empty() ? "sha256:" + sha(bytes) : o.odd);
        else if (o.digests) assets += ",\"digest\":null";
        assets += "}";
    };
    add("ed-up-manifest-v3.json", r.manifestBytes, true);
    if (o.includeSig) add("ed-up-manifest-v3.json.sig", r.sigText, true);
    if (!o.onlyManifestAssets) {
        for (const ManifestAsset& a : r.manifest.assets) add(a.name, readAll(P(r.dir, a.name)), false);
        if (r.manifest.hasLauncher) add("ed-up-launcher.exe", readAll(P(r.dir, L"ed-up-launcher.exe")), false);
    }
    return "{\"url\":\"https://api.example.invalid/x\",\"tag_name\":" + q(o.tag.empty() ? releaseTag(r) : o.tag) +
           ",\"draft\":" + (o.draft ? "true" : "false") + ",\"prerelease\":false,\"body\":\"notes \\u00e9\",\"assets\":[" + assets + "]}";
}

void serveRelease(ScriptedHttp* http, const Rel& r) {
    WIN32_FIND_DATAW find;
    HANDLE h = FindFirstFileW(P(r.dir, L"*").c_str(), &find);
    if (h == INVALID_HANDLE_VALUE) return;
    do {
        if (find.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
        Reply reply;
        reply.body = readAll(P(r.dir, find.cFileName));
        http->replies[kDownloads + r.name + "/" + narrowUtf8(find.cFileName)] = reply;
    } while (FindNextFileW(h, &find));
    FindClose(h);
}

UpdaterSettings settingsFor(const std::wstring& base) {
    UpdaterSettings s;
    s.launcherDir = P(base, L"launcher");
    s.cacheDir = P(base, L"payload");
    s.apiBase = kApi;
    s.keys = g_testKeys;
    s.launcherVersion = "0.1.0";
    s.launcherSha256 = std::string(64, '1');
    s.channel = "stable";
    return s;
}

std::string latestUrl() { return std::string(kApi) + "/releases/latest"; }
std::string listUrl() { return std::string(kApi) + "/releases?per_page=20"; }

Reply ok(const std::string& body, const std::string& etag = std::string()) {
    Reply r;
    r.body = body;
    r.etag = etag;
    return r;
}

Reply failing(int status) {
    Reply r;
    r.status = status;
    return r;
}

bool adopt(Updater* u, const UpdateCheck& c, std::string* err) {
    return u->downloadUpdate(c, nullptr, nullptr, err) && u->commitManifest(c, err);
}

void testUpdater() {
    section("updater");
    const Rel a = loadRel("relA"), b = loadRel("relB"), old = loadRel("relOld"), relC = loadRel("relC"), relD = loadRel("relD"),
              schema4 = loadRel("relSchema4", false);
    std::string err;

    // A first check, a download, an adoption, and an up-to-date answer that costs one request.
    {
        const std::wstring base = fresh("up1");
        ScriptedHttp http;
        http.replies[latestUrl()] = ok(releaseJson(a), "\"etag-A\"");
        serveRelease(&http, a);
        Updater up(http, settingsFor(base));
        const UpdateCheck c = up.check();
        check(c.outcome == UpdateOutcome::Available, "release A is offered: " + c.message);
        check(c.signatureVerified && c.tag == "v1.0.0" && c.manifest.version == "1.0.0" && c.manifestSha256 == sha(a.manifestBytes), "the check carries the verified manifest");
        check(contains(c.message, "1.0.0") && !c.launcherNeedsUpdate, "the message names the version; A has no launcher entry");
        check(http.requests.size() == 3 && http.requests[0].url == latestUrl(), "the check made the API request and fetched the manifest and signature, nothing more");
        check(http.sentHeader(0, "Accept", "application/vnd.github+json") && http.sentHeader(0, "X-GitHub-Api-Version", "2022-11-28") && !http.hasHeader(0, "If-None-Match"),
              "the first request carries the GitHub headers and no If-None-Match");
        check(!exists(P(settingsFor(base).cacheDir, L"x")) && names(settingsFor(base).cacheDir).empty(), "checking downloaded no payload file");
        check(http.requests[1].maxBytes == (1u << 20) && http.requests[2].maxBytes == (1u << 20), "the manifest and signature are capped at 1 MB each");

        std::string progressNames;
        check(up.downloadUpdate(c, nullptr, [&](const std::string& name, unsigned long long got, unsigned long long) { progressNames += name + (got ? "+" : "0") + ";"; }, &err),
              "the download fills the cache: " + err);
        check(contains(progressNames, "ed-up-core-1.0.0.zip"), "progress names the asset being fetched");
        check(http.count("ed-up-core-1.0.0.zip") == 1 && http.count("ed-up-dlss") == 1, "each missing asset was fetched once");
        LauncherState before;
        before.load(P(settingsFor(base).launcherDir, L"launcher.ini"), &err);
        check(before.currentManifest().empty() && before.highestIssued() == 0, "downloading adopts nothing");
        check(up.commitManifest(c, &err), "the commit succeeds: " + err);
        LauncherState after;
        after.load(P(settingsFor(base).launcherDir, L"launcher.ini"), &err);
        check(after.currentManifest() == c.manifestSha256 && after.highestIssued() == 1794000000, "the commit records current_manifest and highest_issued");
        check(exists(P(P(settingsFor(base).launcherDir, L"manifests"), widenUtf8(c.manifestSha256) + L".json")) &&
                  exists(P(P(settingsFor(base).launcherDir, L"manifests"), widenUtf8(c.manifestSha256) + L".sig")),
              "the manifest and its signature are stored under the manifest's hash");

        const size_t before2 = http.requests.size();
        const UpdateCheck again = up.check();
        check(again.outcome == UpdateOutcome::UpToDate, "the same digest is up to date: " + again.message);
        check(http.requests.size() == before2 + 1, "up to date cost one API request and no download");
        check(http.sentHeader(before2, "If-None-Match", "\"etag-A\""), "the stored ETag was sent as If-None-Match");

        // A reply without a digest is downloaded and still recognised as the adopted one.
        ScriptedHttp bare;
        bare.replies[latestUrl()] = ok(releaseJson(a, [] { ApiOptions o; o.digests = false; return o; }()));
        serveRelease(&bare, a);
        Updater up2(bare, settingsFor(base));
        const UpdateCheck noDigest = up2.check();
        check(noDigest.outcome == UpdateOutcome::UpToDate && bare.count("ed-up-manifest-v3.json") == 2, "with no digest listed the manifest is downloaded and found to be the adopted one: " + noDigest.message);
        ScriptedHttp odd;
        odd.replies[latestUrl()] = ok(releaseJson(a, [] { ApiOptions o; o.odd = "md5:00ff"; return o; }()));
        serveRelease(&odd, a);
        Updater up3(odd, settingsFor(base));
        check(up3.check().outcome == UpdateOutcome::UpToDate && odd.count("ed-up-manifest-v3.json") == 2, "an odd digest means download anyway");
    }
    // 304 with a pending update, and 304 with nothing stored.
    {
        const std::wstring base = fresh("up2");
        ScriptedHttp http;
        http.replies[latestUrl()] = ok(releaseJson(a), "\"etag-A\"");
        serveRelease(&http, a);
        Updater up(http, settingsFor(base));
        check(up.check().outcome == UpdateOutcome::Available, "first check offers A");
        const size_t n = http.requests.size();
        const UpdateCheck second = up.check();
        check(http.sentHeader(n, "If-None-Match", "\"etag-A\""), "the second check sent the stored ETag");
        check(second.outcome == UpdateOutcome::Available && second.tag == "v1.0.0", "a 304 reuses the stored reply, so an update seen but not installed is still offered: " + second.message);
        check(exists(P(settingsFor(base).launcherDir, L"api-stable.cache")), "the reply is stored in the launcher folder");

        ScriptedHttp lone;
        lone.replies[latestUrl()] = failing(304);
        Updater up2(lone, settingsFor(fresh("up2b")));
        const UpdateCheck c = up2.check();
        check(c.outcome == UpdateOutcome::Skipped, "a 304 with no stored reply is skipped: " + c.message);
    }
    // Statuses and transport failures never block.
    for (int status : {403, 429, 500, 502, 503, 404, 418}) {
        ScriptedHttp http;
        http.replies[latestUrl()] = failing(status);
        const std::wstring base = fresh("up3");
        Updater up(http, settingsFor(base));
        const UpdateCheck c = up.check();
        check(c.outcome == UpdateOutcome::Skipped && contains(c.message, std::to_string(status)), "status " + std::to_string(status) + " is skipped: " + c.message);
        check(!exists(P(settingsFor(base).launcherDir, L"launcher.ini")) && http.requests.size() == 1, "a skipped check writes no state and asks nothing more");
    }
    {
        ScriptedHttp http;
        Reply r;
        r.transportOk = false;
        r.error = "no route";
        http.replies[latestUrl()] = r;
        Updater up(http, settingsFor(fresh("up4")));
        const UpdateCheck c = up.check();
        check(c.outcome == UpdateOutcome::Skipped && contains(c.message, "no route"), "a transport failure is skipped: " + c.message);
        ScriptedHttp junk;
        junk.replies[latestUrl()] = ok("<html>not json</html>");
        Updater up2(junk, settingsFor(fresh("up4b")));
        check(up2.check().outcome == UpdateOutcome::Skipped, "a reply that is not JSON is skipped");
        ScriptedHttp wrongShape;
        wrongShape.replies[latestUrl()] = ok("[]");
        Updater up3(wrongShape, settingsFor(fresh("up4c")));
        check(up3.check().outcome == UpdateOutcome::Skipped, "a list where a release was expected is skipped");
    }
    // A release without the signed manifest is not offered; a broken one is refused.
    {
        ScriptedHttp http;
        http.replies[latestUrl()] = ok(releaseJson(a, [] { ApiOptions o; o.includeSig = false; return o; }()));
        serveRelease(&http, a);
        Updater up(http, settingsFor(fresh("up5")));
        const UpdateCheck c = up.check();
        check(c.outcome == UpdateOutcome::UpToDate && http.count("ed-up-manifest") == 0, "a release with no .sig is not offered and nothing is downloaded: " + c.message);
        ScriptedHttp bare;
        bare.replies[latestUrl()] = ok("{\"tag_name\":\"v0.0.1\",\"assets\":[]}");
        Updater up2(bare, settingsFor(fresh("up5b")));
        check(up2.check().outcome == UpdateOutcome::UpToDate, "stable with no manifest assets is up to date");

        ScriptedHttp gone;
        gone.replies[latestUrl()] = ok(releaseJson(a));
        serveRelease(&gone, a);
        gone.replies[std::string(kDownloads) + "relA/ed-up-manifest-v3.json.sig"] = failing(404);
        Updater up3(gone, settingsFor(fresh("up5c")));
        check(up3.check().outcome == UpdateOutcome::Refused, "a .sig that is listed but cannot be fetched is refused");
        gone.replies[std::string(kDownloads) + "relA/ed-up-manifest-v3.json.sig"] = failing(503);
        check(up3.check().outcome == UpdateOutcome::Skipped, "a .sig that fails with a server error is skipped");

        // The manifest of A with the signature of B, and no digest to tell them apart, so the
        // signature alone has to catch it.
        ScriptedHttp badSig;
        badSig.replies[latestUrl()] = ok(releaseJson(a, [] { ApiOptions o; o.digests = false; return o; }()));
        serveRelease(&badSig, a);
        badSig.replies[std::string(kDownloads) + "relA/ed-up-manifest-v3.json.sig"] = ok(b.sigText);
        Updater up4(badSig, settingsFor(fresh("up5d")));
        const UpdateCheck c4 = up4.check();
        check(c4.outcome == UpdateOutcome::Refused, "a signature of another manifest is refused: " + c4.message);
        // A download that differs from GitHub's own listing is its cache serving an older copy after
        // a re-cut: seen on the first test release. Nothing is offered, and it is no verdict on the
        // release, so the next check looks again.
        ScriptedHttp staleSig;
        staleSig.replies[latestUrl()] = ok(releaseJson(a));
        serveRelease(&staleSig, a);
        staleSig.replies[std::string(kDownloads) + "relA/ed-up-manifest-v3.json.sig"] = ok(b.sigText);
        Updater upStaleSig(staleSig, settingsFor(fresh("up5s")));
        const UpdateCheck cStaleSig = upStaleSig.check();
        check(cStaleSig.outcome == UpdateOutcome::Skipped && contains(cStaleSig.message, "older copy of the signature"), "a stale signature skips the check: " + cStaleSig.message);
        ScriptedHttp swapped;
        swapped.replies[latestUrl()] = ok(releaseJson(a));
        serveRelease(&swapped, a);
        swapped.replies[std::string(kDownloads) + "relA/ed-up-manifest-v3.json"] = ok(b.manifestBytes);
        Updater up5(swapped, settingsFor(fresh("up5e")));
        const UpdateCheck c5 = up5.check();
        check(c5.outcome == UpdateOutcome::Skipped && contains(c5.message, "older copy of the manifest"), "a manifest that is not the one GitHub lists skips the check: " + c5.message);
        // Without a digest the signature alone refuses a flipped byte.
        std::string flipped = a.manifestBytes;
        flipped[flipped.find("1794000000") + 9] = '1';
        ScriptedHttp flippedHttp;
        flippedHttp.replies[latestUrl()] = ok(releaseJson(a, [] { ApiOptions o; o.digests = false; return o; }()));
        serveRelease(&flippedHttp, a);
        flippedHttp.replies[std::string(kDownloads) + "relA/ed-up-manifest-v3.json"] = ok(flipped);
        Updater up6(flippedHttp, settingsFor(fresh("up5f")));
        const UpdateCheck c6 = up6.check();
        check(c6.outcome == UpdateOutcome::Refused && contains(c6.message, "signature"), "a flipped manifest byte is refused on the signature: " + c6.message);
        check(c6.manifest.version.empty() && !c6.signatureVerified, "a refused check carries no manifest");
        // A manifest signed by someone else.
        ScriptedHttp stranger;
        stranger.replies[latestUrl()] = ok(releaseJson(a));
        serveRelease(&stranger, a);
        UpdaterSettings other = settingsFor(fresh("up5g"));
        const char* otherKeys[2] = {g_otherKey.c_str(), nullptr};
        other.keys = otherKeys;
        Updater up7(stranger, other);
        check(up7.check().outcome == UpdateOutcome::Refused, "a manifest signed by a key the exe does not carry is refused");
        UpdaterSettings production = settingsFor(fresh("up5h"));
        production.keys = nullptr;
        Updater up8(stranger, production);
        check(up8.check().outcome == UpdateOutcome::Refused, "with the embedded keys a test-signed release is refused");
    }
    // The tag must match the release it was fetched from.
    {
        ScriptedHttp http;
        ApiOptions o;
        o.tag = "v9.9.9";
        http.replies[latestUrl()] = ok(releaseJson(a, o));
        serveRelease(&http, a);
        Updater up(http, settingsFor(fresh("up6")));
        const UpdateCheck c = up.check();
        check(c.outcome == UpdateOutcome::Refused && contains(c.message, "tag"), "a manifest moved onto another release is refused: " + c.message);
    }
    // issued only goes up.
    {
        const std::wstring base = fresh("up7");
        ScriptedHttp http;
        http.replies[latestUrl()] = ok(releaseJson(b));
        serveRelease(&http, b);
        serveRelease(&http, old);
        serveRelease(&http, a);
        Updater up(http, settingsFor(base));
        const UpdateCheck cb = up.check();
        check(cb.outcome == UpdateOutcome::Available && adopt(&up, cb, &err), "B is offered and adopted: " + err);
        http.replies[latestUrl()] = ok(releaseJson(old));
        const UpdateCheck co = up.check();
        check(co.outcome == UpdateOutcome::UpToDate && contains(co.message, "older"), "an older verified manifest is ignored with a note: " + co.message);
        http.replies[latestUrl()] = ok(releaseJson(a));
        check(up.check().outcome == UpdateOutcome::UpToDate, "release A, issued before B, is ignored too");
        LauncherState s;
        s.load(P(settingsFor(base).launcherDir, L"launcher.ini"), &err);
        check(s.highestIssued() == 1794000100, "highest_issued still reads B's");
    }
    // The rc channel walks the list.
    {
        ScriptedHttp http;
        ApiOptions draft;
        draft.draft = true;
        const std::string noManifest = "{\"tag_name\":\"v2.0.0-rc.1\",\"draft\":false,\"assets\":[{\"name\":\"ed-up-launcher.exe\",\"browser_download_url\":\"https://dl.example.invalid/x\",\"size\":1}]}";
        // newest first: a draft that holds both assets, a release with none, then B, then A.
        http.replies[listUrl()] = ok("[" + releaseJson(relC, draft) + "," + noManifest + "," + releaseJson(b) + "," + releaseJson(a) + "]");
        serveRelease(&http, b);
        serveRelease(&http, a);
        UpdaterSettings s = settingsFor(fresh("up8"));
        s.channel = "rc";
        Updater up(http, s);
        const UpdateCheck c = up.check();
        check(c.outcome == UpdateOutcome::Available && c.tag == "v1.1.0", "rc takes the first non-draft release holding both assets, walking past one without: " + c.message);
        check(http.requests[0].url == listUrl() && http.count("relC") == 0, "rc asked for the release list and never touched the draft");
        check(c.launcherNeedsUpdate, "B carries a newer launcher");
        // Channel from launcher.ini when the settings leave it empty.
        const std::wstring base = fresh("up8b");
        createDirectories(settingsFor(base).launcherDir);
        writeAll(P(settingsFor(base).launcherDir, L"launcher.ini"), "channel=rc\n");
        UpdaterSettings fromState = settingsFor(base);
        fromState.channel.clear();
        ScriptedHttp http2;
        http2.replies[listUrl()] = ok("[" + noManifest + "]");
        Updater up2(http2, fromState);
        const UpdateCheck none = up2.check();
        check(none.outcome == UpdateOutcome::UpToDate && http2.requests[0].url == listUrl(), "with no release holding a manifest rc is up to date, and the channel came from launcher.ini: " + none.message);
        check(exists(P(fromState.launcherDir, L"api-rc.cache")) && !exists(P(fromState.launcherDir, L"api-stable.cache")), "each channel keeps its own reply cache");
    }
    // A release of a newer schema is refused before any download, whatever launcher is running.
    {
        ScriptedHttp http;
        serveRelease(&http, schema4);
        http.replies[latestUrl()] = ok(releaseJson(schema4));
        const UpdaterSettings settings = settingsFor(fresh("up9"));
        Updater up(http, settings);
        const UpdateCheck refused = up.check();
        check(refused.outcome == UpdateOutcome::Refused && refused.message == "This update needs a newer ED-UP launcher. Download the latest launcher from the releases page.",
              "a schema-4 release is refused with the update-the-launcher line: " + refused.message);
        check(refused.detail == "manifest schema 4, launcher reads 3", "and the detail names both schemas: " + refused.detail);
        check(http.count("ed-up-core") == 0 && http.count("ed-up-dlss") == 0 && http.count("ed-up-launcher.exe") == 0, "nothing was downloaded");
        check(!exists(settings.cacheDir) && !exists(P(settings.launcherDir, L"manifests")), "and nothing was written but the reply cache");
        std::string stateError;
        LauncherState st;
        st.load(P(settings.launcherDir, L"launcher.ini"), &stateError);
        check(st.currentManifest().empty() && st.highestIssued() == 0, "the refused release adopted nothing and raised no issued floor");
        UpdateCheck notOffered = refused;
        check(!up.downloadUpdate(notOffered, nullptr, nullptr, &err) && !up.commitManifest(notOffered, &err), "and it cannot be downloaded or committed");
        UpdaterSettings newer = settingsFor(fresh("up9b"));
        newer.launcherVersion = "9.9.9";
        Updater upNew(http, newer);
        check(upNew.check().outcome == UpdateOutcome::Refused, "a newer launcher version changes nothing: the schema is what it cannot read");
        serveRelease(&http, b);
        http.replies[latestUrl()] = ok(releaseJson(b));
        const std::string theirs = b.manifest.launcher.sha256;
        UpdaterSettings same = settingsFor(fresh("up9c"));
        same.launcherSha256 = theirs;
        Updater upSame(http, same);
        check(!upSame.check().launcherNeedsUpdate, "the same launcher digest needs no update");
        UpdaterSettings differ = settingsFor(fresh("up9d"));
        Updater upDiffer(http, differ);
        check(upDiffer.check().launcherNeedsUpdate, "a different digest with a higher version needs an update");
        UpdaterSettings higher = settingsFor(fresh("up9e"));
        higher.launcherVersion = "0.9.0";
        Updater upHigher(http, higher);
        const UpdateCheck lower = upHigher.check();
        check(lower.outcome == UpdateOutcome::Available && !lower.launcherNeedsUpdate, "a different digest with a lower version is not a launcher update");
        UpdaterSettings equal = settingsFor(fresh("up9f"));
        equal.launcherVersion = "0.4.0";
        Updater upEqual(http, equal);
        check(upEqual.check().launcherNeedsUpdate, "an equal version with a different digest is a launcher update");

        check(adopt(&upSame, upSame.check(), &err), "the release payload is already cached: " + err);
        UpdaterSettings olderCopy = same;
        olderCopy.launcherSha256 = std::string(64, '1');
        check(Updater(http, olderCopy).check().outcome == UpdateOutcome::UpToDate,
              "a native launcher with a different digest does not reoffer the adopted release");
        olderCopy.managedLinuxLauncher = true;
        Updater upOlderCopy(http, olderCopy);
        const UpdateCheck launcherOnly = upOlderCopy.check();
        check(launcherOnly.outcome == UpdateOutcome::Available && launcherOnly.launcherNeedsUpdate,
              "an older launcher is offered its replacement when the signed release is already cached");
        check(upSame.check().outcome == UpdateOutcome::UpToDate,
              "the matching launcher and cached payload are up to date");
    }
    // Commit needs the files; retention keeps three; offline load works; the payload follows.
    {
        const std::wstring base = fresh("up10");
        ScriptedHttp http;
        serveRelease(&http, a);
        http.replies[latestUrl()] = ok(releaseJson(a));
        UpdaterSettings s = settingsFor(base);
        s.launcherVersion = "0.5.0";
        Updater up(http, s);
        const UpdateCheck c = up.check();
        check(c.outcome == UpdateOutcome::Available, "A is offered");
        check(!up.commitManifest(c, &err) && contains(err, "cache"), "committing before the files are cached is refused: " + err);
        LauncherState st;
        st.load(P(s.launcherDir, L"launcher.ini"), &err);
        check(st.currentManifest().empty() && !exists(P(s.launcherDir, L"manifests")), "the refused commit stored nothing");
        UpdateCheck notAvailable;
        check(!up.downloadUpdate(notAvailable, nullptr, nullptr, &err) && !up.commitManifest(notAvailable, &err), "nothing downloads or commits without an offered update");

        const Rel* sequence[] = {&a, &b, &relC, &relD};
        std::string lastSha;
        for (const Rel* rel : sequence) {
            http.replies[latestUrl()] = ok(releaseJson(*rel));
            serveRelease(&http, *rel);
            const UpdateCheck step = up.check();
            check(step.outcome == UpdateOutcome::Available, "release " + rel->name + " is offered in turn: " + step.message);
            check(adopt(&up, step, &err), "release " + rel->name + " is adopted: " + err);
            lastSha = step.manifestSha256;
            Sleep(30);
        }
        const std::wstring manifests = P(s.launcherDir, L"manifests");
        int json = 0, sig = 0;
        for (const std::string& n : names(manifests)) {
            json += n.size() == 69 && n.compare(64, 5, ".json") == 0;
            sig += n.size() == 68 && n.compare(64, 4, ".sig") == 0;
        }
        check(json == 3 && sig == 3, "only the newest three manifests are kept");
        check(!exists(P(manifests, widenUtf8(sha(a.manifestBytes)) + L".json")) && exists(P(manifests, widenUtf8(sha(b.manifestBytes)) + L".json")),
              "the oldest was dropped and the next newest kept");
        PayloadCache cache(s.cacheDir);
        check(!cache.hasAll(a.manifest) && cache.hasAll(b.manifest) && cache.hasAll(relC.manifest) && cache.hasAll(relD.manifest), "the cache holds exactly what the kept manifests list");
        check(!exists(cache.pathFor(a.manifest.files[0].sha256)), "a file only the dropped manifest used is gone");

        // Offline: a client that fails everything.
        ScriptedHttp offline;
        Updater off(offline, s);
        Manifest loaded;
        std::vector<PayloadFile> files;
        check(off.loadCurrentManifest(&loaded, &files, &err), "the current manifest loads offline: " + err);
        check(offline.requests.empty(), "loading it made no request");
        check(loaded.version == "1.3.0" && files.size() == 4, "it is the last adopted manifest, with four files");
        for (const PayloadFile& f : files) check(exists(f.path) && sha256File(f.path) == f.sha256, "payload file " + f.id + " is cached and verified");
        // Damage: a changed stored manifest, a changed signature, a missing cache file.
        const std::wstring storedJson = P(manifests, widenUtf8(lastSha) + L".json");
        const std::string original = readAll(storedJson);
        std::string changed = original;
        changed[changed.find("1.3.0")] = '9';
        writeAll(storedJson, changed);
        check(!off.loadCurrentManifest(&loaded, &files, &err) && contains(err, "changed"), "a stored manifest that no longer matches its hash is refused: " + err);
        writeAll(storedJson, original);
        const std::wstring storedSig = P(manifests, widenUtf8(lastSha) + L".sig");
        const std::string origSig = readAll(storedSig);
        writeAll(storedSig, std::string(128, '0') + "\n");
        check(!off.loadCurrentManifest(&loaded, &files, &err) && contains(err, "signature"), "a stored signature that no longer verifies is refused: " + err);
        writeAll(storedSig, origSig);
        check(off.loadCurrentManifest(&loaded, &files, &err), "restored, it loads again: " + err);
        DeleteFileW(cache.pathFor(relD.manifest.files[0].sha256).c_str());
        check(!off.loadCurrentManifest(&loaded, &files, &err) && contains(err, "cache lacks"), "a missing cache file is named: " + err);
        std::vector<std::string> refetched;
        check(cache.ensureFiles(relD.manifest, serveFrom(relD, &refetched), &err) && refetched.size() == 1, "the cache repairs itself from the release: " + err);
        check(off.loadCurrentManifest(&loaded, &files, &err), "after the repair the current manifest loads again: " + err);
        // The hash is compared once, in usePayloadFiles: a same-size file with other bytes passes the
        // listing (size only) and is refused where the file is read.
        {
            const std::wstring victim = cache.pathFor(relD.manifest.files[0].sha256);
            const std::string good = readAll(victim);
            std::string bad = good;
            bad[0] = static_cast<char>(bad[0] ^ 1);
            writeAll(victim, bad);
            check(off.loadCurrentManifest(&loaded, &files, &err), "a same-size tampered cache file passes the size listing: " + err);
            check(!usePayloadFiles(loaded, files, &err) && contains(err, "hash"), "usePayloadFiles refuses the tampered cache file: " + err);
            check(!cache.hasVerified(relD.manifest.files[0].sha256, good.size()), "and the cache itself no longer calls it verified");
            writeAll(victim, good);
            check(off.loadCurrentManifest(&loaded, &files, &err), "the restored file lists again: " + err);
            // By path: the file name has to be the manifest's hash.
            Manifest byPath;
            std::vector<PayloadFile> byPathFiles;
            check(off.loadManifestFile(P(manifests, widenUtf8(lastSha) + L".json"), &byPath, &byPathFiles, &err) && byPath.version == "1.3.0" && byPathFiles.size() == 4,
                  "a stored manifest loads by its path: " + err);
            check(!off.loadManifestFile(P(manifests, L"renamed.json"), &byPath, &byPathFiles, &err) && contains(err, "not its hash"), "a manifest not named for its hash is refused: " + err);
        }
        check(usePayloadFiles(loaded, files, &err), "the payload switches to those files: " + err);
        const void* data = nullptr;
        size_t size = 0;
        check(payloadItem("graphics", &data, &size) && std::string(static_cast<const char*>(data), size) == "graphics four", "payloadItem now serves the cached graphics file");
        check(payloadInfo().version == loaded.build && payloadInfo().find("graphics") && payloadInfo().find("dlss") && payloadInfo().find("settings_vr"), "payloadInfo follows the manifest's build and files");
        resetPayloadFiles();

        const std::wstring emptyBase = fresh("up10b");
        Updater none(offline, settingsFor(emptyBase));
        check(!none.loadCurrentManifest(&loaded, &files, &err) && contains(err, "no update"), "with nothing adopted there is nothing to load: " + err);
    }
}

// ---- payload ---------------------------------------------------------------------------

const char* const kPayloadIds[] = {"graphics", "runtime", "settings_vr", "settings_flat", "dlss",
                                   "xess", "xess_license", "xess_third_party", "openxr_loader", "openxr_license"};

// A manifest of the files a payload test uses: ids from the packager's table, each with a target and a behaviour.
Manifest payloadManifest(const std::string& build, const std::vector<std::string>& ids) {
    Manifest m;
    m.version = "9.9.9";
    m.build = build;
    m.tag = "v9.9.9";
    m.issued = 1;
    m.assets.push_back({"test.zip", std::string(64, '0'), 1});
    for (const std::string& id : ids) {
        ManifestFile f;
        f.id = id;
        f.asset = "test.zip";
        f.path = id + ".bin";
        f.sha256 = std::string(64, '0');
        f.target.path = id + ".bin";
        f.existing = id == "graphics" ? ExistingMode::Chain : id == "runtime" ? ExistingMode::Runtime
                   : id.compare(0, 8, "settings") == 0 ? ExistingMode::Settings : ExistingMode::Replace;
        if (id == "settings_vr") f.when.profiles = kProfileVr;
        if (id == "settings_flat") f.when.profiles = kProfileFlat;
        m.files.push_back(f);
    }
    return m;
}

void testPayload() {
    section("payload");
    const std::wstring dir = fresh("payload");
    const PayloadInfo embedded = payloadInfo();
    const void* data = nullptr;
    size_t size = 0;
    check(!payloadItem("settings_vr", &data, &size) && embedded.files.empty(), "with no call made the rig's (resource-less) executable serves nothing, as before");
    const std::string baseVersion = embedded.version;
    const PayloadInfo* reference = &payloadInfo();

    auto make = [&](const wchar_t* leaf, const std::string& bytes) {
        const std::wstring path = P(dir, leaf);
        writeAll(path, bytes);
        return path;
    };
    const std::string graphics = "graphics bytes", ini = "[fix]\nx=1\n", ngx = "ngx bytes";
    std::string err;
    const Manifest first = payloadManifest("9.9.9", {"graphics", "settings_vr", "dlss", "runtime"});
    std::vector<PayloadFile> files = {{"graphics", make(L"g.bin", graphics), sha(graphics)},
                                      {"settings_vr", make(L"i.bin", ini), sha(ini)},
                                      {"dlss", make(L"n.bin", ngx), std::string()}};
    check(usePayloadFiles(first, files, &err), "mapped files are accepted: " + err);
    check(payloadItem("graphics", &data, &size) && std::string(static_cast<const char*>(data), size) == graphics, "payloadItem serves the mapped file under its manifest id");
    check(!payloadItem("runtime", &data, &size), "a manifest file with no bytes is not served from anywhere else");
    check(!payloadItem("bogus", &data, &size) && !payloadItem("d3d11", &data, &size) && !payloadItem("native_graphics", &data, &size), "an id the manifest does not list is not served");
    const PayloadInfo& info = payloadInfo();
    check(&info == reference, "payloadInfo hands back the same object, now updated");
    check(info.version == "9.9.9" && info.find("graphics") && info.find("graphics")->sha == sha(graphics) && info.find("settings_vr") && info.find("settings_vr")->text() == ini &&
              info.find("dlss") && info.find("dlss")->sha == sha(ngx),
          "payloadInfo follows the files: version, hashes and the settings text");
    check(info.files.size() == 3 && !info.find("runtime") && !info.find("graphics")->valid, "what is absent or not a valid native image reads absent or invalid");
    check(info.find("settings_vr")->file.existing == ExistingMode::Settings && info.find("settings_vr")->file.when.profiles == kProfileVr && info.find("graphics")->file.existing == ExistingMode::Chain,
          "each file keeps what the manifest says about it");

    // The pointer handed out earlier outlives a replacement.
    check(payloadItem("settings_vr", &data, &size), "the ini is served");
    const char* oldIni = static_cast<const char*>(data);
    const size_t oldIniSize = size;
    const std::string newIni = "[fix]\nx=2\n";
    const Manifest second = payloadManifest("9.9.10", {"settings_vr"});
    check(usePayloadFiles(second, {{"settings_vr", make(L"i2.bin", newIni), sha(newIni)}}, &err), "the payload can be replaced: " + err);
    check(std::string(oldIni, oldIniSize) == ini, "a pointer from before the replacement still reads the old bytes");
    check(payloadItem("settings_vr", &data, &size) && std::string(static_cast<const char*>(data), size) == newIni && payloadInfo().find("settings_vr")->text() == newIni && payloadInfo().version == "9.9.10",
          "after the replacement the new bytes and version are served");
    check(!payloadItem("graphics", &data, &size) && !payloadInfo().find("graphics"), "the replaced payload no longer has the old files");

    // Refusals change nothing.
    check(!usePayloadFiles(second, {{"settings_vr", make(L"i3.bin", "other"), sha(ini)}}, &err) && contains(err, "hash"), "a wrong hash is refused: " + err);
    check(!usePayloadFiles(second, {{"bogus", make(L"b.bin", "x"), std::string()}}, &err) && contains(err, "unknown"), "an id the manifest does not list is refused: " + err);
    const Manifest twin = payloadManifest("bad", {"graphics"});
    check(!usePayloadFiles(twin, {{"graphics", make(L"d1.bin", "x"), std::string()}, {"graphics", make(L"d2.bin", "y"), std::string()}}, &err) && contains(err, "twice"),
          "one id given twice is refused as a repeat: " + err);
    check(!usePayloadFiles(second, {{"settings_vr", P(dir, L"missing.bin"), std::string()}}, &err) && contains(err, "cannot be opened"), "a missing file is refused: " + err);
    check(!usePayloadFiles(second, {{"settings_vr", make(L"empty.bin", ""), std::string()}}, &err), "an empty file is refused");
    check(payloadInfo().version == "9.9.10" && payloadItem("settings_vr", &data, &size) && std::string(static_cast<const char*>(data), size) == newIni, "after the refusals the previous payload is intact");

    // Every id of the packager's table is accepted, and a file the launcher has never heard of too: the manifest is the vocabulary.
    std::vector<std::string> ids(std::begin(kPayloadIds), std::end(kPayloadIds));
    ids.push_back("extra_dll");
    const Manifest every = payloadManifest("all", ids);
    std::vector<PayloadFile> all;
    int index = 0;
    for (const std::string& id : ids) {
        const std::string bytes = "bytes of " + id;
        all.push_back({id, make((L"all" + std::to_wstring(index++) + L".bin").c_str(), bytes), sha(bytes)});
    }
    check(usePayloadFiles(every, all, &err), "every manifest file is accepted by the payload: " + err);
    for (const std::string& id : ids) {
        check(payloadItem(id, &data, &size) && std::string(static_cast<const char*>(data), size) == "bytes of " + id, "file " + id + " is served");
    }
    check(payloadInfo().files.size() == ids.size() && payloadInfo().find("extra_dll") && payloadInfo().find("xess_license") && payloadInfo().find("openxr_license") && payloadInfo().find("settings_flat"),
          "payloadInfo lists them all, in the manifest's order");

    // An update can stage the flat FG payload independently of the SR DLL.
    const char* fgIds[] = {"xess_fg", "xess_ll", "xess_license", "xess_third_party"};
    const char* fgTargets[] = {"libxess_fg.dll", "libxell.dll", "INTEL-XESS-LICENSE.txt", "INTEL-XESS-THIRD-PARTY.txt"};
    Manifest fgManifest = payloadManifest("xess-fg", {"graphics", "settings_flat"});
    fgManifest.files[0].target.path = "d3d11.dll";
    fgManifest.files[1].target.path = "edup-flat.ini";
    fgManifest.files[1].when.present = true;
    const std::string flatIni = "[fix]\r\ntemporal_aa = dlss\r\nxess_frame_generation = on\r\n";
    const Rel release = loadRel("relOpenXr");
    const auto gfx = std::find_if(release.manifest.files.begin(), release.manifest.files.end(),
                                  [](const ManifestFile& file) { return file.id == "graphics"; });
    ZipReader zip;
    std::vector<unsigned char> gfxBytes;
    const bool haveGraphics = gfx != release.manifest.files.end() &&
        zip.openFile(P(release.dir, gfx->asset), &err) && zip.extract(gfx->path, gfx->size, &gfxBytes, &err);
    check(haveGraphics, "the FG staging fixture has the release's valid graphics payload");
    const std::string fgGraphics(gfxBytes.begin(), gfxBytes.end());
    std::vector<PayloadFile> fgFiles = {{"graphics", make(L"fg-graphics.bin", fgGraphics), sha(fgGraphics)},
                                       {"settings_flat", make(L"fg-flat.ini", flatIni), sha(flatIni)}};
    for (size_t i = 0; i < std::size(fgIds); ++i) {
        ManifestFile f;
        f.id = fgIds[i];
        f.target.path = fgTargets[i];
        f.existing = ExistingMode::Owned;
        if (i < 2) {
            f.when.present = true;
            f.when.profiles = kProfileFlat;
        }
        fgManifest.files.push_back(f);
        const std::string bytes = std::string("payload for ") + fgIds[i];
        fgFiles.push_back({fgIds[i], make((L"fg-" + std::to_wstring(i) + L".bin").c_str(), bytes), sha(bytes)});
    }
    check(usePayloadFiles(fgManifest, fgFiles, &err), "the launcher accepts a mapped XeSS-FG payload with DLSS settings");
    Survey survey;
    survey.game.dir = fresh("xess-fg-target");
    survey.game.odyssey = true;
    survey.eliteKind = EliteExeKind::OdysseyQualified;
    Options flatOptions;
    flatOptions.scope = "flat";
    const Plan fgPlan = planInstall(survey, flatOptions, payloadInfo());
    check(!fgPlan.blocked && fgPlan.nextState.shaOf("xess_fg") == fgFiles[2].sha256 &&
          fgPlan.nextState.shaOf("xess_ll") == fgFiles[3].sha256 && fgPlan.nextState.shaOf("xess").empty(),
          "the launcher stages the XeSS-FG pair without an SR runtime" +
              (fgPlan.problems.empty() ? std::string() : ": " + fgPlan.problems.front()));

    // No files is the empty payload; reset returns to the executable's own.
    check(usePayloadFiles(payloadManifest("none", {"graphics"}), {}, &err), "an empty payload is allowed: " + err);
    check(!payloadItem("settings_vr", &data, &size) && payloadInfo().files.empty() && payloadInfo().version == "none", "an empty payload serves nothing and says its version");
    resetPayloadFiles();
    check(payloadInfo().version == baseVersion && payloadInfo().files.empty() && &payloadInfo() == reference, "reset returns to the embedded behaviour");
}

// ---- WinHttpClient against a loopback server ----------------------------------------------------

std::string requestHeader(const std::string& request, const std::string& name) {
    std::string lowerReq = request, lowerName = name;
    for (char& c : lowerReq) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    for (char& c : lowerName) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    const size_t at = lowerReq.find("\r\n" + lowerName + ":");
    if (at == std::string::npos) return std::string();
    size_t start = at + 2 + lowerName.size() + 1;
    while (start < request.size() && request[start] == ' ') ++start;
    const size_t end = request.find("\r\n", start);
    return request.substr(start, end == std::string::npos ? std::string::npos : end - start);
}

class TestServer {
public:
    unsigned short port = 0;
    std::atomic<int> connections{0};
    std::atomic<bool> slowAborted{false};

    bool start() {
        WSADATA wsa;
        if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0) return false;
        listener_ = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
        if (listener_ == INVALID_SOCKET) return false;
        sockaddr_in addr = {};
        addr.sin_family = AF_INET;
        inet_pton(AF_INET, "127.0.0.1", &addr.sin_addr);
        addr.sin_port = 0;
        if (bind(listener_, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) != 0) return false;
        int len = sizeof(addr);
        if (getsockname(listener_, reinterpret_cast<sockaddr*>(&addr), &len) != 0) return false;
        port = ntohs(addr.sin_port);
        if (listen(listener_, 16) != 0) return false;
        thread_ = std::thread([this] { run(); });
        return true;
    }

    void shutdown() {
        stop_ = true;
        if (thread_.joinable()) thread_.join();
        if (listener_ != INVALID_SOCKET) closesocket(listener_);
        listener_ = INVALID_SOCKET;
        WSACleanup();
    }

    std::string url(const std::string& path) const { return "http://127.0.0.1:" + std::to_string(port) + path; }

    std::vector<std::string> requests() {
        std::lock_guard<std::mutex> lock(mutex_);
        return requests_;
    }

private:
    void run() {
        while (!stop_) {
            fd_set set;
            FD_ZERO(&set);
            FD_SET(listener_, &set);
            timeval wait = {0, 100000};
            if (select(0, &set, nullptr, nullptr, &wait) <= 0) continue;
            SOCKET s = accept(listener_, nullptr, nullptr);
            if (s == INVALID_SOCKET) continue;
            ++connections;
            DWORD timeout = 5000;
            setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&timeout), sizeof(timeout));
            handle(s);
            shutdown_(s);
        }
    }

    static void shutdown_(SOCKET s) {
        ::shutdown(s, SD_SEND);
        closesocket(s);
    }

    static bool sendAll(SOCKET s, const char* data, size_t size) {
        size_t done = 0;
        while (done < size) {
            const int n = send(s, data + done, static_cast<int>(std::min<size_t>(size - done, 1 << 20)), 0);
            if (n <= 0) return false;
            done += static_cast<size_t>(n);
        }
        return true;
    }

    static bool reply(SOCKET s, int status, const char* text, const std::string& headers, const std::string& body, bool withLength = true) {
        std::string head = "HTTP/1.1 " + std::to_string(status) + " " + text + "\r\n" + headers;
        if (withLength) head += "Content-Length: " + std::to_string(body.size()) + "\r\n";
        head += "Connection: close\r\n\r\n";
        return sendAll(s, head.data(), head.size()) && sendAll(s, body.data(), body.size());
    }

    void handle(SOCKET s) {
        std::string request;
        char buffer[4096];
        while (request.find("\r\n\r\n") == std::string::npos && request.size() < 16384) {
            const int n = recv(s, buffer, sizeof(buffer), 0);
            if (n <= 0) return;
            request.append(buffer, static_cast<size_t>(n));
        }
        {
            std::lock_guard<std::mutex> lock(mutex_);
            requests_.push_back(request);
        }
        const size_t sp1 = request.find(' ');
        const size_t sp2 = request.find(' ', sp1 + 1);
        std::string path = request.substr(sp1 + 1, sp2 - sp1 - 1);
        const size_t query = path.find('?');
        if (query != std::string::npos) path.erase(query);
        const std::string self = "http://127.0.0.1:" + std::to_string(port);

        if (path == "/ok") {
            if (requestHeader(request, "If-None-Match") == "\"v1\"") { reply(s, 304, "Not Modified", "ETag: \"v1\"\r\n", ""); return; }
            reply(s, 200, "OK", "ETag: \"v1\"\r\n", "hello");
        } else if (path == "/redir") {
            reply(s, 302, "Found", "Location: /ok\r\n", "");
        } else if (path == "/redir-rel") {
            reply(s, 302, "Found", "Location: ok\r\n", "");
        } else if (path == "/redir-abs") {
            reply(s, 301, "Moved", "Location: " + self + "/ok\r\n", "");
        } else if (path == "/redir-307") {
            reply(s, 307, "Temporary Redirect", "Location: /redir\r\n", "");
        } else if (path == "/redir-loop") {
            reply(s, 302, "Found", "Location: /redir-loop\r\n", "");
        } else if (path == "/redir-plain") {
            reply(s, 302, "Found", "Location: http://example.com/x\r\n", "");
        } else if (path == "/redir-localhost") {
            reply(s, 302, "Found", "Location: http://localhost:" + std::to_string(port) + "/ok\r\n", "");
        } else if (path == "/redir-none") {
            reply(s, 302, "Found", "", "");
        } else if (path == "/404") {
            reply(s, 404, "Not Found", "", "nothing here");
        } else if (path == "/big") {
            reply(s, 200, "OK", "", std::string(100000, 'x'));
        } else if (path == "/big-chunked") {
            reply(s, 200, "OK", "", std::string(100000, 'x'), false);
        } else if (path == "/short") {
            // Promises 5000 bytes, sends 100, and closes.
            std::string head = "HTTP/1.1 200 OK\r\nContent-Length: 5000\r\nConnection: close\r\n\r\n" + std::string(100, 'y');
            sendAll(s, head.data(), head.size());
        } else if (path == "/file") {
            std::string body(300000, '\0');
            for (size_t i = 0; i < body.size(); ++i) body[i] = static_cast<char>('a' + (i * 7) % 26);
            reply(s, 200, "OK", "", body);
        } else if (path == "/slow") {
            const std::string head = "HTTP/1.1 200 OK\r\nContent-Length: 4194304\r\nConnection: close\r\n\r\n";
            if (!sendAll(s, head.data(), head.size())) { slowAborted = true; return; }
            const std::string chunk(65536, 's');
            for (int i = 0; i < 64; ++i) {
                if (!sendAll(s, chunk.data(), chunk.size())) { slowAborted = true; return; }
                Sleep(20);
            }
        } else if (path == "/echo") {
            reply(s, 200, "OK", "", request);
        } else if (path == "/1.1/server/time") {
            reply(s, 200, "OK", "", "{\"unixTimestamp\":1800000000}");
        } else if (path == "/3.0/user/steam/auth") {
            reply(s, 302, "Found", "Location: /echo\r\n", "");
        } else if (path == "/3.0/user/purchases") {
            reply(s, 307, "Temporary Redirect", "Location: /echo\r\n", "");
        } else if (path == "/3.0/user/frontier/auth") {
            reply(s, 302, "Found", "Location: /echo\r\n", "");
        } else {
            reply(s, 404, "Not Found", "", "");
        }
    }

    SOCKET listener_ = INVALID_SOCKET;
    std::thread thread_;
    std::atomic<bool> stop_{false};
    std::mutex mutex_;
    std::vector<std::string> requests_;
};

void testHttp() {
    section("http");
    // The address rules, without a network.
    std::string why;
    check(urlAllowed("https://api.github.com/x", false, &why), "https is allowed");
    check(!urlAllowed("http://api.github.com/x", false, &why) && contains(why, "plain http"), "plain http is refused: " + why);
    check(!urlAllowed("http://api.github.com/x", true, &why), "plain http to another host is refused even for the rig's client");
    check(!urlAllowed("http://127.0.0.1:80/x", false, &why), "loopback http is refused by the product's client");
    check(urlAllowed("http://127.0.0.1:8080/x", true, &why), "loopback http is allowed for the rig's client");
    check(!urlAllowed("http://127.0.0.2/x", true, &why) && !urlAllowed("http://localhost/x", true, &why) && !urlAllowed("http://127.0.0.1.evil.com/x", true, &why) &&
              !urlAllowed("http://127.0.0.1@evil.com/x", true, &why),
          "only the literal 127.0.0.1 counts as loopback");
    check(!urlAllowed("ftp://x/y", true, &why) && !urlAllowed("file:///c:/x", true, &why) && !urlAllowed("//x/y", true, &why) && !urlAllowed("", true, &why), "other schemes are refused");
    check(!urlAllowed("https://user:pw@host/x", false, &why) && !urlAllowed("https://host:99999/x", false, &why) && !urlAllowed("https://ho st/x", false, &why),
          "user information, a bad port and a space are refused");
    check(redirectAllowed("https://a.example/x", "https://b.example/y", false, &why), "https to https may be followed");
    check(!redirectAllowed("https://a.example/x", "http://127.0.0.1:1/y", true, &why) && contains(why, "https to http"), "https down to http is refused, even to loopback: " + why);
    check(redirectAllowed("http://127.0.0.1:1/x", "https://b.example/y", true, &why), "http up to https may be followed");
    check(!redirectAllowed("http://127.0.0.1:1/x", "http://b.example/y", true, &why), "a redirect to plain http elsewhere is refused");
    check(resolveLocation("https://h.example/a/b?c=1", "/z") == "https://h.example/z", "an absolute path resolves against the origin");
    check(resolveLocation("https://h.example/a/b?c=1", "z") == "https://h.example/a/z", "a relative path resolves against the directory");
    check(resolveLocation("https://h.example/a/b", "http://o.example/q") == "http://o.example/q", "an absolute address stands");
    check(resolveLocation("https://h.example:8443/a/b", "//o.example/q") == "https://o.example/q", "a scheme-relative address takes the scheme");
    check(resolveLocation("https://h.example/a/b", "?x=1") == "https://h.example/a/b?x=1", "a query-only location keeps the path");

    TestServer server;
    check(server.start(), "the loopback server starts");
    if (server.port == 0) return;
    WinHttpClient client(true, "9.8.7");

    HttpRequest r;
    r.url = server.url("/ok");
    HttpResponse resp = client.get(r);
    check(resp.transportOk && resp.status == 200 && resp.body == "hello" && resp.etag == "\"v1\"" && resp.bytes == 5, "a 200 returns its body and ETag");
    r.headers = {{"If-None-Match", "\"v1\""}};
    resp = client.get(r);
    check(resp.transportOk && resp.status == 304 && resp.body.empty(), "a matching If-None-Match gets a 304 with no body");
    r.headers.clear();
    r.url = server.url("/404");
    resp = client.get(r);
    check(resp.transportOk && resp.status == 404 && resp.body.empty(), "a 404 is a status, not a transport failure");

    // Redirects.
    for (const char* path : {"/redir", "/redir-rel", "/redir-abs", "/redir-307"}) {
        r.url = server.url(path);
        resp = client.get(r);
        check(resp.transportOk && resp.status == 200 && resp.body == "hello", std::string("redirect ") + path + " is followed");
    }
    r.url = server.url("/redir-loop");
    resp = client.get(r);
    check(!resp.transportOk && contains(resp.error, "too many redirects"), "a redirect loop stops: " + resp.error);
    r.url = server.url("/redir-none");
    resp = client.get(r);
    check(!resp.transportOk && contains(resp.error, "no place"), "a redirect with no Location fails: " + resp.error);
    const int beforePlain = server.connections;
    r.url = server.url("/redir-plain");
    resp = client.get(r);
    check(!resp.transportOk && contains(resp.error, "plain http"), "a redirect to a plain http address elsewhere is refused: " + resp.error);
    r.url = server.url("/redir-localhost");
    resp = client.get(r);
    check(!resp.transportOk && contains(resp.error, "plain http"), "a redirect to localhost (not 127.0.0.1) is refused: " + resp.error);
    check(server.connections == beforePlain + 2, "each refused redirect cost only the one request that carried it");

    // Plain http is refused before any socket opens.
    {
        WinHttpClient strict(false);
        const int connectionsBefore = server.connections;
        HttpRequest direct;
        direct.url = server.url("/ok");
        resp = strict.get(direct);
        check(!resp.transportOk && contains(resp.error, "plain http") && server.connections == connectionsBefore, "the product's client refuses http to the loopback listener without connecting: " + resp.error);
        direct.url = "http://127.0.0.2:" + std::to_string(server.port) + "/ok";
        resp = client.get(direct);
        check(!resp.transportOk && server.connections == connectionsBefore, "the rig's client refuses http to another loopback address without connecting");
        direct.url = "http://example.com/";
        resp = client.get(direct);
        check(!resp.transportOk && contains(resp.error, "plain http"), "the rig's client refuses plain http to another host");
        direct.url = "ftp://example.com/";
        check(!client.get(direct).transportOk, "other schemes are refused");
    }

    // Size caps.
    r.url = server.url("/big");
    r.maxBytes = 1000;
    resp = client.get(r);
    check(!resp.transportOk && contains(resp.error, "larger") && resp.body.empty(), "a Content-Length past the cap fails early: " + resp.error);
    r.url = server.url("/big-chunked");
    resp = client.get(r);
    check(!resp.transportOk && contains(resp.error, "larger") && resp.body.empty(), "a body with no length is cut off at the cap: " + resp.error);
    r.maxBytes = 100000;
    r.url = server.url("/big");
    resp = client.get(r);
    check(resp.transportOk && resp.body.size() == 100000, "a body exactly at the cap is accepted");
    r.maxBytes = 0;
    r.url = server.url("/short");
    resp = client.get(r);
    check(!resp.transportOk, "a reply cut short of its Content-Length fails");

    // To a file, with progress.
    const std::wstring dir = fresh("http");
    {
        HttpRequest f;
        f.url = server.url("/file");
        f.toFile = P(dir, L"download.bin");
        unsigned long long lastGot = 0, lastTotal = 0;
        int calls = 0;
        bool monotonic = true;
        f.progress = [&](unsigned long long got, unsigned long long total) {
            monotonic = monotonic && got >= lastGot;
            lastGot = got;
            lastTotal = total;
            ++calls;
        };
        resp = client.get(f);
        const std::string saved = readAll(f.toFile);
        check(resp.transportOk && resp.status == 200 && resp.body.empty() && saved.size() == 300000 && resp.bytes == 300000, "a download lands in its file");
        check(saved[0] == 'a' && saved[1] == 'h' && saved[299999] == static_cast<char>('a' + (299999 * 7) % 26), "the file's bytes are the server's");
        check(calls >= 2 && monotonic && lastGot == 300000 && lastTotal == 300000, "progress was reported, rising to the total");
        f.maxBytes = 1000;
        f.toFile = P(dir, L"capped.bin");
        resp = client.get(f);
        check(!resp.transportOk && !exists(f.toFile), "a download past its cap leaves no file");
        f.maxBytes = 0;
        f.url = server.url("/404");
        f.toFile = P(dir, L"never.bin");
        resp = client.get(f);
        check(resp.transportOk && resp.status == 404 && !exists(f.toFile), "a 404 creates no file");
    }

    // Cancel mid-body.
    {
        std::atomic<bool> cancel{false};
        HttpRequest s;
        s.url = server.url("/slow");
        s.cancel = &cancel;
        s.toFile = P(dir, L"slow.bin");
        s.progress = [&](unsigned long long got, unsigned long long) { if (got >= 65536) cancel = true; };
        const DWORD began = GetTickCount();
        resp = client.get(s);
        check(!resp.transportOk && resp.cancelled && contains(resp.error, "cancel"), "a cancel stops the download: " + resp.error);
        check(GetTickCount() - began < 10000 && !exists(s.toFile), "it stopped well before the body ended and removed the partial file");
        for (int i = 0; i < 100 && !server.slowAborted; ++i) Sleep(50);
        check(server.slowAborted, "the server saw the connection close before the body was done");
        std::atomic<bool> already{true};
        HttpRequest pre;
        pre.url = server.url("/ok");
        pre.cancel = &already;
        const int connectionsBefore = server.connections;
        resp = client.get(pre);
        check(!resp.transportOk && resp.cancelled && server.connections == connectionsBefore, "a flag already set cancels before connecting");
    }

    // What a request says about the machine: only the user agent and the headers asked for.
    {
        HttpRequest e;
        e.url = server.url("/echo");
        e.headers = {{"Accept", "application/vnd.github+json"}};
        resp = client.get(e);
        const std::string seen = resp.body;
        check(resp.transportOk && contains(seen, "GET /echo HTTP/1.1"), "the echo returns the request as the server saw it");
        check(requestHeader(seen, "User-Agent") == "ed-up-launcher/9.8.7", "the user agent is ed-up-launcher/<version>: " + requestHeader(seen, "User-Agent"));
        check(requestHeader(seen, "Accept") == "application/vnd.github+json", "the caller's header went out");
        check(!contains(seen, "Authorization") && !contains(seen, "Cookie") && !contains(seen, "Referer") && !contains(seen, "Proxy-"), "no credential, cookie or referer is sent");
        char computer[256] = {};
        DWORD cn = sizeof(computer);
        if (GetComputerNameA(computer, &cn) && cn >= 4) {
            std::string lowerSeen = seen, lowerName = computer;
            for (char& c : lowerSeen) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
            for (char& c : lowerName) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
            check(!contains(lowerSeen, lowerName), "the computer's name is not in the request");
        }
        char user[256] = {};
        DWORD un = sizeof(user);
        if (GetUserNameA(user, &un) && un >= 5) {
            std::string lowerSeen = seen, lowerUser = user;
            for (char& c : lowerSeen) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
            for (char& c : lowerUser) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
            check(!contains(lowerSeen, lowerUser.substr(0, un - 1)), "the user's name is not in the request");
        }
        WinHttpClient defaultAgent(true);
        resp = defaultAgent.get(e);
        check(requestHeader(resp.body, "User-Agent") == std::string("ed-up-launcher/") + EDUP_LAUNCHER_VERSION, "the default user agent carries the launcher's version");
    }

    // A request that asks not to follow redirects gets the redirect as its answer, with nothing else sent.
    {
        HttpRequest stay;
        stay.url = server.url("/redir");
        stay.headers = {{"Authorization", "bearer TOKEN-NOT-FOR-ELSEWHERE"}};
        stay.followRedirects = false;
        const size_t before = server.requests().size();
        resp = client.get(stay);
        check(resp.transportOk && resp.status == 302 && resp.body.empty(), "with followRedirects off a 302 is the answer, not a transport failure");
        check(server.requests().size() == before + 1, "and the Location was not requested: one request reached the server");
        for (const char* path : {"/redir-307", "/redir-abs", "/redir-plain"}) {
            stay.url = server.url(path);
            resp = client.get(stay);
            check(resp.transportOk && (resp.status == 307 || resp.status == 301 || resp.status == 302) && resp.body.empty(), std::string(path) + " is returned as it is, even to an address the redirect rules would refuse");
        }
        stay.followRedirects = true;
        stay.url = server.url("/redir");
        resp = client.get(stay);
        check(resp.transportOk && resp.status == 200 && resp.body == "hello", "and the default still follows");
    }

    // Frontier's calls through the real client: no redirect is followed, the user agent is honest, and the
    // wire shows what the rig's scripted replies assumed.
    {
        WinHttpClient wire(true, "9.8.7");
        FrontierApi api(wire, "http://127.0.0.1:" + std::to_string(server.port));
        const size_t before = server.requests().size();
        check(api.syncTime(), "the time call reaches the server and reads unixTimestamp");
        FrontierSession none;
        const ApiResult auth = api.steamAuth("0123456789abcdef", "AABB01", &none);
        check(auth.outcome == ApiOutcome::RegistrationRequired && auth.httpStatus == 302 && none.authToken.empty(), "a 302 to sign-in is registration required, with no tokens");
        FrontierSession held;
        held.authToken = "TOKEN-A";
        held.machineToken = "TOKEN-M";
        PurchaseList list;
        const ApiResult bought = api.purchases(held, &list);
        check(bought.outcome == ApiOutcome::LinkAvailable && bought.httpStatus == 307 && list.items.empty(), "a 307 on purchases is link available");
        const std::vector<std::string> seen = server.requests();
        check(seen.size() == before + 3, "three requests reached the server and no redirect target was fetched: " + std::to_string(seen.size() - before));
        if (seen.size() == before + 3) {
            const std::string& time = seen[before];
            const std::string& signIn = seen[before + 1];
            const std::string& purchases = seen[before + 2];
            check(time.find("GET /1.1/server/time HTTP/1.1") == 0, "the time request is a plain GET with no query");
            check(signIn.find("GET /3.0/user/steam/auth?steamTicket=AABB01&machineId=0123456789abcdef&fTime=") == 0, "the sign-in's query is steamTicket, machineId, fTime, in that order");
            check(requestHeader(signIn, "Authorization").empty() && !contains(signIn, "Authorization"), "the sign-in carries no Authorization header");
            check(requestHeader(purchases, "Authorization") == "bearer TOKEN-A", "purchases carries the bearer token: " + requestHeader(purchases, "Authorization"));
            for (const std::string* request : {&time, &signIn, &purchases})
                check(requestHeader(*request, "User-Agent") == "ed-up-launcher/9.8.7" && !contains(*request, "min-ed-launcher") && !contains(*request, "EDLaunch"), "the user agent is the launcher's own");
        }
        // A transport failure puts no address and no token in its message: these URLs carry tokens.
        FrontierApi down(wire, "http://127.0.0.1:1");
        FrontierSession tokens;
        const ApiResult failed = down.steamAuth("0123456789abcdef", "SENTINEL-TICKET-1f2e3d", &tokens);
        check(failed.outcome == ApiOutcome::Unavailable && !contains(failed.message, "127.0.0.1") && !contains(failed.message, "SENTINEL") && !contains(failed.message, "0123456789abcdef"),
              "a connection that fails says so without the address or any value: " + failed.message);
        HttpRequest direct;
        direct.url = "http://127.0.0.1:1/x?authToken=SENTINEL-TOKEN-9a8b7c";
        resp = client.get(direct);
        check(!resp.transportOk && !contains(resp.error, "SENTINEL") && !contains(resp.error, "127.0.0.1") && !contains(resp.error, "authToken"), "and neither does the HTTP client's own error: " + resp.error);
    }

    // POST, as Frontier's store sign-in makes it: no body, Content-Length: 0, and no redirect followed.
    {
        WinHttpClient wire(true, "9.8.7");
        HttpRequest post;
        post.method = "POST";
        post.url = server.url("/echo?a=1");
        const HttpResponse echoed = wire.get(post);
        check(echoed.transportOk && echoed.status == 200 && echoed.body.find("POST /echo?a=1 HTTP/1.1") == 0, "a POST goes out as one: " + echoed.body.substr(0, 40));
        check(requestHeader(echoed.body, "Content-Length") == "0" && requestHeader(echoed.body, "Authorization").empty() && requestHeader(echoed.body, "User-Agent") == "ed-up-launcher/9.8.7",
              "with an empty body declared as Content-Length: 0, and the honest user agent");
        post.url = server.url("/redir");
        post.followRedirects = true;
        const size_t before = server.requests().size();
        const HttpResponse redirected = wire.get(post);
        check(redirected.transportOk && redirected.status == 302 && server.requests().size() == before + 1, "a redirect to a POST is never followed, even when following is on");
        HttpRequest odd;
        odd.method = "DELETE";
        odd.url = server.url("/ok");
        check(!wire.get(odd).transportOk, "a method other than GET and POST is refused");

        // The Frontier-store sign-in's first call on the wire: POST, email and password as hex, in the port's order.
        FrontierApi api(wire, "http://127.0.0.1:" + std::to_string(server.port));
        std::string enc;
        const size_t beforeApi = server.requests().size();
        const ApiResult first = api.frontierFirstSignIn("a@b.c", "pw", "0123456789abcdef", &enc);
        check(first.outcome == ApiOutcome::RegistrationRequired && enc.empty(), "a 302 to the first sign-in is not followed and gives no code");
        const std::vector<std::string> seen = server.requests();
        check(seen.size() == beforeApi + 1 && seen.back().find("POST /3.0/user/frontier/auth?email=6140622E63&password=7077&machineId=0123456789abcdef&lang=en&fTime=") == 0,
              "its query is email, password, machineId, lang, fTime, with the first two as hex of their bytes: " + (seen.empty() ? std::string() : seen.back().substr(0, 120)));
        check(!seen.empty() && !contains(seen.back(), "Authorization") && !contains(first.message, "6140622E63") && !contains(first.message, "127.0.0.1"), "no Authorization header, and nothing sent is in the message");
    }
    server.shutdown();
}


// ===========================================================================================
// The launcher's exe: everything around the update core that has no window of its own.
//
// Programs are only ever the two fakes build.bat compiles into <fakes dir> (fake_proc.cpp), the
// store addresses are recorded by RouteOps and never opened, the registry is one subkey of
// HKCU this rig creates and removes, and every folder is under the scratch folder.
// ===========================================================================================

std::wstring g_fakes;  // build\launcher_test_fakes
std::wstring g_self;   // this program, started again as the stand-in for the elevated copy
const wchar_t* kFakeGame = L"ed_up_fake_game.exe";
const wchar_t* kFakeEd = L"ed_up_fake_edlaunch.exe";

HANDLE startProgram(const std::wstring& exe, const std::wstring& args) {
    std::wstring line = L"\"" + exe + L"\" " + args;
    STARTUPINFOW si{};
    si.cb = sizeof(si);
    PROCESS_INFORMATION pi{};
    if (!CreateProcessW(exe.c_str(), &line[0], nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi)) return nullptr;
    CloseHandle(pi.hThread);
    return pi.hProcess;
}

bool stillRunning(HANDLE p) { return p && WaitForSingleObject(p, 0) == WAIT_TIMEOUT; }

void endProgram(HANDLE p) {
    if (!p) return;
    TerminateProcess(p, 0);
    WaitForSingleObject(p, 3000);
    CloseHandle(p);
}

// Anything an earlier run of this rig left behind under the fakes' names.
void endFakes() {
    for (const wchar_t* name : {kFakeGame, kFakeEd}) {
        std::vector<unsigned long> pids;
        pidsNamed(name, &pids);
        for (unsigned long pid : pids) {
            HANDLE h = OpenProcess(PROCESS_TERMINATE | SYNCHRONIZE, FALSE, pid);
            if (!h) continue;
            TerminateProcess(h, 0);
            WaitForSingleObject(h, 3000);
            CloseHandle(h);
        }
    }
}

std::string logText(const std::wstring& path) { return readAll(path); }

// ---- core: roots, payload folders, the developer check ---------------------------------------

std::wstring copyOfSystemDll(const std::wstring& dest) {
    wchar_t system[MAX_PATH]{};
    GetSystemDirectoryW(system, MAX_PATH);
    CopyFileW(P(system, L"wsock32.dll").c_str(), dest.c_str(), FALSE);
    return dest;
}

void testSettingsFolder() {
    section("Settings folder for the selected install");
    const std::wstring base = P(g_scratch, L"settings-folder");
    GameInstall game;
    game.dir = P(base, L"Elite");
    game.source = L"Steam";
    const std::wstring mirror = P(base, L"EDUP\\Elite-steam");
    const std::wstring legacy = P(base, L"EDVR\\Elite-steam");
    check(createDirectories(game.dir), "the fixture has a game directory");

    check(settingsFolderFor(game.dir, mirror, "flat", true).empty() && !exists(mirror),
          "an install without settings has no folder to open and no folder is created");
    check(writeAll(P(legacy, L"edvr.ini"), "[upscaling]\nmethod = off\n"),
          "the fixture has unmigrated VR settings");
    check(settingsFolderFor(game.dir, mirror, "flat", true) == legacy,
          "flat can open the old mirror holding its inherited VR settings");
    check(writeAll(P(game.dir, L"edvr-flat.ini"), "[upscaling]\nmethod = off\n"),
          "the fixture has unmigrated flat settings");
    check(settingsFolderFor(game.dir, mirror, "flat", true) == game.dir,
          "flat opens the game directory when it holds the settings flat reads first");

    check(createDirectories(mirror), "the fixture has the current mirror");
    check(settingsFolderFor(game.dir, mirror, "flat", true) == mirror,
          "the current mirror takes precedence over both legacy locations");
    check(settingsFolderFor(L"", mirror, "flat", true).empty(),
          "there is no folder to open without a selected install");

    AppArgs isolated;
    isolated.dataRoot = P(base, L"custom\\EDUP");
    const std::wstring isolatedMirror = P(base, L"custom\\EDUP\\Elite-steam");
    check(writeAll(P(base, L"custom\\EDVR\\Elite-steam\\edvr-flat.ini"), "[upscaling]\nmethod = off\n"),
          "the custom root has a sibling legacy mirror");
    const std::wstring resolvedMirror = mirrorDirFor(game, launcherMirrorRoot(isolated));
    check(settingsFolderFor(game.dir, resolvedMirror, "flat", false).empty() && !exists(isolatedMirror),
          "a missing custom mirror does not open a legacy location or create a folder");
    check(createDirectories(isolatedMirror), "the fixture has an isolated mirror");
    check(settingsFolderFor(game.dir, resolvedMirror, "flat", false) == isolatedMirror,
          "the selected install opens its own mirror inside the custom data root");
}

void testCore() {
    section("core");
    const LauncherRoots real = launcherRoots(L"");
    check(real.canonical && !real.dataRoot.empty() && real.dataRoot.size() > 4 && real.dataRoot.substr(real.dataRoot.size() - 4) == L"EDUP",
          "with no --data-root the root is %LOCALAPPDATA%\\EDUP and the run is canonical");
    const LauncherRoots trial = launcherRoots(L"C:\\scratch\\root");
    check(!trial.canonical && trial.dataRoot == L"C:\\scratch\\root" && trial.launcherDir() == L"C:\\scratch\\root\\launcher" &&
              trial.cacheDir() == L"C:\\scratch\\root\\payload" && trial.exePath() == L"C:\\scratch\\root\\launcher\\ed-up-launcher.exe",
          "--data-root names the folder, marks the run as a trial, and the folders under it are launcher and payload");

    // quoteArg: what CommandLineToArgvW reads back is what went in.
    {
        const std::vector<std::wstring> awkward = {L"plain", L"with space", L"quote\"inside", L"trailing\\", L"C:\\Program Files\\Elite Dangerous\\", L"", L"two  spaces\\\\", L"a\\\"b"};
        std::wstring line = L"prog";
        for (const std::wstring& a : awkward) line += L" " + quoteArg(a);
        int argc = 0;
        wchar_t** argv = CommandLineToArgvW(line.c_str(), &argc);
        bool same = argv && argc == static_cast<int>(awkward.size()) + 1;
        for (size_t i = 0; same && i < awkward.size(); ++i) same = awkward[i] == argv[i + 1];
        if (argv) LocalFree(argv);
        check(same, "quoteArg survives CommandLineToArgvW for spaces, quotes and trailing backslashes");
    }

    // A payload folder: the files its schema-2 manifest lists, by `path`, and the manifest's build as the version.
    {
        const std::string zeros(64, '0');
        auto manifestText = [&](const std::string& schema, const std::string& files) {
            return "{\"schema\": " + schema + ", \"version\": \"9.9.9\", \"build\": \"v9.9.9\", \"tag\": \"v9.9.9\", \"issued\": 1,\n"
                   " \"assets\": [{\"name\": \"core.zip\", \"sha256\": \"" + zeros + "\", \"size\": 1}],\n \"files\": [" + files + "]}\n";
        };
        auto fileEntry = [&](const std::string& id, const std::string& path, const std::string& rootName, const std::string& targetPath,
                             const std::string& when, const std::string& existing, const std::string& sha = std::string()) {
            return "{\"id\": \"" + id + "\", \"asset\": \"core.zip\", \"path\": \"" + path + "\", \"sha256\": \"" + (sha.empty() ? zeros : sha) +
                   "\", \"size\": 1, \"target\": {\"root\": \"" + rootName + "\", \"path\": \"" + targetPath + "\"}" +
                   (when.empty() ? std::string() : ", \"when\": " + when) + ", \"existing\": \"" + existing + "\"}";
        };
        const std::wstring dir = fresh("core-folder");
        copyOfSystemDll(P(dir, L"d3d11.dll"));
        writeAll(P(dir, L"edup.ini"), "[fix]\nx=1\n");
        writeAll(P(dir, L"Openvr\\openvr_api.dll"), "runtime");
        writeAll(P(dir, L"unrelated.txt"), "ignored");
        // The manifest carries each present file's real hash: listPayloadFolder hands it on and usePayloadFiles checks the folder against it.
        const std::string graphicsSha = sha256File(P(dir, L"d3d11.dll"));
        const std::string iniSha = sha("[fix]\nx=1\n");
        const std::string runtimeSha = sha("runtime");
        const std::string table = fileEntry("graphics", "d3d11.dll", "game", "d3d11.dll", "{\"profile\": [\"vr\", \"flat\"]}", "chain", graphicsSha) + "," +
                                  fileEntry("settings_vr", "edup.ini", "game", "edup.ini", "{\"profile\": [\"vr\"]}", "settings", iniSha) + "," +
                                  fileEntry("runtime", "Openvr/openvr_api.dll", "openvr", "openvr_api.dll", "{\"profile\": [\"vr\"]}", "runtime", runtimeSha) + "," +
                                  fileEntry("dlss", "nvngx_dlss.dll", "game", "nvngx_dlss.dll", "{\"adapter\": \"nvidia\"}", "owned");
        writeAll(P(dir, L"ed-up-manifest-v2.json"), manifestText("2", table));
        std::vector<PayloadFile> files;
        Manifest folder;
        std::string err;
        check(listPayloadFolder(dir, &folder, &files, &err), "an unpacked zip with its manifest lists: " + err);
        check(files.size() == 3, "only the manifest's files the folder holds are listed (the DLSS runtime is not there): " + std::to_string(files.size()));
        const std::string version = folder.build;
        check(version == "v9.9.9", "the version is the manifest's build: " + version);
        bool graphics = false, ini = false, runtime = false;
        for (const PayloadFile& f : files) {
            graphics |= f.id == "graphics" && f.sha256 == graphicsSha;
            ini |= f.id == "settings_vr" && f.sha256 == iniSha;
            runtime |= f.id == "runtime" && f.sha256 == runtimeSha && _wcsicmp(f.path.c_str(), P(dir, L"Openvr\\openvr_api.dll").c_str()) == 0;
        }
        check(graphics && ini && runtime, "the files are taken by their path, each with the hash the manifest gives it");

        const LauncherRoots roots = launcherRoots(L"");
        const PayloadLoad load = loadLauncherPayload(roots, dir, g_testKeys);
        check(load.ok && load.kind == PayloadKind::Folder && load.version == version, "loadLauncherPayload takes the folder: " + load.note);
        const void* data = nullptr;
        size_t size = 0;
        check(payloadItem("settings_vr", &data, &size) && std::string(static_cast<const char*>(data), size) == "[fix]\nx=1\n", "payloadItem now serves the folder's edup.ini");
        check(payloadPresent(payloadInfo()) && payloadInfo().version == version, "payloadPresent says there is a payload, with its version");
        resetPayloadFiles();
        check(!payloadPresent(payloadInfo()), "reset: a build with no embedded resources has no payload (the state the launcher starts in)");

        check(!loadLauncherPayload(roots, P(dir, L"nowhere"), g_testKeys).ok, "a folder that is not there is refused");
        const std::wstring empty = fresh("core-folder-empty");
        const PayloadLoad none = loadLauncherPayload(roots, empty, g_testKeys);
        check(!none.ok && contains(none.note, "ed-up-manifest-v2.json"), "a folder with no manifest is refused, and says what to point at: " + none.note);
        check(!payloadPresent(payloadInfo()), "and a refused load leaves the process with no payload");
        // A folder whose file is not the one the manifest hashes is refused, and nothing is switched.
        // (A fresh folder: the files of the first one stay mapped for the pointers payloadItem handed out.)
        const std::wstring tamperedDir = fresh("core-folder-tampered");
        copyOfSystemDll(P(tamperedDir, L"d3d11.dll"));
        writeAll(P(tamperedDir, L"edup.ini"), "[fix]\nx=2\n");
        writeAll(P(tamperedDir, L"Openvr\\openvr_api.dll"), "runtime");
        writeAll(P(tamperedDir, L"ed-up-manifest-v2.json"), manifestText("2", table));
        const PayloadLoad tampered = loadLauncherPayload(roots, tamperedDir, g_testKeys);
        check(!tampered.ok && contains(tampered.note, "settings_vr") && contains(tampered.note, "does not match its hash"),
              "a --payload folder whose file differs from the manifest's hash is refused: " + tampered.note);
        check(!payloadPresent(payloadInfo()), "and a refused folder leaves the process with no payload");
        // A folder's manifest is held to the same schema: a newer one and a bad target are refused.
        const std::wstring newer = fresh("core-folder-newer");
        writeAll(P(newer, L"ed-up-manifest-v3.json"), manifestText("4", table));
        check(!listPayloadFolder(newer, &folder, &files, &err) && err == kSchemaTooNewMessage, "a folder whose manifest is of a newer schema says to update the launcher: " + err);
        const std::wstring escaping = fresh("core-folder-escape");
        writeAll(P(escaping, L"ed-up-manifest-v2.json"), manifestText("2", fileEntry("graphics", "d3d11.dll", "game", "../d3d11.dll", "", "replace")));
        check(!listPayloadFolder(escaping, &folder, &files, &err) && contains(err, "target.path"), "a target that leaves its root is refused: " + err);
        const std::wstring unknown = fresh("core-folder-unknown");
        copyOfSystemDll(P(unknown, L"newthing.dll"));
        writeAll(P(unknown, L"ed-up-manifest-v2.json"), manifestText("2", fileEntry("newthing", "newthing.dll", "game", "newthing.dll", "", "replace")));
        // The manifest is the vocabulary: a file this launcher was not built knowing about is listed like any other (schema 1 refused it by name).
        check(listPayloadFolder(unknown, &folder, &files, &err) && files.size() == 1 && files[0].id == "newthing" && folder.files[0].id == "newthing",
              "a file id this launcher has never heard of is listed: " + err);
    }

    // A stored manifest: the first run has none, and after an adoption it loads.
    {
        const Rel a = loadRel("relA");
        const std::wstring base = fresh("core-manifest");
        const LauncherRoots roots = launcherRoots(base);
        const PayloadLoad first = loadLauncherPayload(roots, L"", g_testKeys);
        check(!first.ok && first.firstRun && first.kind == PayloadKind::None, "nothing adopted yet is the first run, not an error");
        check(!payloadPresent(payloadInfo()), "and it leaves no payload");

        ScriptedHttp http;
        http.replies[latestUrl()] = ok(releaseJson(a), "\"etag-A\"");
        serveRelease(&http, a);
        UpdaterSettings s = settingsFor(base);
        Updater up(http, s);
        std::string err;
        const UpdateCheck c = up.check();
        check(c.outcome == UpdateOutcome::Available && adopt(&up, c, &err), "release A is adopted: " + err);
        const PayloadLoad load = loadLauncherPayload(roots, L"", g_testKeys);
        check(load.ok && load.kind == PayloadKind::Manifest && load.version == "v1.0.0" && !load.firstRun, "the adopted manifest loads, with its build stamp as the version: " + load.note);
        check(load.manifestPath == P(P(roots.launcherDir(), L"manifests"), widenUtf8(sha(a.manifestBytes)) + L".json") && exists(load.manifestPath), "the load names the stored manifest it used");
        const void* data = nullptr;
        size_t size = 0;
        check(payloadItem("graphics", &data, &size) && std::string(static_cast<const char*>(data), size) == "graphics one", "payloadItem serves the cached graphics file");
        resetPayloadFiles();

        // The cache lost a file: named, and not a first run. (Another root: the files above are still mapped.)
        const std::wstring base2 = fresh("core-manifest-broken");
        const LauncherRoots roots2 = launcherRoots(base2);
        ScriptedHttp http2;
        http2.replies[latestUrl()] = ok(releaseJson(a), "\"etag-A\"");
        serveRelease(&http2, a);
        Updater up2(http2, settingsFor(base2));
        const UpdateCheck c2 = up2.check();
        check(c2.outcome == UpdateOutcome::Available && adopt(&up2, c2, &err), "release A is adopted into a second root: " + err);
        check(DeleteFileW(PayloadCache(roots2.cacheDir()).pathFor(a.manifest.files[0].sha256).c_str()) != 0, "and one of its cached files is deleted");
        const PayloadLoad broken = loadLauncherPayload(roots2, L"", g_testKeys);
        check(!broken.ok && !broken.firstRun && contains(broken.note, "cache lacks"), "a cache missing a file is reported: " + broken.note);
        check(!payloadPresent(payloadInfo()), "and the payload stays empty");
    }

    // Developer installs: a receipt newer than the install record, or a receipt with no record.
    {
        const std::wstring game = fresh("core-dev");
        check(!isDeveloperInstall(game), "a folder with no receipt and no record is not a developer's");
        writeAll(P(game, L"edup_install\\state.ini"), "version=1\n");
        check(!isDeveloperInstall(game), "a record alone is not either");
        auto stamp = [](const std::wstring& path, int secondsFromNow) {
            HANDLE f = CreateFileW(path.c_str(), FILE_WRITE_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
            FILETIME now;
            GetSystemTimeAsFileTime(&now);
            ULARGE_INTEGER t;
            t.LowPart = now.dwLowDateTime;
            t.HighPart = now.dwHighDateTime;
            t.QuadPart += static_cast<ULONGLONG>(static_cast<LONGLONG>(secondsFromNow) * 10000000LL);
            FILETIME ft{t.LowPart, static_cast<DWORD>(t.HighPart)};
            SetFileTime(f, nullptr, nullptr, &ft);
            CloseHandle(f);
        };
        stamp(P(game, L"edup_install\\state.ini"), -1000);
        writeAll(P(game, L"edvr_native_receipt.json"), "{}");
        stamp(P(game, L"edvr_native_receipt.json"), -2000);
        check(!isDeveloperInstall(game), "a receipt older than the record is the launcher's own past, not a developer's");
        writeAll(P(game, L"edvr_flat_receipt.json.pre-20260101-000000-1"), "{}");
        stamp(P(game, L"edvr_flat_receipt.json.pre-20260101-000000-1"), -500);
        check(isDeveloperInstall(game), "a backup-named receipt newer than the record counts");
        const std::wstring bare = fresh("core-dev-bare");
        writeAll(P(bare, L"edvr_flat_receipt.json"), "{}");
        check(isDeveloperInstall(bare), "a receipt with no install record at all counts");
        // The current (edup_) receipt names count the same way: newer than the record, or with no record at all.
        const std::wstring edupBare = fresh("core-dev-edup-bare");
        writeAll(P(edupBare, L"edup_native_receipt.json"), "{}");
        check(isDeveloperInstall(edupBare), "an edup_ receipt with no install record at all counts");
        const std::wstring edupGame = fresh("core-dev-edup");
        writeAll(P(edupGame, L"edup_install\\state.ini"), "version=1\n");
        stamp(P(edupGame, L"edup_install\\state.ini"), -1000);
        writeAll(P(edupGame, L"edup_flat_receipt.json"), "{}");
        stamp(P(edupGame, L"edup_flat_receipt.json"), -2000);
        check(!isDeveloperInstall(edupGame), "an edup_ receipt older than the record is not a developer's");
        writeAll(P(edupGame, L"edup_native_receipt.json.pre-20260101-000000.bak"), "{}");
        stamp(P(edupGame, L"edup_native_receipt.json.pre-20260101-000000.bak"), -500);
        check(isDeveloperInstall(edupGame), "an edup_ backup-named receipt newer than the record counts");
    }
}

void testInstanceHandoff() {
    section("launcher instance handoff");
    HANDLE reservation = CreateEventW(nullptr, TRUE, FALSE, kInstanceHandoffEvent);
    check(reservation != nullptr, "create the waiting replacement's reservation");
    if (!reservation) return;
    const bool ordinary = takeInstanceMutex(0);
    check(!ordinary, "an ordinary start cannot take the mutex while a replacement holds the reservation");
    if (ordinary) releaseInstanceMutex();
    const bool replacement = takeInstanceMutex(0, true);
    check(!replacement && WaitForSingleObject(reservation, 0) == WAIT_TIMEOUT,
          "a replacement cannot take the mutex after the approval event disappears");
    if (replacement) releaseInstanceMutex();
    check(!startLauncherProcess(P(g_fakes, L"ed_up_fake_game.exe"), L"--run-ms 1", true),
          "a new replacement cannot reuse a previous replacement's acknowledgement");
    CloseHandle(reservation);

    HANDLE original = CreateMutexW(nullptr, FALSE, kInstanceMutexName);
    reservation = CreateEventW(nullptr, TRUE, FALSE, kInstanceHandoffEvent);
    HANDLE approved = CreateEventW(nullptr, TRUE, TRUE, kInstanceHandoffApprovedEvent);
    HANDLE finished = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (original && reservation && approved && finished) {
        bool tookInstance = false;
        std::thread waiting([&]() {
            tookInstance = takeInstanceMutex(3000, true);
            if (tookInstance) releaseInstanceMutex();
            SetEvent(finished);
        });
        check(WaitForSingleObject(reservation, 3000) == WAIT_OBJECT_0 &&
                  WaitForSingleObject(finished, 250) == WAIT_TIMEOUT,
              "the replacement acknowledges before the old launcher releases its mutex");
        CloseHandle(original);
        original = nullptr;
        waiting.join();
        check(tookInstance, "the waiting replacement acquires the instance when shutdown releases it");
    } else {
        check(false, "set up the delayed replacement handoff");
    }
    for (HANDLE handle : {original, reservation, approved, finished}) if (handle) CloseHandle(handle);

    const bool running = takeInstanceMutex(0);
    check(running, "an ordinary start takes the mutex when there is no replacement");
    if (!running) return;
    check(!startLauncherProcess(P(g_scratch, L"missing-launcher.exe"), L"--updated", true),
          "an update whose replacement cannot start returns control to the original launcher");
    HANDLE stillHeld = OpenMutexW(SYNCHRONIZE, FALSE, kInstanceMutexName);
    check(stillHeld != nullptr, "a failed replacement leaves the original instance reserved");
    if (stillHeld) CloseHandle(stillHeld);
    HANDLE pending = CreateEventW(nullptr, TRUE, FALSE, kInstanceHandoffEvent);
    HANDLE permitted = CreateEventW(nullptr, TRUE, TRUE, kInstanceHandoffApprovedEvent);
    if (pending && permitted) {
        const bool timedOut = !takeInstanceMutex(100, true);
        check(timedOut, "an approved replacement gives up if the original keeps its mutex");
    } else {
        check(false, "create the events for a replacement timeout");
    }
    if (pending) CloseHandle(pending);
    if (permitted) CloseHandle(permitted);
    releaseInstanceMutex();

    const std::wstring childEvent = L"Local\\ED-UP-Launcher-Test-" + std::to_wstring(GetCurrentProcessId());
    HANDLE childReady = CreateEventW(nullptr, TRUE, FALSE, childEvent.c_str());
    if (!childReady) return;
    const bool originalForStall = takeInstanceMutex(0);
    check(originalForStall, "prepare a stalled replacement");
    if (!originalForStall) {
        CloseHandle(childReady);
        return;
    }
    std::atomic<bool> cancel = false;
    DWORD childStatus = WAIT_FAILED;
    std::thread cancelWaiter([&]() {
        childStatus = WaitForSingleObject(childReady, 4000);
        cancel = true;
    });
    const bool started = startLauncherProcess(g_self, L"--test-stalled-replacement " + quoteArg(childEvent),
                                             true, &cancel);
    cancelWaiter.join();
    releaseInstanceMutex();
    const bool recovered = takeInstanceMutex(0);
    check(childStatus == WAIT_OBJECT_0 && !started && recovered,
          "cancelling a stalled replacement releases its reservation for an ordinary start");
    if (recovered) releaseInstanceMutex();

    ResetEvent(childReady);
    const bool originalForSuccess = takeInstanceMutex(0);
    check(originalForSuccess, "prepare a working replacement");
    if (originalForSuccess) {
        const bool approvedChild = startLauncherProcess(
            g_self, L"--test-approved-replacement " + quoteArg(childEvent), true);
        releaseInstanceMutex();
        check(approvedChild && WaitForSingleObject(childReady, 4000) == WAIT_OBJECT_0,
              "the restarted launcher takes the reserved instance after the original exits");
    }
    CloseHandle(childReady);
}

// ---- register and unregister ------------------------------------------------------------------

std::wstring shortcutTarget(const std::wstring& link) {
    std::wstring target;
    IShellLinkW* l = nullptr;
    if (SUCCEEDED(CoCreateInstance(CLSID_ShellLink, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&l)))) {
        IPersistFile* f = nullptr;
        if (SUCCEEDED(l->QueryInterface(IID_PPV_ARGS(&f)))) {
            if (SUCCEEDED(f->Load(link.c_str(), STGM_READ))) {
                wchar_t path[MAX_PATH]{};
                l->GetPath(path, MAX_PATH, nullptr, SLGP_RAWPATH);
                target = path;
            }
            f->Release();
        }
        l->Release();
    }
    return target;
}

bool makeShortcut(const std::wstring& link, const std::wstring& target) {
    IShellLinkW* l = nullptr;
    if (FAILED(CoCreateInstance(CLSID_ShellLink, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&l)))) return false;
    l->SetPath(target.c_str());
    IPersistFile* f = nullptr;
    bool ok = false;
    if (SUCCEEDED(l->QueryInterface(IID_PPV_ARGS(&f)))) {
        ok = SUCCEEDED(f->Save(link.c_str(), TRUE));
        f->Release();
    }
    l->Release();
    return ok;
}

std::wstring regString(const std::wstring& key, const wchar_t* value) {
    wchar_t buf[1024]{};
    DWORD size = sizeof(buf);
    if (RegGetValueW(HKEY_CURRENT_USER, key.c_str(), value, RRF_RT_REG_SZ, nullptr, buf, &size) != ERROR_SUCCESS) return std::wstring();
    return buf;
}

bool regDword(const std::wstring& key, const wchar_t* value, DWORD* out) {
    DWORD size = sizeof(*out);
    return RegGetValueW(HKEY_CURRENT_USER, key.c_str(), value, RRF_RT_REG_DWORD, nullptr, out, &size) == ERROR_SUCCESS;
}

void testRegister() {
    section("register");
    const std::wstring root = fresh("register");
    const std::wstring key = L"Software\\EdUpLauncherRigTest-" + std::to_wstring(GetCurrentProcessId());
    RegDeleteKeyW(HKEY_CURRENT_USER, key.c_str());
    RegisterTargets t;
    t.launcherDir = P(root, L"launcher");
    t.payloadDir = P(root, L"payload");
    t.exePath = P(t.launcherDir, L"ed-up-launcher.exe");
    t.startMenuDir = P(root, L"StartMenu");
    t.registryKey = key;
    t.version = "0.1.0";
    writeAll(t.exePath, "the launcher");
    writeAll(P(t.launcherDir, L"launcher.ini"), "channel=rc\n");
    writeAll(P(P(t.launcherDir, L"manifests"), L"x.json"), "{}");
    writeAll(P(t.payloadDir, L"abc"), "cached");
    writeAll(P(root, L"mirror-folder\\edup.ini"), "settings");   // beside the launcher folder, as the real mirror is

    // An earlier build's ED-UP.lnk that starts this launcher is replaced by the new shortcut.
    CreateDirectoryW(t.startMenuDir.c_str(), nullptr);
    check(makeShortcut(P(t.startMenuDir, L"ED-UP.lnk"), t.exePath), "an earlier build's shortcut can be made for the test");
    std::string err;
    check(registerLauncher(t, &err), "registering works: " + err);
    const std::wstring link = P(t.startMenuDir, kShortcutName);
    check(exists(link), "the Start menu shortcut is written");
    check(!exists(P(t.startMenuDir, L"ED-UP.lnk")), "the earlier build's ED-UP.lnk is replaced, not left beside the new one");
    check(_wcsicmp(shortcutTarget(link).c_str(), t.exePath.c_str()) == 0, "and points at the launcher exe: " + narrowUtf8(shortcutTarget(link)));
    check(regString(key, L"DisplayName") == L"ED-UP Launcher" && regString(key, L"DisplayVersion") == L"0.1.0" &&
              regString(key, L"Publisher") == L"ED-UP (unofficial)" && regString(key, L"InstallLocation") == t.launcherDir,
          "DisplayName, DisplayVersion, Publisher and InstallLocation are set");
    check(regString(key, L"UninstallString") == L"\"" + t.exePath + L"\" --unregister", "UninstallString runs the launcher with --unregister: " + narrowUtf8(regString(key, L"UninstallString")));
    DWORD noModify = 0, noRepair = 0;
    check(regDword(key, L"NoModify", &noModify) && noModify == 1 && regDword(key, L"NoRepair", &noRepair) && noRepair == 1, "NoModify and NoRepair are 1");
    check(registerLauncher(t, &err), "registering again replaces rather than fails: " + err);

    // A shortcut of the user's own called ED-UP.lnk, pointing elsewhere, is not the launcher's: register and unregister leave it.
    const std::wstring userDir = P(root, L"UserStartMenu");
    CreateDirectoryW(userDir.c_str(), nullptr);
    check(makeShortcut(P(userDir, L"ED-UP.lnk"), L"C:\\Windows\\notepad.exe"), "a user's shortcut can be made for the test");
    RegisterTargets elsewhere = t;
    elsewhere.startMenuDir = userDir;
    check(registerLauncher(elsewhere, &err), "registering into a folder that has the user's shortcut works: " + err);
    check(_wcsicmp(shortcutTarget(P(userDir, L"ED-UP.lnk")).c_str(), L"C:\\Windows\\notepad.exe") == 0, "the user's ED-UP.lnk still points at notepad");
    RegisterTargets elsewhereOff = elsewhere;
    elsewhereOff.launcherDir = P(root, L"nothing\\launcher");
    elsewhereOff.payloadDir.clear();
    elsewhereOff.registryKey.clear();
    UnregisterResult elsewhereResult;
    check(unregisterLauncher(elsewhereOff, std::wstring(), &elsewhereResult, &err) && exists(P(userDir, L"ED-UP.lnk")) && !exists(P(userDir, kShortcutName)),
          "unregistering removes the launcher's shortcut and leaves the user's ED-UP.lnk: " + err);

    // Refusals before anything is deleted.
    UnregisterResult result;
    RegisterTargets wrong = t;
    wrong.launcherDir = P(root, L"somewhere-else");
    writeAll(P(wrong.launcherDir, L"precious.txt"), "keep");
    check(!unregisterLauncher(wrong, std::wstring(), &result, &err) && contains(err, "launcher"), "a launcher folder not named launcher is refused: " + err);
    check(exists(P(wrong.launcherDir, L"precious.txt")) && exists(link), "and nothing was removed");
    wrong = t;
    wrong.payloadDir = P(root, L"mirror-folder");
    check(!unregisterLauncher(wrong, std::wstring(), &result, &err) && contains(err, "payload") && exists(P(root, L"mirror-folder\\edup.ini")), "a cache folder not named payload is refused: " + err);

    // The running exe cannot be deleted: it is held open here without delete sharing, as Windows holds a running image.
    check(makeShortcut(P(t.startMenuDir, L"ED-UP.lnk"), t.exePath), "an earlier build's shortcut can be made for the unregister check");
    HANDLE hold = CreateFileW(t.exePath.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    check(unregisterLauncher(t, t.exePath, &result, &err), "unregistering works: " + err);
    CloseHandle(hold);
    check(!exists(link) && !exists(P(t.startMenuDir, L"ED-UP.lnk")) && regString(key, L"DisplayName").empty(),
          "the shortcuts (current and earlier build's) and the registry entry are gone");
    check(!exists(t.payloadDir), "the downloaded files are gone");
    check(!exists(P(t.launcherDir, L"launcher.ini")) && !exists(P(t.launcherDir, L"manifests")), "the launcher folder's other contents are gone");
    check(result.exeRemains && exists(t.exePath), "the exe that is running stays, and the result says so");
    check(exists(P(root, L"mirror-folder\\edup.ini")), "the settings copy beside the launcher folder is untouched");
    std::string said;
    for (const std::string& n : result.notes) said += n + "\n";
    check(contains(said, "game folders") && contains(said, "settings"), "the report says the game folders and the settings copy were left alone: " + said);
    // With nothing held it goes all the way.
    check(unregisterLauncher(t, std::wstring(), &result, &err) && !result.exeRemains && !exists(t.launcherDir), "unregistering again, with the exe free, removes the folder too: " + err);
    RegDeleteKeyW(HKEY_CURRENT_USER, key.c_str());
}

// ---- self-update -------------------------------------------------------------------------------

void testSelfUpdate() {
    section("selfupdate");
    const Rel b = loadRel("relB");
    const std::string newBytes = readAll(P(b.dir, L"ed-up-launcher.exe"));
    check(!newBytes.empty() && b.manifest.hasLauncher, "release B carries a launcher");
    const std::wstring base = fresh("self");
    ScriptedHttp http;
    http.replies[latestUrl()] = ok(releaseJson(b), "\"etag-B\"");
    serveRelease(&http, b);
    UpdaterSettings s = settingsFor(base);
    Updater up(http, s);
    const UpdateCheck c = up.check();
    check(c.outcome == UpdateOutcome::Available && c.launcherNeedsUpdate, "B offers a newer launcher: " + c.message);

    // The installed launcher is a program that is running, so the rename really is of a running image.
    const std::wstring exe = P(P(base, L"launcher"), L"ed-up-launcher.exe");
    createDirectories(P(base, L"launcher"));
    CopyFileW(P(g_fakes, kFakeGame).c_str(), exe.c_str(), FALSE);
    const std::string oldBytes = readAll(exe);
    HANDLE running = startProgram(exe, L"--run-ms 20000");
    check(running != nullptr && stillRunning(running), "the stand-in launcher is running from its own path");

    std::string err;
    std::string names;
    check(downloadLauncher(http, c, exe, nullptr, [&](const std::string& n, unsigned long long, unsigned long long) { names = n; }, &err), "the launcher downloads: " + err);
    check(readAll(newLauncherPath(exe)) == newBytes && names == "ed-up-launcher.exe", "to <exe>.new, byte for byte, with progress under the asset's name");
    check(readAll(exe) == oldBytes, "the running exe is untouched by the download");

    // A same-size download with other bytes is refused, and leaves no .new behind.
    {
        ScriptedHttp bad = http;
        std::string tampered = newBytes;
        tampered[tampered.size() - 1] = static_cast<char>(tampered[tampered.size() - 1] ^ 1);
        bad.replies[std::string(kDownloads) + "relB/ed-up-launcher.exe"].body = tampered;
        std::string e2;
        check(!downloadLauncher(bad, c, exe, nullptr, nullptr, &e2) && contains(e2, "hash") && !exists(newLauncherPath(exe)), "a changed download is refused by hash and removed: " + e2);
        std::string longer = newBytes + "x";
        bad.replies[std::string(kDownloads) + "relB/ed-up-launcher.exe"].body = longer;
        check(!downloadLauncher(bad, c, exe, nullptr, nullptr, &e2) && !exists(newLauncherPath(exe)), "a longer download is refused, by the size cap or the size check: " + e2);
        UpdateCheck noAsset = c;
        noAsset.assets.clear();
        check(!downloadLauncher(http, noAsset, exe, nullptr, nullptr, &e2) && contains(e2, "no asset"), "a release without the asset is refused: " + e2);
        UpdateCheck noEntry = c;
        noEntry.manifest.hasLauncher = false;
        check(!downloadLauncher(http, noEntry, exe, nullptr, nullptr, &e2) && contains(e2, "no launcher"), "a manifest without a launcher entry is refused: " + e2);
        // Put the good download back for the swaps below.
    }
    check(downloadLauncher(http, c, exe, nullptr, nullptr, &err), "the good download is back: " + err);

    // A failing second rename: the original is restored, and the error says which step.
    {
        int calls = 0;
        FileMover failSecond = [&](const std::wstring& from, const std::wstring& to) {
            ++calls;
            if (calls == 2) return false;
            return moveReplacing(from, to);
        };
        std::string e2;
        check(!swapInNewLauncher(exe, failSecond, &e2) && contains(e2, "old one is back"), "when the new file cannot take the name, the old one is put back: " + e2);
        check(calls == 3 && readAll(exe) == oldBytes && !exists(oldLauncherPath(exe)) && exists(newLauncherPath(exe)), "three moves were tried, the exe is the old one again, and the download is kept for a retry");
        // The first rename failing changes nothing.
        calls = 0;
        FileMover failFirst = [&](const std::wstring&, const std::wstring&) {
            ++calls;
            return false;
        };
        check(!swapInNewLauncher(exe, failFirst, &e2) && calls == 1 && readAll(exe) == oldBytes, "when the running exe cannot be renamed nothing else is tried: " + e2);
        // The restore failing too says where the old exe is.
        calls = 0;
        FileMover failRestore = [&](const std::wstring& from, const std::wstring& to) {
            ++calls;
            if (calls >= 2) return false;
            return moveReplacing(from, to);
        };
        check(!swapInNewLauncher(exe, failRestore, &e2) && contains(e2, "could not be put back") && contains(e2, "ed-up-launcher.exe.old"), "when the restore fails too, the old exe's new name is given: " + e2);
        moveReplacing(oldLauncherPath(exe), exe);  // the rig puts it back itself
        check(readAll(exe) == oldBytes, "the rig restored the stand-in");
    }

    // The real swap, with the old program still running from its renamed file.
    std::string e3;
    check(swapInNewLauncher(exe, FileMover(moveReplacing), &e3), "the swap works on a running exe: " + e3);
    check(readAll(exe) == newBytes && readAll(oldLauncherPath(exe)) == oldBytes && !exists(newLauncherPath(exe)), "the new bytes are at the exe's path and the old ones at .old");
    check(stillRunning(running), "the old program is still running, from the .old file");
    check(!swapInNewLauncher(exe, FileMover(moveReplacing), &e3) && contains(e3, "no downloaded"), "with no download there is nothing to switch to: " + e3);
    endProgram(running);
    removeLauncherLeftovers(exe);
    check(!exists(oldLauncherPath(exe)) && readAll(exe) == newBytes, "the next start deletes .old and keeps the exe");
}

// ---- the plan file and the elevated copy ----------------------------------------------------------

bool sameBytesOf(const std::wstring& a, const std::wstring& b) { return readAll(a) == readAll(b); }

void testPlanFile() {
    section("planfile");
    const std::wstring base = fresh("plan");
    PlanFile p;
    p.action = "install";
    p.dir = L"C:\\Program Files (x86)\\Steam\\steamapps\\common\\Elite Dangerous\\Products\\elite-dangerous-odyssey-64";
    p.source = L"Steam";
    p.scope = "flat";
    p.keepSettings = false;
    p.removeSettings = true;
    p.restoreMirror = true;
    p.manifestSha = std::string(64, 'a');
    p.dir += L" \xe9";
    const std::wstring file = P(base, L"plan.txt");
    std::string err;
    check(writePlanFile(file, p, &err), "a plan file is written: " + err);
    PlanFile q;
    check(readPlanFile(file, &q, &err), "and read: " + err);
    check(q.action == p.action && q.dir == p.dir && q.source == p.source && q.scope == p.scope && q.keepSettings == p.keepSettings && q.removeSettings == p.removeSettings &&
              q.restoreMirror == p.restoreMirror && q.manifestSha == p.manifestSha,
          "every field round-trips, a non-ASCII path included");
    const std::string text = readAll(file);
    check(contains(text, "version=2\n") && contains(text, "restore_mirror=1\n") && !contains(text, "\r"), "the file is plain key=value lines with a version first: " + text.substr(0, 40));
    // No path the elevated copy writes to or installs from is in the file at all.
    for (const char* gone : {"payload_dir=", "cache_dir=", "mirror_dir=", "result="})
        check(!contains(text, gone), std::string("the file names no ") + gone);

    PlanFile bad;
    p.dir = L"C:\\game\nrm";
    check(!writePlanFile(file, p, &err) && contains(err, "line break"), "a value with a line break is not written: " + err);
    p.dir = L"C:\\game";
    auto reads = [&](const std::string& body) {
        writeAll(file, body);
        return readPlanFile(file, &bad, &err);
    };
    const std::string good = text;
    check(!reads(good + "extra=1\n") && contains(err, "extra"), "a key the reader does not know is refused: " + err);
    // The keys that once named paths are refused outright: an old or forged plan cannot steer the copy.
    for (const char* old : {"payload_dir=D:\\x\n", "result=C:\\Windows\\x.txt\n", "mirror_dir=C:\\x\n", "cache_dir=C:\\x\n"})
        check(!reads(good + old) && contains(err, "does not know"), std::string("a plan with ") + old + " is refused: " + err);
    check(!reads(good + "action=uninstall\n") && contains(err, "twice"), "a repeated key is refused: " + err);
    check(!reads("version=1\n" + good.substr(good.find('\n') + 1)) && contains(err, "version"), "another plan version is refused: " + err);
    {
        std::string s = good;
        s.replace(s.find("keep_settings=0"), 15, "keep_settings=7");
        check(!reads(s) && contains(err, "keep_settings"), "a boolean that is not 0 or 1 is refused: " + err);
        s = good;
        s.replace(s.find("scope=flat"), 10, "scope=nonsense");
        check(!reads(s) && contains(err, "scope"), "an unknown scope is refused: " + err);
        s = good;
        s.replace(s.find("manifest=") + 9, 64, "..\\..\\evil");
        check(!reads(s) && contains(err, "manifest"), "a manifest that is not a 64-character hash is refused: " + err);
        check(!reads("not a plan at all\n"), "a file that is not key=value is refused: " + err);
    }

    // Where the copy works its paths out from: <data root>\launcher\plan-<n>-<n>.txt, and nothing else.
    {
        const std::wstring root = fresh("plan-root");
        const std::wstring launcher = P(root, L"launcher");
        createDirectories(launcher);
        const std::wstring planAt = P(launcher, L"plan-12-345.txt");
        writeAll(planAt, "x");
        PlanPaths paths;
        check(planPathsFor(planAt, &paths, &err) && paths.dataRoot == root && paths.resultPath == P(launcher, L"result-12-345.txt") &&
                  paths.manifestsDir == P(launcher, L"manifests") && paths.cacheDir == P(root, L"payload"),
              "the result goes beside the plan, and the manifest and the cache are under the same root: " + err);
        writeAll(P(root, L"plan-12-345.txt"), "x");
        check(!planPathsFor(P(root, L"plan-12-345.txt"), &paths, &err) && contains(err, "launcher folder"), "a plan outside a launcher folder is refused: " + err);
        for (const wchar_t* leaf : {L"plan.txt", L"plan-12.txt", L"plan-1a-2.txt", L"result-12-345.txt", L"plan-12-345.txt.exe"}) {
            writeAll(P(launcher, leaf), "x");
            check(!planPathsFor(P(launcher, leaf), &paths, &err), "a plan file named " + narrowUtf8(leaf) + " is refused");
        }
        check(!planPathsFor(P(launcher, L"plan-1-2.txt"), &paths, &err), "a plan file that is not there is refused");
        // A junction standing in for the launcher folder is refused, though everything behind it is in order.
        const std::wstring real = fresh("plan-real");
        createDirectories(P(real, L"launcher"));
        writeAll(P(P(real, L"launcher"), L"plan-1-2.txt"), "x");
        const std::wstring linkRoot = fresh("plan-link");
        wchar_t systemDir[MAX_PATH]{};
        GetSystemDirectoryW(systemDir, MAX_PATH);
        HANDLE mklink = startProgram(P(systemDir, L"cmd.exe"), L"/c mklink /J \"" + P(linkRoot, L"launcher") + L"\" \"" + P(real, L"launcher") + L"\"");
        if (mklink) {
            WaitForSingleObject(mklink, 15000);
            CloseHandle(mklink);
        }
        const DWORD linkAttributes = GetFileAttributesW(P(linkRoot, L"launcher").c_str());
        check(linkAttributes != INVALID_FILE_ATTRIBUTES && (linkAttributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0, "the rig made a junction to test with");
        check(!planPathsFor(P(P(linkRoot, L"launcher"), L"plan-1-2.txt"), &paths, &err) && contains(err, "link"),
              "a plan reached through a junction is refused: " + err);
        check(planPathsFor(P(P(real, L"launcher"), L"plan-1-2.txt"), &paths, &err), "and the same plan reached directly is accepted: " + err);
        check(manifestShaOf(P(P(launcher, L"manifests"), widenUtf8(std::string(64, 'b')) + L".json")) == std::string(64, 'b') &&
                  manifestShaOf(L"C:\\x\\notahash.json").empty(),
              "manifestShaOf takes the hash from a stored manifest's name, and nothing else");
    }

    // Result files.
    ApplyOutcome o;
    o.status = ApplyOutcome::Status::Blocked;
    o.lines = {"first = with equals", "second"};
    const std::wstring result = P(base, L"result-file.txt");
    check(writeResultFile(result, o, &err), "a result is written");
    ApplyOutcome r;
    check(readResultFile(result, &r, &err) && r.status == ApplyOutcome::Status::Blocked && r.lines == o.lines, "and read back with its lines intact: " + err);
    for (ApplyOutcome::Status st : {ApplyOutcome::Status::Done, ApplyOutcome::Status::NothingToDo, ApplyOutcome::Status::Failed}) {
        o.status = st;
        writeResultFile(result, o, nullptr);
        check(readResultFile(result, &r, &err) && r.status == st, "each status round-trips");
    }
    writeAll(result, "status=maybe\n");
    check(!readResultFile(result, &r, &err), "an unknown status is refused");
    writeAll(result, "line=only a line\n");
    check(!readResultFile(result, &r, &err) && contains(err, "no status"), "a result with no status is refused: " + err);
    o.status = ApplyOutcome::Status::Failed;
    check(contains(outcomeReport(o), "did not finish") && contains(outcomeReport(o), "first = with equals"), "a failed outcome reads as one, with its lines");
    o.status = ApplyOutcome::Status::Done;
    check(contains(outcomeReport(o), "Done."), "a done outcome says Done");
}

// A game folder that is not Elite: describeDir accepts it (the exe is there), the planner will not.
std::wstring fakeGameFolder(const std::string& name) {
    const std::wstring dir = fresh(name);
    writeAll(P(dir, L"EliteDangerous64.exe"), "not an executable");
    return dir;
}

void testElevatedApply() {
    section("elevated");
    const Rel a = loadRel("relA");
    const std::wstring base = fresh("elev");
    ScriptedHttp http;
    http.replies[latestUrl()] = ok(releaseJson(a), "\"etag-A\"");
    serveRelease(&http, a);
    Updater up(http, settingsFor(base));
    std::string err;
    const UpdateCheck c = up.check();
    check(c.outcome == UpdateOutcome::Available && adopt(&up, c, &err), "release A is adopted for the elevated copy to read: " + err);
    const LauncherRoots roots = launcherRoots(base);
    const std::wstring manifestPath = P(P(roots.launcherDir(), L"manifests"), widenUtf8(sha(a.manifestBytes)) + L".json");
    const std::wstring game = fakeGameFolder("elev-game");

    PlanFile plan;
    plan.action = "install";
    plan.dir = game;
    plan.source = L"Folder you chose";
    plan.manifestSha = manifestShaOf(manifestPath);
    check(plan.manifestSha == sha(a.manifestBytes), "the plan names the adopted manifest by its hash");
    // Where the launcher puts a plan, and so where the copy puts its result and finds everything else.
    const std::wstring planPath = P(roots.launcherDir(), L"plan-7-8.txt");
    const std::wstring resultPath = P(roots.launcherDir(), L"result-7-8.txt");
    GameInstall described;
    describeDir(game, plan.source, &described);
    const std::wstring mirrorDir = mirrorDirFor(described, base);
    auto run = [&](const PlanFile& p, const char* const* keys, ApplyOutcome* out) {
        DeleteFileW(resultPath.c_str());
        std::string e;
        writePlanFile(planPath, p, &e);
        const int code = applyPlanFile(planPath, keys);
        std::string readError;
        const bool have = readResultFile(resultPath, out, &readError);
        return std::make_pair(code, have);
    };

    // The copy checks the signature for itself: the other key is not the manifest's.
    {
        const char* other[2] = {g_otherKey.c_str(), nullptr};
        ApplyOutcome out;
        const auto r = run(plan, other, &out);
        check(r.second && r.first == 1 && out.status == ApplyOutcome::Status::Failed && !out.lines.empty() && contains(out.lines[0], "downloaded files cannot be used"),
              "a manifest the copy's keys do not verify is refused: " + (out.lines.empty() ? std::string("(no line)") : out.lines[0]));
        check(!exists(P(game, L"d3d11.dll")) && !exists(P(game, L"edup_install")), "and the game folder was not touched");
    }
    // A cached file that no longer matches its hash is refused where it is read.
    {
        PayloadCache cache(roots.cacheDir());
        const std::wstring victim = cache.pathFor(a.manifest.files[0].sha256);
        const std::string good = readAll(victim);
        std::string tampered = good;
        tampered[0] = static_cast<char>(tampered[0] ^ 1);
        writeAll(victim, tampered);
        ApplyOutcome out;
        const auto r = run(plan, g_testKeys, &out);
        check(r.second && r.first == 1 && out.status == ApplyOutcome::Status::Failed && contains(out.lines.empty() ? "" : out.lines[0], "hash"),
              "a cache file changed since the window checked it is refused by the copy: " + (out.lines.empty() ? std::string("(no line)") : out.lines[0]));
        check(!exists(P(game, L"d3d11.dll")), "nothing was written");
        writeAll(victim, good);
    }
    // A plan naming a payload that is not there, and a folder that is not a game.
    {
        PlanFile p2 = plan;
        p2.manifestSha.clear();
        ApplyOutcome out;
        auto r = run(p2, g_testKeys, &out);
        check(r.second && out.status == ApplyOutcome::Status::Failed && contains(out.lines[0], "no payload"), "an install with no payload is refused: " + out.lines[0]);
        p2 = plan;
        p2.dir = fresh("elev-empty");
        r = run(p2, g_testKeys, &out);
        check(r.second && out.status == ApplyOutcome::Status::Failed && contains(out.lines[0], "EliteDangerous64.exe"), "a folder with no game in it is refused: " + out.lines[0]);
        p2 = plan;
        p2.action = "frobnicate";
        r = run(p2, g_testKeys, &out);
        check(r.second && out.status == ApplyOutcome::Status::Failed && contains(out.lines[0], "action"), "an unknown action is refused: " + out.lines[0]);
    }
    // The good case reaches the planner, which declines an executable that is not Elite: Blocked, and still nothing written.
    {
        ApplyOutcome out;
        const auto r = run(plan, g_testKeys, &out);
        check(r.second && r.first == 1 && out.status == ApplyOutcome::Status::Blocked && !out.lines.empty(), "a verified payload gets as far as the planner, which blocks a folder whose exe is not Elite");
        check(!exists(P(game, L"d3d11.dll")) && !exists(P(game, L"edup_install")) && !exists(mirrorDir), "and the folder holds nothing new");
        std::string said;
        for (const std::string& l : out.lines) said += l + " | ";
        check(contains(outcomeReport(out), "blocked"), "the report says the plan is blocked: " + said);
    }
    // An unreadable plan has nowhere to report, and says so by its exit code.
    writeAll(planPath, "garbage");
    DeleteFileW(resultPath.c_str());
    check(applyPlanFile(planPath, g_testKeys) == 2 && !exists(resultPath), "an unreadable plan exits 2 and writes no result");
    // A good plan outside a launcher folder is not run, and writes no result anywhere.
    {
        const std::wstring stray = P(base, L"plan-7-8.txt");
        std::string e;
        writePlanFile(stray, plan, &e);
        check(applyPlanFile(stray, g_testKeys) == 2 && !exists(P(base, L"result-7-8.txt")) && !exists(resultPath) && !exists(P(game, L"edup_install")),
              "a plan outside a launcher folder exits 2, writes no result and touches no game folder");
    }
    // The cases above leave their own plan in the launcher folder; applyElevated's leftover check below starts clean.
    DeleteFileW(planPath.c_str());
    DeleteFileW(resultPath.c_str());

    // The unelevated half, with this rig standing in for the elevated copy (started as itself, unelevated).
    {
        ElevatedRunner viaSelf = [](const std::wstring& exePath, const std::wstring& arguments) {
            ElevatedLaunch l;
            HANDLE h = startProgram(exePath, arguments + L" --key " + widenUtf8(g_testKey));
            if (!h) {
                l.error = "no start";
                return l;
            }
            l.started = true;
            WaitForSingleObject(h, 30000);
            DWORD code = 99;
            GetExitCodeProcess(h, &code);
            l.exitCode = code;
            CloseHandle(h);
            return l;
        };
        const std::wstring launcherDir = roots.launcherDir();
        const ElevatedResult result = applyElevated(g_self, launcherDir, plan, viaSelf);
        check(!result.declined && result.error.empty() && result.outcome.status == ApplyOutcome::Status::Blocked && !result.outcome.lines.empty(),
              "applyElevated ran the copy and read its result: " + result.error);
        bool leftovers = false;
        for (const std::string& n : names(launcherDir)) leftovers = leftovers || n.compare(0, 5, "plan-") == 0 || n.compare(0, 7, "result-") == 0;
        check(!leftovers, "and deleted the plan and the result afterwards");

        ElevatedRunner declined = [](const std::wstring&, const std::wstring&) {
            ElevatedLaunch l;
            l.declined = true;
            l.error = "the permission prompt was declined";
            return l;
        };
        const ElevatedResult no = applyElevated(g_self, launcherDir, plan, declined);
        check(no.declined && no.outcome.lines.empty(), "a declined prompt is reported as declined, with no outcome");
        bool leftovers2 = false;
        for (const std::string& n : names(launcherDir)) leftovers2 = leftovers2 || n.compare(0, 5, "plan-") == 0;
        check(!leftovers2 && !exists(P(game, L"d3d11.dll")), "and leaves no plan behind and the game folder alone");

        ElevatedRunner silent = [](const std::wstring&, const std::wstring&) {
            ElevatedLaunch l;
            l.started = true;
            l.exitCode = 5;
            return l;
        };
        const ElevatedResult mute = applyElevated(g_self, launcherDir, plan, silent);
        check(!mute.declined && contains(mute.error, "without reporting") && mute.outcome.status == ApplyOutcome::Status::Failed, "a copy that exits without a result is a failure that says so: " + mute.error);
    }
}

void testElevatedStoreIdentity() {
    section("elevated: selected store identity");
    const Rel release = loadRel("relA");
    const std::wstring base = fresh("elev-store-identity");
    ScriptedHttp http;
    http.replies[latestUrl()] = ok(releaseJson(release), "\"etag-A\"");
    serveRelease(&http, release);
    Updater updater(http, settingsFor(base));
    std::string err;
    const UpdateCheck update = updater.check();
    check(update.outcome == UpdateOutcome::Available && adopt(&updater, update, &err),
          "the signed release is available to the elevated store case: " + err);
    const LauncherRoots roots = launcherRoots(base);
    const std::wstring planPath = P(roots.launcherDir(), L"plan-7-8.txt");
    const std::wstring resultPath = P(roots.launcherDir(), L"result-7-8.txt");
    PlanFile plan;
    plan.action = "install";
    plan.manifestSha = sha(release.manifestBytes);
    // The selected store survives the elevated dispatcher's fresh discovery.
    // Signed payload verification and the real mirror restore still run; only
    // the machine inventory is supplied rather than read from the host.
    {
        PlanFile epic = plan;
        epic.dir = fakeGameFolder("elev-epic-product");
        epic.source = L"Epic";
        epic.scope = "vr";
        epic.restoreMirror = true;
        GameInstall conflict;
        conflict.dir = epic.dir;
        conflict.source = L"Steam";
        const std::vector<GameInstall> inventory = {conflict};
        const std::wstring epicMirror = P(base, L"elev-epic-product-epic");
        const std::wstring steamMirror = P(base, L"elev-epic-product-steam");
        const std::string epicSettings = "[fix]\nshare_exposure = 1\n";
        const std::string steamSettings = "[fix]\nshare_exposure = 0\n";
        // Seed checkpoint generation .1 so restoreFromMirror restores edup.ini into the selected
        // per-user mirror folder (never into the game folder).
        writeAll(P(epicMirror, L"edup.ini.1"), epicSettings);
        writeAll(P(steamMirror, L"edup.ini.1"), steamSettings);
        check(writePlanFile(planPath, epic, &err), "the Epic-selected plan is written for elevated dispatch: " + err);
        DeleteFileW(resultPath.c_str());
        const int code = applyPlanFile(planPath, g_testKeys, &inventory);
        ApplyOutcome out;
        check(code == 1 && readResultFile(resultPath, &out, &err) && out.status == ApplyOutcome::Status::Blocked,
              "the elevated Epic plan verifies its signed payload and reaches the planner refusal");
        check(readAll(P(epicMirror, L"edup.ini")) == epicSettings &&
                  !exists(P(epic.dir, L"edup.ini")) && !exists(P(steamMirror, L"edup.ini")) &&
                  !exists(P(epic.dir, L"d3d11.dll")),
              "elevated restore uses the selected Epic mirror despite conflicting Steam inventory");
        for (const wchar_t* source : {L"", L"Older store"}) {
            epic.source = source;
            DeleteFileW(P(steamMirror, L"edup.ini").c_str());
            check(writePlanFile(planPath, epic, &err), "the older plan source is readable: " + err);
            const int olderCode = applyPlanFile(planPath, g_testKeys, &inventory);
            check(olderCode == 1 && readResultFile(resultPath, &out, &err) && out.status == ApplyOutcome::Status::Blocked &&
                      readAll(P(steamMirror, L"edup.ini")) == steamSettings && !exists(P(epic.dir, L"edup.ini")),
                  "an empty or unrecognised older source retains the detected store's restore behavior");
        }
        epic.source = L"Epic";
        epic.dir = fresh("elev-epic-library-root");
        writeAll(P(epic.dir, L"Products\\elite-dangerous-odyssey-64\\EliteDangerous64.exe"), "not an executable");
        check(writePlanFile(planPath, epic, &err), "an elevated plan with a library root can be read for validation: " + err);
        const int rootCode = applyPlanFile(planPath, g_testKeys, &inventory);
        check(rootCode == 1 && readResultFile(resultPath, &out, &err) && out.status == ApplyOutcome::Status::Failed &&
                  !out.lines.empty() && contains(out.lines[0], "EliteDangerous64.exe"),
              "the elevated explicit store rejects a root that only has a game in a descendant product");
    }
}

// ---- routes and the watcher -----------------------------------------------------------------------

struct Recorder {
    std::vector<std::wstring> uris;
    struct Spawn {
        std::wstring exe, args, dir;
    };
    std::vector<Spawn> spawns;
    RouteOps ops() {
        RouteOps o;
        o.openUri = [this](const std::wstring& uri) {
            uris.push_back(uri);
            return true;
        };
        o.spawn = [this](const std::wstring& exe, const std::wstring& args, const std::wstring& dir) {
            spawns.push_back({exe, args, dir});
            return true;
        };
        return o;
    }
};

void testRoute() {
    section("route");
    const std::wstring tree = fresh("route");
    const std::wstring frontier = P(tree, L"Frontier");
    const std::wstring products = P(frontier, L"Products\\elite-dangerous-odyssey-64");
    writeAll(P(products, L"EliteDangerous64.exe"), "x");
    writeAll(P(frontier, L"EDLaunch\\EDLaunch.exe"), "x");

    const LaunchRoute steam = routeFor(L"Steam", products, true);
    check(steam.kind == RouteKind::Steam && steam.uri == L"steam://rungameid/359320" && !steam.carriesMode,
          "Steam keeps the native Windows address and still prepares Settings.xml");
    const LaunchRoute epic = routeFor(L"Epic", products, false);
    check(epic.kind == RouteKind::Epic &&
              epic.uri == L"com.epicgames.launcher://apps/3db17abfd650423f993291624b1b2ac1%3A9b8ee44da2e84b139c7444ab002cbc35%3A9c203b6ed35846e8a4a9ff1e314f6593?action=launch&silent=true" &&
              !epic.carriesMode && epic.exe.empty(),
          "Epic: the address is the catalog identity, sandbox:catalog:artifact, with launch and silent");
    const LaunchRoute epicFlat = routeFor(L"Epic", products, false, nullptr, true);
    check(epicFlat.kind == RouteKind::Epic && epicFlat.carriesMode && epicFlat.exe.empty() && epicFlat.uri == epic.uri,
          "Epic with the checkbox still asks Epic to start the game, and the mode is carried by the stand-in");
    const LaunchRoute vr = routeFor(L"Frontier launcher", products, true);
    check(vr.kind == RouteKind::Frontier && vr.exe == P(frontier, L"EDLaunch\\EDLaunch.exe") && vr.args == L"/autorun /autoquit /edo /vr" && vr.carriesMode && vr.workDir == P(frontier, L"EDLaunch"),
          "Frontier VR: EDLaunch.exe /autorun /autoquit /edo /vr, from the EDLaunch folder found above Products");
    const LaunchRoute flat = routeFor(L"Frontier launcher", products, false);
    check(flat.args == L"/autorun /autoquit /edo /novr", "Frontier flat: the same with /novr");
    const LaunchRoute chosen = routeFor(L"Folder you chose", products, true);
    check(chosen.kind == RouteKind::Frontier && chosen.exe == vr.exe, "a folder the user picked walks up to an EDLaunch.exe");
    writeAll(P(tree, L"Steam\\steamapps\\common\\Elite Dangerous\\EDLaunch.exe"), "x");
    const LaunchRoute steamWithEd = routeFor(L"Steam", P(tree, L"Steam\\steamapps\\common\\Elite Dangerous\\Products\\elite-dangerous-odyssey-64"), true);
    check(steamWithEd.kind == RouteKind::Steam && steamWithEd.exe.empty(), "a Steam install with an EDLaunch.exe beside it still goes through Steam");
    check(findEdLaunch(P(tree, L"Steam\\steamapps\\common\\Elite Dangerous\\Products\\elite-dangerous-odyssey-64")) == P(tree, L"Steam\\steamapps\\common\\Elite Dangerous\\EDLaunch.exe"), "findEdLaunch finds the one at the top of a Steam install");
    const std::wstring lone = P(tree, L"Games\\Elite");
    writeAll(P(lone, L"EliteDangerous64.exe"), "x");
    const LaunchRoute none = routeFor(L"Folder you chose", lone, true);
    check(none.kind == RouteKind::None && !none.why.empty() && contains(none.why, "EDLaunch.exe"), "a folder with no EDLaunch.exe above it has no route, and says why: " + none.why);
    check(routeFor(L"Epic", lone, true, nullptr, true).kind == RouteKind::None,
          "Epic with the checkbox and no EDLaunch.exe above the folder has no route");
    const std::wstring forwarded = edLaunchShimCommand(
        L"C:\\Games\\EDLaunch_orig.exe",
        L"\"C:\\Games\\EDLaunch.exe\" /Epic -AUTH_LOGIN=unused -AUTH_PASSWORD=secret -AUTH_TYPE=exchangecode -epicusername=\"Sam\"",
        false, true);
    check(forwarded == L"\"C:\\Games\\EDLaunch_orig.exe\" /Epic -AUTH_LOGIN=unused -AUTH_PASSWORD=secret -AUTH_TYPE=exchangecode -epicusername=\"Sam\" /autorun /autoquit /edo /novr",
          "the stand-in keeps Epic's arguments and adds the flat flags: " + narrowUtf8(forwarded));
    check(edLaunchShimCommand(L"C:\\Games\\EDLaunch_orig.exe", forwarded, true, true) == forwarded,
          "flags already on the line, including /novr, are not added again");
    const std::wstring shimRoot = P(tree, L"shim\\Elite");
    const std::wstring shimEd = P(shimRoot, L"EDLaunch.exe");
    const std::wstring shimProduct = P(shimRoot, L"Products\\elite-dangerous-odyssey-64");
    const std::wstring shimSelf = P(tree, L"our-launcher.exe");
    writeAll(shimEd, "frontier-binary");
    writeAll(P(shimProduct, L"EliteDangerous64.exe"), "x");
    writeAll(shimSelf, "our-binary");
    std::string shimError;
    check(installEdLaunchShim(shimSelf, shimProduct, &shimError) && readAll(shimEd) == "our-binary" &&
              readAll(P(shimRoot, L"EDLaunch_orig.exe")) == "frontier-binary",
          "the stand-in takes EDLaunch.exe's place and keeps Frontier's binary: " + shimError);
    writeAll(shimSelf, "our-binary-rebuilt");
    check(installEdLaunchShim(shimSelf, shimProduct, &shimError) && readAll(shimEd) == "our-binary-rebuilt" &&
              readAll(P(shimRoot, L"EDLaunch_orig.exe")) == "frontier-binary",
          "a rebuilt launcher replaces only the stand-in: " + shimError);
    writeAll(shimEd, "game-update");
    check(installEdLaunchShim(shimSelf, shimProduct, &shimError) && readAll(P(shimRoot, L"EDLaunch_orig.exe")) == "game-update" &&
              readAll(shimEd) == "our-binary-rebuilt",
          "a game update becomes the saved EDLaunch and the stand-in is put back: " + shimError);
    check(removeEdLaunchShim(shimProduct, &shimError) && readAll(shimEd) == "game-update" &&
              !fileExists(P(shimRoot, L"EDLaunch_orig.exe")),
          "removing the stand-in puts the saved EDLaunch back: " + shimError);

    // A copy that cannot be staged, and a replace that cannot move the live file, leave both names as they were.
    {
        const std::wstring root = P(tree, L"shim-fail\\Elite");
        const std::wstring ed = P(root, L"EDLaunch.exe");
        const std::wstring orig = P(root, L"EDLaunch_orig.exe");
        const std::wstring product = P(root, L"Products\\elite-dangerous-odyssey-64");
        const std::wstring self = P(tree, L"shim-fail-launcher.exe");
        writeAll(ed, "frontier-binary");
        writeAll(P(product, L"EliteDangerous64.exe"), "x");
        writeAll(self, "our-binary");
        const std::wstring blocked = P(root, L"EDLaunch.exe.edvr-new");
        check(CreateDirectoryW(blocked.c_str(), nullptr) != FALSE, "the blocked staging name is a directory");
        std::string err;
        check(!installEdLaunchShim(self, product, &err) && readAll(ed) == "frontier-binary" && !fileExists(orig) &&
                  !fileExists(P(root, L"edvr_edlaunch.txt")),
              "a failed copy leaves EDLaunch.exe and EDLaunch_orig.exe as they were: " + err);
        check(RemoveDirectoryW(blocked.c_str()) != FALSE, "the blocked staging directory is removed");
        HANDLE lock = CreateFileW(ed.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        check(lock != INVALID_HANDLE_VALUE && !installEdLaunchShim(self, product, &err),
              "a live EDLaunch.exe that cannot be moved is not replaced: " + err);
        if (lock != INVALID_HANDLE_VALUE) CloseHandle(lock);
        check(readAll(ed) == "frontier-binary" && !fileExists(orig) && !fileExists(P(root, L"edvr_edlaunch.txt")),
              "a failed replace leaves the live EDLaunch.exe and does not create EDLaunch_orig.exe");
        check(installEdLaunchShim(self, product, &err) && readAll(ed) == "our-binary" && readAll(orig) == "frontier-binary",
              "install after the failed replace still keeps Frontier's binary: " + err);
        lock = CreateFileW(ed.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        check(lock != INVALID_HANDLE_VALUE && !removeEdLaunchShim(product, &err),
              "remove does not delete a live EDLaunch.exe it cannot replace: " + err);
        if (lock != INVALID_HANDLE_VALUE) CloseHandle(lock);
        check(readAll(ed) == "our-binary" && readAll(orig) == "frontier-binary",
              "a failed remove leaves the stand-in and the saved EDLaunch in place");
        check(DeleteFileW(ed.c_str()) != FALSE && !fileExists(ed) && fileExists(orig), "the live launcher can be removed for the restore case");
        check(removeEdLaunchShim(product, &err) && readAll(ed) == "frontier-binary" && !fileExists(orig) &&
                  !fileExists(P(root, L"edvr_edlaunch.txt")),
              "a missing EDLaunch.exe is restored from EDLaunch_orig.exe: " + err);
        writeAll(ed, "live");
        writeAll(orig, "saved-without-marker");
        check(!installEdLaunchShim(self, product, &err) && readAll(ed) == "live" && readAll(orig) == "saved-without-marker",
              "an EDLaunch_orig.exe with no marker still refuses the install and changes nothing: " + err);
        check(removeEdLaunchShim(product, &err) && readAll(ed) == "live" && readAll(orig) == "saved-without-marker",
              "remove with no marker leaves the live file and the saved file alone: " + err);
        DeleteFileW(orig.c_str());
    }

    // A store update replaces the stand-in after it was installed: turning the stand-in off keeps the
    // store's file and drops the stale saved copy, marker and mode.
    {
        const std::wstring root = P(tree, L"shim-store\\Elite");
        const std::wstring ed = P(root, L"EDLaunch.exe");
        const std::wstring orig = P(root, L"EDLaunch_orig.exe");
        const std::wstring product = P(root, L"Products\\elite-dangerous-odyssey-64");
        const std::wstring self = P(tree, L"shim-store-launcher.exe");
        writeAll(ed, "frontier-old");
        writeAll(P(product, L"EliteDangerous64.exe"), "x");
        writeAll(self, "our-binary");
        std::string err;
        check(installEdLaunchShim(self, product, &err) && writeEdLaunchMode(product, false) && readAll(ed) == "our-binary",
              "the stand-in is installed for the store-update case: " + err);
        // A live file that cannot be read is not taken for a store update: the saved original stays.
        HANDLE sealed = CreateFileW(ed.c_str(), GENERIC_READ, 0, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        check(sealed != INVALID_HANDLE_VALUE && !removeEdLaunchShim(product, &err),
              "remove refuses while EDLaunch.exe cannot be read: " + err);
        if (sealed != INVALID_HANDLE_VALUE) CloseHandle(sealed);
        check(readAll(ed) == "our-binary" && readAll(orig) == "frontier-old" && fileExists(P(root, L"edvr_edlaunch.txt")),
              "an unreadable EDLaunch.exe leaves the stand-in, the saved original and the marker in place");
        writeAll(ed, "frontier-new");
        check(removeEdLaunchShim(product, &err) && readAll(ed) == "frontier-new" && !fileExists(orig) &&
                  !fileExists(P(root, L"edvr_edlaunch.txt")) && !fileExists(P(root, L"edvr_launch_mode.txt")),
              "a live EDLaunch.exe the store replaced is kept and the stale saved copy, marker and mode are removed: " + err);
        // With the live file gone, a saved copy with no marker is not restored.
        DeleteFileW(ed.c_str());
        writeAll(orig, "saved-without-marker");
        check(removeEdLaunchShim(product, &err) && !fileExists(ed) && readAll(orig) == "saved-without-marker",
              "with no live EDLaunch.exe and no marker, the saved copy is left alone: " + err);
    }

    // The Frontier store's own layout: the game under AppData, EDLaunch under Program Files, and
    // nothing above the game folder that leads to it.
    const std::wstring apart = P(tree, L"AppData\\Frontier_Developments\\Products\\elite-dangerous-odyssey-64");
    writeAll(P(apart, L"EliteDangerous64.exe"), "x");
    const std::wstring programFiles = P(tree, L"Program Files (x86)\\Frontier");
    writeAll(P(programFiles, L"EDLaunch\\EDLaunch.exe"), "x");
    check(findEdLaunch(apart).empty(), "the store's game folder has no EDLaunch.exe above it, so walking up cannot be enough");
    const std::vector<std::wstring> storeRoots = {L"", P(tree, L"NotInstalledHere"), programFiles};
    const std::vector<std::wstring> noRoots;
    const LaunchRoute apartRoute = routeFor(L"Frontier launcher", apart, true, &storeRoots);
    check(apartRoute.kind == RouteKind::Frontier && apartRoute.exe == P(programFiles, L"EDLaunch\\EDLaunch.exe") &&
              apartRoute.workDir == P(programFiles, L"EDLaunch") && apartRoute.args == L"/autorun /autoquit /edo /vr" && apartRoute.carriesMode,
          "Frontier with the game under AppData finds EDLaunch in the launcher's install folder");
    check(routeFor(L"Frontier launcher", apart, true, &noRoots).kind == RouteKind::None, "and has no route when no install folder holds one");
    check(routeFor(L"Folder you chose", apart, true, &storeRoots).kind == RouteKind::None,
          "a picked folder does not borrow the store's EDLaunch, which would start the store's own copy");
    wchar_t programFilesEnv[MAX_PATH]{};
    if (GetEnvironmentVariableW(L"ProgramFiles", programFilesEnv, MAX_PATH)) {
        const std::wstring expected = P(programFilesEnv, L"Frontier");
        const std::vector<std::wstring> machineRoots = frontierLauncherRoots();
        check(std::find(machineRoots.begin(), machineRoots.end(), expected) != machineRoots.end(),
              "frontierLauncherRoots holds the default install folder under Program Files");
    }

    // Starting records and never opens anything.
    Recorder rec;
    std::string err;
    check(startRoute(steam, rec.ops(), false, &err) && rec.uris.size() == 1 && rec.uris[0] == L"steam://rungameid/359320" && rec.spawns.empty(), "Steam is started by opening exactly the Steam address, and spawns nothing: " + err);
    check(startRoute(epic, rec.ops(), false, &err) && rec.uris.size() == 2 && rec.uris[1] == epic.uri && rec.spawns.empty(), "Epic is started by opening exactly the Epic address");
    Recorder wine;
    RouteOps wineOps = wine.ops();
    wineOps.underWine = true;
    check(startRoute(steam, wineOps, false, &err) && wine.uris == std::vector<std::wstring>{L"steam://launch/359320/VR"} &&
              wine.spawns.empty(),
          "Play VR asks native Steam for Elite's VR launch option under Wine");
    const LaunchRoute steamFlat = routeFor(L"Steam", products, false);
    wine.uris.clear();
    check(startRoute(steamFlat, wineOps, false, &err) && wine.uris == std::vector<std::wstring>{L"steam://launch/359320/option1"} &&
              wine.spawns.empty(),
          "Play flat asks native Steam for Elite's desktop launch option under Wine");
    check(startRoute(epic, wineOps, false, &err) && wine.uris.size() == 2 && wine.uris.back() == epic.uri && wine.spawns.empty(),
          "Epic under Wine keeps its own launch address");
    check(!startRoute(steam, wineOps, true, &err) && contains(err, "administrator") && wine.uris.size() == 2 && wine.spawns.empty(),
          "an elevated launcher under Wine refuses Steam before opening any address");
    check(startRoute(vr, rec.ops(), false, &err) && rec.spawns.size() == 1 && rec.spawns[0].exe == vr.exe && rec.spawns[0].args == vr.args && rec.spawns[0].dir == vr.workDir && rec.uris.size() == 2,
          "Frontier is started by spawning EDLaunch.exe with its flags, and opens no address");
    Recorder refused;
    check(!startRoute(steam, refused.ops(), true, &err) && contains(err, "administrator") && refused.uris.empty() && refused.spawns.empty(), "an elevated launcher refuses to start Steam: " + err);
    check(!startRoute(epic, refused.ops(), true, &err) && !startRoute(vr, refused.ops(), true, &err) && refused.uris.empty() && refused.spawns.empty(), "and Epic and Frontier, with nothing opened or spawned");
    check(!startRoute(none, refused.ops(), false, &err) && contains(err, "EDLaunch.exe") && refused.uris.empty() && refused.spawns.empty(), "a route with none starts nothing: " + err);
    RouteOps failing;
    failing.openUri = [](const std::wstring&) { return false; };
    failing.spawn = [](const std::wstring&, const std::wstring&, const std::wstring&) { return false; };
    check(!startRoute(steam, failing, false, &err) && !startRoute(vr, failing, false, &err), "an address Windows will not open, or a program that will not start, is a failure");
    const RouteOps real = realRouteOps();
    check(real.openUri && real.spawn, "the real ops exist (and are not called by this rig)");
    check(real.underWine == runningUnderWine(), "the real route ops use the host's Wine detection");
}

struct Events {
    std::vector<WatchEvent> list;
    bool has(WatchEvent e) const {
        for (WatchEvent x : list) if (x == e) return true;
        return false;
    }
};

void testWatcher() {
    section("watcher");
    endFakes();
    const std::wstring dir = fresh("watch");
    const std::wstring ed = P(g_fakes, kFakeEd), game = P(g_fakes, kFakeGame);
    check(exists(ed) && exists(game), "the fake programs were built");
    WatchNames names;
    names.game = kFakeGame;
    names.edlaunch = kFakeEd;
    WatchTiming timing;
    timing.pollMs = 40;
    timing.startupWaitMs = 1500;
    timing.closeWaitMs = 800;

    // The process list helper itself.
    {
        HANDLE g = startProgram(game, L"--run-ms 3000");
        Sleep(150);
        std::vector<unsigned long> pids;
        check(pidsNamed(kFakeGame, &pids) && pids.size() == 1 && pids[0] == GetProcessId(g), "pidsNamed finds the process by its exe name");
        check(pidsNamed(L"ED_UP_FAKE_GAME.EXE", &pids) && pids.size() == 1, "and the match ignores case");
        check(pidsNamed(kFakeEd, &pids) && pids.empty(), "and finds nothing for a name nobody runs");
        endProgram(g);
    }

    // The game runs and exits; EDLaunch is asked to close, and goes.
    {
        const std::wstring log = P(dir, L"a-ed.log");
        HANDLE e = startProgram(ed, L"--obey-close --log \"" + log + L"\"");
        HANDLE g = startProgram(game, L"--run-ms 700");
        Events ev;
        const WatchOutcome out = watchLaunch(names, timing, nullptr, [&](WatchEvent x) { ev.list.push_back(x); });
        check(out.kind == WatchOutcome::Kind::GameRan && out.askedEdlaunchToClose && out.edlaunchClosed, "game ran, EDLaunch was asked to close and left");
        check(ev.has(WatchEvent::GameSeen) && ev.has(WatchEvent::GameExited) && ev.list.size() == 2 && ev.list[0] == WatchEvent::GameSeen, "the events were: game seen, then game exited");
        check(contains(logText(log), "WM_CLOSE") && contains(logText(log), "exiting"), "the fake EDLaunch's own log shows the WM_CLOSE arriving: " + logText(log));
        check(WaitForSingleObject(e, 3000) == WAIT_OBJECT_0, "and the process is gone");
        CloseHandle(e);
        CloseHandle(g);
    }
    // EDLaunch leaves by itself and the game never starts.
    {
        const std::wstring log = P(dir, L"b-ed.log");
        HANDLE e = startProgram(ed, L"--run-ms 500 --log \"" + log + L"\"");
        Events ev;
        const WatchOutcome out = watchLaunch(names, timing, nullptr, [&](WatchEvent x) { ev.list.push_back(x); });
        check(out.kind == WatchOutcome::Kind::EdlaunchLeft && !out.askedEdlaunchToClose, "EDLaunch exited with no game: the watcher stops, and did not ask for anything to close");
        check(ev.has(WatchEvent::WaitingForGame) && !ev.has(WatchEvent::GameSeen), "having said it was waiting, and never having seen the game");
        check(!contains(logText(log), "WM_CLOSE"), "no WM_CLOSE reached it");
        CloseHandle(e);
    }
    // EDLaunch stays with no game: the watcher keeps waiting and leaves it alone.
    {
        const std::wstring log = P(dir, L"c-ed.log");
        HANDLE e = startProgram(ed, L"--log \"" + log + L"\"");
        std::atomic<bool> cancel{false};
        std::thread stopper([&]() {
            Sleep(900);
            cancel = true;
        });
        Events ev;
        const DWORD began = GetTickCount();
        const WatchOutcome out = watchLaunch(names, timing, &cancel, [&](WatchEvent x) { ev.list.push_back(x); });
        const DWORD took = GetTickCount() - began;
        stopper.join();
        check(out.kind == WatchOutcome::Kind::Cancelled && took >= 800, "with EDLaunch up and no game the watcher kept waiting until it was cancelled (" + std::to_string(took) + " ms)");
        check(ev.has(WatchEvent::WaitingForGame), "and said it was waiting");
        check(stillRunning(e) && !contains(logText(log), "WM_CLOSE"), "EDLaunch is still running and was never asked to close");
        endProgram(e);
    }
    // Nothing appears at all.
    {
        WatchTiming quick = timing;
        quick.startupWaitMs = 400;
        const DWORD began = GetTickCount();
        const WatchOutcome out = watchLaunch(names, quick, nullptr, nullptr);
        const DWORD took = GetTickCount() - began;
        // The allowance counts the watcher's sleeps, not its process-list reads, and on a loaded CI runner
        // those reads stretched this 400 ms allowance to 4.2 s. So the upper bound only shows that the short
        // allowance was used rather than the two-minute default; the lower bound shows it was waited out.
        check(out.kind == WatchOutcome::Kind::NeverStarted && took >= 350 && took < 60000, "neither EDLaunch nor the game: it waits out the allowance and says so (" + std::to_string(took) + " ms)");
    }
    // The game runs and exits, and EDLaunch ignores the request: it is left running.
    {
        const std::wstring log = P(dir, L"e-ed.log");
        HANDLE e = startProgram(ed, L"--log \"" + log + L"\"");
        HANDLE g = startProgram(game, L"--run-ms 500");
        WatchTiming shortClose = timing;
        shortClose.closeWaitMs = 500;
        const WatchOutcome out = watchLaunch(names, shortClose, nullptr, nullptr);
        check(out.kind == WatchOutcome::Kind::GameRan && out.askedEdlaunchToClose && !out.edlaunchClosed, "an EDLaunch that stays after being asked is reported as still open");
        check(contains(logText(log), "WM_CLOSE") && stillRunning(e), "it received the request and was not ended by the watcher");
        endProgram(e);
        CloseHandle(g);
    }
    // Cancelled while the game runs: everything is left running.
    {
        const std::wstring log = P(dir, L"f-ed.log");
        HANDLE e = startProgram(ed, L"--obey-close --log \"" + log + L"\"");
        HANDLE g = startProgram(game, L"--run-ms 20000");
        std::atomic<bool> cancel{false};
        std::thread stopper([&]() {
            Sleep(500);
            cancel = true;
        });
        Events ev;
        const WatchOutcome out = watchLaunch(names, timing, &cancel, [&](WatchEvent x) { ev.list.push_back(x); });
        stopper.join();
        check(out.kind == WatchOutcome::Kind::Cancelled && ev.has(WatchEvent::GameSeen) && !ev.has(WatchEvent::GameExited), "cancelled with the game running: it had seen the game and never saw it end");
        check(stillRunning(e) && stillRunning(g) && !contains(logText(log), "WM_CLOSE"), "the game and EDLaunch are both still running, and nothing was posted");
        endProgram(e);
        endProgram(g);
    }
    // A game that is already running when Play is pressed is seen at once.
    {
        HANDLE g = startProgram(game, L"--run-ms 400");
        Events ev;
        const WatchOutcome out = watchLaunch(names, timing, nullptr, [&](WatchEvent x) { ev.list.push_back(x); });
        check(out.kind == WatchOutcome::Kind::GameRan && !out.askedEdlaunchToClose && out.edlaunchClosed, "a game with no EDLaunch beside it: seen, ended, and nothing to close");
        CloseHandle(g);
    }
    endFakes();
}

// ---- the session: the window's behaviour without a window -----------------------------------------------

class Forward : public HttpClient {
public:
    explicit Forward(ScriptedHttp* target) : target_(target) {}
    HttpResponse get(const HttpRequest& request) override {
        static std::mutex lock;
        std::lock_guard<std::mutex> guard(lock);
        return target_->get(request);
    }

private:
    ScriptedHttp* target_;
};

struct Ui {
    std::mutex m;
    std::vector<std::function<void()>> queue;
    int changed = 0, switched = 0, closed = 0;
    std::vector<bool> aside;
    std::vector<std::wstring> restarted;

    void post(std::function<void()> f) {
        std::lock_guard<std::mutex> l(m);
        queue.push_back(std::move(f));
    }
    // The window's thread: runs what the workers posted until `done` or the time runs out.
    bool pump(const std::function<bool()>& done, unsigned timeoutMs = 20000) {
        const DWORD end = GetTickCount() + timeoutMs;
        for (;;) {
            std::vector<std::function<void()>> jobs;
            {
                std::lock_guard<std::mutex> l(m);
                jobs.swap(queue);
            }
            for (auto& j : jobs) j();
            if (done()) return true;
            if (static_cast<int>(GetTickCount() - end) > 0) return false;
            Sleep(5);
        }
    }
};

SessionEnv envFor(Ui* ui, ScriptedHttp* http, const std::wstring& base, bool canonical, const std::wstring& selfExe) {
    SessionEnv e;
    e.roots.dataRoot = base;
    e.roots.canonical = canonical;
    e.selfExe = selfExe;
    e.keys = g_testKeys;
    e.apiBase = kApi;
    e.makeHttp = [http]() { return std::unique_ptr<HttpClient>(new Forward(http)); };
    e.post = [ui](std::function<void()> f) { ui->post(std::move(f)); };
    e.changed = [ui]() { ++ui->changed; };
    e.payloadSwitched = [ui]() { ++ui->switched; return true; };
    e.closeWindow = [ui]() { ++ui->closed; };
    e.windowAside = [ui](bool aside) { ui->aside.push_back(aside); };
    e.startNewLauncher = [ui](const std::wstring& exe, const std::atomic<bool>&) {
        ui->post([ui, exe]() { ui->restarted.push_back(exe); });
        return true;
    };
    return e;
}

void testSession() {
    section("session");
    const Rel a = loadRel("relA"), b = loadRel("relB"), schema3 = loadRel("relSchema4", false);

    // Wine accepting an address does not establish that Steam handled it.
    // Inject a deterministic NeverStarted watcher so session handoff checks do not race
    // real CreateToolhelp32Snapshot process enumeration under parallel CI rigs (#320).
    const auto neverStartedWatch = [](const WatchNames&, const WatchTiming&, const std::atomic<bool>*,
                                      const std::function<void(WatchEvent)>&) {
        return WatchOutcome{WatchOutcome::Kind::NeverStarted, false};
    };
    for (bool accepted : {true, false}) {
        const std::wstring base = fresh(accepted ? "sess-steam-proton-handoff" : "sess-steam-proton-failed");
        ScriptedHttp http;
        Ui ui;
        SessionEnv env = envFor(&ui, &http, base, true, P(base, L"self.exe"));
        env.watchGame = neverStartedWatch;
        LauncherSession session(std::move(env));
        session.setCloseAfterStart(true);
        const std::wstring live = settingsPathFor(base, "vr");
        const char* selected = "[fix]\nsun_glare = vivid\n";
        const char* original = "[fix]\nsun_glare = stock\n";
        SettingsModel settings;
        check(writeAll(live, selected) && settings.load(base) && settings.savePreset(L"Travel") &&
                  writeAll(live, original),
              "save a preset that differs from the live settings");
        std::wstring uri;
        bool openAtHandoff = false;
        RouteOps ops;
        ops.underWine = true;
        ops.openUri = [&](const std::wstring& requested) {
            uri = requested;
            openAtHandoff = ui.closed == 0 && readAll(live) == selected;
            return accepted;
        };
        const WatchNames missing{L"ed_up_absent_game.exe", L"ed_up_absent_frontier.exe"};
        const WatchTiming timing{10, 60, 10};
        const auto activate = [&](std::string*, std::function<void(bool)>* finish) {
            return settings.load(base, "vr", {}, L"Travel") && settings.activatePreset(finish);
        };
        session.beginPlay(L"Steam", base, true, false, ops, missing, timing, {}, activate);
        check(uri == L"steam://launch/359320/VR" && openAtHandoff,
              "Steam receives the VR request with the chosen preset applied while ED-UP is still open");
        if (accepted) {
            check(contains(session.playLine(), "Proton is waiting") &&
                      ui.pump([&]() { return !session.playing(); }) &&
                      ui.closed == 0 && !session.gameStarted() && contains(session.playLine(), "Steam did not start Elite"),
                  "a request accepted by the shell without a game leaves ED-UP open and explains the fallback: " + session.playLine());
            const std::wstring flat = settingsPathFor(base, "flat");
            Ui headless;
            SessionEnv flatEnv = envFor(&headless, &http, base, true, P(base, L"self.exe"));
            flatEnv.watchGame = neverStartedWatch;
            LauncherSession flatSession(std::move(flatEnv));
            GameInstall game;
            game.dir = base;
            game.source = L"Steam";
            bool flatAtHandoff = false;
            ops.openUri = [&](const std::wstring& requested) {
                flatAtHandoff = requested == L"steam://launch/359320/option1" &&
                                readAll(flat) == original && readAll(live) == selected;
                return true;
            };
            beginHeadlessPlay(flatSession, game, false, ops, missing, timing);
            check(flatAtHandoff,
                  "headless Flat uses Default when it would otherwise inherit the active VR preset");
            check(headless.pump([&]() { return !flatSession.playing(); }) &&
                      headless.closed == 0 && !flatSession.gameStarted(),
                  "an accepted headless Steam request still waits for Elite to start");
        } else {
            check(ui.closed == 0 && !session.playing() && !session.gameStarted(),
                  "a failed Steam handoff leaves the window open for retry");
            check(readAll(live) == original && !fileExists(savedDefaultPath(base, "vr")) &&
                      !fileExists(activePresetNamePath(base, "vr")) &&
                      !fileExists(activePresetAppliedPath(base, "vr")),
                  "a failed Steam handoff restores the live settings and removes the unused snapshot and markers");
        }
    }

    // Headless Flat must not create edup-flat.ini when no named VR preset is active, even if a stale
    // presets\vr\default.ini exists without active.txt.
    {
        const std::wstring base = fresh("sess-headless-flat-follows");
        const std::wstring live = settingsPathFor(base, "vr");
        const std::wstring flat = settingsPathFor(base, "flat");
        const std::wstring staleDefault = savedDefaultPath(base, "vr");
        check(writeAll(live, "[fix]\nsun_glare = stock\n") &&
                  writeAll(staleDefault, "[fix]\nsun_glare = vivid\n"),
              "seed VR INI with a stale default.ini and no active preset");
        ScriptedHttp http;
        Ui headless;
        SessionEnv flatEnv = envFor(&headless, &http, base, true, P(base, L"self.exe"));
        flatEnv.watchGame = neverStartedWatch;
        LauncherSession flatSession(std::move(flatEnv));
        GameInstall game;
        game.dir = base;
        game.source = L"Steam";
        RouteOps ops;
        ops.underWine = true;
        bool flatAtHandoff = false;
        ops.openUri = [&](const std::wstring& requested) {
            flatAtHandoff = requested == L"steam://launch/359320/option1" && !fileExists(flat);
            return true;
        };
        const WatchNames missing{L"ed_up_absent_game.exe", L"ed_up_absent_frontier.exe"};
        const WatchTiming timing{10, 60, 10};
        beginHeadlessPlay(flatSession, game, false, ops, missing, timing);
        check(flatAtHandoff && !fileExists(flat),
              "headless Flat leaves edup-flat.ini absent when no named VR preset is active");
        check(headless.pump([&]() { return !flatSession.playing(); }),
              "headless Flat test completes cleanly");
    }

    // A first start with a release out: the payload is none, the check offers A, and nothing downloads until Update.
    {
        const std::wstring base = fresh("sess-a");
        const std::wstring self = P(base, L"self.exe");
        writeAll(self, "the running launcher");
        ScriptedHttp http;
        http.replies[latestUrl()] = ok(releaseJson(a), "\"etag-A\"");
        serveRelease(&http, a);
        Ui ui;
        {
            bool draftOpen = true;
            SessionEnv env = envFor(&ui, &http, base, true, self);
            env.canBeginUpdate = [&]() { return !draftOpen; };
            LauncherSession session(env);
            check(session.payloadState() == PayloadState::Loading && session.checkState() == CheckState::NotYet, "before start the payload is loading and nothing has been asked");
            session.start();
            check(ui.pump([&]() { return session.payloadState() != PayloadState::Loading && session.checkState() == CheckState::Available; }), "the payload resolves and the check finishes");
            check(session.payloadState() == PayloadState::None && session.payload().firstRun, "with nothing adopted the payload is none, quietly");
            check(session.updateLine() == "ED-UP 1.0.0 is available." && !session.updating(), "the line says an update is available: " + session.updateLine());
            check(http.count("ed-up-core") == 0 && http.count("ed-up-dlss") == 0 && http.count("ed-up-launcher") == 0, "nothing was downloaded before Update was pressed");
            check(names(settingsFor(base).cacheDir).empty(), "and the cache is empty");
            check(ui.changed > 0 && ui.switched == 0, "the window was told about each change and the payload has not switched");

            session.beginUpdate();
            check(!session.updating() && http.count("ed-up-core") == 0, "an open draft defers the update");
            draftOpen = false;
            session.beginUpdate();
            check(session.updating(), "Update marks the session busy at once");
            check(ui.pump([&]() { return ui.switched == 1; }), "the update fills the cache, adopts the manifest and switches the payload");
            check(!session.updating() && session.payloadState() == PayloadState::Ready && session.payload().version == "v1.0.0", "the payload is ready, at v1.0.0: " + session.updateLine());
            const void* data = nullptr;
            size_t size = 0;
            check(payloadItem("graphics", &data, &size) && std::string(static_cast<const char*>(data), size) == "graphics one", "payloadItem serves the update's files");
            LauncherState state;
            state.load(P(settingsFor(base).launcherDir, L"launcher.ini"), nullptr);
            check(state.currentManifest() == sha(a.manifestBytes) && state.highestIssued() == 1794000000, "launcher.ini names the adopted manifest");
            check(readAll(self) == "the running launcher" && ui.closed == 0 && ui.restarted.empty(), "release A has no launcher: the exe was not touched and nothing restarted");
            check(session.updateLine() == "ED-UP 1.0.0 is ready to install.", "the line says the update is ready: " + session.updateLine());
        }
        resetPayloadFiles();
    }

    // A failed check is one quiet line, and Update does nothing.
    {
        const std::wstring base = fresh("sess-fail");
        ScriptedHttp http;
        Reply down;
        down.transportOk = false;
        down.error = "no route";
        http.replies[latestUrl()] = down;
        Ui ui;
        LauncherSession session(envFor(&ui, &http, base, true, P(base, L"self.exe")));
        session.start();
        // The payload loads on a worker of its own: wait for it too, or a check that finishes first leaves it Loading.
        check(ui.pump([&]() { return session.checkState() == CheckState::Skipped && session.payloadState() != PayloadState::Loading; }), "an unreachable GitHub ends the check as skipped");
        check(contains(session.updateLine(), "could not be reached") && session.updateLine().back() == '.', "with one sentence: " + session.updateLine());
        // The payload loads on its own worker, which can finish after the check under load.
        check(ui.pump([&]() { return session.payloadState() != PayloadState::Loading; }), "the payload load finishes");
        session.beginUpdate();
        check(!session.updating() && http.count("ed-up-core") == 0, "Update does nothing when there is nothing to update");
        check(session.payloadState() == PayloadState::None, "and the payload stays none");
    }

    // Release candidates: saved, and asked again against the list.
    {
        const std::wstring base = fresh("sess-rc");
        ScriptedHttp http;
        http.replies[latestUrl()] = ok(releaseJson(a), "\"etag-A\"");
        http.replies[listUrl()] = ok("[" + releaseJson(b) + "]", "\"etag-L\"");
        serveRelease(&http, a);
        serveRelease(&http, b);
        Ui ui;
        LauncherSession session(envFor(&ui, &http, base, false, P(base, L"self.exe")));
        session.start();
        check(ui.pump([&]() { return session.checkState() == CheckState::Available; }) && !session.includeReleaseCandidates() && session.check().tag == "v1.0.0", "stable reads /releases/latest");
        session.setIncludeReleaseCandidates(true);
        check(session.includeReleaseCandidates() && ui.pump([&]() { return session.checkState() == CheckState::Available && session.check().tag == "v1.1.0"; }), "ticking the box re-checks against the release list");
        LauncherState state;
        state.load(P(settingsFor(base).launcherDir, L"launcher.ini"), nullptr);
        check(state.channel() == "rc", "and the choice is saved in launcher.ini");
        LauncherSession again(envFor(&ui, &http, base, false, P(base, L"self.exe")));
        again.start();
        check(again.includeReleaseCandidates(), "a later start begins on the saved channel");
        ui.pump([&]() { return again.checkState() == CheckState::Available; });
        resetPayloadFiles();
    }

    // Change channels before the first check's queued result reaches the window.
    {
        const std::wstring base = fresh("sess-channel-in-flight");
        ScriptedHttp http;
        http.replies[latestUrl()] = ok(releaseJson(a));
        http.replies[listUrl()] = ok("[" + releaseJson(b) + "]");
        serveRelease(&http, a);
        serveRelease(&http, b);
        Ui ui;
        LauncherSession* observed = nullptr;
        bool stableOfferOnRc = false;
        SessionEnv env = envFor(&ui, &http, base, false, P(base, L"self.exe"));
        env.changed = [&]() {
            stableOfferOnRc |= observed->includeReleaseCandidates() && observed->checkState() == CheckState::Available &&
                               observed->check().tag == "v1.0.0";
        };
        LauncherSession session(env);
        observed = &session;
        session.start();
        session.setIncludeReleaseCandidates(true);
        check(ui.pump([&]() { return session.checkState() == CheckState::Available; }) &&
                  session.check().tag == "v1.1.0" && !stableOfferOnRc,
              "a stable check still in flight cannot offer a release on the RC channel");
        resetPayloadFiles();
    }

    // Downloaded bytes can be retained without adopting a release from the abandoned channel.
    {
        const std::wstring base = fresh("sess-channel-downloaded");
        ScriptedHttp http;
        http.replies[latestUrl()] = ok(releaseJson(a));
        http.replies[listUrl()] = ok("[" + releaseJson(b) + "]");
        serveRelease(&http, a);
        serveRelease(&http, b);
        Ui ui;
        // Let the release check reach the window while the startup payload result is still queued.
        std::mutex startupMutex;
        std::condition_variable startupReady;
        std::function<void()> startupPayload;
        bool startupPosted = false;
        SessionEnv env = envFor(&ui, &http, base, false, P(base, L"self.exe"));
        const auto makeHttp = env.makeHttp;
        env.makeHttp = [&]() {
            std::unique_lock<std::mutex> lock(startupMutex);
            startupReady.wait_for(lock, std::chrono::seconds(5), [&]() { return startupPosted; });
            return makeHttp();
        };
        env.post = [&](std::function<void()> job) {
            {
                std::lock_guard<std::mutex> lock(startupMutex);
                if (!startupPosted) {
                    startupPayload = std::move(job);
                    startupPosted = true;
                    startupReady.notify_one();
                    return;
                }
            }
            ui.post(std::move(job));
        };
        LauncherSession session(std::move(env));
        session.start();
        check(ui.pump([&]() { return session.checkState() == CheckState::Available; }) &&
                  session.payloadState() == PayloadState::Loading,
              "stable can offer a patch while the initial payload scan is pending");
        session.beginUpdate();
        const UpdaterSettings settings = settingsFor(base);
        PayloadCache cache(settings.cacheDir);
        const ULONGLONG deadline = GetTickCount64() + 5000;
        while (!cache.hasAll(a.manifest) && GetTickCount64() < deadline) Sleep(5);
        check(cache.hasAll(a.manifest), "the stable files reached the cache before the window accepted the download");
        session.setIncludeReleaseCandidates(true);
        check(ui.pump([&]() { return !session.updating() && session.checkState() == CheckState::Available &&
                                     session.check().tag == "v1.1.0"; }),
              "changing channel during Download rechecks the RC channel");
        LauncherState state;
        check(state.load(P(settings.launcherDir, L"launcher.ini"), nullptr) && state.channel() == "rc" &&
                  state.currentManifest().empty() && !session.payload().ok && ui.switched == 0,
              "the abandoned channel was neither adopted on disk nor offered for Install");
        {
            std::lock_guard<std::mutex> lock(startupMutex);
            if (startupPayload) ui.post(std::move(startupPayload));
        }
        check(ui.pump([&]() { return session.payloadState() == PayloadState::None; }),
              "abandoning the download still lets the startup scan finish");
        resetPayloadFiles();
    }

    // Leaving the selected channel also abandons a downloaded launcher.
    {
        const std::wstring base = fresh("sess-self-channel");
        const std::wstring exe = P(P(base, L"launcher"), L"ed-up-launcher.exe");
        check(writeAll(exe, "the old launcher"), "prepare a launcher to update");
        ScriptedHttp http;
        http.replies[latestUrl()] = ok(releaseJson(b));
        http.replies[listUrl()] = ok("[" + releaseJson(a) + "]");
        serveRelease(&http, a);
        serveRelease(&http, b);
        Ui ui;
        LauncherSession session(envFor(&ui, &http, base, true, exe));
        session.start();
        check(ui.pump([&]() { return session.checkState() == CheckState::Available; }) &&
                  session.check().launcherNeedsUpdate,
              "stable offers a launcher update");
        session.beginUpdate();
        session.setIncludeReleaseCandidates(true);
        check(ui.pump([&]() { return ui.closed != 0 ||
                                     (!session.updating() && session.checkState() == CheckState::Available); }) &&
                  session.check().tag == "v1.0.0" && readAll(exe) == "the old launcher" &&
                  ui.restarted.empty() && ui.closed == 0,
              "changing channels during a launcher download keeps the running executable and rechecks");
        resetPayloadFiles();
    }

    // Self-update: the launcher first, then a restart that carries on without being asked again.
    {
        const std::wstring base = fresh("sess-self");
        const std::wstring exe = P(P(base, L"launcher"), L"ed-up-launcher.exe");
        writeAll(exe, "the old launcher");
        ScriptedHttp http;
        http.replies[latestUrl()] = ok(releaseJson(b), "\"etag-B\"");
        serveRelease(&http, b);
        Ui ui;
        {
            LauncherSession session(envFor(&ui, &http, base, true, exe));
            session.start();
            check(ui.pump([&]() { return session.checkState() == CheckState::Available; }) && session.check().launcherNeedsUpdate, "B offers a newer launcher");
            session.beginUpdate();
            check(ui.pump([&]() { return ui.closed == 1; }), "the update replaces the launcher, starts the new one and closes this window");
            check(readAll(exe) == readAll(P(b.dir, L"ed-up-launcher.exe")) && readAll(oldLauncherPath(exe)) == "the old launcher", "the new launcher is at its path and the old one at .old");
            check(ui.restarted.size() == 1 && ui.restarted[0] == exe, "the replacement was started from the same path");
            check(http.count("ed-up-core") == 0 && ui.switched == 0, "and the payload download waits for the restarted launcher");
        }
        // The restarted launcher: --updated, so it continues into the update by itself.
        {
            Ui ui2;
            SessionEnv env = envFor(&ui2, &http, base, true, exe);
            env.updatedFlag = true;
            LauncherSession session(env);
            session.start();
            check(ui2.pump([&]() { return ui2.switched == 1; }), "after the restart the update continues with no further press");
            check(session.payloadState() == PayloadState::Ready && ui2.closed == 0 && ui2.restarted.empty(), "and does not replace the launcher a second time");
        }
        resetPayloadFiles();
    }
    // An unsuccessful handoff leaves the old window with a way to continue.
    {
        const std::wstring base = fresh("sess-self-restart-refused");
        const std::wstring exe = P(P(base, L"launcher"), L"ed-up-launcher.exe");
        check(writeAll(exe, "the old launcher"), "prepare a launcher whose replacement will decline the handoff");
        ScriptedHttp http;
        http.replies[latestUrl()] = ok(releaseJson(b));
        serveRelease(&http, b);
        Ui ui;
        SessionEnv env = envFor(&ui, &http, base, true, exe);
        env.startNewLauncher = [](const std::wstring&, const std::atomic<bool>&) { return false; };
        LauncherSession session(env);
        session.start();
        check(ui.pump([&]() { return session.checkState() == CheckState::Available; }) &&
                  session.check().launcherNeedsUpdate,
              "the release offers a launcher replacement");
        session.beginUpdate();
        check(ui.pump([&]() { return !session.updating(); }) && ui.closed == 0 && ui.switched == 0 &&
                  contains(session.updateLine(), "start ED-UP again") &&
                  readAll(exe) == readAll(P(b.dir, L"ed-up-launcher.exe")),
              "a declined handoff leaves the window open and points to the updated launcher on disk");
        resetPayloadFiles();
    }
    // A launcher that is still not the manifest's after the restart does not loop.
    {
        const std::wstring base = fresh("sess-loop");
        const std::wstring exe = P(P(base, L"launcher"), L"ed-up-launcher.exe");
        writeAll(exe, "a launcher that differs");
        ScriptedHttp http;
        http.replies[latestUrl()] = ok(releaseJson(b), "\"etag-B\"");
        serveRelease(&http, b);
        http.replies[latestUrl()] = ok(releaseJson(b));
        auto managed = [&](Ui* ui, ScriptedHttp* server, const wchar_t* game) {
            SessionEnv env = envFor(ui, server, base, true, exe);
            env.managedLinuxLauncher = true;
            env.selectedGameDir = [path = std::wstring(game)]() { return path; };
            return env;
        };
        {
            Ui ui;
            std::wstring game = L"C:\\OtherElite";
            SessionEnv env = managed(&ui, &http, L"C:\\OtherElite");
            env.selectedGameDir = [&]() { return game; };
            LauncherSession session(env);
            session.start();
            check(ui.pump([&]() { return session.checkState() == CheckState::Available; }),
                  "a managed launcher offers the signed release");
            game = L"C:\\Elite";
            session.selectedGameChanged();
            session.beginUpdate();
            check(ui.pump([&]() { return ui.closed == 1; }), "the managed launcher swaps and asks the host to restart");
        }

        const std::wstring pending = P(settingsFor(base).launcherDir, L"pending-linux-update");
        {
            const std::string earlier = readAll(pending);
            const std::wstring retryBase = fresh("sess-managed-failed-swap");
            const std::wstring retryDir = settingsFor(retryBase).launcherDir;
            const std::wstring retryExe = P(retryDir, L"ed-up-launcher.exe");
            const std::wstring retryPending = P(retryDir, L"pending-linux-update");
            check(writeAll(retryExe, readAll(exe)) && writeAll(retryPending, earlier),
                  "the retry starts with the prior executable and pending patch on disk");
            const Rel next = loadRel("relD");
            ScriptedHttp newer;
            serveRelease(&newer, next);
            newer.replies[latestUrl()] = ok(releaseJson(next));
            Ui ui;
            SessionEnv env = envFor(&ui, &newer, retryBase, true, retryExe);
            env.managedLinuxLauncher = true;
            env.selectedGameDir = []() { return L"C:\\Elite"; };
            env.move = [](const std::wstring&, const std::wstring&) { return false; };
            LauncherSession session(env);
            session.start();
            check(ui.pump([&]() { return session.checkState() == CheckState::Available; }) &&
                      session.check().launcherNeedsUpdate,
                  "a newer launcher is available while the earlier patch is still pending");
            session.beginUpdate();
            check(ui.pump([&]() { return !session.updating(); }) && ui.closed == 0 &&
                      readAll(retryPending) == earlier && !earlier.empty(),
                  "a failed launcher swap leaves the earlier pending patch request in place");
        }
        {
            const Rel c = loadRel("relC");
            ScriptedHttp newer;
            serveRelease(&newer, c);
            newer.replies[latestUrl()] = ok(releaseJson(c));
            Ui ui;
            LauncherSession session(managed(&ui, &newer, L"C:\\Elite"));
            session.start();
            check(ui.pump([&]() { return session.checkState() == CheckState::Available &&
                                        session.payloadState() != PayloadState::Loading; }) &&
                      contains(session.updateLine(), "Press Download") && fileExists(pending) && ui.switched == 0,
                  "a newer release needs fresh approval when the exact approved payload cannot be resumed");
        }

        {
            Ui ui;
            LauncherSession* active = nullptr;
            SessionEnv env = managed(&ui, &http, L"C:\\Elite");
            env.payloadSwitched = [&]() {
                active->shutdown();
                ++ui.switched;
                return true;
            };
            LauncherSession session(env);
            active = &session;
            session.start();
            check(ui.pump([&]() { return ui.switched == 1; }) && session.payloadState() == PayloadState::Ready &&
                      fileExists(pending),
                  "when the launcher closes during confirmation, the downloaded patch stays pending");
        }

        ScriptedHttp offline;
        {
            Ui ui;
            bool pendingAtConfirmation = false;
            bool blocked = true;
            bool failApply = true;
            int applies = 0;
            std::wstring game = L"C:\\OtherElite";
            SessionEnv env = managed(&ui, &offline, L"C:\\OtherElite");
            env.selectedGameDir = [&]() { return game; };
            LauncherSession* active = nullptr;
            env.payloadSwitched = [&]() {
                ++ui.switched;
                pendingAtConfirmation = fileExists(pending);
                if (blocked) return false;
                PlanFile plan;
                plan.action = "install";
                plan.dir = game;
                const ApplyOutcome::Status status = failApply ? ApplyOutcome::Status::Failed : ApplyOutcome::Status::Done;
                active->beginElevatedApply(plan, [status](const std::wstring&, const std::wstring& args) {
                    int count = 0;
                    wchar_t** argv = CommandLineToArgvW((L"launcher " + args).c_str(), &count);
                    const std::wstring planPath = argv && count == 3 ? argv[2] : L"";
                    if (argv) LocalFree(argv);
                    PlanPaths paths;
                    std::string error;
                    const bool wrote = planPathsFor(planPath, &paths, &error) &&
                                       writeResultFile(paths.resultPath, {status, {}}, &error);
                    return ElevatedLaunch{wrote, false, 0, error};
                }, [&](const ElevatedResult&) { ++applies; });
                return false;
            };
            LauncherSession session(env);
            active = &session;
            session.start();
            check(ui.pump([&]() { return session.checkState() == CheckState::Skipped &&
                                        session.payloadState() == PayloadState::Ready; }) && ui.switched == 0,
                  "opening a different game does not resume the managed update");
            game = L"C:\\Elite";
            session.selectedGameChanged();
            check(ui.switched == 1 && fileExists(pending),
                  "a blocked install keeps the matching game's pending update for another attempt");
            blocked = false;
            session.selectedGameChanged();
            check(ui.pump([&]() { return applies == 1; }) && ui.switched == 2 && pendingAtConfirmation &&
                      fileExists(pending),
                  "a failed patch application leaves its pending update available offline");
            failApply = false;
            session.selectedGameChanged();
            check(ui.pump([&]() { return applies == 2; }) && ui.switched == 3 && pendingAtConfirmation &&
                      !fileExists(pending),
                  "successfully applying the cached patch clears its pending update");
        }
        {
            Ui ui;
            LauncherSession session(managed(&ui, &offline, L"C:\\Elite"));
            session.start();
            ui.pump([&]() { return session.checkState() == CheckState::Skipped && session.payloadState() == PayloadState::Ready; });
            check(ui.switched == 0, "the completed pending update is not offered again");
        }
        resetPayloadFiles();
    }
    // An update started without a game can replace the launcher only if the selection stays empty.
    for (const bool selectDuringDownload : {true, false}) {
        const std::wstring base = fresh(selectDuringDownload ? "sess-managed-late-game" : "sess-managed-launcher-only");
        const std::wstring dir = settingsFor(base).launcherDir;
        const std::wstring exe = P(dir, L"ed-up-launcher.exe");
        const std::wstring pending = P(dir, L"pending-linux-update");
        check(writeAll(exe, "the old launcher"), "prepare a managed launcher with no game selected");
        ScriptedHttp http;
        http.replies[latestUrl()] = ok(releaseJson(b));
        serveRelease(&http, b);
        Ui ui;
        std::wstring game;
        SessionEnv env = envFor(&ui, &http, base, true, exe);
        env.managedLinuxLauncher = true;
        env.selectedGameDir = [&]() { return game; };
        LauncherSession session(env);
        session.start();
        check(ui.pump([&]() { return session.checkState() == CheckState::Available; }) &&
                  session.check().launcherNeedsUpdate,
              "a managed launcher can offer an update before it knows the game folder");
        session.beginUpdate();
        if (selectDuringDownload) {
            game = L"C:\\Elite";
            session.selectedGameChanged();
            check(ui.pump([&]() { return ui.closed != 0 ||
                                         (!session.updating() && session.checkState() == CheckState::Available); }) &&
                      ui.closed == 0 && readAll(exe) == "the old launcher" &&
                      !fileExists(pending) && !fileExists(newLauncherPath(exe)),
                  "discovering a game during the download rechecks before replacing the launcher");
        } else {
            check(ui.pump([&]() { return ui.closed == 1; }) && !fileExists(pending) &&
                      readAll(exe) == readAll(P(b.dir, L"ed-up-launcher.exe")),
                  "with no game selected a launcher-only update can restart without a pending patch");
        }
        resetPayloadFiles();
    }
    // An adopted core payload can still need the EDHM download after self-update.
    {
        const Rel release = loadRel("relEdhmLauncher");
        const std::wstring base = fresh("sess-managed-optin");
        const UpdaterSettings settings = settingsFor(base);
        const std::wstring launcherIni = P(settings.launcherDir, L"launcher.ini");
        const std::wstring pending = P(settings.launcherDir, L"pending-linux-update");
        const std::wstring exe = P(settings.launcherDir, L"ed-up-launcher.exe");
        ScriptedHttp http;
        serveRelease(&http, release);
        http.replies[latestUrl()] = ok(releaseJson(release));
        Updater updater(http, settings);
        const UpdateCheck offer = updater.check();
        std::string error;
        check(updater.downloadUpdate(offer, nullptr, {}, &error) && updater.commitManifest(offer, &error) &&
                  http.count("ed-up-edhm-") == 0,
              "the opted-out release is adopted without the optional EDHM download");
        LauncherState state;
        check(state.load(launcherIni, &error), "read the adopted release's settings");
        state.setEdhm2dMigoto(true);
        check(state.save(&error), "save the EDHM opt-in before running the old launcher");
        writeAll(exe, "the old launcher");
        auto managed = [&](Ui* ui) {
            SessionEnv env = envFor(ui, &http, base, true, exe);
            env.managedLinuxLauncher = true;
            env.selectedGameDir = []() { return std::wstring(L"C:\\Elite"); };
            return env;
        };
        {
            Ui ui;
            LauncherSession session(managed(&ui));
            session.start();
            check(ui.pump([&]() { return session.checkState() == CheckState::Available; }),
                  "the managed launcher offers an update after opting into EDHM");
            session.beginUpdate();
            check(ui.pump([&]() { return ui.closed == 1; }) && fileExists(pending),
                  "the replacement launcher has the pending release to resume");
        }
        const auto asset = std::find_if(release.manifest.assets.begin(), release.manifest.assets.end(),
                                        [](const ManifestAsset& a) { return a.name.rfind("ed-up-edhm-", 0) == 0; });
        check(asset != release.manifest.assets.end(), "the fixture has a separate EDHM asset");
        if (asset == release.manifest.assets.end()) return;
        const std::string assetUrl = kDownloads + release.name + "/" + asset->name;
        const Reply goodAsset = http.replies.at(assetUrl);
        http.replies[assetUrl].status = 500;
        {
            Ui ui;
            LauncherSession session(managed(&ui));
            session.start();
            check(ui.pump([&]() { return ui.switched || session.edhmOptInDownloadFailed(); }) &&
                      session.edhmOptInDownloadFailed() && ui.switched == 0 && fileExists(pending),
                  "an opted-in managed resume tries the missing EDHM asset and waits after a failed download");
        }
        http.replies[assetUrl] = goodAsset;
        {
            Ui ui;
            LauncherSession session(managed(&ui));
            session.start();
            check(ui.pump([&]() { return session.edhmOptInDownloadFailed() && session.checkState() == CheckState::UpToDate; }) &&
                      ui.switched == 0 && fileExists(pending),
                  "reopening after a failed optional download does not prompt for the incomplete patch");
            session.retryEdhmOptInDownload();
            check(ui.pump([&]() { return ui.switched != 0; }) && ui.switched == 1 &&
                      payloadInfo().find("edhm_2dmigoto") != nullptr && !fileExists(pending),
                  "retrying the opt-in download completes the pending patch before confirmation");
        }
        resetPayloadFiles();
    }
    // The restart flag alone is not approval to download a different launcher.
    {
        const std::wstring base = fresh("sess-loop");
        const std::wstring exe = P(P(base, L"launcher"), L"ed-up-launcher.exe");
        const Rel next = loadRel("relD");
        const std::string previousLauncher = readAll(P(b.dir, L"ed-up-launcher.exe"));
        writeAll(exe, previousLauncher);
        ScriptedHttp http;
        http.replies[latestUrl()] = ok(releaseJson(next));
        serveRelease(&http, next);
        Ui ui;
        SessionEnv env = envFor(&ui, &http, base, true, exe);
        env.updatedFlag = true;
        LauncherSession session(env);
        session.start();
        check(ui.pump([&]() { return ui.switched == 1; }), "an --updated launcher that still differs carries on with the payload");
        check(readAll(exe) == previousLauncher && ui.restarted.empty() && ui.closed == 0, "and does not swap or restart again");
        resetPayloadFiles();
    }
    // A download that does not match the signed manifest.
    {
        const std::wstring base = fresh("sess-bad");
        const std::wstring exe = P(P(base, L"launcher"), L"ed-up-launcher.exe");
        writeAll(exe, "the old launcher");
        ScriptedHttp http;
        http.replies[latestUrl()] = ok(releaseJson(b), "\"etag-B\"");
        serveRelease(&http, b);
        std::string wrong = readAll(P(b.dir, L"ed-up-launcher.exe"));
        wrong[wrong.size() - 1] = static_cast<char>(wrong[wrong.size() - 1] ^ 1);
        http.replies[std::string(kDownloads) + "relB/ed-up-launcher.exe"].body = wrong;
        Ui ui;
        LauncherSession session(envFor(&ui, &http, base, true, exe));
        session.start();
        ui.pump([&]() { return session.checkState() == CheckState::Available; });
        session.beginUpdate();
        check(ui.pump([&]() { return !session.updating(); }) && contains(session.updateLine(), "Could not update the launcher"), "a launcher that does not match the manifest fails the update with a line: " + session.updateLine());
        check(readAll(exe) == "the old launcher" && !exists(newLauncherPath(exe)) && ui.closed == 0 && ui.restarted.empty(), "and the exe is unchanged, no .new is left, and nothing restarted");
    }
    // A trial run (--data-root) never replaces itself; a release of a newer schema says to update the launcher.
    {
        const std::wstring base = fresh("sess-trial");
        const std::wstring exe = P(base, L"trial.exe");
        writeAll(exe, "the trial launcher");
        ScriptedHttp http;
        http.replies[latestUrl()] = ok(releaseJson(b), "\"etag-B\"");
        serveRelease(&http, b);
        Ui ui;
        {
            LauncherSession session(envFor(&ui, &http, base, false, exe));
            session.start();
            ui.pump([&]() { return session.checkState() == CheckState::Available; });
            session.beginUpdate();
            check(ui.pump([&]() { return ui.switched == 1; }) && readAll(exe) == "the trial launcher" && ui.restarted.empty(), "a trial run takes the payload and leaves its exe alone");
        }
        resetPayloadFiles();
        const std::wstring base2 = fresh("sess-old");
        ScriptedHttp http2;
        http2.replies[latestUrl()] = ok(releaseJson(schema3), "\"etag-S\"");
        serveRelease(&http2, schema3);
        Ui ui2;
        LauncherSession old(envFor(&ui2, &http2, base2, false, P(base2, L"trial.exe")));
        old.start();
        ui2.pump([&]() { return old.checkState() == CheckState::Refused; });
        check(old.checkState() == CheckState::Refused && old.updateLine() == "This update needs a newer ED-UP launcher. Download the latest launcher from the releases page.",
              "a release of a newer schema is refused with the update-the-launcher line: " + old.updateLine());
        old.beginUpdate();
        check(!old.updating() && http2.count("ed-up-core") == 0 && http2.count("ed-up-dlss") == 0, "and the window downloads nothing");
    }

    // Play: the Frontier route is started, remembered, watched, and the window steps aside and back.
    {
        endFakes();
        const std::wstring base = fresh("sess-play");
        const std::wstring tree = P(base, L"Frontier");
        const std::wstring products = P(tree, L"Products\\elite-dangerous-odyssey-64");
        writeAll(P(products, L"EliteDangerous64.exe"), "x");
        writeAll(P(tree, L"EDLaunch\\EDLaunch.exe"), "x");
        ScriptedHttp http;
        Reply down;
        down.transportOk = false;
        http.replies[latestUrl()] = down;
        Ui ui;
        LauncherSession session(envFor(&ui, &http, base, false, P(base, L"self.exe")));
        std::vector<HANDLE> started;
        RouteOps ops;
        std::vector<std::wstring> spawned;
        ops.spawn = [&](const std::wstring& exe, const std::wstring& args, const std::wstring&) {
            spawned.push_back(exe + L" " + args);
            started.push_back(startProgram(P(g_fakes, kFakeEd), L"--obey-close"));
            started.push_back(startProgram(P(g_fakes, kFakeGame), L"--run-ms 700"));
            return true;
        };
        ops.openUri = [&](const std::wstring& uri) {
            spawned.push_back(uri);
            return true;
        };
        WatchNames names;
        names.game = kFakeGame;
        names.edlaunch = kFakeEd;
        WatchTiming timing;
        timing.pollMs = 40;
        timing.startupWaitMs = 1500;
        timing.closeWaitMs = 800;
        session.beginPlay(L"Frontier launcher", products, false, false, ops, names, timing);
        check(session.playing() && spawned.size() == 1 && contains(narrowUtf8(spawned[0]), "/autorun /autoquit /edo /novr"), "Play flat starts EDLaunch with /novr");
        check(ui.pump([&]() { return !session.playing(); }), "the watcher finishes when the game has been and gone");
        check(ui.aside.size() == 2 && ui.aside[0] == true && ui.aside[1] == false, "the window stepped aside when the game started and came back when it ended");
        check(contains(session.playLine(), "Elite has closed"), "the line says so: " + session.playLine());
        LauncherState state;
        state.load(P(settingsFor(base).launcherDir, L"launcher.ini"), nullptr);
        check(state.mode(products) == "flat", "the flat choice is remembered for that folder");
        check(state.lastInstall() == products, "and that folder is the install the window opens on next");
        for (HANDLE h : started) endProgram(h);

        // Steam: the address only, and no mode remembered.
        session.beginPlay(L"Steam", P(base, L"SteamGame"), true, false, ops, names, timing);
        check(spawned.size() == 2 && spawned[1] == L"steam://rungameid/359320", "Steam is started by its address");
        state.load(P(settingsFor(base).launcherDir, L"launcher.ini"), nullptr);
        check(state.mode(P(base, L"SteamGame")).empty(), "and a store that cannot carry a mode remembers none");
        check(state.lastInstall() == P(base, L"SteamGame") && state.mode(products) == "flat",
              "but it is now the install the window opens on next, and the Frontier folder keeps its mode");
        session.shutdown();   // the watcher for it would wait out its 1.5 s otherwise
        // An elevated launcher refuses, starting nothing.
        Ui ui3;
        LauncherSession elevated(envFor(&ui3, &http, base, false, P(base, L"self.exe")));
        const size_t before = spawned.size();
        elevated.beginPlay(L"Steam", P(base, L"SteamGame"), true, true, ops, names, timing);
        check(!elevated.playing() && spawned.size() == before && contains(elevated.playLine(), "administrator"), "an elevated launcher says why it will not start Elite and starts nothing: " + elevated.playLine());
        endFakes();
    }
}

// ---- direct launch -------------------------------------------------------------------------------------
//
// Frontier's servers are never contacted and the real Steam is never loaded. Every reply below is written
// by hand from what min-ed-launcher's source reads; the Steam library is build\launcher_test_fakes\steam_api64.dll
// (fake_steam_api.cpp), loaded by the launcher's own loader and export binding; and the game that "starts"
// is the fake program. The fake library and this rig write what happens, in order, to one log, so the
// order is proved from what the code did, not from what it says.

const char* kFrontier = "https://frontier.example.invalid";
const char* kAuthToken = "SENTINEL-AUTH-7f3a91c2";
const char* kMachineToken = "SENTINEL-MACHINE-c20e55d1";
// Frontier-store sign-in, all made up. None of them may reach a message, a band line, console output or a file
// (the login file holds the email in the clear and nothing else of these).
const char* kEmail = "sentinel.cmdr.4c1e@example.invalid";
const char* kPassword = "SENTINEL-PASSWORD-9d2c41";
const char* kCode = "SENTINEL-CODE-7731";
const char* kBadCode = "SENTINEL-BADCODE-2208";
const char* kEncCode = "SENTINEL-ENC-5b8e";
const char* kServerMachineToken = "SENTINEL-SERVERSIDE-MACHINE-e1f0";  // what the server's sign-in reply says; the port ignores it
const char* kFakeTicket = "14000000ABCDEF010203";               // the fake library's canned ticket, as hex
const char* kMachineGuid = "6f4e2c1a-9b3d-4e8f-a1c2-0d5b7e9f3a11";
const char* kFrontierGuid = "c0ffee00-1234-4abc-8def-0123456789ab";
const char* kExpectedMachineId = "be7640f19fe2be22";             // sha1(kMachineGuid + kFrontierGuid), first 16 hex
std::wstring g_steamLog;

void appendFile(const std::wstring& path, const std::string& text) {
    HANDLE f = CreateFileW(path.c_str(), FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (f == INVALID_HANDLE_VALUE) return;
    DWORD wrote = 0;
    WriteFile(f, text.data(), static_cast<DWORD>(text.size()), &wrote, nullptr);
    CloseHandle(f);
}

void eventLog(const std::string& line) { appendFile(g_steamLog, line + "\n"); }
void resetEvents() { DeleteFileW(g_steamLog.c_str()); }

// The events as tags: the fake library's lines by their first word, the rig's own whole.
std::vector<std::string> eventTags() {
    std::vector<std::string> out;
    for (const std::string& line : lines(readAll(g_steamLog))) {
        if (line.compare(0, 5, "HTTP ") == 0 || line == "START") out.push_back(line);
        else out.push_back(line.substr(0, line.find(' ')));
    }
    return out;
}

int eventIndex(const std::vector<std::string>& tags, const std::string& tag) {
    for (size_t i = 0; i < tags.size(); ++i) {
        if (tags[i] == tag) return static_cast<int>(i);
    }
    return -1;
}

std::string joined(const std::vector<std::string>& parts) {
    std::string out;
    for (const std::string& p : parts) out += (out.empty() ? "" : " | ") + p;
    return out;
}

// Text that must never hold a token, the ticket or the machine ID.
bool leaks(const std::string& text) {
    for (const char* secret : {kAuthToken, kMachineToken, kFakeTicket, kExpectedMachineId, kEmail, kPassword, kCode, kBadCode, kEncCode, kServerMachineToken}) {
        if (contains(text, secret)) return true;
    }
    return false;
}

// treeHas, leaving one file name out: the stored login holds the email in the clear and must hold nothing else.
bool treeHasSkipping(const std::wstring& dir, const std::vector<std::string>& needles, const std::wstring& skipName) {
    WIN32_FIND_DATAW find;
    HANDLE h = FindFirstFileW(P(dir, L"*").c_str(), &find);
    if (h == INVALID_HANDLE_VALUE) return false;
    bool found = false;
    do {
        const std::wstring name = find.cFileName;
        if (name == L"." || name == L"..") continue;
        const std::wstring full = P(dir, name);
        if (find.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
            found = found || treeHasSkipping(full, needles, skipName);
            continue;
        }
        if (_wcsicmp(name.c_str(), skipName.c_str()) == 0) continue;
        const std::string bytes = readAll(full);
        for (const std::string& n : needles) found = found || contains(bytes, n);
    } while (FindNextFileW(h, &find));
    FindClose(h);
    return found;
}

// Every sentinel but the email, for a scan that includes the login file; the email too for one that skips it.
std::vector<std::string> frontierNeedles(bool withEmail) {
    std::vector<std::string> out = {kAuthToken, kMachineToken, kFakeTicket, kExpectedMachineId, kPassword, kCode, kBadCode, kEncCode, kServerMachineToken};
    if (withEmail) out.push_back(kEmail);
    return out;
}

bool treeHas(const std::wstring& dir, const std::vector<std::string>& needles) {
    WIN32_FIND_DATAW find;
    HANDLE h = FindFirstFileW(P(dir, L"*").c_str(), &find);
    if (h == INVALID_HANDLE_VALUE) return false;
    bool found = false;
    do {
        const std::wstring name = find.cFileName;
        if (name == L"." || name == L"..") continue;
        const std::wstring full = P(dir, name);
        if (find.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
            found = found || treeHas(full, needles);
            continue;
        }
        const std::string bytes = readAll(full);
        for (const std::string& n : needles) found = found || contains(bytes, n);
    } while (FindNextFileW(h, &find));
    FindClose(h);
    return found;
}

std::string percentDecode(const std::string& s) {
    std::string out;
    for (size_t i = 0; i < s.size(); ++i) {
        if (s[i] == '%' && i + 2 < s.size() && std::isxdigit(static_cast<unsigned char>(s[i + 1])) && std::isxdigit(static_cast<unsigned char>(s[i + 2]))) {
            out.push_back(static_cast<char>(std::strtol(s.substr(i + 1, 2).c_str(), nullptr, 16)));
            i += 2;
        } else {
            out.push_back(s[i]);
        }
    }
    return out;
}

std::string pathOf(const std::string& url) {
    const size_t scheme = url.find("://");
    const size_t slash = url.find('/', scheme == std::string::npos ? 0 : scheme + 3);
    if (slash == std::string::npos) return std::string();
    const size_t query = url.find('?', slash);
    return url.substr(slash, query == std::string::npos ? std::string::npos : query - slash);
}

std::vector<std::pair<std::string, std::string>> queryOf(const std::string& url) {
    std::vector<std::pair<std::string, std::string>> out;
    const size_t q = url.find('?');
    if (q == std::string::npos) return out;
    for (const std::string& pair : split(url.substr(q + 1), '&')) {
        const size_t eq = pair.find('=');
        out.emplace_back(percentDecode(pair.substr(0, eq)), eq == std::string::npos ? std::string() : percentDecode(pair.substr(eq + 1)));
    }
    return out;
}

std::string queryNames(const std::string& url) {
    std::string out;
    for (const auto& kv : queryOf(url)) out += (out.empty() ? "" : ",") + kv.first;
    return out;
}

std::string queryValue(const std::string& url, const std::string& name) {
    for (const auto& kv : queryOf(url)) {
        if (kv.first == name) return kv.second;
    }
    return "<missing>";
}

std::string headerOf(const HttpRequest& r, const std::string& name) {
    for (const auto& h : r.headers) {
        if (h.first == name) return h.second;
    }
    return "<none>";
}

// Frontier, scripted by path. A path's replies are served in order and the last one repeats. Every request
// is also written to the event log, so it sits in its place among the Steam library's events.
class FrontierHttp : public HttpClient {
public:
    std::map<std::string, std::vector<Reply>> script;
    std::vector<HttpRequest> requests;

    HttpResponse get(const HttpRequest& request) override {
        std::lock_guard<std::mutex> guard(lock_);
        requests.push_back(request);
        const std::string path = pathOf(request.url);
        eventLog("HTTP " + path);
        Reply reply;
        reply.status = 404;
        const auto found = script.find(path);
        if (found != script.end() && !found->second.empty()) {
            reply = found->second.front();
            if (found->second.size() > 1) found->second.erase(found->second.begin());
        }
        HttpResponse out;
        out.transportOk = reply.transportOk;
        out.status = reply.status;
        out.error = reply.error;
        if (!out.transportOk) return out;
        if (request.maxBytes && reply.body.size() > request.maxBytes) {
            out.transportOk = false;
            out.error = "the reply is larger than allowed";
            return out;
        }
        if (out.status == 200) {
            out.body = reply.body;
            out.bytes = reply.body.size();
        }
        return out;
    }

    int count(const std::string& path) {
        std::lock_guard<std::mutex> guard(lock_);
        int n = 0;
        for (const HttpRequest& r : requests) n += pathOf(r.url) == path ? 1 : 0;
        return n;
    }
    // The nth request for `path`, or null.
    const HttpRequest* nth(const std::string& path, int index = 0) {
        std::lock_guard<std::mutex> guard(lock_);
        for (const HttpRequest& r : requests) {
            if (pathOf(r.url) == path && index-- == 0) return &r;
        }
        return nullptr;
    }

private:
    std::mutex lock_;
};

// One client the session can own, over the rig's.
class Share : public HttpClient {
public:
    explicit Share(HttpClient* target) : target_(target) {}
    HttpResponse get(const HttpRequest& request) override { return target_->get(request); }

private:
    HttpClient* target_;
};

const std::string kTimePath = "/1.1/server/time";
const std::string kAuthPath = "/3.0/user/steam/auth";
const std::string kPurchasesPath = "/3.0/user/purchases";
const std::string kInstallerPath = "/3.0/user/installer";

Reply jsonReply(const std::string& body) {
    Reply r;
    r.body = body;
    return r;
}
Reply statusReply(int code) {
    Reply r;
    r.status = code;
    return r;
}
Reply htmlReply() { return jsonReply("<!DOCTYPE html><html><head><title>Sign in</title></head><body>?</body></html>"); }
Reply noAnswer(const std::string& why) {
    Reply r;
    r.transportOk = false;
    r.error = why;
    return r;
}

std::string purchasesJson(const std::string& gameArgs, const std::string& serverArgs, bool testApi = false) {
    return "{\"purchases\":[{\"product_sku\":\"FORC-FDEV-D-1010\",\"product_name\":\"Elite Dangerous: Horizons\",\"directory\":\"elite-dangerous-64\",\"filter\":\"edh\","
           "\"gameargs\":\"\",\"serverargs\":\"\",\"testapi\":false,\"sortkey\":10},"
           "{\"product_sku\":\"FORC-FDEV-DO-38-IBE\",\"product_name\":\"Elite Dangerous: Odyssey\",\"directory\":\"elite-dangerous-odyssey-64\",\"filter\":\"edo\","
           "\"gameargs\":\"" + gameArgs + "\",\"serverargs\":\"" + serverArgs + "\",\"testapi\":" + (testApi ? "true" : "false") + ",\"sortkey\":20}]}";
}

void scriptHappy(FrontierHttp* http, const std::string& installerVersion = "4.2.1.0") {
    http->script[kTimePath] = {jsonReply("{\"unixTimestamp\":1800000000}")};
    http->script[kAuthPath] = {jsonReply(std::string("{\"authToken\":\"") + kAuthToken + "\",\"machineToken\":\"" + kMachineToken +
                                         "\",\"fid\":\"F1\",\"registeredName\":\"CMDR Test\"}")};
    http->script[kPurchasesPath] = {jsonReply(purchasesJson("/edo --foo", "/Zz"))};
    http->script[kInstallerPath] = {jsonReply("{\"version\":\"" + installerVersion + "\",\"remotePath\":\"68747470\",\"localFile\":\"x.zip\",\"md5\":\"00\",\"size\":1}")};
}

struct GameTree {
    std::wstring root, product, edlaunch, dll;
};

void writeVersionInfo(const std::wstring& product, const std::string& version, bool steamAware = true, bool offline = false, bool bom = false) {
    writeAll(P(product, L"VersionInfo.txt"),
             std::string(bom ? "\xEF\xBB\xBF" : "") + "{\"name\":\"Elite Dangerous Odyssey\",\"Version\":\"" + version + "\",\"executable\":\"EliteDangerous64.exe\","
             "\"useWatchDog64\":true,\"steamaware\":" + (steamAware ? "true" : "false") + ",\"offline\":" + (offline ? "true" : "false") + "}");
}

// <base>\Steam\steamapps\common\Elite Dangerous: EDLaunch.exe and steam_api64.dll at the top, the Odyssey product inside.
GameTree makeGame(const std::wstring& base, bool withDll = true) {
    GameTree g;
    g.root = P(base, L"Steam\\steamapps\\common\\Elite Dangerous");
    g.product = P(g.root, L"Products\\elite-dangerous-odyssey-64");
    g.edlaunch = P(g.root, L"EDLaunch.exe");
    g.dll = P(g.root, L"steam_api64.dll");
    writeAll(g.edlaunch, "x");
    writeAll(P(g.product, L"EliteDangerous64.exe"), "x");
    writeVersionInfo(g.product, "4.2.1.0");
    if (withDll && !CopyFileW(P(g_fakes, L"steam_api64.dll").c_str(), g.dll.c_str(), FALSE))
        check(false, "the fake steam_api64.dll could not be copied into " + narrowUtf8(g.root) + ": Windows error " + std::to_string(GetLastError()));
    return g;
}

// <base>\FrontierStore\Elite Dangerous: EDLaunch.exe at the top and the Odyssey product inside, and no Steam library
// anywhere: an install from Frontier's own store. Its path has no steamapps\common, which is how --direct-dry-run tells.
GameTree makeFrontierStore(const std::wstring& base) {
    GameTree g;
    g.root = P(base, L"FrontierStore\\Elite Dangerous");
    g.product = P(g.root, L"Products\\elite-dangerous-odyssey-64");
    g.edlaunch = P(g.root, L"EDLaunch.exe");
    writeAll(g.edlaunch, "x");
    writeAll(P(g.product, L"EliteDangerous64.exe"), "x");
    writeVersionInfo(g.product, "4.2.1.0");
    return g;
}

const std::string kFAuthPath = "/3.0/user/frontier/auth";
const std::string kFTokenPath = "/3.0/user/frontier/token";

Reply encReply() { return jsonReply(std::string("{\"encCode\":\"") + kEncCode + "\"}"); }
Reply tokenReply() { return jsonReply(std::string("{\"machineToken\":\"") + kMachineToken + "\"}"); }
// The server's reply names its own machine token; the port uses the one it sent.
Reply frontierAuthReply() { return jsonReply(std::string("{\"authToken\":\"") + kAuthToken + "\",\"machineToken\":\"" + kServerMachineToken + "\"}"); }

// Frontier's store, scripted: with `firstTime` the auth path answers the first call with a code and the second
// with the token, as it does for a PC it has not seen; otherwise every auth call is the sign-in proper.
void scriptStore(FrontierHttp* http, bool firstTime) {
    scriptHappy(http);
    http->script[kFAuthPath] = firstTime ? std::vector<Reply>{encReply(), frontierAuthReply()} : std::vector<Reply>{frontierAuthReply()};
    http->script[kFTokenPath] = {tokenReply()};
}

bool saveLogin(const std::wstring& path, const char* password, const char* token) {
    StoredLogin login;
    login.email = kEmail;
    login.password = password ? password : "";
    login.machineToken = token ? token : "";
    return saveFrontierLogin(path, login, nullptr);
}

struct RigKeys {
    MachineIdKeys keys;
    std::wstring root;
};

bool regSet(const std::wstring& path, const wchar_t* name, const std::string& value) {
    HKEY key = nullptr;
    if (RegCreateKeyExW(HKEY_CURRENT_USER, path.c_str(), 0, nullptr, REG_OPTION_NON_VOLATILE, KEY_WRITE | KEY_WOW64_64KEY, nullptr, &key, nullptr) != ERROR_SUCCESS) return false;
    const std::wstring wide = widenUtf8(value);
    const LONG status = RegSetValueExW(key, name, 0, REG_SZ, reinterpret_cast<const BYTE*>(wide.c_str()), static_cast<DWORD>((wide.size() + 1) * sizeof(wchar_t)));
    RegCloseKey(key);
    return status == ERROR_SUCCESS;
}

std::string regGet(const std::wstring& path, const wchar_t* name) {
    wchar_t buffer[260]{};
    DWORD size = sizeof(buffer);
    if (RegGetValueW(HKEY_CURRENT_USER, path.c_str(), name, RRF_RT_REG_SZ | RRF_SUBKEY_WOW6464KEY, nullptr, buffer, &size) != ERROR_SUCCESS) return "<none>";
    return narrowUtf8(buffer);
}

// A pair of HKCU subkeys standing in for the two MachineGuid keys; the machine one always holds kMachineGuid.
RigKeys rigKeys(const std::wstring& tag, bool presetFrontier) {
    RigKeys k;
    k.root = L"Software\\EdUpLauncherRigDirect-" + std::to_wstring(GetCurrentProcessId()) + L"-" + tag;
    RegDeleteTreeW(HKEY_CURRENT_USER, k.root.c_str());
    k.keys.machineRoot = HKEY_CURRENT_USER;
    k.keys.machinePath = k.root + L"\\Machine";
    k.keys.frontierRoot = HKEY_CURRENT_USER;
    k.keys.frontierPath = k.root + L"\\Frontier";
    regSet(k.keys.machinePath, L"MachineGuid", kMachineGuid);
    if (presetFrontier) regSet(k.keys.frontierPath, L"MachineGuid", kFrontierGuid);
    return k;
}
void dropKeys(const RigKeys& k) { RegDeleteTreeW(HKEY_CURRENT_USER, k.root.c_str()); }

DirectEnv directEnv(FrontierHttp* http, const MachineIdKeys& keys, std::vector<std::string>* progress) {
    DirectEnv e;
    e.http = http;
    e.apiBase = kFrontier;
    e.machineKeys = keys;
    e.clock.unixNow = []() { return 1700000000ll; };
    // 2 s per reading: the running time then moves by whole, countable seconds.
    const std::shared_ptr<unsigned long long> tick = std::make_shared<unsigned long long>(0);
    e.clock.tickMs = [tick]() { return *tick += 2000; };
    if (progress) e.progress = [progress](const std::string& line) { progress->push_back(line); };
    return e;
}

DirectRequest requestFor(const std::wstring& product, bool vr) {
    DirectRequest r;
    r.productDir = product;
    r.vr = vr;
    return r;
}

void setSteamMode(const char* mode) { SetEnvironmentVariableW(L"EDUP_FAKE_STEAM_MODE", mode && *mode ? widenUtf8(mode).c_str() : nullptr); }

std::vector<std::string> cat(std::initializer_list<std::vector<std::string>> parts) {
    std::vector<std::string> out;
    for (const auto& p : parts) out.insert(out.end(), p.begin(), p.end());
    return out;
}

void testMachineId() {
    section("machine id");
    // Worked out from MachineId.fs: Trim each, join with nothing, SHA-1, hex, 16 characters, lower case.
    check(makeMachineId(kMachineGuid, kFrontierGuid) == kExpectedMachineId, "the ID of two fixed strings is sha1 of their concatenation, first 16 hex characters: " + makeMachineId(kMachineGuid, kFrontierGuid));
    check(makeMachineId(std::string("  ") + kMachineGuid + "\r\n", std::string("\t") + kFrontierGuid + " \n") == kExpectedMachineId, "each value is trimmed before it is joined");
    check(makeMachineId(kFrontierGuid, kMachineGuid) == "aff75376bbb5009e" && makeMachineId(kFrontierGuid, kMachineGuid) != kExpectedMachineId, "the machine's value comes first: swapping them is another ID");
    check(makeMachineId("", "") == "da39a3ee5e6b4b0d", "the empty input hashes to the SHA-1 of nothing, shortened: " + makeMachineId("", ""));

    // Through the registry: a subkey this rig makes and removes.
    {
        RigKeys keys = rigKeys(L"id-preset", true);
        std::string id, err;
        check(readMachineId(keys.keys, &id, &err) && id == kExpectedMachineId, "the ID is read from the two keys: " + err + id);
        check(regGet(keys.keys.frontierPath, L"MachineGuid") == kFrontierGuid, "and a Frontier value that is there is kept as it is");
        dropKeys(keys);
    }
    {
        RigKeys keys = rigKeys(L"id-made", false);
        check(regGet(keys.keys.frontierPath, L"MachineGuid") == "<none>", "the Frontier key starts missing");
        std::string first, second, err;
        check(readMachineId(keys.keys, &first, &err) && first.size() == 16, "a missing Frontier value is made: " + err);
        const std::string made = regGet(keys.keys.frontierPath, L"MachineGuid");
        bool guidShaped = made.size() == 36 && made[8] == '-' && made[13] == '-' && made[18] == '-' && made[23] == '-';
        for (char c : made) guidShaped = guidShaped && (c == '-' || (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'));
        check(guidShaped, "it holds a random GUID, lower case with hyphens: " + made);
        check(readMachineId(keys.keys, &second, &err) && second == first && regGet(keys.keys.frontierPath, L"MachineGuid") == made, "and a later read keeps it, giving the same ID");
        check(first == makeMachineId(kMachineGuid, made), "the ID is made from the two values");
        dropKeys(keys);
    }
    {
        RigKeys keys = rigKeys(L"id-nomachine", true);
        RegDeleteTreeW(HKEY_CURRENT_USER, keys.keys.machinePath.c_str());
        std::string id, err;
        check(!readMachineId(keys.keys, &id, &err) && !err.empty() && !contains(err, kFrontierGuid), "no machine value is an error that names no value: " + err);
        dropKeys(keys);
    }
}

void testLayoutDpi() {
    section("layout dpi");
    // 1080p at 150%: a 1040 pixel work area, and a 70 pixel frame and title bar at 144 dpi.
    const unsigned fhd = layoutDpiFor(144, 1040, 786, 70);
    check(fhd < 144 && fhd >= 72 && 786 * fhd / 96 + 70 <= 1040, "1080p at 144 dpi is laid out smaller, and fits: " + std::to_string(fhd));
    check(fhd == 118, "and the largest dpi that fits is 118, not less: " + std::to_string(fhd));
    // The Steam Deck: 800 pixels, about 760 of them work area, at 96 dpi.
    const unsigned deck = layoutDpiFor(96, 760, 786, 39);
    check(deck < 96 && deck >= 72 && 786 * deck / 96 + 39 <= 760, "800p at 96 dpi is laid out smaller, and fits: " + std::to_string(deck));
    check(deck == 88, "and the largest dpi that fits is 88: " + std::to_string(deck));
    check(layoutDpiFor(144, 1400, 786, 70) == 144, "a 1440p screen at 144 dpi is left alone");
    check(layoutDpiFor(192, 2120, 786, 94) == 192, "a 4K screen at 192 dpi is left alone");
    check(layoutDpiFor(96, 1040, 786, 39) == 96, "1080p at 100% is left alone");
    check(layoutDpiFor(96, 400, 786, 39) == 72 && layoutDpiFor(144, 300, 786, 70) == 72, "it never goes below 72 dpi");
    check(layoutDpiFor(60, 400, 786, 39) == 60, "a system dpi already below 72 is not raised");
    check(layoutDpiFor(144, 1040, 0, 70) == 144 && layoutDpiFor(144, 60, 786, 70) == 144, "an unusable height or work area changes nothing");
    int rows = 0;
    for (int work = 500; work <= 2200; work += 50) {
        for (unsigned system : {96u, 120u, 144u, 192u}) {
            const unsigned got = layoutDpiFor(system, work, 786, 40 + static_cast<int>(system) / 4);
            ++rows;
            const bool fits = 786 * static_cast<int>(got) / 96 + 40 + static_cast<int>(system) / 4 <= work;
            check(got <= system && (got == 72 || fits), "work area " + std::to_string(work) + " at " + std::to_string(system) + " dpi gives " + std::to_string(got) + ", which fits or is the floor");
            if (got < system && got > 72) check(786ll * (got + 1) > static_cast<long long>(work - 40 - static_cast<int>(system) / 4) * 96, "and one dpi more would not fit");
        }
    }
    check(rows == 35 * 4, "the sweep saw every row: " + std::to_string(rows));
}

void testDirectPlan() {
    section("direct: the sequence");
    g_steamLog = P(g_scratch, L"steam_events.log");
    SetEnvironmentVariableW(L"EDUP_FAKE_STEAM_LOG", g_steamLog.c_str());
    setSteamMode("");

    // The pure parts.
    check(directCommandLine(true, "MT", "AT", "/Zz", true, true, "/edo --foo") == "\"ServerToken MT AT /Zz\" /steam /vr /edo --foo", "VR with game arguments and /steam: " + directCommandLine(true, "MT", "AT", "/Zz", true, true, "/edo --foo"));
    check(directCommandLine(true, "MT", "AT", "/Zz", true, false, "/edo --foo") == "\"ServerToken MT AT /Zz\" /steam /novr /edo --foo", "flat is /novr, and exactly one of the two is there");
    check(directCommandLine(true, "MT", "AT", "", true, true, "") == "\"ServerToken MT AT \" /steam /vr", "no server or game arguments: the quote closes after one space, as in Product.fs");
    check(directCommandLine(true, "MT", "AT", "", false, false, "") == "\"ServerToken MT AT \" /novr", "a product that is not steamaware gets no /steam");
    check(directCommandLine(false, "MT", "AT", "/Zz", true, true, "/g") == "\"\" /steam /vr /g", "an offline product has an empty quoted token");
    check(directCommandLine(true, "MT", "AT", "/Zz", false, false, "", "ConfigureEpic REF SAND DEP") ==
              "\"ServerToken MT AT /Zz\" \"ConfigureEpic REF SAND DEP\" /novr",
          "an Epic line quotes ConfigureEpic and carries /novr, with no /steam");
    check(directCommandLine(true, "MT", "AT", "", true, true, "", "", "English\\\\UK") ==
              "\"ServerToken MT AT \" /language English\\\\UK /steam /vr",
          "a language is the first flag, as min-ed-launcher writes it");
    {
        const char blob[] = "noise English\\\\UK tail";
        check(gameLanguageInBytes(blob, sizeof(blob) - 1) == "English\\\\UK", "a LocalResources image yields its GameLanguage string");
        const char none[] = "no language here";
        check(gameLanguageInBytes(none, sizeof(none) - 1).empty(), "an image without GameLanguage yields nothing");
        check(canonicalGameLanguage("DE") == "de" && canonicalGameLanguage("pt-br") == "pt-BR" && canonicalGameLanguage("en") == "en",
              "a language code is the folder name Elite ships");
        check(resolvedGameLanguageCode("DE") == "de" && resolvedGameLanguageCode("pt-br") == "pt-BR" && resolvedGameLanguageCode("en") == "en",
              "resolvedGameLanguageCode normalizes Elite's six languages");
        for (const char* uiOnly : {"", "ja", "zh-CN", "cs", "it", "uk", "zz"}) {
            const std::string got = resolvedGameLanguageCode(uiOnly);
            const bool elite = got == "en" || got == "de" || got == "es" || got == "fr" || got == "pt-BR" || got == "ru";
            check(elite && got == systemGameLanguageCode(),
                  std::string("resolvedGameLanguageCode clamps non-Elite code ") + uiOnly + " to system game language: " + got);
        }
        check(gameLanguageArgument(L"", "de") == "German\\\\DE", "with no EDLaunch folder a known language still has its GameLanguage string");
        check(gameLanguageArgument(L"", "zz") == gameLanguageArgument(L"", systemGameLanguageCode()),
              "an unknown code follows the Windows language");
        check(gameLanguageArgument(L"C:\\edup-no-such-folder", "de") == gameLanguageArgument(L"", "en"),
              "a language whose folder is missing, with the Windows language's folder missing too, is English");
    }
    check(sameGameVersion("4.2.1.0", "4.2.1.0") && !sameGameVersion("4.2.1.0", "4.2.2.0") && !sameGameVersion("4.2.1", "4.2.1.0") && !sameGameVersion("a.b", "a.b") && sameGameVersion("4.2", "4.2"),
          "game versions are equal as System.Version is: the same numbers in the same count");
    {
        // Odyssey and live Horizons share a folder, and only the filter tells them apart.
        const auto purchase = [](const char* sku, const char* directory, const char* filter, long long sortKey) {
            Purchase p;
            p.sku = sku;
            p.directory = directory;
            p.filter = filter;
            p.sortKey = sortKey;
            return p;
        };
        const std::string live = "elite-dangerous-odyssey-64";
        const std::vector<Purchase> both = {purchase("OLD", "elite-dangerous-64", "edh", 1), purchase("H4", live.c_str(), "edh4", 5), purchase("ODY", live.c_str(), "edh4, edo", 9)};
        const Purchase* pick = chooseProduct(both, live);
        check(pick && pick->sku == "H4", "a filter piece is matched whole and untrimmed, as App.fs's split on commas does, so ' edo' does not count");
        const std::vector<Purchase> withEdo = {purchase("H4", live.c_str(), "edh4", 5), purchase("ODY", live.c_str(), "edh4,EDO", 9)};
        pick = chooseProduct(withEdo, live);
        check(pick && pick->sku == "ODY", "the edo product wins over a lower sortkey in the same folder, whatever the filter's case");
        const std::vector<Purchase> twoEdo = {purchase("B", live.c_str(), "edo", 9), purchase("A", live.c_str(), "edo", 3)};
        pick = chooseProduct(twoEdo, live);
        check(pick && pick->sku == "A", "among edo products the lowest sortkey wins, wherever it is listed");
        const std::vector<Purchase> onlyHorizons = {purchase("H4B", live.c_str(), "edh4", 7), purchase("H4A", live.c_str(), "edh4", 2)};
        pick = chooseProduct(onlyHorizons, live);
        check(pick && pick->sku == "H4A", "with no edo product in the folder the lowest sortkey is used");
        const std::vector<Purchase> bySku = {purchase("FORC-FDEV-DO-38", "elsewhere", "edo", 1)};
        pick = chooseProduct(bySku, "forc-fdev-do-38");
        check(pick && pick->sku == "FORC-FDEV-DO-38", "a folder named by the SKU matches, whatever its case");
        check(chooseProduct({purchase("OLD", "elite-dangerous-64", "edh", 1)}, live) == nullptr, "a purchase for another folder is not chosen");
        check(chooseProduct({purchase("", live.c_str(), "edo", 1)}, live) == nullptr, "a purchase with no SKU is not chosen, since the version check needs one");
    }
    // Shared product selection through productDirUnder() (delegated to detect.cpp).
    {
        const std::wstring base = fresh("product-dir-under");
        const std::wstring skuNewer = P(base, L"sku-newer");
        const std::wstring skuNewerNamed = P(skuNewer, L"Products\\elite-dangerous-odyssey-64");
        const std::wstring skuNewerSku = P(skuNewer, L"Products\\FORC-FDEV-DO-1000");
        writeAll(P(skuNewerNamed, L"EliteDangerous64.exe"), "x");
        writeAll(P(skuNewerSku, L"EliteDangerous64.exe"), "x");
        writeVersionInfo(skuNewerNamed, "2024.08.01.300000");
        writeVersionInfo(skuNewerSku, "2026.10.23.334925");
        check(productDirUnder(skuNewer) == canonicalPath(skuNewerSku),
              "productDirUnder picks newer FORC-FDEV-DO-1000 over stale elite-dangerous-odyssey-64");

        const std::wstring namedNewer = P(base, L"named-newer");
        const std::wstring namedNewerNamed = P(namedNewer, L"Products\\elite-dangerous-odyssey-64");
        const std::wstring namedNewerSku = P(namedNewer, L"Products\\FORC-FDEV-DO-1000");
        writeAll(P(namedNewerNamed, L"EliteDangerous64.exe"), "x");
        writeAll(P(namedNewerSku, L"EliteDangerous64.exe"), "x");
        writeVersionInfo(namedNewerNamed, "2026.10.23.334925");
        writeVersionInfo(namedNewerSku, "2024.08.01.300000");
        check(productDirUnder(namedNewer) == canonicalPath(namedNewerNamed),
              "productDirUnder picks newer elite-dangerous-odyssey-64 over stale FORC-FDEV-DO-1000");

        const std::wstring upperCase = P(base, L"upper-case");
        const std::wstring upperHorizons = P(upperCase, L"Products\\elite-dangerous-64");
        const std::wstring upperOdy = P(upperCase, L"Products\\ODYSSEY-64");
        writeAll(P(upperHorizons, L"EliteDangerous64.exe"), "x");
        writeAll(P(upperOdy, L"EliteDangerous64.exe"), "x");
        check(productDirUnder(upperCase) == canonicalPath(upperOdy),
              "productDirUnder matches Odyssey folder names case-insensitively");

        const std::wstring byMeta = P(base, L"by-versioninfo");
        const std::wstring metaHorizons = P(byMeta, L"Products\\elite-dangerous-64");
        const std::wstring metaCustom = P(byMeta, L"Products\\live-custom");
        writeAll(P(metaHorizons, L"EliteDangerous64.exe"), "x");
        writeAll(P(metaCustom, L"EliteDangerous64.exe"), "x");
        writeVersionInfo(metaCustom, "2026.10.23.334925");
        check(productDirUnder(byMeta) == canonicalPath(metaCustom),
              "productDirUnder recognises Odyssey via VersionInfo.txt in a non-standard folder name");

        check(productDirUnder(P(base, L"missing")).empty(),
              "productDirUnder returns empty when no product folder exists");
    }
    check(maskSecrets("a TOKEN b TOKEN c ID", {"TOKEN", "ID", ""}) == "a <masked> b <masked> c <masked>", "maskSecrets removes every occurrence of each secret, and skips an empty one");
    check(contains(fallbackLine("Frontier refused the request (HTTP 403)"), "Frontier refused the request (HTTP 403)") && contains(fallbackLine("x"), "Steam") && contains(fallbackLine("x"), "mode it is set to"),
          "a fallback line gives the reason, names Steam, and says the game uses the mode it is set to: " + fallbackLine("x"));

    // The happy path, in full.
    {
        const std::wstring base = fresh("direct-happy");
        const GameTree game = makeGame(base);
        RigKeys keys = rigKeys(L"happy", true);
        FrontierHttp http;
        scriptHappy(&http);
        std::vector<std::string> progress;
        resetEvents();
        SetEnvironmentVariableW(L"SteamAppId", nullptr);
        const DirectPlan plan = planDirectLaunch(directEnv(&http, keys.keys, &progress), requestFor(game.product, true));
        check(plan.start && plan.reason.empty(), "everything answers: the plan is to start the game: " + plan.reason);
        check(plan.exe == P(game.product, L"EliteDangerous64.exe") && plan.workDir == game.product, "from the product's folder, the executable VersionInfo.txt names");
        check(narrowUtf8(plan.args) == std::string("\"ServerToken ") + kMachineToken + " " + kAuthToken + " /Zz\" /steam /vr /edo --foo", "the command line is the port's, in full");

        check(http.requests.size() == 4 && pathOf(http.requests[0].url) == kTimePath && pathOf(http.requests[1].url) == kAuthPath && pathOf(http.requests[2].url) == kPurchasesPath &&
                  pathOf(http.requests[3].url) == kInstallerPath,
              "four calls, in order: time, steam/auth, purchases, installer");
        if (http.requests.size() == 4) {
            for (const HttpRequest& r : http.requests) {
                check(!r.followRedirects && r.maxBytes == kFrontierMaxBytes && r.url.compare(0, std::strlen(kFrontier), kFrontier) == 0, "no redirect is followed, replies are capped at 4 MiB, and the host is the one given: " + pathOf(r.url));
            }
            const HttpRequest& time = http.requests[0];
            const HttpRequest& auth = http.requests[1];
            const HttpRequest& purchases = http.requests[2];
            const HttpRequest& installer = http.requests[3];
            check(time.url == std::string(kFrontier) + kTimePath && time.headers.empty(), "time has no query and no header");
            check(queryNames(auth.url) == "steamTicket,machineId,fTime" && queryValue(auth.url, "steamTicket") == kFakeTicket && queryValue(auth.url, "machineId") == kExpectedMachineId, "auth: steamTicket, machineId, fTime, with the ticket as hex and the machine ID");
            check(auth.headers.empty() && headerOf(auth, "Authorization") == "<none>", "and no Authorization header at all");
            check(queryNames(purchases.url) == "fTime" && headerOf(purchases, "Authorization") == std::string("bearer ") + kAuthToken, "purchases: fTime only, with the bearer token");
            check(queryNames(installer.url) == "machineToken,authToken,machineId,sku,os,fTime" && queryValue(installer.url, "machineToken") == kMachineToken &&
                      queryValue(installer.url, "authToken") == kAuthToken && queryValue(installer.url, "machineId") == kExpectedMachineId && queryValue(installer.url, "sku") == "FORC-FDEV-DO-38-IBE" &&
                      queryValue(installer.url, "os") == "win" && headerOf(installer, "Authorization") == std::string("bearer ") + kAuthToken,
                  "installer: machineToken, authToken, machineId, sku, os=win, fTime, with the same header, for the Odyssey sku");
            // The server said 1800000000; this machine's clock said 1700000000 and is not used. Each reading
            // of the fake clock is two seconds on.
            check(queryValue(auth.url, "fTime") == "1800000002.00000" && queryValue(purchases.url, "fTime") == "1800000004.00000" && queryValue(installer.url, "fTime") == "1800000006.00000",
                  "fTime is the server's time plus the seconds since, not the local clock: " + queryValue(auth.url, "fTime") + ", " + queryValue(purchases.url, "fTime") + ", " + queryValue(installer.url, "fTime"));
        }

        // Steam: the library beside EDLaunch.exe, in this order, and shut down before the game could start.
        const std::vector<std::string> tags = eventTags();
        const std::vector<std::string> expected = cat({{"HTTP " + kTimePath}, {"load", "init", "client", "pipe", "global_user", "user", "steamid", "ticket"}, {"HTTP " + kAuthPath},
                                                        {"cancel", "shutdown", "unload"}, {"HTTP " + kPurchasesPath, "HTTP " + kInstallerPath}});
        check(tags == expected, "events: " + joined(tags));
        const std::vector<std::string> raw = lines(readAll(g_steamLog));
        bool loadedFromGame = false, appId = false, version = false, cancelled = false;
        for (const std::string& line : raw) {
            std::string lowerLine = line, lowerPath = narrowUtf8(game.dll);
            for (char& c : lowerLine) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
            for (char& c : lowerPath) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
            loadedFromGame = loadedFromGame || lowerLine == "load path=" + lowerPath;
            appId = appId || line == "init appid=359320";
            version = version || line == "user version=SteamUser019";
            cancelled = cancelled || line == "cancel ticket=4242";
        }
        check(loadedFromGame, "steam_api64.dll was loaded by its absolute path, from beside EDLaunch.exe");
        check(appId && version && cancelled, "SteamAppId was 359320 when Steam started, the user interface asked for is SteamUser019, and the ticket handle is the one cancelled");
        wchar_t appIdNow[32]{};
        check(GetEnvironmentVariableW(L"SteamAppId", appIdNow, 32) == 0 && plan.steamAppId,
              "once Steam is released SteamAppId is gone from this process again, and the plan says the game's start sets it");
        check(!leaks(plan.reason) && !leaks(plan.detail), "the reason and the detail hold no token");
        bool progressLeaks = false;
        for (const std::string& line : progress) progressLeaks = progressLeaks || leaks(line);
        check(progress.size() >= 6 && !progressLeaks, "the window was told each step (" + std::to_string(progress.size()) + " lines) and none holds a token");
        check(plan.secrets.size() == 4 && !leaks(maskSecrets(narrowUtf8(plan.args), plan.secrets)) && contains(maskSecrets(narrowUtf8(plan.args), plan.secrets), "<masked>"),
              "masking the command line takes out both tokens and leaves the rest: " + maskSecrets(narrowUtf8(plan.args), plan.secrets));
        check(contains(plan.detail, "Version on disk: 4.2.1.0, Frontier's: 4.2.1.0"), "the detail says the two versions: " + plan.detail);

        // Flat is /novr, the same sign-in.
        FrontierHttp again;
        scriptHappy(&again);
        resetEvents();
        const DirectPlan flat = planDirectLaunch(directEnv(&again, keys.keys, nullptr), requestFor(game.product, false));
        check(flat.start && narrowUtf8(flat.args) == std::string("\"ServerToken ") + kMachineToken + " " + kAuthToken + " /Zz\" /steam /novr /edo --foo", "flat is /novr");

        // The product's own arguments.
        FrontierHttp bare;
        scriptHappy(&bare);
        bare.script[kPurchasesPath] = {jsonReply(purchasesJson("", ""))};
        const DirectPlan none = planDirectLaunch(directEnv(&bare, keys.keys, nullptr), requestFor(game.product, true));
        check(none.start && narrowUtf8(none.args) == std::string("\"ServerToken ") + kMachineToken + " " + kAuthToken + " \" /steam /vr", "with no arguments of its own: " + narrowUtf8(none.args));
        FrontierHttp test;
        scriptHappy(&test);
        test.script[kPurchasesPath] = {jsonReply(purchasesJson("", "/Zz", true))};
        const DirectPlan testApi = planDirectLaunch(directEnv(&test, keys.keys, nullptr), requestFor(game.product, true));
        check(testApi.start && contains(narrowUtf8(testApi.args), " /Test /Zz\" /steam /vr"), "a test-API product adds /Test before its server arguments: " + narrowUtf8(testApi.args));

        // VersionInfo.txt: steamaware, offline, a byte order mark.
        writeVersionInfo(game.product, "4.2.1.0", false, false, true);
        FrontierHttp unaware;
        scriptHappy(&unaware);
        const DirectPlan notSteam = planDirectLaunch(directEnv(&unaware, keys.keys, nullptr), requestFor(game.product, true));
        check(notSteam.start && !contains(narrowUtf8(notSteam.args), "/steam") && contains(narrowUtf8(notSteam.args), "/vr"), "steamaware false drops /steam (and a byte order mark in VersionInfo.txt is read past)");
        writeVersionInfo(game.product, "4.2.1.0", true, true);
        FrontierHttp offline;
        scriptHappy(&offline);
        const DirectPlan off = planDirectLaunch(directEnv(&offline, keys.keys, nullptr), requestFor(game.product, true));
        check(off.start && narrowUtf8(off.args).compare(0, 6, "\"\" /st") == 0, "an offline product is given an empty server token: " + std::string(contains(narrowUtf8(off.args), kAuthToken) ? "(tokens present)" : narrowUtf8(off.args)));
        dropKeys(keys);
    }

    // A time call that fails is not a failure: the local clock stands in.
    {
        int rows = 0;
        for (const Reply& timeReply : {noAnswer("no route"), statusReply(500), jsonReply("not json"), jsonReply("{\"unixTimestamp\":\"soon\"}")}) {
            ++rows;
            const std::wstring base = fresh("direct-time");
            const GameTree game = makeGame(base);
            RigKeys keys = rigKeys(L"time", true);
            FrontierHttp http;
            scriptHappy(&http);
            http.script[kTimePath] = {timeReply};
            resetEvents();
            const DirectPlan plan = planDirectLaunch(directEnv(&http, keys.keys, nullptr), requestFor(game.product, true));
            check(plan.start, "a time call that fails does not stop the launch (row " + std::to_string(rows) + "): " + plan.reason);
            check(http.requests.size() == 4 && queryValue(http.requests[1].url, "fTime") == "1700000002.00000", "and fTime is the local UTC clock plus the seconds since: " + (http.requests.size() > 1 ? queryValue(http.requests[1].url, "fTime") : std::string("?")));
            dropKeys(keys);
        }
        check(rows == 4, "the time rows were all run");
    }

    // Falling back: every row of the table, with Steam closed down each time and nothing started.
    {
        const std::string T = "HTTP " + kTimePath, A = "HTTP " + kAuthPath, Pu = "HTTP " + kPurchasesPath, I = "HTTP " + kInstallerPath;
        const std::vector<std::string> up = {"load", "init", "client", "pipe", "global_user", "user", "steamid", "ticket"};
        const std::vector<std::string> down = {"cancel", "shutdown", "unload"};
        struct Row {
            std::string name;
            std::function<void(FrontierHttp&, const GameTree&)> arrange;
            std::string steamMode;
            std::vector<std::string> events;
            std::string reason;
        };
        auto authReplies = [](std::vector<Reply> replies) {
            return [replies](FrontierHttp& h, const GameTree&) { h.script[kAuthPath] = replies; };
        };
        auto purchaseReplies = [](std::vector<Reply> replies) {
            return [replies](FrontierHttp& h, const GameTree&) { h.script[kPurchasesPath] = replies; };
        };
        auto installerReplies = [](std::vector<Reply> replies) {
            return [replies](FrontierHttp& h, const GameTree&) { h.script[kInstallerPath] = replies; };
        };
        auto nothing = [](FrontierHttp&, const GameTree&) {};
        const std::vector<std::string> afterAuth1 = cat({{T}, up, {A}, down});
        Reply bigBody;
        bigBody.body = "{\"purchases\":[],\"pad\":\"" + std::string(5u << 20, 'x') + "\"}";
        std::vector<Row> rows = {
            // transport failure, 5xx, or 400, 401, 403: say so, EDLaunch route
            {"auth: no answer", authReplies({noAnswer("could not connect (Windows error 12029)")}), "", afterAuth1, "could not be reached"},
            {"auth: 503", authReplies({statusReply(503)}), "", afterAuth1, "unavailable"},
            {"auth: 500", authReplies({statusReply(500)}), "", afterAuth1, "unavailable"},
            {"auth: 400", authReplies({statusReply(400)}), "", afterAuth1, "refused the request (HTTP 400)"},
            {"auth: 401", authReplies({statusReply(401)}), "", afterAuth1, "refused the request (HTTP 401)"},
            {"auth: 403", authReplies({statusReply(403)}), "", afterAuth1, "refused the request (HTTP 403)"},
            // the ownership page: once more, and a second page is the answer
            {"auth: the ownership page twice", authReplies({htmlReply(), htmlReply()}), "", cat({{T}, up, {A, A}, down}), "confirm that this account owns the game"},
            // 302 and 307: the accounts need linking
            {"auth: 302", authReplies({statusReply(302)}), "", afterAuth1, "Steam and Frontier accounts need linking (HTTP 302)"},
            {"auth: 307", authReplies({statusReply(307)}), "", afterAuth1, "Steam and Frontier accounts need linking (HTTP 307)"},
            // an unexpected reply
            {"auth: 404", authReplies({statusReply(404)}), "", afterAuth1, "does not know (HTTP 404)"},
            {"auth: no tokens", authReplies({jsonReply("{\"error_enum\":\"x\",\"message\":\"y\"}")}), "", afterAuth1, "carried no tokens"},
            {"auth: one token only", authReplies({jsonReply(std::string("{\"authToken\":\"") + kAuthToken + "\"}")}), "", afterAuth1, "carried no tokens"},
            {"auth: not JSON", authReplies({jsonReply("nonsense")}), "", afterAuth1, "not in the form"},
            {"auth: too large", authReplies({bigBody}), "", afterAuth1, "larger than allowed"},
            // the purchases
            {"purchases: 403", purchaseReplies({statusReply(403)}), "", cat({afterAuth1, {Pu}}), "refused the request (HTTP 403)"},
            {"purchases: 503", purchaseReplies({statusReply(503)}), "", cat({afterAuth1, {Pu}}), "unavailable"},
            {"purchases: the ownership page twice", purchaseReplies({htmlReply(), htmlReply()}), "", cat({afterAuth1, {Pu, Pu}}), "confirm that this account owns the game"},
            {"purchases: 307", purchaseReplies({statusReply(307)}), "", cat({afterAuth1, {Pu}}), "need linking"},
            {"purchases: not the product", purchaseReplies({jsonReply("{\"purchases\":[{\"product_sku\":\"X\",\"directory\":\"elite-dangerous-64\"}]}")}), "", cat({afterAuth1, {Pu}}), "not among the products"},
            {"purchases: none", purchaseReplies({jsonReply("{\"purchases\":[]}")}), "", cat({afterAuth1, {Pu}}), "not among the products"},
            {"purchases: not a list", purchaseReplies({jsonReply("{\"purchases\":5}")}), "", cat({afterAuth1, {Pu}}), "not in the form"},
            {"purchases: too large", purchaseReplies({bigBody}), "", cat({afterAuth1, {Pu}}), "larger than allowed"},
            // the game's version
            {"installer: 503", installerReplies({statusReply(503)}), "", cat({afterAuth1, {Pu, I}}), "unavailable"},
            {"installer: a different version", installerReplies({jsonReply("{\"version\":\"4.2.2.0\"}")}), "", cat({afterAuth1, {Pu, I}}), "game needs patching (installed 4.2.1.0, current 4.2.2.0)"},
            {"installer: no version", installerReplies({jsonReply("{\"remotePath\":\"x\"}")}), "", cat({afterAuth1, {Pu, I}}), "carried no version"},
            {"installer: the ownership page twice", installerReplies({htmlReply(), htmlReply()}), "", cat({afterAuth1, {Pu, I, I}}), "confirm that this account owns the game"},
            // Steam: no library, a library that will not load or is not Steam's, Steam not running, no user, no id, no ticket
            {"steam: the library is missing", [](FrontierHttp&, const GameTree& g) { DeleteFileW(g.dll.c_str()); }, "", {},"steam_api64.dll was not found beside Elite's launcher"},
            {"steam: the library will not load", [](FrontierHttp&, const GameTree& g) { writeAll(g.dll, "this is not a library"); }, "", {T}, "could not be loaded"},
            {"steam: the library is not Steam's", [](FrontierHttp&, const GameTree& g) { copyOfSystemDll(g.dll); }, "", {T}, "not a version the launcher can use"},
            {"steam: not running", nothing, "init_fails", {T, "load", "init", "unload"}, "Make sure the Steam client is running"},
            {"steam: no client", nothing, "no_client", {T, "load", "init", "client", "shutdown", "unload"}, "would not give the launcher your account"},
            {"steam: no pipe", nothing, "no_pipe", {T, "load", "init", "client", "pipe", "shutdown", "unload"}, "would not give the launcher your account"},
            {"steam: no global user", nothing, "no_global_user", {T, "load", "init", "client", "pipe", "global_user", "shutdown", "unload"}, "would not give the launcher your account"},
            {"steam: no user interface", nothing, "no_user", {T, "load", "init", "client", "pipe", "global_user", "user", "shutdown", "unload"}, "would not give the launcher your account"},
            {"steam: a zero Steam ID", nothing, "zero_id", {T, "load", "init", "client", "pipe", "global_user", "user", "steamid", "shutdown", "unload"}, "would not give the launcher your account"},
            {"steam: no ticket", nothing, "no_ticket", {T, "load", "init", "client", "pipe", "global_user", "user", "steamid", "ticket", "shutdown", "unload"}, "would not give the launcher your account"},
            // the folder
            {"folder: no VersionInfo.txt", [](FrontierHttp&, const GameTree& g) { DeleteFileW(P(g.product, L"VersionInfo.txt").c_str()); }, "", {}, "VersionInfo.txt could not be read"},
            {"folder: a version nobody can read", [](FrontierHttp&, const GameTree& g) { writeVersionInfo(g.product, "four"); }, "", {}, "cannot read"},
            {"folder: no executable", [](FrontierHttp&, const GameTree& g) { DeleteFileW(P(g.product, L"EliteDangerous64.exe").c_str()); }, "", {}, "program was not found"},
            {"folder: no EDLaunch.exe above it", [](FrontierHttp&, const GameTree& g) { DeleteFileW(g.edlaunch.c_str()); }, "", {}, "steam_api64.dll was not found"},
        };
        int ran = 0;
        for (const Row& row : rows) {
            ++ran;
            const std::wstring base = fresh("direct-row");
            const GameTree game = makeGame(base);
            RigKeys keys = rigKeys(L"row", true);
            FrontierHttp http;
            scriptHappy(&http);
            row.arrange(http, game);
            setSteamMode(row.steamMode.c_str());
            resetEvents();
            std::vector<std::string> progress;
            const DirectPlan plan = planDirectLaunch(directEnv(&http, keys.keys, &progress), requestFor(game.product, true));
            setSteamMode("");
            check(!plan.start && plan.exe.empty() && plan.args.empty(), row.name + ": the plan is to fall back, with nothing to start");
            check(contains(plan.reason, row.reason), row.name + ": the reason says so (" + row.reason + "): " + plan.reason);
            const std::string line = fallbackLine(plan.reason);
            check(contains(line, "Steam instead") && contains(line, "mode it is set to") && contains(line, plan.reason), row.name + ": the band's line gives the reason and the way on: " + line);
            check(eventTags() == row.events, row.name + ": events " + joined(eventTags()) + "   expected " + joined(row.events));
            bool progressLeaks = leaks(plan.reason) || leaks(plan.detail) || leaks(line);
            for (const std::string& p : progress) progressLeaks = progressLeaks || leaks(p);
            check(!progressLeaks, row.name + ": no token in the reason, the detail, the line or the progress");
            dropKeys(keys);
        }
        check(ran == 40 && static_cast<size_t>(ran) == rows.size(), "every row of the fallback table was run: " + std::to_string(ran));
    }

    // The ownership page that recovers on the retry: the second answer is taken, and Steam was only asked once.
    {
        const std::wstring base = fresh("direct-retry");
        const GameTree game = makeGame(base);
        RigKeys keys = rigKeys(L"retry", true);
        const std::string T = "HTTP " + kTimePath, A = "HTTP " + kAuthPath, Pu = "HTTP " + kPurchasesPath, I = "HTTP " + kInstallerPath;
        for (int which = 0; which < 3; ++which) {
            FrontierHttp http;
            scriptHappy(&http);
            const Reply good = http.script[which == 0 ? kAuthPath : which == 1 ? kPurchasesPath : kInstallerPath].front();
            http.script[which == 0 ? kAuthPath : which == 1 ? kPurchasesPath : kInstallerPath] = {htmlReply(), good};
            resetEvents();
            std::vector<std::string> progress;
            const DirectPlan plan = planDirectLaunch(directEnv(&http, keys.keys, &progress), requestFor(game.product, true));
            check(plan.start, "an ownership page that goes away on the retry is not the end (call " + std::to_string(which + 1) + "): " + plan.reason);
            const std::vector<std::string> expected =
                cat({{T}, {"load", "init", "client", "pipe", "global_user", "user", "steamid", "ticket"}, which == 0 ? std::vector<std::string>{A, A} : std::vector<std::string>{A},
                     {"cancel", "shutdown", "unload"}, which == 1 ? std::vector<std::string>{Pu, Pu} : std::vector<std::string>{Pu}, which == 2 ? std::vector<std::string>{I, I} : std::vector<std::string>{I}});
            check(eventTags() == expected, "the call was made twice and nothing else was repeated: " + joined(eventTags()));
            bool said = false;
            for (const std::string& p : progress) said = said || contains(p, "once more");
            check(said, "and the window was told it was trying again");
        }
        dropKeys(keys);
    }

    // The reply cap and the tokens on the wire, through the real client, in testHttp. A stop in the middle:
    {
        const std::wstring base = fresh("direct-cancel");
        const GameTree game = makeGame(base);
        RigKeys keys = rigKeys(L"cancel", true);
        FrontierHttp http;
        scriptHappy(&http);
        std::atomic<bool> stop{true};
        DirectEnv env = directEnv(&http, keys.keys, nullptr);
        env.cancel = &stop;
        resetEvents();
        const DirectPlan plan = planDirectLaunch(env, requestFor(game.product, true));
        check(!plan.start && http.requests.empty() && eventTags().empty(), "a launch stopped before it began contacts nothing and loads nothing");
        dropKeys(keys);
    }
}

// The session: the band's behaviour without a window.
struct DirectRig {
    Ui ui;
    FrontierHttp http;
    RigKeys keys;
    std::wstring base;
    GameTree game;
    std::vector<std::string> seen;  // the line at every change
    struct Start {
        std::wstring exe, args, dir;
        std::wstring appId;  // SteamAppId as the game would have inherited it, or "(none)"
    };
    std::vector<Start> started;
    std::vector<HANDLE> processes;
    int minimised = 0, restored = 0;  // windowAside(true) and windowAside(false)
    Recorder rec;
    std::unique_ptr<LauncherSession> session;

    // A Frontier-store install's questions, answered from these lists (an empty list is a Cancel). They are
    // called on the window's thread, which is this one: the rig checks that, and what each was told.
    struct LoginAnswer {
        bool ok;
        std::string email, password;
        bool remember;
    };
    struct CodeAnswer {
        bool ok;
        std::string code;
    };
    std::vector<LoginAnswer> loginAnswers;
    std::vector<CodeAnswer> codeAnswers;
    std::vector<std::string> loginNotes, loginEmails, codeNotes, codeEmails;
    std::vector<bool> loginRemembers, askedOnWindowThread;
    std::vector<StoredLogin> fileWhenAsked;  // what frontier-login.dat held when the login was asked for
    std::thread::id windowThread = std::this_thread::get_id();
    std::wstring loginPath;

    explicit DirectRig(const std::string& name, const std::string& ini, bool frontierStore = false, bool directOffered = true) {
        base = fresh(name);
        game = frontierStore ? makeFrontierStore(base) : makeGame(base);
        loginPath = P(base, L"launcher\\frontier-login.dat");
        keys = rigKeys(widenUtf8(name), true);
        scriptHappy(&http);
        if (!ini.empty()) writeAll(P(base, L"launcher\\launcher.ini"), ini);
        resetEvents();
        SessionEnv e;
        e.roots.dataRoot = base;
        e.roots.canonical = false;
        e.selfExe = P(base, L"self.exe");
        e.directLaunchOffered = directOffered;
        e.keys = g_testKeys;
        e.makeHttp = [this]() { return std::unique_ptr<HttpClient>(new Share(&http)); };
        e.post = [this](std::function<void()> f) { ui.post(std::move(f)); };
        e.changed = [this]() {
            ++ui.changed;
            seen.push_back(session ? session->playLine() : std::string());
        };
        e.closeWindow = [this]() { ++ui.closed; };
        e.windowAside = [this](bool aside) {
            ui.aside.push_back(aside);
            ++(aside ? minimised : restored);
        };
        e.frontierBase = kFrontier;
        e.machineKeys = keys.keys;
        e.clock.unixNow = []() { return 1700000000ll; };
        e.askLogin = [this](const std::string& note, LoginForm* form) {
            askedOnWindowThread.push_back(std::this_thread::get_id() == windowThread);
            loginNotes.push_back(note);
            loginEmails.push_back(form->email);
            loginRemembers.push_back(form->remember);
            StoredLogin onDisk;
            loadFrontierLogin(loginPath, &onDisk);
            fileWhenAsked.push_back(onDisk);
            const size_t n = loginNotes.size() - 1;
            if (n >= loginAnswers.size() || !loginAnswers[n].ok) return false;
            form->email = loginAnswers[n].email;
            form->password = loginAnswers[n].password;
            form->remember = loginAnswers[n].remember;
            return true;
        };
        e.askCode = [this](const std::string& email, const std::string& note, std::string* code) {
            askedOnWindowThread.push_back(std::this_thread::get_id() == windowThread);
            codeEmails.push_back(email);
            codeNotes.push_back(note);
            const size_t n = codeNotes.size() - 1;
            if (n >= codeAnswers.size() || !codeAnswers[n].ok) return false;
            *code = codeAnswers[n].code;
            return true;
        };
        e.startGame = [this](const std::wstring& exe, const std::wstring& args, const std::wstring& dir) -> HANDLE {
            wchar_t appId[32]{};
            const std::wstring inherited = GetEnvironmentVariableW(L"SteamAppId", appId, 32) ? std::wstring(appId) : std::wstring(L"(none)");
            started.push_back({exe, args, dir, inherited});
            eventLog("START");
            return startProgram(P(g_fakes, kFakeGame), L"--run-ms 700");
        };
        session.reset(new LauncherSession(e));
    }
    ~DirectRig() {
        session.reset();
        dropKeys(keys);
    }
    // Play, with the fake programs' names and quick timing for the Steam route that follows a fallback.
    void play(const std::wstring& source, bool vr, bool elevated, const PreparePlaySettings& prepare = {}) {
        WatchNames names;
        names.game = kFakeGame;
        names.edlaunch = kFakeEd;
        WatchTiming timing;
        timing.pollMs = 40;
        timing.startupWaitMs = 300;
        timing.closeWaitMs = 100;
        session->beginPlay(source, game.product, vr, elevated, rec.ops(), names, timing, {}, prepare);
    }
    bool anyLineLeaks() const {
        for (const std::string& s : seen) {
            if (leaks(s)) return true;
        }
        return leaks(session->playLine());
    }
};

void testDirectSession() {
    section("direct: the session");
    endFakes();
    const std::string steamUri = "steam://rungameid/359320";
    auto uris = [](const Recorder& r) {
        std::vector<std::string> out;
        for (const std::wstring& u : r.uris) out.push_back(narrowUtf8(u));
        return out;
    };

    // Off by default: no key, the Steam route as before, and nothing contacted or loaded.
    {
        DirectRig rig("direct-off", std::string());
        check(!rig.session->directLaunch(), "with no key the setting is off");
        rig.play(L"Steam", true, false);
        check(rig.ui.pump([&]() { return !rig.session->playing(); }), "the Steam route's watcher ends");
        check(uris(rig.rec) == std::vector<std::string>{steamUri} && rig.started.empty() && rig.http.requests.empty() && eventTags().empty(),
              "Play on Steam opens steam://rungameid/359320 and contacts nothing, starts nothing and loads nothing");
        // Other values are off too.
        int others = 0;
        for (const char* value : {"off", "ON", "yes", "1", "true", "on "}) {
            DirectRig other("direct-off-" + std::to_string(++others), std::string("direct_launch=") + value + "\n");
            check(!other.session->directLaunch(), std::string("direct_launch=") + value + " is off");
        }
        check(others == 6, "every other value was tried");
    }

    // Not offered (the launcher under Wine): direct_launch=on in launcher.ini changes nothing. The setting
    // reads false, Play on a Steam install opens steam://rungameid/359320 and starts no game directly, and
    // the window has no checkbox to show (directLaunchOffered() is what it asks). The saved key is untouched.
    {
        DirectRig rig("direct-not-offered", "direct_launch=on\n", false, false);
        check(!rig.session->directLaunchOffered(), "the session reports direct launch as not offered");
        check(!rig.session->directLaunch(), "with direct launch not offered, direct_launch=on reads as off");
        rig.play(L"Steam", true, false);
        check(rig.ui.pump([&]() { return !rig.session->playing(); }), "the Steam route's watcher ends when direct launch is not offered");
        check(uris(rig.rec) == std::vector<std::string>{steamUri} && rig.started.empty() && rig.http.requests.empty() && eventTags().empty(),
              "Play on Steam opens steam://rungameid/359320 and starts no game directly, contacts nothing, loads nothing");
        LauncherState state;
        state.load(P(P(rig.base, L"launcher"), L"launcher.ini"), nullptr);
        check(state.directLaunch(), "the saved direct_launch=on is left as it was");
        DirectRig offered("direct-offered", "direct_launch=on\n");
        check(offered.session->directLaunchOffered() && offered.session->directLaunch(), "offered is the default, and then the saved setting stands");
    }

    // On: direct. The game is started by the launcher, the window steps aside and comes back and stays open,
    // and nothing else is opened.
    {
        DirectRig rig("direct-on", "direct_launch=on\n");
        check(rig.session->directLaunch(), "direct_launch=on is on");
        rig.play(L"Steam", false, false);
        check(rig.session->playing() && contains(rig.session->playLine(), "Signing in"), "Play marks the session busy at once, with the first line: " + rig.session->playLine());
        check(rig.ui.pump([&]() { return rig.restored == 1; }), "the window comes back when the game exits");
        check(rig.started.size() == 1 && rig.started[0].exe == P(rig.game.product, L"EliteDangerous64.exe") && rig.started[0].dir == rig.game.product, "the game is started once, from its own folder");
        check(!rig.started.empty() && narrowUtf8(rig.started[0].args) == std::string("\"ServerToken ") + kMachineToken + " " + kAuthToken + " /Zz\" /language " + gameLanguageArgument(L"", systemGameLanguageCode()) + " /steam /novr /edo --foo", "with the port's command line, /novr for flat");
        check(rig.rec.uris.empty() && rig.rec.spawns.empty(), "no store address is opened and nothing is spawned");
        check(rig.ui.aside == std::vector<bool>{true, false} && rig.ui.closed == 0,
              "the window stepped aside once when the game started, came back when it ended, and was not closed");
        check(!rig.session->playing() && rig.session->playLine() == "Elite has closed.", "and the line ends: " + rig.session->playLine());
        const std::vector<std::string> tags = eventTags();
        const int start = eventIndex(tags, "START");
        check(start >= 0 && eventIndex(tags, "cancel") >= 0 && eventIndex(tags, "cancel") < start && eventIndex(tags, "shutdown") < start && eventIndex(tags, "unload") < start && start == static_cast<int>(tags.size()) - 1,
              "the ticket was cancelled, Steam shut down and its library unloaded before the game was started: " + joined(tags));
        LauncherState state;
        state.load(P(P(rig.base, L"launcher"), L"launcher.ini"), nullptr);
        check(state.mode(rig.game.product) == "flat" && state.directLaunch(), "flat is remembered for the install, and the setting is still on");
        check(state.lastInstall() == rig.game.product, "a direct launch remembers its install for the next start");
        check(!rig.anyLineLeaks(), "no line the band showed (" + std::to_string(rig.seen.size()) + ") holds a token");
        check(!treeHas(rig.base, {kAuthToken, kMachineToken, kFakeTicket, kExpectedMachineId}), "no token, ticket or machine ID is in any file under the data root");
    }

    // VR: the same, with /vr.
    {
        DirectRig rig("direct-vr", "direct_launch=on\n");
        rig.play(L"Steam", true, false);
        check(rig.ui.pump([&]() { return rig.restored == 1; }) && rig.started.size() == 1 && contains(narrowUtf8(rig.started[0].args), " /steam /vr /edo --foo"), "Play VR starts the game with /vr");
    }

    // One window, a Steam launch and then a Frontier-store one (the window stays open after a game now):
    // only the Steam game gets Steam's app id, and the process's environment is as it was in between.
    {
        SetEnvironmentVariableW(L"SteamAppId", nullptr);
        {
            DirectRig rig("appid-steam", "direct_launch=on\n");
            rig.play(L"Steam", true, false);
            check(rig.ui.pump([&]() { return rig.restored == 1; }) && rig.started.size() == 1 && rig.started[0].appId == L"359320",
                  "the Steam game was started with SteamAppId=359320: " + (rig.started.empty() ? std::string("(not started)") : narrowUtf8(rig.started[0].appId)));
        }
        wchar_t between[32]{};
        check(GetEnvironmentVariableW(L"SteamAppId", between, 32) == 0, "after it, the launcher's own environment has no SteamAppId: " + narrowUtf8(between));
        {
            DirectRig rig("appid-store", "direct_launch=on\n", true);
            scriptStore(&rig.http, false);
            saveLogin(rig.loginPath, kPassword, kMachineToken);
            rig.play(L"Frontier launcher", true, false);
            check(rig.ui.pump([&]() { return rig.restored == 1; }) && rig.started.size() == 1 && rig.started[0].appId == L"(none)",
                  "the Frontier-store game started next inherits no SteamAppId: " + (rig.started.empty() ? std::string("(not started)") : narrowUtf8(rig.started[0].appId)));
        }
        // A value the user's own environment had is put back as it was, not removed.
        SetEnvironmentVariableW(L"SteamAppId", L"12345");
        {
            DirectRig rig("appid-kept", "direct_launch=on\n");
            rig.play(L"Steam", true, false);
            check(rig.ui.pump([&]() { return rig.restored == 1; }) && rig.started.size() == 1 && rig.started[0].appId == L"359320", "a Steam start still gets 359320 for itself");
        }
        wchar_t kept[32]{};
        GetEnvironmentVariableW(L"SteamAppId", kept, 32);
        check(std::wstring(kept) == L"12345", "and the value that was there before is back afterwards: " + narrowUtf8(kept));
        SetEnvironmentVariableW(L"SteamAppId", nullptr);
    }

    // Elevated: refused before anything is contacted.
    {
        DirectRig rig("direct-elevated", "direct_launch=on\n");
        rig.play(L"Steam", true, true);
        check(!rig.session->playing() && contains(rig.session->playLine(), "administrator") && rig.session->playLine() == elevatedRefusal(), "an elevated launcher says why it will not start Elite: " + rig.session->playLine());
        check(rig.http.requests.empty() && rig.started.empty() && rig.rec.uris.empty() && rig.rec.spawns.empty() && eventTags().empty(), "and contacts nothing, loads nothing and starts nothing");
    }

    // Fallbacks, through the session: the reason in the line, then the Steam route, and no game started.
    {
        struct Case {
            const char* name;
            std::function<void(DirectRig&)> arrange;
            const char* mode;
            const char* reason;
        };
        const std::vector<Case> cases = {
            {"a refusal", [](DirectRig& r) { r.http.script[kAuthPath] = {statusReply(403)}; }, "", "refused the request (HTTP 403)"},
            {"no answer", [](DirectRig& r) { r.http.script[kAuthPath] = {noAnswer("no route")}; }, "", "could not be reached"},
            {"the ownership page twice", [](DirectRig& r) { r.http.script[kAuthPath] = {htmlReply(), htmlReply()}; }, "", "confirm that this account owns the game"},
            {"accounts to link", [](DirectRig& r) { r.http.script[kAuthPath] = {statusReply(302)}; }, "", "need linking"},
            {"a game that needs patching", [](DirectRig& r) { r.http.script[kInstallerPath] = {jsonReply("{\"version\":\"9.9.9.9\"}")}; }, "", "game needs patching"},
            {"Steam not running", [](DirectRig&) {}, "init_fails", "Steam client is running"},
        };
        int ran = 0;
        for (const Case& c : cases) {
            ++ran;
            DirectRig rig(std::string("direct-fallback-") + std::to_string(ran), "direct_launch=on\n");
            c.arrange(rig);
            setSteamMode(c.mode);
            rig.play(L"Steam", true, false);
            check(rig.ui.pump([&]() { return rig.rec.uris.size() == 1 && !rig.session->playing(); }), std::string(c.name) + ": the Steam route is taken and its watcher ends");
            setSteamMode("");
            check(uris(rig.rec) == std::vector<std::string>{steamUri} && rig.started.empty() && rig.ui.closed == 0, std::string(c.name) + ": Steam's address is opened and no game is started");
            bool said = false;
            for (const std::string& line : rig.seen) said = said || (contains(line, "Direct launch did not work") && contains(line, c.reason) && contains(line, "mode it is set to"));
            check(said, std::string(c.name) + ": the band's line said why and that the game uses the mode it is set to");
            check(eventIndex(eventTags(), "START") < 0, std::string(c.name) + ": nothing was started");
            check(!rig.anyLineLeaks() && !treeHas(rig.base, {kAuthToken, kMachineToken, kFakeTicket, kExpectedMachineId}), std::string(c.name) + ": no token in a line or a file");
        }
        check(ran == 6, "every fallback case was run through the session");
    }

    // Steam signs in itself. Epic, with the checkbox on, skips the Epic launcher and starts
    // its own EDLaunch. A picked folder still takes EDLaunch's ordinary route.
    {
        DirectRig rig("direct-other-stores", "direct_launch=on\n");
        writeAll(P(rig.game.root, L"EDLaunch\\EDLaunch.exe"), "x");
        WatchNames names;
        names.game = kFakeGame;
        names.edlaunch = kFakeEd;
        WatchTiming timing;
        timing.pollMs = 40;
        timing.startupWaitMs = 200;
        timing.closeWaitMs = 100;
        rig.session->beginPlay(L"Epic", rig.game.product, true, false, rig.rec.ops(), names, timing);
        rig.session->shutdown();
        check(rig.rec.uris.size() == 1 && rig.rec.uris[0].find(L"com.epicgames.launcher://") == 0 && rig.rec.spawns.empty() &&
                  rig.http.requests.empty() && rig.started.empty() && eventTags().empty(),
              "an Epic install with the checkbox asks Epic to start the stand-in and contacts nothing");
        DirectRig frontier("direct-frontier-store", "direct_launch=on\n");
        writeAll(P(frontier.game.root, L"EDLaunch\\EDLaunch.exe"), "x");
        frontier.session->beginPlay(L"Folder you chose", frontier.game.product, true, false, frontier.rec.ops(), names, timing);
        frontier.session->shutdown();
        check(frontier.rec.spawns.size() == 1 && frontier.http.requests.empty() && frontier.started.empty(), "and so does a folder started through EDLaunch");
    }

    // The checkbox's rules: asked first, a No leaves it off, turning it off does not ask.
    {
        DirectRig rig("direct-dialog", std::string());
        int asked = 0;
        check(!rig.session->setDirectLaunch(true, [&]() { ++asked; return false; }) && asked == 1 && !rig.session->directLaunch(), "turning it on asks, and a No leaves it off");
        check(!exists(P(P(rig.base, L"launcher"), L"launcher.ini")) || !contains(readAll(P(P(rig.base, L"launcher"), L"launcher.ini")), "direct_launch"), "and writes nothing");
        rig.play(L"Steam", true, false);
        rig.ui.pump([&]() { return !rig.session->playing() && rig.rec.uris.size() == 1; });
        check(rig.http.requests.empty() && rig.started.empty(), "so Play after a No is the Steam route");
        check(!rig.session->setDirectLaunch(true, nullptr), "with no way to ask, it stays off");
        check(rig.session->setDirectLaunch(true, [&]() { ++asked; return true; }) && asked == 2 && rig.session->directLaunch(), "a Yes turns it on");
        LauncherState state;
        state.load(P(P(rig.base, L"launcher"), L"launcher.ini"), nullptr);
        check(state.get("direct_launch") == "on" && state.directLaunch(), "and launcher.ini says on");
        check(rig.session->setDirectLaunch(true, [&]() { ++asked; return false; }) && asked == 2, "turning it on when it is on does not ask again");
        check(!rig.session->setDirectLaunch(false, [&]() { ++asked; return false; }) && asked == 2 && !rig.session->directLaunch(), "turning it off does not ask");
        state.load(P(P(rig.base, L"launcher"), L"launcher.ini"), nullptr);
        check(state.get("direct_launch") == "off" && !state.directLaunch(), "and launcher.ini says off");
        const std::string question = kDirectLaunchQuestion;
        check(question.find("Start Elite directly instead of through Frontier's launcher?") == 0 && contains(question, "No password or token is stored.") && contains(question, "Frontier has not approved this.") &&
                  contains(question, "Untick this at any time to go back to Frontier's launcher.") && question.size() > 11 && question.substr(question.size() - 11) == "Turn it on?",
              "the question says what the setting does and that Frontier has not approved it");
        const std::string epicQuestion = kDirectLaunchQuestionEpic;
        check(epicQuestion.find("Skip the Epic launcher and pick VR or flat here?") == 0 &&
                  contains(epicQuestion, "signs in to Epic and Frontier") && contains(epicQuestion, "starts Elite itself") &&
                  contains(epicQuestion, "EDLaunch_orig.exe") && contains(epicQuestion, "exits once Elite is running") &&
                  contains(epicQuestion, "Frontier has not approved this.") && epicQuestion.find("stores nothing") == std::string::npos &&
                  epicQuestion.find("password") == std::string::npos && epicQuestion.find("secret") == std::string::npos &&
                  epicQuestion.size() > 11 && epicQuestion.substr(epicQuestion.size() - 11) == "Turn it on?",
              "the Epic question says the stand-in signs in and starts Elite, and does not claim that nothing is stored");
    }
}

void testEpicCommands() {
    section("Epic: selected install in headless Play and direct dry run");
    auto parseStore = [](std::vector<std::wstring> words) {
        std::vector<wchar_t*> argv;
        std::wstring exe = L"ed-up-launcher.exe";
        argv.push_back(&exe[0]);
        for (std::wstring& word : words) argv.push_back(&word[0]);
        return parseArgs(static_cast<int>(argv.size()), argv.data());
    };
    const AppArgs epicStore = parseStore({L"--dir", L"D:\\Elite", L"--store", L"epic"});
    const AppArgs steamStore = parseStore({L"--store=steam", L"--dir=D:\\Elite"});
    const AppArgs frontierStore = parseStore({L"--store", L"frontier", L"--dir", L"D:\\Elite"});
    check(!epicStore.badArg && epicStore.store == L"Epic" && !steamStore.badArg && steamStore.store == L"Steam" &&
              !frontierStore.badArg && frontierStore.store == L"Frontier launcher",
          "an explicit store accepts each supported name with its selected folder");
    check(parseStore({L"--store", L"epic"}).badArg && parseStore({L"--store"}).badArg &&
              parseStore({L"--store=other", L"--dir", L"D:\\Elite"}).badArg,
          "a store needs an exact folder and a supported value");
    {
        DirectRig rig("epic-host-dry-run", "direct_launch=on\n", true);
        const std::vector<GameInstall> noWindowsMetadata;
        const AppArgs args = parseStore({L"--direct-dry-run", L"--dir", rig.game.product, L"--store", L"epic", L"--vr"});
        GameInstall selected;
        check(!args.badArg && args.store == L"Epic" && describeSelectedDir(args, &selected, &noWindowsMetadata) &&
                  selected.source == L"Epic" && selected.dir == canonicalPath(rig.game.product),
              "the explicit store labels only the confirmed product even without Windows metadata");
        const std::wstring mirrorRoot = P(rig.base, L"mirrors");
        check(mirrorDirFor(selected, mirrorRoot) == P(mirrorRoot, L"elite-dangerous-odyssey-64-epic"),
              "the explicit Epic product uses the same store mirror as a Windows-discovered Epic product");
        GameInstall conflicting = selected;
        conflicting.source = L"Steam";
        const std::vector<GameInstall> conflictingInventory = {conflicting};
        check(describeSelectedDir(args, &selected, &conflictingInventory) && selected.source == L"Epic",
              "the host's store context remains authoritative over conflicting prefix metadata for that product");
        AppArgs detected = args;
        detected.store.clear();
        check(describeSelectedDir(detected, &selected, &conflictingInventory) && selected.source == L"Steam",
              "without explicit store context the inventory remains authoritative");
        const GameTree other = makeFrontierStore(P(rig.base, L"another-install"));
        detected.dir = other.product;
        check(describeSelectedDir(detected, &selected, &conflictingInventory) && selected.source == L"Folder you chose",
              "a separately chosen install never borrows the explicit Epic source");
        AppArgs root = args;
        root.dir = rig.game.root;
        check(!describeSelectedDir(root, &selected, &noWindowsMetadata),
              "an explicit store cannot label a descendant selected from an arbitrary launcher root");
        root.dir = P(rig.base, L"missing-product");
        check(!describeSelectedDir(root, &selected, &noWindowsMetadata), "explicit store context cannot bypass executable confirmation");
        int steamAttempts = 0;
        DirectEnv env = directEnv(&rig.http, rig.keys.keys, nullptr);
        env.makeSteam = [&steamAttempts](const std::wstring&) {
            ++steamAttempts;
            return std::unique_ptr<SteamSession>();
        };
        std::vector<std::string> out;
        check(directDryRunLines(args, env, &out, &noWindowsMetadata) == 0 && out.size() == 1 &&
                  contains(out[0], "starts the game directly in VR") && contains(out[0], "does not open Frontier's launcher"),
              "the host's explicit Epic identity starts the game itself and does not open Frontier's launcher");
        check(steamAttempts == 0 && rig.http.requests.empty() && rig.started.empty() && rig.rec.uris.empty() &&
                  rig.rec.spawns.empty() && eventTags().empty(),
              "an explicit Epic dry run never uses Steam or Frontier authentication and starts nothing");
    }
    {
        DirectRig rig("epic-headless", "direct_launch=on\n", true);
        GameInstall discovered;
        discovered.dir = rig.game.product;
        discovered.source = L"Epic";
        const std::vector<GameInstall> installs = {discovered};
        GameInstall selected;
        check(describeDirWithInstalls(rig.game.product, L"Folder you chose", installs, &selected),
              "the selected Epic product is described from the supplied store inventory");
        WatchNames names;
        names.game = kFakeGame;
        names.edlaunch = kFakeEd;
        WatchTiming timing;
        timing.pollMs = 40;
        timing.startupWaitMs = 200;
        timing.closeWaitMs = 100;
        beginHeadlessPlay(*rig.session, selected, true, rig.rec.ops(), names, timing);
        rig.session->shutdown();
        check(rig.rec.uris == std::vector<std::wstring>{L"com.epicgames.launcher://apps/3db17abfd650423f993291624b1b2ac1%3A9b8ee44da2e84b139c7444ab002cbc35%3A9c203b6ed35846e8a4a9ff1e314f6593?action=launch&silent=true"} && rig.rec.spawns.empty(),
              "headless Play with the checkbox asks Epic to start the stand-in and does not start EDLaunch itself");
        check(rig.http.requests.empty() && rig.started.empty() && eventTags().empty() && rig.loginNotes.empty() && rig.codeNotes.empty(),
              "headless Epic Play never signs in directly, asks for credentials, or starts the game itself");

        DirectRig host("epic-host-headless", "direct_launch=on\n", true);
        const AppArgs explicitArgs = parseStore({L"--headless", L"--store", L"epic", L"--dir", host.game.product, L"--vr"});
        const std::vector<GameInstall> noWindowsMetadata;
        GameInstall hostSelected;
        check(describeSelectedDir(explicitArgs, &hostSelected, &noWindowsMetadata) && hostSelected.source == L"Epic",
              "headless Play resolves the host-selected Epic product without Windows Epic metadata");
        beginHeadlessPlay(*host.session, hostSelected, true, host.rec.ops(), names, timing);
        host.session->shutdown();
        check(host.rec.uris == std::vector<std::wstring>{L"com.epicgames.launcher://apps/3db17abfd650423f993291624b1b2ac1%3A9b8ee44da2e84b139c7444ab002cbc35%3A9c203b6ed35846e8a4a9ff1e314f6593?action=launch&silent=true"} && host.rec.spawns.empty() &&
                  host.http.requests.empty() && host.started.empty() && eventTags().empty() && host.loginNotes.empty() && host.codeNotes.empty(),
              "host-selected Epic headless Play asks Epic to start the stand-in and does not authenticate");
    }
    {
        DirectRig rig("epic-dry-run", "direct_launch=on\n", true);
        GameInstall discovered;
        discovered.dir = rig.game.product;
        discovered.source = L"Epic";
        const std::vector<GameInstall> installs = {discovered};
        AppArgs args;
        args.directDryRun = true;
        args.dir = rig.game.product;
        args.vr = true;
        writeAll(P(rig.game.root, L"steam_api64.dll"), "boundary fixture");
        int steamAttempts = 0;
        DirectEnv env = directEnv(&rig.http, rig.keys.keys, nullptr);
        env.makeSteam = [&steamAttempts](const std::wstring&) {
            ++steamAttempts;
            return std::unique_ptr<SteamSession>();
        };
        std::vector<std::string> out;
        const int code = directDryRunLines(args, env, &out, &installs);
        check(code == 0 && out.size() == 1 && contains(out[0], "starts the game directly in VR") &&
                  contains(out[0], "does not open Frontier's launcher"),
              "an Epic direct dry run starts the game itself and does not open Frontier's launcher");
        check(steamAttempts == 0 && rig.http.requests.empty() && rig.started.empty() && rig.rec.uris.empty() && rig.rec.spawns.empty() && eventTags().empty(),
              "an Epic direct dry run makes no authentication request, loads no Steam ticket, and starts nothing");
    }
}

// --direct-dry-run: the sign-in as far as the command line, masked, with nothing started.
void testDryRun() {
    section("direct: --direct-dry-run");
    const std::vector<GameInstall> installs;
    const std::wstring base = fresh("direct-dry");
    const GameTree game = makeGame(base);
    RigKeys keys = rigKeys(L"dry", true);
    AppArgs a;
    a.directDryRun = true;
    a.dir = game.product;
    a.vr = true;

    {
        FrontierHttp http;
        scriptHappy(&http);
        // The machine ID turns up in the game's own arguments here, so the mask has something of each kind to take out.
        http.script[kPurchasesPath] = {jsonReply(purchasesJson(std::string("--id ") + kExpectedMachineId, "/Zz"))};
        std::vector<std::string> out;
        resetEvents();
        const int code = directDryRunLines(a, directEnv(&http, keys.keys, nullptr), &out, &installs);
        const std::string all = joined(out);
        check(code == 0 && !out.empty(), "a good sign-in gives a plan and exit code 0: " + std::to_string(code));
        check(!leaks(all), "no token, ticket or machine ID is anywhere in what is printed");
        check(!out.empty() && out.back() == "    " + narrowUtf8(P(game.product, L"EliteDangerous64.exe")) + " \"ServerToken <masked> <masked> /Zz\" /steam /vr --id <masked>",
              "the last line is the program and its arguments, every token and the machine ID as <masked>: " + (out.empty() ? std::string() : out.back()));
        check(contains(all, "Purchases: 2, fields: product_sku, product_name, directory") && contains(all, "Version on disk: 4.2.1.0, Frontier's: 4.2.1.0"), "it says what it found, as a person comparing it with min-ed-launcher needs");
        const std::vector<std::string> tags = eventTags();
        check(eventIndex(tags, "ticket") >= 0 && eventIndex(tags, "unload") >= 0 && eventIndex(tags, "START") < 0 && http.requests.size() == 4, "the whole sign-in ran, Steam was closed down, and nothing was started: " + joined(tags));
        a.vr = false;
        a.novr = true;
        out.clear();
        FrontierHttp again;
        scriptHappy(&again);
        check(directDryRunLines(a, directEnv(&again, keys.keys, nullptr), &out, &installs) == 0 && !out.empty() && contains(out.back(), "/steam /novr /edo --foo") && !contains(out.back(), "/steam /vr"), "--novr prints /novr");
        a.vr = true;
        a.novr = false;
    }
    {
        FrontierHttp http;
        scriptHappy(&http);
        http.script[kAuthPath] = {statusReply(403)};
        std::vector<std::string> out;
        const int code = directDryRunLines(a, directEnv(&http, keys.keys, nullptr), &out, &installs);
        check(code == 3 && !out.empty() && contains(out.back(), "Direct launch did not work: Frontier refused the request (HTTP 403)") && !leaks(joined(out)), "a fallback prints its reason and exits 3: " + (out.empty() ? std::string() : out.back()));
    }
    {
        int refused = 0;
        for (int which = 0; which < 3; ++which) {
            AppArgs bad = a;
            if (which == 0) bad.dir.clear();
            if (which == 1) bad.vr = bad.novr = false;
            if (which == 2) bad.vr = bad.novr = true;
            FrontierHttp http;
            scriptHappy(&http);
            std::vector<std::string> out;
            if (directDryRunLines(bad, directEnv(&http, keys.keys, nullptr), &out, &installs) == 2 && http.requests.empty() && out.size() == 1 && contains(out[0], "--direct-dry-run needs --dir")) ++refused;
        }
        check(refused == 3, "no folder, neither of --vr and --novr, or both: exit 2, with one line, and nothing contacted (" + std::to_string(refused) + " of 3)");
    }
    dropKeys(keys);
}

// ---- Frontier's own store: the stored login, the sign-in, the dialogs, the dry run --------------------------

std::string pathsOf(FrontierHttp& http) {
    std::string out;
    for (const HttpRequest& r : http.requests) out += (out.empty() ? "" : " ") + pathOf(r.url);
    return out;
}

// The sign-in's pieces, from the production code's own hex so a flight's URL and the rig agree.
std::string hexed(const char* text) { return hexOfBytes(text); }

void testLoginFile() {
    section("frontier login file");
    const std::wstring dir = fresh("login-file");
    const std::wstring path = P(dir, L"launcher\\frontier-login.dat");

    check(saveLogin(path, kPassword, kMachineToken), "a login is written, creating the folder");
    StoredLogin got;
    check(loadFrontierLogin(path, &got) && got.email == kEmail && got.password == kPassword && got.machineToken == kMachineToken, "and reads back whole: DPAPI round trip for the password and the machine token");
    const std::string bytes = readAll(path);
    check(bytes.find("EDUP-FRONTIER-LOGIN 1\n") == 0 && contains(bytes, std::string("email=") + kEmail), "the file says what it is and holds the email in the clear");
    check(!contains(bytes, kPassword) && !contains(bytes, kMachineToken) && !contains(bytes, hexed(kPassword)) && !contains(bytes, hexed(kMachineToken)), "and neither the password nor the machine token, in the clear or as hex, is anywhere in its bytes");
    check(bytes.size() > 200, "the blobs are there: the file is not just a header and an email (" + std::to_string(bytes.size()) + " bytes)");

    // Not remembering the password leaves it out altogether.
    check(saveLogin(path, nullptr, kMachineToken) && !contains(readAll(path), "password=") && contains(readAll(path), "machine_token="), "no password to remember: no password line is written");
    check(loadFrontierLogin(path, &got) && got.email == kEmail && got.password.empty() && got.machineToken == kMachineToken, "and it reads back as an email and a token");
    check(saveLogin(path, kPassword, nullptr) && loadFrontierLogin(path, &got) && got.password == kPassword && got.machineToken.empty(), "a login with no token yet reads back as one");

    // Damage reads as no login at all, and leaves nothing in the result.
    saveLogin(path, kPassword, kMachineToken);
    const std::string whole = readAll(path);
    {
        // A digit near the end of the blob, where DPAPI keeps its signature.
        std::string tampered = whole;
        const size_t at = tampered.find('\n', tampered.find("password=")) - 4;
        tampered[at] = tampered[at] == 'a' ? 'b' : 'a';
        writeAll(path, tampered);
        StoredLogin dirty;
        dirty.email = "left over";
        check(!loadFrontierLogin(path, &dirty) && dirty.email.empty() && dirty.password.empty() && dirty.machineToken.empty(), "a changed byte inside the encrypted password is no login");
    }
    {
        std::string tampered = whole;
        const size_t at = tampered.find('\n', tampered.find("machine_token=")) - 4;
        tampered[at] = tampered[at] == '0' ? '1' : '0';
        writeAll(path, tampered);
        check(!loadFrontierLogin(path, &got), "nor is one inside the encrypted token");
    }
    writeAll(path, whole.substr(0, whole.size() - 12));
    check(!loadFrontierLogin(path, &got), "a file cut short is no login");
    writeAll(path, "not a login file\nemail=x\n");
    check(!loadFrontierLogin(path, &got), "a file with another header is no login");
    writeAll(path, whole + "extra=1\n");
    check(!loadFrontierLogin(path, &got), "a line this version did not write is no login");
    writeAll(path, std::string("EDUP-FRONTIER-LOGIN 1\n") + "password=00\n");
    check(!loadFrontierLogin(path, &got), "a header and a password that does not decrypt, with no email, is no login");
    writeAll(path, std::string());
    check(!loadFrontierLogin(path, &got), "an empty file is no login");
    check(!loadFrontierLogin(P(dir, L"launcher\\missing.dat"), &got), "a missing file is no login");

    // Encrypted without this program's entropy: the same user, another program's blob.
    {
        const std::string secret = "SENTINEL-NO-ENTROPY";
        DATA_BLOB in;
        in.pbData = reinterpret_cast<BYTE*>(const_cast<char*>(secret.data()));
        in.cbData = static_cast<DWORD>(secret.size());
        DATA_BLOB out{};
        check(CryptProtectData(&in, L"rig", nullptr, nullptr, nullptr, CRYPTPROTECT_UI_FORBIDDEN, &out) != FALSE, "the rig can protect a blob of its own");
        std::string hex;
        static const char digits[] = "0123456789abcdef";
        for (DWORD i = 0; i < out.cbData; ++i) {
            hex.push_back(digits[out.pbData[i] >> 4]);
            hex.push_back(digits[out.pbData[i] & 15]);
        }
        LocalFree(out.pbData);
        writeAll(path, std::string("EDUP-FRONTIER-LOGIN 1\nemail=") + kEmail + "\npassword=" + hex + "\n");
        check(!loadFrontierLogin(path, &got), "a blob protected without the launcher's entropy string does not open");
    }

    // Writing and forgetting.
    check(!saveFrontierLogin(path, StoredLogin(), nullptr), "an empty login is not written");
    StoredLogin breaking;
    breaking.email = "a@b\nc@d";
    check(!saveFrontierLogin(path, breaking, nullptr), "an email with a line break is not written");
    saveLogin(path, kPassword, kMachineToken);
    check(forgetFrontierSecrets(path) && loadFrontierLogin(path, &got) && got.email == kEmail && got.password.empty() && got.machineToken.empty() && !contains(readAll(path), "password=") && !contains(readAll(path), "machine_token="),
          "forgetting keeps the email and drops the password and the token");
    check(deleteFrontierLogin(path) && !exists(path) && deleteFrontierLogin(path), "deleting removes the file, and is fine when it is already gone");
    std::string error;
    check(!saveFrontierLogin(L"", StoredLogin{kEmail, "", ""}, &error) && !contains(error, kEmail), "a login that cannot be written says so without a value: " + error);
    std::string wiped = "secret";
    wipeString(&wiped);
    check(wiped.empty(), "wipeString leaves an empty string");

    check(contains(loginPrivacyLine(false), "stored encrypted for this Windows user") && !contains(loginPrivacyLine(false), "Wine"), "the line under the form says the password is stored encrypted for this Windows user");
    check(contains(loginPrivacyLine(true), "Wine or Proton") && contains(loginPrivacyLine(true), "not strongly protected") && !contains(loginPrivacyLine(true), "encrypted for this Windows user"), "and under Wine or Proton that the saved password is not strongly protected");
    check(contains(loginPrivacyLine(false), "only to Frontier's servers") && contains(loginPrivacyLine(true), "only to Frontier's servers"), "both say the password goes only to Frontier's servers");
    LoginForm form;
    check(!loginFormComplete(form) && !loginFormComplete(LoginForm{"a@b", "", true}) && !loginFormComplete(LoginForm{"", "pw", true}) && loginFormComplete(LoginForm{"a@b", "pw", false}), "a form is complete only with an email and a password");
}

void testStoreSession() {
    section("frontier store: the session");
    endFakes();
    setSteamMode("");
    const std::string flagVr = "/autorun /autoquit /edo /vr", flagFlat = "/autorun /autoquit /edo /novr";

    // The first sign-in on a PC: auth, then a code, then the token, then auth again with it.
    {
        DirectRig rig("store-first", "direct_launch=on\n", true);
        scriptStore(&rig.http, true);
        rig.loginAnswers = {{true, kEmail, kPassword, true}};
        rig.codeAnswers = {{true, kCode}};
        rig.play(L"Frontier launcher", true, false);
        check(rig.session->playing() && contains(rig.session->playLine(), "Signing in"), "Play marks the session busy at once: " + rig.session->playLine());
        check(rig.ui.pump([&]() { return rig.restored == 1; }), "the window comes back when the game exits");
        check(pathsOf(rig.http) == kTimePath + " " + kFAuthPath + " " + kFTokenPath + " " + kFAuthPath + " " + kPurchasesPath + " " + kInstallerPath, "six calls, in order: time, auth, token, auth, purchases, installer: " + pathsOf(rig.http));
        if (rig.http.requests.size() == 6) {
            const HttpRequest& first = rig.http.requests[1];
            const HttpRequest& token = rig.http.requests[2];
            const HttpRequest& second = rig.http.requests[3];
            const HttpRequest& purchases = rig.http.requests[4];
            const HttpRequest& installer = rig.http.requests[5];
            for (int i = 1; i <= 3; ++i) {
                const HttpRequest& r = rig.http.requests[static_cast<size_t>(i)];
                check(r.method == "POST" && r.headers.empty() && headerOf(r, "Authorization") == "<none>" && !r.followRedirects && r.maxBytes == kFrontierMaxBytes && r.url.compare(0, std::strlen(kFrontier), kFrontier) == 0,
                      "call " + std::to_string(i) + " is a POST with no Authorization header, no redirect followed and a 4 MiB cap: " + pathOf(r.url));
            }
            check(queryNames(first.url) == "email,password,machineId,lang,fTime" && queryValue(first.url, "email") == hexed(kEmail) && queryValue(first.url, "password") == hexed(kPassword) && queryValue(first.url, "machineId") == kExpectedMachineId &&
                      queryValue(first.url, "lang") == "en",
                  "first auth: email, password (both as hex of their bytes), machineId, lang, fTime: " + queryNames(first.url));
            check(queryNames(token.url) == "machineId,plainCode,encCode,lang" && queryValue(token.url, "plainCode") == kCode && queryValue(token.url, "encCode") == kEncCode && queryValue(token.url, "machineId") == kExpectedMachineId,
                  "token: machineId, plainCode (as typed), encCode (as Frontier sent it), lang: " + queryNames(token.url));
            check(queryNames(second.url) == "email,password,machineId,machineToken,lang,fTime" && queryValue(second.url, "machineToken") == kMachineToken && queryValue(second.url, "email") == hexed(kEmail) && queryValue(second.url, "password") == hexed(kPassword),
                  "second auth: email, password, machineId, machineToken, lang, fTime, with the token the code earned: " + queryNames(second.url));
            check(purchases.method == "GET" && queryNames(purchases.url) == "fTime,authToken,machineToken" && queryValue(purchases.url, "authToken") == kAuthToken && queryValue(purchases.url, "machineToken") == kMachineToken && headerOf(purchases, "Authorization") == "<none>",
                  "purchases: fTime, authToken, machineToken in the query and no Authorization header: " + queryNames(purchases.url));
            check(installer.method == "GET" && queryNames(installer.url) == "machineToken,authToken,machineId,sku,os,fTime" && queryValue(installer.url, "sku") == "FORC-FDEV-DO-38-IBE" && headerOf(installer, "Authorization") == "<none>",
                  "installer: the same query as on Steam, and no header: " + queryNames(installer.url));
        }
        check(rig.started.size() == 1 && rig.started[0].exe == P(rig.game.product, L"EliteDangerous64.exe") && rig.started[0].dir == rig.game.product, "the game is started once, from its own folder");
        const std::string args = rig.started.empty() ? std::string() : narrowUtf8(rig.started[0].args);
        check(args == std::string("\"ServerToken ") + kMachineToken + " " + kAuthToken + " /Zz\" /language " + gameLanguageArgument(L"", systemGameLanguageCode()) + " /vr /edo --foo", "the command line has no /steam, the token the code earned (not the one the server's reply names) and the auth token: " + args);
        check(!contains(args, "/steam") && !contains(args, kServerMachineToken), "no /steam, and the server's own machine token is not used");
        check(eventIndex(eventTags(), "load") < 0 && eventIndex(eventTags(), "init") < 0 && eventIndex(eventTags(), "START") >= 0, "Steam's library was never loaded, and the game was started: " + joined(eventTags()));
        check(rig.rec.uris.empty() && rig.rec.spawns.empty() && rig.minimised == 1 && rig.ui.closed == 0, "no store address and no EDLaunch, and the window stepped aside once and was not closed");
        check(rig.loginNotes.size() == 1 && rig.codeNotes.size() == 1 && rig.loginNotes[0].empty() && rig.codeNotes[0].empty() && rig.loginEmails[0].empty() && rig.codeEmails[0] == kEmail,
              "the login was asked for once, with nothing known, and the code once, naming the email it went to");
        check(rig.askedOnWindowThread.size() == 2 && rig.askedOnWindowThread[0] && rig.askedOnWindowThread[1], "both questions were asked on the window's thread, not the worker's");
        StoredLogin saved;
        check(loadFrontierLogin(rig.loginPath, &saved) && saved.email == kEmail && saved.password == kPassword && saved.machineToken == kMachineToken, "frontier-login.dat holds the email, the password and the token");
        const std::string bytes = readAll(rig.loginPath);
        check(!contains(bytes, kPassword) && !contains(bytes, kMachineToken) && !contains(bytes, kAuthToken) && !contains(bytes, kCode) && !contains(bytes, kEncCode), "and none of them, nor the code, is readable in its bytes");
        check(!rig.anyLineLeaks() && !treeHas(rig.base, frontierNeedles(false)) && !treeHasSkipping(rig.base, frontierNeedles(true), L"frontier-login.dat"),
              "no line the band showed (" + std::to_string(rig.seen.size()) + ") and no file under the data root holds a sentinel, the login file holding only the email");
        check(treeHas(rig.base, {kEmail}), "the control: the scan does see the email where it is meant to be, in the login file");
        LauncherState state;
        state.load(P(P(rig.base, L"launcher"), L"launcher.ini"), nullptr);
        check(state.mode(rig.game.product) == "vr" && state.directLaunch(), "VR is remembered for the install, and the setting is still on");
    }

    // A later launch: the stored login, one call, and nothing asked.
    {
        DirectRig rig("store-later", "direct_launch=on\n", true);
        scriptStore(&rig.http, false);
        saveLogin(rig.loginPath, kPassword, kMachineToken);
        rig.play(L"Frontier launcher", false, false);
        check(rig.ui.pump([&]() { return rig.restored == 1; }), "a later launch starts the game");
        check(pathsOf(rig.http) == kTimePath + " " + kFAuthPath + " " + kPurchasesPath + " " + kInstallerPath, "four calls: one sign-in, as the password is sent every time: " + pathsOf(rig.http));
        const HttpRequest* auth = rig.http.nth(kFAuthPath);
        check(auth && auth->method == "POST" && queryNames(auth->url) == "email,password,machineId,machineToken,lang,fTime" && queryValue(auth->url, "password") == hexed(kPassword) && queryValue(auth->url, "machineToken") == kMachineToken,
              "it is the call with the machine token, and the password goes with it");
        check(rig.loginNotes.empty() && rig.codeNotes.empty(), "nothing was asked");
        check(!rig.started.empty() && narrowUtf8(rig.started[0].args) == std::string("\"ServerToken ") + kMachineToken + " " + kAuthToken + " /Zz\" /language " + gameLanguageArgument(L"", systemGameLanguageCode()) + " /novr /edo --foo", "flat is /novr, and still no /steam");
        StoredLogin saved;
        check(loadFrontierLogin(rig.loginPath, &saved) && saved.password == kPassword && saved.machineToken == kMachineToken, "the stored login is kept");
        check(!rig.anyLineLeaks() && !treeHasSkipping(rig.base, frontierNeedles(true), L"frontier-login.dat"), "no sentinel in a line or another file");
    }

    // A launcher-only UI language (outside Elite's six) must NEVER reach Frontier's API or /language:
    // both fall back to the system game language (always one of Elite's six).
    {
        const auto isEliteLang = [](const std::string& code) {
            return code == "en" || code == "de" || code == "es" || code == "fr" || code == "pt-BR" || code == "ru";
        };
        const std::string expectedSys = systemGameLanguageCode();
        check(isEliteLang(expectedSys), "systemGameLanguageCode is always one of Elite's six: " + expectedSys);
        for (const char* uiOnly : {"ja", "zh-CN", "cs", "it", "uk"}) {
            DirectRig rig(std::string("store-ui-only-") + uiOnly, "direct_launch=on\n", true);
            scriptStore(&rig.http, false);
            saveLogin(rig.loginPath, kPassword, kMachineToken);
            rig.session->setLanguage(uiOnly);
            check(rig.session->language() == uiOnly, std::string("launcher session retains UI language ") + uiOnly);
            rig.play(L"Frontier launcher", false, false);
            check(rig.ui.pump([&]() { return rig.restored == 1; }), std::string("ui-only language ") + uiOnly + " still starts the game");
            const HttpRequest* auth = rig.http.nth(kFAuthPath);
            const std::string sentLang = auth ? queryValue(auth->url, "lang") : std::string();
            check(auth && isEliteLang(sentLang) && sentLang == expectedSys,
                  std::string("Frontier auth lang for ui-only ") + uiOnly + " stays one of Elite's six (got " + sentLang + ", expected " + expectedSys + ")");
            check(!rig.started.empty() && contains(narrowUtf8(rig.started[0].args), "/language " + gameLanguageArgument(L"", expectedSys)),
                  std::string("game /language arg for ui-only ") + uiOnly + " falls back to system game language");
        }
        {
            DirectRig rig("store-elite-lang-de", "direct_launch=on\n", true);
            scriptStore(&rig.http, false);
            saveLogin(rig.loginPath, kPassword, kMachineToken);
            rig.session->setLanguage("de");
            rig.play(L"Frontier launcher", false, false);
            check(rig.ui.pump([&]() { return rig.restored == 1; }), "Elite language de still starts the game");
            const HttpRequest* auth = rig.http.nth(kFAuthPath);
            const std::string sentLang = auth ? queryValue(auth->url, "lang") : std::string();
            check(auth && sentLang == "de", "Frontier auth lang for de stays de (got " + sentLang + ")");
        }
    }

    // The password was not remembered: the token is, so the window asks for the password only, and no code is needed.
    {
        DirectRig rig("store-forget-password", "direct_launch=on\n", true);
        scriptStore(&rig.http, true);
        rig.loginAnswers = {{true, kEmail, kPassword, false}};
        rig.codeAnswers = {{true, kCode}};
        rig.play(L"Frontier launcher", true, false);
        check(rig.ui.pump([&]() { return rig.restored == 1; }), "a first run that does not remember the password still starts the game");
        check(rig.http.count(kFAuthPath) == 2 && rig.http.count(kFTokenPath) == 1 && rig.started.size() == 1, "after the whole first-time sequence: " + pathsOf(rig.http));
        StoredLogin saved;
        check(loadFrontierLogin(rig.loginPath, &saved) && saved.email == kEmail && saved.password.empty() && saved.machineToken == kMachineToken && !contains(readAll(rig.loginPath), "password="), "only the email and the token are stored");
    }
    {
        DirectRig rig("store-token-only", "direct_launch=on\n", true);
        scriptStore(&rig.http, false);
        saveLogin(rig.loginPath, nullptr, kMachineToken);
        rig.loginAnswers = {{true, kEmail, kPassword, true}};
        rig.play(L"Frontier launcher", true, false);
        check(rig.ui.pump([&]() { return rig.restored == 1; }), "a stored token with no password asks for the password and starts the game");
        check(rig.loginNotes.size() == 1 && rig.loginEmails[0] == kEmail && rig.loginRemembers[0] == false && rig.codeNotes.empty(), "the form came up with the email filled in, the box as the user left it, and no code asked");
        check(pathsOf(rig.http) == kTimePath + " " + kFAuthPath + " " + kPurchasesPath + " " + kInstallerPath, "the token was used with the typed password: one sign-in call: " + pathsOf(rig.http));
        StoredLogin saved;
        check(loadFrontierLogin(rig.loginPath, &saved) && saved.password == kPassword && saved.machineToken == kMachineToken, "and ticking the box this time stored the password");
    }

    // A saved login Frontier denies: the password and token are forgotten first, then the window asks again.
    {
        DirectRig rig("store-denied", "direct_launch=on\n", true);
        scriptStore(&rig.http, false);
        rig.http.script[kFAuthPath] = {statusReply(403), encReply(), frontierAuthReply()};
        saveLogin(rig.loginPath, "SENTINEL-OLD-PASSWORD-0001", "SENTINEL-OLD-TOKEN-0002");
        rig.loginAnswers = {{true, kEmail, kPassword, true}};
        rig.codeAnswers = {{true, kCode}};
        rig.play(L"Frontier launcher", true, false);
        check(rig.ui.pump([&]() { return rig.restored == 1; }), "after a denied saved login, a new sign-in starts the game");
        check(pathsOf(rig.http) == kTimePath + " " + kFAuthPath + " " + kFAuthPath + " " + kFTokenPath + " " + kFAuthPath + " " + kPurchasesPath + " " + kInstallerPath, "the denied call, then the whole first-time sequence: " + pathsOf(rig.http));
        check(rig.loginNotes.size() == 1 && contains(rig.loginNotes[0], "did not accept the saved sign-in") && rig.loginEmails[0] == kEmail, "the window said the saved sign-in was refused, with the email it had");
        check(rig.fileWhenAsked.size() == 1 && rig.fileWhenAsked[0].email == kEmail && rig.fileWhenAsked[0].password.empty() && rig.fileWhenAsked[0].machineToken.empty(), "and by then the stored password and token were gone and the email was kept");
        const HttpRequest* denied = rig.http.nth(kFAuthPath, 0);
        check(denied && queryValue(denied->url, "machineToken") == "SENTINEL-OLD-TOKEN-0002" && queryValue(denied->url, "password") == hexed("SENTINEL-OLD-PASSWORD-0001"), "the denied call carried the saved password and token");
        const HttpRequest* again = rig.http.nth(kFAuthPath, 1);
        check(again && queryNames(again->url) == "email,password,machineId,lang,fTime" && queryValue(again->url, "password") == hexed(kPassword), "the next call is a first sign-in with the new password");
        StoredLogin saved;
        check(loadFrontierLogin(rig.loginPath, &saved) && saved.password == kPassword && saved.machineToken == kMachineToken, "and the new login is what is stored");
    }

    // A password Frontier refuses on a first sign-in: asked again, with a note.
    {
        DirectRig rig("store-bad-password", "direct_launch=on\n", true);
        scriptStore(&rig.http, true);
        rig.http.script[kFAuthPath] = {statusReply(400), encReply(), frontierAuthReply()};
        rig.loginAnswers = {{true, kEmail, "SENTINEL-WRONG-PASSWORD", true}, {true, kEmail, kPassword, true}};
        rig.codeAnswers = {{true, kCode}};
        rig.play(L"Frontier launcher", true, false);
        check(rig.ui.pump([&]() { return rig.restored == 1; }), "a second try after a refused password starts the game");
        check(rig.loginNotes.size() == 2 && rig.loginNotes[0].empty() && contains(rig.loginNotes[1], "did not accept that email and password") && rig.loginEmails[1] == kEmail, "the second form carried a note and the email: " + (rig.loginNotes.size() > 1 ? rig.loginNotes[1] : std::string()));
        check(rig.codeNotes.size() == 1, "only the good password led to a code");
    }

    // A refused code, then a good one: the same encCode is used for both.
    {
        DirectRig rig("store-bad-code", "direct_launch=on\n", true);
        scriptStore(&rig.http, true);
        rig.http.script[kFTokenPath] = {statusReply(403), tokenReply()};
        rig.loginAnswers = {{true, kEmail, kPassword, true}};
        rig.codeAnswers = {{true, kBadCode}, {true, kCode}};
        rig.play(L"Frontier launcher", true, false);
        check(rig.ui.pump([&]() { return rig.restored == 1; }), "a refused code and then a good one start the game");
        check(rig.codeNotes.size() == 2 && rig.codeNotes[0].empty() && contains(rig.codeNotes[1], "did not accept that code"), "the second code window said the first was refused: " + (rig.codeNotes.size() > 1 ? rig.codeNotes[1] : std::string()));
        check(rig.http.count(kFTokenPath) == 2 && queryValue(rig.http.nth(kFTokenPath, 0)->url, "plainCode") == kBadCode && queryValue(rig.http.nth(kFTokenPath, 1)->url, "plainCode") == kCode &&
                  queryValue(rig.http.nth(kFTokenPath, 1)->url, "encCode") == kEncCode && rig.http.count(kFAuthPath) == 2,
              "the token call was made twice with the two codes and one encCode, and the first auth call was not repeated");
        check(rig.started.size() == 1 && !rig.anyLineLeaks(), "the game started once and no line leaks");
    }

    // Cancel at each prompt: nothing is started, and nothing else is tried.
    {
        DirectRig rig("store-cancel-login", "direct_launch=on\n", true);
        scriptStore(&rig.http, true);
        const std::wstring live = settingsPathFor(rig.game.product, "vr");
        const char* original = "[fix]\nsun_glare = stock\n";
        const char* preset = "[fix]\nsun_glare = vivid\n";
        check(writeAll(live, original), "write live settings before attempting sign-in");
        const auto prepare = [&](std::string*, std::function<void(bool)>*) { return writeAll(live, preset); };
        rig.play(L"Frontier launcher", true, false, prepare);
        check(rig.ui.pump([&]() { return !rig.session->playing(); }), "cancelling the login ends the launch");
        check(rig.session->playLine() == "Sign-in cancelled." && rig.started.empty() && rig.rec.uris.empty() && rig.rec.spawns.empty() && rig.minimised == 0 && rig.ui.closed == 0, "the line says so, and nothing is started or opened: " + rig.session->playLine());
        check(rig.http.count(kFAuthPath) == 0 && rig.http.count(kFTokenPath) == 0 && rig.http.count(kPurchasesPath) == 0 && !exists(rig.loginPath), "no sign-in call was made and nothing was stored");
        check(readAll(live) == original, "cancelling sign-in keeps the live settings intact");
    }
    {
        DirectRig rig("store-cancel-code", "direct_launch=on\n", true);
        scriptStore(&rig.http, true);
        rig.loginAnswers = {{true, kEmail, kPassword, true}};
        rig.play(L"Frontier launcher", true, false);
        check(rig.ui.pump([&]() { return !rig.session->playing(); }), "cancelling the code ends the launch");
        check(rig.session->playLine() == "Sign-in cancelled." && rig.started.empty() && rig.rec.uris.empty() && rig.rec.spawns.empty(), "the line says so, and nothing is started or opened");
        check(rig.http.count(kFAuthPath) == 1 && rig.http.count(kFTokenPath) == 0 && rig.http.count(kPurchasesPath) == 0 && !exists(rig.loginPath), "only the first sign-in call was made, no token was asked for, and nothing was stored");
    }
    {
        DirectRig rig("store-cancel-reask", "direct_launch=on\n", true);
        scriptStore(&rig.http, false);
        rig.http.script[kFAuthPath] = {statusReply(401)};
        saveLogin(rig.loginPath, kPassword, kMachineToken);
        rig.play(L"Frontier launcher", true, false);
        check(rig.ui.pump([&]() { return !rig.session->playing(); }), "cancelling the window that follows a denied saved login ends the launch");
        StoredLogin saved;
        check(rig.session->playLine() == "Sign-in cancelled." && rig.started.empty() && rig.rec.spawns.empty() && loadFrontierLogin(rig.loginPath, &saved) && saved.email == kEmail && saved.password.empty() && saved.machineToken.empty(),
              "the line says so, nothing is started, and the stored password and token stay forgotten");
    }

    // On the code step only a refusal asks for the code again. Anything else ends the sign-in once, with
    // its own reason, and Frontier's route follows: no user is told a good code was wrong.
    {
        struct CodeCase {
            const char* name;
            Reply reply;
            const char* reason;
        };
        const std::vector<CodeCase> cases = {
            {"a 404", statusReply(404), "does not know"},
            {"a redirect", statusReply(302), "redirect"},
            {"an unavailable server", statusReply(503), "unavailable"},
            {"a reply with no token", jsonReply("{\"nothing\":1}"), "carried no machine token"},
            {"a web page", htmlReply(), "web page"},
        };
        int ran = 0;
        for (const CodeCase& c : cases) {
            DirectRig rig(std::string("store-code-fails-") + std::to_string(++ran), "direct_launch=on\n", true);
            scriptStore(&rig.http, true);
            rig.http.script[kFTokenPath] = {c.reply, tokenReply()};
            rig.loginAnswers = {{true, kEmail, kPassword, true}};
            rig.codeAnswers = {{true, kCode}, {true, kCode}};
            rig.play(L"Frontier launcher", true, false);
            check(rig.ui.pump([&]() { return rig.rec.spawns.size() == 1 && !rig.session->playing(); }), std::string(c.name) + " on the code: Frontier's route is taken");
            check(rig.codeNotes.size() == 1 && rig.http.count(kFTokenPath) == 1 && rig.started.empty(),
                  std::string(c.name) + " on the code: the code was asked for once and sent once, and no game was started directly (asked " +
                      std::to_string(rig.codeNotes.size()) + ")");
            bool said = false;
            for (const std::string& line : rig.seen) said = said || (contains(line, "Direct launch did not work") && contains(line, c.reason));
            check(said, std::string(c.name) + " on the code: the band's line gives that reason, not a wrong code");
        }
    }

    // Every fallback lands on Frontier's own route, which carries the VR or flat flag.
    {
        struct Case {
            const char* name;
            std::function<void(DirectRig&)> arrange;
            const char* reason;
        };
        const std::vector<Case> cases = {
            {"no answer", [](DirectRig& r) { r.http.script[kFAuthPath] = {noAnswer("no route")}; }, "could not be reached"},
            {"an unavailable server", [](DirectRig& r) { r.http.script[kPurchasesPath] = {statusReply(503)}; }, "unavailable"},
            {"a refused purchases call", [](DirectRig& r) { r.http.script[kPurchasesPath] = {statusReply(403)}; }, "refused the request (HTTP 403)"},
            {"the web page twice", [](DirectRig& r) { r.http.script[kFAuthPath] = {htmlReply(), htmlReply()}; }, "web page instead of a sign-in reply"},
            {"a redirect on sign-in", [](DirectRig& r) { r.http.script[kFAuthPath] = {statusReply(302)}; }, "redirect"},
            {"a redirect on the version", [](DirectRig& r) { r.http.script[kInstallerPath] = {statusReply(307)}; }, "redirect"},
            {"a game that needs patching", [](DirectRig& r) { r.http.script[kInstallerPath] = {jsonReply("{\"version\":\"9.9.9.9\"}")}; }, "game needs patching"},
            {"a reply with no token", [](DirectRig& r) { r.http.script[kFAuthPath] = {jsonReply("{\"nothing\":1}")}; }, "carried no token"},
            {"a product that is not listed", [](DirectRig& r) { r.http.script[kPurchasesPath] = {jsonReply("{\"purchases\":[]}")}; }, "not among the products"},
        };
        int ran = 0;
        for (const Case& c : cases) {
            const bool vr = ran++ % 2 == 0;
            DirectRig rig(std::string("store-fallback-") + std::to_string(ran), "direct_launch=on\n", true);
            scriptStore(&rig.http, false);
            saveLogin(rig.loginPath, kPassword, kMachineToken);
            c.arrange(rig);
            rig.play(L"Frontier launcher", vr, false);
            check(rig.ui.pump([&]() { return rig.rec.spawns.size() == 1 && !rig.session->playing(); }), std::string(c.name) + ": Frontier's route is taken and its watcher ends");
            check(rig.rec.spawns.size() == 1 && rig.rec.spawns[0].exe == rig.game.edlaunch && narrowUtf8(rig.rec.spawns[0].args) == (vr ? flagVr : flagFlat) && rig.rec.uris.empty(),
                  std::string(c.name) + ": EDLaunch is started with the " + (vr ? "VR" : "flat") + " flag: " + (rig.rec.spawns.empty() ? std::string() : narrowUtf8(rig.rec.spawns[0].args)));
            check(rig.started.empty() && rig.ui.closed == 0 && eventIndex(eventTags(), "START") < 0, std::string(c.name) + ": no game is started directly");
            bool said = false, steamNamed = false;
            for (const std::string& line : rig.seen) {
                if (!contains(line, "Direct launch did not work")) continue;  // the watcher's later lines name Steam among the stores
                said = said || (contains(line, c.reason) && contains(line, "Frontier's launcher") && contains(line, "VR or flat choice"));
                steamNamed = steamNamed || contains(line, "Steam");
            }
            check(said && !steamNamed, std::string(c.name) + ": the band's line said why, and that Frontier's launcher follows with the choice, without a word about Steam");
            // A sign-in that worked is written again (the encryption differs each time); what it holds must not change.
            StoredLogin kept;
            check(rig.loginNotes.empty() && rig.codeNotes.empty() && loadFrontierLogin(rig.loginPath, &kept) && kept.email == kEmail && kept.password == kPassword && kept.machineToken == kMachineToken,
                  std::string(c.name) + ": nothing was asked and the stored login still holds what it did");
            LauncherState state;
            state.load(P(P(rig.base, L"launcher"), L"launcher.ini"), nullptr);
            check(state.mode(rig.game.product) == (vr ? "vr" : "flat"), std::string(c.name) + ": the choice is remembered for the install");
            check(!rig.anyLineLeaks() && !treeHasSkipping(rig.base, frontierNeedles(true), L"frontier-login.dat"), std::string(c.name) + ": no sentinel in a line or a file");
        }
        check(ran == 9, "every fallback case was run through the session (" + std::to_string(ran) + ")");
    }

    // A session that cannot ask: a Frontier-store install with no window stops where it would have asked.
    {
        DirectRig rig("store-no-window", "direct_launch=on\n", true);
        scriptStore(&rig.http, true);
        // The rig's session was built with questions; one built without them cannot ask.
        SessionEnv e;
        e.roots.dataRoot = rig.base;
        e.roots.canonical = false;
        e.selfExe = P(rig.base, L"self.exe");
        e.keys = g_testKeys;
        e.makeHttp = [&rig]() { return std::unique_ptr<HttpClient>(new Share(&rig.http)); };
        std::mutex m;
        std::vector<std::function<void()>> queue;
        e.post = [&](std::function<void()> f) {
            std::lock_guard<std::mutex> l(m);
            queue.push_back(std::move(f));
        };
        e.frontierBase = kFrontier;
        e.machineKeys = rig.keys.keys;
        e.clock.unixNow = []() { return 1700000000ll; };
        LauncherSession quiet(e);
        quiet.beginPlay(L"Frontier launcher", rig.game.product, true, false, rig.rec.ops(), WatchNames(), WatchTiming());
        const DWORD end = GetTickCount() + 10000;
        while (quiet.playing() && static_cast<int>(GetTickCount() - end) < 0) {
            std::vector<std::function<void()>> jobs;
            {
                std::lock_guard<std::mutex> l(m);
                jobs.swap(queue);
            }
            for (auto& j : jobs) j();
            Sleep(5);
        }
        check(!quiet.playing() && contains(quiet.playLine(), "Sign in once from the launcher's window"), "with no window to ask in, the launch stops and says to sign in from the window: " + quiet.playLine());
        check(rig.http.count(kFAuthPath) == 0 && rig.rec.spawns.empty() && rig.rec.uris.empty() && rig.started.empty(), "and no sign-in call is made and nothing is started");
        quiet.shutdown();
    }

    // Only the Steam and Frontier-store sources go direct; Epic and a picked folder do not, even with the key on.
    {
        DirectRig rig("store-other-sources", "direct_launch=on\n", true);
        scriptStore(&rig.http, false);
        WatchNames names;
        names.game = kFakeGame;
        names.edlaunch = kFakeEd;
        WatchTiming timing;
        timing.pollMs = 40;
        timing.startupWaitMs = 200;
        timing.closeWaitMs = 100;
        rig.session->beginPlay(L"Folder you chose", rig.game.product, true, false, rig.rec.ops(), names, timing);
        rig.session->shutdown();
        check(rig.rec.spawns.size() == 1 && rig.http.requests.empty() && rig.started.empty(), "a folder the user picked takes EDLaunch's route and contacts nothing");
    }

    // Elevated: refused before anything is contacted.
    {
        DirectRig rig("store-elevated", "direct_launch=on\n", true);
        scriptStore(&rig.http, true);
        rig.loginAnswers = {{true, kEmail, kPassword, true}};
        rig.play(L"Frontier launcher", true, true);
        check(!rig.session->playing() && rig.session->playLine() == elevatedRefusal() && rig.http.requests.empty() && rig.loginNotes.empty() && rig.started.empty() && rig.rec.spawns.empty(), "an elevated launcher refuses before it contacts or asks anything");
    }

    // Unticking deletes the login; the question for a Frontier install says so and what it stores.
    {
        DirectRig rig("store-untick", "direct_launch=on\n", true);
        saveLogin(rig.loginPath, kPassword, kMachineToken);
        check(exists(rig.loginPath) && rig.session->directLaunch(), "the login is stored and the setting is on");
        check(!rig.session->setDirectLaunch(false, nullptr) && !exists(rig.loginPath), "unticking turns it off and deletes frontier-login.dat");
        LauncherState state;
        state.load(P(P(rig.base, L"launcher"), L"launcher.ini"), nullptr);
        check(state.get("direct_launch") == "off", "and launcher.ini says off");
        int asked = 0;
        check(rig.session->setDirectLaunch(true, [&]() { ++asked; return true; }) && asked == 1 && !exists(rig.loginPath), "turning it on again asks and stores nothing");
        saveLogin(rig.loginPath, kPassword, nullptr);
        check(!rig.session->setDirectLaunch(false, nullptr) && !exists(rig.loginPath), "and unticking deletes the file again");
        const std::string q = kDirectLaunchQuestionFrontier;
        check(q.find("Start Elite directly instead of through Frontier's launcher?") == 0 && contains(q, "ask for your Frontier email and password") && contains(q, "code Frontier emails you, once on this PC") &&
                  contains(q, "encrypted for this Windows user") && contains(q, "Frontier has not approved this.") && contains(q, "unticking also deletes the stored login") && q.substr(q.size() - 11) == "Turn it on?",
              "the Frontier question says it will ask for the login, may need an emailed code once, stores it encrypted, that Frontier has not approved this, and that unticking deletes it");
        check(!contains(std::string(kDirectLaunchQuestion), "email and password") && contains(std::string(kDirectLaunchQuestion), "No password or token is stored."), "the Steam question is unchanged");
    }
}

// The two real windows, hidden, driven from a helper thread by posted keys and messages.
struct DialogDrive {
    std::atomic<bool> returned{false};
};

// FindWindowW sees the dialog from inside its WM_CREATE, before createControls has made its boxes, and a helper
// that went on then typed into null windows (four failures in a loaded build, 2026-11-08). A message sent from
// this thread is answered only once the dialog's thread is back in its message loop, when every control exists.
HWND waitForDialog() {
    const DWORD end = GetTickCount() + 20000;
    while (static_cast<int>(GetTickCount() - end) < 0) {
        HWND w = FindWindowW(kFrontierDialogClass, nullptr);
        if (w) {
            DWORD_PTR ignored = 0;
            return SendMessageTimeoutW(w, WM_NULL, 0, 0, SMTO_NORMAL, 20000, &ignored) ? w : nullptr;
        }
        Sleep(5);
    }
    return nullptr;
}

// The boxes by their control IDs (10 email, 11 password, 12 code), not by where they sit in the window's list.
HWND nthEdit(HWND dialog, int n) { return GetDlgItem(dialog, n == 2 ? 12 : 10 + n); }

// A test that waits for a dialog must not wait forever: once the section has run a minute, every dialog is
// closed. Ten seconds was once within reach of a healthy run in a loaded build, and it closed dialogs under test.
struct DialogWatchdog {
    std::atomic<bool> stop{false};
    std::thread thread;
    DialogWatchdog() {
        thread = std::thread([this]() {
            const DWORD end = GetTickCount() + 60000;
            while (!stop && static_cast<int>(GetTickCount() - end) < 0) Sleep(20);
            while (!stop) {
                HWND w = FindWindowW(kFrontierDialogClass, nullptr);
                if (w) PostMessageW(w, WM_CLOSE, 0, 0);
                Sleep(50);
            }
        });
    }
    ~DialogWatchdog() {
        stop = true;
        thread.join();
    }
};

void typeInto(HWND edit, const wchar_t* text) { SendMessageW(edit, WM_SETTEXT, 0, reinterpret_cast<LPARAM>(text)); }
void pressKey(HWND to, WPARAM key) { PostMessageW(to, WM_KEYDOWN, key, 0); }

void testLoginDialog() {
    section("frontier dialogs");
    ui::buildFonts(96);
    DialogWatchdog watchdog;
    FrontierDialogOptions options;
    options.visible = false;  // nobody's desktop is disturbed: the window exists and takes messages, hidden

    // Return on an empty form does nothing; so does Sign in; Return on a complete one signs in.
    {
        DialogDrive drive;
        int styleOk = 0;
        bool stillThereAfterEmptyReturn = false, stillThereAfterEmptyClick = false, stillThereAfterOneField = false, okDisabledWhenEmpty = false, okEnabledWhenComplete = false;
        std::thread helper([&]() {
            HWND dialog = waitForDialog();
            if (!dialog) return;
            HWND email = nthEdit(dialog, 0), password = nthEdit(dialog, 1);
            styleOk = (!(GetWindowLongPtrW(email, GWL_STYLE) & ES_PASSWORD) ? 1 : 0) + ((GetWindowLongPtrW(password, GWL_STYLE) & ES_PASSWORD) ? 1 : 0);
            HWND ok = FindWindowExW(dialog, nullptr, L"BUTTON", L"Sign in");
            okDisabledWhenEmpty = ok && !IsWindowEnabled(ok);
            pressKey(email, VK_RETURN);
            Sleep(250);
            stillThereAfterEmptyReturn = IsWindow(dialog) && !drive.returned;
            SendMessageW(dialog, WM_COMMAND, MAKEWPARAM(1, BN_CLICKED), reinterpret_cast<LPARAM>(ok));
            Sleep(250);
            stillThereAfterEmptyClick = IsWindow(dialog) && !drive.returned;
            typeInto(email, L"  cmdr@example.invalid ");
            pressKey(password, VK_RETURN);
            Sleep(250);
            stillThereAfterOneField = IsWindow(dialog) && !drive.returned;
            typeInto(password, L"made-up-password");
            Sleep(50);
            okEnabledWhenComplete = ok && IsWindowEnabled(ok);
            pressKey(password, VK_RETURN);
        });
        LoginForm form;
        form.remember = true;
        const bool signedIn = showFrontierLogin(options, std::string(), &form);
        drive.returned = true;
        helper.join();
        check(styleOk == 2, "the email box is plain and the password box is masked");
        check(okDisabledWhenEmpty && okEnabledWhenComplete, "Sign in is unavailable until both boxes have something in them");
        check(stillThereAfterEmptyReturn && stillThereAfterEmptyClick && stillThereAfterOneField, "Return on an empty form, Sign in on one, and Return with only the email do not submit it");
        check(signedIn && form.email == "cmdr@example.invalid" && form.password == "made-up-password" && form.remember, "Return on a complete form signs in, with the email trimmed and Remember ticked by default");
    }
    // Escape cancels, and the form is left as it was; the email it started with is in the box.
    {
        std::wstring shown;
        std::thread helper([&]() {
            HWND dialog = waitForDialog();
            if (!dialog) return;
            HWND email = nthEdit(dialog, 0);
            wchar_t text[128]{};
            GetWindowTextW(email, text, 128);
            shown = text;
            typeInto(nthEdit(dialog, 1), L"typed-then-abandoned");
            pressKey(email, VK_ESCAPE);
        });
        LoginForm form;
        form.email = "known@example.invalid";
        const bool signedIn = showFrontierLogin(options, "Frontier did not accept the saved sign-in.", &form);
        helper.join();
        check(!signedIn && form.password.empty() && form.email == "known@example.invalid", "Escape cancels, and nothing typed is handed back");
        check(shown == L"known@example.invalid", "the email the launcher knew was already in the box");
    }
    // Remember can be unticked; a window closed with its close box is a cancel.
    {
        std::thread helper([&]() {
            HWND dialog = waitForDialog();
            if (!dialog) return;
            typeInto(nthEdit(dialog, 0), L"a@b.invalid");
            typeInto(nthEdit(dialog, 1), L"pw");
            SendMessageW(dialog, WM_COMMAND, MAKEWPARAM(3, BN_CLICKED), 0);
            pressKey(nthEdit(dialog, 1), VK_RETURN);
        });
        LoginForm form;
        const bool signedIn = showFrontierLogin(options, std::string(), &form);
        helper.join();
        check(signedIn && !form.remember && form.email == "a@b.invalid" && form.password == "pw", "unticking Remember is handed back");
        std::thread closer([&]() {
            HWND dialog = waitForDialog();
            if (dialog) PostMessageW(dialog, WM_CLOSE, 0, 0);
        });
        LoginForm other;
        check(!showFrontierLogin(options, std::string(), &other), "closing the window is a cancel");
        closer.join();
    }
    // The code window.
    {
        bool stillThere = false;
        std::atomic<bool> returned{false};
        std::thread helper([&]() {
            HWND dialog = waitForDialog();
            if (!dialog) return;
            HWND code = nthEdit(dialog, 2);
            pressKey(code, VK_RETURN);
            Sleep(250);
            stillThere = IsWindow(dialog) && !returned;
            typeInto(code, L"  123456 ");
            pressKey(code, VK_RETURN);
        });
        std::string code;
        const bool accepted = showFrontierCode(options, "cmdr@example.invalid", std::string(), &code);
        returned = true;
        helper.join();
        check(stillThere && accepted && code == "123456", "an empty code is not submitted, and a typed one comes back trimmed");
        std::thread escaper([&]() {
            HWND dialog = waitForDialog();
            if (dialog) pressKey(nthEdit(dialog, 2), VK_ESCAPE);
        });
        std::string none = "unchanged";
        check(!showFrontierCode(options, "x@y.invalid", "Frontier did not accept that code.", &none) && none == "unchanged", "Escape cancels the code window, and hands back nothing");
        escaper.join();
    }
    check(FindWindowW(kFrontierDialogClass, nullptr) == nullptr, "no dialog window is left behind");
}

// A bundle built from a folder layout that holds the stored login and a launcher log never contains either.
void testBundleLeavesLoginOut() {
    section("log bundle and the login");
    const std::wstring base = fresh("bundle-login");
    const std::wstring launcher = P(base, L"EDUP\\launcher");
    const std::wstring game = P(base, L"Game");
    saveLogin(P(launcher, L"frontier-login.dat"), kPassword, kMachineToken);
    writeAll(P(launcher, L"ed-up-launcher.log"), std::string("a launcher log that names ") + kEmail + " and " + kAuthToken + "\n");
    writeAll(P(game, L"EliteDangerous64.exe"), "x");
    writeAll(P(game, L"edup_logs\\edvr_vr_20260827_140003.log"), "SENTINEL-CONTROL-IN-A-REAL-LOG\n");
    // The login and the launcher log in the places a bundle looks: the game folder and its log folder.
    const std::string loginBytes = readAll(P(launcher, L"frontier-login.dat")), logBytes = readAll(P(launcher, L"ed-up-launcher.log"));
    for (const wchar_t* where : {L"frontier-login.dat", L"edup_logs\\frontier-login.dat"}) writeAll(P(game, where), loginBytes);
    for (const wchar_t* where : {L"ed-up-launcher.log", L"edup_logs\\ed-up-launcher.log"}) writeAll(P(game, where), logBytes);
    const DumpSearch noDumps{P(base, L"nodumps_local"), P(base, L"nodumps_temp")};
    const std::wstring out = P(base, L"out");
    createDirectories(out);
    const LogBundle bundle = collectLogs(game, out, &noDumps);
    check(bundle.ok && exists(bundle.zipPath), "the bundle is written: " + bundle.error);
    std::string joinedNames;
    for (const std::wstring& n : bundle.included) joinedNames += narrowUtf8(n) + "\n";
    const std::string zip = bundle.ok ? readAll(bundle.zipPath) : std::string();
    check(contains(zip, "SENTINEL-CONTROL-IN-A-REAL-LOG"), "the control: a sentinel in a log the bundle does take is readable in the zip, so the scan below can see");
    check(contains(joinedNames, "edvr_vr_20260827_140003.log"), "and the session's log is in it");
    check(!contains(joinedNames, "frontier-login") && !contains(joinedNames, "ed-up-launcher.log") && !contains(joinedNames, "launcher"), "no entry is the stored login or a launcher log: " + joinedNames);
    check(!contains(zip, kEmail) && !contains(zip, kAuthToken) && !contains(zip, "EDUP-FRONTIER-LOGIN"), "and neither file's contents are anywhere in the zip");
    // The settings can send logs to any folder, the launcher's own included.
    const std::wstring game2 = P(base, L"Game2");
    writeAll(P(game2, L"EliteDangerous64.exe"), "x");
    writeAll(P(game2, L"edup.ini"), "[log]\r\ndir = " + narrowUtf8(launcher) + "\r\n");
    writeAll(P(launcher, L"edvr_vr_20260827_140003.log"), "SENTINEL-CONTROL-IN-THE-LAUNCHER-FOLDER\n");
    const LogBundle second = collectLogs(game2, out, &noDumps);
    std::string names2;
    for (const std::wstring& n : second.included) names2 += narrowUtf8(n) + "\n";
    const std::string zip2 = second.ok ? readAll(second.zipPath) : std::string();
    check(second.ok && contains(zip2, "SENTINEL-CONTROL-IN-THE-LAUNCHER-FOLDER"), "with the logs sent to the launcher's folder its log is taken, as the control");
    check(!contains(names2, "frontier-login") && !contains(names2, "ed-up-launcher.log") && !contains(zip2, kEmail) && !contains(zip2, kAuthToken) && !contains(zip2, "EDUP-FRONTIER-LOGIN"), "and still the stored login and the launcher log are not: " + names2);
}

// --direct-dry-run on a Frontier-store folder: the stored login only, never asked, never changed.
void testStoreDryRun() {
    section("frontier store: --direct-dry-run");
    const std::vector<GameInstall> installs;
    const std::wstring base = fresh("store-dry");
    const GameTree game = makeFrontierStore(base);
    RigKeys keys = rigKeys(L"store-dry", true);
    const std::wstring loginPath = P(base, L"launcher\\frontier-login.dat");
    AppArgs a;
    a.directDryRun = true;
    a.dir = game.product;
    a.vr = true;
    int asked = 0;
    auto env = [&](FrontierHttp* http) {
        DirectEnv e = directEnv(http, keys.keys, nullptr);
        e.loginPath = loginPath;
        // A caller that could answer. A dry run must never reach them.
        e.prompts.askLogin = [&asked](const std::string&, LoginForm* form) {
            ++asked;
            form->email = kEmail;
            form->password = kPassword;
            return true;
        };
        e.prompts.askCode = [&asked](const std::string&, const std::string&, std::string* code) {
            ++asked;
            *code = kCode;
            return true;
        };
        return e;
    };

    {
        FrontierHttp http;
        scriptStore(&http, false);
        http.script[kPurchasesPath] = {jsonReply(purchasesJson(std::string("--id ") + kExpectedMachineId + " --mail " + kEmail, "/Zz"))};
        saveLogin(loginPath, kPassword, kMachineToken);
        const std::string before = readAll(loginPath);
        std::vector<std::string> out;
        resetEvents();
        const int code = directDryRunLines(a, env(&http), &out, &installs);
        const std::string all = joined(out);
        check(code == 0 && out.size() >= 3, "a stored login gives a plan and exit code 0: " + std::to_string(code) + " " + all);
        check(!out.empty() && contains(out[0], "Frontier's own store"), "the first line says which kind of install it took this for: " + (out.empty() ? std::string() : out[0]));
        check(!leaks(all), "no token, machine ID, email or password is anywhere in what is printed");
        check(!out.empty() && out.back() == "    " + narrowUtf8(P(game.product, L"EliteDangerous64.exe")) + " \"ServerToken <masked> <masked> /Zz\" /vr --id <masked> --mail <masked>",
              "the last line is the program and its arguments, with no /steam and every token, the machine ID and the email as <masked>: " + (out.empty() ? std::string() : out.back()));
        check(pathsOf(http) == kTimePath + " " + kFAuthPath + " " + kPurchasesPath + " " + kInstallerPath && eventTags().size() == 4 && eventIndex(eventTags(), "START") < 0 && eventIndex(eventTags(), "load") < 0,
              "one sign-in call, Steam never loaded, nothing started: " + pathsOf(http));
        check(asked == 0 && readAll(loginPath) == before, "nothing was asked and the stored login was not touched");
    }
    {
        // Flat.
        FrontierHttp http;
        scriptStore(&http, false);
        saveLogin(loginPath, kPassword, kMachineToken);
        AppArgs flat = a;
        flat.vr = false;
        flat.novr = true;
        std::vector<std::string> out;
        check(directDryRunLines(flat, env(&http), &out, &installs) == 0 && !out.empty() && contains(out.back(), " /novr /edo --foo") && !contains(out.back(), "/steam"), "--novr prints /novr");
    }
    {
        // No stored login at all: it says so, asks nothing, contacts nothing beyond the clock.
        FrontierHttp http;
        scriptStore(&http, true);
        deleteFrontierLogin(loginPath);
        std::vector<std::string> out;
        const int code = directDryRunLines(a, env(&http), &out, &installs);
        check(code == 3 && !out.empty() && contains(out.back(), "Sign in once from the launcher's window") && !contains(out.back(), "Direct launch did not work") && !leaks(joined(out)),
              "with no stored login it stops and says to sign in once from the window: " + (out.empty() ? std::string() : out.back()));
        check(asked == 0 && http.count(kFAuthPath) == 0 && http.count(kFTokenPath) == 0 && !exists(loginPath), "and asks nothing, makes no sign-in call and stores nothing");
    }
    {
        // A login with no password (not remembered): the same stop.
        FrontierHttp http;
        scriptStore(&http, false);
        saveLogin(loginPath, nullptr, kMachineToken);
        std::vector<std::string> out;
        check(directDryRunLines(a, env(&http), &out, &installs) == 3 && !out.empty() && contains(out.back(), "Sign in once from the launcher's window") && http.count(kFAuthPath) == 0 && asked == 0, "a stored login with no password stops the same way");
    }
    {
        // A password but no token yet: a dry run must not make Frontier email a code.
        FrontierHttp http;
        scriptStore(&http, true);
        saveLogin(loginPath, kPassword, nullptr);
        std::vector<std::string> out;
        const int code = directDryRunLines(a, env(&http), &out, &installs);
        check(code == 3 && !out.empty() && contains(out.back(), "emailed code") && http.count(kFAuthPath) == 0 && http.count(kFTokenPath) == 0 && asked == 0, "a login with no token stops before the call that would email a code: " + (out.empty() ? std::string() : out.back()));
    }
    {
        // Denied: the dry run reports it and leaves the stored login alone.
        FrontierHttp http;
        scriptStore(&http, false);
        http.script[kFAuthPath] = {statusReply(403)};
        saveLogin(loginPath, kPassword, kMachineToken);
        const std::string before = readAll(loginPath);
        std::vector<std::string> out;
        const int code = directDryRunLines(a, env(&http), &out, &installs);
        check(code == 3 && !out.empty() && contains(out.back(), "did not accept the saved login") && !leaks(joined(out)) && asked == 0 && readAll(loginPath) == before && http.count(kFAuthPath) == 1,
              "a denied login exits 3 with one call, asks nothing, and the stored login is unchanged: " + (out.empty() ? std::string() : out.back()));
    }
    {
        // Any other failure is a fallback line for Frontier's launcher, not Steam.
        FrontierHttp http;
        scriptStore(&http, false);
        http.script[kPurchasesPath] = {statusReply(503)};
        saveLogin(loginPath, kPassword, kMachineToken);
        std::vector<std::string> out;
        const int code = directDryRunLines(a, env(&http), &out, &installs);
        check(code == 3 && !out.empty() && contains(out.back(), "Direct launch did not work: Frontier's servers are unavailable (HTTP 503)") && contains(out.back(), "Frontier's launcher") && !contains(out.back(), "Steam"), "an unavailable server is a fallback to Frontier's launcher: " + (out.empty() ? std::string() : out.back()));
    }
    dropKeys(keys);
}

// ---- the command line ---------------------------------------------------------------------------

AppArgs parse(std::vector<std::wstring> words) {
    std::vector<wchar_t*> argv;
    std::wstring prog = L"ed-up-launcher.exe";
    argv.push_back(&prog[0]);
    for (std::wstring& w : words) argv.push_back(&w[0]);
    return parseArgs(static_cast<int>(argv.size()), argv.data());
}

void testArgs() {
    section("args");
    AppArgs a = parse({L"--payload", L"D:\\x", L"--data-root", L"E:\\y", L"--channel", L"rc", L"--check-update", L"--update", L"--unregister", L"--updated", L"--apply-plan", L"F:\\plan.txt"});
    check(!a.badArg && a.payloadDir == L"D:\\x" && a.dataRoot == L"E:\\y" && a.channel == "rc" && a.checkUpdate && a.update && a.unregister && a.updated && a.planFile == L"F:\\plan.txt",
          "every launcher flag is read");
    check(launcherHasCommand(parse({L"--check-update"})) && launcherHasCommand(parse({L"--update"})) && launcherHasCommand(parse({L"--unregister"})) && !launcherHasCommand(parse({L"--install"})) &&
              !launcherHasCommand(parse({})),
          "the commands that need no window are --check-update, --update and --unregister");
    const AppArgs dry = parse({L"--direct-dry-run", L"--dir", L"D:\\Elite\\Products\\p", L"--vr"});
    const AppArgs dryFlat = parse({L"--direct-dry-run", L"--dir", L"D:\\Elite\\Products\\p", L"--novr"});
    check(!dry.badArg && dry.directDryRun && dry.vr && !dry.novr && dry.dir == L"D:\\Elite\\Products\\p" && dryFlat.novr && !dryFlat.vr && launcherHasCommand(dry),
          "--direct-dry-run, --dir and --vr or --novr are read, and the dry run needs no window");
    const AppArgs licences = parse({L"--licenses"});
    check(!licences.badArg && licences.licenses && launcherHasCommand(licences) && !parse({}).licenses && !parse({}).directDryRun, "--licenses is a command with no window");
    check(parse({L"--channel", L"nightly"}).badArg && parse({L"--payload"}).badArg && parse({L"--data-root"}).badArg, "a bad channel and flags missing their value are refused");
    check(parse({L"--channel", L"stable"}).channel == "stable", "stable is accepted");
    {
        const AppArgs prb = parse({L"--probe-openxr", L"--dir", L"D:\\Elite", L"--data-root", L"E:\\root"});
        check(!prb.badArg && prb.probeOpenXr && prb.dir == L"D:\\Elite" && prb.dataRoot == L"E:\\root",
              "--probe-openxr takes no DLL path or hash argument and pairs with --dir / --data-root");
        check(parse({L"--probe-openxr-sha", L"deadbeef"}).badArg,
              "--probe-openxr-sha is no longer accepted on the command line");
        const std::string mainSrc = readAll(P(g_repo, L"src\\installer\\main.cpp"));
        const size_t probeDispatch = mainSrc.find("runOpenXrProbeCommand(args)");
        const size_t startupCall = mainSrc.find("launcherStartup(args");
        check(probeDispatch != std::string::npos && startupCall != std::string::npos && probeDispatch < startupCall,
              "main.cpp dispatches --probe-openxr before launcherStartup");
    }
    const std::string usage = usageText();
    for (const char* flag : {"--check-update", "--update", "--channel", "--payload", "--data-root", "--unregister", "--direct-dry-run", "--licenses", "<masked>", "ed-up-launcher.exe"})
        check(contains(usage, flag), std::string("the help names ") + flag);
    check(!contains(usage, "edvr-installer.exe"), "and speaks of the launcher, not the installer");
    check(launcherRootsFor(parse({})).canonical && !launcherRootsFor(parse({L"--data-root", L"E:\\y"})).canonical && launcherMirrorRoot(parse({L"--data-root", L"E:\\y"})) == L"E:\\y",
          "--data-root moves the roots, the mirror included, and marks a trial");
    std::string note;
    check(!launcherPreparePayload(parse({L"--payload", L"Z:\\nowhere"}), &note) && !note.empty(), "a payload folder that is not there gives no payload and a note: " + note);
}

// A button or label added in the launcher window must be a tr() key, and that key must have a
// non-empty translation in every language Elite ships. A translation that is a copy of the English
// fails too, except the words a language really spells the same (listed in sameAsEnglish).
void testLauncherTranslations() {
    section("launcher translations");
    const char* langs[] = {"de", "es", "fr", "pt-BR", "ru"};
    auto hex = [](char c) {
        if (c >= '0' && c <= '9') return c - '0';
        if (c >= 'a' && c <= 'f') return c - 'a' + 10;
        if (c >= 'A' && c <= 'F') return c - 'A' + 10;
        return -1;
    };
    auto parseString = [&](const std::string& src, size_t& i, std::wstring& out) -> bool {
        if (i + 1 >= src.size() || src[i] != 'L' || src[i + 1] != '"') return false;
        i += 2;
        out.clear();
        while (i < src.size()) {
            const char c = src[i++];
            if (c == '"') return true;
            if (c != '\\' || i >= src.size()) {
                out.push_back(static_cast<wchar_t>(static_cast<unsigned char>(c)));
                continue;
            }
            const char e = src[i++];
            if (e == 'n') out.push_back(L'\n');
            else if (e == 'r') out.push_back(L'\r');
            else if (e == 't') out.push_back(L'\t');
            else if (e == '\\' || e == '"') out.push_back(static_cast<wchar_t>(e));
            else if (e == 'x' || e == 'u') {
                int value = 0;
                int digits = 0;
                while (digits < 4 && i < src.size()) {
                    const int h = hex(src[i]);
                    if (h < 0) break;
                    value = value * 16 + h;
                    ++i;
                    ++digits;
                }
                out.push_back(static_cast<wchar_t>(value));
            } else {
                out.push_back(static_cast<wchar_t>(e));
            }
        }
        return false;
    };
    auto hasLetter = [](const std::wstring& text) {
        for (wchar_t c : text) {
            if ((c >= L'A' && c <= L'Z') || (c >= L'a' && c <= L'z')) return true;
        }
        return false;
    };
    auto stripComments = [](const std::string& src) {
        std::string out;
        for (size_t i = 0; i < src.size();) {
            if (src.compare(i, 2, "/*") == 0) {
                const size_t end = src.find("*/", i + 2);
                i = end == std::string::npos ? src.size() : end + 2;
                out.push_back('\n');
                continue;
            }
            if (src.compare(i, 2, "//") == 0) {
                while (i < src.size() && src[i] != '\n') ++i;
                continue;
            }
            if (src[i] == '"') {
                out.push_back(src[i++]);
                while (i < src.size() && src[i] != '"') {
                    if (src[i] == '\\' && i + 1 < src.size()) out.push_back(src[i++]);
                    out.push_back(src[i++]);
                }
                if (i < src.size()) out.push_back(src[i++]);
                continue;
            }
            out.push_back(src[i++]);
        }
        return out;
    };
    // The launcher build. #ifndef EDUP_LAUNCHER is the installer-only half of gui.cpp.
    auto launcherSource = [&](const std::string& src) {
        std::string out;
        std::vector<bool> keep{true};
        size_t line = 0;
        while (line < src.size()) {
            size_t end = src.find('\n', line);
            if (end == std::string::npos) end = src.size();
            std::string row = src.substr(line, end - line);
            const std::string trimmed = [&]() {
                size_t s = 0;
                while (s < row.size() && (row[s] == ' ' || row[s] == '\t')) ++s;
                return row.substr(s);
            }();
            const bool ifdef = trimmed.compare(0, 6, "#ifdef") == 0;
            const bool ifndef = trimmed.compare(0, 7, "#ifndef") == 0;
            const bool isElse = trimmed.compare(0, 5, "#else") == 0;
            const bool endif = trimmed.compare(0, 6, "#endif") == 0;
            if (ifdef || ifndef) {
                const bool launcher = trimmed.find("EDUP_LAUNCHER") != std::string::npos;
                const bool branch = !launcher ? true : ifdef;
                keep.push_back(keep.back() && branch);
            } else if (isElse && keep.size() > 1) {
                const bool parent = keep[keep.size() - 2];
                keep.back() = parent && !keep.back();
            } else if (endif && keep.size() > 1) {
                keep.pop_back();
            } else if (keep.back()) {
                out += row;
                out.push_back('\n');
            }
            line = end < src.size() ? end + 1 : src.size();
        }
        return out;
    };
    auto readRepo = [&](const wchar_t* rel) { return readAll(P(g_repo, rel)); };
    size_t langCount = 0;
    const L10nLanguage* compiledLangs = l10nLanguages(&langCount);
    check(compiledLangs && langCount >= 6 && std::strcmp(compiledLangs[0].code, "en") == 0,
          "compiled launcher languages start with English and include all five core languages");
    for (const char* req : langs) {
        bool found = false;
        for (size_t i = 0; i < langCount; ++i) {
            if (std::strcmp(compiledLangs[i].code, req) == 0 && compiledLangs[i].name && *compiledLangs[i].name) found = true;
        }
        check(found, std::string("compiled launcher languages include ") + req);
    }
    check(l10nCanonicalCode("DE") == "de" && l10nCanonicalCode("pt-br") == "pt-BR" && l10nCanonicalCode("zz") == "en",
          "l10nCanonicalCode normalizes compiled codes case-insensitively and falls back to en");

    const wchar_t* files[] = {L"src\\installer\\gui.cpp", L"src\\installer\\launcher_gui.inc", L"src\\installer\\launcher_login_dialog.cpp", L"src\\installer\\launcher_l10n.cpp"};
    int uiStrings = 0;
    for (const wchar_t* rel : files) {
        const std::string source = launcherSource(stripComments(readRepo(rel)));
        check(!source.empty(), "read " + narrowUtf8(std::wstring(rel)));
        for (size_t i = 0; i < source.size();) {
            if (source.compare(i, 2, "L\"") != 0) { ++i; continue; }
            size_t at = i;
            std::wstring text;
            std::wstring joined;
            if (!parseString(source, at, text)) { ++i; continue; }
            joined = text;
            for (;;) {
                size_t look = at;
                while (look < source.size() && (source[look] == ' ' || source[look] == '\t' || source[look] == '\n' || source[look] == '\r')) ++look;
                std::wstring more;
                if (source.compare(look, 2, "L\"") != 0 || !parseString(source, look, more)) break;
                joined += more;
                at = look;
            }
            size_t pre = i;
            while (pre > 0 && (source[pre - 1] == ' ' || source[pre - 1] == '\t' || source[pre - 1] == '\n' || source[pre - 1] == '\r')) --pre;
            const bool insideTr = pre >= 3 && source.compare(pre - 3, 3, "tr(") == 0;
            size_t lineStart = source.rfind('\n', i);
            lineStart = lineStart == std::string::npos ? 0 : lineStart + 1;
            const size_t lineEnd = source.find('\n', i);
            const std::string line = source.substr(lineStart, (lineEnd == std::string::npos ? source.size() : lineEnd) - lineStart);
            const bool ui = insideTr || line.find("makeButton") != std::string::npos || line.find("makeCheckbox") != std::string::npos ||
                            line.find("setControlText") != std::string::npos || line.find("drawText") != std::string::npos ||
                            line.find(".label") != std::string::npos || line.find(".value") != std::string::npos ||
                            line.find("EM_SETCUEBANNER") != std::string::npos || line.find("kScopeChoices") != std::string::npos ||
                            line.find("say(") != std::string::npos || line.find(".title") != std::string::npos || line.find(".body") != std::string::npos;
            if (ui && hasLetter(joined)) {
                ++uiStrings;
                check(l10nHasKey(joined.c_str()), "launcher text is registered in launcher.pot: " + narrowUtf8(joined));
                for (const char* lang : langs) {
                    l10nSet(lang);
                    const wchar_t* got = tr(joined.c_str());
                    if (!got || !*got) {
                        check(false, "empty " + std::string(lang) + " string for: " + narrowUtf8(joined));
                    }
                }
            }
            i = at;
        }
    }
    l10nSet("de");
    check(std::wstring(tr(L"Setup")) == L"Einrichtung", "tr returns compiled German translation");
    check(trLine("ED-UP v1.2.3 is available.") == L"ED-UP v1.2.3 ist verf\u00fcgbar.",
          "trLine substitutes version into translated status pattern");
    check(std::wstring(tr(L"__untranslated_probe__")) == L"__untranslated_probe__",
          "unknown strings fall back to English");
    l10nSet("en");
    check(l10nCode() == "en", "l10nSet resets to English");
    check(uiStrings >= 40, "the scan saw the launcher's buttons and labels: " + std::to_string(uiStrings));
    const std::string language = l10nCode();
    l10nSet("es");
    check(trLine("Earlier update expired. Press Download for ED-UP 1.2.0.") ==
              L"La actualizaci\u00f3n anterior caduc\u00f3. Descarga ED-UP 1.2.0.",
          "the expiry notice is translated and keeps the newly offered version");
    l10nSet(language);
}

void testLauncherFixes() {
    section("launcher fixes (elevation, purge, frontier login, headless args, utils, pre-verified cache)");

    // UAC-disabled ("Never notify") reports TokenElevationTypeDefault with TokenIsElevated=1;
    // Play should only be blocked by explicit Run-as-administrator (TokenElevationTypeFull).
    check(elevationBlocksPlay(true, TokenElevationTypeFull), "Run as administrator (TokenElevationTypeFull) blocks Play");
    check(!elevationBlocksPlay(true, TokenElevationTypeDefault), "UAC-disabled admin (TokenElevationTypeDefault) does not block Play");
    check(!elevationBlocksPlay(false, TokenElevationTypeLimited), "standard split-token user does not block Play");
    check(!elevationBlocksPlay(false, TokenElevationTypeFull), "non-elevated token never blocks Play");

    // update_util shared hex and path helpers.
    const unsigned char sampleBytes[3] = {0x0a, 0xbc, 0xf0};
    check(hexLower(sampleBytes, 3) == "0abcf0", "hexLower encodes lower-case hex");
    check(hexUpper(sampleBytes, 3) == "0ABCF0", "hexUpper encodes upper-case hex");
    std::vector<unsigned char> decoded;
    check(decodeHex("0AbCf0", &decoded) && decoded.size() == 3 && decoded[0] == 0x0a && decoded[1] == 0xbc && decoded[2] == 0xf0,
          "decodeHex decodes mixed-case hex");
    check(!decodeHex("0AbCf0", &decoded, true), "decodeHex(lowerOnly=true) rejects upper case");
    check(decodeHex("0abcf0", &decoded, true) && decoded.size() == 3, "decodeHex(lowerOnly=true) accepts lower case");
    check(!decodeHex("abc", &decoded) && !decodeHex("", &decoded) && !decodeHex("zzzz", &decoded),
          "decodeHex rejects odd, empty and non-hex strings");
    check(samePath(L"C:\\Games\\Elite", L"c:\\games\\elite") && !samePath(L"", L"") && !samePath(L"C:\\a", L"C:\\b"),
          "samePath compares non-empty paths case-insensitively");

    // LauncherState::steamFrontierLogin persistence.
    const std::wstring base = fresh("fixes");
    {
        const std::wstring iniPath = P(base, L"launcher.ini");
        LauncherState st;
        std::string err;
        check(st.load(iniPath, &err) && !st.steamFrontierLogin(), "steam_frontier_login defaults to off");
        st.setSteamFrontierLogin(true);
        check(st.save(&err), "steam_frontier_login=on saves: " + err);
        LauncherState reloaded;
        check(reloaded.load(iniPath, &err) && reloaded.steamFrontierLogin(), "steam_frontier_login=on round-trips");
        reloaded.setSteamFrontierLogin(false);
        check(reloaded.save(&err), "steam_frontier_login=off saves");
        LauncherState reloadedOff;
        check(reloadedOff.load(iniPath, &err) && !reloadedOff.steamFrontierLogin(), "steam_frontier_login=off round-trips");
    }

    // PlanFile purge round-trip and backwards compatibility.
    {
        const std::wstring planPath = P(base, L"purge-plan.txt");
        PlanFile out;
        out.action = "uninstall";
        out.dir = L"D:\\Elite\\Products\\elite-dangerous-odyssey-64";
        out.source = L"Steam";
        out.purge = true;
        out.removeSettings = true;
        std::string err;
        check(writePlanFile(planPath, out, &err), "purge PlanFile writes: " + err);
        check(contains(readAll(planPath), "purge=1"), "purge=1 is serialized");
        PlanFile in;
        check(readPlanFile(planPath, &in, &err) && in.purge && in.removeSettings, "purge PlanFile reads back: " + err);

        // Older plan file without purge= still parses with purge=false.
        PlanFile plain;
        plain.action = "uninstall";
        plain.dir = out.dir;
        plain.source = out.source;
        check(writePlanFile(planPath, plain, &err) && !contains(readAll(planPath), "purge="),
              "non-purge PlanFile omits purge=");
        PlanFile plainIn;
        check(readPlanFile(planPath, &plainIn, &err) && !plainIn.purge, "plan without purge= defaults purge=false");
    }

    // CLI args: --purge, --frontier-login, /vr, /novr, --headless with Steam %command% args and --.
    {
        const AppArgs purgeArgs = parse({L"--uninstall", L"--purge"});
        check(!purgeArgs.badArg && purgeArgs.action == AppArgs::Act::Uninstall && purgeArgs.purge && purgeArgs.removeSettings,
              "--purge sets purge and removeSettings");
        const AppArgs fl = parse({L"--headless", L"/novr", L"--frontier-login", L"--close-after-start"});
        check(!fl.badArg && fl.headless && fl.novr && !fl.vr && fl.frontierLogin && fl.closeAfterStart && !launcherHasCommand(fl),
              "--headless accepts /novr, --frontier-login and --close-after-start");
        const AppArgs upInst = parse({L"--update", L"--install"});
        check(!upInst.badArg && upInst.update && upInst.action == AppArgs::Act::Install && launcherHasCommand(upInst),
              "--update --install parses cleanly and chains update before install");
        const AppArgs steamCmd = parse({L"--headless", L"C:\\Steam\\Elite Dangerous\\EDLaunch.exe", L"/VR", L"/autorun"});
        check(!steamCmd.badArg && steamCmd.headless && steamCmd.vr && !steamCmd.novr &&
              steamCmd.wrappedArgs.size() == 3 && steamCmd.wrappedArgs[0] == L"C:\\Steam\\Elite Dangerous\\EDLaunch.exe",
              "--headless accepts Steam %command% trailing executable and /VR switch");
        const AppArgs dashDash = parse({L"--headless", L"--", L"C:\\Steam\\EDLaunch.exe", L"/novr"});
        check(!dashDash.badArg && dashDash.headless && dashDash.novr && dashDash.wrappedArgs.size() == 2,
              "--headless accepts -- separator before wrapped command");
        const AppArgs typo = parse({L"--headless", L"--vr", L"--dri", L"C:\\Game"});
        check(typo.badArg, "--headless rejects unknown flag typos instead of swallowing them as wrappedArgs");
        const std::string usage = usageText();
        check(contains(usage, "--purge") && contains(usage, "--frontier-login") && contains(usage, "%command%"),
              "usageText documents --purge, --frontier-login and Steam %command%");
    }

    // Pre-verified set skips redundant re-hashing in commitManifest.
    {
        const Rel a = loadRel("relA");
        const std::wstring upBase = fresh("fixes-preverified");
        ScriptedHttp http;
        http.replies[latestUrl()] = ok(releaseJson(a), "\"etag-pv\"");
        serveRelease(&http, a);
        Updater up(http, settingsFor(upBase));
        const UpdateCheck c = up.check();
        std::set<std::string> verified;
        std::string err;
        check(c.outcome == UpdateOutcome::Available && up.downloadUpdate(c, nullptr, nullptr, &err, &verified),
              "downloadUpdate populates verifiedOut: " + err);
        check(verified.size() == a.manifest.files.size(), "verifiedOut contains every manifest file hash");
        check(up.commitManifest(c, &err, &verified), "commitManifest succeeds with preVerified hashes: " + err);
    }
}

void testSettingsXmlLaunchMode() {
    section("Settings.xml pre-launch 3D mode write");
    const std::wstring base = fresh("settings-xml-mode");
    const std::wstring xmlPath = P(base, L"Settings.xml");
    const std::wstring backupDir = P(base, L"backups");
    const std::string kPrefix = "<?xml version=\"1.0\" encoding=\"UTF-8\" ?>\r\n<GraphicsOptions>\r\n\t<Version>1</Version>\r\n\t<PresetName>Custom</PresetName>\r\n\t<StereoscopicMode>";
    const std::string kSuffix = "</StereoscopicMode>\r\n\t<RefreshRateNumerator>60</RefreshRateNumerator>\r\n</GraphicsOptions>\r\n";

    // In-game 3D mode attribution and LauncherState vr_3d_mode persistence.
    {
        check(std::string(edvr::stereoscopicModeName(0)) == "Off", "mode 0 maps to Off");
        check(std::string(edvr::stereoscopicModeName(1)) == "Anaglyph", "mode 1 maps to Anaglyph");
        check(std::string(edvr::stereoscopicModeName(2)) == "Side by Side", "mode 2 maps to Side by Side");
        check(std::string(edvr::stereoscopicModeName(3)) == "HMD (Headphones)", "mode 3 maps to HMD (Headphones)");
        check(std::string(edvr::stereoscopicModeName(4)) == "HMD (Speakers)", "mode 4 maps to HMD (Speakers)");
        check(std::string(edvr::stereoscopicModeName(5)) == "HMD Cinema (Headphones)",
              "mode 5 maps to HMD Cinema (Headphones)");
        check(std::string(edvr::stereoscopicModeName(6)) == "HMD Cinema (Speakers)",
              "mode 6 maps to HMD Cinema (Speakers)");

        const std::wstring iniPath = P(base, L"vr_mode_state.ini");
        LauncherState st;
        std::string err;
        check(st.load(iniPath, &err) && st.vrStereoMode() == edvr::VrHeadsetMode::NotSet,
              "default vr_3d_mode reads as NotSet");
        st.setVrStereoMode(edvr::VrHeadsetMode::HmdSpeakers);
        check(st.save(&err), "vr_3d_mode=hmd_speakers saves cleanly");
        LauncherState reload;
        check(reload.load(iniPath, &err) && reload.vrStereoMode() == edvr::VrHeadsetMode::HmdSpeakers &&
                  reload.get("vr_3d_mode") == "hmd_speakers",
              "vr_3d_mode=hmd_speakers round-trips through launcher.ini");
        reload.set("vr_3d_mode", "2");
        check(reload.vrStereoMode() == edvr::VrHeadsetMode::NotSet,
              "retired numeric vr_3d_mode=2 reads as NotSet");
        reload.setVrStereoMode(edvr::VrHeadsetMode::NotSet);
        check(reload.save(&err) && reload.get("vr_3d_mode") == "not_set" &&
                  reload.vrStereoMode() == edvr::VrHeadsetMode::NotSet,
              "clearing vr_3d_mode writes not_set and reads as NotSet");
    }

    // Mode 3 -> flat launch writes 0, saves both one-time original and rolling .bak,
    // and leaves surrounding XML byte-for-byte identical.
    const std::string veryFirstXml = kPrefix + "3" + kSuffix;
    {
        writeAll(xmlPath, veryFirstXml);
        std::string err;
        check(prepareSettingsXmlForLaunch(xmlPath, backupDir, false, edvr::VrHeadsetMode::NotSet, &err, L""),
              "flat launch rewrites mode 3 to 0: " + err);
        check(readAll(xmlPath) == kPrefix + "0" + kSuffix,
              "only <StereoscopicMode> changed from 3 to 0; surrounding XML is byte-for-byte unchanged");
        check(readAll(P(backupDir, L"Settings.xml.ed-up-original")) == veryFirstXml,
              "one-time original Settings.xml backup was saved before first edit");
        check(readAll(P(backupDir, L"Settings.xml.bak")) == veryFirstXml,
              "rolling Settings.xml.bak matches previous state");
    }

    // Not Set: VR launch ALWAYS stops and prompts, even if Settings.xml already holds 3 or 0, leaving file untouched.
    {
        const std::string mode3 = kPrefix + "3" + kSuffix;
        writeAll(xmlPath, mode3);
        std::string err;
        check(!prepareSettingsXmlForLaunch(xmlPath, backupDir, true, edvr::VrHeadsetMode::NotSet, &err, L"") &&
                  contains(err, "No VR 3D mode"),
              "VR launch when Not Set stops and prompts even if Settings.xml has mode 3: " + err);
        check(readAll(xmlPath) == mode3, "Settings.xml is untouched when VR launch is refused for Not Set");

        const std::string mode0 = kPrefix + "0" + kSuffix;
        writeAll(xmlPath, mode0);
        err.clear();
        check(!prepareSettingsXmlForLaunch(xmlPath, backupDir, true, edvr::VrHeadsetMode::NotSet, &err, L"") &&
                  contains(err, "No VR 3D mode"),
              "VR launch when Not Set stops and prompts when Settings.xml is mode 0: " + err);
        check(readAll(xmlPath) == mode0, "mode 0 fixture is untouched when VR launch is refused for Not Set");
    }

    // Preferred VR mode: switches mode 0 -> 4, mode 3 -> 4, keeps matching mode unchanged,
    // and preserves the one-time original backup across subsequent writes.
    {
        const std::string mode0 = kPrefix + "0" + kSuffix;
        writeAll(xmlPath, mode0);
        std::string err;
        check(prepareSettingsXmlForLaunch(xmlPath, backupDir, true, edvr::VrHeadsetMode::HmdSpeakers, &err, L""),
              "VR launch with HmdSpeakers rewrites mode 0 to 4: " + err);
        check(readAll(xmlPath) == kPrefix + "4" + kSuffix,
              "only <StereoscopicMode> changed from 0 to 4; surrounding XML is byte-for-byte unchanged");
        check(readAll(P(backupDir, L"Settings.xml.bak")) == mode0,
              "rolling backup holds immediately preceding mode 0 XML");
        check(readAll(P(backupDir, L"Settings.xml.ed-up-original")) == veryFirstXml,
              "one-time original backup stays intact across later writes");

        const std::string mode3 = kPrefix + "3" + kSuffix;
        writeAll(xmlPath, mode3);
        check(prepareSettingsXmlForLaunch(xmlPath, backupDir, true, edvr::VrHeadsetMode::HmdSpeakers, &err, L""),
              "VR launch with HmdSpeakers updates mode 3 to 4: " + err);
        check(readAll(xmlPath) == kPrefix + "4" + kSuffix,
              "HmdSpeakers overrides existing mode 3 cleanly");

        check(prepareSettingsXmlForLaunch(xmlPath, backupDir, true, edvr::VrHeadsetMode::HmdSpeakers, &err, L""),
              "VR launch with HmdSpeakers keeps matching mode 4 unchanged: " + err);
        check(readAll(xmlPath) == kPrefix + "4" + kSuffix, "mode 4 stays 4");
    }

    // Absent tag: Not Set VR fails untouched; flat inserts 0; explicit preferred VR mode inserts tag.
    {
        const std::string noTag = "<?xml version=\"1.0\" encoding=\"UTF-8\" ?>\r\n<GraphicsOptions>\r\n\t<Version>1</Version>\r\n</GraphicsOptions>\r\n";
        writeAll(xmlPath, noTag);
        std::string err;
        check(!prepareSettingsXmlForLaunch(xmlPath, backupDir, true, edvr::VrHeadsetMode::NotSet, &err, L"") && !err.empty(),
              "VR launch (Not Set) with absent <StereoscopicMode> fails with a clear message: " + err);
        check(readAll(xmlPath) == noTag, "absent-tag fixture is not modified on Not Set VR launch");
        // Flat launch with absent tag inserts <StereoscopicMode>0</StereoscopicMode>.
        err.clear();
        check(prepareSettingsXmlForLaunch(xmlPath, backupDir, false, edvr::VrHeadsetMode::NotSet, &err, L""),
              "flat launch with absent <StereoscopicMode> inserts mode 0: " + err);
        int parsed = -1;
        check(edvr::parseStereoscopicMode(readAll(xmlPath).c_str(), &parsed) && parsed == 0,
              "inserted flat <StereoscopicMode> parses back as 0");
        // VR launch with an explicitly chosen preferred mode inserts <StereoscopicMode>3</StereoscopicMode>.
        writeAll(xmlPath, noTag);
        err.clear();
        check(prepareSettingsXmlForLaunch(xmlPath, backupDir, true, edvr::VrHeadsetMode::HmdHeadphones, &err, L""),
              "VR launch with HmdHeadphones inserts <StereoscopicMode>3</StereoscopicMode>: " + err);
        parsed = -1;
        check(edvr::parseStereoscopicMode(readAll(xmlPath).c_str(), &parsed) && parsed == 3,
              "inserted <StereoscopicMode> parses back as 3");
    }

    // Flat leaves <= 1 (0 Off and 1 Anaglyph) untouched; rewrites >= 2 to 0; a read-only Settings.xml is the player's
    // decision and is refused, not unlocked: the file, its attribute and the backups stay as they were. Snapshot rollback
    // restores the previous file after a failed launch.
    {
        const std::string mode1 = kPrefix + "1" + kSuffix;
        writeAll(xmlPath, mode1);
        std::string err;
        SettingsXmlSnapshot snap;
        check(prepareSettingsXmlForLaunch(xmlPath, backupDir, false, edvr::VrHeadsetMode::NotSet, &err, L"", &snap) &&
                  !snap.modified && readAll(xmlPath) == mode1,
              "flat launch leaves mode 1 (Anaglyph) untouched: " + err);

        const std::string mode4 = kPrefix + "4" + kSuffix;
        writeAll(xmlPath, mode4);
        SetFileAttributesW(xmlPath.c_str(), FILE_ATTRIBUTE_READONLY);
        snap = SettingsXmlSnapshot();
        err.clear();
        check(!prepareSettingsXmlForLaunch(xmlPath, backupDir, false, edvr::VrHeadsetMode::NotSet, &err, L"", &snap) &&
                  !snap.modified && readAll(xmlPath) == mode4 && contains(err, "read-only"),
              "flat launch refuses to change a read-only Settings.xml and says why: " + err);
        const DWORD afterRefuseAttrs = GetFileAttributesW(xmlPath.c_str());
        check(afterRefuseAttrs != INVALID_FILE_ATTRIBUTES && (afterRefuseAttrs & FILE_ATTRIBUTE_READONLY) != 0,
              "the refused Settings.xml keeps its read-only attribute");
        SetFileAttributesW(xmlPath.c_str(), FILE_ATTRIBUTE_NORMAL);

        snap = SettingsXmlSnapshot();
        check(prepareSettingsXmlForLaunch(xmlPath, backupDir, false, edvr::VrHeadsetMode::NotSet, &err, L"", &snap) &&
                  snap.modified && readAll(xmlPath) == kPrefix + "0" + kSuffix,
              "flat launch updates a writable Settings.xml from 4 to 0: " + err);
        check(restoreSettingsXmlFromSnapshot(snap, &err) && readAll(xmlPath) == mode4,
              "snapshot restore puts back mode 4 after failed launch: " + err);
    }

    // Parse failure (truncated closing tag) writes nothing, even with a preferred VR mode.
    {
        const std::string broken = kPrefix + "3</Stereo";
        writeAll(xmlPath, broken);
        std::string err;
        check(!prepareSettingsXmlForLaunch(xmlPath, backupDir, false, edvr::VrHeadsetMode::NotSet, &err, L"") &&
                  readAll(xmlPath) == broken,
              "parse failure writes nothing on flat launch: " + err);
        check(!prepareSettingsXmlForLaunch(xmlPath, backupDir, true, edvr::VrHeadsetMode::HmdHeadphones, &err, L"") &&
                  readAll(xmlPath) == broken,
              "parse failure writes nothing on VR launch even with preferred mode: " + err);
    }

    // Live game process refuses to modify Settings.xml.
    {
        const std::string mode3 = kPrefix + "3" + kSuffix;
        writeAll(xmlPath, mode3);
        HANDLE fakeGame = startProgram(P(g_fakes, kFakeGame), L"--run-ms 5000");
        std::string err;
        const bool ok = prepareSettingsXmlForLaunch(xmlPath, backupDir, false, edvr::VrHeadsetMode::NotSet, &err, kFakeGame);
        endProgram(fakeGame);
        check(!ok && contains(err, "already running") && readAll(xmlPath) == mode3,
              "running game refuses Settings.xml write and leaves file untouched: " + err);
    }

    // LauncherSession Epic non-direct workflow + wrappedCarriesMode + setSteamFrontierLogin preservation:
    //   1. Default is Not Set: Play VR stops and prompts without touching Settings.xml or opening Epic URI.
    //   2. Play flat while Not Set writes 0 to Settings.xml and leaves vr_3d_mode Not Set.
    //   3. User selects HMD (Headphones) -> saved in launcher.ini; Play VR writes 3 before opening Epic URI.
    //   4. Alternating back to Play flat writes 0; next Play VR restores 3 from launcher.ini.
    //   5. Switching preference to HMD (Speakers) writes 4 on Play VR.
    //   6. wrappedCarriesMode (Steam %command%) skips prepareLaunchMode so VR works even while Not Set.
    //   7. setSteamFrontierLogin(false, false) preserves an existing Frontier login file.
    {
        const std::wstring sessBase = fresh("settings-xml-epic-session");
        const std::wstring sessXml = P(sessBase, L"Settings.xml");
        const std::wstring sessBackup = P(sessBase, L"backups");
        const std::wstring epicGame = P(sessBase, L"EpicGame");
        createDirectories(epicGame);
        ScriptedHttp http;
        Reply down;
        down.transportOk = false;
        http.replies[latestUrl()] = down;
        std::vector<std::string> order;
        RouteOps ops;
        std::vector<std::wstring> openedUris;
        ops.openUri = [&](const std::wstring& uri) {
            order.push_back("uri");
            openedUris.push_back(uri);
            return true;
        };
        WatchNames names;
        names.game = kFakeGame;
        names.edlaunch = kFakeEd;
        WatchTiming timing;
        timing.pollMs = 40;
        timing.startupWaitMs = 120;
        timing.closeWaitMs = 100;

        auto makePrepare = [&]() {
            return [&](bool vr, edvr::VrHeadsetMode preferredVrMode, std::string* error) {
                order.push_back(vr ? ("xml:vr:" + std::string(edvr::vrHeadsetModeConfigValue(preferredVrMode))) : "xml:flat");
                return prepareSettingsXmlForLaunch(sessXml, sessBackup, vr, preferredVrMode, error, L"");
            };
        };

        // 1. Default Not Set: Play VR refuses and never opens Epic URI.
        writeAll(sessXml, kPrefix + "3" + kSuffix);
        Ui ui0;
        SessionEnv env0 = envFor(&ui0, &http, sessBase, false, P(sessBase, L"self.exe"));
        env0.prepareLaunchMode = makePrepare();
        LauncherSession session0(std::move(env0));
        check(session0.vrStereoMode() == edvr::VrHeadsetMode::NotSet, "new session starts with vr_3d_mode NotSet");
        session0.beginPlay(L"Epic", epicGame, true, false, ops, names, timing);
        check(!session0.playing() && openedUris.empty() && order == std::vector<std::string>{"xml:vr:not_set"} &&
                  contains(session0.playLine(), "No VR 3D mode"),
              "Epic Play VR stops and prompts when VR 3D mode is Not Set: " + session0.playLine());
        check(readAll(sessXml) == kPrefix + "3" + kSuffix, "refused VR launch leaves Settings.xml untouched");

        // 2. Play flat while Not Set writes 0 before opening Epic URI, leaving vr_3d_mode Not Set.
        order.clear();
        openedUris.clear();
        Ui ui1;
        SessionEnv env1 = envFor(&ui1, &http, sessBase, false, P(sessBase, L"self.exe"));
        env1.prepareLaunchMode = makePrepare();
        LauncherSession session1(std::move(env1));
        session1.beginPlay(L"Epic", epicGame, false, false, ops, names, timing);
        session1.shutdown();
        check(order == std::vector<std::string>{"xml:flat", "uri"},
              "Epic Play flat writes Settings.xml before opening the Epic protocol address");
        check(openedUris.size() == 1 && contains(narrowUtf8(openedUris[0]), "com.epicgames.launcher://apps/"),
              "Epic protocol address was opened");
        check(readAll(sessXml) == kPrefix + "0" + kSuffix,
              "Epic Play flat updated Settings.xml to mode 0");
        check(session1.vrStereoMode() == edvr::VrHeadsetMode::NotSet, "Play flat keeps vr_3d_mode NotSet");

        // 3. User selects HMD (Headphones) -> saved in launcher.ini; Play VR writes 3.
        order.clear();
        openedUris.clear();
        Ui ui2;
        SessionEnv env2 = envFor(&ui2, &http, sessBase, false, P(sessBase, L"self.exe"));
        env2.prepareLaunchMode = makePrepare();
        LauncherSession session2(std::move(env2));
        session2.setVrStereoMode(edvr::VrHeadsetMode::HmdHeadphones);
        session2.beginPlay(L"Epic", epicGame, true, false, ops, names, timing);
        session2.shutdown();
        check(order == std::vector<std::string>{"xml:vr:hmd_headphones", "uri"},
              "Epic Play VR writes chosen HmdHeadphones before opening Epic URI");
        check(readAll(sessXml) == kPrefix + "3" + kSuffix, "Epic Play VR updated Settings.xml from 0 to 3");
        LauncherState st;
        st.load(P(settingsFor(sessBase).launcherDir, L"launcher.ini"), nullptr);
        check(st.vrStereoMode() == edvr::VrHeadsetMode::HmdHeadphones && st.get("vr_3d_mode") == "hmd_headphones",
              "launcher.ini remembered vr_3d_mode=hmd_headphones");

        // 4. Alternate back to Play flat (3 -> 0), then new session loads HmdHeadphones and Play VR restores 3.
        order.clear();
        openedUris.clear();
        Ui ui3;
        SessionEnv env3 = envFor(&ui3, &http, sessBase, false, P(sessBase, L"self.exe"));
        env3.prepareLaunchMode = makePrepare();
        LauncherSession session3(std::move(env3));
        check(session3.vrStereoMode() == edvr::VrHeadsetMode::HmdHeadphones,
              "new session reloads remembered hmd_headphones from launcher.ini");
        session3.beginPlay(L"Epic", epicGame, false, false, ops, names, timing);
        session3.shutdown();
        check(readAll(sessXml) == kPrefix + "0" + kSuffix, "alternating VR -> Flat wrote 0");

        order.clear();
        openedUris.clear();
        Ui ui4;
        SessionEnv env4 = envFor(&ui4, &http, sessBase, false, P(sessBase, L"self.exe"));
        env4.prepareLaunchMode = makePrepare();
        LauncherSession session4(std::move(env4));
        session4.beginPlay(L"Epic", epicGame, true, false, ops, names, timing);
        session4.shutdown();
        check(readAll(sessXml) == kPrefix + "3" + kSuffix, "alternating Flat -> VR restored remembered mode 3");

        // 5. Switch preferred VR mode to HmdSpeakers -> Play VR writes 4.
        order.clear();
        openedUris.clear();
        Ui ui5;
        SessionEnv env5 = envFor(&ui5, &http, sessBase, false, P(sessBase, L"self.exe"));
        env5.prepareLaunchMode = makePrepare();
        LauncherSession session5(std::move(env5));
        session5.setVrStereoMode(edvr::VrHeadsetMode::HmdSpeakers);
        session5.beginPlay(L"Epic", epicGame, true, false, ops, names, timing);
        session5.shutdown();
        check(order == std::vector<std::string>{"xml:vr:hmd_speakers", "uri"},
              "Epic Play VR with HmdSpeakers writes mode 4 before opening the Epic URI");
        check(readAll(sessXml) == kPrefix + "4" + kSuffix, "Epic Play VR updated Settings.xml from 3 to 4");

        // 6. Wrapped %command% carries /vr so VR succeeds even when vr_3d_mode is NotSet.
        const std::wstring wrapBase = fresh("settings-xml-wrapped");
        order.clear();
        openedUris.clear();
        RouteOps wrappedOps = ops;
        wrappedOps.wrappedCarriesMode = true;
        Ui ui6;
        SessionEnv env6 = envFor(&ui6, &http, wrapBase, false, P(wrapBase, L"self.exe"));
        env6.prepareLaunchMode = makePrepare();
        LauncherSession session6(std::move(env6));
        session6.beginPlay(L"Steam", epicGame, true, false, wrappedOps, names, timing);
        session6.shutdown();
        check(order == std::vector<std::string>{"uri"},
              "wrapped Steam %command% skips Settings.xml prepareLaunchMode when carrying /vr");

        // 7. Seeding vr_3d_mode from existing 3..6 in Settings.xml persists into launcher.ini,
        //    and failed openUri rolls Settings.xml back from its snapshot.
        {
            const std::wstring seedBase = fresh("settings-xml-seed-and-rollback");
            const std::wstring seedXml = P(seedBase, L"Settings.xml");
            const std::wstring seedBackup = P(seedBase, L"backups");
            writeAll(seedXml, kPrefix + "4" + kSuffix);
            auto snap = std::make_shared<SettingsXmlSnapshot>();
            Ui uiSeed;
            SessionEnv envSeed = envFor(&uiSeed, &http, seedBase, false, P(seedBase, L"self.exe"));
            envSeed.detectVrMode = [&](const std::wstring&) { return detectVrHeadsetModeFromSettingsXml(seedXml); };
            envSeed.prepareLaunchMode = [&](bool vr, edvr::VrHeadsetMode mode, std::string* err) {
                return prepareSettingsXmlForLaunch(seedXml, seedBackup, vr, mode, err, L"", snap.get());
            };
            envSeed.restoreLaunchMode = [&]() {
                restoreSettingsXmlFromSnapshot(*snap);
                *snap = SettingsXmlSnapshot();
            };
            LauncherSession sessSeed(std::move(envSeed));
            check(sessSeed.seedVrStereoModeFromSettings(epicGame) == edvr::VrHeadsetMode::HmdSpeakers,
                  "existing mode 4 in Settings.xml seeds vr_3d_mode to HmdSpeakers");
            LauncherState seededState;
            seededState.load(P(settingsFor(seedBase).launcherDir, L"launcher.ini"), nullptr);
            check(seededState.vrStereoMode() == edvr::VrHeadsetMode::HmdSpeakers,
                  "seeded vr_3d_mode survives in launcher.ini");
            RouteOps failOps;
            failOps.openUri = [](const std::wstring&) { return false; };
            sessSeed.beginPlay(L"Epic", epicGame, false, false, failOps, names, timing);
            sessSeed.shutdown();
            check(readAll(seedXml) == kPrefix + "4" + kSuffix,
                  "failed store URI launch rolls Settings.xml back to mode 4");
        }

        // 8. setSteamFrontierLogin(false, false) keeps a shared Frontier login file intact.
        const std::wstring loginPath = P(settingsFor(wrapBase).launcherDir, kFrontierLoginFile);
        createDirectories(settingsFor(wrapBase).launcherDir);
        writeAll(loginPath, "saved-frontier-login");
        session6.setSteamFrontierLogin(true, false);
        session6.setSteamFrontierLogin(false, false);
        check(exists(loginPath), "unticking Steam Frontier login with clearSavedLogin=false preserves frontier-login.dat");
        session6.setSteamFrontierLogin(true, false);
        session6.setSteamFrontierLogin(false, true);
        check(!exists(loginPath), "unticking Steam Frontier login with clearSavedLogin=true removes frontier-login.dat");
    }
}

void testVrHeadsetDetection() {
    section("vr headset detection");

    // 1. Multi-platform OpenXR classification across Windows & Linux ecosystems.
    check(classifyVrPlatform(L"C:\\Program Files (x86)\\Steam\\steamapps\\common\\SteamVR\\steamxr_win64.json") ==
              VrPlatform::SteamVr,
          "SteamVR OpenXR JSON classifies as SteamVr");
    check(classifyVrPlatform(L"C:\\Program Files\\Virtual Desktop Streamer\\OpenXR\\vdxr_win64.json") ==
              VrPlatform::VirtualDesktopVdxr,
          "Virtual Desktop VDXR JSON classifies as VirtualDesktopVdxr");
    check(classifyVrPlatform(L"C:\\Program Files\\Oculus\\Support\\oculus-runtime\\oculus_openxr_64.json") ==
              VrPlatform::MetaLink,
          "Oculus OpenXR JSON classifies as MetaLink");
    check(classifyVrPlatform(L"C:\\Program Files\\Pimax\\Runtime\\pimax-openxr.json") == VrPlatform::Pimax,
          "Pimax OpenXR JSON classifies as Pimax");
    check(classifyVrPlatform(L"C:\\Windows\\System32\\MixedRealityRuntime.json") == VrPlatform::WindowsMixedReality,
          "WMR OpenXR JSON classifies as WindowsMixedReality");
    check(classifyVrPlatform(L"C:\\Program Files\\Varjo\\varjo-openxr\\VarjoOpenXR.json") == VrPlatform::Varjo,
          "Varjo OpenXR JSON classifies as Varjo");
    check(classifyVrPlatform(L"C:\\Program Files\\VIVE\\Updater\\App\\ViveRuntime\\ViveOpenXR.json") == VrPlatform::Vive,
          "Vive OpenXR JSON classifies as Vive");
    check(classifyVrPlatform(L"/usr/share/openxr/1/openxr_wivrn.json") == VrPlatform::Wivrn,
          "Linux WiVRn JSON classifies as Wivrn");
    check(classifyVrPlatform(L"/usr/share/openxr/1/openxr_monado.json") == VrPlatform::Monado,
          "Linux Monado JSON classifies as Monado");
    check(classifyVrPlatform(L"C:\\Apps\\CustomXR\\my_xr.json") == VrPlatform::Custom,
          "unknown valid OpenXR JSON classifies as Custom");

    // 2. OpenXR runtime JSON parsing & relative/bare library_path resolution (including UTF-8 BOM).
    {
        const std::string json =
            R"({"file_format_version":"1.0.0","runtime":{"name":"Virtual Desktop XR","library_path":"./vdxr_64.dll"}})";
        const OpenXrManifestInfo m =
            parseOpenXrRuntimeJson(json, L"C:\\Program Files\\Virtual Desktop Streamer\\OpenXR\\vdxr_win64.json");
        check(m.valid && m.runtimeName == L"Virtual Desktop XR" &&
                  m.libraryPath == L"C:\\Program Files\\Virtual Desktop Streamer\\OpenXR\\./vdxr_64.dll",
              "parseOpenXrRuntimeJson resolves relative library_path and runtime.name");

        const std::string bomBareJson =
            std::string("\xEF\xBB\xBF") +
            R"({"file_format_version":"1.0.0","runtime":{"name":"Monado","library_path":"libopenxr_monado.so"}})";
        const OpenXrManifestInfo mb =
            parseOpenXrRuntimeJson(bomBareJson, L"/usr/share/openxr/1/openxr_monado.json");
        check(mb.valid && mb.runtimeName == L"Monado" && mb.libraryPath == L"libopenxr_monado.so",
              "parseOpenXrRuntimeJson strips UTF-8 BOM and keeps bare library_path unprefixed per OpenXR spec");
    }
    {
        const std::string vrpath =
            R"({"external_drivers":["C:\\Program Files\\ALVR\\alvr_driver"],"runtime":["C:\\SteamVR"]})";
        const std::vector<std::wstring> drivers = parseOpenVrExternalDrivers(vrpath);
        check(drivers.size() == 1 && drivers[0].find(L"ALVR") != std::wstring::npos,
              "parseOpenVrExternalDrivers extracts external SteamVR drivers");
    }

    // 3. USB VID/PID hardware identification (including negative checks for non-VR Valve hardware).
    check(identifyUsbVrHeadset(L"USB\\VID_28DE&PID_2300\\12345", L"Valve Index HMD").name == L"Valve Index",
          "Valve Index HMD VID/PID identified");
    check(identifyUsbVrHeadset(L"USB\\VID_28DE&PID_1205\\12345", L"Steam Deck Controller").name.empty(),
          "Steam Deck controller is never misidentified as a VR headset");
    check(identifyUsbVrHeadset(L"USB\\VID_2833&PID_018C\\12345", L"Quest 3").name == L"Meta Quest 3",
          "Meta Quest 3 USB identified");
    check(identifyUsbVrHeadset(L"USB\\VID_2833&PID_0186\\12345", L"Quest 2").name == L"Meta Quest 2",
          "Meta Quest 2 USB identified");
    check(identifyUsbVrHeadset(L"USB\\VID_35BD&PID_0101\\12345", L"Bigscreen Beyond").name == L"Bigscreen Beyond",
          "Bigscreen Beyond USB identified");
    check(identifyUsbVrHeadset(L"USB\\VID_054C&PID_0CDE\\12345", L"PS VR2").name == L"PlayStation VR2",
          "PlayStation VR2 PC adapter USB identified");
    check(identifyUsbVrHeadset(L"USB\\VID_03F0&PID_0580\\12345", L"HP Reverb Virtual Reality Headset G2").name ==
              L"HP Reverb G2",
          "HP Reverb G2 USB identified");
    check(identifyUsbVrHeadset(L"USB\\VID_34A4&PID_0012\\12345", L"Pimax Crystal Light").name ==
              L"Pimax Crystal Light",
          "Pimax Crystal Light USB identified");
    check(identifyUsbVrHeadset(L"USB\\VID_0BB4&PID_032B\\12345", L"VIVE Pro 2").name == L"HTC Vive Pro 2",
          "HTC Vive Pro 2 USB identified");

    // 4. Safety guards: never auto-launch SteamVR, never live-probe while Elite is running anywhere.
    check(!shouldRunLiveOpenXrProbe(VrPlatform::SteamVr, {}, false, false),
          "SteamVR is never live-probed when vrserver is not running");
    check(shouldRunLiveOpenXrProbe(VrPlatform::SteamVr, {"vrserver.exe"}, false, false),
          "SteamVR is live-probed once vrserver.exe is already running");
    check(!shouldRunLiveOpenXrProbe(VrPlatform::SteamVr, {"vrserver.exe", "elitedangerous64.exe"}, false, false),
          "live probe is skipped whenever EliteDangerous64.exe is running anywhere");
    check(shouldRunLiveOpenXrProbe(VrPlatform::Wivrn, {}, true, true),
          "Linux/Proton WiVRn with XR_RUNTIME_JSON is safe to probe");
    check(!shouldRunLiveOpenXrProbe(VrPlatform::Wivrn, {"wivrn-server", "elitedangerous6"}, true, true),
          "Linux/Proton live probe is skipped when truncated /proc comm elitedangerous6 is running");
    check(!shouldRunLiveOpenXrProbe(VrPlatform::SteamVr, {}, true, true),
          "even under Wine with XR_RUNTIME_JSON, SteamVR is never probed without vrserver");
    check(isPlatformServiceRunning(VrPlatform::Wivrn, {"wivrn-ipc"}) &&
              shouldRunLiveOpenXrProbe(VrPlatform::Wivrn, {"wivrn-ipc"}, true, false),
          "WiVRn IPC socket liveness enables live probe even when /proc is PID-namespaced");
    check(isPlatformServiceRunning(VrPlatform::Monado, {"monado-ipc"}) &&
              shouldRunLiveOpenXrProbe(VrPlatform::Monado, {"monado-ipc"}, true, false),
          "Monado IPC socket liveness enables live probe even when /proc is PID-namespaced");
    check(isEliteRunning({"vrserver.exe", "elitedangerous64.exe"}) && isEliteRunning({"elitedangerous6"}) &&
              !isEliteRunning({"vrserver.exe", "wivrn-server"}),
          "isEliteRunning recognizes both Windows exe name and 15-char Linux comm name");

    // 4b. Linux WiVRn / Monado helpers: XDG manifest search order, IPC sockets, wineopenxr bridge, POSIX .so check.
    {
        const auto c1 = linuxOpenXrManifestCandidates(L"/home/pilot/.xdg", L"/home/pilot", L"/etc/custom:/opt/xdg");
        check(c1 == std::vector<std::wstring>{L"Z:\\home\\pilot\\.xdg\\openxr\\1\\active_runtime.x86_64.json",
                                               L"Z:\\home\\pilot\\.xdg\\openxr\\1\\active_runtime.json",
                                               L"Z:\\etc\\custom\\openxr\\1\\active_runtime.x86_64.json",
                                               L"Z:\\etc\\custom\\openxr\\1\\active_runtime.json",
                                               L"Z:\\opt\\xdg\\openxr\\1\\active_runtime.x86_64.json",
                                               L"Z:\\opt\\xdg\\openxr\\1\\active_runtime.json"},
              "native OpenXR searches each XDG directory's x86_64 manifest before its generic manifest");
        const auto c2 = linuxOpenXrManifestCandidates(L"", L"/home/pilot", L":::");
        const std::wstring imported =
            L"Z:\\usr\\lib\\pressure-vessel\\overrides\\etc\\xdg\\openxr\\1\\active_runtime.json";
        check(c2.size() == 6 &&
                  c2[1] == L"Z:\\home\\pilot\\.config\\openxr\\1\\active_runtime.json" &&
                  c2[3] == imported && c2[5] == L"Z:\\etc\\xdg\\openxr\\1\\active_runtime.json",
              "Linux runtime search uses HOME, the Pressure Vessel import, then /etc/xdg when XDG dirs are absent");
        // XDG Base Directory spec: relative XDG_CONFIG_HOME / XDG_CONFIG_DIRS / XDG_RUNTIME_DIR must be ignored.
        const auto cRel = linuxOpenXrManifestCandidates(L"relative/xdg", L"/home/pilot", L"rel/dir:/opt/xdg");
        check(cRel.size() == 4 &&
                  cRel[1] == L"Z:\\home\\pilot\\.config\\openxr\\1\\active_runtime.json" &&
                  cRel[3] == L"Z:\\opt\\xdg\\openxr\\1\\active_runtime.json",
              "linuxOpenXrManifestCandidates ignores relative XDG_CONFIG_HOME and relative XDG_CONFIG_DIRS entries");
        const auto cRelAll = linuxOpenXrManifestCandidates(L"relative/xdg", L"relative/home", L"rel/only");
        check(cRelAll.size() == 4 && cRelAll[1] == imported &&
                  cRelAll[3] == L"Z:\\etc\\xdg\\openxr\\1\\active_runtime.json",
              "Linux runtime search ignores relative HOME and checks both system locations when all XDG dirs are relative");
        const auto mappedHome = linuxOpenXrManifestCandidates(L"", L"Z:\\home\\A Pilot", L"/opt/XR Runtime");
        check(mappedHome.size() == 4 && mappedHome[0] == L"Z:\\home\\A Pilot\\.config\\openxr\\1\\active_runtime.x86_64.json" &&
                  mappedHome[2] == L"Z:\\opt\\XR Runtime\\openxr\\1\\active_runtime.x86_64.json",
              "Linux runtime search accepts a fully qualified mapped home and preserves XDG path case and spaces");
        const auto relativeDrive = linuxOpenXrManifestCandidates(L"", L"Z:home", L"/opt/xdg");
        check(relativeDrive.size() == 2 && relativeDrive[0] == L"Z:\\opt\\xdg\\openxr\\1\\active_runtime.x86_64.json",
              "Linux runtime search ignores drive-relative mapped home hints");
        const auto ws = linuxCompositorSocketPaths(L"/run/user/1000", VrPlatform::Wivrn);
        check(ws.size() == 2 &&
                  ws[0] == L"Z:\\run\\user\\1000\\wivrn\\comp_ipc" &&
                  ws[1] == L"Z:\\run\\user\\1000\\wivrn_comp_ipc",
              "linuxCompositorSocketPaths lists both WiVRn IPC socket paths under Z:");
        const auto ms = linuxCompositorSocketPaths(L"/run/user/1000", VrPlatform::Monado);
        check(ms.size() == 1 && ms[0] == L"Z:\\run\\user\\1000\\monado_comp_ipc",
              "linuxCompositorSocketPaths lists Monado IPC socket path under Z:");
        check(linuxCompositorSocketPaths(L"relative/run", VrPlatform::Wivrn).empty() &&
                  linuxCompositorSocketPaths(L"relative/run", VrPlatform::Monado).empty(),
              "linuxCompositorSocketPaths ignores relative XDG_RUNTIME_DIR");
        check(isWineOpenXrBridgePath(L"C:\\windows\\system32\\wineopenxr64.json") &&
                  !isWineOpenXrBridgePath(L"C:\\SteamVR\\steamxr_win64.json"),
              "isWineOpenXrBridgePath recognizes Proton/Wine wineopenxr bridge manifests");
        check(isPosixSharedLibraryPath(L"/usr/lib/libopenxr_wivrn.so") &&
                  isPosixSharedLibraryPath(L"/app/lib/libopenxr_monado.so.1") &&
                  !isPosixSharedLibraryPath(L"C:\\SteamVR\\steamxr.dll"),
              "isPosixSharedLibraryPath recognizes .so and versioned .so.N paths");
    }
    {
        const std::map<std::wstring, std::wstring> environment = {
            {L"WINE_HOST_XDG_CONFIG_DIRS", L"/pressure-vessel/xdg"},
            {L"XDG_CONFIG_DIRS", L"/etc/xdg"},
            {L"XDG_RUNTIME_DIR", L"/run/user/1000"},
            {L"HOME", L"not-an-absolute-path"},
            {L"WINEHOMEDIR", L"\\??\\Z:\\home\\player"},
        };
        const auto wine = readWineOpenXrEnvironment([&](const wchar_t* key) {
            const auto value = environment.find(key);
            return value == environment.end() ? std::wstring() : value->second;
        });
        const auto candidates = linuxOpenXrManifestCandidates(wine.configHome, wine.home, wine.configDirs);
        check(candidates == std::vector<std::wstring>{
                  L"Z:\\home\\player\\.config\\openxr\\1\\active_runtime.x86_64.json",
                  L"Z:\\home\\player\\.config\\openxr\\1\\active_runtime.json",
                  L"Z:\\pressure-vessel\\xdg\\openxr\\1\\active_runtime.x86_64.json",
                  L"Z:\\pressure-vessel\\xdg\\openxr\\1\\active_runtime.json"} &&
                  wine.runtimeDir == L"/run/user/1000",
              "Wine selects the host XDG directories, the mapped home and a plain runtime-dir fallback");
        const auto unmapped = linuxOpenXrManifestCandidates(L"", L"\\??\\unix\\home\\player", L"/etc/xdg");
        check(unmapped == std::vector<std::wstring>{L"Z:\\etc\\xdg\\openxr\\1\\active_runtime.x86_64.json",
                                                  L"Z:\\etc\\xdg\\openxr\\1\\active_runtime.json"},
              "an unmapped NT Unix home adds no Windows-readable runtime candidate");

        const std::wstring dir = fresh("linux-openxr-selection");
        const std::wstring abi = P(dir, L"active_runtime.x86_64.json");
        const std::wstring generic = P(dir, L"active_runtime.json");
        check(writeAll(generic, R"({"runtime":{"name":"WiVRn","library_path":"libopenxr_wivrn.so"}})"),
              "stage the fallback runtime");
        const auto fallback = readFirstLinuxOpenXrManifest({abi, generic});
        check(fallback.valid && fallback.jsonPath == generic, "an absent ABI manifest allows the generic runtime");
        check(writeAll(abi, "broken manifest"), "stage the malformed ABI runtime");
        const auto malformed = readFirstLinuxOpenXrManifest({abi, generic});
        check(malformed.jsonExists && !malformed.valid && malformed.jsonPath == abi,
              "an existing malformed ABI manifest leaves the runtime unverified");
    }
    if (runningUnderWine() && g_scratch.compare(0, 3, L"Z:\\") == 0) {
        VrProbeOptions opts;
        opts.gameDir = P(g_scratch, L"Wine OpenXR");
        const std::wstring bridge = P(opts.gameDir, L"wineopenxr64.json");
        const std::wstring host = P(opts.gameDir, L"Host Config");
        const std::wstring plain = P(opts.gameDir, L"Win32 Config");
        const std::wstring hostManifest = P(host, L"openxr\\1\\active_runtime.json");
        const std::wstring hostAbiManifest = P(host, L"openxr\\1\\active_runtime.x86_64.json");
        const auto posix = [](const std::wstring& dos) {
            std::wstring path = dos.substr(2);
            std::replace(path.begin(), path.end(), L'\\', L'/');
            return path;
        };
        check(writeAll(P(opts.gameDir, L"Openvr\\win64\\edup_openxr.ini"),
                       "[openxr]\nversion=1\nloader=C:\\loader.dll\ngraphics=C:\\graphics.dll\nseparate_device=1\nruntime=" +
                           narrowUtf8(bridge) + "\n") &&
                  writeAll(bridge, R"({"runtime":{"library_path":"wineopenxr.dll"}})") &&
                  writeAll(hostManifest, R"({"runtime":{"name":"WiVRn","library_path":"libopenxr_wivrn.so"}})") &&
                  writeAll(P(plain, L"openxr\\1\\active_runtime.json"),
                           R"({"runtime":{"name":"Monado","library_path":"libopenxr_monado.so"}})"),
              "Wine host manifest discovery fixture is staged in scratch");

        const std::pair<const wchar_t*, std::wstring> replacements[] = {
            {L"WINE_HOST_XDG_CONFIG_HOME", posix(P(opts.gameDir, L"Empty Config"))},
            {L"WINE_HOST_XDG_CONFIG_DIRS", posix(host)},
            {L"XDG_CONFIG_DIRS", posix(plain)},
            {L"XR_RUNTIME_JSON", {}},
        };
        std::map<std::wstring, std::wstring> savedEnvironment;
        for (const auto& entry : replacements) {
            wchar_t oldValue[32768]{};
            GetEnvironmentVariableW(entry.first, oldValue, _countof(oldValue));
            savedEnvironment[entry.first] = oldValue;
            SetEnvironmentVariableW(entry.first, entry.second.empty() ? nullptr : entry.second.c_str());
        }
        const auto imported = probeVrHeadset(opts);
        check(imported.activePlatform == VrPlatform::Wivrn && imported.linuxHostRuntimePath == hostManifest,
              "Wine probe prefers the host XDG config directories over conflicting Win32 hints");
        const bool wroteMalformed = writeAll(hostAbiManifest, "broken manifest");
        const auto malformed = probeVrHeadset(opts);
        check(wroteMalformed && malformed.status == VrStatusKind::RuntimeUnverified &&
                  malformed.linuxHostRuntimePath == hostAbiManifest,
              "Wine probe leaves a malformed higher-priority ABI manifest unverified");
        for (const auto& entry : savedEnvironment) {
            SetEnvironmentVariableW(entry.first.c_str(), entry.second.empty() ? nullptr : entry.second.c_str());
        }
    }

    // 5. End-to-end status resolution across platforms and states.
    {
        VrProbeInputs in;
        in.activeRuntimePath = L"C:\\VirtualDesktop\\vdxr_win64.json";
        in.activeManifest = {true, in.activeRuntimePath, L"Virtual Desktop XR", L"C:\\VirtualDesktop\\vdxr.dll",
                             true, true};
        in.runningProcesses = {"virtualdesktop.streamer.exe"};
        in.liveProbe = {true, true, false, true, true, 0, L"Virtual Desktop XR", L"1.0.29", L"Oculus Quest 3"};
        const VrHeadsetReport r = resolveVrHeadsetStatus(in);
        check(r.status == VrStatusKind::Ready && r.headsetName == L"Meta Quest 3" &&
                  r.runtimeDisplayName == L"Virtual Desktop (VDXR)" && r.runtimeVersion == L"1.0.29",
              "VDXR + Quest 3 live probe resolves to Ready with cleaned Meta Quest 3 name");
    }
    {
        VrProbeInputs in;
        in.activeRuntimePath = L"C:\\SteamVR\\steamxr_win64.json";
        in.activeManifest = {true, in.activeRuntimePath, L"SteamVR/OpenXR", L"C:\\SteamVR\\steamxr.dll", true, true};
        in.runningProcesses = {"vrserver.exe", "alvr_dashboard.exe"};
        in.liveProbe = {true, true, false, true, true, 0, L"SteamVR/OpenXR", L"2.8.4", L"Oculus Quest 3"};
        const VrHeadsetReport r = resolveVrHeadsetStatus(in);
        check(r.status == VrStatusKind::Ready && r.runtimeDisplayName == L"SteamVR" && r.transportName == L"ALVR",
              "SteamVR + ALVR bridge resolves to Ready with ALVR transport note");
    }
    {
        VrProbeInputs in;
        in.activeRuntimePath = L"C:\\SteamVR\\steamxr_win64.json";
        in.activeManifest = {true, in.activeRuntimePath, L"SteamVR/OpenXR", L"C:\\SteamVR\\steamxr.dll", true, true};
        in.runningProcesses = {"vrserver.exe"};
        in.liveProbe = {true, true, false, true, false, -35, L"SteamVR/OpenXR", L"2.8.4", L""};
        const VrHeadsetReport r = resolveVrHeadsetStatus(in);
        check(r.status == VrStatusKind::Standby && r.hasLiveResult && r.headsetName.empty(),
              "SteamVR running with XR_ERROR_FORM_FACTOR_UNAVAILABLE resolves to Standby");
    }
    {
        VrProbeInputs in;
        in.activeRuntimePath = L"C:\\SteamVR\\steamxr_win64.json";
        in.activeManifest = {true, in.activeRuntimePath, L"SteamVR/OpenXR", L"C:\\SteamVR\\steamxr.dll", true, true};
        in.usbHeadset = {L"Bigscreen Beyond"};
        const VrHeadsetReport r = resolveVrHeadsetStatus(in);
        check(r.status == VrStatusKind::RuntimeInactive && r.headsetName == L"Bigscreen Beyond" && r.headsetFromUsb,
              "USB-connected headset with inactive SteamVR resolves to RuntimeInactive with hardware name");
    }
    // VirtualDesktop.Service.exe runs at boot even when VD is idle: never misattribute wired SteamVR or trigger mismatch.
    {
        VrProbeInputs in;
        in.activeRuntimePath = L"C:\\SteamVR\\steamxr_win64.json";
        in.activeManifest = {true, in.activeRuntimePath, L"SteamVR/OpenXR", L"C:\\SteamVR\\steamxr.dll", true, true};
        in.runningProcesses = {"vrserver.exe", "virtualdesktop.service.exe"};
        in.liveProbe = {true, true, false, true, true, 0, L"SteamVR/OpenXR", L"2.8.4", L"IndexHMD"};
        const VrHeadsetReport r = resolveVrHeadsetStatus(in);
        check(r.status == VrStatusKind::Ready && r.transportName.empty() && !r.runtimeMismatch &&
                  !isPlatformServiceRunning(VrPlatform::VirtualDesktopVdxr, {"virtualdesktop.service.exe"}),
              "VirtualDesktop.Service.exe alone does not report Virtual Desktop transport or active VDXR service");
    }
    // Corrupt/unparseable active OpenXR JSON resolves to Error instead of RuntimeInactive.
    {
        VrProbeInputs in;
        in.activeRuntimePath = L"C:\\Broken\\broken.json";
        in.activeManifest.jsonExists = true;
        in.activeManifest.valid = false;
        const VrHeadsetReport r = resolveVrHeadsetStatus(in);
        check(r.status == VrStatusKind::Error,
              "existing but unparseable OpenXR runtime JSON resolves to Error");
    }
    {
        VrProbeInputs in;
        in.activeRuntimePath = L"C:\\SteamVR\\steamxr_win64.json";
        in.activeManifest = {true, in.activeRuntimePath, L"SteamVR/OpenXR", L"C:\\SteamVR\\steamxr.dll", true, true};
        in.runningProcesses = {"ovrserver_x64.exe"};
        const VrHeadsetReport r = resolveVrHeadsetStatus(in);
        check(r.status == VrStatusKind::RuntimeInactive && r.runtimeMismatch &&
                  r.mismatchRuntimeName == L"Meta Horizon Link",
              "Meta Horizon Link running while SteamVR is active OpenXR flags runtime mismatch");
    }
    {
        VrProbeInputs in;
        const VrHeadsetReport r = resolveVrHeadsetStatus(in);
        check(r.status == VrStatusKind::NotConfigured && r.runtimeDisplayName.empty(),
              "no OpenXR runtime resolves to NotConfigured");
    }
    {
        VrProbeInputs in;
        in.activeRuntimePath = L"C:\\Missing\\steamxr_win64.json";
        in.activeManifest.jsonExists = false;
        const VrHeadsetReport r = resolveVrHeadsetStatus(in);
        check(r.status == VrStatusKind::NotConfigured && r.activeRuntimeMissingFile,
              "missing OpenXR runtime JSON resolves to NotConfigured with activeRuntimeMissingFile");
    }
    // WiVRn reporting "Monado(XRT)" from xrGetInstanceProperties stays WiVRn with no false mismatch.
    {
        VrProbeInputs in;
        in.underWine = true;
        in.runtimeSource = EffectiveRuntimeSource::EnvVar;
        in.activeRuntimePath = L"/usr/share/openxr/1/openxr_wivrn.json";
        in.activeManifest = {true, in.activeRuntimePath, L"WiVRn", L"/usr/lib/libopenxr_wivrn.so", true, true};
        in.runningProcesses = {"wivrn-server"};
        in.liveProbe = {true, true, false, true, true, 0, L"Monado(XRT) 25.0.0", L"25.0.0", L"WiVRn Quest 3"};
        const VrHeadsetReport r = resolveVrHeadsetStatus(in);
        check(r.status == VrStatusKind::Ready && r.activePlatform == VrPlatform::Wivrn &&
                  r.runtimeDisplayName == L"WiVRn" && !r.runtimeMismatch && r.hasLiveResult,
              "WiVRn reporting Monado(XRT) keeps Wivrn identity and raises no false runtimeMismatch");
    }
    // Under Wine with NO Windows active OpenXR runtime, a Linux host XDG runtime is informational only
    // and must NOT hide NotConfigured or suppress Play VR's NoRuntime pre-flight warning (#261).
    {
        VrProbeInputs in;
        in.underWine = true;
        in.runtimeSource = EffectiveRuntimeSource::None;
        in.linuxHostManifest = parseOpenXrRuntimeJson(
            R"({"runtime":{"name":"WiVRn","library_path":"/usr/lib/libopenxr_wivrn.so"}})",
            L"Z:\\home\\pilot\\.config\\openxr\\1\\active_runtime.json");
        in.runningProcesses = {"wivrn-server"};
        const VrHeadsetReport r = resolveVrHeadsetStatus(in);
        const std::string hostSnap = formatVrEnvironmentSnapshot(r);
        check(r.status == VrStatusKind::NotConfigured &&
                  evaluateVrLaunchPreflight(r) == VrPreflightWarning::NoRuntime &&
                  r.linuxHostRuntimeName == L"WiVRn" && r.runtimeDisplayName.empty() &&
                  hostSnap.find("linux_host_runtime: WiVRn") != std::string::npos &&
                  hostSnap.find("linux_host_runtime_json: Z:\\home\\<user>\\") != std::string::npos &&
                  hostSnap.find("pilot") == std::string::npos,
              "Linux host XDG runtime without Windows runtime keeps NotConfigured/NoRuntime and records redacted host hint");

        // Custom Linux host XDG runtime uses parsed runtime.name rather than filename stem ("active_runtime").
        VrProbeInputs customHost;
        customHost.underWine = true;
        customHost.runtimeSource = EffectiveRuntimeSource::None;
        customHost.linuxHostManifest = parseOpenXrRuntimeJson(
            R"({"runtime":{"name":"CustomLinuxXR","library_path":"/usr/lib/libcustom_xr.so"}})",
            in.linuxHostManifest.jsonPath);
        const VrHeadsetReport chRep = resolveVrHeadsetStatus(customHost);
        check(chRep.status == VrStatusKind::NotConfigured &&
                  evaluateVrLaunchPreflight(chRep) == VrPreflightWarning::NoRuntime &&
                  chRep.linuxHostRuntimeName == L"CustomLinuxXR",
              "custom Linux host XDG runtime uses parsed runtime.name rather than active_runtime stem");
    }
    // Proton wineopenxr64.json backed by Linux host WiVRn manifest classifies as WiVRn.
    {
        VrProbeInputs in;
        in.underWine = true;
        in.runtimeSource = EffectiveRuntimeSource::Registry;
        in.activeRuntimePath = L"C:\\windows\\system32\\wineopenxr64.json";
        in.activeManifest = {true, in.activeRuntimePath, L"", L"C:\\windows\\system32\\wineopenxr.dll", true, true};
        in.linuxHostManifest = parseOpenXrRuntimeJson(
            R"({"runtime":{"name":"WiVRn","library_path":"/usr/lib/libopenxr_wivrn.so"}})",
            L"Z:\\home\\pilot\\.config\\openxr\\1\\active_runtime.json");
        in.runningProcesses = {"wivrn-ipc"};
        const VrHeadsetReport r = resolveVrHeadsetStatus(in);
        check(r.status == VrStatusKind::HeadsetUnverified && r.activePlatform == VrPlatform::Wivrn &&
                  r.runtimeDisplayName == L"WiVRn" && !r.runtimeMismatch,
              "Proton wineopenxr64.json with Linux host WiVRn hint classifies as WiVRn with wivrn-ipc active");

        in.liveProbe = {true, true, false, false, false, -51, L"", L"", L""};
        const VrHeadsetReport unavailable = resolveVrHeadsetStatus(in);
        check(unavailable.status == VrStatusKind::RuntimeUnverified && unavailable.openXrResult == -51 &&
                  unavailable.mismatchRuntimeName == L"WiVRn" &&
                  evaluateVrLaunchPreflight(unavailable) == VrPreflightWarning::None,
              "a visible WiVRn service does not imply standby when the Proton bridge cannot open its runtime");
        const auto refreshed = mergeStaticRefreshWithLive(r, unavailable, 5000);
        check(refreshed.status == VrStatusKind::RuntimeUnverified && refreshed.mismatchRuntimeName == L"WiVRn",
              "a static refresh keeps the live runtime failure while its evidence is recent");
        check(mergeStaticRefreshWithLive(r, refreshed, 30000).status == VrStatusKind::HeadsetUnverified,
              "the bridge's live runtime failure expires under Proton");
    }
    {
        VrProbeInputs in;
        in.underWine = true;
        in.runtimeSource = EffectiveRuntimeSource::Registry;
        in.activeRuntimePath = L"C:\\openxr\\wineopenxr64.json";
        in.activeManifest = {true, in.activeRuntimePath, L"", L"C:\\windows\\system32\\wineopenxr.dll", true, true};
        in.runningProcesses = {"wivrn-server"};
        const VrHeadsetReport r = resolveVrHeadsetStatus(in);
        check(r.status == VrStatusKind::RuntimeUnverified && !r.runtimeMismatch && !r.hasLiveResult &&
                  r.mismatchRuntimeName == L"WiVRn" && evaluateVrLaunchPreflight(r) == VrPreflightWarning::None,
              "a running WiVRn host with an unidentified Proton bridge is informational and leaves Play VR available");
    }
    // XR_ERROR_INSTANCE_LOST (-13) on xrCreateInstance resolves to Standby when service is up, RuntimeInactive when off.
    {
        VrProbeInputs in;
        in.underWine = true;
        in.activeRuntimePath = L"/usr/share/openxr/1/openxr_wivrn.json";
        in.activeManifest = {true, in.activeRuntimePath, L"WiVRn", L"/usr/lib/libopenxr_wivrn.so", true, true};
        in.runningProcesses = {"wivrn-ipc"};
        in.liveProbe = {true, true, false, false, false, -13, L"", L"", L""};
        const VrHeadsetReport up = resolveVrHeadsetStatus(in);
        check(up.status == VrStatusKind::Standby && up.openXrResult == -13,
              "XR_ERROR_INSTANCE_LOST while WiVRn service is active resolves to Standby");
        in.runningProcesses.clear();
        const VrHeadsetReport down = resolveVrHeadsetStatus(in);
        check(down.status == VrStatusKind::RuntimeInactive && down.openXrResult == -13,
              "XR_ERROR_INSTANCE_LOST when WiVRn service is inactive resolves to RuntimeInactive");

        // XR_ERROR_INSTANCE_LOST (-13) after xrCreateInstance (on xrGetSystem) also resolves cleanly, not Error.
        in.runningProcesses = {"wivrn-ipc"};
        in.liveProbe = {true, true, false, true, false, -13, L"Monado(XRT)", L"25.0.0", L""};
        const VrHeadsetReport getSysLostUp = resolveVrHeadsetStatus(in);
        check(getSysLostUp.status == VrStatusKind::Standby && getSysLostUp.openXrResult == -13,
              "XR_ERROR_INSTANCE_LOST from xrGetSystem resolves to Standby when service is up");
        in.runningProcesses.clear();
        const VrHeadsetReport getSysLostDown = resolveVrHeadsetStatus(in);
        check(getSysLostDown.status == VrStatusKind::RuntimeInactive && getSysLostDown.openXrResult == -13,
              "XR_ERROR_INSTANCE_LOST from xrGetSystem resolves to RuntimeInactive when service is off under Wine");

        // On native Windows (not under Wine), XR_ERROR_INSTANCE_LOST (-13) indicates a runtime fault (Error).
        VrProbeInputs winLost;
        winLost.underWine = false;
        winLost.activeRuntimePath = L"C:\\SteamVR\\steamxr_win64.json";
        winLost.activeManifest = {true, winLost.activeRuntimePath, L"SteamVR/OpenXR", L"C:\\SteamVR\\steamxr.dll",
                                  true, true};
        winLost.runningProcesses = {"vrserver.exe"};
        winLost.liveProbe = {true, true, false, false, false, -13, L"", L"", L""};
        check(resolveVrHeadsetStatus(winLost).status == VrStatusKind::Error,
              "XR_ERROR_INSTANCE_LOST on xrCreateInstance resolves to Error on native Windows");
        winLost.liveProbe = {true, true, false, true, false, -13, L"SteamVR/OpenXR", L"2.8.4", L""};
        check(resolveVrHeadsetStatus(winLost).status == VrStatusKind::Error,
              "XR_ERROR_INSTANCE_LOST on xrGetSystem resolves to Error on native Windows");
    }

    // 6. Theme mode state round-trip (system / dark / light) and launcher.ini persistence.
    {
        ui::setThemeMode(ui::ThemeMode::Dark);
        check(ui::theme().dark && ui::themeMode() == ui::ThemeMode::Dark, "ThemeMode::Dark forces dark palette");
        ui::setThemeMode(ui::ThemeMode::Light);
        check(!ui::theme().dark && ui::themeMode() == ui::ThemeMode::Light, "ThemeMode::Light forces light palette");
        ui::setThemeMode(ui::ThemeMode::System);
        check(ui::themeMode() == ui::ThemeMode::System, "ThemeMode::System restores system-following mode");

        const std::wstring themeBase = fresh("vr-theme-persist");
        const std::wstring iniPath = P(themeBase, L"launcher.ini");
        std::string terr;
        {
            LauncherState st;
            st.load(iniPath, nullptr);
            check(st.theme().empty(), "fresh launcher.ini defaults to follow Windows (empty theme)");
            st.setTheme("dark");
            check(st.save(&terr), "saves theme=dark: " + terr);
        }
        {
            LauncherState st;
            st.load(iniPath, nullptr);
            check(st.theme() == "dark", "theme=dark persists across reload");
            st.setTheme("light");
            check(st.save(&terr), "saves theme=light: " + terr);
        }
        {
            LauncherState st;
            st.load(iniPath, nullptr);
            check(st.theme() == "light", "theme=light persists across reload");
            st.setTheme(std::string());
            check(st.save(&terr), "clears theme back to follow Windows: " + terr);
            check(readAll(iniPath).find("theme") == std::string::npos,
                  "returning to follow Windows removes theme= instead of writing an empty line");
        }
        {
            writeAll(iniPath, "theme = neon\r\n");
            LauncherState st;
            st.load(iniPath, nullptr);
            check(st.theme().empty(), "unknown theme value in launcher.ini falls back to follow Windows");
        }
    }

    // 7. Runtime selection via EDVR's own native_local_config.h parser:
    //    system mode, explicit path, invalid file rejected by EDVR, and XR_RUNTIME_JSON disagreeing.
    {
        const std::wstring cfgBase = fresh("vr-local-openxr-cfg");
        const std::wstring sysPath = P(cfgBase, L"sys.ini");
        const std::wstring expPath = P(cfgBase, L"explicit.ini");
        const std::wstring badPath = P(cfgBase, L"invalid.ini");
        writeAll(sysPath,
                 "[openxr]\r\n"
                 "version=1\r\n"
                 "loader=C:\\Game\\Openvr\\win64\\openxr_loader.dll\r\n"
                 "graphics=C:\\Game\\d3d11.dll\r\n"
                 "runtime=system\r\n"
                 "separate_device=1\r\n");
        writeAll(expPath,
                 "[openxr]\r\n"
                 "version=1\r\n"
                 "loader=C:\\Game\\Openvr\\win64\\openxr_loader.dll\r\n"
                 "graphics=C:\\Game\\d3d11.dll\r\n"
                 "runtime=C:\\XR\\vdxr_win64.json\r\n"
                 "separate_device=1\r\n");
        // Stray unknown key: native_local_config.h rejects the whole file.
        writeAll(badPath,
                 "[openxr]\r\n"
                 "version=1\r\n"
                 "loader=C:\\Game\\Openvr\\win64\\openxr_loader.dll\r\n"
                 "graphics=C:\\Game\\d3d11.dll\r\n"
                 "runtime=system\r\n"
                 "separate_device=1\r\n"
                 "stray_key=1\r\n");

        edvr::openxr::LocalConfig sysCfg;
        const auto sysRes = edvr::openxr::readLocalConfig(sysPath, sysCfg);
        check(sysRes == edvr::openxr::LocalConfigResult::Ready &&
                  edvr::openxr::localConfigUsesSystemRuntime(sysCfg.runtime),
              "native_local_config.h parses runtime=system as Ready");
        const EffectiveRuntimeSelection selSys = resolveEffectiveOpenXrRuntime(
            sysRes, sysCfg, L"", L"C:\\SteamVR\\steamxr_win64.json", false);
        check(selSys.source == EffectiveRuntimeSource::Registry &&
                  selSys.activeRuntimePath == L"C:\\SteamVR\\steamxr_win64.json" &&
                  selSys.childEnvAction == ChildXrEnvAction::Inherit && !selSys.envDisagreesWithLocal,
              "system mode without env selects registry ActiveRuntime");
        // System mode WITH a disagreeing XR_RUNTIME_JSON: Elite clears XR_RUNTIME_JSON, so child must clear it too!
        const EffectiveRuntimeSelection selSysEnv = resolveEffectiveOpenXrRuntime(
            sysRes, sysCfg, L"C:\\Other\\vdxr.json", L"C:\\SteamVR\\steamxr_win64.json", false);
        check(selSysEnv.source == EffectiveRuntimeSource::Registry &&
                  selSysEnv.activeRuntimePath == L"C:\\SteamVR\\steamxr_win64.json" &&
                  selSysEnv.envDisagreesWithLocal &&
                  selSysEnv.childEnvAction == ChildXrEnvAction::ClearXrRuntimeJson,
              "system mode with disagreeing XR_RUNTIME_JSON uses registry and clears XR_RUNTIME_JSON for probe child");

        // Under Wine/Proton with wineopenxr64.json in registry and a Linux POSIX XR_RUNTIME_JSON,
        // keep XR_RUNTIME_JSON inherited so wineopenxr can forward to the Linux host runtime (WiVRn/Monado).
        const EffectiveRuntimeSelection selWineBridge = resolveEffectiveOpenXrRuntime(
            sysRes, sysCfg, L"/usr/share/openxr/1/openxr_wivrn.json",
            L"C:\\windows\\system32\\wineopenxr64.json", true);
        check(selWineBridge.source == EffectiveRuntimeSource::Registry &&
                  selWineBridge.childEnvAction == ChildXrEnvAction::Inherit &&
                  !selWineBridge.envDisagreesWithLocal,
              "Wine wineopenxr64.json with POSIX XR_RUNTIME_JSON inherits XR_RUNTIME_JSON for host runtime");

        // Under Wine in system mode with NO Windows registry ActiveRuntime, a POSIX XR_RUNTIME_JSON
        // must NOT be promoted to an active Windows runtime (otherwise it masks NoRuntime, #261).
        const EffectiveRuntimeSelection selWineNoReg = resolveEffectiveOpenXrRuntime(
            sysRes, sysCfg, L"/usr/share/openxr/1/openxr_wivrn.json", L"", true);
        check(selWineNoReg.source == EffectiveRuntimeSource::None && selWineNoReg.activeRuntimePath.empty(),
              "Wine system mode with empty registry does not promote POSIX XR_RUNTIME_JSON to active runtime");

        // envDisagreesWithLocal propagates into VrHeadsetReport and formatVrEnvironmentSnapshot.
        VrProbeInputs disIn;
        disIn.runtimeSource = EffectiveRuntimeSource::Registry;
        disIn.activeRuntimePath = L"C:\\SteamVR\\steamxr_win64.json";
        disIn.activeManifest = {true, disIn.activeRuntimePath, L"SteamVR/OpenXR", L"C:\\SteamVR\\steamxr.dll",
                                true, true};
        disIn.envDisagreesWithLocal = true;
        const VrHeadsetReport disRep = resolveVrHeadsetStatus(disIn);
        check(disRep.envDisagreesWithLocal &&
                  formatVrEnvironmentSnapshot(disRep).find("env_disagrees_with_local: yes") != std::string::npos,
              "env_disagrees_with_local propagates to report and VR environment snapshot");

        edvr::openxr::LocalConfig expCfg;
        const auto expRes = edvr::openxr::readLocalConfig(expPath, expCfg);
        check(expRes == edvr::openxr::LocalConfigResult::Ready &&
                  expCfg.runtime == L"C:\\XR\\vdxr_win64.json",
              "native_local_config.h parses explicit runtime path as Ready");
        // Explicit path without XR_RUNTIME_JSON: passes XR_RUNTIME_JSON=<explicit> to child probe!
        const EffectiveRuntimeSelection selExp = resolveEffectiveOpenXrRuntime(
            expRes, expCfg, L"", L"C:\\SteamVR\\steamxr_win64.json", false);
        check(selExp.source == EffectiveRuntimeSource::LocalExplicit &&
                  selExp.activeRuntimePath == L"C:\\XR\\vdxr_win64.json" &&
                  selExp.childEnvAction == ChildXrEnvAction::SetXrRuntimeJson &&
                  selExp.childEnvRuntimePath == L"C:\\XR\\vdxr_win64.json",
              "explicit path mode without env selects explicit manifest and sets XR_RUNTIME_JSON for probe child");
        // Explicit path WITH a disagreeing XR_RUNTIME_JSON: ScopedRuntimeManifest keeps env var.
        const EffectiveRuntimeSelection selExpEnv = resolveEffectiveOpenXrRuntime(
            expRes, expCfg, L"C:\\Env\\oculus.json", L"C:\\SteamVR\\steamxr_win64.json", false);
        check(selExpEnv.source == EffectiveRuntimeSource::EnvVar &&
                  selExpEnv.activeRuntimePath == L"C:\\Env\\oculus.json" &&
                  selExpEnv.activeRuntimeFromEnv && selExpEnv.envDisagreesWithLocal &&
                  selExpEnv.childEnvAction == ChildXrEnvAction::Inherit,
              "explicit path mode with disagreeing XR_RUNTIME_JSON follows env override matching ScopedRuntimeManifest");

        // Absent edup_openxr.ini uses EDVR's packaged default (system mode, native_module.cpp:381-389):
        // prefers Windows registry ActiveRuntime and clears any disagreeing XR_RUNTIME_JSON.
        edvr::openxr::LocalConfig emptyCfg;
        const EffectiveRuntimeSelection selAbsent = resolveEffectiveOpenXrRuntime(
            edvr::openxr::LocalConfigResult::Absent, emptyCfg, L"C:\\Other\\vdxr.json",
            L"C:\\SteamVR\\steamxr_win64.json", false);
        check(selAbsent.source == EffectiveRuntimeSource::Registry &&
                  selAbsent.activeRuntimePath == L"C:\\SteamVR\\steamxr_win64.json" &&
                  selAbsent.envDisagreesWithLocal &&
                  selAbsent.childEnvAction == ChildXrEnvAction::ClearXrRuntimeJson,
              "absent edup_openxr.ini matches packaged system default (registry wins, clears XR_RUNTIME_JSON)");

        // Stray key rejected by EDVR's native_local_config.h must NOT report Ready, and DOES trigger preflight warning.
        edvr::openxr::LocalConfig badCfg;
        const auto badRes = edvr::openxr::readLocalConfig(badPath, badCfg);
        check(badRes == edvr::openxr::LocalConfigResult::Invalid,
              "native_local_config.h rejects edup_openxr.ini with stray key");
        const EffectiveRuntimeSelection selBad = resolveEffectiveOpenXrRuntime(
            badRes, badCfg, L"", L"C:\\SteamVR\\steamxr_win64.json", false);
        check(selBad.localConfigInvalid && selBad.source == EffectiveRuntimeSource::LocalConfigInvalid,
              "invalid edup_openxr.ini flags localConfigInvalid instead of falling back to registry");
        VrProbeInputs badIn;
        badIn.localConfigInvalid = true;
        badIn.runtimeSource = EffectiveRuntimeSource::LocalConfigInvalid;
        const VrHeadsetReport badRep = resolveVrHeadsetStatus(badIn);
        check(badRep.status == VrStatusKind::Error && badRep.localConfigInvalid &&
                  evaluateVrLaunchPreflight(badRep) == VrPreflightWarning::InvalidLocalConfig &&
                  formatVrEnvironmentSnapshot(badRep).find("preflight_warning: invalid_local_config") !=
                      std::string::npos,
              "invalid edup_openxr.ini resolves to Error in card and triggers InvalidLocalConfig preflight warning");
    }

    // 8. Probe scheduling policy: never live while playing/gameRunning/elevated/after timeout;
    //    explicit triggers still run static-only while Elite runs so install switching never sticks on Checking.
    {
        const VrProbeDecision playOpen =
            decideVrProbe(VrProbeTrigger::PlayTabOpened, true, false, true, false, false, false);
        const VrProbeDecision playSwitch =
            decideVrProbe(VrProbeTrigger::InstallSelected, true, false, true, false, false, false);
        const VrProbeDecision playRefresh =
            decideVrProbe(VrProbeTrigger::ManualRefresh, true, false, true, false, false, false);
        check(playOpen.shouldRun && !playOpen.allowLiveProbe &&
                  playSwitch.shouldRun && !playSwitch.allowLiveProbe &&
                  playRefresh.shouldRun && !playRefresh.allowLiveProbe,
              "explicit triggers run static-only while Elite is playing so switching installs never sticks on Checking");
        check(!decideVrProbe(VrProbeTrigger::PeriodicTimer, true, false, true, false, false, false).shouldRun &&
                  !decideVrProbe(VrProbeTrigger::PeriodicTimer, true, false, false, true, false, false).shouldRun,
              "periodic 5 s timer does not run while Elite is playing or running");
        const VrProbeDecision runningSwitch =
            decideVrProbe(VrProbeTrigger::InstallSelected, true, false, false, true, false, false);
        check(runningSwitch.shouldRun && !runningSwitch.allowLiveProbe,
              "InstallSelected while gameRunning is true runs static-only without live OpenXR probe");
        const VrProbeDecision timerDec =
            decideVrProbe(VrProbeTrigger::PeriodicTimer, true, false, false, false, false, false);
        check(timerDec.shouldRun && !timerDec.allowLiveProbe,
              "periodic 5 s timer runs static-only and never invokes live OpenXR probe");
        check(!decideVrProbe(VrProbeTrigger::PeriodicTimer, true, true, false, false, false, false).shouldRun &&
                  !decideVrProbe(VrProbeTrigger::PeriodicTimer, false, false, false, false, false, false).shouldRun,
              "periodic timer skips when minimized or off Play tab");
        const VrProbeDecision openDec =
            decideVrProbe(VrProbeTrigger::PlayTabOpened, true, false, false, false, false, false);
        check(openDec.shouldRun && openDec.allowLiveProbe,
              "PlayTabOpened runs live probe when unelevated, idle, and not timed out");
        const VrProbeDecision elevDec =
            decideVrProbe(VrProbeTrigger::ManualRefresh, true, false, false, false, true, false);
        check(elevDec.shouldRun && !elevDec.allowLiveProbe,
              "elevated launcher never runs live OpenXR probe even on Refresh");
        const VrProbeDecision afterTimeoutDec =
            decideVrProbe(VrProbeTrigger::ManualRefresh, true, false, false, false, false, true);
        check(afterTimeoutDec.shouldRun && !afterTimeoutDec.allowLiveProbe,
              "after one live probe timeout, further live probes are disabled for the session");
    }

    // 8b. Carrying live probe fields forward across static refreshes (5 s timer must not wipe Ready or timeout).
    {
        VrProbeInputs liveIn;
        liveIn.runtimeSource = EffectiveRuntimeSource::Registry;
        liveIn.activeRuntimePath = L"C:\\VirtualDesktop\\vdxr_win64.json";
        liveIn.activeManifest = {true, liveIn.activeRuntimePath, L"Virtual Desktop XR", L"C:\\VirtualDesktop\\vdxr.dll",
                                 true, true};
        liveIn.runningProcesses = {"virtualdesktop.streamer.exe"};
        liveIn.liveProbe = {true, true, false, true, true, 0, L"Virtual Desktop XR", L"1.0.29", L"Oculus Quest 3"};
        const VrHeadsetReport liveReady = resolveVrHeadsetStatus(liveIn);

        // Static refresh while service is still running preserves Ready, headset name, and runtime version.
        VrProbeInputs staticStillUp = liveIn;
        staticStillUp.liveProbe = {};
        const VrHeadsetReport mergedUp =
            mergeStaticRefreshWithLive(resolveVrHeadsetStatus(staticStillUp), liveReady, 5000);
        check(mergedUp.status == VrStatusKind::Ready && mergedUp.hasLiveResult &&
                  mergedUp.headsetName == L"Meta Quest 3" && !mergedUp.headsetFromUsb &&
                  mergedUp.runtimeDisplayName == L"Virtual Desktop (VDXR)" && mergedUp.runtimeVersion == L"1.0.29",
              "static refresh while service stays up preserves Ready, headset name, and runtime version");

        const VrHeadsetReport windowsAfterInterval =
            mergeStaticRefreshWithLive(resolveVrHeadsetStatus(staticStillUp), mergedUp, 30000);
        check(windowsAfterInterval.status == VrStatusKind::Ready && windowsAfterInterval.hasLiveResult &&
                  windowsAfterInterval.headsetName == L"Meta Quest 3",
              "native Windows keeps a verified headset while its runtime stays active");

        // Static refresh after user closes VR runtime drops cleanly to RuntimeInactive.
        VrProbeInputs staticClosed = staticStillUp;
        staticClosed.runningProcesses.clear();
        const VrHeadsetReport mergedDown =
            mergeStaticRefreshWithLive(resolveVrHeadsetStatus(staticClosed), liveReady, 5000);
        check(mergedDown.status == VrStatusKind::RuntimeInactive && !mergedDown.hasLiveResult &&
                  mergedDown.headsetName.empty(),
              "static refresh after VR service stops drops Ready to RuntimeInactive");

        // Static refresh after active OpenXR runtime switches resets old live fields.
        VrProbeInputs staticSwitched = staticStillUp;
        staticSwitched.activeRuntimePath = L"C:\\SteamVR\\steamxr_win64.json";
        staticSwitched.activeManifest = {true, staticSwitched.activeRuntimePath, L"SteamVR/OpenXR",
                                         L"C:\\SteamVR\\steamxr.dll", true, true};
        staticSwitched.runningProcesses = {"vrserver.exe"};
        const VrHeadsetReport mergedSwitch =
            mergeStaticRefreshWithLive(resolveVrHeadsetStatus(staticSwitched), liveReady, 5000);
        check(mergedSwitch.status == VrStatusKind::Standby && !mergedSwitch.hasLiveResult &&
                  mergedSwitch.runtimeDisplayName == L"SteamVR",
              "static refresh discards old live fields when active runtime path changes");

        // A latched live probe timeout survives static refreshes while the service stays up.
        VrProbeInputs timeoutIn = liveIn;
        timeoutIn.liveProbe = {true, true, true, false, false, -997, L"", L"", L""};
        const VrHeadsetReport liveTimedOut = resolveVrHeadsetStatus(timeoutIn);
        const VrHeadsetReport mergedTimeout =
            mergeStaticRefreshWithLive(resolveVrHeadsetStatus(staticStillUp), liveTimedOut, 5000);
        check(mergedTimeout.status == VrStatusKind::Error && mergedTimeout.liveProbeTimedOut &&
                  mergedTimeout.hasLiveResult && mergedTimeout.openXrResult == -997,
              "static refresh preserves a latched live probe timeout");

        // ...and is dropped once the runtime's service stops.
        const VrHeadsetReport timeoutClosed =
            mergeStaticRefreshWithLive(resolveVrHeadsetStatus(staticClosed), liveTimedOut, 5000);
        check(timeoutClosed.status == VrStatusKind::RuntimeInactive && !timeoutClosed.liveProbeTimedOut &&
                  !timeoutClosed.hasLiveResult,
              "static refresh drops a live probe timeout once the VR service stops");

        // Under Wine with XR_RUNTIME_JSON pointing to WiVRn (non-SteamVR), static refresh with
        // PID-namespaced empty process list still preserves Ready instead of dropping to RuntimeInactive.
        VrProbeInputs wineWivrn;
        wineWivrn.underWine = true;
        wineWivrn.activeRuntimeFromEnv = true;
        wineWivrn.runtimeSource = EffectiveRuntimeSource::EnvVar;
        wineWivrn.activeRuntimePath = L"/usr/share/openxr/1/openxr_wivrn.json";
        wineWivrn.activeManifest = {true, wineWivrn.activeRuntimePath, L"WiVRn", L"/usr/lib/libopenxr_wivrn.so",
                                    true, true};
        wineWivrn.liveProbe = {true, true, false, true, true, 0, L"Monado(XRT)", L"25.0.0", L"Oculus Quest 3"};
        const VrHeadsetReport wineReady = resolveVrHeadsetStatus(wineWivrn);
        VrProbeInputs wineStatic = wineWivrn;
        wineStatic.liveProbe = {};
        const VrHeadsetReport wineMerged =
            mergeStaticRefreshWithLive(resolveVrHeadsetStatus(wineStatic), wineReady, 5000);
        check(wineMerged.status == VrStatusKind::Ready && wineMerged.activePlatform == VrPlatform::Wivrn &&
                  wineMerged.headsetName == L"Meta Quest 3",
              "Wine XR_RUNTIME_JSON WiVRn preserves Ready across static refresh even when /proc is hidden");

        // If the active runtime JSON becomes unparseable (fresh static Error), mergeStaticRefreshWithLive
        // must NOT mask it with a stale cached Ready under Wine + XR_RUNTIME_JSON.
        VrProbeInputs wineCorrupt = wineStatic;
        wineCorrupt.activeManifest.valid = false;
        const VrHeadsetReport wineCorruptMerged =
            mergeStaticRefreshWithLive(resolveVrHeadsetStatus(wineCorrupt), wineReady, 5000);
        check(wineCorruptMerged.status == VrStatusKind::Error && !wineCorruptMerged.hasLiveResult,
              "mergeStaticRefreshWithLive does not mask fresh static Error (corrupt JSON) with stale Ready");

        // A newly started runtime invalidates the previous inactive result.
        VrProbeInputs liveDownIn = liveIn;
        liveDownIn.runningProcesses.clear();
        liveDownIn.liveProbe = {true, true, false, false, false, -51, L"", L"", L""};
        const VrHeadsetReport liveDown = resolveVrHeadsetStatus(liveDownIn);
        const VrHeadsetReport freshStarted =
            mergeStaticRefreshWithLive(resolveVrHeadsetStatus(staticStillUp), liveDown, 5000);
        check(freshStarted.status == VrStatusKind::Standby && !freshStarted.hasLiveResult,
              "starting the VR service clears a prior inactive result without verifying the headset");

        VrProbeInputs bridgeWivrn = wineWivrn;
        bridgeWivrn.activeRuntimeFromEnv = false;
        bridgeWivrn.runtimeSource = EffectiveRuntimeSource::Registry;
        bridgeWivrn.activeRuntimePath = L"C:\\windows\\system32\\wineopenxr64.json";
        bridgeWivrn.activeManifest = {true, bridgeWivrn.activeRuntimePath, L"", L"wineopenxr.dll", true, true};
        bridgeWivrn.linuxHostManifest = parseOpenXrRuntimeJson(
            R"({"runtime":{"name":"WiVRn","library_path":"/usr/lib/libopenxr_wivrn.so"}})",
            L"Z:\\home\\pilot\\.config\\openxr\\1\\active_runtime.json");
        bridgeWivrn.runningProcesses = {"wivrn-ipc"};
        const VrHeadsetReport bridgeReady = resolveVrHeadsetStatus(bridgeWivrn);

        bridgeWivrn.liveProbe = {};
        const VrHeadsetReport freshWivrn = resolveVrHeadsetStatus(bridgeWivrn);
        const VrHeadsetReport mergedWivrn = mergeStaticRefreshWithLive(freshWivrn, bridgeReady, 29999);
        check(mergedWivrn.status == VrStatusKind::Ready && mergedWivrn.headsetName == L"Meta Quest 3",
              "static refresh keeps a recent live headset response for the same Proton native manifest");

        const VrHeadsetReport expired =
            mergeStaticRefreshWithLive(freshWivrn, mergedWivrn, 30000);
        check(formatVrEnvironmentSnapshot(expired).find("status: headset_unverified\r\n") != std::string::npos &&
                  !expired.hasLiveResult && expired.headsetName.empty() && expired.runtimeVersion.empty(),
              "Wine/Proton expires old headset evidence while the runtime's service remains active");
        const VrHeadsetReport stillUnverified = mergeStaticRefreshWithLive(freshWivrn, expired, 35000);
        check(stillUnverified.status == VrStatusKind::HeadsetUnverified && !stillUnverified.hasLiveResult,
              "later static polls keep the Wine/Proton headset unverified until it is probed again");

        VrProbeInputs bridgeMonado = bridgeWivrn;
        bridgeMonado.linuxHostManifest = parseOpenXrRuntimeJson(
            R"({"runtime":{"name":"Monado","library_path":"/usr/lib/libopenxr_monado.so"}})",
            bridgeWivrn.linuxHostManifest.jsonPath);
        bridgeMonado.runningProcesses = {"monado-ipc"};
        const VrHeadsetReport freshMonado = resolveVrHeadsetStatus(bridgeMonado);
        const VrHeadsetReport mergedMonado = mergeStaticRefreshWithLive(freshMonado, bridgeReady, 5000);
        check(mergedMonado.status == VrStatusKind::HeadsetUnverified && mergedMonado.activePlatform == VrPlatform::Monado &&
                  !mergedMonado.hasLiveResult && mergedMonado.headsetName.empty(),
              "switching the native runtime behind the same Proton manifest paths drops the old headset");

        VrProbeInputs updatedWivrn = bridgeWivrn;
        updatedWivrn.linuxHostManifest = parseOpenXrRuntimeJson(
            R"({"runtime":{"name":"WiVRn","library_path":"/app/lib/libopenxr_wivrn.so"}})",
            bridgeWivrn.linuxHostManifest.jsonPath);
        const VrHeadsetReport switchedLibrary =
            mergeStaticRefreshWithLive(resolveVrHeadsetStatus(updatedWivrn), bridgeReady, 5000);
        check(switchedLibrary.status == VrStatusKind::HeadsetUnverified && !switchedLibrary.hasLiveResult,
              "changing the native library behind one Proton manifest drops the live result even for the same platform");

        VrProbeInputs bridgeUnverified = bridgeWivrn;
        bridgeUnverified.linuxHostManifest = {};
        bridgeUnverified.liveProbe = {true, true, false, false, false, -51, L"", L"", L""};
        const VrHeadsetReport freshBridge =
            mergeStaticRefreshWithLive(freshMonado, resolveVrHeadsetStatus(bridgeUnverified), 5000);
        check(freshBridge.status == VrStatusKind::HeadsetUnverified && !freshBridge.hasLiveResult,
              "identifying the runtime clears a prior unverified bridge result without verifying the headset");
    }

    // 9. Signed-manifest loader verification + real runOpenXrProbeHelper + out-of-process probe runner.
    {
        // 9a. Timeout kill, stdout parsing, and child XR_RUNTIME_JSON env override/clear.
        const ULONGLONG t0 = GetTickCount64();
        const OpenXrLiveProbe slowRes = runOpenXrProbeSubprocess(
            g_self, L"\"" + g_self + L"\" --test-slow-probe", ChildXrEnvAction::Inherit, L"", 150);
        const ULONGLONG elapsed = GetTickCount64() - t0;
        check(slowRes.attempted && slowRes.timedOut && slowRes.resultCode == -997 && elapsed < 3000,
              "out-of-process live probe kills stalled child on timeout and sets timedOut=true");

        SetEnvironmentVariableW(L"XR_RUNTIME_JSON", L"C:\\Parent\\stale.json");
        const OpenXrLiveProbe setEnvRes = runOpenXrProbeSubprocess(
            g_self, L"\"" + g_self + L"\" --test-ok-probe", ChildXrEnvAction::SetXrRuntimeJson,
            L"C:\\Explicit\\vdxr.json", 3000);
        check(setEnvRes.attempted && setEnvRes.loaderFound && setEnvRes.instanceCreated &&
                  setEnvRes.headsetPresent && setEnvRes.runtimeName == L"SteamVR/OpenXR" &&
                  setEnvRes.runtimeVersion == L"2.8.4" &&
                  setEnvRes.systemName == L"C:\\Explicit\\vdxr.json",
              "out-of-process probe parses stdout and passes SetXrRuntimeJson override to child");

        const OpenXrLiveProbe clearEnvRes = runOpenXrProbeSubprocess(
            g_self, L"\"" + g_self + L"\" --test-ok-probe", ChildXrEnvAction::ClearXrRuntimeJson, L"", 3000);
        SetEnvironmentVariableW(L"XR_RUNTIME_JSON", nullptr);
        check(clearEnvRes.attempted && clearEnvRes.instanceCreated && clearEnvRes.systemName == L"(unset)",
              "out-of-process probe clears inherited XR_RUNTIME_JSON in system mode");

        // Environment block builder sorts strictly by variable name (prefix before prefix(x86)).
        SetEnvironmentVariableW(L"EDUP_SORT_TEST", L"1");
        SetEnvironmentVariableW(L"EDUP_SORT_TEST(x86)", L"2");
        {
            bool envOk = false;
            const std::vector<wchar_t> blk =
                buildChildEnvironment(ChildXrEnvAction::SetXrRuntimeJson, L"C:\\Explicit\\vdxr.json", &envOk);
            int idxPlain = -1;
            int idxX86 = -1;
            bool sorted = envOk && blk.size() >= 2 && blk.back() == L'\0';
            bool sawSetXr = false;
            std::wstring prevName;
            int idx = 0;
            for (size_t pos = 0; pos < blk.size() && blk[pos] != L'\0'; ++idx) {
                const std::wstring entry(&blk[pos]);
                pos += entry.size() + 1;
                const size_t eq = entry.find(L'=', entry[0] == L'=' ? 1 : 0);
                const std::wstring name = eq == std::wstring::npos ? entry : entry.substr(0, eq);
                if (idx > 0 && CompareStringOrdinal(prevName.c_str(), static_cast<int>(prevName.size()), name.c_str(),
                                                    static_cast<int>(name.size()), TRUE) == CSTR_GREATER_THAN) {
                    sorted = false;
                }
                if (_wcsicmp(name.c_str(), L"EDUP_SORT_TEST") == 0) idxPlain = idx;
                if (_wcsicmp(name.c_str(), L"EDUP_SORT_TEST(x86)") == 0) idxX86 = idx;
                if (entry == L"XR_RUNTIME_JSON=C:\\Explicit\\vdxr.json") sawSetXr = true;
                prevName = name;
            }
            check(sorted && sawSetXr && idxPlain >= 0 && idxX86 > idxPlain,
                  "buildChildEnvironment sorts Unicode env block by name only (prefix before prefix(x86))");
        }
        SetEnvironmentVariableW(L"EDUP_SORT_TEST", nullptr);
        SetEnvironmentVariableW(L"EDUP_SORT_TEST(x86)", nullptr);

        // Abnormal child exit (crash before writing marker) surfaces as loaderFound=true, resultCode=-999 -> Error.
        const OpenXrLiveProbe crashRes = runOpenXrProbeSubprocess(
            g_self, L"\"" + g_self + L"\" --test-crash-probe", ChildXrEnvAction::Inherit, L"", 3000);
        VrProbeInputs crashIn;
        crashIn.activeRuntimePath = L"C:\\SteamVR\\steamxr_win64.json";
        crashIn.activeManifest = {true, crashIn.activeRuntimePath, L"SteamVR/OpenXR", L"C:\\SteamVR\\steamxr.dll",
                                  true, true};
        crashIn.runningProcesses = {"vrserver.exe"};
        crashIn.liveProbe = crashRes;
        const VrHeadsetReport crashRep = resolveVrHeadsetStatus(crashIn);
        check(crashRes.attempted && crashRes.loaderFound && crashRes.resultCode == -999 &&
                  crashRep.status == VrStatusKind::Error && crashRep.hasLiveResult && crashRep.openXrResult == -999,
              "abnormal probe child crash reports loaderFound=true and resultCode=-999 as Error");

        // 9b. Real runOpenXrProbeHelper + resolveSignedOpenXrLoader against signed relOpenXr + fake openxr_loader.dll.
        const std::wstring oxrBase = fresh("vr-signed-probe-helper");
        const LauncherRoots oxrRoots = launcherRoots(oxrBase);
        const std::wstring oxrGame = P(oxrBase, L"Game");
        createDirectories(oxrRoots.launcherDir());
        createDirectories(oxrRoots.cacheDir());
        createDirectories(P(oxrRoots.launcherDir(), L"manifests"));
        createDirectories(P(oxrGame, L"Openvr\\win64"));

        // Empty root (no adopted manifest): helper refuses to load anything.
        {
            const std::wstring cmd = L"\"" + g_self + L"\" --test-probe-helper \"" + oxrBase + L"\" \"" +
                                     oxrGame + L"\" " + widenUtf8(g_testKey);
            const OpenXrLiveProbe noMan =
                runOpenXrProbeSubprocess(g_self, cmd, ChildXrEnvAction::Inherit, L"", 3000);
            check(noMan.attempted && !noMan.loaderFound && !noMan.instanceCreated,
                  "runOpenXrProbeHelper loads nothing when no signed manifest is adopted");
        }

        // Adopt signed relOpenXr manifest + copy fake openxr_loader.dll into game dir.
        const Rel relOxr = loadRel("relOpenXr");
        const std::string manifestSha = sha256Bytes(relOxr.manifestBytes.data(), relOxr.manifestBytes.size());
        writeAll(P(P(oxrRoots.launcherDir(), L"manifests"), widenUtf8(manifestSha) + L".json"), relOxr.manifestBytes);
        writeAll(P(P(oxrRoots.launcherDir(), L"manifests"), widenUtf8(manifestSha) + L".sig"), relOxr.sigText);
        {
            LauncherState st;
            st.load(P(oxrRoots.launcherDir(), L"launcher.ini"), nullptr);
            st.setCurrentManifest(manifestSha);
            st.save(nullptr);
        }

        std::string loaderSha;
        for (const ManifestFile& f : relOxr.manifest.files) {
            if (f.id == "openxr_loader") loaderSha = f.sha256;
        }
        const std::wstring fakeLoaderSrc = P(g_fakes, L"openxr_loader.dll");
        const std::wstring gameLoaderDst = P(oxrGame, L"Openvr\\win64\\openxr_loader.dll");
        check(!loaderSha.empty() && exists(fakeLoaderSrc), "relOpenXr fixture provides signed fake openxr_loader.dll");

        // Tampered DLL (and directory at the loader path) in gameDir with empty cache are refused.
        writeAll(gameLoaderDst, "tampered-not-signed");
        {
            std::wstring gotPath;
            std::string gotSha;
            check(!resolveSignedOpenXrLoader(oxrRoots, oxrGame, g_testKeys, &gotPath, &gotSha),
                  "resolveSignedOpenXrLoader refuses tampered openxr_loader.dll in game dir");
        }
        DeleteFileW(gameLoaderDst.c_str());
        CreateDirectoryW(gameLoaderDst.c_str(), nullptr);
        {
            std::wstring gotPath;
            std::string gotSha;
            check(!resolveSignedOpenXrLoader(oxrRoots, oxrGame, g_testKeys, &gotPath, &gotSha),
                  "resolveSignedOpenXrLoader refuses a directory at openxr_loader.dll");
        }
        RemoveDirectoryW(gameLoaderDst.c_str());

        // Put genuine signed fake loader into gameDir; wrong signing key still refuses it.
        const std::string fakeLoaderBytes = readAll(fakeLoaderSrc);
        writeAll(gameLoaderDst, fakeLoaderBytes);
        {
            const char* wrongKeys[2] = {g_otherKey.c_str(), nullptr};
            std::wstring gotPath;
            std::string gotSha;
            check(!resolveSignedOpenXrLoader(oxrRoots, oxrGame, wrongKeys, &gotPath, &gotSha),
                  "resolveSignedOpenXrLoader refuses manifest signed by an untrusted key");
            check(resolveSignedOpenXrLoader(oxrRoots, oxrGame, g_testKeys, &gotPath, &gotSha) &&
                      gotPath == gameLoaderDst && gotSha == loaderSha,
                  "resolveSignedOpenXrLoader accepts verified openxr_loader.dll in game dir");
        }

        // Drive runOpenXrProbeHelper end-to-end via subprocess with the real signed fake loader!
        {
            const std::wstring cmd = L"\"" + g_self + L"\" --test-probe-helper \"" + oxrBase + L"\" \"" +
                                     oxrGame + L"\" " + widenUtf8(g_testKey);
            SetEnvironmentVariableW(L"EDUP_FAKE_OPENXR_MODE", L"ready");
            SetEnvironmentVariableW(L"EDUP_FAKE_OPENXR_RUNTIME", L"Monado(XRT) 25.0.0");
            SetEnvironmentVariableW(L"EDUP_FAKE_OPENXR_SYSTEM", L"Oculus Quest 3");
            const OpenXrLiveProbe okRes = runOpenXrProbeSubprocess(
                g_self, cmd, ChildXrEnvAction::SetXrRuntimeJson, L"C:\\Test\\wivrn.json", 3000);
            check(okRes.attempted && okRes.loaderFound && okRes.instanceCreated && okRes.headsetPresent &&
                      okRes.resultCode == 0 && okRes.runtimeName == L"Monado(XRT) 25.0.0" &&
                      okRes.runtimeVersion == L"2.8.4" && okRes.systemName == L"Oculus Quest 3",
                  "runOpenXrProbeHelper loads signed openxr_loader.dll and queries runtime/system properties");

            // The same signed loader is refused when the launcher is explicitly elevated.
            const OpenXrLiveProbe elevatedRes = runOpenXrProbeSubprocess(
                g_self, cmd + L" elevated", ChildXrEnvAction::Inherit, L"", 3000);
            check(elevatedRes.attempted && !elevatedRes.loaderFound && !elevatedRes.instanceCreated,
                  "runOpenXrProbeHelper loads nothing in an explicitly elevated launcher");

            // Standby (-35) and InstanceLost (-13) through real runOpenXrProbeHelper.
            SetEnvironmentVariableW(L"EDUP_FAKE_OPENXR_MODE", L"standby");
            const OpenXrLiveProbe standbyRes =
                runOpenXrProbeSubprocess(g_self, cmd, ChildXrEnvAction::Inherit, L"", 3000);
            check(standbyRes.loaderFound && standbyRes.instanceCreated && !standbyRes.headsetPresent &&
                      standbyRes.resultCode == -35,
                  "runOpenXrProbeHelper reports XR_ERROR_FORM_FACTOR_UNAVAILABLE (-35) as standby");

            SetEnvironmentVariableW(L"EDUP_FAKE_OPENXR_MODE", L"instance_lost");
            const OpenXrLiveProbe lostRes =
                runOpenXrProbeSubprocess(g_self, cmd, ChildXrEnvAction::Inherit, L"", 3000);
            check(lostRes.loaderFound && !lostRes.instanceCreated && !lostRes.headsetPresent &&
                      lostRes.resultCode == -13,
                  "runOpenXrProbeHelper reports XR_ERROR_INSTANCE_LOST (-13)");

            // Cache fallback: tamper gameDir copy, populate payload cache -> helper falls back to verified cache copy.
            writeAll(gameLoaderDst, "tampered-copy");
            const PayloadCache oxrCache(oxrRoots.cacheDir());
            writeAll(oxrCache.pathFor(loaderSha), fakeLoaderBytes);
            SetEnvironmentVariableW(L"EDUP_FAKE_OPENXR_MODE", L"ready");
            SetEnvironmentVariableW(L"EDUP_FAKE_OPENXR_RUNTIME", L"SteamVR/OpenXR");
            SetEnvironmentVariableW(L"EDUP_FAKE_OPENXR_SYSTEM", L"");
            const OpenXrLiveProbe cacheRes = runOpenXrProbeSubprocess(
                g_self, cmd, ChildXrEnvAction::SetXrRuntimeJson, L"C:\\Explicit\\rt.json", 3000);
            check(cacheRes.loaderFound && cacheRes.instanceCreated && cacheRes.headsetPresent &&
                      cacheRes.systemName == L"C:\\Explicit\\rt.json",
                  "runOpenXrProbeHelper falls back to signed payload cache when gameDir loader is tampered");

            // When both payload cache and gameDir hold valid signed copies, prefer user-private payload cache.
            writeAll(gameLoaderDst, fakeLoaderBytes);
            {
                std::wstring gotPath;
                std::string gotSha;
                check(resolveSignedOpenXrLoader(oxrRoots, oxrGame, g_testKeys, &gotPath, &gotSha) &&
                          gotPath == oxrCache.pathFor(loaderSha) && gotSha == loaderSha,
                      "resolveSignedOpenXrLoader prefers verified payload cache over shared gameDir copy");
            }

            // Under Wine/Proton, runOpenXrProbeHelper clears a POSIX XR_RUNTIME_JSON (starting with '/')
            // from the Win32 PEB in-process so Windows openxr_loader.dll falls back to wineopenxr64.json.
            const OpenXrLiveProbe posixEnvRes = runOpenXrProbeSubprocess(
                g_self, cmd, ChildXrEnvAction::SetXrRuntimeJson, L"/usr/share/openxr/1/openxr_wivrn.json", 3000);
            const std::wstring expectedPosixSys =
                runningUnderWine() ? L"Oculus Quest 3" : L"/usr/share/openxr/1/openxr_wivrn.json";
            check(posixEnvRes.loaderFound && posixEnvRes.instanceCreated && posixEnvRes.headsetPresent &&
                      posixEnvRes.systemName == expectedPosixSys,
                  "runOpenXrProbeHelper clears POSIX XR_RUNTIME_JSON from Win32 PEB under Wine");

            // Wrong signing key through subprocess refuses to load DLL.
            const std::wstring badCmd = L"\"" + g_self + L"\" --test-probe-helper \"" + oxrBase + L"\" \"" +
                                        oxrGame + L"\" " + widenUtf8(g_otherKey);
            const OpenXrLiveProbe badKeyRes =
                runOpenXrProbeSubprocess(g_self, badCmd, ChildXrEnvAction::Inherit, L"", 3000);
            check(badKeyRes.attempted && !badKeyRes.loaderFound && !badKeyRes.instanceCreated,
                  "runOpenXrProbeHelper refuses to load DLL when manifest signature fails verification");

            // Missing subprocess executable returns loaderFound=false (not misattributed to runtime Error).
            const OpenXrLiveProbe badSpawn = runOpenXrProbeSubprocess(
                P(oxrBase, L"nonexistent-probe.exe"), L"\"nonexistent-probe.exe\" --probe-openxr",
                ChildXrEnvAction::Inherit, L"", 1000);
            check(badSpawn.attempted && !badSpawn.loaderFound && badSpawn.resultCode == -998,
                  "subprocess spawn failure leaves loaderFound=false with resultCode=-998");

            // Pre-signaled cancelEvent aborts probe immediately with attempted=false.
            HANDLE cancelEv = CreateEventW(nullptr, TRUE, TRUE, nullptr);
            const OpenXrLiveProbe cancelledRes = runOpenXrProbeSubprocess(
                g_self, L"\"" + g_self + L"\" --test-slow-probe", ChildXrEnvAction::Inherit, L"", 3000, cancelEv);
            CloseHandle(cancelEv);
            check(!cancelledRes.attempted && !cancelledRes.timedOut,
                  "signaled cancelEvent stops live probe child promptly with attempted=false");

            SetEnvironmentVariableW(L"EDUP_FAKE_OPENXR_MODE", nullptr);
            SetEnvironmentVariableW(L"EDUP_FAKE_OPENXR_RUNTIME", nullptr);
            SetEnvironmentVariableW(L"EDUP_FAKE_OPENXR_SYSTEM", nullptr);
        }
    }

    // 10. Play VR pre-flight guard (warns ONLY on NoRuntime, MissingRuntimeFile, MissingRuntimeLibrary),
    //     OpenComposite non-warning info, post-guard ordering, and log bundle in-memory zip entry.
    {
        VrProbeInputs readyIn;
        readyIn.runtimeSource = EffectiveRuntimeSource::Registry;
        readyIn.activeRuntimePath = L"C:\\SteamVR\\steamxr_win64.json";
        readyIn.activeManifest = {true, readyIn.activeRuntimePath, L"SteamVR/OpenXR", L"C:\\SteamVR\\steamxr.dll",
                                  true, true};
        readyIn.runningProcesses = {"vrserver.exe", "notepad.exe", "secret_app.exe"};
        readyIn.liveProbe = {true, true, false, true, true, 0, L"SteamVR/OpenXR", L"2.8.4", L"IndexHMD"};
        const VrHeadsetReport ready = resolveVrHeadsetStatus(readyIn);
        check(evaluateVrLaunchPreflight(ready) == VrPreflightWarning::None,
              "Ready state triggers no Play VR pre-flight warning");
        const std::string snap = formatVrEnvironmentSnapshot(ready);
        check(snap.find("status: ready") != std::string::npos &&
                  snap.find("headset: Valve Index") != std::string::npos &&
                  snap.find("running_vr_services: vrserver.exe") != std::string::npos &&
                  snap.find("secret_app.exe") == std::string::npos &&
                  snap.find("notepad.exe") == std::string::npos,
              "VR environment snapshot captures VR services only and never leaks arbitrary processes");

        VrProbeInputs offIn;
        offIn.runtimeSource = EffectiveRuntimeSource::Registry;
        offIn.activeRuntimePath = L"C:\\SteamVR\\steamxr_win64.json";
        offIn.activeManifest = {true, offIn.activeRuntimePath, L"SteamVR/OpenXR", L"C:\\SteamVR\\steamxr.dll",
                                true, true};
        check(evaluateVrLaunchPreflight(resolveVrHeadsetStatus(offIn)) == VrPreflightWarning::None,
              "normal RuntimeInactive (SteamVR not started yet) does not block or warn Play VR");

        // Runtime mismatch is shown in the card but does NOT trigger a Play VR pre-flight popup.
        VrProbeInputs mismatchIn = offIn;
        mismatchIn.runningProcesses = {"ovrserver_x64.exe"};
        const VrHeadsetReport mismatch = resolveVrHeadsetStatus(mismatchIn);
        check(mismatch.runtimeMismatch && evaluateVrLaunchPreflight(mismatch) == VrPreflightWarning::None,
              "runtime mismatch shows in card without triggering Play VR pre-flight warning");

        // OpenComposite path as OpenXR JSON is NOT treated as an OpenComposite OpenXR runtime.
        check(classifyVrPlatform(L"C:\\OpenComposite\\opencomposite.json") == VrPlatform::Custom,
              "OpenComposite/XRizer paths are not misclassified as an OpenXR active runtime");

        // OpenComposite openvr_api.dll in Elite's folder is informational only (no pre-flight warning).
        VrProbeInputs ocShimIn = readyIn;
        ocShimIn.openVrShimIsOpenComposite = true;
        const VrHeadsetReport ocShim = resolveVrHeadsetStatus(ocShimIn);
        check(ocShim.openCompositeInstalled && evaluateVrLaunchPreflight(ocShim) == VrPreflightWarning::None,
              "OpenComposite openvr_api.dll is recorded in report without triggering Play VR pre-flight warning");

        // The 3 allowed pre-flight warnings: NoRuntime, MissingRuntimeFile, MissingRuntimeLibrary.
        VrProbeInputs noneIn;
        check(evaluateVrLaunchPreflight(resolveVrHeadsetStatus(noneIn)) == VrPreflightWarning::NoRuntime,
              "missing OpenXR runtime triggers NoRuntime pre-flight warning");

        VrProbeInputs missingFileIn;
        missingFileIn.activeRuntimePath = L"C:\\Gone\\vdxr.json";
        missingFileIn.activeManifest.jsonExists = false;
        check(evaluateVrLaunchPreflight(resolveVrHeadsetStatus(missingFileIn)) == VrPreflightWarning::MissingRuntimeFile,
              "missing OpenXR runtime JSON triggers MissingRuntimeFile pre-flight warning");

        VrProbeInputs missingLibIn = offIn;
        missingLibIn.activeManifest.libraryExists = false;
        const VrHeadsetReport missingLib = resolveVrHeadsetStatus(missingLibIn);
        check(missingLib.status == VrStatusKind::Error && missingLib.activeLibraryMissingFile &&
                  evaluateVrLaunchPreflight(missingLib) == VrPreflightWarning::MissingRuntimeLibrary,
              "missing OpenXR runtime library triggers MissingRuntimeLibrary pre-flight warning");

        // Live probe errors and timeouts resolve to Error in card, but do NOT trigger Play VR pre-flight popup.
        VrProbeInputs errIn = readyIn;
        errIn.liveProbe = {true, true, false, true, false, -2, L"SteamVR/OpenXR", L"2.8.4", L""};
        const VrHeadsetReport errRep = resolveVrHeadsetStatus(errIn);
        check(errRep.status == VrStatusKind::Error && evaluateVrLaunchPreflight(errRep) == VrPreflightWarning::None,
              "xrGetSystem XR_ERROR_INITIALIZATION_FAILED resolves to Error in card without Play VR pre-flight popup");

        VrProbeInputs toIn = readyIn;
        toIn.liveProbe = {true, true, true, false, false, -997, L"", L"", L""};
        const VrHeadsetReport timedOut = resolveVrHeadsetStatus(toIn);
        check(timedOut.status == VrStatusKind::Error && timedOut.liveProbeTimedOut &&
                  evaluateVrLaunchPreflight(timedOut) == VrPreflightWarning::None &&
                  formatVrEnvironmentSnapshot(timedOut).find("live_probe_timeout: yes") != std::string::npos,
              "timed-out OpenXR probe resolves to Error with live_probe_timeout in snapshot and no pre-flight popup");

        // Pre-flight callback in LauncherSession::beginPlay:
        //  (a) runs AFTER elevation guard;
        //  (b) returning false (user answered No) stops a valid non-elevated launch;
        //  (c) returning true (user answered Yes) proceeds with the launch.
        {
            const std::wstring baseP = fresh("vr-preflight-order");
            SessionEnv envP;
            envP.roots = launcherRoots(baseP);
            envP.post = [](std::function<void()> fn) { fn(); };
            LauncherSession sess(envP);
            int confirmCalls = 0;
            RouteOps noopOps;
            sess.beginPlay(L"Steam", P(baseP, L"Game"), true, /*elevated=*/true, noopOps, WatchNames(),
                           WatchTiming(), [&]() {
                               ++confirmCalls;
                               return false;
                           });
            check(confirmCalls == 0 && !sess.playing() && !sess.playLine().empty(),
                  "beginPlay elevation guard refuses before invoking VR pre-flight confirmation");

            DirectRig noRig("vr-preflight-no", std::string());
            WatchNames names;
            names.game = kFakeGame;
            names.edlaunch = kFakeEd;
            WatchTiming timing;
            timing.pollMs = 40;
            timing.startupWaitMs = 200;
            timing.closeWaitMs = 100;
            int noCalls = 0;
            int prepared = 0;
            noRig.session->beginPlay(L"Steam", noRig.game.product, true, /*elevated=*/false, noRig.rec.ops(),
                                     names, timing, [&]() {
                                         ++noCalls;
                                         return false;
                                     }, [&](std::string*, std::function<void(bool)>*) {
                                         ++prepared;
                                         return true;
                                     });
            check(noCalls == 1 && !noRig.session->playing() && noRig.rec.uris.empty() && noRig.rec.spawns.empty() &&
                      noRig.started.empty() && noRig.http.requests.empty() && prepared == 0,
                  "declining VR pre-flight leaves settings untouched and starts nothing");

            noRig.session->beginPlay(L"Steam", noRig.game.product, true, false, noRig.rec.ops(), names, timing, {},
                                    [&](std::string* error, std::function<void(bool)>*) {
                                        ++prepared;
                                        *error = "The selected preset is unreadable.";
                                        return false;
                                    });
            check(prepared == 1 && noRig.session->playLine() == "The selected preset is unreadable." &&
                      !noRig.session->playing() && noRig.rec.uris.empty() && noRig.rec.spawns.empty(),
                  "a failed preset activation reports the error and starts nothing");

            int yesCalls = 0;
            noRig.session->beginPlay(L"Steam", noRig.game.product, true, /*elevated=*/false, noRig.rec.ops(),
                                     names, timing, [&]() {
                                         ++yesCalls;
                                         return true;
                                     });
            check(noRig.ui.pump([&]() { return !noRig.session->playing(); }) && yesCalls == 1 &&
                      noRig.rec.uris.size() == 1,
                  "answering Yes in VR pre-flight prompt proceeds with launch");
        }

        // Log bundle zip with in-memory vr-environment.txt entry: verify archive integrity, entry presence, and exact bytes.
        {
            const std::wstring zBase = fresh("vr-zip-memory-entry");
            const std::wstring zGame = P(zBase, L"Game");
            const std::wstring zOut = P(zBase, L"out");
            createDirectories(zGame);
            createDirectories(zOut);
            writeAll(P(zGame, L"EliteDangerous64.exe"), "x");
            writeAll(P(zGame, L"edup_logs\\edvr_vr_20261123_120000.log"), "LOG-LINE\n");
            const DumpSearch noDumps{P(zBase, L"nd1"), P(zBase, L"nd2")};
            std::vector<MemoryBundleEntry> extras;
            extras.push_back({L"vr-environment.txt", snap});
            const LogBundle bundle = collectLogs(zGame, zOut, &noDumps, &extras);
            check(bundle.ok && exists(bundle.zipPath),
                  "collectLogs with in-memory vr-environment.txt writes zip: " + bundle.error);
            ZipReader zr;
            std::string zerr;
            std::vector<unsigned char> extracted;
            check(zr.openFile(bundle.zipPath, &zerr) && zr.has("vr-environment.txt") &&
                      zr.extract("vr-environment.txt", snap.size(), &extracted, &zerr) &&
                      std::string(extracted.begin(), extracted.end()) == snap,
                  "collectLogs zip contains valid CRC-verified vr-environment.txt matching snapshot bytes: " + zerr);

            // collectLogs succeeds with ONLY extraEntries when no disk logs exist yet, and deduplicates names.
            const std::wstring zEmptyGame = P(zBase, L"EmptyGame");
            const std::wstring zEmptyOut = P(zBase, L"empty-out");
            createDirectories(zEmptyGame);
            createDirectories(zEmptyOut);
            writeAll(P(zEmptyGame, L"EliteDangerous64.exe"), "x");
            std::vector<MemoryBundleEntry> dupExtras;
            dupExtras.push_back({L"vr-environment.txt", snap});
            dupExtras.push_back({L"VR-ENVIRONMENT.TXT", "duplicate-ignored"});
            const LogBundle emptyBundle = collectLogs(zEmptyGame, zEmptyOut, &noDumps, &dupExtras);
            check(emptyBundle.ok && emptyBundle.included.size() == 1 &&
                      emptyBundle.included[0] == L"vr-environment.txt",
                  "collectLogs packages extraEntries even with zero disk logs and deduplicates duplicate names: " +
                      emptyBundle.error);

            // CLI --collect-logs --dry-run exits 0 and writes nothing to disk.
            AppArgs cliArgs;
            cliArgs.action = AppArgs::Act::CollectLogs;
            cliArgs.dir = zEmptyGame;
            cliArgs.dryRun = true;
            cliArgs.dataRoot = P(zBase, L"cli-data");
            check(runConsole(cliArgs) == 0 && !exists(P(zBase, L"cli-data")),
                  "CLI --collect-logs --dry-run succeeds and writes nothing");
        }

        // User path redaction for public support ZIP (Windows, Linux, immutable Linux, Wine drive_c, UNC, WSL, NT).
        check(redactUserPath(L"C:\\Users\\Alice\\AppData\\Local\\vdxr.json") ==
                  L"C:\\Users\\<user>\\AppData\\Local\\vdxr.json",
              "Windows user profile path segment is redacted");
        check(redactUserPath(L"C:\\Users\\\\Alice\\AppData\\Local\\vdxr.json") ==
                  L"C:\\Users\\\\<user>\\AppData\\Local\\vdxr.json",
              "Windows user profile path with doubled separator is redacted");
        check(redactUserPath(L"C:/Users\\Alice/AppData/Local/vdxr.json") ==
                  L"C:/Users\\<user>/AppData/Local/vdxr.json",
              "Windows user profile path with mixed separators is redacted");
        check(redactUserPath(L"/home/bob/.config/openxr/1/active_runtime.json") ==
                  L"/home/<user>/.config/openxr/1/active_runtime.json",
              "Linux home path segment is redacted");
        check(redactUserPath(L"Z:\\home\\bob\\.config\\openxr\\1\\active_runtime.json") ==
                  L"Z:\\home\\<user>\\.config\\openxr\\1\\active_runtime.json",
              "Wine Z:\\home\\<user> path segment is redacted");
        check(redactUserPath(L"Z:\\var\\home\\deck\\.config\\openxr\\1\\active_runtime.json") ==
                  L"Z:\\var\\home\\<user>\\.config\\openxr\\1\\active_runtime.json",
              "immutable Linux Z:\\var\\home\\<user> path segment is redacted");
        check(redactUserPath(L"Z:\\home\\alice\\.wine\\drive_c\\users\\alice\\AppData\\Local\\rt.json") ==
                  L"Z:\\home\\<user>\\.wine\\drive_c\\users\\<user>\\AppData\\Local\\rt.json",
              "Wine prefix path redacts both Linux home and drive_c\\users username occurrences");
        check(redactUserPath(L"Z:\\mnt\\games\\pfx\\drive_c\\users\\alice\\AppData\\Local\\rt.json") ==
                  L"Z:\\mnt\\games\\pfx\\drive_c\\users\\<user>\\AppData\\Local\\rt.json",
              "Wine prefix outside /home still redacts drive_c\\users username");
        check(redactUserPath(L"\\\\server\\Users\\Alice\\rt.json") == L"\\\\server\\Users\\<user>\\rt.json" &&
                  redactUserPath(L"\\\\?\\UNC\\server\\Users\\Alice\\rt.json") ==
                      L"\\\\?\\UNC\\server\\Users\\<user>\\rt.json",
              "UNC and extended-UNC Users paths redact username");
        check(redactUserPath(L"\\\\wsl.localhost\\Ubuntu\\home\\alice\\.config\\rt.json") ==
                  L"\\\\wsl.localhost\\Ubuntu\\home\\<user>\\.config\\rt.json",
              "WSL home path redacts username");
        check(redactUserPath(L"\\??\\Z:\\home\\alice\\.config\\rt.json") ==
                  L"\\??\\Z:\\home\\<user>\\.config\\rt.json",
              "NT object path \\??\\Z:\\home\\<user> redacts username");
        check(redactUserPath(L"D:\\Games\\Home\\Elite\\rt.json") == L"D:\\Games\\Home\\Elite\\rt.json",
              "non-profile Home subdirectory is not falsely redacted");
        VrProbeInputs piiIn = readyIn;
        piiIn.activeRuntimePath = L"C:\\Users\\Alice\\AppData\\Local\\OpenXR\\vdxr.json";
        piiIn.activeManifest.libraryPath = L"C:\\Users\\Alice\\AppData\\Local\\OpenXR\\vdxr.dll";
        piiIn.availableRuntimePaths = {L"/home/bob/.local/share/openxr/wivrn.json"};
        const std::string redactedSnap = formatVrEnvironmentSnapshot(resolveVrHeadsetStatus(piiIn));
        check(redactedSnap.find("Alice") == std::string::npos && redactedSnap.find("bob") == std::string::npos &&
                  redactedSnap.find("<user>") != std::string::npos,
              "VR environment snapshot redacts usernames from all runtime paths");
    }
}

}  // namespace

void testEdhm2dMigoto() {
    section("edhm 2dmigoto");
    // 1. LauncherState persistence: default off, round-trips on/off.
    {
        const std::wstring base = fresh("edhm-state");
        const std::wstring ini = P(P(base, L"launcher"), L"launcher.ini");
        createDirectories(P(base, L"launcher"));
        LauncherState st;
        std::string err;
        check(st.load(ini, &err) && !st.edhm2dMigoto(), "edhm_2dmigoto defaults to off");
        st.setEdhm2dMigoto(true);
        check(st.save(&err), "saves edhm_2dmigoto=on: " + err);
        LauncherState again;
        check(again.load(ini, &err) && again.edhm2dMigoto(), "reloads edhm_2dmigoto=on");
        again.setEdhm2dMigoto(false);
        check(again.save(&err), "saves edhm_2dmigoto=off");
        LauncherState off;
        check(off.load(ini, &err) && !off.edhm2dMigoto(), "reloads edhm_2dmigoto=off");
    }

    // 2. LauncherSession confirmation gate, persistence, and warning state.
    {
        const std::wstring base = fresh("edhm-session");
        ScriptedHttp http;
        Ui ui;
        const std::wstring self = P(base, L"self.exe");
        writeAll(self, "the running launcher");
        LauncherSession session(envFor(&ui, &http, base, true, self));
        check(!session.edhm2dMigoto(), "session starts with edhm2dMigoto off");
        int prompts = 0;
        check(!session.setEdhm2dMigoto(true, [&]() { ++prompts; return false; }),
              "declining confirmation leaves edhm2dMigoto off");
        check(prompts == 1 && !session.edhm2dMigoto(), "prompt ran once and setting stayed off");
        check(!session.setEdhm2dMigoto(true, nullptr), "null confirmation cannot turn edhm2dMigoto on");
        session.setEdhmWarning(kEdhmInterferenceWarning);
        check(session.edhmWarning() == kEdhmInterferenceWarning, "antivirus warning is stored");
        check(session.setEdhm2dMigoto(true, [&]() { ++prompts; return true; }),
              "accepting confirmation turns edhm2dMigoto on");
        check(prompts == 2 && session.edhm2dMigoto() && session.edhmWarning().empty(),
              "turning on persists and clears any stale warning");
        // Reload in a fresh session to confirm persistence.
        LauncherSession reloaded(envFor(&ui, &http, base, true, self));
        check(reloaded.edhm2dMigoto(), "reloaded session remembers edhm2dMigoto=on");
        check(!reloaded.setEdhm2dMigoto(false, nullptr) && !reloaded.edhm2dMigoto(),
              "turning off needs no confirmation and persists off");
    }

    // 3. PlanFile carries edhm_2dmigoto cleanly (omitted when false, 1 when true, invalid rejected).
    {
        const std::wstring base = fresh("edhm-planfile");
        createDirectories(base);
        PlanFile p;
        p.action = "install";
        p.dir = L"C:\\Games\\Elite";
        p.source = L"Steam";
        p.scope = "both";
        p.manifestSha = std::string(64, 'a');
        p.edhm2dMigoto = true;
        std::string err;
        const std::wstring path = P(base, L"plan.txt");
        check(writePlanFile(path, p, &err), "writePlanFile with edhm_2dmigoto=1: " + err);
        PlanFile loaded;
        check(readPlanFile(path, &loaded, &err) && loaded.edhm2dMigoto, "readPlanFile reads edhm_2dmigoto=1: " + err);
        p.edhm2dMigoto = false;
        check(writePlanFile(path, p, &err) && readPlanFile(path, &loaded, &err) && !loaded.edhm2dMigoto,
              "edhm_2dmigoto=0 round-trips cleanly");
        writeAll(path, readAll(path) + "edhm_2dmigoto=maybe\n");
        check(!readPlanFile(path, &loaded, &err), "bad edhm_2dmigoto value in plan file is refused");
    }

    // 4. Schema-3 --payload folder carrying opt_in d3d11_edhm.dll + notices parses and loads.
    {
        const std::wstring dir = fresh("edhm-payload");
        writeAll(P(dir, L"d3d11.dll"), "gfx");
        writeAll(P(dir, L"edup.ini"), "[fix]\n");
        writeAll(P(dir, L"edhm_2dmigoto\\d3d11_edhm.dll"), "2dmigoto-dll");
        writeAll(P(dir, L"edhm_2dmigoto\\EDHM-2DMIGOTO-LICENSE.txt"), "GPLv3");
        writeAll(P(dir, L"edhm_2dmigoto\\EDHM-2DMIGOTO-THIRD-PARTY.txt"), "PCRE2+DirectXTK");
        auto fileJson = [&](const std::string& id, const std::string& path, const std::string& targetPath,
                            const std::string& when, const std::string& existing, const std::string& bytes) {
            return std::string("{\"id\":\"") + id + "\",\"asset\":\"core.zip\",\"path\":\"" + path +
                   "\",\"sha256\":\"" + sha(bytes) + "\",\"size\":" + std::to_string(bytes.size()) +
                   ",\"target\":{\"root\":\"game\",\"path\":\"" + targetPath + "\"},\"when\":" + when +
                   ",\"existing\":\"" + existing + "\"}";
        };
        const std::string m =
            std::string("{\"schema\":3,\"version\":\"1.0.0\",\"build\":\"v1.0.0\",\"tag\":\"v1.0.0\",\"issued\":1794000000,") +
            "\"assets\":[{\"name\":\"core.zip\",\"sha256\":\"" + std::string(64, '0') + "\",\"size\":1}]," +
            "\"files\":[" +
            fileJson("graphics", "d3d11.dll", "d3d11.dll", "{\"profile\":[\"vr\",\"flat\"]}", "chain", "gfx") + "," +
            fileJson("settings_vr", "edup.ini", "edvr.ini", "{\"profile\":[\"vr\"]}", "settings", "[fix]\n") + "," +
            fileJson("edhm_2dmigoto", "edhm_2dmigoto/d3d11_edhm.dll", "d3d11_edhm.dll",
                     "{\"option\":\"edhm_2dmigoto\"}", "opt_in", "2dmigoto-dll") + "," +
            fileJson("edhm_2dmigoto_license", "edhm_2dmigoto/EDHM-2DMIGOTO-LICENSE.txt", "EDHM-2DMIGOTO-LICENSE.txt",
                     "{\"option\":\"edhm_2dmigoto\"}", "owned", "GPLv3") + "," +
            fileJson("edhm_2dmigoto_third_party", "edhm_2dmigoto/EDHM-2DMIGOTO-THIRD-PARTY.txt",
                     "EDHM-2DMIGOTO-THIRD-PARTY.txt", "{\"option\":\"edhm_2dmigoto\"}", "owned", "PCRE2+DirectXTK") +
            "]}";
        writeAll(P(dir, L"ed-up-manifest-v3.json"), m);
        Manifest mf;
        std::vector<PayloadFile> files;
        std::string err;
        check(listPayloadFolder(dir, &mf, &files, &err) && files.size() == 5,
              "schema-3 payload folder with edhm_2dmigoto opt_in parses and lists all 5 files: " + err);
    }

    // 5. Updater fallback: a release offering only ed-up-manifest-v2.json (schema 2) is still accepted.
    {
        const Rel a = loadRel("relA");
        // Verify loadVerifiedManifest accepts a signed schema-2 release via v2 asset fallback by
        // reading a schema-2 shape fixture signed by the test key.
        std::string v2Json, v2Sig;
        WIN32_FIND_DATAW fd{};
        HANDLE h = FindFirstFileW(P(P(g_fixtures, L"shapes"), L"*-schema-2.json").c_str(), &fd);
        if (h != INVALID_HANDLE_VALUE) {
            const std::wstring stem = std::wstring(fd.cFileName).substr(0, std::wcslen(fd.cFileName) - 5);
            v2Json = readAll(P(P(g_fixtures, L"shapes"), stem + L".json"));
            v2Sig = readAll(P(P(g_fixtures, L"shapes"), stem + L".sig"));
            FindClose(h);
        }
        check(!v2Json.empty() && !v2Sig.empty(), "found signed schema-2 fixture");
        if (!v2Json.empty()) {
            ScriptedHttp http;
            const std::string relJson =
                std::string("{\"url\":\"https://api.example.invalid/x\",\"tag_name\":\"v1.0.0\",\"draft\":false,\"prerelease\":false,\"assets\":[") +
                "{\"name\":\"ed-up-manifest-v2.json\",\"browser_download_url\":\"https://dl.example.invalid/v2/ed-up-manifest-v2.json\",\"size\":" +
                std::to_string(v2Json.size()) + ",\"digest\":\"sha256:" + sha(v2Json) + "\"}," +
                "{\"name\":\"ed-up-manifest-v2.json.sig\",\"browser_download_url\":\"https://dl.example.invalid/v2/ed-up-manifest-v2.json.sig\",\"size\":" +
                std::to_string(v2Sig.size()) + ",\"digest\":\"sha256:" + sha(v2Sig) + "\"}" +
                "]}";
            http.replies[latestUrl()] = ok(relJson);
            http.replies["https://dl.example.invalid/v2/ed-up-manifest-v2.json"] = ok(v2Json);
            http.replies["https://dl.example.invalid/v2/ed-up-manifest-v2.json.sig"] = ok(v2Sig);
            Updater up(http, settingsFor(fresh("up-v2-fallback")));
            const UpdateCheck c = up.check();
            check(c.outcome == UpdateOutcome::Available && c.signatureVerified && c.tag == "v1.0.0",
                  "updater falls back to signed ed-up-manifest-v2.json for pre-v3 releases: " + c.message);
        }
        (void)a;
    }

    // 6. End-to-end elevated applyPlanFile with signed schema-3 release carrying edhm_2dmigoto:
    //    opted-out adoption skips ed-up-edhm-*.zip completely; opting in fetches it on demand;
    //    opt-in backs up standard d3d11_edhm.dll & installs 2DMigoto + notices;
    //    opt-out restores original standard d3d11_edhm.dll; AV-missing fallback restores it too.
    {
        const Rel rel = loadRel("relEdhm");
        const std::wstring base = fresh("edhm-elev-e2e");
        const LauncherRoots roots = launcherRoots(base);
        ScriptedHttp http;
        http.replies[latestUrl()] = ok(releaseJson(rel), "\"etag-edhm\"");
        serveRelease(&http, rel);
        Updater up(http, settingsFor(base));
        std::string err;

        // With edhm_2dmigoto off (default), adoption skips the opt-in ed-up-edhm zip completely.
        {
            const UpdateCheck cOff = up.check();
            check(cOff.outcome == UpdateOutcome::Available && adopt(&up, cOff, &err),
                  "opted-out adoption of schema-3 release succeeds without opt-in EDHM zip: " + err);
            bool fetchedEdhmZip = false;
            for (const HttpRequest& req : http.requests) {
                if (contains(req.url, "ed-up-edhm")) fetchedEdhmZip = true;
            }
            check(!fetchedEdhmZip, "opted-out adoption never downloads ed-up-edhm-*.zip");
            Manifest mOff;
            std::vector<PayloadFile> filesOff;
            check(up.loadCurrentManifest(&mOff, &filesOff, &err),
                  "opted-out loadCurrentManifest succeeds with core files only: " + err);
            bool loadedEdhm = false;
            for (const PayloadFile& pf : filesOff) if (pf.id == "edhm_2dmigoto") loadedEdhm = true;
            check(!loadedEdhm, "opted-out payload does not contain edhm_2dmigoto");
            const UpdateCheck cUpToDate = up.check();
            check(cUpToDate.outcome == UpdateOutcome::UpToDate,
                  "opted-out user stays UpToDate without downloading opt-in EDHM asset");
            check(readAll(P(roots.launcherDir(), L"launcher.ini")).find("edhm_optin_failed_manifest") == std::string::npos,
                  "opted-out adoption does not write an empty edhm_optin_failed_manifest line into launcher.ini");
        }

        // Turning edhm_2dmigoto on makes the updater offer the release and fetch ed-up-edhm-*.zip on demand.
        {
            LauncherState st;
            st.load(P(roots.launcherDir(), L"launcher.ini"), nullptr);
            st.setEdhm2dMigoto(true);
            check(st.save(&err), "saves edhm_2dmigoto=on before opting in: " + err);
            const UpdateCheck cOn = up.check();
            check(cOn.outcome == UpdateOutcome::Available && adopt(&up, cOn, &err),
                  "opting in fetches ed-up-edhm-*.zip on demand: " + err);
            bool fetchedEdhmZip = false;
            for (const HttpRequest& req : http.requests) {
                if (contains(req.url, "ed-up-edhm")) fetchedEdhmZip = true;
            }
            check(fetchedEdhmZip, "opted-in adoption downloads ed-up-edhm-*.zip");
        }
        const std::wstring game = fakeGameFolder("edhm-elev-game");
        // Valid minimal x64 PE (no EDVR exports -> probeDll classifies it as Foreign).
        std::string stdEdhm(512, '\0');
        stdEdhm[0] = 'M'; stdEdhm[1] = 'Z';
        stdEdhm[0x3C] = '\x80';
        stdEdhm[0x80] = 'P'; stdEdhm[0x81] = 'E';
        stdEdhm[0x84] = '\x64'; stdEdhm[0x85] = '\x86';
        stdEdhm[0x94] = '\xF0';  // SizeOfOptionalHeader
        stdEdhm[0x98] = '\x0B'; stdEdhm[0x99] = '\x02';  // PE32+ magic
        stdEdhm[0x98 + 108] = 16;  // NumberOfRvaAndSizes
        stdEdhm += "STD-EDHM-ORIGINAL-BYTES";
        writeAll(P(game, L"d3d11_edhm.dll"), stdEdhm);
        writeAll(P(game, L"d3dx.ini"),
                 "[Logging]\r\nshow_reload_message = 1\r\nshow_warnings = 1\r\n\r\n"
                 "[System]\r\nload_library_redirect = 2\r\nallow_platform_update = 0\r\n\r\n"
                 "[Device]\r\nupscaling = 1\r\n");
        const std::wstring planPath = P(roots.launcherDir(), L"plan-99-1.txt");
        const std::wstring resultPath = P(roots.launcherDir(), L"result-99-1.txt");

        auto runElev = [&](bool enable2dm, ApplyOutcome* out) {
            DeleteFileW(resultPath.c_str());
            PlanFile pf;
            pf.action = "install";
            pf.dir = game;
            pf.source = L"Folder you chose";
            pf.scope = "flat";
            pf.manifestSha = sha(rel.manifestBytes);
            pf.edhm2dMigoto = enable2dm;
            std::string e;
            writePlanFile(planPath, pf, &e);
            const int code = applyPlanFile(planPath, g_testKeys);
            std::string rerr;
            const bool have = readResultFile(resultPath, out, &rerr);
            return std::make_pair(code, have);
        };

        ApplyOutcome out;
        auto r = runElev(true, &out);
        std::string detail1;
        for (const std::string& l : out.lines) detail1 += l + " | ";
        check(r.second && r.first == 0 && out.status == ApplyOutcome::Status::Done,
              "elevated applyPlanFile installs signed 2DMigoto with edhm2dMigoto=true: code=" + std::to_string(r.first) + " " + detail1);
        check(contains(readAll(P(game, L"d3d11_edhm.dll")), "2DMIGOTO-SIGNED-DLL-1.5.0"),
              "elevated applyPlanFile placed signed 2DMigoto d3d11_edhm.dll");
        check(exists(P(game, L"EDHM-2DMIGOTO-LICENSE.txt")) && exists(P(game, L"EDHM-2DMIGOTO-THIRD-PARTY.txt")),
              "elevated applyPlanFile placed both 2DMigoto notices");
        {
            const std::string ini = readAll(P(game, L"d3dx.ini"));
            check(readD3dxKey(ini, "System", "load_library_redirect").value == "2" &&
                      readD3dxKey(ini, "System", "allow_platform_update").value == "1" &&
                      readD3dxKey(ini, "Device", "upscaling").value == "0",
                  "elevated applyPlanFile leaves load_library_redirect=2 untouched and patches allow_platform_update=1, upscaling=0");
        }

        // Elevated edhm_logging action toggles [Logging] show_reload_message & show_warnings cleanly.
        auto runLogging = [&](const char* keyName, bool hideFlag, ApplyOutcome* outPtr) {
            PlanFile pf;
            pf.action = "edhm_logging";
            pf.dir = game;
            pf.source = L"Folder you chose";
            pf.d3dxLoggingKey = keyName;
            pf.d3dxHideFlag = hideFlag;
            const std::wstring pfPath = P(roots.launcherDir(), L"plan-9000-2.txt");
            const std::wstring resPath = P(roots.launcherDir(), L"result-9000-2.txt");
            DeleteFileW(resPath.c_str());
            std::string werr;
            writePlanFile(pfPath, pf, &werr);
            const int code = applyPlanFile(pfPath, g_testKeys);
            std::string rerr;
            const bool okRes = readResultFile(resPath, outPtr, &rerr);
            DeleteFileW(pfPath.c_str());
            DeleteFileW(resPath.c_str());
            return std::make_pair(code, okRes);
        };
        {
            ApplyOutcome lo;
            auto lr = runLogging("show_reload_message", true, &lo);
            check(lr.second && lr.first == 0 && lo.status == ApplyOutcome::Status::Done &&
                      readEdhmHideReloadMessages(readAll(P(game, L"d3dx.ini"))),
                  "elevated edhm_logging sets show_reload_message = 0");
            lr = runLogging("show_warnings", true, &lo);
            check(lr.second && lr.first == 0 && lo.status == ApplyOutcome::Status::Done &&
                      readEdhmHideWarnings(readAll(P(game, L"d3dx.ini"))),
                  "elevated edhm_logging sets show_warnings = 0");
            // Unknown logging key is refused by readPlanFile.
            PlanFile bad;
            bad.action = "edhm_logging";
            bad.dir = game;
            bad.source = L"Steam";
            bad.d3dxLoggingKey = "arbitrary_key";
            bad.d3dxHideFlag = true;
            const std::wstring badPath = P(roots.launcherDir(), L"plan-9000-3.txt");
            std::string berr;
            writePlanFile(badPath, bad, &berr);
            PlanFile parsedBad;
            check(!readPlanFile(badPath, &parsedBad, &berr),
                  "readPlanFile refuses unknown d3dx_logging_key");
            DeleteFileW(badPath.c_str());
        }

        // Opt-out via elevated applyPlanFile restores exact original standard d3d11_edhm.dll and d3dx.ini compat keys.
        r = runElev(false, &out);
        check(r.second && r.first == 0 && out.status == ApplyOutcome::Status::Done,
              "elevated applyPlanFile opt-out succeeds");
        check(readAll(P(game, L"d3d11_edhm.dll")) == stdEdhm,
              "elevated applyPlanFile opt-out restored exact original standard d3d11_edhm.dll");
        check(!exists(P(game, L"EDHM-2DMIGOTO-LICENSE.txt")) && !exists(P(game, L"EDHM-2DMIGOTO-THIRD-PARTY.txt")),
              "elevated applyPlanFile opt-out removed 2DMigoto notices");
        {
            const std::string ini = readAll(P(game, L"d3dx.ini"));
            check(readD3dxKey(ini, "System", "load_library_redirect").value == "2" &&
                      readD3dxKey(ini, "System", "allow_platform_update").value == "0" &&
                      readD3dxKey(ini, "Device", "upscaling").value == "1" &&
                      !readEdhmHideReloadMessages(ini) && !readEdhmHideWarnings(ini) &&
                      readD3dxKey(ini, "Logging", "show_warnings").value == "1",
                  "elevated opt-out restored original d3dx.ini compat and backed-up [Logging] keys");
        }
        {
            ApplyOutcome blockedLog;
            auto lr = runLogging("show_reload_message", true, &blockedLog);
            check(lr.second && lr.first == 1 && blockedLog.status == ApplyOutcome::Status::Blocked,
                  "elevated edhm_logging blocks when 2DMigoto is not active");
        }

        // Re-enable via elevated edhm_apply, simulate AV deleting d3d11_edhm.dll, then payload-free elevated edhm_restore restores both DLL & d3dx.ini!
        {
            PlanFile pfApply;
            pfApply.action = "edhm_apply";
            pfApply.dir = game;
            pfApply.source = L"Folder you chose";
            pfApply.manifestSha = sha(rel.manifestBytes);
            pfApply.edhm2dMigoto = true;
            const std::wstring paPath = P(roots.launcherDir(), L"plan-9000-4.txt");
            const std::wstring raPath = P(roots.launcherDir(), L"result-9000-4.txt");
            DeleteFileW(raPath.c_str());
            std::string aerr;
            writePlanFile(paPath, pfApply, &aerr);
            const int acode = applyPlanFile(paPath, g_testKeys);
            ApplyOutcome aout;
            check(acode == 0 && readResultFile(raPath, &aout, &aerr) && aout.status == ApplyOutcome::Status::Done &&
                      contains(readAll(P(game, L"d3d11_edhm.dll")), "2DMIGOTO-SIGNED-DLL-1.5.0") &&
                      readD3dxKey(readAll(P(game, L"d3dx.ini")), "System", "load_library_redirect").value == "2" &&
                      readD3dxKey(readAll(P(game, L"d3dx.ini")), "System", "allow_platform_update").value == "1" &&
                      readD3dxKey(readAll(P(game, L"d3dx.ini")), "Device", "upscaling").value == "0",
                  "elevated edhm_apply placed 2DMigoto and patched incompatible d3dx.ini keys");
            DeleteFileW(paPath.c_str());
            DeleteFileW(raPath.c_str());

            DeleteFileW(P(game, L"d3d11_edhm.dll").c_str());
            // Finding #10: payload-free elevated edhm_restore (no manifestSha!) restores DLL and d3dx.ini.
            PlanFile pfRest;
            pfRest.action = "edhm_restore";
            pfRest.dir = game;
            pfRest.source = L"Folder you chose";
            const std::wstring prPath = P(roots.launcherDir(), L"plan-9000-5.txt");
            const std::wstring rrPath = P(roots.launcherDir(), L"result-9000-5.txt");
            DeleteFileW(rrPath.c_str());
            writePlanFile(prPath, pfRest, &aerr);
            const int rcode = applyPlanFile(prPath, g_testKeys);
            ApplyOutcome rout;
            check(rcode == 0 && readResultFile(rrPath, &rout, &aerr) && rout.status == ApplyOutcome::Status::Done &&
                      readAll(P(game, L"d3d11_edhm.dll")) == stdEdhm &&
                      readD3dxKey(readAll(P(game, L"d3dx.ini")), "System", "load_library_redirect").value == "2" &&
                      readD3dxKey(readAll(P(game, L"d3dx.ini")), "System", "allow_platform_update").value == "0" &&
                      readD3dxKey(readAll(P(game, L"d3dx.ini")), "Device", "upscaling").value == "1",
                  "payload-free elevated edhm_restore restored standard DLL and backed-up d3dx.ini keys");
            DeleteFileW(prPath.c_str());
            DeleteFileW(rrPath.c_str());
        }

        // Finding #9: losing ONLY the cached opt-in EDHM file (e.g. AV quarantine before restart)
        // does not break core loadCurrentManifest, and updater.check() offers the release for
        // cache repair rather than reporting UpToDate. Uses a fresh data root whose cache files
        // are not memory-mapped by this test process's earlier usePayloadFiles call.
        {
            const std::wstring base9 = fresh("edhm-cache-loss");
            const LauncherRoots roots9 = launcherRoots(base9);
            std::string err9;
            {
                CreateDirectoryW(roots9.launcherDir().c_str(), nullptr);
                LauncherState st9;
                st9.load(P(roots9.launcherDir(), L"launcher.ini"), nullptr);
                st9.setEdhm2dMigoto(true);
                check(st9.save(&err9), "saves edhm_2dmigoto=on for cache-loss test: " + err9);
            }
            ScriptedHttp http9;
            http9.replies[latestUrl()] = ok(releaseJson(rel), "\"etag-edhm-9\"");
            serveRelease(&http9, rel);
            Updater up9(http9, settingsFor(base9));
            const UpdateCheck c9 = up9.check();
            check(c9.outcome == UpdateOutcome::Available && adopt(&up9, c9, &err9),
                  "fresh schema-3 release adopts cleanly for cache-loss test: " + err9);
            check(readAll(P(roots9.launcherDir(), L"launcher.ini")).find("edhm_optin_failed_manifest") == std::string::npos,
                  "clean opted-in adoption does not write an empty edhm_optin_failed_manifest line into launcher.ini");
            Manifest m;
            std::vector<PayloadFile> files;
            check(up9.loadCurrentManifest(&m, &files, &err9), "manifest loads before deleting cached EDHM file");
            std::wstring cachedEdhm;
            for (const PayloadFile& pf : files) {
                if (pf.id == "edhm_2dmigoto") { cachedEdhm = pf.path; break; }
            }
            check(!cachedEdhm.empty() && DeleteFileW(cachedEdhm.c_str()) != 0,
                  "deleted only cached edhm_2dmigoto blob to simulate AV quarantine");
            Manifest m2;
            std::vector<PayloadFile> files2;
            check(up9.loadCurrentManifest(&m2, &files2, &err9),
                  "loadCurrentManifest still succeeds for core files when opt-in EDHM cache file is missing: " + err9);
            bool foundEdhm = false;
            for (const PayloadFile& pf : files2) if (pf.id == "edhm_2dmigoto") foundEdhm = true;
            check(!foundEdhm, "missing opt-in EDHM cache file is omitted from loaded payload list");
            const UpdateCheck repairCheck = up9.check();
            check(repairCheck.outcome == UpdateOutcome::Available,
                  "updater.check() offers release to repair missing opt-in cache file instead of UpToDate");
            // Turning edhm_2dmigoto off stops asking to re-download the missing opt-in blob.
            {
                LauncherState st9off;
                st9off.load(P(roots9.launcherDir(), L"launcher.ini"), nullptr);
                st9off.setEdhm2dMigoto(false);
                check(st9off.save(&err9), "saves edhm_2dmigoto=off after cache loss: " + err9);
            }
            const UpdateCheck offCheck = up9.check();
            check(offCheck.outcome == UpdateOutcome::UpToDate,
                  "updater.check() reports UpToDate once opted out even when opt-in cache file is absent");
            // Kilo #5: same-length corrupt opt-in cache file does not poison core payload when opted in OR opted out,
            // and when opted in updater.check() offers Available to repair it instead of reporting UpToDate.
            {
                std::string origBytes;
                for (const ManifestFile& mf : m.files) {
                    if (mf.id == "edhm_2dmigoto") { origBytes.assign(static_cast<size_t>(mf.size), 'X'); break; }
                }
                writeAll(cachedEdhm, origBytes);
                Manifest mOffCorrupt;
                std::vector<PayloadFile> fOffCorrupt;
                check(up9.loadCurrentManifest(&mOffCorrupt, &fOffCorrupt, &err9),
                      "opted-out loadCurrentManifest ignores same-length corrupt opt-in cache file: " + err9);
                bool hasEdhmOff = false;
                for (const PayloadFile& pf : fOffCorrupt) if (pf.id == "edhm_2dmigoto") hasEdhmOff = true;
                check(!hasEdhmOff, "opted-out loadCurrentManifest skips corrupt opt-in file");
                LauncherState st9on;
                st9on.load(P(roots9.launcherDir(), L"launcher.ini"), nullptr);
                st9on.setEdhm2dMigoto(true);
                check(st9on.save(&err9), "re-enables edhm_2dmigoto=on for corrupt-cache test");
                Manifest mOnCorrupt;
                std::vector<PayloadFile> fOnCorrupt;
                check(up9.loadCurrentManifest(&mOnCorrupt, &fOnCorrupt, &err9),
                      "opted-in loadCurrentManifest still loads core files when opt-in cache file is corrupt: " + err9);
                bool hasEdhmOn = false;
                for (const PayloadFile& pf : fOnCorrupt) if (pf.id == "edhm_2dmigoto") hasEdhmOn = true;
                check(!hasEdhmOn, "opted-in loadCurrentManifest omits corrupt opt-in cache file instead of breaking core");
                const UpdateCheck corruptCheck = up9.check();
                check(corruptCheck.outcome == UpdateOutcome::Available,
                      "updater.check() offers Available when opted-in cache file is same-length corrupt");
            }
        }

        // Sean #6: opted-in user whose optional EDHM zip download/verification fails (e.g. AV quarantine)
        // STILL downloads and adopts the core ED-UP update cleanly, surfacing a non-fatal warning.
        {
            const std::wstring base6 = fresh("edhm-optin-nonfatal-update");
            const LauncherRoots roots6 = launcherRoots(base6);
            std::string err6;
            {
                CreateDirectoryW(roots6.launcherDir().c_str(), nullptr);
                LauncherState st6;
                st6.load(P(roots6.launcherDir(), L"launcher.ini"), nullptr);
                st6.setEdhm2dMigoto(true);
                check(st6.save(&err6), "saves edhm_2dmigoto=on for non-fatal opt-in update test: " + err6);
            }
            ScriptedHttp http6;
            http6.replies[latestUrl()] = ok(releaseJson(rel), "\"etag-edhm-6\"");
            serveRelease(&http6, rel);
            // Break ONLY the optional EDHM asset download (simulating AV/network failure on that zip).
            std::string edhmAssetName;
            for (const ManifestAsset& a : rel.manifest.assets) {
                if (a.name.rfind("ed-up-edhm-", 0) == 0) { edhmAssetName = a.name; break; }
            }
            check(!edhmAssetName.empty(), "schema-3 fixture has ed-up-edhm-* asset");
            Reply brokenOptIn;
            brokenOptIn.status = 500;
            http6.replies[kDownloads + rel.name + "/" + edhmAssetName] = brokenOptIn;
            Updater up6(http6, settingsFor(base6));
            const UpdateCheck c6 = up6.check();
            check(c6.outcome == UpdateOutcome::Available, "check sees schema-3 release with broken EDHM asset");
            std::string optInWarn6;
            check(up6.downloadUpdate(c6, nullptr, {}, &err6, nullptr, &optInWarn6),
                  "downloadUpdate still succeeds for core files when opt-in EDHM asset fails: " + err6);
            check(!optInWarn6.empty(),
                  "downloadUpdate reports non-fatal opt-in warning when EDHM asset fails");
            check(up6.commitManifest(c6, &err6),
                  "commitManifest adopts core ED-UP release even when opt-in EDHM blob is missing: " + err6);
            Manifest m6;
            std::vector<PayloadFile> f6;
            check(up6.loadCurrentManifest(&m6, &f6, &err6),
                  "loadCurrentManifest succeeds for core files after non-fatal opt-in failure: " + err6);
            bool hasCore6 = false;
            bool hasEdhm6 = false;
            for (const PayloadFile& pf : f6) {
                if (pf.id == "graphics") hasCore6 = true;
                if (pf.id == "edhm_2dmigoto") hasEdhm6 = true;
            }
            check(hasCore6 && !hasEdhm6,
                  "adopted release has core files ready and omits unavailable opt-in EDHM file");
            // Follow-up smaller #3 + final smaller #2/#3: routine check() does NOT loop re-offering the same
            // release whose opt-in asset just failed, while a missing core cache file OR a newer manifest still
            // reports UpdateOutcome::Available, and clearing edhm_optin_failed_manifest removes the key cleanly.
            const UpdateCheck afterFailCheck = up6.check();
            check(afterFailCheck.outcome == UpdateOutcome::UpToDate,
                  "updater.check() reports UpToDate instead of looping after opt-in failure on adopted release");
            // Missing core file still reports Available while edhm_optin_failed_manifest is set.
            {
                std::wstring coreBlob;
                for (const PayloadFile& pf : f6) {
                    if (pf.id == "graphics") { coreBlob = pf.path; break; }
                }
                const std::string savedCore = readAll(coreBlob);
                check(!coreBlob.empty() && DeleteFileW(coreBlob.c_str()) != 0,
                      "temporarily removed core graphics blob while edhm_optin_failed_manifest is set");
                check(up6.check().outcome == UpdateOutcome::Available,
                      "missing core cache file still returns UpdateOutcome::Available while edhm_optin_failed_manifest is set");
                writeAll(coreBlob, savedCore);
                check(up6.check().outcome == UpdateOutcome::UpToDate,
                      "restoring core graphics blob returns to UpToDate while edhm_optin_failed_manifest is set");
            }
            // A newer manifest (relEdhmNext, v1.6.0) still reports Available while edhm_optin_failed_manifest is set.
            {
                const Rel newerRel = loadRel("relEdhmNext");
                http6.replies[latestUrl()] = ok(releaseJson(newerRel), "\"etag-edhm-6-newer\"");
                serveRelease(&http6, newerRel);
                check(up6.check().outcome == UpdateOutcome::Available,
                      "newer manifest still returns UpdateOutcome::Available while edhm_optin_failed_manifest is set");
                http6.replies[latestUrl()] = ok(releaseJson(rel), "\"etag-edhm-6\"");
            }
            {
                LauncherState st6retry;
                st6retry.load(P(roots6.launcherDir(), L"launcher.ini"), nullptr);
                check(!st6retry.edhmOptInFailedManifest().empty(),
                      "launcher.ini records edhm_optin_failed_manifest for the failed opt-in release");
                st6retry.setEdhmOptInFailedManifest(std::string());
                check(st6retry.save(&err6), "clears edhm_optin_failed_manifest for explicit retry");
                check(readAll(P(roots6.launcherDir(), L"launcher.ini")).find("edhm_optin_failed_manifest") == std::string::npos,
                      "clearing edhm_optin_failed_manifest removes the key from launcher.ini instead of leaving it empty");
            }
            check(up6.check().outcome == UpdateOutcome::Available,
                  "clearing edhm_optin_failed_manifest allows explicit retry to fetch the opt-in asset");
        }

        // Issue #258-5: after a launcher restart following an opt-in download failure, the warning
        // is restored (not lost in memory) while startup check stays UpToDate (no retry loop).
        {
            const std::wstring base258 = fresh("edhm-restart-retry");
            const LauncherRoots roots258 = launcherRoots(base258);
            const std::wstring self258 = P(base258, L"self.exe");
            writeAll(self258, "the running launcher");
            CreateDirectoryW(roots258.launcherDir().c_str(), nullptr);
            {
                LauncherState st;
                std::string serr;
                st.load(P(roots258.launcherDir(), L"launcher.ini"), nullptr);
                st.setEdhm2dMigoto(true);
                check(st.save(&serr), "issue258-5: saves edhm_2dmigoto=on before session failure test");
            }
            ScriptedHttp http258;
            http258.replies[latestUrl()] = ok(releaseJson(rel), "\"etag-edhm-258\"");
            serveRelease(&http258, rel);
            std::string edhmAssetName;
            for (const ManifestAsset& a : rel.manifest.assets) {
                if (a.name.rfind("ed-up-edhm-", 0) == 0) { edhmAssetName = a.name; break; }
            }
            const Reply goodOptIn = http258.replies[kDownloads + rel.name + "/" + edhmAssetName];
            Reply brokenOptIn;
            brokenOptIn.status = 500;
            http258.replies[kDownloads + rel.name + "/" + edhmAssetName] = brokenOptIn;

            // Session 1: core update succeeds while opt-in EDHM asset fails.
            {
                Ui ui1;
                LauncherSession s1(envFor(&ui1, &http258, base258, true, self258));
                s1.start();
                check(ui1.pump([&]() {
                          return s1.payloadState() != PayloadState::Loading &&
                                 s1.checkState() == CheckState::Available;
                      }),
                      "issue258-5: session 1 sees schema-3 release available");
                s1.beginUpdate();
                check(ui1.pump([&]() { return !s1.updating(); }),
                      "issue258-5: session 1 finishes core update despite failed opt-in asset");
                check(!s1.edhmWarning().empty() && s1.checkState() == CheckState::UpToDate,
                      "issue258-5: session 1 surfaces opt-in warning and settles UpToDate");
                s1.shutdown();
            }
            // Session 2 (restart): warning persists and startup check stays UpToDate (no loop).
            {
                Ui ui2;
                LauncherSession s2(envFor(&ui2, &http258, base258, true, self258));
                s2.start();
                check(ui2.pump([&]() {
                          return s2.payloadState() != PayloadState::Loading &&
                                 s2.checkState() != CheckState::Checking &&
                                 s2.checkState() != CheckState::NotYet;
                      }),
                      "issue258-5: restarted session finishes startup check and payload load");
                check(s2.checkState() == CheckState::UpToDate,
                      "issue258-5: restarted session stays UpToDate without looping on failed opt-in");
                check(s2.edhmOptInDownloadFailed() && !s2.edhmWarning().empty(),
                      "issue258-5: restarted session surfaces failed opt-in state and warning");
                // A retry that still fails (HTTP 500) keeps warning & failed state and does NOT fire payloadSwitched.
                const int switchedBeforeFailedRetry = ui2.switched;
                s2.retryEdhmOptInDownload();
                check(ui2.pump([&]() {
                          return !s2.updating() && s2.checkState() == CheckState::UpToDate &&
                                 s2.edhmOptInDownloadFailed();
                      }),
                      "issue258-5: failing retryEdhmOptInDownload settles back to UpToDate with failed opt-in state");
                check(!s2.edhmWarning().empty() && ui2.switched == switchedBeforeFailedRetry,
                      "issue258-5: failing retry keeps warning visible without switching away from Settings");
                // Explicit retry once asset recovers downloads ONLY the missing opt-in asset without toggling edhm_2dmigoto.
                http258.replies[kDownloads + rel.name + "/" + edhmAssetName] = goodOptIn;
                s2.retryEdhmOptInDownload();
                check(ui2.pump([&]() {
                          return !s2.updating() && s2.checkState() != CheckState::Checking &&
                                 payloadInfo().find("edhm_2dmigoto") != nullptr;
                      }),
                      "issue258-5: retryEdhmOptInDownload fetches missing opt-in asset after restart without toggling");
                check(s2.edhm2dMigoto() && !s2.edhmOptInDownloadFailed() && s2.edhmWarning().empty(),
                      "issue258-5: successful retry clears failed opt-in state and warning while keeping opt-in on");
                check(readAll(P(roots258.launcherDir(), L"launcher.ini")).find("edhm_optin_failed_manifest") == std::string::npos,
                      "issue258-5: successful retry removes edhm_optin_failed_manifest from launcher.ini");
                s2.shutdown();
            }
            // Session 3: when opt-in is turned OFF with an AV-interference warning set before payloadLoaded
            // completes, payloadLoaded must preserve that warning instead of clearing it.
            {
                Ui ui3;
                LauncherSession s3(envFor(&ui3, &http258, base258, true, self258));
                s3.start();
                s3.setEdhm2dMigoto(false, nullptr);
                s3.setEdhmWarning(kEdhmInterferenceWarning);
                check(ui3.pump([&]() {
                          return s3.payloadState() != PayloadState::Loading &&
                                 s3.checkState() != CheckState::Checking &&
                                 s3.checkState() != CheckState::NotYet;
                      }),
                      "issue258-5: session 3 finishes startup payload load after AV fallback opt-out");
                check(s3.edhmWarning() == kEdhmInterferenceWarning,
                      "issue258-5: payloadLoaded preserves AV-interference warning when edhm_2dmigoto is off");
                s3.shutdown();
            }
        }
    }
}

void testControlRepaint() {
    section("control repaint");
    const ui::ThemeMode previousMode = ui::themeMode();
    ui::setThemeMode(ui::ThemeMode::Dark);
    ui::buildFonts(96);
    const ui::Theme& t = ui::theme();

    HWND parent = CreateWindowExW(WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW, L"STATIC", L"", WS_POPUP,
                                  0, 0, 320, 160, nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
    check(parent != nullptr, "creates hidden host window for control repaint checks");
    if (!parent) {
        ui::setThemeMode(previousMode);
        return;
    }

    constexpr int kSurfaceW = 220;
    constexpr int kSurfaceH = 60;
    constexpr COLORREF kSentinel = RGB(255, 0, 255);
    BITMAPINFO bmi{};
    bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bmi.bmiHeader.biWidth = kSurfaceW;
    bmi.bmiHeader.biHeight = -kSurfaceH;
    bmi.bmiHeader.biPlanes = 1;
    bmi.bmiHeader.biBitCount = 32;
    bmi.bmiHeader.biCompression = BI_RGB;
    void* bits = nullptr;
    HDC memDc = CreateCompatibleDC(nullptr);
    HBITMAP bitmap = memDc ? CreateDIBSection(memDc, &bmi, DIB_RGB_COLORS, &bits, nullptr, 0) : nullptr;
    HGDIOBJ oldBitmap = (memDc && bitmap) ? SelectObject(memDc, bitmap) : nullptr;
    check(memDc != nullptr && bitmap != nullptr, "creates offscreen 32-bit DIB for paint verification");

    auto fillSurface = [&](COLORREF colour) {
        RECT full{0, 0, kSurfaceW, kSurfaceH};
        ui::fillRect(memDc, full, colour);
    };

    if (memDc && bitmap) {
        HWND button = ui::makeButton(parent, L"Install", 101, ui::ButtonStyle::Primary, ui::fonts().body);
        HWND checkbox = ui::makeCheckbox(parent, L"Keep settings", 102, false, ui::fonts().body);
        check(button != nullptr && checkbox != nullptr, "creates owner-drawn button and checkbox");
        if (button && checkbox) {
            MoveWindow(button, 0, 0, 120, 32, FALSE);
            MoveWindow(checkbox, 0, 40, 180, 22, FALSE);
            check(SendMessageW(button, WM_ERASEBKGND, reinterpret_cast<WPARAM>(memDc), 0) == 1,
                  "owner-drawn button suppresses system WM_ERASEBKGND");
            check(SendMessageW(checkbox, WM_ERASEBKGND, reinterpret_cast<WPARAM>(memDc), 0) == 1,
                  "owner-drawn checkbox suppresses system WM_ERASEBKGND");
            ui::setButtonStyle(button, ui::ButtonStyle::Primary);
            ui::setButtonStyle(button, ui::ButtonStyle::Secondary);
            DRAWITEMSTRUCT buttonItem{};
            buttonItem.CtlType = ODT_BUTTON;
            buttonItem.hwndItem = button;
            buttonItem.hDC = memDc;
            buttonItem.rcItem = RECT{0, 0, 120, 32};
            fillSurface(kSentinel);
            check(ui::drawOwnerDrawn(&buttonItem, 96), "drawOwnerDrawn paints restyled button");
            check(GetPixel(memDc, 0, 0) == t.cardBg && GetPixel(memDc, 6, 16) == t.control,
                  "restyled secondary button paints card surface and themed control face");
            check(!ui::hasStyledComboField(button) && !ui::hasStyledComboField(nullptr),
                  "hasStyledComboField is false for buttons and null handles");
        }

        HWND combo = ui::makeCombo(parent, 103, 96, true);
        check(combo != nullptr, "creates an owner-drawn dropdown");
        if (combo) {
            const bool wine = runningUnderWine();
            check(ui::hasStyledComboField(combo) == wine,
                  "dropdown uses buffered chrome on Wine and native chrome on Windows");
            MoveWindow(combo, 0, 0, 200, 120, FALSE);
            SendMessageW(combo, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"Alpha"));
            SendMessageW(combo, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"Beta"));
            SendMessageW(combo, CB_SETCURSEL, 0, 0);
            if (wine) {
                check(SendMessageW(combo, WM_ERASEBKGND, reinterpret_cast<WPARAM>(memDc), 0) == 1,
                      "styled combo skips default WM_ERASEBKGND");
                RECT client{};
                GetClientRect(combo, &client);
                fillSurface(kSentinel);
                SendMessageW(combo, WM_PRINTCLIENT, reinterpret_cast<WPARAM>(memDc), PRF_CLIENT);
                check(GetPixel(memDc, 0, 0) == t.cardBg && GetPixel(memDc, 5, client.bottom / 2) == t.control,
                      "WM_PRINTCLIENT paints the closed combo field with card surface and control fill");
                COMBOBOXINFO info{};
                info.cbSize = sizeof(info);
                check(GetComboBoxInfo(combo, &info) != FALSE && info.hwndList != nullptr,
                      "styled combo exposes its popup listbox handle");
                if (info.hwndList) {
                    fillSurface(kSentinel);
                    check(SendMessageW(info.hwndList, WM_ERASEBKGND, reinterpret_cast<WPARAM>(memDc), 0) == 1 &&
                          GetPixel(memDc, 1, 1) == t.cardBg,
                          "styled combo popup paints the card background during WM_ERASEBKGND");
                }
            }

            DRAWITEMSTRUCT comboItem{};
            comboItem.CtlType = ODT_COMBOBOX;
            comboItem.hwndItem = combo;
            comboItem.hDC = memDc;
            comboItem.rcItem = RECT{0, 0, 180, 24};
            comboItem.itemID = 0;
            comboItem.itemState = ODS_COMBOBOXEDIT;
            fillSurface(kSentinel);
            ui::drawComboItem(&comboItem, 96);
            check(GetPixel(memDc, 1, 1) == (wine ? kSentinel : t.cardBg),
                  "native dropdown paints its selection through WM_DRAWITEM; Wine paints the field as a unit");

            comboItem.itemState = 0;
            fillSurface(kSentinel);
            ui::drawComboItem(&comboItem, 96);
            check(GetPixel(memDc, 1, 1) == t.cardBg,
                  "drawComboItem paints unselected popup rows with the card background");

            comboItem.itemID = 1;
            comboItem.itemState = ODS_SELECTED;
            fillSurface(kSentinel);
            ui::drawComboItem(&comboItem, 96);
            check(GetPixel(memDc, 1, 1) == t.controlHover,
                  "drawComboItem paints selected popup rows with the hover background");

            ui::styleCombo(combo, 144, false);
            check(ui::hasStyledComboField(combo) == wine, "a DPI change preserves the dropdown's paint path");
            if (wine) {
                fillSurface(kSentinel);
                SendMessageW(combo, WM_PRINTCLIENT, reinterpret_cast<WPARAM>(memDc), PRF_CLIENT);
                check(GetPixel(memDc, 0, 0) == t.windowBg,
                      "styleCombo updates the closed field outer surface when moved off a card");
            }
        }
    }

    if (memDc && oldBitmap) SelectObject(memDc, oldBitmap);
    if (bitmap) DeleteObject(bitmap);
    if (memDc) DeleteDC(memDc);
    DestroyWindow(parent);
    ui::setThemeMode(previousMode);
}

int main(int argc, char** argv) {
    if (argc == 3 && std::strcmp(argv[1], "--test-stalled-replacement") == 0) {
        const std::wstring readyName = widenUtf8(argv[2]);
        HANDLE reservation = OpenEventW(SYNCHRONIZE, FALSE, kInstanceHandoffEvent);
        HANDLE ready = OpenEventW(EVENT_MODIFY_STATE, FALSE, readyName.c_str());
        if (reservation && ready) {
            SetEvent(ready);
            WaitForSingleObject(reservation, 5000);
        }
        if (ready) CloseHandle(ready);
        if (reservation) CloseHandle(reservation);
        return 0;
    }
    if (argc == 3 && std::strcmp(argv[1], "--test-approved-replacement") == 0) {
        if (!takeInstanceMutex(4000, true)) return 1;
        HANDLE ready = OpenEventW(EVENT_MODIFY_STATE, FALSE, widenUtf8(argv[2]).c_str());
        releaseInstanceMutex();
        if (!ready) return 1;
        SetEvent(ready);
        CloseHandle(ready);
        return 0;
    }
    // The stand-in for the elevated copy: applyElevated starts this program with --apply-plan.
    if (argc == 5 && std::strcmp(argv[1], "--apply-plan") == 0 && std::strcmp(argv[3], "--key") == 0) {
        const char* keys[2] = {argv[4], nullptr};
        return applyPlanFile(widenUtf8(argv[2]), keys);
    }
    if (argc == 2 && std::strcmp(argv[1], "--test-slow-probe") == 0) {
        Sleep(10000);
        return 0;
    }
    if (argc == 2 && std::strcmp(argv[1], "--test-ok-probe") == 0) {
        wchar_t envBuf[1024]{};
        const DWORD n = GetEnvironmentVariableW(L"XR_RUNTIME_JSON", envBuf, 1024);
        const std::string xrEnv = (n > 0 && n < 1024) ? narrowUtf8(std::wstring(envBuf, n)) : "(unset)";
        std::printf("edup_openxr_probe=1\nloader_loaded=1\ninstance_created=1\nheadset_present=1\n"
                    "result_code=0\nruntime_name=SteamVR/OpenXR\nruntime_version=2.8.4\nsystem_name=%s\n",
                    xrEnv.c_str());
        std::fflush(stdout);
        return 0;
    }
    if (argc == 2 && std::strcmp(argv[1], "--test-crash-probe") == 0) {
        return 42;
    }
    if ((argc == 5 || argc == 6) && std::strcmp(argv[1], "--test-probe-helper") == 0) {
        // The elevation is passed in, so the result does not depend on how the runner's token looks
        // (GitHub's Windows runners are UAC-disabled admins: TokenIsElevated=1).
        const std::wstring root = widenUtf8(argv[2]);
        const std::wstring game = std::strcmp(argv[3], "-") == 0 ? std::wstring() : widenUtf8(argv[3]);
        const char* keys[2] = {argv[4], nullptr};
        const bool elevated = argc == 6 && std::strcmp(argv[5], "elevated") == 0;
        return runOpenXrProbeHelper(launcherRoots(root), game, elevated, keys);
    }
    if (argc < 5) {
        std::printf("usage: launcher_test <repo root> <fixtures dir> <scratch dir> <fakes dir>\n");
        return 2;
    }
    g_repo = widenUtf8(argv[1]);
    g_fixtures = widenUtf8(argv[2]);
    g_scratch = widenUtf8(argv[3]);
    g_fakes = widenUtf8(argv[4]);
    {
        wchar_t self[MAX_PATH * 2]{};
        g_self.assign(self, GetModuleFileNameW(nullptr, self, MAX_PATH * 2));
    }
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    rmtree(g_scratch);
    if (!createDirectories(g_scratch)) {
        std::printf("launcher_test: cannot create the scratch folder\n");
        return 2;
    }
    {
        std::string key = readAll(P(g_fixtures, L"test_key.txt"));
        g_testKey = key;
        g_otherKey = readAll(P(g_fixtures, L"other_key.txt"));
        g_testKeys[0] = g_testKey.c_str();
        if (g_testKey.size() != 128 || g_otherKey.size() != 128) {
            std::printf("launcher_test: the fixtures are missing; run tools\\launcher_fixtures.py first\n");
            return 2;
        }
    }
    std::printf("launcher_test: fixtures %ls\n", g_fixtures.c_str());

    testJson();
    testSigning();
    testShapes();
    testVersions();
    testZip();
    testCache();
    testState();
    testRememberedChoice();
    testUpdater();
    testPayload();
    testHttp();
    testCore();
    testSettingsFolder();
    testInstanceHandoff();
    testRegister();
    testSelfUpdate();
    testPlanFile();
    testElevatedApply();
    testElevatedStoreIdentity();
    testRoute();
    testWatcher();
    testSession();
    testMachineId();
    testLayoutDpi();
    testDirectPlan();
    testLauncherTranslations();
    testDirectSession();
    testEpicCommands();
    testDryRun();
    testLoginFile();
    testStoreSession();
    testLoginDialog();
    testBundleLeavesLoginOut();
    testStoreDryRun();
    testArgs();
    testLauncherFixes();
    testSettingsXmlLaunchMode();
    testEdhm2dMigoto();
    testVrHeadsetDetection();
    testControlRepaint();
    endFakes();
    SetEnvironmentVariableW(L"EDUP_FAKE_STEAM_LOG", nullptr);

    std::printf("\nlauncher_test: %d checks, %d failed\n", g_checks, g_fails);
    std::printf("%s\n", g_fails == 0 ? "launcher_test: all good" : "launcher_test: FAILURES");
    return g_fails == 0 ? 0 : 1;
}
