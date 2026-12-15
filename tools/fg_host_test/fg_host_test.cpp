#include "fg_d3d11_handoff.h"
#include "fg_frame_sequence.h"
#include "dlss_fg_timing.h"
#include "../../src/common/frame_generation_policy.h"

#include <cstdio>
#include <cstring>
#include <vector>

#ifdef _WIN32
#include "dlss_fg_backend.h"
#include "fg_host.h"
#include "fg_camera_parameters.h"
#include "fg_com_identity.h"
#include "fg_frame_time.h"
#include "fsr_fg_backend.h"
#include "fidelityfx_runtime.h"
#include "load_proc.h"

#include <cfloat>
#include <cmath>
#include <limits>
#include <wrl/client.h>

#if EDVR_HAVE_FSR4
#include "fidelityfx_fixture.h"
#pragma warning(push, 0)
#include <FidelityFX/framegeneration/include/ffx_framegeneration.h>
#include <FidelityFX/framegeneration/include/dx12/ffx_api_framegeneration_dx12.h>
#pragma warning(pop)
#endif

#include <memory>
#endif

namespace {
using namespace edvr;
unsigned checks = 0;
unsigned failures = 0;

void check(bool ok, const char* what) {
    ++checks;
    if (ok) return;
    ++failures;
    std::printf("FAIL: %s\n", what);
}

#include "dlss_boundary_tests.h"

FgRequest settings(const char* selector, bool legacyOn, int legacyFrames, int multiplier = 0) {
    return readFrameGeneration(
        selector ? selector : kFgAbsent,
        [&](bool) { return legacyOn; },
        [&](int def, int lo, int hi) { return legacyFrames ? std::clamp(legacyFrames, lo, hi) : def; },
        [&](int def, int lo, int hi) { return multiplier ? std::clamp(multiplier, lo, hi) : def; });
}

void testBackendSelection() {
    const FgCandidates xessOnly{true, false, false};
    const FgCandidates all{true, true, true};
    const FgRequest legacy = settings(nullptr, true, 3, 2);
    check(legacy.legacy && legacy.generatedFrames == 3 && selectFrameGeneration(legacy, all) == FgChoice::Xess,
          "absent selector preserves the legacy XeSS choice and its three generated frames");
    check(selectFrameGeneration(settings(nullptr, false, 2), all) == FgChoice::Off,
          "absent selector and legacy Off never start a runtime");
    check(selectFrameGeneration(settings("off", true, 3), all) == FgChoice::Off,
          "explicit Off wins over an enabled legacy XeSS setting");
    check(selectFrameGeneration(settings("", true, 3), all) == FgChoice::Off,
          "a present empty selector does not reactivate the legacy setting");
    const FgRequest dlss = settings("DLSS", true, 3);
    check(!dlss.legacy && dlss.generatedFrames == 1 && selectFrameGeneration(dlss, all) == FgChoice::Dlss,
          "explicit DLSS defaults to two total frames and ignores the legacy multiplier");
    check(selectFrameGeneration(dlss, xessOnly) == FgChoice::Off,
          "unsupported explicit DLSS leaves the game on plain presentation");
    check(selectFrameGeneration(settings("fsr", true, 1), xessOnly) == FgChoice::Off,
          "an unsupported explicit FSR request leaves rendered presentation");
    const FgRequest automatic = settings("auto", false, 1, 4);
    check(automatic.generatedFrames == 3 && selectFrameGeneration(automatic, all) == FgChoice::Dlss,
          "Auto requests three generated frames and prefers supported DLSS");
    check(selectFrameGeneration(automatic, {true, false, true}) == FgChoice::Fsr &&
              selectFrameGeneration(automatic, xessOnly) == FgChoice::Xess,
          "Auto tries an available vendor backend before XeSS");
    check(!keepFrameGeneration(dlss, FgChoice::Xess) && keepFrameGeneration(automatic, FgChoice::Xess),
          "switching to a different explicit vendor pauses the existing presenter until restart");
    check(clampGeneratedFrames(3, 1) == 1 && clampGeneratedFrames(3, 3) == 3 &&
              clampGeneratedFrames(3, 0) == 0,
          "generated frames obey the runtime maximum, including no support");
    check(!frameGenerationRowHidden("fix.xess_frame_generation", kFgAbsent) &&
              frameGenerationRowHidden("fix.xess_generated_frames", "off") &&
              frameGenerationRowHidden("fix.frame_generation_multiplier", kFgAbsent) &&
              !frameGenerationRowHidden("fix.frame_generation_multiplier", "auto"),
          "the active schema owns the settings shown in both panels");
}

void testVendorAutoPriority() {
    check(fgAdapterVendorFromId(0x10DEu) == FgAdapterVendor::Nvidia &&
              fgAdapterVendorFromId(0x1002u) == FgAdapterVendor::Amd &&
              fgAdapterVendorFromId(0x8086u) == FgAdapterVendor::Intel &&
              fgAdapterVendorFromId(0u) == FgAdapterVendor::Unknown &&
              fgAdapterVendorFromId(0x1414u) == FgAdapterVendor::Unknown,
          "PCI vendor IDs map to NVIDIA, AMD, Intel, or Unknown");

    const FgRequest automatic = settings("auto", false, 1, 2);
    const FgCandidates none{false, false, false};
    const FgCandidates all{true, true, true};
    const FgCandidates xessOnly{true, false, false};
    const FgCandidates dlssOnly{false, true, false};
    const FgCandidates fsrOnly{false, false, true};
    const FgCandidates xessAndFsr{true, false, true};
    const FgCandidates xessAndDlss{true, true, false};
    const FgCandidates dlssAndFsr{false, true, true};

    // NVIDIA: DLSS -> XeSS -> FSR
    check(selectFrameGeneration(automatic, all, FgAdapterVendor::Nvidia) == FgChoice::Dlss &&
              selectFrameGeneration(automatic, xessAndFsr, FgAdapterVendor::Nvidia) == FgChoice::Xess &&
              selectFrameGeneration(automatic, fsrOnly, FgAdapterVendor::Nvidia) == FgChoice::Fsr &&
              selectFrameGeneration(automatic, xessOnly, FgAdapterVendor::Nvidia) == FgChoice::Xess &&
              selectFrameGeneration(automatic, dlssOnly, FgAdapterVendor::Nvidia) == FgChoice::Dlss &&
              selectFrameGeneration(automatic, none, FgAdapterVendor::Nvidia) == FgChoice::Off,
          "Auto on NVIDIA prefers DLSS, then XeSS, then FSR");

    // AMD: FSR -> XeSS -> DLSS
    check(selectFrameGeneration(automatic, all, FgAdapterVendor::Amd) == FgChoice::Fsr &&
              selectFrameGeneration(automatic, xessAndDlss, FgAdapterVendor::Amd) == FgChoice::Xess &&
              selectFrameGeneration(automatic, dlssOnly, FgAdapterVendor::Amd) == FgChoice::Dlss &&
              selectFrameGeneration(automatic, xessOnly, FgAdapterVendor::Amd) == FgChoice::Xess &&
              selectFrameGeneration(automatic, fsrOnly, FgAdapterVendor::Amd) == FgChoice::Fsr &&
              selectFrameGeneration(automatic, none, FgAdapterVendor::Amd) == FgChoice::Off,
          "Auto on AMD prefers FSR, then XeSS, then DLSS");

    // Intel: XeSS -> FSR -> DLSS (preserves 3x/4x XeSS-FG on Intel Arc)
    check(selectFrameGeneration(automatic, all, FgAdapterVendor::Intel) == FgChoice::Xess &&
              selectFrameGeneration(automatic, dlssAndFsr, FgAdapterVendor::Intel) == FgChoice::Fsr &&
              selectFrameGeneration(automatic, dlssOnly, FgAdapterVendor::Intel) == FgChoice::Dlss &&
              selectFrameGeneration(automatic, fsrOnly, FgAdapterVendor::Intel) == FgChoice::Fsr &&
              selectFrameGeneration(automatic, xessOnly, FgAdapterVendor::Intel) == FgChoice::Xess &&
              selectFrameGeneration(automatic, none, FgAdapterVendor::Intel) == FgChoice::Off,
          "Auto on Intel prefers XeSS, then FSR, then DLSS");

    // Unknown (explicit and default): DLSS -> FSR -> XeSS
    check(selectFrameGeneration(automatic, all, FgAdapterVendor::Unknown) == FgChoice::Dlss &&
              selectFrameGeneration(automatic, xessAndFsr, FgAdapterVendor::Unknown) == FgChoice::Fsr &&
              selectFrameGeneration(automatic, xessOnly, FgAdapterVendor::Unknown) == FgChoice::Xess &&
              selectFrameGeneration(automatic, none, FgAdapterVendor::Unknown) == FgChoice::Off,
          "Auto on Unknown vendor preserves DLSS, then FSR, then XeSS order");

    // Explicit requests behave identically regardless of adapter vendor.
    const FgRequest reqDlss = settings("dlss", false, 1, 2);
    const FgRequest reqFsr = settings("fsr", false, 1, 2);
    const FgRequest reqXess = settings("xess", false, 1, 2);
    const FgRequest reqOff = settings("off", true, 3, 4);
    for (FgAdapterVendor v : {FgAdapterVendor::Unknown, FgAdapterVendor::Nvidia,
                              FgAdapterVendor::Amd, FgAdapterVendor::Intel}) {
        check(selectFrameGeneration(reqDlss, all, v) == FgChoice::Dlss &&
                  selectFrameGeneration(reqDlss, xessAndFsr, v) == FgChoice::Off &&
                  selectFrameGeneration(reqFsr, all, v) == FgChoice::Fsr &&
                  selectFrameGeneration(reqFsr, xessAndDlss, v) == FgChoice::Off &&
                  selectFrameGeneration(reqXess, all, v) == FgChoice::Xess &&
                  selectFrameGeneration(reqXess, dlssAndFsr, v) == FgChoice::Off &&
                  selectFrameGeneration(reqOff, all, v) == FgChoice::Off,
              "explicit frame generation choices ignore adapter vendor preference");
    }
}

void testSessionLifecycle() {
    const FgRequest reqAuto = settings("auto", false, 1, 2);
    const FgRequest reqDlss = settings("dlss", false, 1, 2);
    const FgRequest reqFsr = settings("fsr", false, 1, 2);
    const FgRequest reqXess = settings("xess", false, 1, 2);
    const FgRequest reqOff = settings("off", false, 1, 2);

    // Stepping fix.frame_generation in F8 while staying in flat profile only pauses;
    // stepping back to the session backend or Auto resumes without retiring the bridge.
    check(frameGenerationSessionLifecycle(true, reqFsr, FgChoice::Fsr) == FgSessionLifecycle::Active &&
              frameGenerationSessionLifecycle(true, reqDlss, FgChoice::Fsr) == FgSessionLifecycle::Pause &&
              frameGenerationSessionLifecycle(true, reqXess, FgChoice::Fsr) == FgSessionLifecycle::Pause &&
              frameGenerationSessionLifecycle(true, reqOff, FgChoice::Fsr) == FgSessionLifecycle::Pause &&
              frameGenerationSessionLifecycle(true, reqAuto, FgChoice::Fsr) == FgSessionLifecycle::Active &&
              frameGenerationSessionLifecycle(true, reqFsr, FgChoice::Fsr) == FgSessionLifecycle::Active,
          "cycling fix.frame_generation in flat pauses an FSR session instead of retiring it");

    check(frameGenerationSessionLifecycle(true, reqDlss, FgChoice::Dlss) == FgSessionLifecycle::Active &&
              frameGenerationSessionLifecycle(true, reqFsr, FgChoice::Dlss) == FgSessionLifecycle::Pause &&
              frameGenerationSessionLifecycle(true, reqOff, FgChoice::Dlss) == FgSessionLifecycle::Pause &&
              frameGenerationSessionLifecycle(true, reqAuto, FgChoice::Dlss) == FgSessionLifecycle::Active,
          "cycling fix.frame_generation in flat pauses a DLSS session instead of retiring it");

    check(frameGenerationSessionLifecycle(true, reqXess, FgChoice::Xess) == FgSessionLifecycle::Active &&
              frameGenerationSessionLifecycle(true, reqDlss, FgChoice::Xess) == FgSessionLifecycle::Pause &&
              frameGenerationSessionLifecycle(true, reqOff, FgChoice::Xess) == FgSessionLifecycle::Pause &&
              frameGenerationSessionLifecycle(true, reqAuto, FgChoice::Xess) == FgSessionLifecycle::Active,
          "cycling fix.frame_generation in flat pauses an XeSS session instead of retiring it");

    check(frameGenerationSessionLifecycle(true, reqAuto, FgChoice::Off) == FgSessionLifecycle::Pause,
          "an inactive session stays paused while in flat profile");

    // Leaving the flat profile retires the session backend permanently.
    check(frameGenerationSessionLifecycle(false, reqFsr, FgChoice::Fsr) == FgSessionLifecycle::Retire &&
              frameGenerationSessionLifecycle(false, reqDlss, FgChoice::Dlss) == FgSessionLifecycle::Retire &&
              frameGenerationSessionLifecycle(false, reqXess, FgChoice::Xess) == FgSessionLifecycle::Retire &&
              frameGenerationSessionLifecycle(false, reqAuto, FgChoice::Dlss) == FgSessionLifecycle::Retire &&
              frameGenerationSessionLifecycle(false, reqOff, FgChoice::Fsr) == FgSessionLifecycle::Retire,
          "leaving the flat profile retires the session backend");
}

void testDlssTiming() {
    using Phase = DlssFgPhase;
    DlssFgFrameOrder order;
    check(!order.Accept(11, Phase::PresentStart), "Present cannot manufacture a simulation frame");
    check(order.Accept(11, Phase::SimulationStart), "the first simulation entry can pace frame 11");
    check(!order.Accept(11, Phase::SimulationStart), "re-entering the same simulation frame cannot Sleep twice");
    check(order.Accept(11, Phase::InputPing) && !order.Accept(11, Phase::InputPing),
          "one input ping can be attributed to the admitted frame");
    check(order.Accept(11, Phase::SimulationEnd) && order.Accept(11, Phase::RenderStart) &&
              order.Accept(12, Phase::SimulationStart),
          "the next simulation can start with the previous render still in flight");
    check(!order.Accept(12, Phase::PresentStart) && !order.Accept(11, Phase::PresentStart),
          "neither an unrelated simulation nor an unfinished render can supply Present markers");
    check(order.Accept(11, Phase::RenderEnd) && order.Accept(11, Phase::PresentStart) &&
              order.Accept(11, Phase::PresentEnd) && !order.Accept(11, Phase::PresentEnd),
          "the completed render supplies one matched pair of Present markers");
}

void testSubmittedTags() {
    FgFrameSequence frames;
    frames.TagRecorded();
    frames.CommitInputs(false);
    check(!frames.InputsTagged() && frames.InputsFailed(), "a list that did not run contributes no tags");
    check(!frames.Evaluate(true).enabled, "an unsubmitted list cannot enable generation");
    frames.Advance();

    frames.TagRecorded();
    frames.CommitInputs(true);
    check(!frames.Evaluate(true).enabled, "one submitted frame does not enable generation");
    frames.Advance();
    frames.TagRecorded();
    frames.CommitInputs(true);
    check(frames.Evaluate(true).enabled, "two consecutive submissions enable generation");
    frames.Advance();
    check(!frames.Evaluate(true).enabled, "a frame lacking inputs disables generation");
}

void testCurrentFrameSources() {
    FgD3d11FrameSources sources{13, 13, 13};
    check(sources.HasTemporal(13) && sources.ComposedUi(13), "the current motion, depth, HUD-less color and UI can be tagged");
    check(!sources.HasTemporal(14) && !sources.HasHudless(14) && !sources.ComposedUi(14),
          "an unresolved next frame does not borrow the previous frame's inputs");
    sources.uiId = 14;
    check(!sources.ComposedUi(14), "a current UI texture without current HUD-less color is cleared");
    sources.hudlessId = 15;
    check(sources.HasHudless(15) && !sources.ComposedUi(15), "current HUD-less color without a current UI texture uses empty UI");
}

void testCopiedInputHistory() {
    FgCopiedInputHistory history;
    check(history.NeedsReset(7), "the first copied frame resets history");
    history.Submitted(7, true, true);
    check(!history.NeedsReset(8), "accepted render and presentation inputs preserve sequential history");
    history.Submitted(8, false, true);
    check(history.NeedsReset(9), "rejected motion and depth force reset despite accepted presentation tags");
    history.Submitted(9, true, true);
    history.Submitted(10, true, false);
    check(history.NeedsReset(11), "rejected presentation tags also force reset");
    history.Submitted(11, true, true);
    check(!history.NeedsReset(12) && history.NeedsReset(13), "history recovers after acceptance but not across a gap");
    history.Clear();
    check(history.NeedsReset(12), "resize clears copied-input history");
}

void testFallback() {
    FgFeederPresentation present;
    for (unsigned i = 0; i < 30; ++i) present.RecordCopy(false);
    check(!present.DropLimitExceeded() && present.Route(false) == FgPresentRoute::Frame,
          "30 consecutive missing copies keep the proxy");
    check(present.Route(true) == FgPresentRoute::Test, "test presents bypass frame submission");
    present.RecordCopy(false);
    check(present.DropLimitExceeded(), "the next missing copy requires fallback");
    check(present.Fault() && present.StartFallback(), "a fault starts fallback");
    check(present.Route(false) == FgPresentRoute::Plain, "fallback routes real frames to the plain presenter");
    check(present.Route(true) == FgPresentRoute::Test, "fallback test presents bypass frame submission");
    check(!present.Fault() && !present.StartFallback(), "a later fault cannot create another plain presenter");

    FgFeederPresentation terminal;
    check(terminal.Fault() && terminal.StartFallback() && terminal.Route(false) == FgPresentRoute::Plain,
          "a terminal fault switches to plain without waiting for dropped copies");
}

void testDroppedFrameHistory() {
    FgFrameSequence frames;
    frames.TagRecorded();
    frames.CommitInputs(true);
    frames.Evaluate(true);
    frames.Advance();
    // A dropped Present advances the frame without evaluating admission.
    frames.Advance();
    frames.TagRecorded();
    frames.CommitInputs(true);
    check(!frames.Evaluate(true).enabled, "a dropped frame breaks the initial consecutive-input run");
    frames.Advance();
    frames.TagRecorded();
    frames.CommitInputs(true);
    check(frames.Evaluate(true).enabled, "two current frames restore generation after a dropped frame");
    frames.Advance();
    // Even submitted inputs cannot preserve presentation history if that
    // frame was dropped before it reached the presenter.
    frames.TagRecorded();
    frames.CommitInputs(true);
    frames.Advance();
    frames.TagRecorded();
    frames.CommitInputs(true);
    const FgFrameEnable resumed = frames.Evaluate(true);
    check(!resumed.enabled && resumed.changed, "dropping a tagged frame reasserts disabled state on resumption");
}

void testHandoff() {
    FgD3d11Handoff handoff;
    check(handoff.NextIn() == 1 && handoff.NextIn() == 2, "the input fence advances on its own timeline");
    const unsigned first = handoff.NextSlot();
    check(handoff.NextOut() == 1 && handoff.LastOut() == 0, "an out signal reservation does not publish a copy");
    handoff.Submitted(first, 1);
    check(handoff.LastOut() == 1, "the next D3D11 copy waits for the last submitted D3D12 read");
    check(handoff.NextOut() == 2 && handoff.LastOut() == 1, "a drain advances the out fence without publishing a copy");
    check(handoff.NextIn() == 3, "advancing the out fence cannot change the in timeline");

    handoff.NextSlot();
    handoff.NextSlot();
    const unsigned reused = handoff.NextSlot();
    uint64_t observed = 0;
    check(!handoff.WaitToReuse(reused, [&](uint64_t value) { observed = value; return value == 0; }) && observed == 1,
          "a ring wrap refuses an allocator while its own fence is pending");
    check(handoff.WaitToReuse(reused, [](uint64_t value) { return value == 1; }),
          "the same allocator can be reused after its fence completes");
}

void testFullscreenTransition() {
    check(!fgFullscreenTransitionNeedsResize(false, true, false, false, false),
          "a proven windowed no-op SetFullscreenState(FALSE) does not force a resize");
    check(!fgFullscreenTransitionNeedsResize(true, true, true, true, false),
          "a proven fullscreen no-op SetFullscreenState(TRUE, nullptr) does not force a resize");
    check(fgFullscreenTransitionNeedsResize(true, true, true, true, true),
          "SetFullscreenState(TRUE, target) forces a resize in case the fullscreen output changed");
    check(fgFullscreenTransitionNeedsResize(false, true, false, true, false),
          "entering exclusive fullscreen forces a resize");
    check(fgFullscreenTransitionNeedsResize(true, true, true, false, false),
          "leaving exclusive fullscreen forces a resize");
    check(fgFullscreenTransitionNeedsResize(false, true, true, false, false),
          "leaving fullscreen entered via Alt+Enter since the last Present forces a resize");
    check(fgFullscreenTransitionNeedsResize(true, true, false, false, false),
          "an unsynced Alt+Enter exit to windowed still forces a resize before clearing cached fullscreen");
    check(fgFullscreenTransitionNeedsResize(false, true, true, true, false),
          "an unsynced Alt+Enter entry to fullscreen still forces a resize before caching fullscreen");
    check(fgFullscreenTransitionNeedsResize(true, true, false, true, false),
          "re-entering fullscreen after an Alt+Enter exit forces a resize");
    check(fgFullscreenTransitionNeedsResize(false, false, false, false, false),
          "failing GetFullscreenState forces a resize because unchanged windowed state is unproven");
    check(fgFullscreenTransitionNeedsResize(true, false, true, true, false),
          "failing GetFullscreenState forces a resize because unchanged fullscreen state is unproven");
}

#ifdef _WIN32
class Backend final : public IFgBackend {
public:
    Backend(unsigned& shutdowns, unsigned& presenterAttempts, bool failPrepare)
        : shutdowns_(shutdowns), presenterAttempts_(presenterAttempts), failPrepare_(failPrepare) {}

