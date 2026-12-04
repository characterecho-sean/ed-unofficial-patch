#pragma once
// ABA-safe, lock-free 4-way set-associative pointer cache (256 sets x 4 ways = 1024 slots)
// for ID3D11Asynchronous query kinds (issue #285).
//
// Each way packs an 8-byte-aligned ID3D11Asynchronous* and a non-zero (Kind + 1) tag in the low
// 3 bits of a single atomic uintptr_t so concurrent eviction never tears (pointer, kind).
// On a query's first cache insertion, a tiny immutable IUnknown destruction watcher is attached
// via ID3D11Asynchronous::SetPrivateDataInterface; D3D11 invokes watcher->Release() synchronously
// during COM teardown before the address can be reused, scanning the query's 4-way set and
// CAS-clearing any matching way. If a query is evicted and later re-inserted, GetPrivateData finds
// the already-attached watcher and reuses it with zero heap allocations and no SetPrivateDataInterface.
#include "flat_replay_query_tracker.h"
#include <windows.h>
#include <d3d11.h>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <new>

namespace edvr {

class FlatReplayQueryKindCache {
public:
    static constexpr size_t kSets = 256;
    static constexpr size_t kWays = 4;
    static constexpr size_t kSlots = kSets * kWays;
    static constexpr size_t kSetMask = kSets - 1;
    static constexpr uintptr_t kTagMask = 7u;

    struct Stats {
        uint64_t misses = 0;
        uint64_t evictions = 0;
        uint64_t watcherCreates = 0;
    };

    static constexpr GUID kWatcherGuid = {
        0x7e42b91au, 0x5c3du, 0x4f0eu, {0x9au, 0x11u, 0x48u, 0x7cu, 0x20u, 0x85u, 0x3bu, 0x62u}
    };

    static size_t setIndex(uintptr_t ptr) noexcept {
        return static_cast<size_t>((ptr * 0x9E3779B97F4A7C15ull) >> 56) & kSetMask;
    }

    static size_t setIndex(const ID3D11Asynchronous* async) noexcept {
        return setIndex(reinterpret_cast<uintptr_t>(async));
    }

    static uintptr_t pack(ID3D11Asynchronous* async, FlatReplayQueryTracker::Kind kind) noexcept {
        const uintptr_t p = reinterpret_cast<uintptr_t>(async);
        const uintptr_t tag = static_cast<uintptr_t>(kind) + 1u;
        return (p & ~kTagMask) | (tag & kTagMask);
    }

    bool lookup(ID3D11Asynchronous* async, FlatReplayQueryTracker::Kind& out) noexcept {
        if (!async) return false;
        const uintptr_t p = reinterpret_cast<uintptr_t>(async);
        if ((p & kTagMask) != 0u) return false;
        const size_t base = setIndex(p) * kWays;
        for (size_t w = 0; w < kWays; ++w) {
            const uintptr_t entry = slots_[base + w].load(std::memory_order_acquire);
            if ((entry & ~kTagMask) == p) {
                const uintptr_t tag = entry & kTagMask;
                if (tag >= 1u && tag <= 4u) {
                    out = static_cast<FlatReplayQueryTracker::Kind>(tag - 1u);
                    return true;
                }
            }
        }
        misses_.fetch_add(1u, std::memory_order_relaxed);
        return false;
    }

