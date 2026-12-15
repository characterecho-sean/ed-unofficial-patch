#pragma once

#include "fg_backend.h"

#include <memory>

namespace edvr {

struct FgEnablePolicy {
    bool wanted = false;
    bool flatProfile = false;
    uint32_t generatedFrames = 1;
    const char* disabledReason = "frame generation setting is off";
};

// Render-thread owner of the DX12 presenter and its frame ids. The producer
// owns its resource handoff and drains it before resize or StopPresentation.
class FgHost {
public:
    // Diagnostic labels must outlive the host's published samples.
    explicit FgHost(std::unique_ptr<IFgBackend>, const char* logTag, const char* missingInputsReason,
                    const char* statusName = "frame generation present status");
    ~FgHost();

    bool Prepare(ID3D12Device*, ID3D12CommandQueue*, uint32_t width, uint32_t height, DXGI_FORMAT,
                 char* why, size_t whySize);
    bool CreatePresenter(HWND, uint32_t width, uint32_t height, DXGI_FORMAT, char* why, size_t whySize);
    bool BeginPresentation(char* why, size_t whySize);
    void StopPresentation();

    IDXGISwapChain4* Presenter() const;
    IDXGIFactory2* Factory() const;
    const char* Tag() const;
    bool Tearing() const;
    uint32_t FrameId() const;
    bool HudlessMode() const;
    bool HudCanFollow() const;
    // Why the last TagRenderInputs refused (the host's own check or the backend's), "" once one was accepted.
    const char* LastInputRefusal() const;
    HRESULT Resize(uint32_t width, uint32_t height, DXGI_FORMAT);
    void SetExclusiveFullscreen(bool fullscreen);
    void InvalidateEnableState();
    UINT PresentFlags(UINT interval, UINT flags) const;
    void StartFrame();
    void EndRenderSubmit();
    void NoteCamera(const FgCamera&);
    FgHudDecision HudDecision(const FgHudPose&, double thresholdDeg);
    FgHudDecision HudDecision() const;
    // True only when the backend recorded this frame's motion and depth tags.
    bool TagRenderInputs(const FgRenderInputs&);
    void CommitRenderInputs(bool submitted);
    FgPresentationTags TagPresentation(const FgPresentationInputs&);

    void BeforePresent(bool stopped);
    HRESULT PresentTest(UINT interval, UINT flags, IDXGISwapChain* shown) const;
    HRESULT Present(UINT interval, UINT flags, const FgEnablePolicy&);
    void DropFrame(const char* why);
    void UseFallback();
    void CountPlainPresent(IDXGISwapChain* shown, HRESULT result);
    void NotePresentFailure(const char* which, HRESULT result) const;

    static constexpr UINT kProxyBuffers = 3;

private:
    void SampleFrameStatistics(IDXGISwapChain* shown);
    void PublishPresented();

    struct State;
    std::unique_ptr<State> state_;
};

// Published by the render thread. Readers can sample them independently of
// the presenter's lifetime.
void fgHostSetBridged(bool);
bool fgHostBridged();
bool fgHostExclusiveFullscreen();
bool fgHostBridgedThisSession();
uint32_t fgHostActiveGeneratedFrames();
bool fgHostPresentStats(uint64_t* presented, uint64_t* qpc, const char** source);
const char* fgHostPresentUnavailableWhy();

}  // namespace edvr
