#include "state.h"

#include <windows.h>

#include <wchar.h>

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstring>
#include <map>
#include <vector>

#include "detect.h"
#include "install_manifest.h"
#include "../common/iniedit.h"
#include "../common/mirror_location.h"

namespace edvr::installer {

namespace {

// The part of JSON a receipt uses. A receipt nests its own "target" and "files" keys, so a field scan would read the wrong one; the
// tree is parsed whole instead, and anything malformed is refused, because a receipt that does not parse proves nothing.
struct Json {
    enum class Kind { Null, Bool, Number, String, Array, Object };
    Kind kind = Kind::Null;
    std::string text;               // a string's value, or a number's digits as written
    std::vector<std::string> names; // an object's member names, in order
    std::vector<Json> values;       // an object's member values, or an array's elements

    // The last member with this name: a JSON reader keeps the last of a repeated key.
    const Json* member(const char* name) const {
        for (size_t i = names.size(); i-- > 0;)
            if (names[i] == name) return &values[i];
        return nullptr;
    }
};

class JsonReader {
public:
    explicit JsonReader(const std::string& text) : text_(text) {}

    bool parseDocument(Json* out) {
        if (!value(out, 0)) return false;
        skipSpace();
        return pos_ == text_.size();
    }

private:
    static const int kMaxDepth = 8;   // a receipt nests three deep
    const std::string& text_;
    size_t pos_ = 0;

    void skipSpace() {
        while (pos_ < text_.size() &&
               (text_[pos_] == ' ' || text_[pos_] == '\t' || text_[pos_] == '\r' || text_[pos_] == '\n'))
            ++pos_;
    }

    bool literal(const char* word) {
        const size_t n = strlen(word);
        if (text_.compare(pos_, n, word) != 0) return false;
        pos_ += n;
        return true;
    }

    bool value(Json* out, int depth) {
        if (depth > kMaxDepth) return false;
        skipSpace();
        if (pos_ >= text_.size()) return false;
        const char c = text_[pos_];
        if (c == '{') return object(out, depth);
        if (c == '[') return array(out, depth);
        if (c == '"') {
            out->kind = Json::Kind::String;
            return stringValue(&out->text);
        }
        if (literal("true")) { out->kind = Json::Kind::Bool; out->text = "true"; return true; }
        if (literal("false")) { out->kind = Json::Kind::Bool; out->text = "false"; return true; }
        if (literal("null")) { out->kind = Json::Kind::Null; return true; }
        return number(out);
    }

    bool object(Json* out, int depth) {
        out->kind = Json::Kind::Object;
        ++pos_;
        skipSpace();
        if (pos_ < text_.size() && text_[pos_] == '}') { ++pos_; return true; }
        for (;;) {
            skipSpace();
            std::string name;
            if (pos_ >= text_.size() || text_[pos_] != '"' || !stringValue(&name)) return false;
            skipSpace();
            if (pos_ >= text_.size() || text_[pos_] != ':') return false;
            ++pos_;
            Json child;
            if (!value(&child, depth + 1)) return false;
            out->names.push_back(name);
            out->values.push_back(child);
            skipSpace();
            if (pos_ >= text_.size()) return false;
            if (text_[pos_] == ',') { ++pos_; continue; }
            if (text_[pos_] == '}') { ++pos_; return true; }
            return false;
        }
    }

    bool array(Json* out, int depth) {
        out->kind = Json::Kind::Array;
        ++pos_;
        skipSpace();
        if (pos_ < text_.size() && text_[pos_] == ']') { ++pos_; return true; }
        for (;;) {
            Json child;
            if (!value(&child, depth + 1)) return false;
            out->values.push_back(child);
            skipSpace();
            if (pos_ >= text_.size()) return false;
            if (text_[pos_] == ',') { ++pos_; continue; }
            if (text_[pos_] == ']') { ++pos_; return true; }
            return false;
        }
    }

    // Called with pos_ on the opening quote.
    bool stringValue(std::string* out) {
        ++pos_;
        out->clear();
        while (pos_ < text_.size()) {
            const char c = text_[pos_++];
            if (c == '"') return true;
            if (c != '\\') { out->push_back(c); continue; }
            if (pos_ >= text_.size()) return false;
            const char e = text_[pos_++];
            switch (e) {
                case '"': case '\\': case '/': out->push_back(e); break;
                case 'b': out->push_back('\b'); break;
                case 'f': out->push_back('\f'); break;
                case 'n': out->push_back('\n'); break;
                case 'r': out->push_back('\r'); break;
                case 't': out->push_back('\t'); break;
                case 'u': {
                    unsigned code = 0;
                    if (!hex4(&code)) return false;
                    if (code >= 0xD800 && code < 0xDC00) {   // a high surrogate: its low half must follow
                        unsigned low = 0;
                        if (text_.compare(pos_, 2, "\\u") != 0) return false;
                        pos_ += 2;
                        if (!hex4(&low) || low < 0xDC00 || low > 0xDFFF) return false;
                        code = 0x10000 + ((code - 0xD800) << 10) + (low - 0xDC00);
                    }
                    appendUtf8(code, out);
                    break;
                }
                default: return false;
            }
        }
        return false;
    }

