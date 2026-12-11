#pragma once

namespace edvr {

// Direct bridge inputs belong to one upscaler slot even when callers reuse a texture between eyes.
inline bool upscalerInputIdentityMatches(const void* texture, unsigned slot,
                                        const void* cachedTexture, unsigned cachedSlot) {
    return texture && texture == cachedTexture && slot == cachedSlot;
}

} // namespace edvr
