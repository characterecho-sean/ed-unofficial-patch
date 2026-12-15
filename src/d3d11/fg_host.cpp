#include "fg_host.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <utility>
#include <wrl/client.h>

#include "../common/log.h"
#include "flat_cpu_trace.h"
#include "fg_frame_sequence.h"
#include "fg_presented.h"
#include "load_proc.h"

using Microsoft::WRL::ComPtr;

namespace edvr {
namespace {

std::atomic<bool> g_bridged{false};
std::atomic<bool> g_exclusiveFullscreen{false};
std::atomic<bool> g_everBridged{false};
std::atomic<uint32_t> g_activeFrames{0};

// An odd sequence is a write in progress. The render thread publishes, and
// the panel and performance monitor can read without retaining a presenter.
std::atomic<uint32_t> g_presentSeq{0};
std::atomic<int> g_presentState{0};   // 0 not sampled yet, 1 counting, 2 unavailable
std::atomic<uint64_t> g_presentTotal{0};
std::atomic<int64_t> g_presentQpc{0};
std::atomic<const char*> g_presentSource{nullptr};
std::atomic<const char*> g_presentWhy{nullptr};

}  // namespace

struct FgHost::State {
    State(std::unique_ptr<IFgBackend> implementation, const char* logTag, const char* missingInputsReason,
          const char* statusName)
        : backend(std::move(implementation)), tag(logTag && logTag[0] ? logTag : "fg"),
          missingInputs(missingInputsReason), statusLabel(statusName), tally(statusName) {}

    std::unique_ptr<IFgBackend> backend;
    const char* tag;
    const char* missingInputs;
    const char* statusLabel;
    ComPtr<ID3D12Device> device;
    ComPtr<ID3D12CommandQueue> queue;
    ComPtr<IDXGIFactory2> factory;
    ComPtr<IDXGISwapChain4> proxy;
    bool backendPrepared = false;
    bool tearing = false;
    bool fullscreen = false;
    bool flagsNoted = false;
    bool deviceNoted = false;

    FgFrameSequence frames;
    uint32_t startedId = 0;
    uint32_t framesState = 0;
    uint64_t presents = 0, skipped = 0;

