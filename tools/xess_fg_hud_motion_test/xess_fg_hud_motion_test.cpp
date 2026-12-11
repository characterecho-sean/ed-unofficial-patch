// The pure logic of src\d3d11\xess_fg_hud_motion.h: the camera's basis from the view-projection rows, the ship's basis from its quaternion, the
// view's turn inside the ship and the HOLD or FOLLOW tracker. No D3D and no Windows headers here. --self-test exits nonzero when
// any check fails.
#include "../../src/d3d11/xess_fg_hud_motion.h"

#include <cmath>
#include <cstdio>
#include <cstring>

using namespace edvr::hudmotion;

namespace {
unsigned g_checks = 0;
int g_failures = 0;
const double kPi = 3.14159265358979323846;

void check(bool ok, const char* what) {
    ++g_checks;
    if (!ok) {
        ++g_failures;
        std::printf("FAIL: %s\n", what);
    }
}

bool approxEq(double a, double b, double tol) { return std::fabs(a - b) <= tol; }

// Quaternion (x, y, z, w) for an angle about an axis.
void quatAxis(double ax, double ay, double az, double deg, float out[4]) {
    const double n = std::sqrt(ax * ax + ay * ay + az * az);
    const double s = std::sin(deg * kPi / 180.0 / 2.0);
    out[0] = static_cast<float>(ax / n * s);
    out[1] = static_cast<float>(ay / n * s);
    out[2] = static_cast<float>(az / n * s);
    out[3] = static_cast<float>(std::cos(deg * kPi / 180.0 / 2.0));
}

// Hamilton product a * b (rotation b first, then a).
void quatMul(const float a[4], const float b[4], float out[4]) {
    out[0] = a[3] * b[0] + a[0] * b[3] + a[1] * b[2] - a[2] * b[1];
    out[1] = a[3] * b[1] - a[0] * b[2] + a[1] * b[3] + a[2] * b[0];
    out[2] = a[3] * b[2] + a[0] * b[1] - a[1] * b[0] + a[2] * b[3];
    out[3] = a[3] * b[3] - a[0] * b[0] - a[1] * b[1] - a[2] * b[2];
}

Mat3 basisOf(const float q[4]) {
    Mat3 m;
    shipBasis(q, &m);
    return m;
}

Mat3 mul(const Mat3& a, const Mat3& b) {
    Mat3 r;
    for (int i = 0; i < 3; ++i)
        for (int j = 0; j < 3; ++j) r.m[i][j] = a.m[i][0] * b.m[0][j] + a.m[i][1] * b.m[1][j] + a.m[i][2] * b.m[2][j];
    return r;
}

bool sameMat(const Mat3& a, const Mat3& b, double tol) {
    for (int i = 0; i < 3; ++i)
        for (int j = 0; j < 3; ++j)
            if (!approxEq(a.m[i][j], b.m[i][j], tol)) return false;
    return true;
}

// The camera rows from an orientation B (columns right, up, forward), scales and jitter.
void makeRows(const Mat3& B, double sx, double sy, double jx, double jy, float rows[4][4]) {
    for (int i = 0; i < 3; ++i) {
        rows[i][0] = static_cast<float>(sx * B.m[i][0] + jx * B.m[i][2]);
        rows[i][1] = static_cast<float>(sy * B.m[i][1] + jy * B.m[i][2]);
        rows[i][2] = 0.0f;
        rows[i][3] = static_cast<float>(B.m[i][2]);
    }
    for (int j = 0; j < 4; ++j) rows[3][j] = 0.0f;
    rows[3][2] = 0.025f;
}

Sample okSample(double rel) {
    Sample s;
    s.measured = true;
    s.relDeg = rel;
    return s;
}

Sample unknownSample() { return Sample(); }

// The rig base: a ship orientation that is not identity, and a view inside the ship that is not identity.
void rigQuats(float qBase[4], float qView[4]) {
    quatAxis(0.3, 0.5, 0.8, 37.0, qBase);
    quatAxis(0.2, 1.0, 0.4, 20.0, qView);
}

void testBasis() {
    float qBase[4], qView[4];
    rigQuats(qBase, qView);
    const Mat3 S = basisOf(qBase);
    const Mat3 H = basisOf(qView);
    const Mat3 B = mul(S, H);
    check(sameMat(mul(transposeTimes(S, S), Mat3{{{1, 0, 0}, {0, 1, 0}, {0, 0, 1}}}), Mat3{{{1, 0, 0}, {0, 1, 0}, {0, 0, 1}}}, 1e-9),
          "ship basis: S^T S is the identity");
    float rows[4][4];
    makeRows(B, 0.98, 1.75, 4e-4, -6e-4, rows);
    Mat3 out;
    check(cameraBasis(rows, &out) && sameMat(out, B, 1e-5), "camera basis: B comes back, with scales and jitter");
    float zero[4][4] = {};
    check(!cameraBasis(zero, &out), "camera basis: a zero forward axis is refused");
    float badQuat[4] = {0, 0, 0, 0.1f};
    check(!shipBasis(badQuat, &out), "ship basis: a quaternion with norm under 0.5 is refused");
}

void testJitter() {
    float qBase[4], qView[4];
    rigQuats(qBase, qView);
    const Mat3 B = mul(basisOf(qBase), basisOf(qView));
    float r1[4][4], r2[4][4];
    makeRows(B, 0.98, 1.75, 4e-4, -6e-4, r1);
    makeRows(B, 0.98, 1.75, -3e-4, 5e-4, r2);
    Meter m;
    m.measure(1, r1, qBase, qBase);
    const Sample s = m.measure(2, r2, qBase, qBase);
    check(s.measured && s.relDeg < 0.001, "jitter: the view turn in the ship is under 0.001 degrees when only the jitter changes");
}

void testShipTurn() {
    float qBase[4], qView[4];
    rigQuats(qBase, qView);
    float qSkew[4], qTurn[4];
    quatAxis(0.6, -0.2, 0.77, 1.0, qSkew);
    quatMul(qSkew, qBase, qTurn);   // the ship turns 1 degree about a world axis
    const Mat3 H = basisOf(qView);
    float r1[4][4], r2[4][4];
    makeRows(mul(basisOf(qBase), H), 0.98, 1.75, 4e-4, -6e-4, r1);
    makeRows(mul(basisOf(qTurn), H), 0.98, 1.75, 4e-4, -6e-4, r2);
    Meter m;
    m.measure(10, r1, qBase, qBase);
    const Sample s = m.measure(11, r2, qTurn, qBase);
    check(approxEq(angleDeg(basisOf(qBase), basisOf(qTurn)), 1.0, 0.001), "ship turn: the ship turns 1.0 degree");
    check(s.measured && s.relDeg < 0.001, "ship turn: the view stays still in the ship");
}

void testViewTurn() {
    float qBase[4], qView[4];
    rigQuats(qBase, qView);
    const Mat3 S = basisOf(qBase);
    const Mat3 H = basisOf(qView);
    float qStep[4];
    quatAxis(-0.4, 0.9, 0.1, 0.5, qStep);
    const Mat3 H2 = mul(basisOf(qStep), H);   // the view turns 0.5 degree inside the ship
    float r1[4][4], r2[4][4];
    makeRows(mul(S, H), 0.98, 1.75, 4e-4, -6e-4, r1);
    makeRows(mul(S, H2), 0.98, 1.75, 4e-4, -6e-4, r2);
    Meter m;
    m.measure(20, r1, qBase, qBase);
    const Sample s = m.measure(21, r2, qBase, qBase);
    check(s.measured && approxEq(s.relDeg, 0.5, 0.001), "view turn: the view turns 0.5 degree in the ship");
}

void testAngle() {
    const double degs[4] = {0.001, 0.05, 1.0, 30.0};
    for (double d : degs) {
        float q[4];
        quatAxis(0.37, -0.52, 0.77, d, q);
        const double got = angleDeg(Mat3{{{1, 0, 0}, {0, 1, 0}, {0, 0, 1}}}, basisOf(q));
        check(approxEq(got, d, 0.0005), "angle: the angle of a rotation is right");
    }
}

void testMeter() {
    float qBase[4], qView[4];
    rigQuats(qBase, qView);
    const Mat3 S = basisOf(qBase);
    const Mat3 H = basisOf(qView);
    float r[4][4];
    makeRows(mul(S, H), 0.98, 1.75, 0.0, 0.0, r);

    {
        Meter m;
        check(!m.measure(1, r, qBase, qBase).measured, "meter: the first frame is not measured");
    }
    {
        Meter m;
        m.measure(1, r, qBase, qBase);
        check(!m.measure(3, r, qBase, qBase).measured, "meter: a skipped frame number is not measured");
    }
    {
        Meter m;
        m.measure(1, r, qBase, qBase);
        check(!m.measure(2, nullptr, qBase, qBase).measured, "meter: null rows are not measured");
        check(!m.measure(3, r, qBase, qBase).measured, "meter: nor is the frame after them (no previous camera)");
        check(m.measure(4, r, qBase, qBase).measured, "meter: the frame after that is");
    }
    {
        Meter m;
        m.measure(1, r, qBase, qBase);
        check(!m.measure(2, r, nullptr, nullptr).measured, "meter: null quaternions are not measured");
        check(m.measure(3, r, qBase, qBase).measured, "meter: the camera is kept through a frame without a pose");
    }
    {
        Meter m;
        float r2[4][4];
        float qTurn[4];
        quatAxis(0.0, 0.0, 1.0, 60.0, qTurn);
        makeRows(mul(S, mul(basisOf(qTurn), H)), 0.98, 1.75, 0.0, 0.0, r2);
        m.measure(8, r, qBase, qBase);
        const Sample s = m.measure(9, r2, qBase, qBase);
        check(!s.measured, "meter: a 60 degree view turn in one frame is a cut, not a measurement");
    }
}

void testTracker() {
    const double thr = kDefaultThresholdDeg, leave = thr * kLeaveFactor;
    const double over = thr * 1.2, still = leave * 0.5, between = (leave + thr) * 0.5;
    {
        Tracker t;
        check(!t.following(), "tracker: starts HOLD");
        check(!t.step(okSample(between), thr, false), "tracker: a turn under the threshold stays HOLD");
        check(t.step(okSample(over), thr, false), "tracker: one sample over the threshold gives FOLLOW");
    }
    {
        Tracker t;
        t.step(okSample(over), thr, false);
        bool follow = true;
        for (unsigned i = 1; i < kLeaveFrames; ++i) follow = follow && t.step(okSample(still), thr, false);
        check(follow, "tracker: one still sample short of the count stays FOLLOW");
        check(!t.step(okSample(still), thr, false), "tracker: the last still sample gives HOLD");
    }
    {
        Tracker t;
        t.step(okSample(over), thr, false);
        for (unsigned i = 1; i < kLeaveFrames; ++i) t.step(okSample(still), thr, false);
        check(t.step(okSample(between), thr, false), "tracker: a sample between the leave level and the threshold keeps FOLLOW");
        bool follow = true;
        for (unsigned i = 1; i < kLeaveFrames; ++i) follow = follow && t.step(okSample(still), thr, false);
        check(follow, "tracker: and restarts the count");
        check(!t.step(okSample(still), thr, false), "tracker: which then gives HOLD");
    }
    {
        Tracker t;
        t.step(okSample(over), thr, false);
        bool follow = true;
        for (unsigned i = 0; i < kUnknownFrames; ++i) follow = follow && t.step(unknownSample(), thr, false);
        check(follow, "tracker: unmeasured frames keep FOLLOW for a while");
        check(!t.step(unknownSample(), thr, false), "tracker: one more gives HOLD");
    }
    {
        Tracker t;
        t.step(okSample(over), thr, false);
        check(!t.step(okSample(over), thr, true), "tracker: forceHold gives HOLD at once");
    }
    {
        Tracker t;
        check(t.step(okSample(0.6), 0.5, false), "tracker: a lower threshold follows a slower turn");
        Tracker u;
        check(!u.step(okSample(0.6), thr, false), "tracker: which the default holds");
        Tracker v;
        check(v.step(okSample(0.0), 0.0, false) && v.step(unknownSample(), 0.0, false), "tracker: threshold 0 is always FOLLOW");
        check(!v.step(okSample(0.0), 0.0, true), "tracker: but on foot still holds");
        Tracker w;
        check(!w.step(okSample(44.0), kCutDeg, false), "tracker: threshold 45 is always HOLD");
    }
}

}  // namespace

int main(int argc, char** argv) {
    bool selfTest = false;
    for (int i = 1; i < argc; ++i)
        if (std::strcmp(argv[i], "--self-test") == 0) selfTest = true;
    if (!selfTest) {
        std::printf("usage: xess_fg_hud_motion_test --self-test\n");
        return 2;
    }
    testBasis();
    testJitter();
    testShipTurn();
    testViewTurn();
    testAngle();
    testMeter();
    testTracker();
    std::printf("xess_fg_hud_motion_test: %u checks, %d failed\n", g_checks, g_failures);
    return g_failures ? 1 : 0;
}
