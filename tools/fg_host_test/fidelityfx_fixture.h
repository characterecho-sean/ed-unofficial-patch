#pragma once

#include <cstdint>

// A third-party API boundary fixture, compiled as a DLL beside this rig only.
// It never generates an image or represents hardware support.
enum class FfxFixtureFault : uint32_t { None, NoProvider, Create, Configure, Prepare, Generate, Destroy };

struct FfxFixtureReceipt {
    uint32_t liveContexts = 0, prepares = 0, generates = 0, orderErrors = 0, uiRegistrations = 0;
    uint32_t creates = 0, destroys = 0, configures = 0, waits = 0;
    uint32_t width = 0, height = 0, frameId = 0;
    bool enabled = false, reset = false;
    float nearPlane = 0, farPlane = 0, fov = 0, meters = 0, frameMs = 0;
    float position[3]{}, right[3]{}, up[3]{}, forward[3]{};
    float jitterX = 0, jitterY = 0, motionX = 0, motionY = 0;
    void* hudless = nullptr;
    void* presentColor = nullptr;
};
