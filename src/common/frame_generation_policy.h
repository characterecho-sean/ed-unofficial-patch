#pragma once

#include <algorithm>
#include <cstdint>
#include <string>
#include <string_view>
#include <utility>

namespace edvr {

inline constexpr char kFgSelectorKey[] = "fix.frame_generation";
inline constexpr char kFgMultiplierKey[] = "fix.frame_generation_multiplier";
inline constexpr char kFgLegacyToggleKey[] = "fix.xess_frame_generation";
inline constexpr char kFgLegacyFramesKey[] = "fix.xess_generated_frames";
inline constexpr char kFgAbsent[] = "\x01";

enum class FgChoice { Off, Auto, Xess, Dlss, Fsr };

inline constexpr bool frameGenerationUsesXess(FgChoice shown, FgChoice installed) {
    return shown == FgChoice::Xess || (shown == FgChoice::Auto && installed == FgChoice::Xess);
}

inline constexpr const char* frameGenerationName(FgChoice choice) {
    switch (choice) {
        case FgChoice::Auto: return "auto";
        case FgChoice::Xess: return "xess";
        case FgChoice::Dlss: return "dlss";
        case FgChoice::Fsr: return "fsr";
        default: return "off";
    }
}

inline FgChoice parseFrameGeneration(std::string value) {
    for (char& c : value) {
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    }
    for (FgChoice choice : {FgChoice::Auto, FgChoice::Xess, FgChoice::Dlss, FgChoice::Fsr}) {
        if (value == frameGenerationName(choice)) return choice;
    }
    return FgChoice::Off;
}

inline FgChoice frameGenerationChoice(const std::string& selector, bool legacyOn) {
    if (selector == kFgAbsent) return legacyOn ? FgChoice::Xess : FgChoice::Off;
    return parseFrameGeneration(selector);
}

inline bool frameGenerationRowHidden(std::string_view key, const std::string& selector) {
    if (key == kFgMultiplierKey) return selector == kFgAbsent || parseFrameGeneration(selector) == FgChoice::Off;
    return selector != kFgAbsent && (key == kFgLegacyToggleKey || key == kFgLegacyFramesKey);
}

struct FgRequest {
    FgChoice choice = FgChoice::Off;
    uint32_t generatedFrames = 1;
    bool legacy = false;
};

// The config/UI reader supplies its usual getters. Keep the legacy boolean
// and integer parsing in those getters, including the legacy 1..3 clamp.
template<class ReadLegacyToggle, class ReadLegacyFrames, class ReadMultiplier>
FgRequest readFrameGeneration(std::string selector, ReadLegacyToggle readLegacyToggle, ReadLegacyFrames readLegacyFrames,
                              ReadMultiplier readMultiplier) {
    if (selector == kFgAbsent) {
        return {frameGenerationChoice(selector, readLegacyToggle(false)),
                static_cast<uint32_t>(readLegacyFrames(1, 1, 3)), true};
    }
    return {parseFrameGeneration(std::move(selector)),
            static_cast<uint32_t>(readMultiplier(2, 2, 4) - 1), false};
}

struct FgCandidates {
    bool xess = false;
    bool dlss = false;
    bool fsr = false;
};

enum class FgAdapterVendor { Unknown, Nvidia, Amd, Intel };

inline constexpr FgAdapterVendor fgAdapterVendorFromId(uint32_t vendorId) {
    switch (vendorId) {
        case 0x10DEu: return FgAdapterVendor::Nvidia;
        case 0x1002u: return FgAdapterVendor::Amd;
        case 0x8086u: return FgAdapterVendor::Intel;
        default: return FgAdapterVendor::Unknown;
    }
}

// Auto prefers the adapter's native vendor runtime before fallbacks. An
// explicit request can only activate that choice.
inline constexpr FgChoice selectFrameGeneration(FgRequest request, FgCandidates candidates,
                                                FgAdapterVendor vendor = FgAdapterVendor::Unknown) {
    switch (request.choice) {
        case FgChoice::Dlss: return candidates.dlss ? FgChoice::Dlss : FgChoice::Off;
        case FgChoice::Fsr: return candidates.fsr ? FgChoice::Fsr : FgChoice::Off;
        case FgChoice::Xess: return candidates.xess ? FgChoice::Xess : FgChoice::Off;
        case FgChoice::Auto:
            switch (vendor) {
                case FgAdapterVendor::Nvidia:
                    if (candidates.dlss) return FgChoice::Dlss;
                    if (candidates.xess) return FgChoice::Xess;
                    if (candidates.fsr) return FgChoice::Fsr;
                    return FgChoice::Off;
                case FgAdapterVendor::Amd:
                    if (candidates.fsr) return FgChoice::Fsr;
                    if (candidates.xess) return FgChoice::Xess;
                    if (candidates.dlss) return FgChoice::Dlss;
                    return FgChoice::Off;
                case FgAdapterVendor::Intel:
                    if (candidates.xess) return FgChoice::Xess;
                    if (candidates.fsr) return FgChoice::Fsr;
                    if (candidates.dlss) return FgChoice::Dlss;
                    return FgChoice::Off;
                case FgAdapterVendor::Unknown:
                default:
                    if (candidates.dlss) return FgChoice::Dlss;
                    if (candidates.fsr) return FgChoice::Fsr;
                    if (candidates.xess) return FgChoice::Xess;
                    return FgChoice::Off;
            }
        default:
            return FgChoice::Off;
    }
}

inline constexpr bool keepFrameGeneration(FgRequest request, FgChoice installed) {
    return installed != FgChoice::Off &&
           (request.choice == installed || request.choice == FgChoice::Auto);
}

enum class FgSessionLifecycle { Active, Pause, Retire };

// Leaving the flat profile retires the session backend permanently. Changing
// the restart-only selector while staying in flat only pauses generation so
// stepping back to the session backend resumes without restarting.
inline constexpr FgSessionLifecycle frameGenerationSessionLifecycle(
    bool flatProfile, FgRequest request, FgChoice installed) {
    if (!flatProfile) return FgSessionLifecycle::Retire;
    return keepFrameGeneration(request, installed) ? FgSessionLifecycle::Active : FgSessionLifecycle::Pause;
}

inline constexpr uint32_t clampGeneratedFrames(uint32_t requested, uint32_t runtimeMaximum) {
    return (std::min)(requested, runtimeMaximum);
}

inline bool isFrameGenerationKey(std::string_view key) {
    return key == kFgSelectorKey || key == kFgMultiplierKey || key == kFgLegacyToggleKey ||
           key == kFgLegacyFramesKey;
}

}  // namespace edvr