    bool Prepare(ID3D12Device*, uint32_t, uint32_t, DXGI_FORMAT, char*, size_t) override { return !failPrepare_; }
    bool CreatePresenter(HWND, const DXGI_SWAP_CHAIN_DESC1&, ID3D12CommandQueue*, IDXGIFactory2*, IDXGISwapChain4**,
                         char*, size_t) override {
        ++presenterAttempts_;
        return false;
    }
    bool BeginPresentation(char*, size_t) override { return false; }
    void Shutdown() override { ++shutdowns_; }
    uint32_t MaxGeneratedFrames() const override { return 1; }
    bool HudlessMode() const override { return false; }
    bool HudCanFollow() const override { return hudCanFollow_; }
    bool hudCanFollow_ = true;
    bool TagRenderInputs(const FgRenderInputs&) override { return false; }
    FgPresentationTags TagPresentation(const FgPresentationInputs&) override { return {}; }
    void StartFrame(uint32_t) override {}
    void EndRenderSubmit(uint32_t) override {}
    void SetEnabled(bool, uint32_t, const char*) override {}
    bool SetGeneratedFrames(uint32_t) override { return false; }
    void BeforePresent(bool) override {}
    void BeginPresent(uint32_t, bool) override {}
    FgPresentStatus EndPresent(uint32_t, bool) override { return {}; }

private:
    unsigned& shutdowns_;
    unsigned& presenterAttempts_;
    bool failPrepare_;
};

void testBackendRollback() {
    unsigned shutdowns = 0, presenterAttempts = 0;
    char why[200] = "";
    {
        FgHost host(std::make_unique<Backend>(shutdowns, presenterAttempts, true), "fg-host-test", "");
        check(!host.Prepare(nullptr, nullptr, 8, 8, DXGI_FORMAT_R8G8B8A8_UNORM, why, sizeof(why)),
              "a backend initialization failure propagates");
    }
    check(shutdowns == 1, "partial initialization rolls back on destruction");
    {
        FgHost host(std::make_unique<Backend>(shutdowns, presenterAttempts, false), "fg-host-test", "");
        check(host.Prepare(nullptr, nullptr, 8, 8, DXGI_FORMAT_R8G8B8A8_UNORM, why, sizeof(why)),
              "a backend may initialize before a window is available");
        check(!host.CreatePresenter(nullptr, 8, 8, DXGI_FORMAT_R8G8B8A8_UNORM, why, sizeof(why)) && presenterAttempts == 1,
              "the backend declines presenter creation and that refusal propagates");
        check(host.PresentTest(0, DXGI_PRESENT_TEST, nullptr) == S_OK && host.FrameId() == 1,
              "test presentation does not advance a frame id");
        host.StopPresentation();
        host.StopPresentation();
        check(shutdowns == 2, "explicit rollback stops a partial presenter once");
    }
    check(shutdowns == 2, "destruction does not stop the partial presenter again");
}

void testIsolatedFactories() {
    unsigned shutdowns = 0, attempts = 0;
    char why[200] = "";
    FgHost first(std::make_unique<Backend>(shutdowns, attempts, false), "fg-host-test", "");
    FgHost second(std::make_unique<Backend>(shutdowns, attempts, false), "fg-host-test", "");
    for (FgHost* host : {&first, &second}) {
        host->Prepare(nullptr, nullptr, 8, 8, DXGI_FORMAT_R8G8B8A8_UNORM, why, sizeof(why));
        host->CreatePresenter(nullptr, 8, 8, DXGI_FORMAT_R8G8B8A8_UNORM, why, sizeof(why));
    }
    check(attempts == 2 && first.Factory() && second.Factory() && first.Factory() != second.Factory(),
          "each presenter receives its own private DXGI factory");
}

class BusyTimingOwner final : public IDlssFgFrameSource {
public:
    bool AcquireFlatTiming() noexcept override { return false; }
    bool Attach(void*, Emit, uint32_t) noexcept override { return false; }
    void Detach() noexcept override {}
    void Release(bool) noexcept override { timingOwned = false; }
    bool Frame(uint32_t, DlssFgFrame&) noexcept override { return false; }
    bool timingOwned = true;
};

class UnattachedTimingOwner final : public IDlssFgFrameSource {
public:
    bool AcquireFlatTiming() noexcept override { return true; }
    bool Attach(void*, Emit, uint32_t) noexcept override { return false; }
    void Detach() noexcept override { ++detaches; }
    void Release(bool stopped) noexcept override { if (stopped) ++releases; }
    bool Frame(uint32_t, DlssFgFrame&) noexcept override { return false; }
    unsigned detaches = 0, releases = 0;
};

void testDlssFailOpen() {
    const HMODULE before = GetModuleHandleW(L"sl.interposer.dll");
    char why[200] = "";
    auto missing = makeDlssFgBackend(nullptr);
    check(!missing->Prepare(nullptr, 8, 8, DXGI_FORMAT_R8G8B8A8_UNORM, why, sizeof(why)) &&
              missing->MaxGeneratedFrames() == 0 && GetModuleHandleW(L"sl.interposer.dll") == before,
          "missing engine timing fails open before loading the interposer");
    missing->Shutdown();
    BusyTimingOwner owner;
    auto busy = makeDlssFgBackend(&owner);
    const bool prepared = busy->Prepare(nullptr, 8, 8, DXGI_FORMAT_R8G8B8A8_UNORM, why, sizeof(why));
    busy->Shutdown();
#if defined(EDVR_HAVE_STREAMLINE) && EDVR_HAVE_STREAMLINE
    check(std::strcmp(why, "flat timing admission was refused") == 0, "a busy timing owner refuses Streamline admission");
#endif
    check(!prepared && owner.timingOwned && GetModuleHandleW(L"sl.interposer.dll") == before,
          "a refused session preserves the current Reflex/PCL owner and loads no interposer");
#if defined(EDVR_HAVE_STREAMLINE) && EDVR_HAVE_STREAMLINE
    UnattachedTimingOwner unattached;
    auto invalid = makeDlssFgBackend(&unattached);
    check(!invalid->Prepare(nullptr, 8, 8, DXGI_FORMAT_R8G8B8A8_UNORM, why, sizeof(why)),
          "invalid presenter refuses initialization after acquiring timing");
    invalid->Shutdown();
    check(unattached.detaches == 0 && unattached.releases == 1,
          "failed preparation releases its lease without detaching an unattached callback");
#endif
}
#include "fsr_fg_cases.h"

void testHostTag() {
    unsigned shutdowns = 0, presenterAttempts = 0;
    {
        FgHost host(std::make_unique<Backend>(shutdowns, presenterAttempts, false), "custom-fg", "");
        check(std::strcmp(host.Tag(), "custom-fg") == 0, "FgHost exposes the backend log tag");
    }
    {
        FgHost host(std::make_unique<Backend>(shutdowns, presenterAttempts, false), nullptr, "");
        check(std::strcmp(host.Tag(), "fg") == 0, "FgHost falls back to 'fg' when logTag is null");
    }
    {
        FgHost host(std::make_unique<Backend>(shutdowns, presenterAttempts, false), "", "");
        check(std::strcmp(host.Tag(), "fg") == 0, "FgHost falls back to 'fg' when logTag is empty");
    }
}
#endif

}  // namespace

