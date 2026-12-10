#pragma once
#include <cstdint>
#ifdef EDVR_VR_OCCLUSION_EYE_TEST
#include <cstddef>
#endif

namespace edvr {

// Installs VR stereo right-eye occlusion slot routing on build 337337.
// Stands down cleanly (one log line, zero bytes patched) on flat-only installs or unknown builds.
void vrOcclusionEyeInstall(bool noVrScope);

// Once-a-second tick from device_hook.cpp's Present loop: emits the 10-minute heartbeat while live.
void vrOcclusionEyePoll(uint64_t nowMs);

#ifdef EDVR_VR_OCCLUSION_EYE_TEST
struct VrOccEyeTestState {
    bool installed = false;
    bool enabled = false;
    uint64_t liveRightBit = 0;
    uint64_t stereoFrames = 0;
    uint64_t rightTagged = 0;
    bool seenMinMax = false;
    bool seenBox = false;
    bool seenAabb = false;
    bool seenSite1 = false;
    bool seenSite2 = false;
};
void vrOcclusionEyeTestSetImage(const uint8_t* base);
void vrOcclusionEyeTestSetVrProfile(bool vrProfile);
void vrOcclusionEyeTestSetEnabled(bool enabled);
void vrOcclusionEyeTestReset();
VrOccEyeTestState vrOcclusionEyeTestState();
size_t vrOcclusionEyeTestLineCount();
const char* vrOcclusionEyeTestLine(size_t i);
#endif

}  // namespace edvr
