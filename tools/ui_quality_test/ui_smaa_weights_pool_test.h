#pragma once

#include "../../src/d3d11/ui_smaa_weights_pool.h"

namespace smaaweightstest {

// A stand-in for an allocated texture and its views, with observable lifetime.
struct Resource {
    int* live = nullptr;
    ~Resource() {
        if (live) --*live;
    }
};

template <class Check>
void testAll(Check check) {
    using edvr::UiSmaaWeightsKey;
    using Pool = edvr::UiSmaaWeightsPool<Resource>;
    const int deviceA = 1, deviceB = 2;
    const UiSmaaWeightsKey key{&deviceA, 2700, 2700, 28};
    int live = 0;
    const auto create = [&](Resource& resource) {
        resource.live = &live;
        ++live;
        return true;
    };
    {
        Pool pool;
        auto left = pool.acquire(key, create);
        auto right = pool.acquire(key, create);
        auto flat = pool.acquire(key, create);
        check(left && left == right && right == flat && live == 1,
              "SMAA weights: equal device, size and format share one allocation across three layers");
        left.reset();
        check(live == 1 && right && flat, "SMAA weights: releasing one eye preserves the remaining layers' allocation");
        right.reset();
        flat.reset();
        check(live == 0, "SMAA weights: the last layer releases the allocation while the pool is still alive");
        auto next = pool.acquire(key, create);
        check(next && live == 1, "SMAA weights: a released key can be allocated again");
    }
    check(live == 0, "SMAA weights: layer destruction releases its lease");
    {
        Pool pool;
        auto base = pool.acquire(key, create);
        auto width = pool.acquire({&deviceA, 2701, 2700, 28}, create);
        auto height = pool.acquire({&deviceA, 2700, 2701, 28}, create);
        auto format = pool.acquire({&deviceA, 2700, 2700, 10}, create);
        auto device = pool.acquire({&deviceB, 2700, 2700, 28}, create);
        check(base && width && height && format && device && live == 5,
              "SMAA weights: each width, height, format and device difference gets a distinct allocation");
        base.reset();
        check(live == 4 && pool.acquire({&deviceA, 2701, 2700, 28}, create) == width,
              "SMAA weights: retiring one size preserves another size's shared allocation");
    }
    {
        Pool pool;
        auto failed = pool.acquire(key, [&](Resource& resource) {
            create(resource);
            return false;
        });
        check(!failed && live == 0, "SMAA weights: failed creation releases a partially allocated resource");
        auto retry = pool.acquire(key, create);
        check(retry && live == 1, "SMAA weights: failed creation does not poison a later layer's acquisition");
        check(pool.acquire(key, create) == retry && live == 1, "SMAA weights: a successful retry becomes shared");
    }
    {
        Pool pool;
        check(!pool.acquire({nullptr, 2700, 2700, 28}, create) && !pool.acquire({&deviceA, 0, 2700, 28}, create) &&
                  !pool.acquire({&deviceA, 2700, 0, 28}, create) && !pool.acquire({&deviceA, 2700, 2700, 0}, create) && live == 0,
              "SMAA weights: missing device, empty dimensions and unknown format allocate nothing");
    }
    {
        Pool pool;
        auto old = pool.acquire(key, create);
        pool.reset();
        auto fresh = pool.acquire(key, create);
        check(old && fresh && old != fresh && live == 2, "SMAA weights: reset prevents reuse even if an old lease remains");
        old.reset();
        check(live == 1, "SMAA weights: releasing a pre-reset lease preserves the new allocation");
        fresh.reset();
        pool.reset();
        pool.reset();
        check(live == 0, "SMAA weights: shutdown after releasing all layers leaves no allocations; repeated reset is safe");
    }
    std::shared_ptr<Resource> survivingLayer;
    {
        Pool pool;
        survivingLayer = pool.acquire(key, create);
    }
    check(survivingLayer && live == 1, "SMAA weights: a live layer retains its allocation when the pool is destroyed");
    survivingLayer.reset();
    check(live == 0, "SMAA weights: the final lease releases the allocation after pool destruction");
}

}  // namespace smaaweightstest
