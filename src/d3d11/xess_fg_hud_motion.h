// XeSS-FG's cockpit HUD, held or followed (flat profile, with the HUD-less picture of xess_fg.h). XeSS-FG lays whatever the HUD-less picture lacks
// over its generated frames without moving it. That is right while the view is still in the ship, whatever the ship does, and wrong while the view
// turns inside the ship: the HUD then moves on screen and would only step with the rendered frames. So per frame the HUD-less picture is taken
// without the cockpit HUD (HOLD) or with it (FOLLOW: XeSS-FG interpolates it with the cockpit). Menus drawn after the output copy are in neither.
//
// WHAT IS MEASURED. The camera's orientation in the ship: M = S^T B, where B's columns are the camera's right, up and forward in the world (from the
// view-projection rows b1[269..272]) and S's columns are the cockpit rig root's axes in the world (its quaternion, vehicle_frame.h). The angle
// between this frame's M and last frame's is how far the view turned inside the ship. A ship turning under a still view leaves M unchanged.
//
// This half is pure (no Windows, no D3D): tools\xess_fg_hud_motion_test drives it. The glue is xess_fg.cpp. The design and the flights behind the
// numbers: docs\xess-fg-artifacts-2026-11-28.md.
#pragma once

#include <cmath>
#include <cstdint>

