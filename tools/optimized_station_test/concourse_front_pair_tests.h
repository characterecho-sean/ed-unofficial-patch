#pragma once

#include "../../src/d3d11/concourse_front_pair.h"

#include <atomic>
#include <condition_variable>
#include <thread>

namespace concourse_front_pair_test {
// COM is the boundary: keep the counters readable after zero so an early Release is an assertion failure, rather than a test UAF.
struct Resource {
    std::atomic<int> refs{1};
    int generation = 0;
    void (*onRetire)(void*) = nullptr;
    void* retireContext = nullptr;
    void AddRef() noexcept { refs.fetch_add(1); }
    void Release() noexcept {
        if (refs.fetch_sub(1) == 1 && onRetire) onRetire(retireContext);
    }
};
using Store = edvr::concourse::BackdropFrontStore<Resource, Resource>;
using Pair = Store::Pair;
inline Pair adopt(Resource (&resources)[4]) {
    Pair pair;
    for (int k = 0; k < 2; ++k) { pair.tex[k] = &resources[k]; pair.srv[k] = &resources[k + 2]; }
    return pair;
}
inline bool allRefs(Resource (&resources)[4], int expected) {
    for (auto& r : resources) if (r.refs.load() != expected) return false;
    return true;
}
inline bool coherent(const Pair& pair, int generation) {
    return pair.complete() && pair.tex[0]->generation == generation && pair.tex[1]->generation == generation &&
           pair.srv[0]->generation == generation && pair.srv[1]->generation == generation;
}
}  // namespace concourse_front_pair_test

template <class Check>
void concourseFrontPairTests(Check check) {
    using namespace concourse_front_pair_test;
    {
        Store store;
        Resource old[4], next[4];
        for (auto& r : old) r.generation = 1;
        for (auto& r : next) r.generation = 2;
        check(!store.load().complete(), "backdrop front pair: absent before the first successful allocation");
        store.store(adopt(old));
        std::mutex mutex;
        std::condition_variable wake;
        bool acquired = false, replaced = false, boundOld = false;
        std::thread draw([&] {
            const auto snapshot = store.load();
            {
                std::unique_lock<std::mutex> lock(mutex);
                acquired = true;
                wake.notify_one();
                wake.wait(lock, [&] { return replaced; });
            }
            // The bind boundary reads both views after the render thread has replaced AND cleared the published pair.
            boundOld = coherent(snapshot, 1) && allRefs(old, 1);
        });
        {
            std::unique_lock<std::mutex> lock(mutex);
            wake.wait(lock, [&] { return acquired; });
        }
        store.store(adopt(next));
        check(coherent(store.load(), 2), "backdrop front pair: a new reader gets both textures and views from the replacement");
        check(allRefs(old, 1), "backdrop front pair: replacement retains the generation acquired by a paused draw");
        store.store({});
        check(!store.load().complete() && allRefs(next, 0), "backdrop front pair: clearing releases an unread generation immediately");
        {
            std::lock_guard<std::mutex> lock(mutex);
            replaced = true;
        }
        wake.notify_one();
        draw.join();
        check(boundOld, "backdrop front pair: a paused draw binds one live generation after resize and clear");
        check(allRefs(old, 0), "backdrop front pair: the last reader releases all retired textures and views");
    }
    {
        Store store;
        Resource current[4], partial[4];
        for (auto& r : current) r.generation = 1;
        store.store(adopt(current));
        {
            Pair failed;
            failed.tex[0] = &partial[0];
            failed.srv[0] = &partial[2];
            // A failed second allocation never reaches store, matching makeFrontPair's failure path.
        }
        check(coherent(store.load(), 1) && partial[0].refs == 0 && partial[2].refs == 0,
              "backdrop front pair: a partially allocated replacement is cleaned up without disturbing the displayed pair");
        store.store({});
    }
    {
        Store store;
        Resource old[4], next[4];
        for (auto& r : next) r.generation = 2;
        struct Retirement { Store* store; bool sawNew = false; } retirement{&store};
        old[2].retireContext = &retirement;
        old[2].onRetire = [](void* context) {
            auto& r = *static_cast<Retirement*>(context);
            r.sawNew = coherent(r.store->load(), 2);
        };
        store.store(adopt(old));
        store.store(adopt(next));
        check(retirement.sawNew, "backdrop front pair: resource retirement can re-enter the store after publication without holding its mutex");
        store.store({});
    }
    {
        Store store;
        Resource first[4], second[4];
        for (auto& r : first) r.generation = 1;
        for (auto& r : second) r.generation = 2;
        for (auto& r : first) r.AddRef();
        store.store(adopt(first));
        std::atomic<bool> start{false};
        std::thread writer([&] {
            while (!start.load()) std::this_thread::yield();
            for (int i = 0; i < 2000; ++i) {
                Resource (*resources)[4] = (i % 2) ? &first : &second;
                for (auto& r : *resources) r.AddRef();   // leave one test-owned reference in each resource
                store.store(adopt(*resources));
            }
        });
        bool consistent = true;
        start.store(true);
        for (int i = 0; i < 2000; ++i) {
            const auto snapshot = store.load();
            consistent = consistent && (coherent(snapshot, 1) || coherent(snapshot, 2));
        }
        writer.join();
        store.store({});
        check(consistent && allRefs(first, 1) && allRefs(second, 1), "backdrop front pair: concurrent acquisition and replacement never mix generations or leak references");
    }
}
