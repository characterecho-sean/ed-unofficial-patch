#include "fg_d3d11_handoff.h"
#include "fg_frame_sequence.h"

#include <cstdio>
#include <cstring>

#ifdef _WIN32
#include "fg_host.h"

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
#endif

}  // namespace

int main(int argc, char** argv) {
    if (argc != 2 || std::strcmp(argv[1], "--self-test") != 0) {
        std::fprintf(stderr, "usage: fg_host_test --self-test\n");
        return 2;
    }
    testSubmittedTags();
    testCurrentFrameSources();
    testDroppedFrameHistory();
    testFallback();
    testHandoff();
#ifdef _WIN32
    testBackendRollback();
#endif
    std::printf("fg_host_test: %u checks, %u failed\n", checks, failures);
    return failures ? 1 : 0;
}
