#include "settings.h"

#include <windows.h>

#include <algorithm>
#include <cwctype>
#include <filesystem>
#include <iterator>
#include <utility>

#include "detect.h"
#include "mirror.h"
#include "../common/flat_profile_keys.h"
#include "../common/hotkey.h"
#include "../common/iniedit.h"
#include "../common/native_reflex_setting.h"
#include "state.h"

namespace edvr::installer {
namespace {

#include "settings_schema.inc"  // generated: kSettings[]

constexpr wchar_t kPresetPrefix[] = L"preset-";
constexpr wchar_t kPresetSuffix[] = L".ini";
constexpr size_t kSettingsLimit = 4u << 20;
constexpr const char* kChainKey = "advanced.real_dll";

bool validPresetName(const std::wstring& name) {
    return !name.empty() && name.size() <= 60 && _wcsicmp(name.c_str(), L"Default") != 0 &&
           !std::iswspace(name.front()) && !std::iswspace(name.back()) &&
           name.find_first_of(L"<>:\"/\\|?*") == std::wstring::npos &&
           std::none_of(name.begin(), name.end(), [](wchar_t ch) { return ch < L' ' || ch == 127; });
}

std::wstring presetPath(const std::wstring& dir, const std::wstring& name) {
    return dir.empty() ? std::wstring() : joinPath(dir, kPresetPrefix + name + kPresetSuffix);
}

bool regularPreset(DWORD attributes) {
    return attributes != INVALID_FILE_ATTRIBUTES &&
           !(attributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT));
}

bool insideSettings(const std::wstring& root, const std::wstring& path) {
    return !path.empty() && targetStaysInside(root, path);
}

std::string readSettings(const std::wstring& path) {
    std::string text;
    return readFileBytes(path, &text, kSettingsLimit) ? std::move(text) : std::string();
}

std::wstring fallbackSettingsPathFor(const std::wstring& gameDir, const std::wstring& settingsDir,
                                     const std::string& profile) {
    const std::wstring livePath = settingsPathFor(settingsDir, profile);
    const std::wstring legacyMirror = legacyMirrorDirFor(settingsDir);
    const std::wstring fallbacks[] = {
        settingsPathFor(gameDir, profile),
        legacySettingsPathFor(gameDir, profile),
        legacySettingsPathFor(settingsDir, profile),
        legacyMirror.empty() ? std::wstring() : legacySettingsPathFor(legacyMirror, profile),
    };
    for (const std::wstring& path : fallbacks) {
        if (!path.empty() && _wcsicmp(path.c_str(), livePath.c_str()) != 0 && fileExists(path)) return path;
    }
    return {};
}

std::string readPreset(const std::wstring& root, const std::wstring& path) {
    return insideSettings(root, path) && regularPreset(GetFileAttributesW(path.c_str())) ?
               readSettings(path) : std::string();
}

bool writableRegularOrAbsent(const std::wstring& root, const std::wstring& path) {
    if (!insideSettings(root, path)) return false;
    const DWORD attrs = GetFileAttributesW(path.c_str());
    if (attrs == INVALID_FILE_ATTRIBUTES) {
        const DWORD err = GetLastError();
        return err == ERROR_FILE_NOT_FOUND || err == ERROR_PATH_NOT_FOUND;
    }
    return regularPreset(attrs) && !(attrs & FILE_ATTRIBUTE_READONLY);
}

bool publishPreset(const std::wstring& path, const std::string& text, std::string* error) {
    // Stage a complete file and rename without replacement. A second writer
    // must not overwrite a preset (or the preserved Default) with the same name.
    const std::wstring staged = path + L".staged-" + std::to_wstring(GetCurrentProcessId()) +
                                L"-" + std::to_wstring(GetCurrentThreadId());
    std::wstring why;
    if (!writeFileAtomic(staged, text, &why)) {
        *error = toUtf8(why);
        return false;
    }
    if (MoveFileExW(staged.c_str(), path.c_str(), MOVEFILE_WRITE_THROUGH)) return true;
    const DWORD code = GetLastError();
    DeleteFileW(staged.c_str());
    *error = code == ERROR_ALREADY_EXISTS || code == ERROR_FILE_EXISTS
                 ? "A preset with that name already exists."
                 : "The settings file could not be created (error " + std::to_string(code) + ").";
    return false;
}

}  // namespace

std::vector<Choice> splitChoices(const char* packed) {
    std::vector<Choice> out;
    if (!packed || !*packed) return out;
    std::string current;
    auto flush = [&]() {
        if (current.empty()) return;
        Choice choice;
        const size_t equals = current.find('=');
        if (equals == std::string::npos) {
            choice.value = current;
            choice.label = current;
        } else {
            choice.value = current.substr(0, equals);
            choice.label = current.substr(equals + 1);
        }
        out.push_back(choice);
        current.clear();
    };
    for (const char* p = packed; *p; ++p) {
        if (*p == '|')
            flush();
        else
            current += *p;
    }
    flush();
    return out;
}

