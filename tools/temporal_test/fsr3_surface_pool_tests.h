#pragma once

#include "../../src/d3d11/fsr3_surface_pool.h"
#include <cstdio>

namespace {

struct Fsr3PoolTestSurfaces {
    int* live = nullptr;
    unsigned allocation = 0;

    ~Fsr3PoolTestSurfaces() { if (live) --*live; }
};

// Resource creation and destruction stand in for the D3D boundary only.
struct Fsr3PoolTestDevice {
    using Pool = edvr::Fsr3SurfacePool<Fsr3PoolTestSurfaces, 3>;
    int live = 0;
    unsigned allocations = 0;
    Pool pool;

    Pool::Handle acquire(const edvr::Fsr3SurfaceKey& key, bool succeeds = true) {
        return pool.acquire(key, [&](Fsr3PoolTestSurfaces& surfaces) {
            surfaces.live = &live;
            surfaces.allocation = ++allocations;
            ++live;
            return succeeds;
        });
    }
};

inline int fsr3SurfacePoolTests() {
    int failures = 0;
    const auto expect = [&](bool result, const char* behavior) {
        if (!result) {
            std::printf("  FAIL  FSR3 surface pool: %s\n", behavior);
            ++failures;
        }
    };
    const int device = 0, otherDevice = 0;
    const edvr::Fsr3SurfaceKey eyeKey{&device, 2064, 2208, {1, 2, 3}};

    {
        Fsr3PoolTestDevice backend;
        auto left = backend.acquire(eyeKey);
        auto right = backend.acquire(eyeKey);
        expect(left && right && left == right && backend.live == 1 && backend.allocations == 1,
               "equal render sizes use the same allocation");
        unsigned entries = 0;
        backend.pool.forEach([&](const Fsr3PoolTestSurfaces&) { ++entries; });
        expect(entries == 1, "pool accounting counts a shared allocation once");
        backend.pool.release(left);
        backend.pool.release(right);
    }
    const struct {
        edvr::Fsr3SurfaceKey key;
        const char* behavior;
    } separate[] = {
        {{&device, 2065, 2208, {1, 2, 3}}, "different widths get separate allocations"},
        {{&device, 2064, 2209, {1, 2, 3}}, "different heights get separate allocations"},
        {{&device, 2208, 2064, {1, 2, 3}}, "equal pixel counts do not imply equal sizes"},
        {{&device, 2064, 2208, {4, 2, 3}}, "different depth formats stay separate"},
        {{&device, 2064, 2208, {1, 4, 3}}, "different motion formats stay separate"},
        {{&device, 2064, 2208, {1, 2, 4}}, "different previous-depth formats stay separate"},
        {{&otherDevice, 2064, 2208, {1, 2, 3}}, "different devices stay separate"},
    };
    for (const auto& test : separate) {
        Fsr3PoolTestDevice backend;
        auto eye = backend.acquire(eyeKey);
        auto other = backend.acquire(test.key);
        expect(eye && other && eye != other && backend.live == 2 && backend.allocations == 2,
               test.behavior);
        backend.pool.release(eye);
        expect(backend.live == 1 && other && other->get().allocation == 2,
               "releasing one size leaves the other allocation alive");
        backend.pool.release(other);
    }
    {
        Fsr3PoolTestDevice backend;
        auto left = backend.acquire(eyeKey);
        auto right = backend.acquire(eyeKey);
        backend.pool.release(left);
        expect(!left && backend.live == 1 && right && right->get().allocation == 1,
               "a surviving slot retains its surfaces");
        backend.pool.release(right);
        expect(!right && backend.live == 0, "the last release frees the surfaces");
        backend.pool.release(right);
        expect(backend.live == 0, "releasing a cleared handle is harmless");
    }
    {
        Fsr3PoolTestDevice backend;
        auto eye = backend.acquire(eyeKey);
        backend.pool.release(eye);
        eye = backend.acquire(eyeKey);
        expect(eye && eye->get().allocation == 2 && backend.allocations == 2 && backend.live == 1,
               "a released size gets a fresh allocation when recreated");
        backend.pool.release(eye);
    }
    {
        Fsr3PoolTestDevice backend;
        auto failed = backend.acquire(eyeKey, false);
        expect(!failed && backend.live == 0, "a partial creation failure frees its resources");
        auto retry = backend.acquire(eyeKey);
        expect(retry && retry->get().allocation == 2 && backend.live == 1,
               "a failed creation does not leave a reusable entry");
        backend.pool.release(retry);
    }
    return failures;
}

}  // namespace
