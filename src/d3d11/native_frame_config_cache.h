#pragma once

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <string>

namespace edvr {

constexpr std::size_t kNativeFrameTrimCount = 3;

// Used under the native-frame mutex. TokenCapacity is the publisher's buffer
// size, including its terminating NUL; no headset token is shortened here.
template<std::size_t TokenCapacity>
struct NativeFrameConfigCache {
    static_assert(TokenCapacity > 0, "headset tokens need a terminating NUL");
    std::string trimValues[kNativeFrameTrimCount];
    bool weaponStability = true;
    bool turboMode = false;
    bool headset = false;
    char runtimeToken[TokenCapacity]{};
    char systemToken[TokenCapacity]{};

    bool needsRead(uint32_t generation) const {
        return !m_read || generation != m_generation;
    }

    void update(uint32_t generation, const std::string (&values)[kNativeFrameTrimCount],
                bool weapon, bool turbo) {
        for (std::size_t i = 0; i < kNativeFrameTrimCount; ++i) {
            if (trimValues[i] != values[i]) m_trimResolved = false;
            trimValues[i] = values[i];
        }
        weaponStability = weapon;
        turboMode = turbo;
        m_generation = generation;
        m_read = true;
    }

    bool needsTrimResolution(bool haveHeadset, const char (&runtime)[TokenCapacity],
                             const char (&system)[TokenCapacity]) {
        char rt[TokenCapacity]{}, sys[TokenCapacity]{};
        if (haveHeadset) {
            // Bound both the copy and strcmp, even if a publisher fills its
            // entire buffer. Valid tokens already fit with their NUL intact.
            std::memcpy(rt, runtime, TokenCapacity - 1);
            std::memcpy(sys, system, TokenCapacity - 1);
        }
        if (headset != haveHeadset || std::strcmp(runtimeToken, rt) != 0 ||
            std::strcmp(systemToken, sys) != 0) {
            m_trimResolved = false;
            headset = haveHeadset;
            std::memcpy(runtimeToken, rt, TokenCapacity);
            std::memcpy(systemToken, sys, TokenCapacity);
        }
        return !m_trimResolved;
    }

    void finishTrimResolution() { m_trimResolved = true; }
    bool hasTrim() const { return m_trimResolved; }
    void reset() {
        m_read = false;
        m_trimResolved = false;
    }

private:
    uint32_t m_generation = 0;
    bool m_read = false;
    bool m_trimResolved = false;
};

} // namespace edvr
