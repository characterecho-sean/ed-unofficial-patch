#pragma once

#include <cmath>
#include <cstdint>

// Frame generation's frame time, from the high-resolution counter between two
// render-input publications.
//
// The flat runtime's deltaMs comes from GetTickCount64, which advances in
// steps of about 15.6 ms: at 90 frames a second about one frame in three reads
// 0 ms, and AMD frame generation refuses a frame time that is not positive.
// `ticks` and `previousTicks` are QueryPerformanceCounter readings, `frequency`
// its frequency. With no usable previous reading (the first publication, a gap
// over a second, a clock that did not advance) the frame time is `fallback`
// when it is positive and finite, else 16.667 ms.
inline float fgFrameTimeMs(int64_t ticks, int64_t previousTicks, int64_t frequency, float fallback) {
    const float steady = std::isfinite(fallback) && fallback > 0.f ? fallback : 16.667f;
    if (frequency <= 0 || previousTicks <= 0 || ticks <= previousTicks) return steady;
    const double ms = static_cast<double>(ticks - previousTicks) * 1000.0 / static_cast<double>(frequency);
    if (!(ms > 0.0) || ms > 1000.0) return steady;
    return static_cast<float>(ms);
}
