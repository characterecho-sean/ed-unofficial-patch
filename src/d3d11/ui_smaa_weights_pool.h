#pragma once

#include <cstdint>
#include <memory>
#include <vector>

namespace edvr {

struct UiSmaaWeightsKey {
    const void* device = nullptr;
    uint32_t width = 0, height = 0, format = 0;

    bool operator==(const UiSmaaWeightsKey& other) const {
        return device == other.device && width == other.width && height == other.height && format == other.format;
    }
};

// Render-thread scratch registry. Layers own the resources; expired entries retain no GPU allocation.
template <class Resource>
class UiSmaaWeightsPool {
public:
    template <class Create>
    std::shared_ptr<Resource> acquire(const UiSmaaWeightsKey& key, Create create) {
        if (!key.device || !key.width || !key.height || !key.format) return nullptr;
        for (auto it = entries_.begin(); it != entries_.end();) {
            auto resource = it->resource.lock();
            if (!resource) {
                it = entries_.erase(it);
            } else {
                if (it->key == key) return resource;
                ++it;
            }
        }
        auto resource = std::make_shared<Resource>();
        if (!create(*resource)) return nullptr;
        entries_.push_back({key, resource});
        return resource;
    }

    // Forget reuse candidates. Existing layers keep their leases until they release their targets.
    void reset() { entries_.clear(); }

private:
    struct Entry {
        UiSmaaWeightsKey key;
        std::weak_ptr<Resource> resource;
    };
    std::vector<Entry> entries_;
};

}  // namespace edvr