    FgCamera camera;
    uint32_t rowsFrameId = 0;
    hudmotion::Meter hudMeter;
    hudmotion::Tracker hudTracker;
    uint32_t hudDecidedId = 0;
    FgHudDecision hud;
    const char* lastInputRefusal = "";   // TagRenderInputs: why the last call refused, "" once accepted
    const char* loggedDisabledReason = nullptr;
    unsigned disabledReasonLines = 0;
    fgpresented::PresentedTally tally;
};

FgHost::FgHost(std::unique_ptr<IFgBackend> backend, const char* logTag, const char* missingInputsReason,
               const char* statusName)
    : state_(std::make_unique<State>(std::move(backend), logTag, missingInputsReason, statusName)) {}

FgHost::~FgHost() { StopPresentation(); }

bool FgHost::Prepare(ID3D12Device* device, ID3D12CommandQueue* queue, uint32_t width, uint32_t height,
                     DXGI_FORMAT format, char* why, size_t whySize) {
    State& s = *state_;
    s.device = device;
    s.queue = queue;
    s.backendPrepared = true;
    return s.backend->Prepare(device, width, height, format, why, whySize);
}

bool FgHost::CreatePresenter(HWND window, uint32_t width, uint32_t height, DXGI_FORMAT format,
                             char* why, size_t whySize) {
    State& s = *state_;
    // The host's factory is independent of the game's hooked factory. Keep the
    // module loaded for the process, as its DXGI objects can outlive the host.
    HMODULE dxgi = LoadLibraryExW(L"dxgi.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    using CreateFactory2Fn = HRESULT (WINAPI*)(UINT, REFIID, void**);
    CreateFactory2Fn createFactory = nullptr;
    if (!dxgi || !loadProc(dxgi, "CreateDXGIFactory2", createFactory) ||
        FAILED(createFactory(0, IID_PPV_ARGS(s.factory.GetAddressOf())))) {
        std::snprintf(why, whySize, "a DXGI factory for the proxy could not be made");
        return false;
    }
    ComPtr<IDXGIFactory5> factory5;
    BOOL allow = FALSE;
    if (SUCCEEDED(s.factory.As(&factory5)) &&
        SUCCEEDED(factory5->CheckFeatureSupport(DXGI_FEATURE_PRESENT_ALLOW_TEARING, &allow, sizeof(allow))))
        s.tearing = allow != FALSE;

    DXGI_SWAP_CHAIN_DESC1 desc{};
    desc.Width = width;
    desc.Height = height;
    desc.Format = format;
    desc.SampleDesc.Count = 1;
    desc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    desc.BufferCount = kProxyBuffers;
    desc.Scaling = DXGI_SCALING_STRETCH;
    desc.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
    desc.AlphaMode = DXGI_ALPHA_MODE_UNSPECIFIED;
    desc.Flags = s.tearing ? DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING : 0;
    return s.backend->CreatePresenter(window, desc, s.queue.Get(), s.factory.Get(), s.proxy.GetAddressOf(), why, whySize);
}

bool FgHost::BeginPresentation(char* why, size_t whySize) {
    return state_->backend->BeginPresentation(why, whySize);
}

void FgHost::StopPresentation() {
    State& s = *state_;
    if (!s.backendPrepared) return;
    s.proxy.Reset();
    s.backend->Shutdown();
    s.backendPrepared = false;
}

IDXGISwapChain4* FgHost::Presenter() const { return state_->proxy.Get(); }
IDXGIFactory2* FgHost::Factory() const { return state_->factory.Get(); }
const char* FgHost::Tag() const { return state_->tag; }
bool FgHost::Tearing() const { return state_->tearing; }
uint32_t FgHost::FrameId() const { return state_->frames.Id(); }
bool FgHost::HudlessMode() const { return state_->backend->HudlessMode(); }
bool FgHost::HudCanFollow() const { return state_->backend->HudCanFollow(); }
const char* FgHost::LastInputRefusal() const { return state_->lastInputRefusal; }

HRESULT FgHost::Resize(uint32_t width, uint32_t height, DXGI_FORMAT format) {
    return state_->proxy->ResizeBuffers(0, width, height, format, Tearing() ? DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING : 0);
}

void FgHost::SetExclusiveFullscreen(bool fullscreen) {
    state_->fullscreen = fullscreen;
    g_exclusiveFullscreen.store(fullscreen, std::memory_order_relaxed);
}

void FgHost::InvalidateEnableState() { state_->frames.InvalidateEnable(); }

UINT FgHost::PresentFlags(UINT interval, UINT flags) const {
    State& s = *state_;
    if (flags & DXGI_PRESENT_DO_NOT_SEQUENCE) {
        flags &= ~static_cast<UINT>(DXGI_PRESENT_DO_NOT_SEQUENCE);
        if (!s.flagsNoted) {
            s.flagsNoted = true;
            Log::get().note("%s: Elite's Present asked for DXGI_PRESENT_DO_NOT_SEQUENCE, which a flip-model swap "
                            "chain refuses; dropped", s.tag);
        }
    }
    if (interval == 0 && s.tearing && !s.fullscreen) flags |= DXGI_PRESENT_ALLOW_TEARING;
    return flags;
}

void FgHost::StartFrame() {
    State& s = *state_;
    if (!s.backendPrepared || s.startedId == s.frames.Id()) return;
    s.startedId = s.frames.Id();
    s.backend->StartFrame(s.frames.Id());
}

void FgHost::EndRenderSubmit() { state_->backend->EndRenderSubmit(FrameId()); }

void FgHost::NoteCamera(const FgCamera& camera) {
    State& s = *state_;
    s.camera = camera;
    s.rowsFrameId = camera.valid ? s.frames.Id() : 0;
    if (!(camera.frameMs > 0.f) || !std::isfinite(camera.frameMs)) s.camera.frameMs = 0.f;
}

FgHudDecision FgHost::HudDecision(const FgHudPose& pose, double thresholdDeg) {
    State& s = *state_;
    if (s.hudDecidedId == s.frames.Id()) return s.hud;
    const float (*rows)[4] = s.rowsFrameId == s.frames.Id() ? s.camera.rows : nullptr;
    const hudmotion::Sample sample = s.hudMeter.measure(s.frames.Id(), rows, pose.valid ? pose.quatNow : nullptr,
                                                       pose.valid ? pose.quatPrev : nullptr);
    s.hudDecidedId = s.frames.Id();
    s.hud.onFoot = pose.onFoot;
    const bool forceHold = pose.onFoot || !s.backend->HudCanFollow();
    s.hud.motion = s.hudTracker.step(sample, thresholdDeg, forceHold) ? FgHudMotion::Follow : FgHudMotion::Hold;
    return s.hud;
}

FgHudDecision FgHost::HudDecision() const {
    const State& s = *state_;
    return s.hudDecidedId == s.frames.Id() ? s.hud : FgHudDecision{};
}

bool FgHost::TagRenderInputs(const FgRenderInputs& inputs) {
    State& s = *state_;
    if (!s.proxy) { s.lastInputRefusal = "no-presenter"; return false; }
    if (!inputs.list || !inputs.motion.resource || !inputs.depth.resource) {
        s.lastInputRefusal = "no-shared-motion-or-depth";
        return false;
    }
    ComPtr<ID3D12Device> device;
    if (FAILED(inputs.list->GetDevice(IID_PPV_ARGS(device.GetAddressOf()))) || device.Get() != s.device.Get()) {
        if (!s.deviceNoted) {
            s.deviceNoted = true;
            Log::get().note("%s: the render inputs now come from another D3D12 device; frame generation gets no inputs from it",
                            s.tag);
        }
        s.lastInputRefusal = "other-d3d12-device";
        return false;
    }
    FgRenderInputs frame = inputs;
    frame.frameId = s.frames.Id();
    frame.camera = s.camera;
    frame.camera.valid = frame.camera.valid && s.rowsFrameId == frame.frameId;
    frame.reset.history = frame.reset.history || !frame.camera.valid;
    if (!s.backend->TagRenderInputs(frame)) {
        const char* why = s.backend->LastInputRefusal();
        s.lastInputRefusal = (why && why[0]) ? why : "backend-refused";
        s.frames.TagFailed();
        return false;
    }
    s.lastInputRefusal = "";
    s.frames.TagRecorded();
    s.camera.valid = false;
    return true;
}

void FgHost::CommitRenderInputs(bool submitted) {
    State& s = *state_;
    if (const uint32_t discarded = s.frames.CommitInputs(submitted))
        Log::get().note("%s: frame %u: render input tags discarded before presentation", s.tag, discarded);
}

FgPresentationTags FgHost::TagPresentation(const FgPresentationInputs& inputs) {
    FgPresentationInputs frame = inputs;
    frame.frameId = FrameId();
    frame.hud = HudDecision();
    return state_->backend->TagPresentation(frame);
}

void FgHost::BeforePresent(bool stopped) { state_->backend->BeforePresent(stopped); }

HRESULT FgHost::PresentTest(UINT interval, UINT flags, IDXGISwapChain* shown) const {
    return shown ? shown->Present(interval, PresentFlags(interval, flags)) : S_OK;
}

void FgHost::NotePresentFailure(const char* which, HRESULT hr) const {
    static unsigned lines = 0;
    if (SUCCEEDED(hr) || lines >= 8) return;
    ++lines;
    Log::get().note("%s: %s Present failed 0x%08X (exclusive fullscreen %s)", state_->tag, which, unsigned(hr),
                    state_->fullscreen ? "on" : "off");
}

HRESULT FgHost::Present(UINT interval, UINT flags, const FgEnablePolicy& policy) {
    State& s = *state_;
    if (flags & DXGI_PRESENT_TEST) return PresentTest(interval, flags, s.proxy.Get());
    const uint32_t id = s.frames.Id();
    const FgFrameEnable enable = s.frames.Evaluate(policy.wanted && policy.flatProfile && !s.fullscreen);
    const char* reason = enable.enabled ? "inputs tagged on 2 frames in a row"
                       : !policy.wanted ? policy.disabledReason
                       : !policy.flatProfile ? "not the flat profile"
                       : s.fullscreen ? "exclusive fullscreen"
                       : enable.inputsTagged ? "waiting for a second frame with inputs"
                       : s.frames.InputsFailed() ? "tagging this frame's inputs failed"
                       : s.missingInputs;
    if (enable.changed) s.backend->SetEnabled(enable.enabled, id, reason);
    // A backend logs only its own on/off changes, so a session that never turns on says nothing. Name each new reason it
    // stays off for, with the render-input refusal behind it, a bounded number of times.
    if (enable.enabled) {
        s.loggedDisabledReason = nullptr;
    } else if (reason != s.loggedDisabledReason && s.disabledReasonLines < 32) {
        ++s.disabledReasonLines;
        s.loggedDisabledReason = reason;
        Log::get().note("%s: frame generation off at frame %u: %s%s%s", s.tag, id, reason ? reason : "unspecified",
                        s.lastInputRefusal[0] ? "; last input refusal: " : "", s.lastInputRefusal);
    }
    if (enable.enabled) {
        const uint32_t maximum = s.backend->MaxGeneratedFrames();
        uint32_t frames = std::max(1u, policy.generatedFrames);
        if (maximum) frames = std::min(frames, maximum);
        if (frames != s.framesState && s.backend->SetGeneratedFrames(frames)) s.framesState = frames;
    }

    const UINT presentFlags = PresentFlags(interval, flags);
    s.backend->BeginPresent(id, true);
    HRESULT hr;
    {
        openxr::NativeCpuTraceSpan span(EdvrCpuFgProxyPresent, flatCpuTraceOn());
        hr = span.finish(s.proxy->Present(interval, presentFlags));
    }
    NotePresentFailure("the proxy's", hr);
    const FgPresentStatus status = s.backend->EndPresent(id, true);
    s.tally.onStatus(status.valid, status.framesPresented, status.qpc);
    if (s.tally.wantsStats()) SampleFrameStatistics(s.proxy.Get());
    PublishPresented();
    const bool generating = enable.enabled && !status.generationSuppressed;
    g_activeFrames.store(generating ? (s.framesState ? s.framesState : 1u) : 0u, std::memory_order_relaxed);
    if (++s.presents == 1) Log::get().note("%s: first present hr=0x%08X", s.tag, unsigned(hr));
    s.frames.Advance();
    return hr;
}

void FgHost::DropFrame(const char* why) {
    State& s = *state_;
    if (s.skipped++ < 16) Log::get().note("%s: frame %u not presented: %s", s.tag, s.frames.Id(), why);
    s.backend->BeginPresent(s.frames.Id(), false);
    s.backend->EndPresent(s.frames.Id(), false);
    s.frames.Advance();
}

void FgHost::UseFallback() {
    g_activeFrames.store(0, std::memory_order_relaxed);
    state_->tally.onSwapChainChanged();
}

void FgHost::CountPlainPresent(IDXGISwapChain* shown, HRESULT hr) {
    NotePresentFailure("the plain swap chain's", hr);
    if (SUCCEEDED(hr) && shown) {
        SampleFrameStatistics(shown);
        PublishPresented();
    }
}

void FgHost::SampleFrameStatistics(IDXGISwapChain* shown) {
    LARGE_INTEGER now;
    QueryPerformanceCounter(&now);
    DXGI_FRAME_STATISTICS stats{};
    const HRESULT hr = shown ? shown->GetFrameStatistics(&stats) : DXGI_ERROR_INVALID_CALL;
    state_->tally.onStats(SUCCEEDED(hr), hr == DXGI_ERROR_FRAME_STATISTICS_DISJOINT,
                         stats.PresentCount, stats.SyncQPCTime.QuadPart, now.QuadPart);
}

void FgHost::PublishPresented() {
    fgpresented::PresentedTally& tally = state_->tally;
    uint64_t total = 0;
    int64_t qpc = 0;
    fgpresented::Source source = fgpresented::Source::None;
    const bool have = tally.get(&total, &qpc, &source);
    const uint32_t seq = g_presentSeq.load(std::memory_order_relaxed);
    g_presentSeq.store(seq + 1, std::memory_order_relaxed);
    std::atomic_thread_fence(std::memory_order_release);
    g_presentState.store(have ? 1 : tally.unavailable() ? 2 : 0, std::memory_order_relaxed);
    g_presentTotal.store(have ? total : 0, std::memory_order_relaxed);
    g_presentQpc.store(have ? qpc : 0, std::memory_order_relaxed);
    g_presentSource.store(fgpresented::sourceName(source, state_->statusLabel), std::memory_order_relaxed);
    g_presentWhy.store(tally.unavailable() ? tally.unavailableWhy() : nullptr, std::memory_order_relaxed);
    g_presentSeq.store(seq + 2, std::memory_order_release);
    char note[200];
    if (tally.takeNote(note, static_cast<int>(sizeof(note)))) Log::get().note("%s", note);
    if (tally.takeDropNote(note, static_cast<int>(sizeof(note)))) Log::get().note("%s", note);
}

void fgHostSetBridged(bool bridged) {
    if (!bridged) g_activeFrames.store(0, std::memory_order_relaxed);
    g_bridged.store(bridged, std::memory_order_relaxed);
    if (bridged) g_everBridged.store(true, std::memory_order_relaxed);
}
bool fgHostBridged() { return g_bridged.load(std::memory_order_relaxed); }
bool fgHostExclusiveFullscreen() {
    return fgHostBridged() && g_exclusiveFullscreen.load(std::memory_order_relaxed);
}
bool fgHostBridgedThisSession() { return g_everBridged.load(std::memory_order_relaxed); }
uint32_t fgHostActiveGeneratedFrames() { return g_activeFrames.load(std::memory_order_relaxed); }

bool fgHostPresentStats(uint64_t* presented, uint64_t* qpc, const char** source) {
    for (int attempt = 0; attempt < 4; ++attempt) {
        const uint32_t before = g_presentSeq.load(std::memory_order_acquire);
        if (before & 1u) continue;
        const int state = g_presentState.load(std::memory_order_relaxed);
        const uint64_t total = g_presentTotal.load(std::memory_order_relaxed);
        const int64_t at = g_presentQpc.load(std::memory_order_relaxed);
        const char* src = g_presentSource.load(std::memory_order_relaxed);
        std::atomic_thread_fence(std::memory_order_acquire);
        if (g_presentSeq.load(std::memory_order_relaxed) != before) continue;
        if (state != 1) return false;
        if (presented) *presented = total;
        if (qpc) *qpc = static_cast<uint64_t>(at);
        if (source) *source = src;
        return true;
    }
    return false;
}

const char* fgHostPresentUnavailableWhy() {
    if (g_presentState.load(std::memory_order_relaxed) != 2) return "";
    const char* why = g_presentWhy.load(std::memory_order_relaxed);
    return why ? why : "";
}

}  // namespace edvr