namespace {

// A number as somebody would write it: no trailing zeros, no ".0" on a whole
// one, and never scientific notation for the small values these settings use.
std::string tidyNumber(double value, int decimals) {
    char buffer[64];
    sprintf_s(buffer, "%.*f", decimals, value);
    std::string text = buffer;
    if (text.find('.') != std::string::npos) {
        while (!text.empty() && text.back() == '0') text.pop_back();
        if (!text.empty() && text.back() == '.') text.pop_back();
    }
    return text.empty() ? "0" : text;
}

bool asNumber(const std::string& text, double* out) {
    if (text.empty()) return false;
    char* end = nullptr;
    const double value = strtod(text.c_str(), &end);
    if (end == text.c_str()) return false;
    while (end && *end == ' ') ++end;
    if (end && *end != '\0' && *end != '%') return false;
    *out = value;
    return true;
}

// 0, 0.0 and 0.00 are one value, and a row that calls a file saying "0.70"
// different from a recommendation of "0.7" is wrong about the only thing it
// was asked to know.
bool sameValue(const SettingDef& def, const std::string& a, const std::string& b) {
    if (a == b) return true;
    if (def.kind != SettingKind::Number) return false;
    double left = 0, right = 0;
    if (!asNumber(a, &left) || !asNumber(b, &right)) return false;
    const double difference = left > right ? left - right : right - left;
    return difference < 1e-9;
}

// The file's text, in the terms the window uses.
std::wstring showValue(const SettingDef& def, const std::string& fileValue) {
    if (!def.percent) return fromUtf8(fileValue);
    double value = 0;
    if (!asNumber(fileValue, &value)) return fromUtf8(fileValue);
    return fromUtf8(tidyNumber(value * 100.0, 1)) + L"%";
}

// Validates and canonicalises a hotkey value through the game's own parser and
// formatter (src/common/hotkey_text.cpp), so the desktop Settings tab accepts
// exactly the spellings the in-game runtime recognises. `allowBlank` is false
// for hotkey.menu so the menu key cannot be cleared from UI (matching edvr.ini
// and the in-game menu).
bool parseHotkeyText(const std::string& raw, bool allowBlank, std::string* out) {
    edvr::HotkeyBinding binding;
    if (!edvr::hotkeyParseBinding(raw.c_str(), &binding, true)) return false;
    if (binding.kind == edvr::HotkeyKind::None) {
        if (!allowBlank) return false;
        out->clear();
        return true;
    }
    char formatted[64]{};
    const size_t n = edvr::hotkeyFormatBinding(binding, formatted, sizeof(formatted));
    if (n == 0) return false;
    out->assign(formatted, n);
    return true;
}

}  // namespace

std::wstring SettingRow::shown() const {
    return def ? showValue(*def, value) : std::wstring();
}

std::wstring SettingRow::shownRecommended() const {
    return def ? showValue(*def, def->recommended) : std::wstring();
}

bool SettingRow::parseTyped(const std::wstring& typed, std::string* fileValue) const {
    if (!def) return false;
    const std::string text = toUtf8(typed);
    if (def->kind == SettingKind::Text) {
        if (def->section && strcmp(def->section, "hotkey") == 0) {
            const bool allowBlank = !(def->key && strcmp(def->key, "menu") == 0);
            return parseHotkeyText(text, allowBlank, fileValue);
        }
        *fileValue = text;
        return true;
    }
    double parsedNum = 0;
    if (!asNumber(text, &parsedNum)) return false;
    // "30", "30%" and "0.3" all mean the same thing on a percentage setting.
    // The last of those is what the file already holds, so a value that is
    // already a fraction is left alone rather than turned into 0.003.
    if (def->percent) {
        const bool typedAsFraction = text.find('%') == std::string::npos && parsedNum > 0.0 &&
                                     parsedNum <= 1.0 && text.find('.') != std::string::npos;
        if (!typedAsFraction) parsedNum /= 100.0;
    }
    *fileValue = tidyNumber(parsedNum, def->percent ? 4 : (def->precision > 0 ? 4 : 0));
    return true;
}

std::wstring SettingRow::helper() const {
    if (!def || def->kind == SettingKind::Toggle) return std::wstring();
    std::wstring text = L"default ";
    text += *def->shipped ? showValue(*def, def->shipped) : std::wstring(L"(empty)");
    if (*def->lo && *def->hi) {
        text += L"  \x00b7  " + showValue(*def, def->lo) + L" to " + showValue(*def, def->hi);
        // On a per-headset list the bounds are one entry's, and a bare number
        // in the box names no headset and is ignored. Say which it bounds
        // rather than inviting somebody to type the bound itself.
        if (def->headset) text += L" per headset";
    }
    return text;
}