    bool hex4(unsigned* code) {
        if (pos_ + 4 > text_.size()) return false;
        *code = 0;
        for (int i = 0; i < 4; ++i) {
            const char c = text_[pos_++];
            unsigned d = 0;
            if (c >= '0' && c <= '9') d = static_cast<unsigned>(c - '0');
            else if (c >= 'a' && c <= 'f') d = static_cast<unsigned>(c - 'a' + 10);
            else if (c >= 'A' && c <= 'F') d = static_cast<unsigned>(c - 'A' + 10);
            else return false;
            *code = *code * 16 + d;
        }
        return true;
    }

    bool number(Json* out) {
        const size_t start = pos_;
        while (pos_ < text_.size()) {
            const char c = text_[pos_];
            const bool digit = c >= '0' && c <= '9';
            if (!digit && c != '-' && c != '+' && c != '.' && c != 'e' && c != 'E') break;
            ++pos_;
        }
        if (pos_ == start) return false;
        out->kind = Json::Kind::Number;
        out->text = text_.substr(start, pos_ - start);
        return true;
    }

    static void appendUtf8(unsigned code, std::string* out) {
        if (code < 0x80) {
            out->push_back(static_cast<char>(code));
        } else if (code < 0x800) {
            out->push_back(static_cast<char>(0xC0 | (code >> 6)));
            out->push_back(static_cast<char>(0x80 | (code & 0x3F)));
        } else if (code < 0x10000) {
            out->push_back(static_cast<char>(0xE0 | (code >> 12)));
            out->push_back(static_cast<char>(0x80 | ((code >> 6) & 0x3F)));
            out->push_back(static_cast<char>(0x80 | (code & 0x3F)));
        } else {
            out->push_back(static_cast<char>(0xF0 | (code >> 18)));
            out->push_back(static_cast<char>(0x80 | ((code >> 12) & 0x3F)));
            out->push_back(static_cast<char>(0x80 | ((code >> 6) & 0x3F)));
            out->push_back(static_cast<char>(0x80 | (code & 0x3F)));
        }
    }
};

std::string stringOf(const Json* v) {
    return v && v->kind == Json::Kind::String ? v->text : std::string();
}

// A folder path without its trailing separator, so "C:\Games\ED\" and "C:\Games\ED" are the same folder.
std::wstring withoutTrailingSeparator(std::wstring path) {
    while (!path.empty() && (path.back() == L'\\' || path.back() == L'/')) path.pop_back();
    return path;
}

bool sameFolder(const std::wstring& a, const std::wstring& b) {
    return _wcsicmp(withoutTrailingSeparator(a).c_str(), withoutTrailingSeparator(b).c_str()) == 0;
}

bool allDigits(const std::wstring& s, size_t from, size_t to) {
    for (size_t i = from; i < to; ++i)
        if (s[i] < L'0' || s[i] > L'9') return false;
    return to > from;
}

// The tail of a backup name after "<family>.pre-": <tag>-<YYYYMMDD-HHMMSS>.bak, optionally followed by ".<n>". The stamp and the
// counter are what decide which backup is the newest.
bool backupTail(const std::wstring& tail, std::wstring* stamp, unsigned long* counter) {
    std::wstring core = tail;
    *counter = 0;
    const size_t dot = core.rfind(L'.');
    if (dot != std::wstring::npos && dot + 1 < core.size() && allDigits(core, dot + 1, core.size())) {
        if (core.size() - dot - 1 > 9) return false;
        *counter = wcstoul(core.c_str() + dot + 1, nullptr, 10);
        core.resize(dot);
    }
    // A tag of at least one character, a dash, the 15-character stamp and the .bak suffix.
    if (core.size() < 21 || core.compare(core.size() - 4, 4, L".bak") != 0) return false;
    core.resize(core.size() - 4);
    const size_t at = core.size() - 15;   // the stamp: 8 digits, a dash, 6 digits
    if (core[at - 1] != L'-' || !allDigits(core, at, at + 8) || core[at + 8] != L'-' ||
        !allDigits(core, at + 9, at + 15))
        return false;
    *stamp = core.substr(at);
    return true;
}

// A file's last write as the local YYYYMMDD-HHMMSS stamp install_edup.py puts in a backup name (Python's local time for the file's own
// date, so SystemTimeToTzSpecificLocalTime rather than the current bias). Empty when it cannot be read.
std::wstring localWriteStamp(const std::wstring& path) {
    WIN32_FILE_ATTRIBUTE_DATA data{};
    if (!GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &data)) return std::wstring();
    SYSTEMTIME utc{}, local{};
    if (!FileTimeToSystemTime(&data.ftLastWriteTime, &utc) || !SystemTimeToTzSpecificLocalTime(nullptr, &utc, &local))
        return std::wstring();
    wchar_t text[32];
    swprintf_s(text, L"%04u%02u%02u-%02u%02u%02u", local.wYear, local.wMonth, local.wDay, local.wHour, local.wMinute, local.wSecond);
    return text;
}

// The two spellings of one receipt kind: the current (edup_) file name and the legacy (edvr_) one from before the rename.
struct ReceiptNames {
    const wchar_t* current;
    const wchar_t* legacy;
};
const ReceiptNames kNativeReceipt{L"edup_native_receipt.json", L"edvr_native_receipt.json"};
const ReceiptNames kFlatReceipt{L"edup_flat_receipt.json", L"edvr_flat_receipt.json"};

// Every receipt path of one kind, newest first, as install_edup.py orders them (receipt_paths_newest_first). Both spellings are one
// family. The first is the current receipt. An install writes its receipt under the plain name and rotates the one there to a backup
// name stamped with that receipt's own last write; installs before the rotation left the plain name on the first receipt and stamped
// each later one with its install time. Ranking the plain receipt by its last write against the siblings' stamps finds the current one
// under both. A tie goes to the plain receipt, then to the current spelling, then to the sibling with the higher counter; a plain
// receipt whose time cannot be read goes last.
std::vector<std::wstring> receiptPathsNewestFirst(const std::wstring& gameDir, const ReceiptNames& family) {
    struct Entry { std::wstring path, stamp; unsigned long counter; bool plain; bool current; };
    std::vector<Entry> siblings;
    const std::wstring current = family.current;
    const std::wstring legacy = family.legacy;
    const std::wstring currentPrefix = current + L".pre-";
    const std::wstring legacyPrefix = legacy + L".pre-";
    WIN32_FIND_DATAW fd{};
    HANDLE h = FindFirstFileW(joinPath(gameDir, L"*").c_str(), &fd);
    if (h != INVALID_HANDLE_VALUE) {
        do {
            if (fd.dwFileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT)) continue;
            const std::wstring name = fd.cFileName;
            for (const std::wstring* spelling : {&current, &legacy}) {
                const std::wstring& prefix = spelling == &current ? currentPrefix : legacyPrefix;
                if (name.size() <= prefix.size() || _wcsnicmp(name.c_str(), prefix.c_str(), prefix.size()) != 0) continue;
                Entry e;
                e.counter = 0;
                e.plain = false;
                e.current = spelling == &current;
                if (backupTail(name.substr(prefix.size()), &e.stamp, &e.counter)) {
                    e.path = joinPath(gameDir, name);
                    siblings.push_back(e);
                }
                break;
            }
        } while (FindNextFileW(h, &fd));
        FindClose(h);
    }
    for (const std::wstring* spelling : {&current, &legacy}) {
        const std::wstring base = joinPath(gameDir, *spelling);
        if (fileExists(base)) siblings.push_back(Entry{base, localWriteStamp(base), 0, true, spelling == &current});   // an empty stamp sorts last
    }
    std::sort(siblings.begin(), siblings.end(), [](const Entry& a, const Entry& b) {
        if (a.stamp != b.stamp) return a.stamp > b.stamp;
        if (a.plain != b.plain) return a.plain;
        if (a.current != b.current) return a.current;
        return a.counter > b.counter;
    });
    std::vector<std::wstring> out;
    for (const Entry& e : siblings) out.push_back(e.path);
    return out;
}