namespace edvr {
namespace hudmotion {

// Degrees of view turn per rendered frame that start FOLLOW: the default of advanced.xess_fg_hud_motion_threshold. In a ship turn the view does not stay quite still in the ship: it moves by up to about
// half a degree a frame, and FOLLOW there brings the HUD's interpolation artifacts back. A quick look measures several degrees.
constexpr double kDefaultThresholdDeg = 1.0;
constexpr double kLeaveFactor = 0.5;                // FOLLOW ends on frames under the threshold times this ...
constexpr unsigned kLeaveFrames = 6;                // ... this many in a row
constexpr unsigned kUnknownFrames = 6;              // frames without a measurement that keep the state; one more is HOLD
constexpr double kCutDeg = 45.0;                    // a turn this large in one frame is a camera cut or a bad pose, not a measurement

struct Mat3 {
    double m[3][3] = {};   // m[row][column]; the columns are axes, in world coordinates
};

inline bool normalize(double v[3]) {
    const double n = std::sqrt(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]);
    if (!(n > 1e-9) || !std::isfinite(n)) return false;
    for (int i = 0; i < 3; ++i) v[i] /= n;
    return true;
}

// The camera's axes from the view-projection rows: clip x, y and w of a world axis i are rows[i][0], rows[i][1] and rows[i][3]. Column 3 is the forward
// axis. Columns 0 and 1 are right and up, scaled, plus a multiple of forward where the projection is jittered or off centre: that part is removed, or
// the jitter's phase would read as a turn of about 0.02 degrees every frame.
inline bool cameraBasis(const float rows[4][4], Mat3* out) {
    double axis[3][3];
    const int column[3] = {0, 1, 3};
    for (int k = 0; k < 3; ++k)
        for (int i = 0; i < 3; ++i) axis[k][i] = static_cast<double>(rows[i][column[k]]);
    if (!normalize(axis[2])) return false;
    for (int k = 0; k < 2; ++k) {
        const double d = axis[k][0] * axis[2][0] + axis[k][1] * axis[2][1] + axis[k][2] * axis[2][2];
        for (int i = 0; i < 3; ++i) axis[k][i] -= d * axis[2][i];
        if (!normalize(axis[k])) return false;
    }
    for (int k = 0; k < 3; ++k)
        for (int i = 0; i < 3; ++i) out->m[i][k] = axis[k][i];
    return true;
}

// The ship's axes in the world from the rig record's quaternion (x, y, z, w; vehicle_rig_core.h unpackQuat), turned as vehicle_rig_core.h turn does.
inline bool shipBasis(const float quat[4], Mat3* out) {
    double q[4] = {quat[0], quat[1], quat[2], quat[3]};
    const double n = std::sqrt(q[0] * q[0] + q[1] * q[1] + q[2] * q[2] + q[3] * q[3]);
    if (!(n > 0.5) || !std::isfinite(n)) return false;
    for (double& c : q) c /= n;
    for (int k = 0; k < 3; ++k) {
        const double v[3] = {k == 0 ? 1.0 : 0.0, k == 1 ? 1.0 : 0.0, k == 2 ? 1.0 : 0.0};
        const double w = q[3];
        const double d = q[0] * v[0] + q[1] * v[1] + q[2] * v[2];
        const double c[3] = {q[1] * v[2] - q[2] * v[1], q[2] * v[0] - q[0] * v[2], q[0] * v[1] - q[1] * v[0]};
        const double s = 2.0 * w * w - 1.0;
        for (int i = 0; i < 3; ++i) out->m[i][k] = s * v[i] + 2.0 * d * q[i] + 2.0 * w * c[i];
    }
    return true;
}

// a^T b.
inline Mat3 transposeTimes(const Mat3& a, const Mat3& b) {
    Mat3 r;
    for (int i = 0; i < 3; ++i)
        for (int j = 0; j < 3; ++j) r.m[i][j] = a.m[0][i] * b.m[0][j] + a.m[1][i] * b.m[1][j] + a.m[2][i] * b.m[2][j];
    return r;
}

// The angle of the rotation from a to b, from the distance between them (exact for rotations, and well conditioned near zero, where acos is not).
inline double angleDeg(const Mat3& a, const Mat3& b) {
    double sum = 0;
    for (int i = 0; i < 3; ++i)
        for (int j = 0; j < 3; ++j) {
            const double d = a.m[i][j] - b.m[i][j];
            sum += d * d;
        }
    double h = std::sqrt(sum) / (2.0 * std::sqrt(2.0));
    if (h > 1.0) h = 1.0;
    return 2.0 * std::asin(h) * (180.0 / 3.14159265358979323846);
}

struct Sample {
    bool measured = false;   // relDeg holds the view's turn in the ship
    double relDeg = 0;
};

// One call a rendered frame. `rows` is this frame's camera (null: none was noted this frame); quatNow and quatPrev are the ship's pose this frame and
// last (null: no pose). Last frame's camera is kept here, and counts only when it is frame - 1's.
class Meter {
public:
    Sample measure(uint32_t frame, const float (*rows)[4], const float* quatNow, const float* quatPrev) {
        Sample s;
        Mat3 cam;
        if (!rows || !cameraBasis(rows, &cam)) {
            have_ = false;
            return s;
        }
        const bool adjacent = have_ && frame_ + 1u == frame;
        const Mat3 before = prev_;
        prev_ = cam;
        frame_ = frame;
        have_ = true;
        Mat3 shipNow, shipPrev;
        if (!adjacent || !quatNow || !quatPrev || !shipBasis(quatNow, &shipNow) || !shipBasis(quatPrev, &shipPrev)) return s;
        const double rel = angleDeg(transposeTimes(shipPrev, before), transposeTimes(shipNow, cam));
        s.measured = rel <= kCutDeg;
        s.relDeg = rel;
        return s;
    }

private:
    Mat3 prev_;
    uint32_t frame_ = 0;
    bool have_ = false;
};

// HOLD or FOLLOW. One frame over the threshold starts FOLLOW (a held HUD jumps at once); kLeaveFrames still frames end it.
class Tracker {
public:
    // True: FOLLOW. `forceHold` (on foot) wins over the measurement. A threshold of 0 or less is otherwise always FOLLOW, kCutDeg or more always HOLD.
    bool step(const Sample& s, double thresholdDeg, bool forceHold) {
        if (forceHold || thresholdDeg >= kCutDeg) return hold();
        if (thresholdDeg <= 0.0) {
            follow_ = true;
            still_ = 0;
            return follow_;
        }
        if (!s.measured) {
            if (++unknown_ > kUnknownFrames) return hold();
            return follow_;
        }
        unknown_ = 0;
        if (s.relDeg > thresholdDeg) {
            still_ = 0;
            follow_ = true;
        } else if (follow_) {
            still_ = s.relDeg < thresholdDeg * kLeaveFactor ? still_ + 1 : 0;
            if (still_ >= kLeaveFrames) return hold();
        }
        return follow_;
    }
    bool following() const { return follow_; }

private:
    bool hold() {
        follow_ = false;
        still_ = 0;
        return follow_;
    }
    bool follow_ = false;
    unsigned still_ = 0, unknown_ = 0;
};

}  // namespace hudmotion
}  // namespace edvr