const std::vector<SettingDef>& settingDefs() {
    static const std::vector<SettingDef> defs(
        kSettings, kSettings + sizeof(kSettings) / sizeof(kSettings[0]));
    return defs;
}

std::wstring settingsFolderFor(const std::wstring& gameDir, const std::wstring& mirrorDir,
                               const std::string& profile, bool allowLegacyFallback) {
    if (gameDir.empty() || mirrorDir.empty()) return {};
    if (dirExists(mirrorDir)) return mirrorDir;
    if (!allowLegacyFallback) return {};

    std::wstring path = fallbackSettingsPathFor(gameDir, mirrorDir, profile);
    if (path.empty() && profile == "flat") path = fallbackSettingsPathFor(gameDir, mirrorDir, "vr");
    return std::filesystem::path(path).parent_path().wstring();
}

bool ensureDirTreeRecursive(const std::wstring& path) {
    if (path.empty() || dirExists(path)) return true;
    const size_t slash = path.find_last_of(L"\\/");
    if (slash != std::wstring::npos && slash > 2) {
        if (!ensureDirTreeRecursive(path.substr(0, slash))) return false;
    }
    return CreateDirectoryW(path.c_str(), nullptr) != 0 ||
           (GetLastError() == ERROR_ALREADY_EXISTS && dirExists(path));
}

bool SettingsModel::load(const std::wstring& gameDir, const std::string& profile,
                         const std::wstring& settingsDir, const std::wstring& preset, bool draft) {
    m_gameDir = gameDir;
    m_settingsDir = settingsDir.empty() ? gameDir : settingsDir;
    m_backedUp = false;
    m_draft = draft || !preset.empty();
    m_profile = profile;
    m_preset = preset;
    m_iniPath = settingsPathFor(m_settingsDir, profile);
    m_sharedPath = profile == "flat" ? settingsPathFor(m_settingsDir, "vr") : std::wstring();
    const std::wstring directory = settingsPresetDir(m_settingsDir, profile);
    const std::wstring savedDefault = savedDefaultPath(m_settingsDir, profile);
    if (!preset.empty()) {
        m_iniPath = !directory.empty() && validPresetName(preset) ? presetPath(directory, preset) : std::wstring();
    } else if (!savedDefault.empty() && GetFileAttributesW(savedDefault.c_str()) != INVALID_FILE_ATTRIBUTES) {
        m_iniPath = savedDefault;
    }
    bool fromShared = false;
    m_text = currentText(&fromShared);
    m_savedText = m_draft ? m_text : std::string();
    if (m_iniPath != settingsPathFor(m_settingsDir, m_profile) && m_text.empty()) {
        m_loaded = false;
        m_rows.clear();
        m_error = "The settings preset could not be read.";
        return false;
    }
    m_loaded = true;
    m_error.clear();
    refreshRows();
    return true;
}

std::string SettingsModel::currentText(bool* fromShared) const {
    if (m_preset.empty() && m_iniPath == settingsPathFor(m_settingsDir, m_profile)) return liveText(fromShared);
    *fromShared = false;
    return readPreset(m_settingsDir, m_iniPath);
}

std::string SettingsModel::liveText(bool* fromShared) const {
    *fromShared = false;
    const std::wstring livePath = settingsPathFor(m_settingsDir, m_profile);
    if (fileExists(livePath)) return readSettings(livePath);

    // Fallback before migration: check legacy locations for this profile's own file.
    if (const std::wstring fallback = fallbackSettingsPathFor(m_gameDir, m_settingsDir, m_profile);
        !fallback.empty()) return readSettings(fallback);

    if (!m_sharedPath.empty()) {
        // A flat install that still inherits the VR file should seed its own
        // settings from VR's Default while a named VR preset is active.
        if (!activePreset(m_settingsDir, "vr").empty()) {
            const std::wstring sharedDefault = savedDefaultPath(m_settingsDir, "vr");
            if (const std::string shared = readPreset(m_settingsDir, sharedDefault); !shared.empty()) {
                *fromShared = true;
                return shared;
            }
        }
        if (fileExists(m_sharedPath)) {
            *fromShared = true;
            return readSettings(m_sharedPath);
        }
        if (const std::wstring fallback = fallbackSettingsPathFor(m_gameDir, m_settingsDir, "vr");
            !fallback.empty()) {
            *fromShared = true;
            return readSettings(fallback);
        }
    }
    return std::string();
}

