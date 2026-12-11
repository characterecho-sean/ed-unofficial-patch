#pragma once

#include <array>
#include <cstddef>
#include <string_view>

namespace edvr {

inline constexpr std::array<std::string_view, 6> kNgxPresetModes = {
    "DLAA", "Quality", "Balanced", "Perf", "UltraPerf", "UltraQuality"
};

struct NgxPresetOverride {
    std::size_t mode = 0;
    char preset = '\0';
};

// NVIDIA's DLSS 310.9.1 runtime reports "Info: (%s) Using DRS Overridden Preset %s".
// Super Resolution uses a bare letter for the public lettered presets. Ray Reconstruction
// uses the same template with a "Preset_" label. The prefix and line ending belong to NGX's logger.
inline NgxPresetOverride parseNgxPresetOverride(std::string_view line) noexcept {
    constexpr std::string_view prefix = "Info: (";
    constexpr std::string_view marker = ") Using DRS Overridden Preset ";
    const auto start = line.find(prefix);
    if (start == line.npos) return {};
    if (start != 0 && (start < 2 || line.substr(start - 2, 2) != "] ")) return {};
    line.remove_prefix(start + prefix.size());
    const auto end = line.find(marker);
    if (end == line.npos) return {};
    const auto modeName = line.substr(0, end);
    auto preset = line.substr(end + marker.size());
    while (!preset.empty() && (preset.back() == '\r' || preset.back() == '\n')) preset.remove_suffix(1);
    if (preset.size() != 1 || preset.front() < 'A' || preset.front() > 'M') return {};

    for (std::size_t mode = 0; mode < kNgxPresetModes.size(); ++mode) {
        if (kNgxPresetModes[mode] == modeName) return {mode, preset.front()};
    }
    return {};
}

}  // namespace edvr