// The receipt as the tool wrote it, or false when it is not one of its installed receipts for this folder.
bool readOneReceipt(const std::wstring& gameDir, const std::wstring& path, ToolReceipt* out) {
    const std::string text = readTextFile(path, 1u << 20);
    if (text.empty()) return false;
    Json root;
    if (!JsonReader(text).parseDocument(&root) || root.kind != Json::Kind::Object) return false;
    const std::string kind = stringOf(root.member("kind"));
    const bool native = kind == "edvr-native-openxr";
    if (!native && kind != "edvr-flat") return false;
    const Json* version = root.member("version");
    if (!version || version->kind != Json::Kind::Number) return false;
    if (version->text != "1" && version->text != "2") return false;
    if (version->text == "1" && !native) return false;   // the flat kind has no version 1
    if (stringOf(root.member("state")) != "installed") return false;
    const std::wstring target = fromUtf8(stringOf(root.member("target")));
    if (target.empty() || !sameFolder(target, gameDir)) return false;
    const Json* files = root.member("files");
    if (!files || files->kind != Json::Kind::Array) return false;

    ToolReceipt receipt;
    receipt.path = path;
    receipt.native = native;
    for (const Json& entry : files->values) {
        if (entry.kind != Json::Kind::Object) return false;
        ToolReceiptFile file;
        file.key = stringOf(entry.member("key"));
        file.target = fromUtf8(stringOf(entry.member("target")));
        file.backup = fromUtf8(stringOf(entry.member("backup")));
        file.beforeSha = stringOf(entry.member("before_sha256"));
        file.installedSha = stringOf(entry.member("installed_sha256"));
        receipt.files.push_back(file);
    }
    *out = receipt;
    return true;
}

}  // namespace