std::vector<std::wstring> SettingsModel::listPresets(const std::wstring& settingsDir, const std::string& profile) {
    const std::wstring dir = settingsPresetDir(settingsDir, profile);
    std::vector<std::wstring> names;
    if (!insideSettings(settingsDir, savedDefaultPath(settingsDir, profile))) return names;
    constexpr size_t prefixLength = std::size(kPresetPrefix) - 1;
    constexpr size_t suffixLength = std::size(kPresetSuffix) - 1;
    WIN32_FIND_DATAW data{};
    HANDLE search = FindFirstFileW(joinPath(dir, L"preset-*.ini").c_str(), &data);
    if (search == INVALID_HANDLE_VALUE) return names;
    do {
        const std::wstring file = data.cFileName;
        if (!regularPreset(data.dwFileAttributes) || file.size() <= prefixLength + suffixLength ||
            _wcsnicmp(file.c_str(), kPresetPrefix, prefixLength) != 0 ||
            _wcsicmp(file.c_str() + file.size() - suffixLength, kPresetSuffix) != 0) continue;
        const std::wstring name = file.substr(prefixLength, file.size() - prefixLength - suffixLength);
        if (validPresetName(name)) names.push_back(name);
    } while (FindNextFileW(search, &data));
    FindClose(search);
    std::sort(names.begin(), names.end(),
              [](const std::wstring& a, const std::wstring& b) { return _wcsicmp(a.c_str(), b.c_str()) < 0; });
    return names;
}

bool SettingsModel::savePreset(const std::wstring& name) {
    m_error.clear();
    if (!validPresetName(name)) {
        m_error = "Use a name of up to 60 characters without slashes, reserved punctuation, or surrounding spaces. Default is reserved.";
        return false;
    }
    const std::wstring dir = settingsPresetDir(m_settingsDir, m_profile);
    const std::wstring path = presetPath(dir, name);
    bool fromShared = false;
    const std::string text = !m_loaded ? std::string() : m_draft ? m_text : currentText(&fromShared);
    if (dir.empty() || text.empty()) {
        m_error = "There are no settings to save. Install ED-UP for this mode first.";
        return false;
    }
    if (!insideSettings(m_settingsDir, path) || !ensureDirTreeRecursive(dir)) {
        m_error = "Could not create the settings presets folder.";
        return false;
    }
    return publishPreset(path, text, &m_error);
}

bool SettingsModel::removePreset(const std::wstring& name) {
    m_error.clear();
    const std::wstring dir = settingsPresetDir(m_settingsDir, m_profile);
    if (!dir.empty() && validPresetName(name)) {
        const std::wstring path = presetPath(dir, name);
        if (insideSettings(m_settingsDir, path) && regularPreset(GetFileAttributesW(path.c_str())) &&
            DeleteFileW(path.c_str())) return true;
    }
    m_error = "The settings preset could not be removed.";
    return false;
}

bool SettingsModel::writesLive() const {
    return m_loaded && !m_draft && m_iniPath == settingsPathFor(m_settingsDir, m_profile);
}

std::wstring SettingsModel::activePreset(const std::wstring& settingsDir, const std::string& profile) {
    if (readPreset(settingsDir, savedDefaultPath(settingsDir, profile)).empty()) return {};
    std::string raw = readPreset(settingsDir, activePresetNamePath(settingsDir, profile));
    while (!raw.empty() && (raw.back() == '\r' || raw.back() == '\n')) raw.pop_back();
    const std::wstring name = fromUtf8(raw);
    return validPresetName(name) ? name : std::wstring();
}

bool SettingsModel::liveChangesSinceApplied(const std::wstring& gameDir, const std::string& profile,
                                            const std::wstring& settingsDir, std::wstring* activePresetOut) {
    const std::wstring root = settingsDir.empty() ? gameDir : settingsDir;
    const std::wstring active = activePreset(root, profile);
    if (active.empty()) return false;
    const std::string applied = readPreset(root, activePresetAppliedPath(root, profile));
    if (applied.empty()) return false;
    const std::wstring livePath = settingsPathFor(root, profile);
    const DWORD attrs = GetFileAttributesW(livePath.c_str());
    if (attrs == INVALID_FILE_ATTRIBUTES || (attrs & FILE_ATTRIBUTE_DIRECTORY)) return false;
    const std::string live = readSettings(livePath);
    if (live.empty() || sameSettingsIgnoringChain(live, applied)) return false;
    if (activePresetOut) *activePresetOut = active;
    return true;
}

