#pragma once

#include <cstddef>
#include <cstdint>
#include <d3d12.h>
#include <dxgi1_6.h>

#include "fg_hud_motion.h"

namespace edvr {

// Physical camera metadata, independent of any graphics API or FG SDK.
// A producer marks it valid only when it belongs to the same render/depth
// inputs. The clip rows alone may be relative to a separate world origin.
// Position and the unit basis vectors share the producer's coordinate frame.
// Near/far are physical, unswapped planes in view-space units; lengths become
// metres through viewSpaceToMeters. Vertical FOV is in radians.
struct FgCameraParameters {
    float position[3] = {}, right[3] = {}, up[3] = {}, forward[3] = {};
    float nearPlane = 0.f, farPlane = 0.f;
    float verticalFov = 0.f;
    float viewSpaceToMeters = 0.f;
    bool valid = false;
};

struct FgCamera {
    float rows[4][4] = {};  // row-vector clip transform
    float frameMs = 0.f;
    bool valid = false;
    FgCameraParameters parameters;
};

struct FgJitter {
    float x = 0.f, y = 0.f;   // positive right/down, in render pixels
};

struct FgReset {
    bool history = false;
};

struct FgResource {
    ID3D12Resource* resource = nullptr;
    D3D12_RESOURCE_STATES state = D3D12_RESOURCE_STATE_COMMON;
};

// Borrowed for recording on list. Motion is current -> previous, in render
// pixels. The caller must submit the list on the presenter's queue.
struct FgRenderInputs {
    ID3D12GraphicsCommandList* list = nullptr;
    FgResource motion, depth;
    uint32_t width = 0, height = 0;
    FgJitter jitter;
    FgReset reset;
    FgCamera camera;
    uint32_t frameId = 0;
};

// Display-size resources borrowed for recording on list. HUD-less may alias
// colour when the UI is already composed in it.
struct FgPresentationInputs {
    ID3D12GraphicsCommandList* list = nullptr;
    FgResource color, hudless, uiTexture;
    uint32_t width = 0, height = 0;
    FgHudDecision hud;
    uint32_t frameId = 0;
};

struct FgPresentationTags {
    bool hudlessAccepted = true;
    bool uiAccepted = true;
};

struct FgPresentStatus {
    bool valid = false;
    uint32_t framesPresented = 0;
    int64_t qpc = 0;
    bool generationSuppressed = false;
};

class IFgBackend {
public:
    virtual ~IFgBackend() = default;

    virtual bool Prepare(ID3D12Device*, uint32_t width, uint32_t height, DXGI_FORMAT, char* why, size_t whySize) = 0;
    virtual bool CreatePresenter(HWND, const DXGI_SWAP_CHAIN_DESC1&, ID3D12CommandQueue*, IDXGIFactory2*,
                                 IDXGISwapChain4**, char* why, size_t whySize) = 0;
    virtual bool BeginPresentation(char* why, size_t whySize) = 0;
    // Called once for each Prepare attempt, after the host releases its proxy.
    virtual void Shutdown() = 0;
    virtual uint32_t MaxGeneratedFrames() const = 0;
    virtual bool HudlessMode() const = 0;
    // True when the backend can take FOLLOW (fg_hud_motion.h): the cockpit HUD inside the HUD-less picture, with the UI
    // texture carrying it apart. A backend that finds the UI only by comparing the HUD-less picture with the back buffer
    // must answer false: in FOLLOW the two match, it sees no UI, and it moves the HUD with the scene's motion.
    virtual bool HudCanFollow() const = 0;

    virtual bool TagRenderInputs(const FgRenderInputs&) = 0;
    // Why the last TagRenderInputs refused, as a static string for the log; "" when it accepted or the backend does not say.
    virtual const char* LastInputRefusal() const { return ""; }
    virtual FgPresentationTags TagPresentation(const FgPresentationInputs&) = 0;
    virtual void StartFrame(uint32_t frameId) = 0;
    virtual void EndRenderSubmit(uint32_t frameId) = 0;
    virtual void SetEnabled(bool enabled, uint32_t frameId, const char* reason) = 0;
    virtual bool SetGeneratedFrames(uint32_t count) = 0;
    virtual void BeforePresent(bool stopped) = 0;
    virtual void BeginPresent(uint32_t frameId, bool hasFrame) = 0;
    virtual FgPresentStatus EndPresent(uint32_t frameId, bool hasFrame) = 0;
};

}  // namespace edvr