std::vector<ToolReceipt> readToolReceipts(const std::wstring& gameDir) {
    std::vector<ToolReceipt> out;
    for (const ReceiptNames* family : {&kNativeReceipt, &kFlatReceipt}) {
        const std::vector<std::wstring> paths = receiptPathsNewestFirst(gameDir, *family);
        ToolReceipt receipt;
        if (!paths.empty() && readOneReceipt(gameDir, paths.front(), &receipt)) out.push_back(receipt);
    }
    return out;
}

std::vector<ToolReceipt> readNativeReceiptHistory(const std::wstring& gameDir) {
    std::vector<ToolReceipt> out;
    const std::vector<std::wstring> paths = receiptPathsNewestFirst(gameDir, kNativeReceipt);
    for (size_t i = 1; i < paths.size(); ++i) {
        ToolReceipt receipt;
        if (readOneReceipt(gameDir, paths[i], &receipt)) out.push_back(receipt);
    }
    return out;
}

std::wstring stateDirPath(const std::wstring& gameDir) {
    return joinPath(gameDir, L"edup_install");
}
std::wstring statePath(const std::wstring& gameDir) {
    return joinPath(stateDirPath(gameDir), L"state.ini");
}
std::wstring baseIniPath(const std::wstring& gameDir) {
    return joinPath(stateDirPath(gameDir), L"edup.ini.base");
}
std::wstring flatBaseIniPath(const std::wstring& gameDir) {
    return joinPath(stateDirPath(gameDir), L"edup-flat.ini.base");
}
std::wstring backupRootPath(const std::wstring& gameDir) {
    return joinPath(gameDir, L"edup_backup");
}

std::wstring legacyStateDirPath(const std::wstring& gameDir) {
    return joinPath(gameDir, L"edvr_install");
}
std::wstring legacyStatePath(const std::wstring& gameDir) {
    return joinPath(legacyStateDirPath(gameDir), L"state.ini");
}
std::wstring legacyBaseIniPath(const std::wstring& gameDir) {
    return joinPath(legacyStateDirPath(gameDir), L"edvr.ini.base");
}
std::wstring legacyFlatBaseIniPath(const std::wstring& gameDir) {
    return joinPath(legacyStateDirPath(gameDir), L"edvr-flat.ini.base");
}
std::wstring legacyBackupRootPath(const std::wstring& gameDir) {
    return joinPath(gameDir, L"edvr_backup");
}

std::string recordedScope(const InstallState& state) {
    if (!state.scope.empty()) return state.scope;
    if (state.profile == "flat") return "flat";
    if (state.profile == "vr") return "both";
    return std::string();
}

// The settings files a scope installs: edup.ini for vr and both, edup-flat.ini for flat and both.
bool scopeHasVrIni(const std::string& scope) { return scope != "flat"; }
bool scopeHasFlatIni(const std::string& scope) { return scope != "vr"; }

const wchar_t* settingsLeafFor(const std::string& profile) {
    return profile == "flat" ? L"edup-flat.ini" : L"edup.ini";
}
std::wstring settingsPathFor(const std::wstring& dir, const std::string& profile) {
    return joinPath(dir, settingsLeafFor(profile));
}

std::wstring settingsPresetDir(const std::wstring& dir, const std::string& profile) {
    if (dir.empty() || (profile != "vr" && profile != "flat")) return {};
    return joinPath(joinPath(dir, L"presets"), fromUtf8(profile));
}

std::wstring savedDefaultPath(const std::wstring& dir, const std::string& profile) {
    const std::wstring presets = settingsPresetDir(dir, profile);
    return presets.empty() ? std::wstring() : joinPath(presets, L"default.ini");
}

std::wstring activePresetNamePath(const std::wstring& dir, const std::string& profile) {
    const std::wstring presets = settingsPresetDir(dir, profile);
    return presets.empty() ? std::wstring() : joinPath(presets, L"active.txt");
}

std::wstring activePresetAppliedPath(const std::wstring& dir, const std::string& profile) {
    const std::wstring presets = settingsPresetDir(dir, profile);
    return presets.empty() ? std::wstring() : joinPath(presets, L"active.ini");
}