bool SettingsModel::activatePreset(std::function<void(bool)>* finish,
                                   const ResolveLiveChanges& resolveLiveChanges) {
    m_error.clear();
    if (hasUnsavedChanges()) {
        m_error = "Save or discard your settings changes before playing.";
        return false;
    }
    const std::wstring defaultPath = savedDefaultPath(m_settingsDir, m_profile);
    if (defaultPath.empty()) return m_preset.empty();
    const std::wstring activeNamePath = activePresetNamePath(m_settingsDir, m_profile);
    const std::wstring activeAppliedPath = activePresetAppliedPath(m_settingsDir, m_profile);
    if (!insideSettings(m_settingsDir, defaultPath) || !insideSettings(m_settingsDir, activeNamePath) ||
        !insideSettings(m_settingsDir, activeAppliedPath)) {
        m_error = "The settings presets folder redirects outside the settings folder.";
        return false;
    }
    const DWORD defaultAttributes = GetFileAttributesW(defaultPath.c_str());
    const DWORD defaultError = defaultAttributes == INVALID_FILE_ATTRIBUTES ? GetLastError() : ERROR_SUCCESS;
    const bool haveDefault = regularPreset(defaultAttributes);
    const bool ordinaryDefault = m_preset.empty() &&
        (defaultError == ERROR_FILE_NOT_FOUND || defaultError == ERROR_PATH_NOT_FOUND);
    const std::wstring livePath = settingsPathFor(m_settingsDir, m_profile);
    const DWORD liveAttributes = GetFileAttributesW(livePath.c_str());
    const bool hadLive = liveAttributes != INVALID_FILE_ATTRIBUTES && !(liveAttributes & FILE_ATTRIBUTE_DIRECTORY);
    const std::wstring selectedPath = m_preset.empty() ? defaultPath : m_iniPath;
    std::string selected;
    if (ordinaryDefault) {
        // Without a backed-up Default the normal INI is already selected. The
        // exception is flat without an INI of its own while a named VR preset is active.
        if (m_profile != "flat" || hadLive || activePreset(m_settingsDir, "vr").empty() ||
            readPreset(m_settingsDir, savedDefaultPath(m_settingsDir, "vr")).empty()) {
            return true;
        }
    } else if ((selected = readPreset(m_settingsDir, selectedPath)).empty()) {
        m_error = "The selected settings could not be read. Choose another preset or restore the settings file.";
        return false;
    }
    bool fromShared = false;
    const std::string live = liveText(&fromShared);
    if (live.empty()) {
        m_error = "The game's settings could not be read. Repair the ED-UP install before using a preset.";
        return false;
    }
    if (ordinaryDefault) {
        if (!fromShared) return true;
        selected = live;
    }
    const std::string savedDefault = m_preset.empty() && haveDefault ? selected : std::string();

    // Detect in-game (F8) or external edits made to the live INI while a named preset was active,
    // ignoring installer-managed advanced.real_dll updates.
    const std::wstring prevActiveName = activePreset(m_settingsDir, m_profile);
    const std::string prevActiveNameText = readPreset(m_settingsDir, activeNamePath);
    const std::string prevActiveApplied = readPreset(m_settingsDir, activeAppliedPath);
    const bool liveChanged = haveDefault && !prevActiveName.empty() && !prevActiveApplied.empty() &&
                             hadLive && !sameSettingsIgnoringChain(live, prevActiveApplied);

    bool savedActivePreset = false;
    bool prevPresetExisted = false;
    std::wstring activePresetFile;
    std::string prevPresetText;
    std::string savedActivePresetText;
    if (liveChanged) {
        const LiveChangesAction action =
            resolveLiveChanges ? resolveLiveChanges(prevActiveName, m_preset) : LiveChangesAction::Cancel;
        if (action == LiveChangesAction::Cancel) {
            m_error = "Settings were changed in-game while a preset was active. Launch cancelled so those changes are not overwritten.";
            return false;
        }
        if (action == LiveChangesAction::KeepInPreset) {
            const std::wstring dir = settingsPresetDir(m_settingsDir, m_profile);
            activePresetFile = presetPath(dir, prevActiveName);
            if (!writableRegularOrAbsent(m_settingsDir, activePresetFile)) {
                m_error = "Could not save in-game changes back to the active preset.";
                return false;
            }
            const DWORD presetAttrs = GetFileAttributesW(activePresetFile.c_str());
            prevPresetExisted = regularPreset(presetAttrs);
            if (prevPresetExisted) {
                prevPresetText = readSettings(activePresetFile);
                const std::wstring backupDir = joinPath(joinPath(dir, L"backup"), L"settings-" + timestampName());
                const std::wstring backup = joinPath(backupDir, leafOf(activePresetFile));
                if (insideSettings(m_settingsDir, backup) && ensureDirTreeRecursive(backupDir)) {
                    CopyFileW(activePresetFile.c_str(), backup.c_str(), TRUE);
                }
            }
            std::wstring saveWhy;
            if (!ensureDirTreeRecursive(dir) || !writeFileAtomic(activePresetFile, live, &saveWhy)) {
                m_error = "Could not save in-game changes back to the active preset. " + toUtf8(saveWhy);
                return false;
            }
            savedActivePreset = true;
            savedActivePresetText = live;
            if (!m_preset.empty() && _wcsicmp(m_preset.c_str(), prevActiveName.c_str()) == 0) {
                selected = live;
            }
        }
    }

    const auto rollbackSavedPreset = [root = m_settingsDir, savedActivePreset, prevPresetExisted,
                                      activePresetFile, prevPresetText, savedActivePresetText]() {
        if (!savedActivePreset) return;
        if (readPreset(root, activePresetFile) != savedActivePresetText) return;
        if (prevPresetExisted) writeFileAtomic(activePresetFile, prevPresetText);
        else DeleteFileW(activePresetFile.c_str());
    };

    // The installer owns the shared mod chain. A flat INI that inherited it
    // must keep inheriting it even if the preset was saved from the VR file.
    const std::string chain = fromShared ? std::string() : iniValue(live, kChainKey, "");
    // Saved snapshots can predate the installed patch. Apply their values
    // through its template so moved keys and new defaults survive activation.
    const bool flat = m_profile == "flat";
    std::string installedTemplate = readSettings(flat ? flatBaseIniPath(m_gameDir) : baseIniPath(m_gameDir));
    if (installedTemplate.empty()) {
        installedTemplate = readSettings(flat ? legacyFlatBaseIniPath(m_gameDir) : legacyBaseIniPath(m_gameDir));
    }
    if (!installedTemplate.empty()) {
        selected = mergeIni(installedTemplate, selected, nullptr, {{kChainKey, chain}}, nullptr, "saved preset");
    } else if (iniValue(selected, kChainKey, "") != chain) {
        selected = mergeIni(selected, selected, &selected, {{kChainKey, chain}}, nullptr);
    }
    const bool changed = !hadLive || selected != live;
    if (changed && liveAttributes != INVALID_FILE_ATTRIBUTES && (liveAttributes & FILE_ATTRIBUTE_READONLY)) {
        rollbackSavedPreset();
        m_error = "The game's settings file is read-only. Clear read-only before applying a preset.";
        return false;
    }
    const bool activatingNamed = !m_preset.empty();
    if (activatingNamed &&
        (!writableRegularOrAbsent(m_settingsDir, activeNamePath) ||
         !writableRegularOrAbsent(m_settingsDir, activeAppliedPath))) {
        rollbackSavedPreset();
        m_error = "Could not record the active settings preset.";
        return false;
    }
    bool createdDefault = false;
    if (!ordinaryDefault && !haveDefault) {
        if (!ensureDirTreeRecursive(settingsPresetDir(m_settingsDir, m_profile))) {
            rollbackSavedPreset();
            m_error = "Could not create the settings presets folder.";
            return false;
        }
        createdDefault = publishPreset(defaultPath, live, &m_error);
        if (!createdDefault && readPreset(m_settingsDir, defaultPath) != live) {
            rollbackSavedPreset();
            return false;
        }
        m_error.clear();
    }
    const auto removeDefault = [root = m_settingsDir, defaultPath](const std::string& expected) {
        if (readPreset(root, defaultPath) == expected) DeleteFileW(defaultPath.c_str());
    };
    const auto removeIfRegular = [root = m_settingsDir](const std::wstring& path, const std::string& expected) {
        if (!insideSettings(root, path) || !regularPreset(GetFileAttributesW(path.c_str()))) return;
        if (expected.empty() || readSettings(path) == expected) DeleteFileW(path.c_str());
    };
    const auto restoreTracking = [root = m_settingsDir](const std::wstring& path, const std::string& written,
                                                        const std::string& previous) {
        if (readPreset(root, path) != written) return;
        if (!previous.empty()) writeFileAtomic(path, previous);
        else DeleteFileW(path.c_str());
    };
    std::wstring why;
    if (changed && !writeFileAtomic(livePath, selected, &why)) {
        if (createdDefault) removeDefault(live);
        rollbackSavedPreset();
        m_error = "Could not apply the settings preset. " + toUtf8(why);
        return false;
    }
    const std::string newActiveNameText = activatingNamed ? toUtf8(m_preset) : std::string();
    if (activatingNamed) {
        std::wstring trackWhy;
        if (!ensureDirTreeRecursive(settingsPresetDir(m_settingsDir, m_profile)) ||
            !writeFileAtomic(activeNamePath, newActiveNameText, &trackWhy) ||
            !writeFileAtomic(activeAppliedPath, selected, &trackWhy)) {
            restoreTracking(activeNamePath, newActiveNameText, prevActiveNameText);
            restoreTracking(activeAppliedPath, selected, prevActiveApplied);
            if (changed) {
                if (hadLive) writeFileAtomic(livePath, live);
                else DeleteFileW(livePath.c_str());
            }
            if (createdDefault) removeDefault(live);
            rollbackSavedPreset();
            m_error = "Could not record the active settings preset. " + toUtf8(trackWhy);
            return false;
        }
    }
    const auto complete = [removeDefault, removeIfRegular, restoreTracking, rollbackSavedPreset,
                           savedDefault, createdDefault, changed, hadLive, activatingNamed,
                           livePath, live, selected, activeNamePath, activeAppliedPath,
                           newActiveNameText, prevActiveNameText, prevActiveApplied](bool started) {
        if (started) {
            if (!savedDefault.empty()) {
                removeDefault(savedDefault);
                removeIfRegular(activeNamePath, prevActiveNameText);
                removeIfRegular(activeAppliedPath, prevActiveApplied);
            }
            return;
        }
        if (changed) {
            // Leave later edits alone and keep the recovery snapshot if restoring fails.
            if (readSettings(livePath) != selected) return;
            const bool restored = hadLive ? writeFileAtomic(livePath, live) : DeleteFileW(livePath.c_str()) != 0;
            if (!restored) return;
        }
        if (activatingNamed) {
            restoreTracking(activeNamePath, newActiveNameText, prevActiveNameText);
            restoreTracking(activeAppliedPath, selected, prevActiveApplied);
        }
        if (createdDefault) removeDefault(live);
        rollbackSavedPreset();
    };
    if (savedActivePreset && !m_preset.empty() && _wcsicmp(m_preset.c_str(), prevActiveName.c_str()) == 0 &&
        _wcsicmp(m_iniPath.c_str(), activePresetFile.c_str()) == 0) {
        m_text = live;
        m_savedText = m_draft ? live : std::string();
        refreshRows();
    }
    if (finish) *finish = complete;
    else complete(true);
    return true;
}

