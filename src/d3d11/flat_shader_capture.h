#pragma once

#include <cstddef>
#include <cstdint>

namespace edvr {
// Creation-time cache for the manually armed, exact-resource producer probe.
// Count and byte budgets are independent; arithmetic never wraps.
inline constexpr bool flatProbeShaderFits(size_t count, size_t used, size_t incoming) {
    constexpr size_t budget = 16u * 1024u * 1024u;
    return count < 2048 && incoming > 0 && incoming <= 1024u * 1024u &&
        used <= budget && incoming <= budget - used;
}
// Missing bytecodes in the verified Epic 37062878/frame36865 contract.
// This is capture admission only; it grants no motion or treatment support.
struct FlatShaderCaptureKey { char stage; uint64_t hash; };
inline constexpr FlatShaderCaptureKey kFlatShaderCaptureKeys[] = {
    {'v', 0x1F3AD1584D7FA3C8ull}, {'v', 0x4D516EF05C68FFA5ull},
    {'v', 0x06DFDD62A0DF8791ull}, {'v', 0x8BD7C37ABCEE7E45ull},
    {'v', 0x65A104DD004F56B8ull}, {'v', 0x8176C9726939E516ull},
    {'p', 0x147E748F4CD3AE9Aull}, {'p', 0x5E17E115A911BF3Aull},
    {'p', 0x17D38FAC3280DC85ull}, {'p', 0xEBA3FAA76D616AB6ull},
    {'p', 0xBA65C50BBA1ECCBBull}, {'p', 0x40E82D7E4A32D1FFull},
    {'p', 0xFEE777E92850B390ull},
    // 2026-10-03 flat on-foot camera conflicts: capture both exact shader
    // pairs before considering any change to HDR camera admission.
    {'v', 0xD82FF0374080640Dull}, {'p', 0x46F92DC71BF8DFA5ull},
    {'v', 0x479789D0AA4876DFull}, {'p', 0xA80A924286B9BEB2ull},
};
inline constexpr size_t kFlatShaderCaptureCount =
    sizeof(kFlatShaderCaptureKeys) / sizeof(kFlatShaderCaptureKeys[0]);
inline constexpr uint32_t flatShaderCaptureBit(bool flat, char stage, uint64_t hash) {
    if (flat) for (size_t i = 0; i < kFlatShaderCaptureCount; ++i)
        if (kFlatShaderCaptureKeys[i].stage == stage && kFlatShaderCaptureKeys[i].hash == hash)
            return uint32_t(1) << i;
    return 0;
}
static_assert(kFlatShaderCaptureCount == 17 && kFlatShaderCaptureCount <= 32,
              "bounded capture mask must cover the exact missing shader set");
} // namespace edvr