int main(int argc, char** argv) {
    if (argc != 2 || std::strcmp(argv[1], "--self-test") != 0) {
        std::fprintf(stderr, "usage: fg_host_test --self-test\n");
        return 2;
    }
    testSubmittedTags();
    testBackendSelection();
    testVendorAutoPriority();
    testSessionLifecycle();
    testDlssTiming();
    testCurrentFrameSources();
    testCopiedInputHistory();
    testDroppedFrameHistory();
    testFallback();
    testHandoff();
    testFullscreenTransition();
#ifdef _WIN32
    testBackendRollback();
    testIsolatedFactories();
    testHudFollowByBackend();
    testDlssFailOpen();
    testFsrCamera();
    testFsrCameraRefusalNames();
    testRenderInputRefusalNames();
    testRuntimeObjectBehindWrapper();
    testFrameTimeFromCounter();
    testFsrFailOpen();
#if EDVR_HAVE_FSR4
    testFsrRuntimeBoundary();
#endif
#if defined(EDVR_FG_TEST) && EDVR_HAVE_STREAMLINE
    testSleepFault();
    testMissingCorrelation();
#endif
    testHostTag();
#endif
    std::printf("fg_host_test: %u checks, %u failed\n", checks, failures);
    return failures ? 1 : 0;
}