void SettingsModel::refreshRows() {
    m_rows.clear();
    // The flat selection shows the rows the flat profile reads (flat_profile_keys.h, the runtime's own list); the
    // VR selection shows every setting.
    const bool flatRows = m_profile == "flat";
    for (const SettingDef& def : settingDefs()) {
        if (flatRows) {
            const std::string dotted = std::string(def.section) + "." + def.key;
            // fix.temporal_aa is read by the flat runtime through Config::requestedTemporalMode, which skips the allow-list.
            if (!edvr::flatProfileReadsKey(dotted.c_str()) && dotted != "fix.temporal_aa") continue;
        } else {
            // XeSS Frame Generation cannot work under OpenXR: the flat selection's rows only (the settings the VR runtime never reads).
            const std::string vrDotted = std::string(def.section) + "." + def.key;
            if (vrDotted == "fix.xess_frame_generation" || vrDotted == "fix.xess_generated_frames") continue;
        }
        SettingRow row;
        row.def = &def;
        row.choices = splitChoices(def.choices);

        // What the file says, or -- for a setting the user's ini does not carry
        // at all -- what this build ships. An un-migrated file is read the way
        // the runtime reads it: through the moved-from map, ignoring an old
        // line that still carries its retired default (that is an un-updated
        // file, not a choice -- the field saw the window claim splash while
        // the runtime honoured a stale menu_backdrop = stock).
        const std::string dotted = std::string(def.section) + "." + def.key;
        const char* kAbsent = "\x01";
        row.value = iniValue(m_text, dotted, kAbsent);
        if (row.value == kAbsent) {
            row.value = def.shipped;
            for (const auto& mv : kMovedSettings) {
                if (!mv[0][0] || dotted != mv[1]) continue;
                const std::string oldValue = iniValue(m_text, mv[0], kAbsent);
                if (oldValue == kAbsent) continue;
                if (mv[2][0] && oldValue == mv[2]) continue;  // stale default
                row.value = oldValue;
                break;
            }
        }
        if (dotted == "fix.nvidia_reflex")
            row.value = native_reflex::modeWord(native_reflex::parseMode(row.value));
        row.isRecommended = sameValue(def, row.value, def.recommended);
        m_rows.push_back(row);
    }
}

