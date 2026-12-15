#pragma once

#include "fg_backend.h"
#include "flat_camera_phase.h"

#include <limits>

namespace edvr {

// The flat resolver publishes unjittered CB rows 269..274 with the near
// term used by its reversed-infinite depth. Rows 0..3 are origin-relative;
// row 5 carries the world origin in the same metre units as the SR inputs.
// `why`, when given, names the first check that refused (a static string), or "ok".
inline FgCameraParameters fgCameraParameters(const float (&rows)[6][4], const char** why = nullptr) {
    FgCameraParameters out;
    const auto refuse = [why](const char* reason) { if (why) *why = reason; };
    refuse("non-finite-row");
    for (const auto& row : rows)
        for (float value : row) if (!std::isfinite(value)) return out;
    refuse("finite-depth-projection");
    if (!(rows[3][2] > 0.f) || rows[0][2] != 0.f || rows[1][2] != 0.f || rows[2][2] != 0.f) return out;
    hudmotion::Mat3 basis;
    double sx = 0, sy = 0, shiftX = 0, shiftY = 0;
    refuse("no-basis-or-scale");
    if (!hudmotion::cameraBasis(rows, &basis) || !flatCameraProjectionScale(rows, sx, sy)) return out;
    // The SDK exposes a symmetric vertical FOV, not four frustum bounds.
    // After raster unjitter, refuse a remaining built-in off-centre shift.
    // Use the same NDC tolerance as flatCameraCenteredPairAtPhase.
    refuse("off-centre");
    if (!flatCameraMeasureRowShift(rows, shiftX, shiftY) ||
        std::abs(shiftX) > 2.e-6 || std::abs(shiftY) > 2.e-6) return out;
    // A skewed/scaled view is not an unambiguous physical camera. Verify
    // orthonormality and the separate view-direction receipt, not just that
    // three columns can be normalized.
    double forwardLength = 0, crossDot = 0, directionError = 0;
    for (unsigned i = 0; i < 3; ++i) {
        forwardLength += double(rows[i][3]) * rows[i][3];
        crossDot += basis.m[i][0] * basis.m[i][1];
        const double delta = basis.m[i][2] - rows[4][i];
        directionError += delta * delta;
    }
    refuse("skewed-or-direction-mismatch");
    if (std::abs(forwardLength - 1.0) > 1.e-3 || std::abs(crossDot) > 1.e-3 ||
        directionError > 1.e-6) return out;
    for (unsigned i = 0; i < 3; ++i) {
        out.position[i] = rows[5][i];
        out.right[i] = static_cast<float>(basis.m[i][0]);
        out.up[i] = static_cast<float>(basis.m[i][1]);
        out.forward[i] = static_cast<float>(basis.m[i][2]);
    }
    out.nearPlane = rows[3][2];
    out.farPlane = (std::numeric_limits<float>::max)();
    out.verticalFov = static_cast<float>(2.0 * std::atan(1.0 / sy));
    out.viewSpaceToMeters = 1.f;
    out.valid = out.verticalFov > 0.f && out.verticalFov < 3.14159265f;
    refuse(out.valid ? "ok" : "fov-out-of-range");
    return out;
}

}  // namespace edvr
