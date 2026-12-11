#pragma once
#include <cstdint>

namespace edvr {

// Clamp the flat panel's half-open pixel box to its output. False means no pixels may be copied or dispatched.
inline bool flatClampPanelBox(int32_t box[4], int32_t width, int32_t height) {
    if (width <= 0 || height <= 0) {
        for (int i = 0; i < 4; ++i) box[i] = 0;
        return false;
    }
    for (int i = 0; i < 4; ++i) {
        const int32_t limit = (i % 2 == 0) ? width : height;
        if (box[i] < 0) box[i] = 0;
        if (box[i] > limit) box[i] = limit;
    }
    return box[2] > box[0] && box[3] > box[1];
}

}  // namespace edvr
