#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>

namespace edvr {

struct Fsr3SurfaceKey {
    const void* device = nullptr;
    uint32_t width = 0, height = 0;
    std::array<uint32_t, 3> formats{};

    bool operator==(const Fsr3SurfaceKey& other) const {
        return device == other.device && width == other.width && height == other.height &&
               formats == other.formats;
    }
};

// The caller serializes acquisition, dispatch and release. Entries stay at
// stable addresses; their surface owner is destroyed at the last release.
template <typename Surfaces, std::size_t Capacity>
class Fsr3SurfacePool {
public:
    class Entry {
    public:
        Surfaces& get() { return *surfaces_; }
        const Surfaces& get() const { return *surfaces_; }
        uint32_t referenceCount() const { return references_; }

    private:
        friend class Fsr3SurfacePool;
        Fsr3SurfaceKey key_{};
        uint32_t references_ = 0;
        std::optional<Surfaces> surfaces_;
    };
    using Handle = Entry*;

    Fsr3SurfacePool() = default;
    Fsr3SurfacePool(const Fsr3SurfacePool&) = delete;
    Fsr3SurfacePool& operator=(const Fsr3SurfacePool&) = delete;

    template <typename Create>
    Handle acquire(const Fsr3SurfaceKey& key, Create&& create) {
        for (Entry& entry : entries_) {
            if (entry.references_ && entry.key_ == key) {
                ++entry.references_;
                return &entry;
            }
        }
        for (Entry& entry : entries_) {
            if (entry.references_) continue;
            entry.surfaces_.emplace();
            if (!create(*entry.surfaces_)) {
                entry.surfaces_.reset();
                return nullptr;
            }
            entry.key_ = key;
            entry.references_ = 1;
            return &entry;
        }
        return nullptr;
    }

    void release(Handle& handle) {
        if (!handle) return;
        if (--handle->references_ == 0) handle->surfaces_.reset();
        handle = nullptr;
    }

    template <typename Visit>
    void forEach(Visit&& visit) const {
        for (const Entry& entry : entries_) {
            if (entry.references_) visit(entry.get());
        }
    }

private:
    std::array<Entry, Capacity> entries_{};
};

}  // namespace edvr
