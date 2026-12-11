// The vertex shaders (and pairs) the screen and weapon motion fixes name, as pure data and predicates, so the fixes that test a draw
// against them (screen_motion.cpp, weapon_motion.cpp) and the may-want byte stored at the vertex shader's bind (vs_may_want.h) read
// one list. No module state is read here: whether a fix is live, failed or on this frame's source is the caller's own test.
#pragma once

#include <cstddef>
#include <cstdint>

namespace edvr {

struct ScreenMotionPair {
    uint64_t vs, ps;
};

// Flight 14:40:54, final LDR draws 932..938: GUI composites, not the earlier HDR cockpit/world effects or the GUI atlas builders.
constexpr ScreenMotionPair kScreenMotionUiPairs[] = {
    {0x40A7736ED56EF38Full, 0xDB899F4BD577F2E5ull},
    {0xB232077D472397FDull, 0x72B92CF7CB0182D0ull},
    {0xF8B8F9BD03EE64A5ull, 0x015EF9349EC097E8ull},
};
// The 2D screen's composite, the draw that names the world's source (screenMotionRecognize).
constexpr ScreenMotionPair kScreenMotionRecognizePair = {0x354FFA688F456FB6ull, 0xCFE84157BC76E921ull};

inline bool screenMotionUiPair(uint64_t vs, uint64_t ps) {
    for (const ScreenMotionPair& p : kScreenMotionUiPairs)
        if (p.vs == vs && p.ps == ps) return true;
    return false;
}
inline bool screenMotionUiPairVs(uint64_t vs) {
    for (const ScreenMotionPair& p : kScreenMotionUiPairs)
        if (p.vs == vs) return true;
    return false;
}
inline bool screenMotionRecognizePair(uint64_t vs, uint64_t ps) {
    return vs == kScreenMotionRecognizePair.vs && ps == kScreenMotionRecognizePair.ps;
}

// The first-person weapon and tool vertex shaders whose animated vertices the weapon motion pass re-reads.
constexpr uint64_t kWeaponMotionFamilyVs[] = {
    0xB959D660CFF69FDFull, 0x67AE6A496923EFE7ull, 0x9431170286419DBAull, 0xB2652AC486875E77ull, 0xE4CC5ED18EE4BDCFull,
};
inline bool weaponMotionFamilyHash(uint64_t vs) {
    for (uint64_t v : kWeaponMotionFamilyVs)
        if (v == vs) return true;
    return false;
}

}  // namespace edvr