bool sameSettingsIgnoringChain(const std::string& a, const std::string& b) {
    if (a == b) return true;
    auto activeKeys = [](const std::string& text) {
        std::map<std::string, std::string> keys;
        const IniDoc doc = iniParse(text);
        for (const IniLine& line : doc.lines) {
            if (line.kind != LineKind::Key) continue;
            std::string dotted = dottedName(line.section, line.key);
            for (char& ch : dotted) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
            if (dotted == "advanced.real_dll") continue;
            keys[std::move(dotted)] = line.value;
        }
        return keys;
    };
    return activeKeys(a) == activeKeys(b);
}
const wchar_t* legacySettingsLeafFor(const std::string& profile) {
    return profile == "flat" ? L"edvr-flat.ini" : L"edvr.ini";
}
std::wstring legacySettingsPathFor(const std::wstring& dir, const std::string& profile) {
    return joinPath(dir, legacySettingsLeafFor(profile));
}

std::string utcNow() {
    SYSTEMTIME st{};
    GetSystemTime(&st);
    char buf[32];
    sprintf_s(buf, "%04u-%02u-%02uT%02u:%02u:%02uZ", st.wYear, st.wMonth, st.wDay, st.wHour,
              st.wMinute, st.wSecond);
    return std::string(buf);
}

std::wstring timestampName() {
    SYSTEMTIME st{};
    GetLocalTime(&st);
    wchar_t buf[32];
    _snwprintf_s(buf, _TRUNCATE, L"%04u%02u%02u-%02u%02u%02u", st.wYear, st.wMonth, st.wDay,
                 st.wHour, st.wMinute, st.wSecond);
    return std::wstring(buf);
}

bool recordTargetIsSafe(const FileRecord& record, std::string* why) {
    if (record.root != "game" && record.root != "openvr") {
        if (why) *why = "unknown root";
        return false;
    }
    // The manifest's own target check, with the behaviour the record says the file was placed under: a hand-edited record is no looser
    // than a manifest (it may not name a reserved file, nor a chain record anything but d3d11.dll).
    bool known = false;
    ExistingMode mode = ExistingMode::Replace;
    for (const ExistingMode candidate : {ExistingMode::Replace, ExistingMode::Owned, ExistingMode::Chain, ExistingMode::Runtime,
                                         ExistingMode::Settings, ExistingMode::OptIn}) {
        if (record.existing == existingName(candidate)) { mode = candidate; known = true; }
    }
    if (!known) {
        if (why) *why = "unknown behaviour";
        return false;
    }
    ManifestTarget target;
    target.root = record.root == "openvr" ? TargetRoot::Openvr : TargetRoot::Game;
    target.path = record.path;
    return targetAllowed(target, mode, why);
}

namespace {

// A file id as the manifest spells it: [a-z0-9_]{1,32}. The id is part of a section name, so nothing else is let through.
bool validRecordId(const std::string& id) {
    if (id.empty() || id.size() > 32) return false;
    for (const char c : id) {
        if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_')) return false;
    }
    return true;
}

bool knownExisting(const std::string& name) {
    for (const ExistingMode mode : {ExistingMode::Replace, ExistingMode::Owned, ExistingMode::Chain, ExistingMode::Runtime,
                                    ExistingMode::Settings, ExistingMode::OptIn})
        if (name == existingName(mode)) return true;
    return false;
}

// What an installer 0.22 or launcher 0.1.0 state.ini keeps of each payload file: a hash in a component section, and nothing that says
// where the file went or how it was treated, because the installer knew those by name. The table is that knowledge, written down once:
// the file ids of schema 2's first manifest, the place and behaviour the planner always gave them, and the one or two fields that held
// the hash (the older field first, then the [native] copy a later version added). state.cpp's serializeState writes the same fields
// from the records, so a downgrade and tools\install_edup.py's flat-receipt check still find them.
struct LegacyKey { const char* section; const char* key; };
struct LegacySlot {
    const char* id;
    const char* root;
    const char* path;
    const char* existing;
    LegacyKey   keys[2];
};
const LegacySlot kLegacySlots[] = {
    {"graphics",         "game",   "d3d11.dll",                 "chain",   {{"d3d11", "sha256"}, {"native", "graphics_sha256"}}},
    {"runtime",          "openvr", "openvr_api.dll",            "runtime", {{"openvr", "sha256"}, {"native", "runtime_sha256"}}},
    {"openxr_loader",    "openvr", "openxr_loader.dll",         "replace", {{"native", "loader_sha256"}, {nullptr, nullptr}}},
    {"openxr_license",   "openvr", "OPENXR-LOADER-LICENSE.txt", "replace", {{"native", "license_sha256"}, {nullptr, nullptr}}},
    {"dlss",             "game",   "nvngx_dlss.dll",            "owned",   {{"ngx", "sha256"}, {nullptr, nullptr}}},
    {"xess",             "game",   "libxess.dll",               "owned",   {{"xess", "sha256"}, {nullptr, nullptr}}},
    {"xess_license",     "game",   "INTEL-XESS-LICENSE.txt",    "owned",   {{"xess", "license_sha256"}, {nullptr, nullptr}}},
    {"xess_third_party", "game",   "INTEL-XESS-THIRD-PARTY.txt", "owned",  {{"xess", "third_party_sha256"}, {nullptr, nullptr}}},
};

// Reads a record-less state.ini into file records. What a record needs and an old file cannot say is taken from the historical layout
// above (every file at its table place, treated as the planner treated it). What it cannot recover: the copy of a foreign file a file
// displaced (before_sha256 and backup stay empty) except for the VR runtime, whose original was always kept beside it under orig_name,
// and the settings digest of a "both" install, which names only the VR file's. Installer 0.22 wrote the hashes of what it placed, and
// that is the only thing the planner asks of a record.
void migrateLegacyRecords(const IniDoc& doc, InstallState* s) {
    auto get = [&](const char* section, const char* key) -> std::string {
        const IniLine* l = doc.findKey(section, key);
        return l ? l->value : std::string();
    };
    for (const LegacySlot& slot : kLegacySlots) {
        std::string sha;
        for (const LegacyKey& k : slot.keys) {
            if (!k.section) continue;
            sha = get(k.section, k.key);
            if (!sha.empty()) break;
        }
        if (sha.empty()) continue;
        FileRecord r;
        r.id = slot.id;
        r.root = slot.root;
        r.path = slot.path;
        r.existing = slot.existing;
        r.sha256 = sha;
        if (r.id == "runtime" && !s->openvrOrigSha.empty() && !s->openvrDir.empty() && !s->openvrOrigName.empty()) {
            r.beforeSha256 = s->openvrOrigSha;
            r.backup = s->openvrDir + L"\\" + s->openvrOrigName;
        }
        s->put(r);
    }
    // The settings digest names the file the scope manages: the VR file for vr and both, the flat file for flat.
    if (!s->iniSha.empty()) {
        FileRecord r;
        const bool flat = s->scope == "flat";
        r.id = flat ? "settings_flat" : "settings_vr";
        r.root = "game";
        r.path = flat ? "edup-flat.ini" : "edup.ini";
        r.existing = "settings";
        r.sha256 = s->iniSha;
        s->put(r);
    }
}

}  // namespace

