#pragma once
// Fleet Carrier corridor bulkhead doorway occlusion-culling exemption (issue #343).
// Always on in both VR and flat profiles (no config key); idle at zero relay cost outside Fleet Carriers on foot.
// Pure rules, build-337337 pins, and formatters live in carrier_door_occlusion_core.h; the rig is
// tools/carrier_door_occlusion_test.
#include <cstddef>
#include <cstdint>

namespace edvr {

// Install the TestBox and TestSphere hooks once at D3D11 startup (both VR and flat profiles).
// Stands down cleanly with one log line on any build other than 337337 or on any prologue/call-site mismatch.
void carrierDoorOcclusionInstall();

// Poll once a second on the Present thread after the config reload: activates the exemption only while on foot
// aboard a Fleet Carrier (journal_station::atCarrier + Flags2 on-foot bit + gameplay), and logs heartbeats.
void carrierDoorOcclusionPoll(uint64_t nowMs);

#ifdef EDVR_CARRIER_DOOR_OCCLUSION_TEST
struct CarrierDoorTestState {
    bool installed = false;
    bool active = false;
    uint64_t checked = 0;
    uint64_t prevented = 0;
    uint64_t preventedEval = 0;
    uint64_t preventedBucket = 0;
    uint64_t preventedBox = 0;
    uint64_t preventedSphere = 0;
};
void carrierDoorOcclusionTestSetImage(const uint8_t* base);
void carrierDoorOcclusionTestReset();
void carrierDoorOcclusionTestSetActive(bool active);
bool carrierDoorOcclusionTestEnterScope(uintptr_t arg, uint8_t site);
void carrierDoorOcclusionTestLeaveScope();
CarrierDoorTestState carrierDoorOcclusionTestState();
size_t carrierDoorOcclusionTestLineCount();
const char* carrierDoorOcclusionTestLine(size_t i);
#endif

}  // namespace edvr