bool SettingsModel::set(size_t index, const std::string& value) {
    if (index >= m_rows.size()) return false;
    const SettingDef& def = *m_rows[index].def;
    const std::string dotted = std::string(def.section) + "." + def.key;

    // Re-read the file before an immediate write: the install/update path rewrites the settings file
    // -- migrating renamed keys as it goes -- and a model cached when this
    // window opened would write that pre-update text straight back over the
    // migration, one stale byte at a time. Measured in the field, 2026-08-28:
    // an update at 21:45:22, a settings save at 21:45:39, and the migrated
    // file was gone.
    bool fromShared = false;
    const std::string source = m_draft ? m_text : currentText(&fromShared);

    if (source.empty()) {
        m_error = toUtf8(leafOf(m_iniPath)) + " is not there yet -- install ED-UP into this folder first.";
        return false;
    }

    // The merge engine, used for one value: merging a document with itself is a
    // no-op (installer_test proves it), so the only change is the forced value
    // -- written into the line where the setting already lives, uncommented if
    // it was an expert default, with the file's layout and every comment
    // untouched. Exactly what a careful hand edit would do.
    std::string updated = mergeIni(source, source, &source, {{dotted, value}}, nullptr);
    if (!m_draft && !writeSettings(updated, fromShared)) return false;
    m_text = std::move(updated);
    m_error.clear();
    refreshRows();
    return true;
}