InstallState parseState(const std::string& text) {
    InstallState s;
    if (text.empty()) return s;
    const IniDoc doc = iniParse(text);

    auto get = [&](const char* section, const char* key) -> std::string {
        const IniLine* l = doc.findKey(section, key);
        return l ? l->value : std::string();
    };

    s.edvrVersion = get("edvr", "version");
    s.installedUtc = get("edvr", "installed_utc");
    s.profile = get("edvr", "profile");
    if (s.profile.empty()) s.profile = "vr";
    s.scope = get("edvr", "scope");
    if (s.scope.empty()) s.scope = recordedScope(s);   // a record from before scopes: its profile says which
    s.descriptorSha = get("edvr", "descriptor_sha256");
    s.components = get("edvr", "components");
    s.storeSource = edvr::canonicalMirrorSource(fromUtf8(get("edvr", "store_source")));
    s.openvrDir = fromUtf8(get("edvr", "openvr_dir"));

    s.chainTarget = fromUtf8(get("d3d11", "chain_target"));
    s.chainMod = fromUtf8(get("d3d11", "chain_mod"));

    s.openvrOrigName = fromUtf8(get("openvr", "orig_name"));
    s.openvrOrigSha = get("openvr", "orig_sha256");

    s.iniSha = get("ini", "sha256");
    s.nativeConfigSha = get("native", "config_sha256");
    s.nativeOriginalName = fromUtf8(get("native", "original_name"));
    s.nativeOriginalSha = get("native", "original_sha256");

    // Earlier #250 branch builds wrote a single `saved = 1` flag covering
    // load_library_redirect, allow_platform_update, and upscaling. Migrate that
    // legacy shape into the per-key backup flags so opt-out/uninstall restores it.
    const bool legacyCompatSaved = get("edhm_d3dx_backup", "saved") == "1";
    if (legacyCompatSaved || get("edhm_d3dx_backup", "load_library_redirect_saved") == "1") {
        s.edhmD3dxBackup.loadLibraryRedirectSaved = true;
        s.edhmD3dxBackup.loadLibraryRedirect.present = get("edhm_d3dx_backup", "load_library_redirect_present") == "1";
        s.edhmD3dxBackup.loadLibraryRedirect.value = get("edhm_d3dx_backup", "load_library_redirect");
    }
    if (legacyCompatSaved || get("edhm_d3dx_backup", "allow_platform_update_saved") == "1") {
        s.edhmD3dxBackup.allowPlatformUpdateSaved = true;
        s.edhmD3dxBackup.allowPlatformUpdate.present = get("edhm_d3dx_backup", "allow_platform_update_present") == "1";
        s.edhmD3dxBackup.allowPlatformUpdate.value = get("edhm_d3dx_backup", "allow_platform_update");
    }
    if (legacyCompatSaved || get("edhm_d3dx_backup", "upscaling_saved") == "1") {
        s.edhmD3dxBackup.upscalingSaved = true;
        s.edhmD3dxBackup.upscaling.present = get("edhm_d3dx_backup", "upscaling_present") == "1";
        s.edhmD3dxBackup.upscaling.value = get("edhm_d3dx_backup", "upscaling");
    }
    if (get("edhm_d3dx_backup", "logging_reload_saved") == "1") {
        s.edhmD3dxBackup.loggingReloadSaved = true;
        s.edhmD3dxBackup.showReloadMessage.present = get("edhm_d3dx_backup", "show_reload_message_present") == "1";
        s.edhmD3dxBackup.showReloadMessage.value = get("edhm_d3dx_backup", "show_reload_message");
    }
    if (get("edhm_d3dx_backup", "logging_warnings_saved") == "1") {
        s.edhmD3dxBackup.loggingWarningsSaved = true;
        s.edhmD3dxBackup.showWarnings.present = get("edhm_d3dx_backup", "show_warnings_present") == "1";
        s.edhmD3dxBackup.showWarnings.value = get("edhm_d3dx_backup", "show_warnings");
    }
    s.edhmExternalSha = get("edhm", "external_sha256");

    // The per-file records. A record written by this installer has [file.<id>] sections and they are all that is read. One written
    // before them (installer 0.22, launcher 0.1.0) has none, and is read into records from its component fields.
    bool haveRecordSections = false;
    std::vector<std::string> sections;   // each [file.*] section once, in the order the file has them
    for (const IniLine& l : doc.lines) {
        if (l.section.compare(0, 5, "file.") != 0) continue;
        haveRecordSections = true;
        if (std::find(sections.begin(), sections.end(), l.section) == sections.end()) sections.push_back(l.section);
    }
    if (haveRecordSections) {
        for (const std::string& section : sections) {
            FileRecord r;
            r.id = section.substr(5);
            r.root = get(section.c_str(), "root");
            r.path = get(section.c_str(), "path");
            r.existing = get(section.c_str(), "existing");
            r.sha256 = get(section.c_str(), "sha256");
            r.beforeSha256 = get(section.c_str(), "before_sha256");
            r.backup = fromUtf8(get(section.c_str(), "backup"));
            std::string why;
            if (!validRecordId(r.id) || !knownExisting(r.existing) || !recordTargetIsSafe(r, &why)) {
                s.refusedRecords.push_back(r.id);
                continue;
            }
            s.put(r);
        }
    } else {
        migrateLegacyRecords(doc, &s);
    }

    // A record with no version is not a record; it is a file that happens to
    // parse. Everything downstream keys off `present`, so it has to mean
    // "written by this installer", not "the parse did not fail".
    s.present = !s.edvrVersion.empty() || !s.files.empty();
    return s;
}

