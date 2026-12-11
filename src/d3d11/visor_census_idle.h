#pragma once

#include <cstdint>

namespace edvr {
namespace visorcensus {

// Keep the full-frame copies through short gaps in visor draws. Staging
// readbacks own their small buffers and do not need these copies to survive.
constexpr uint32_t kCopyIdleFrames = 120;

class CopyIdlePolicy {
public:
    void begin() noexcept { m_began = true; }

    // Called once per frame, after its draws. A sample waiting to run still
    // owns its copies; a queued staging readback does not.
    bool frameBoundary(bool pending = false) noexcept {
        if (m_began || pending) {
            m_began = false;
            m_idleFrames = 0;
            return false;
        }
        if (m_idleFrames < kCopyIdleFrames) ++m_idleFrames;
        return m_idleFrames == kCopyIdleFrames;
    }

private:
    uint32_t m_idleFrames = 0;
    bool m_began = false;
};

}  // namespace visorcensus
}  // namespace edvr