bool SettingsModel::saveChanges() {
    m_error.clear();
    if (!hasUnsavedChanges()) return true;

    bool fromShared = false;
    if (currentText(&fromShared) != m_savedText ||
        (m_preset.empty() && m_iniPath == settingsPathFor(m_settingsDir, m_profile) &&
         fileExists(savedDefaultPath(m_settingsDir, m_profile)))) {
        m_error = "The saved settings changed while you were editing. Use Save as new to keep your edits, "
                  "or discard them and reload the saved settings.";
        return false;
    }
    std::string updated = m_text;
    if (!writeSettings(updated, fromShared)) return false;
    m_text = std::move(updated);
    m_savedText = m_text;
    refreshRows();
    return true;
}

void SettingsModel::discardChanges() {
    if (!hasUnsavedChanges()) return;
    m_text = m_savedText;
    m_error.clear();
    refreshRows();
}

bool SettingsModel::writeSettings(std::string& text, bool fromShared) {
    // One copy of the file before the first write of the editing session.
    // The install path backs the settings file up;
    // changing a setting did not, and a settings screen is exactly where
    // somebody changes several things and then wants the one they had. A flat
    // file that does not exist yet has nothing to back up -- this change starts
    // it from the shared edvr.ini, which is not written at all.
    const bool inSeparateUserDir =
        !m_settingsDir.empty() && _wcsicmp(m_settingsDir.c_str(), m_gameDir.c_str()) != 0;
    const bool storedPreset = m_iniPath != settingsPathFor(m_settingsDir, m_profile);
    if (storedPreset && (!insideSettings(m_settingsDir, m_iniPath) ||
                         !regularPreset(GetFileAttributesW(m_iniPath.c_str())))) {
        m_error = "The settings preset could not be saved.";
        return false;
    }
    if (!m_backedUp) {
        if (!fromShared && fileExists(m_iniPath)) {
            const std::wstring backupBase = storedPreset ? joinPath(settingsPresetDir(m_settingsDir, m_profile), L"backup")
                : inSeparateUserDir ? joinPath(m_settingsDir, L"backup") : backupRootPath(m_gameDir);
            const std::wstring backupDir = joinPath(backupBase, L"settings-" + timestampName());
            const std::wstring backup = joinPath(backupDir, leafOf(m_iniPath));
            if ((!storedPreset || insideSettings(m_settingsDir, backup)) && ensureDirTreeRecursive(backupDir)) {
                CopyFileW(m_iniPath.c_str(), backup.c_str(), storedPreset ? TRUE : FALSE);
            }
        }
        m_backedUp = true;   // tried once; a failure here must not block editing
    }

    if (!ensureDirTreeRecursive(m_settingsDir)) {
        m_error = "Could not create settings folder " + toUtf8(m_settingsDir) + ".";
        return false;
    }

    // A read-only settings file is somebody's decision (writeFileAtomic's rule, iniedit.h): it is refused, never unlocked.
    const DWORD origAttrs = GetFileAttributesW(m_iniPath.c_str());
    if (origAttrs != INVALID_FILE_ATTRIBUTES && (origAttrs & FILE_ATTRIBUTE_READONLY) != 0) {
        m_error = toUtf8(m_iniPath) + " is read-only, so the change was not saved. Clear read-only on that file to edit it here.";
        return false;
    }

    std::wstring why;
    if (fromShared && !iniValue(text, kChainKey, "").empty())
        text = mergeIni(text, text, &text, {{kChainKey, ""}}, nullptr);
    const bool wrote = writeFileAtomic(m_iniPath, text, &why);
    if (!wrote) {
        m_error = "Could not write " + toUtf8(m_iniPath) + ": " + toUtf8(why) +
                  (inSeparateUserDir
                       ? "."
                       : ". If the game folder is under Program Files, run the installer as administrator.");
        return false;
    }
    return true;
}

}  // namespace edvr::installer