InstallState readState(const std::wstring& gameDir) {
    std::string text = readTextFile(statePath(gameDir));
    if (text.empty()) text = readTextFile(legacyStatePath(gameDir));
    InstallState s = parseState(text);
    s.hasBaseIni = fileExists(baseIniPath(gameDir)) || fileExists(legacyBaseIniPath(gameDir));
    return s;
}

std::string serializeState(const InstallState& state) {
    std::string out;
    out += "# ED-UP install record. Written by the installer; read by it on the next run.\r\n";
    out += "# Deleting this file loses nothing the game needs -- it only makes the\r\n";
    out += "# installer fall back to guessing what a previous run did.\r\n";
    out += "\r\n[edvr]\r\n";
    out += "version = " + state.edvrVersion + "\r\n";
    out += "installed_utc = " + state.installedUtc + "\r\n";
    out += "profile = " + state.profile + "\r\n";
    out += "scope = " + recordedScope(state) + "\r\n";
    out += "descriptor_sha256 = " + state.descriptorSha + "\r\n";
    out += "components = " + state.components + "\r\n";
    const std::wstring source = edvr::canonicalMirrorSource(state.storeSource);
    if (!source.empty()) out += "store_source = " + toUtf8(source) + "\r\n";
    out += "openvr_dir = " + toUtf8(state.openvrDir) + "\r\n";

    // One section per file placed, keyed by the manifest's file id. These are what the planner reads.
    for (const FileRecord& f : state.files) {
        out += "\r\n[file." + f.id + "]\r\n";
        out += "root = " + f.root + "\r\n";
        out += "path = " + f.path + "\r\n";
        out += "existing = " + f.existing + "\r\n";
        out += "sha256 = " + f.sha256 + "\r\n";
        if (!f.beforeSha256.empty()) out += "before_sha256 = " + f.beforeSha256 + "\r\n";
        if (!f.backup.empty()) out += "backup = " + toUtf8(f.backup) + "\r\n";
    }

    // The component sections an installer 0.22 and tools\install_edup.py's flat-receipt check read, written from the records
    // (kLegacySlots is the same mapping). A reader that knows the records ignores them.
    const std::string graphicsSha = state.shaOf("graphics");
    const std::string runtimeSha = state.shaOf("runtime");
    out += "\r\n[d3d11]\r\n";
    out += "sha256 = " + graphicsSha + "\r\n";
    out += "chain_target = " + toUtf8(state.chainTarget) + "\r\n";
    out += "chain_mod = " + toUtf8(state.chainMod) + "\r\n";

    out += "\r\n[openvr]\r\n";
    out += "sha256 = " + runtimeSha + "\r\n";
    out += "orig_name = " + toUtf8(state.openvrOrigName) + "\r\n";
    out += "orig_sha256 = " + state.openvrOrigSha + "\r\n";

    out += "\r\n[ngx]\r\n";
    out += "sha256 = " + state.shaOf("dlss") + "\r\n";
    out += "\r\n[xess]\r\n";
    out += "sha256 = " + state.shaOf("xess") + "\r\n";
    out += "license_sha256 = " + state.shaOf("xess_license") + "\r\n";
    out += "third_party_sha256 = " + state.shaOf("xess_third_party") + "\r\n";

    out += "\r\n[ini]\r\n";
    out += "sha256 = " + state.iniSha + "\r\n";
    out += "\r\n[native]\r\n";
    out += "graphics_sha256 = " + graphicsSha + "\r\n";
    out += "runtime_sha256 = " + runtimeSha + "\r\n";
    out += "loader_sha256 = " + state.shaOf("openxr_loader") + "\r\n";
    out += "license_sha256 = " + state.shaOf("openxr_license") + "\r\n";
    out += "config_sha256 = " + state.nativeConfigSha + "\r\n";
    out += "original_name = " + toUtf8(state.nativeOriginalName) + "\r\n";
    out += "original_sha256 = " + state.nativeOriginalSha + "\r\n";
    if (state.edhmD3dxBackup.anySaved()) {
        auto clean = [](const std::string& v) {
            std::string r;
            for (char c : v) if (c != '\r' && c != '\n') r.push_back(c);
            return r;
        };
        out += "\r\n[edhm_d3dx_backup]\r\n";
        if (state.edhmD3dxBackup.loadLibraryRedirectSaved) {
            out += "load_library_redirect_saved = 1\r\n";
            out += std::string("load_library_redirect_present = ") +
                   (state.edhmD3dxBackup.loadLibraryRedirect.present ? "1" : "0") + "\r\n";
            if (state.edhmD3dxBackup.loadLibraryRedirect.present)
                out += "load_library_redirect = " + clean(state.edhmD3dxBackup.loadLibraryRedirect.value) + "\r\n";
        }
        if (state.edhmD3dxBackup.allowPlatformUpdateSaved) {
            out += "allow_platform_update_saved = 1\r\n";
            out += std::string("allow_platform_update_present = ") + (state.edhmD3dxBackup.allowPlatformUpdate.present ? "1" : "0") + "\r\n";
            if (state.edhmD3dxBackup.allowPlatformUpdate.present)
                out += "allow_platform_update = " + clean(state.edhmD3dxBackup.allowPlatformUpdate.value) + "\r\n";
        }
        if (state.edhmD3dxBackup.upscalingSaved) {
            out += "upscaling_saved = 1\r\n";
            out += std::string("upscaling_present = ") + (state.edhmD3dxBackup.upscaling.present ? "1" : "0") + "\r\n";
            if (state.edhmD3dxBackup.upscaling.present)
                out += "upscaling = " + clean(state.edhmD3dxBackup.upscaling.value) + "\r\n";
        }
        if (state.edhmD3dxBackup.loggingReloadSaved) {
            out += "logging_reload_saved = 1\r\n";
            out += std::string("show_reload_message_present = ") + (state.edhmD3dxBackup.showReloadMessage.present ? "1" : "0") + "\r\n";
            if (state.edhmD3dxBackup.showReloadMessage.present)
                out += "show_reload_message = " + clean(state.edhmD3dxBackup.showReloadMessage.value) + "\r\n";
        }
        if (state.edhmD3dxBackup.loggingWarningsSaved) {
            out += "logging_warnings_saved = 1\r\n";
            out += std::string("show_warnings_present = ") + (state.edhmD3dxBackup.showWarnings.present ? "1" : "0") + "\r\n";
            if (state.edhmD3dxBackup.showWarnings.present)
                out += "show_warnings = " + clean(state.edhmD3dxBackup.showWarnings.value) + "\r\n";
        }
    }
    if (!state.edhmExternalSha.empty()) {
        out += "\r\n[edhm]\r\n";
        out += "external_sha256 = " + state.edhmExternalSha + "\r\n";
    }
    return out;
}

}  // namespace edvr::installer
