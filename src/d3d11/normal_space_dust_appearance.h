// The normal-space dust INI settings, bounded before any draw is re-issued.
#pragma once

#include <algorithm>
#include <cmath>

namespace edvr {

struct NormalSpaceDustAppearance {
    int extraDraws = 0;
    float offset = 0.0f;
};

inline NormalSpaceDustAppearance normalSpaceDustAppearance(float gain, float offset) {
    const float boundedGain = std::isfinite(gain) ? std::clamp(gain, 1.0f, 3.0f) : 1.0f;
    const float boundedOffset = std::isfinite(offset) ? std::clamp(offset, 0.0f, 3.0f) : 0.0f;
    return {static_cast<int>(std::lround(boundedGain)) - 1, boundedOffset};
}

// The caller supplies the raw draw and viewport operations for a bound HDR layer.
template <class Viewport, unsigned Capacity, class Draw, class ReadViewports, class SetViewports>
void reissueNormalSpaceDustCopies(const NormalSpaceDustAppearance& appearance, float viewportMax,
                                 Draw draw, ReadViewports readViewports, SetViewports setViewports) {
    for (int i = 0; i < appearance.extraDraws; ++i) draw();
    if (appearance.offset == 0.0f) return;

    Viewport original[Capacity];
    const unsigned count = readViewports(Capacity, original);
    if (!count || count > Capacity) return;

    Viewport shifted[Capacity];
    for (unsigned i = 0; i < count; ++i) {
        shifted[i] = original[i];
        shifted[i].TopLeftX += 2.0f * appearance.offset;
        shifted[i].TopLeftY += appearance.offset;
        if (shifted[i].TopLeftX + shifted[i].Width > viewportMax ||
            shifted[i].TopLeftY + shifted[i].Height > viewportMax)
            return;
    }
    setViewports(count, shifted);
    draw();
    setViewports(count, original);
}

}  // namespace edvr
