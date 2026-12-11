#pragma once

#include <atomic>
#include <cstdint>

namespace edvr::openxr {

inline bool sampleProducerGpuCopy(std::atomic<uint32_t>& copyCount) noexcept {
    return (copyCount.fetch_add(1, std::memory_order_relaxed) & 15u) == 0;
}

} // namespace edvr::openxr