    bool store(ID3D11Asynchronous* async, FlatReplayQueryTracker::Kind kind) noexcept {
        if (!async) return false;
        const uintptr_t p = reinterpret_cast<uintptr_t>(async);
        if ((p & kTagMask) != 0u) return false;
        const size_t set = setIndex(p);
        const size_t base = set * kWays;
        const uintptr_t packed = pack(async, kind);

        // Already present in this set? Refresh tag in place with zero allocations.
        for (size_t w = 0; w < kWays; ++w) {
            const uintptr_t cur = slots_[base + w].load(std::memory_order_acquire);
            if ((cur & ~kTagMask) == p) {
                slots_[base + w].store(packed, std::memory_order_release);
                return true;
            }
        }

        // Reuse an already-attached watcher if this query was evicted earlier (zero allocs on re-entry).
        IUnknown* existing = nullptr;
        UINT sz = sizeof(existing);
        const HRESULT existingHr = async->GetPrivateData(kWatcherGuid, &sz, &existing);
        if (SUCCEEDED(existingHr) && existing) {
            existing->Release();
        } else {
            auto* watcher = new (std::nothrow) Watcher(this, p);
            if (!watcher) return false;
            const HRESULT hr = async->SetPrivateDataInterface(kWatcherGuid, watcher);
            watcher->Release();  // D3D11 holds the sole reference if SetPrivateDataInterface succeeded.
            if (FAILED(hr)) return false;
            watcherCreates_.fetch_add(1u, std::memory_order_relaxed);
        }

        // Claim an empty way first; only evict when all 4 ways in the set are occupied.
        for (size_t w = 0; w < kWays; ++w) {
            uintptr_t expected = 0u;
            if (slots_[base + w].compare_exchange_strong(
                    expected, packed, std::memory_order_release, std::memory_order_relaxed)) {
                return true;
            }
            if ((expected & ~kTagMask) == p) {
                slots_[base + w].store(packed, std::memory_order_release);
                return true;
            }
        }

        const size_t victim = rr_[set].fetch_add(1u, std::memory_order_relaxed) & (kWays - 1u);
        slots_[base + victim].store(packed, std::memory_order_release);
        evictions_.fetch_add(1u, std::memory_order_relaxed);
        return true;
    }

    void invalidate(uintptr_t ptr) noexcept {
        const size_t base = setIndex(ptr) * kWays;
        for (size_t w = 0; w < kWays; ++w) {
            uintptr_t cur = slots_[base + w].load(std::memory_order_acquire);
            while ((cur & ~kTagMask) == ptr) {
                if (slots_[base + w].compare_exchange_weak(
                        cur, 0u, std::memory_order_acq_rel, std::memory_order_acquire)) {
                    break;
                }
            }
        }
    }

    Stats stats() const noexcept {
        Stats s{};
        s.misses = misses_.load(std::memory_order_relaxed);
        s.evictions = evictions_.load(std::memory_order_relaxed);
        s.watcherCreates = watcherCreates_.load(std::memory_order_relaxed);
        return s;
    }

    void resetForTest() noexcept {
        for (auto& s : slots_) s.store(0u, std::memory_order_relaxed);
        for (auto& r : rr_) r.store(0u, std::memory_order_relaxed);
        misses_.store(0u, std::memory_order_relaxed);
        evictions_.store(0u, std::memory_order_relaxed);
        watcherCreates_.store(0u, std::memory_order_relaxed);
    }

private:
    class Watcher final : public IUnknown {
    public:
        Watcher(FlatReplayQueryKindCache* owner, uintptr_t ptr) noexcept
            : owner_(owner), ptr_(ptr) {}

        HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) override {
            if (!ppv) return E_POINTER;
            if (riid == __uuidof(IUnknown)) {
                *ppv = static_cast<IUnknown*>(this);
                AddRef();
                return S_OK;
            }
            *ppv = nullptr;
            return E_NOINTERFACE;
        }
        ULONG STDMETHODCALLTYPE AddRef() override {
            return refs_.fetch_add(1u, std::memory_order_relaxed) + 1u;
        }
        ULONG STDMETHODCALLTYPE Release() override {
            const ULONG r = refs_.fetch_sub(1u, std::memory_order_acq_rel) - 1u;
            if (r == 0u) {
                if (owner_) owner_->invalidate(ptr_);
                delete this;
            }
            return r;
        }

    private:
        std::atomic<ULONG> refs_{1u};
        FlatReplayQueryKindCache* owner_;
        uintptr_t ptr_;
    };

    std::atomic<uintptr_t> slots_[kSlots]{};
    std::atomic<uint32_t> rr_[kSets]{};
    std::atomic<uint64_t> misses_{0u};
    std::atomic<uint64_t> evictions_{0u};
    std::atomic<uint64_t> watcherCreates_{0u};
};

}  // namespace edvr
