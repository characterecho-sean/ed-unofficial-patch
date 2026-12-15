#pragma once

#if defined(EDVR_FG_TEST) && EDVR_HAVE_STREAMLINE

class TimingSource final : public IDlssFgFrameSource {
public:
    bool AcquireFlatTiming() noexcept override { return true; }
    bool Attach(void* context, Emit emit, uint32_t) noexcept override {
        context_ = context;
        emit_ = emit;
        return true;
    }
    void Detach() noexcept override { emit_ = nullptr; }
    void Release(bool) noexcept override {}
    bool Frame(uint32_t, DlssFgFrame& frame) noexcept override {
        if (missing) return false;
        frame.engineFrame = engineFrame;
        frame.cameraValid = true;
        return true;
    }
    bool Phase(uint32_t id, DlssFgPhase phase) { return emit_ && emit_(context_, id, phase); }
    uint32_t engineFrame = 11;
    bool missing = false;

private:
    void* context_ = nullptr;
    Emit emit_ = nullptr;
};

// Only the third-party SDK and engine source are replaced. The production
// backend receives its normal public lifecycle, tagging and Present calls.
struct StreamlineBoundary {
    struct Token final : sl::FrameToken {
        uint32_t id = 0;
        operator uint32_t() const override { return id; }
    };
    std::array<Token, 8> tokens;
    TimingSource source;
    std::vector<uint32_t> simulationStarts;
    sl::DLSSGMode mode = sl::DLSSGMode::eOff;
    bool faultDuringSleep = false;
    inline static StreamlineBoundary* active = nullptr;

    StreamlineBoundary() { active = this; }
    ~StreamlineBoundary() { active = nullptr; }
    static sl::Result TokenFor(sl::FrameToken*& token, const uint32_t* id) {
        auto& slot = active->tokens[*id % active->tokens.size()];
        slot.id = *id;
        token = &slot;
        return sl::Result::eOk;
    }
    static sl::Result Sleep(const sl::FrameToken&) {
        if (active->faultDuringSleep) active->source.Phase(11, DlssFgPhase::SimulationEnd);
        return sl::Result::eOk;
    }
    static sl::Result Marker(sl::PCLMarker marker, const sl::FrameToken& frame) {
        if (active->faultDuringSleep && marker == sl::PCLMarker::eSimulationEnd) return sl::Result::eErrorNotInitialized;
        if (marker == sl::PCLMarker::eSimulationStart) active->simulationStarts.push_back(uint32_t(frame));
        return sl::Result::eOk;
    }
    static sl::Result Options(const sl::ViewportHandle&, const sl::DLSSGOptions& options) {
        active->mode = options.mode;
        return sl::Result::eOk;
    }
    static sl::Result State(const sl::ViewportHandle&, sl::DLSSGState& state, const sl::DLSSGOptions*) {
        state.status = sl::DLSSGStatus::eOk;
        state.numFramesActuallyPresented = 1;
        return sl::Result::eOk;
    }
    static sl::Result Reflex(const sl::ReflexOptions&) { return sl::Result::eOk; }
    static sl::Result Pcl(sl::PCLState& state) { state.statsWindowMessage = 1; return sl::Result::eOk; }
    static sl::Result Constants(const sl::Constants&, const sl::FrameToken&, const sl::ViewportHandle&) { return sl::Result::eOk; }
    static sl::Result Tag(const sl::FrameToken&, const sl::ViewportHandle&, const sl::ResourceTag*, uint32_t, sl::CommandBuffer*) {
        return sl::Result::eOk;
    }
    DlssFgTestApi Api() { return {TokenFor, Sleep, Marker, Options, State, Reflex, Pcl, Constants, Tag}; }
};

void testSleepFault() {
    StreamlineBoundary sdk;
    auto backend = makeDlssFgBackendForTest(&sdk.source, sdk.Api());
    char why[200]{};
    check(backend->BeginPresentation(why, sizeof(why)), "timing callbacks attach through the normal lifecycle");
    check(sdk.source.Phase(11, DlssFgPhase::SimulationStart), "a healthy simulation starts before an overlapping frame");
    sdk.faultDuringSleep = true;
    check(!sdk.source.Phase(12, DlssFgPhase::SimulationStart) && dlssFgBackendFailed(*backend) &&
              sdk.simulationStarts == std::vector<uint32_t>{11},
          "an earlier frame's SDK error during Sleep prevents the next simulation marker");
    backend->Shutdown();
}

void testMissingCorrelation() {
    StreamlineBoundary sdk;
    auto backend = makeDlssFgBackendForTest(&sdk.source, sdk.Api());
    char why[200]{};
    check(backend->BeginPresentation(why, sizeof(why)), "the correlation session starts disabled");
    auto render = [&](uint32_t host, uint32_t engine) {
        sdk.source.engineFrame = engine;
        bool ordered = true;
        for (auto phase : {DlssFgPhase::SimulationStart, DlssFgPhase::SimulationEnd,
                           DlssFgPhase::RenderStart, DlssFgPhase::RenderEnd})
            ordered = sdk.source.Phase(engine, phase) && ordered;
        FgRenderInputs inputs;
        // Opaque handles consumed only by the injected SDK boundary.
        inputs.list = reinterpret_cast<ID3D12GraphicsCommandList*>(uintptr_t(1));
        inputs.motion.resource = inputs.depth.resource = reinterpret_cast<ID3D12Resource*>(uintptr_t(2));
        inputs.width = inputs.height = 8;
        inputs.camera.valid = true;
        inputs.frameId = host;
        const bool tagged = backend->TagRenderInputs(inputs);
        FgPresentationInputs presentation;
        presentation.list = inputs.list;
        presentation.frameId = host;
        const auto tags = backend->TagPresentation(presentation);
        return ordered && tagged && tags.hudlessAccepted && tags.uiAccepted;
    };
    check(render(1, 11), "a correlated rendered frame records all inputs");
    backend->SetEnabled(true, 1, "");
    backend->BeginPresent(1, true);
    check(sdk.mode == sl::DLSSGMode::eOn, "a fully correlated Present enables generation");
    backend->EndPresent(1, true);
    check(render(2, 12), "the next render can precede a missing Present correlation");
    sdk.source.missing = true;
    backend->BeginPresent(2, true);
    check(sdk.mode == sl::DLSSGMode::eOff && !dlssFgBackendFailed(*backend),
          "a missing correlation disables just that Present without poisoning the session");
    backend->EndPresent(2, true);
    sdk.source.missing = false;
    check(render(3, 13), "valid input can resume after the missing correlation");
    backend->BeginPresent(3, true);
    check(sdk.mode == sl::DLSSGMode::eOn && !dlssFgBackendFailed(*backend),
          "a later correlated Present restores generation");
    backend->EndPresent(3, true);
    backend->Shutdown();
}

#endif
