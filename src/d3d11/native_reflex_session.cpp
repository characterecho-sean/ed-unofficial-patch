#include "native_reflex_session.h"
#include "native_reflex.h"
#include "native_reflex_command.h"
#include "native_reflex_engine_hook.h"
#include "native_reflex_pcl.h"
#include "input_gate.h"
#include "../common/log.h"
#include "../common/config.h"

#include <windows.h>
#include <d3d11.h>
#include <wrl/client.h>
#include <algorithm>
#include <array>
#include <atomic>
#include <memory>
#include <mutex>
#include <limits>
#include <new>
#include <unordered_map>

namespace edvr::native_reflex {
namespace {
constexpr size_t kFrameHistory = 128;
constexpr unsigned kAllFrameMarkers = 0x3f;
struct FrameRecord {
    uint64_t token = 0, poseSequence = 0;
    uint64_t admissionEpoch = 0;
    pcl::Token pclAdmission = 0;
    uint64_t poseConsumedQpc = 0, firstCommandQpc = 0, lateEndQpc = 0;
    uint64_t mirrorCompleteQpc = 0, presentBeginQpc = 0, presentEndQpc = 0;
    DWORD simulationThread = 0, poseThread = 0, commandThread = 0, presentThread = 0;
    unsigned reservedMarkers = 0, completedMarkers = 0, eyes = 0, acceptedEyes = 0;
    uintptr_t provider = 0;
    uint64_t presentAttempts = 0;
    bool presentPending = false, presentAccepted = false;
    bool invalid = false, driverFailed = false, lateBegun = false;
    bool lateEnded = false, mirrorDrawComplete = false, completed = false;
    bool reportRequested = false, softwareReported = false, driverReported = false;
};
}

struct FrameSession {
    Microsoft::WRL::ComPtr<ID3D11Device> device;
    uint64_t generation = 0;
    DWORD producerThread = 0;
    bool pclReady = false;
    pcl::Token pclOwner = 0;
    std::atomic<pcl::Token> pclAdmission{0};
    std::atomic<uint64_t> admissionEpoch{0};
    std::atomic<DWORD> simulationOwner{0};
    std::shared_ptr<FrameDriver> driver;
    std::atomic<bool> active{true};
    std::atomic<bool> providerAcquired{false};
    std::atomic<bool> leftButtonDown{false}, pendingFlash{false};
    std::mutex recordsMutex;
    std::array<FrameRecord, kFrameHistory> frames{};
    uint64_t newestToken = 0, lastPresentAttemptToken = 0;
    std::atomic<uint64_t> sleepCalls{0}, sleepAccepted{0}, sleepTicks{0};
    std::atomic<uint64_t> inputCalls{0}, completedTicks{0}, completedFrames{0};
    std::atomic<uint64_t> lastCompletedMs{0};
    std::atomic<uint64_t> missingBoundaries{0}, overwrittenFrames{0}, refusedSources{0};
    std::atomic<uint64_t> duplicatePresents{0}, markerFailures{0};
    std::atomic<uint64_t> foreignSimulationTicks{0};
    std::atomic<uint64_t> unconfiguredTicks{0}, softwareDropped{0}, driverFrameGaps{0};
    std::atomic<bool> detailedReports{false};
    uint64_t lastPollMs = 0, lastSummaryMs = 0, lastDriverReported = 0;
};

namespace {
// Normal lifecycle owns this handle. No process-exit destructor releases a
// device or waits for a worker under the loader lock.
std::shared_ptr<FrameSession>& published() {
    static auto* value = new std::shared_ptr<FrameSession>;
    return *value;
}
std::shared_ptr<FrameSession> activeSession() noexcept {
    auto session = std::atomic_load_explicit(&published(), std::memory_order_acquire);
    return session && session->active.load(std::memory_order_acquire) ? session : nullptr;
}
bool admitted(const FrameSession& session, uint64_t epoch) noexcept {
    return epoch && session.active.load(std::memory_order_acquire) &&
        session.admissionEpoch.load(std::memory_order_acquire) == epoch;
}
std::shared_ptr<FrameSession> processingSession() noexcept {
    auto session = activeSession();
    return session && session->admissionEpoch.load(std::memory_order_acquire) ? session : nullptr;
}
std::atomic<uint64_t> nextAdmissionEpoch{0};
uint64_t allocateAdmissionEpoch() noexcept {
    auto previous = nextAdmissionEpoch.load(std::memory_order_relaxed);
    do {
        if (previous == std::numeric_limits<uint64_t>::max()) return 0;
    } while (!nextAdmissionEpoch.compare_exchange_weak(previous, previous + 1, std::memory_order_relaxed));
    return previous + 1;
}
std::mutex capabilityMutex;
void faultSession(const std::shared_ptr<FrameSession>& session, uint64_t epoch) noexcept {
    std::lock_guard<std::mutex> lock(capabilityMutex);
    if (!admitted(*session, epoch) ||
        std::atomic_load_explicit(&published(), std::memory_order_acquire) != session) return;
    fullFrameAvailable.store(false, std::memory_order_release);
    fullFrameFaulted.store(true, std::memory_order_release);
}
struct TickState { uint64_t token = 0, generation = 0, admissionEpoch = 0; };
struct LateState { uint64_t token = 0, generation = 0, admissionEpoch = 0; };
// POD-only thread-local ownership. Strong references live on callback stacks,
// so thread/process teardown never destroys an owning COM handle through TLS.
thread_local TickState tick;
thread_local LateState late;

uint64_t qpc() noexcept {
    LARGE_INTEGER value{};
    return QueryPerformanceCounter(&value) && value.QuadPart > 0 ? uint64_t(value.QuadPart) : 0;
}
FrameRecord* findFrame(FrameSession& session, uint64_t token) noexcept {
    if (!token) return nullptr;
    auto& frame = session.frames[token % session.frames.size()];
    return frame.token == token && admitted(session, frame.admissionEpoch) ? &frame : nullptr;
}
bool reserveMarker(FrameRecord& frame, Marker marker) noexcept {
    const unsigned bit = 1u << unsigned(marker);
    if (frame.invalid || (frame.reservedMarkers & bit)) return false;
    frame.reservedMarkers |= bit;
    return true;
}
void completeRecord(FrameSession& session, FrameRecord& frame) noexcept {
    if (!frame.completed && !frame.invalid && !frame.driverFailed && frame.presentAccepted &&
        (frame.completedMarkers & kAllFrameMarkers) == kAllFrameMarkers &&
        frame.eyes == 3 && frame.acceptedEyes == 3 && frame.poseSequence) {
        frame.completed = true;
        session.completedFrames.fetch_add(1, std::memory_order_relaxed);
        // The SDK markers bracket the first attempt. Only that attempt can
        // prove a complete driver frame; a successful retry is CPU evidence.
        if (frame.presentAttempts == 1)
            session.lastCompletedMs.store(GetTickCount64(), std::memory_order_release);
    }
}
// Marker calls are made after releasing record locks. The adapter runs once
// for an admitted frame and returns driver acceptance; retaining its captured
// epoch/token across that call prevents a delayed result from borrowing a new
// admission. Independent game owners may overlap without serializing a wait.
template<class DriverMarker>
void emitWithDriver(const std::shared_ptr<FrameSession>& session, uint64_t token, Marker marker,
                    DriverMarker driverMarker) noexcept {
    if (!session || !session->active.load(std::memory_order_acquire)) return;
    uint64_t epoch = 0;
    pcl::Token pclAdmission = 0;
    {
        std::lock_guard<std::mutex> lock(session->recordsMutex);
        const auto* frame = findFrame(*session, token);
        if (!frame || frame->invalid) return;
        epoch = frame->admissionEpoch;
        pclAdmission = frame->pclAdmission;
    }
    if (!admitted(*session, epoch)) return;
    const bool accepted = driverMarker();
    // The driver call may block across pause/resume. Never borrow the new
    // session admission when it returns; the PCL owner validates this token.
    if (pclAdmission) pcl::mark(pclAdmission, uint32_t(marker), token);
    std::lock_guard<std::mutex> lock(session->recordsMutex);
    if (auto* frame = findFrame(*session, token); frame && frame->admissionEpoch == epoch) {
        if (!accepted) {
            session->markerFailures.fetch_add(1, std::memory_order_relaxed);
            faultSession(session, epoch);
        }
        frame->completedMarkers |= 1u << unsigned(marker);
        frame->driverFailed = frame->driverFailed || !accepted;
        completeRecord(*session, *frame);
    }
}
void emit(const std::shared_ptr<FrameSession>& session, uint64_t token, Marker marker) noexcept {
    emitWithDriver(session, token, marker, [&] { return !session->driver || session->driver->mark(token, marker); });
}
bool reserveRenderEnd(FrameRecord& frame) noexcept {
    return frame.lateEnded && frame.mirrorDrawComplete &&
        (frame.completedMarkers & (1u << unsigned(Marker::RenderSubmitStart))) &&
        reserveMarker(frame, Marker::RenderSubmitEnd);
}

void beforeTick(void*, uint64_t token) noexcept {
    tick = {};
    auto session = processingSession();
    if (!session || !token) return;
    const uint64_t epoch = session->admissionEpoch.load(std::memory_order_acquire);
    {
        std::lock_guard<std::mutex> lock(session->recordsMutex);
        if (!admitted(*session, epoch)) return;
        DWORD expectedOwner = 0;
        const DWORD caller = GetCurrentThreadId();
        session->simulationOwner.compare_exchange_strong(expectedOwner, caller, std::memory_order_acq_rel);
        if (session->simulationOwner.load(std::memory_order_acquire) != caller) {
            ++session->foreignSimulationTicks;
            faultSession(session, epoch);
            return;
        }
        if (session->driver && !session->driver->ready()) {
            ++session->unconfiguredTicks;
            return;
        }
        if (token <= session->newestToken) { ++session->missingBoundaries; return; }
        auto& frame = session->frames[token % session->frames.size()];
        if (frame.token && !frame.completed) ++session->overwrittenFrames;
        if (frame.reportRequested && frame.completed && !frame.softwareReported) ++session->softwareDropped;
        frame = {};
        frame.token = token;
        frame.admissionEpoch = epoch;
        frame.pclAdmission = session->pclAdmission.load(std::memory_order_acquire);
        frame.reportRequested = session->detailedReports.load(std::memory_order_relaxed);
        frame.simulationThread = GetCurrentThreadId();
        session->newestToken = token;
    }
    tick = {token, session->generation, epoch};
    if (!admitted(*session, epoch)) { tick = {}; return; }
    bool accepted = true;
    if (session->driver) {
        const uint64_t began = qpc();
        const auto result = session->driver->sleepFrame(token);
        const uint64_t ended = qpc();
        std::lock_guard<std::mutex> lock(session->recordsMutex);
        auto* frame = findFrame(*session, token);
        if (!frame || frame->admissionEpoch != epoch) { tick = {}; return; }
        if (result == FrameDriver::SleepResult::Skipped) {
            ++session->unconfiguredTicks;
            frame->invalid = true;
            tick = {};
            return;
        }
        ++session->sleepCalls;
        accepted = result == FrameDriver::SleepResult::Accepted;
        if (accepted) ++session->sleepAccepted;
        else {
            faultSession(session, epoch);
        }
        if (began && ended >= began) session->sleepTicks.fetch_add(ended - began, std::memory_order_relaxed);
    }
    if (!admitted(*session, epoch)) return;
    {
        std::lock_guard<std::mutex> lock(session->recordsMutex);
        auto* frame = findFrame(*session, token);
        if (!frame) return;
        frame->driverFailed = !accepted;
        if (!reserveMarker(*frame, Marker::SimulationStart)) return;
    }
    emit(session, token, Marker::SimulationStart);
}
void inputBegin(void*, uint64_t token) noexcept {
    auto session = processingSession();
    if (!session || tick.token != token || tick.generation != session->generation ||
        !admitted(*session, tick.admissionEpoch)) return;
    pcl::Token pclAdmission = 0;
    {
        std::lock_guard<std::mutex> lock(session->recordsMutex);
        const auto* frame = findFrame(*session, token);
        if (!frame || frame->invalid || frame->admissionEpoch != tick.admissionEpoch) return;
        pclAdmission = frame->pclAdmission;
        ++session->inputCalls;
    }
    if (pclAdmission) pcl::inputFrame(pclAdmission, token);
    if (!session->pendingFlash.load(std::memory_order_acquire)) return;
    {
        std::lock_guard<std::mutex> lock(session->recordsMutex);
        auto* frame = findFrame(*session, token);
        if (!frame || !(frame->completedMarkers & (1u << unsigned(Marker::SimulationStart))) ||
            (frame->reservedMarkers & (1u << unsigned(Marker::SimulationEnd))) ||
            (frame->reservedMarkers & (1u << unsigned(Marker::TriggerFlash))) ||
            !session->pendingFlash.exchange(false, std::memory_order_acq_rel) ||
            !reserveMarker(*frame, Marker::TriggerFlash)) return;
    }
    emit(session, token, Marker::TriggerFlash);
}
void normalReturned(void*, uint64_t token) noexcept {
    auto session = processingSession();
    if (!session || tick.token != token || tick.generation != session->generation ||
        !admitted(*session, tick.admissionEpoch)) return;
    {
        std::lock_guard<std::mutex> lock(session->recordsMutex);
        auto* frame = findFrame(*session, token);
        if (!frame || !reserveMarker(*frame, Marker::SimulationEnd)) { ++session->missingBoundaries; return; }
    }
    emit(session, token, Marker::SimulationEnd);
}
void afterTick(void*, uint64_t token) noexcept {
    auto session = activeSession();
    if (session && tick.token == token && tick.generation == session->generation &&
        admitted(*session, tick.admissionEpoch)) ++session->completedTicks;
    tick = {};
}
void lateBegin(void*, uint64_t token) noexcept {
    auto session = processingSession();
    if (!session || !token || late.token) return;
    uint64_t epoch = 0;
    {
        std::lock_guard<std::mutex> lock(session->recordsMutex);
        auto* frame = findFrame(*session, token);
        if (!frame) return; // A retired admission is no evidence about the resumed owner's health.
        if (frame->invalid || frame->lateBegun) { ++session->missingBoundaries; return; }
        frame->lateBegun = true;
        epoch = frame->admissionEpoch;
    }
    late = {token, session->generation, epoch};
    frameCommandObserver = noteFrameCommand;
}
void lateEnd(void*, uint64_t token) noexcept {
    if (late.token != token) return;
    frameCommandObserver = nullptr;
    auto session = activeSession();
    const uint64_t generation = late.generation;
    const uint64_t epoch = late.admissionEpoch;
    late = {};
    if (!session || generation != session->generation || !admitted(*session, epoch)) return;
    bool endRender = false;
    {
        std::lock_guard<std::mutex> lock(session->recordsMutex);
        auto* frame = findFrame(*session, token);
        if (!frame || frame->invalid || frame->lateEnded) { ++session->missingBoundaries; return; }
        frame->lateEnded = true;
        frame->lateEndQpc = qpc();
        endRender = reserveRenderEnd(*frame);
    }
    if (endRender) emit(session, token, Marker::RenderSubmitEnd);
}
void invalidateAbortedFrame(uint64_t generation, uint64_t token) noexcept {
    auto session = activeSession();
    if (!session || session->generation != generation) return;
    std::lock_guard<std::mutex> lock(session->recordsMutex);
    if (auto* frame = findFrame(*session, token); frame && !frame->completed) frame->invalid = true;
}
void tickAborted(void*, uint64_t token) noexcept {
    if (tick.token != token) return;
    invalidateAbortedFrame(tick.generation, token);
    tick = {};
}
void lateWorkerAborted(void*, uint64_t token) noexcept {
    if (late.token != token) return;
    frameCommandObserver = nullptr;
    invalidateAbortedFrame(late.generation, token);
    late = {};
}

const FrameBoundaryCallbacks callbacks = [] {
    FrameBoundaryCallbacks result{};
    result.beforeTick = beforeTick;
    result.afterTick = afterTick;
    result.inputBegin = inputBegin;
    result.normalPhaseReturned = normalReturned;
    result.lateWorkerBegin = lateBegin;
    result.lateWorkerEnd = lateEnd;
    result.tickAborted = tickAborted;
    result.lateWorkerAborted = lateWorkerAborted;
    return result;
}();

struct ProviderContext {
    std::weak_ptr<FrameSession> owner;
    std::atomic<bool> active{false};
    uintptr_t ordinal = 0;
};
// The opaque ABI handle is a never-reissued integer, not an allocation's
// address. Closing erases the entry without allowing stale callbacks to target
// a replacement allocation at the same address. Strong callback snapshots keep
// a retired entry alive only until those callbacks return.
std::unordered_map<uintptr_t, std::shared_ptr<ProviderContext>> providerContexts;
std::mutex providerMutex;
uintptr_t lastProviderContext = 1;
// Caller holds providerMutex. Keeping validation and metadata mutation under
// that owner prevents a retired handle from erasing a replacement's stamp.
std::shared_ptr<FrameSession> providerSessionLocked(void* context, std::shared_ptr<ProviderContext>& entry) noexcept {
    const auto found = providerContexts.find(reinterpret_cast<uintptr_t>(context));
    if (found == providerContexts.end()) return {};
    entry = found->second;
    if (!entry || !entry->active.load(std::memory_order_acquire)) return {};
    auto session = entry->owner.lock();
    return session && session->active.load(std::memory_order_acquire) &&
        session->admissionEpoch.load(std::memory_order_acquire) ? session : nullptr;
}
std::shared_ptr<FrameSession> providerSession(void* context, std::shared_ptr<ProviderContext>& entry) noexcept {
    std::lock_guard<std::mutex> lock(providerMutex);
    return providerSessionLocked(context, entry);
}
uint32_t WINAPI providerActive(void* context) {
    std::shared_ptr<ProviderContext> entry;
    return providerSession(context, entry) ? 1u : 0u;
}
uint64_t WINAPI poseConsumed(void* context, uint64_t sequence) {
    std::shared_ptr<ProviderContext> entry;
    auto session = providerSession(context, entry);
    if (!session || !admitted(*session, late.admissionEpoch)) return 0;
    const uint64_t observed = qpc(), token = currentLateRenderFrameToken();
    if (!sequence || !observed || token != late.token || late.generation != session->generation ||
        !admitted(*session, late.admissionEpoch)) return 0;
    std::lock_guard<std::mutex> lock(session->recordsMutex);
    if (!admitted(*session, late.admissionEpoch)) return 0;
    auto* frame = findFrame(*session, token);
    if (!entry->active.load(std::memory_order_acquire) || !frame || frame->invalid || !frame->lateBegun ||
        frame->poseSequence) { ++session->refusedSources; return 0; }
    frame->poseSequence = sequence;
    frame->poseConsumedQpc = observed;
    frame->poseThread = GetCurrentThreadId();
    frame->provider = entry->ordinal;
    return token;
}
HRESULT WINAPI eyeSource(void* context, ID3D11Texture2D* texture, uint32_t eye,
                         uint64_t sequence, EdupNativeReflexSource* output) {
    if (output) *output = {};
    if (!texture || !output) return E_INVALIDARG;
    std::lock_guard<std::mutex> providerLock(providerMutex);
    std::shared_ptr<ProviderContext> entry;
    auto session = providerSessionLocked(context, entry);
    if (!session || (late.admissionEpoch && !admitted(*session, late.admissionEpoch))) return E_PENDING;
    Microsoft::WRL::ComPtr<ID3D11Device> device;
    texture->GetDevice(&device);
    if (device.Get() != session->device.Get()) return E_INVALIDARG;
    clearSource(texture);
    if (eye > 1 || !sequence) return E_INVALIDARG;
    const uint64_t token = currentLateRenderFrameToken();
    if (token != late.token || late.generation != session->generation ||
        !admitted(*session, late.admissionEpoch)) return E_PENDING;
    {
        std::lock_guard<std::mutex> lock(session->recordsMutex);
        auto* frame = findFrame(*session, token);
        const unsigned bit = 1u << eye;
        if (!entry->active.load(std::memory_order_acquire) || !frame || frame->invalid ||
            frame->provider != entry->ordinal || frame->poseSequence != sequence ||
            !(frame->completedMarkers & (1u << unsigned(Marker::RenderSubmitStart))) || (frame->eyes & bit)) {
            ++session->refusedSources; return E_PENDING;
        }
        frame->eyes |= bit;
    }
    const EdupNativeReflexSource source{sizeof(source), EDUP_NATIVE_REFLEX_FRAME_VERSION_1,
                                      session->generation, token, sequence};
    if (!writeSource(texture, source) || !session->active.load(std::memory_order_acquire) ||
        !entry->active.load(std::memory_order_acquire)) {
        clearSource(texture);
        std::lock_guard<std::mutex> lock(session->recordsMutex);
        if (auto* frame = findFrame(*session, token)) frame->invalid = true;
        ++session->refusedSources;
        return E_FAIL;
    }
    *output = source;
    return S_OK;
}
void WINAPI eyeSubmitted(void* context, uint32_t eye, uint64_t sequence, uint32_t accepted) {
    std::shared_ptr<ProviderContext> entry;
    auto session = providerSession(context, entry);
    if (!session || !admitted(*session, late.admissionEpoch)) return;
    const uint64_t token = currentLateRenderFrameToken();
    if (eye > 1 || accepted > 1 || token != late.token || late.generation != session->generation ||
        !admitted(*session, late.admissionEpoch)) return;
    std::lock_guard<std::mutex> lock(session->recordsMutex);
    if (!admitted(*session, late.admissionEpoch)) return;
    auto* frame = findFrame(*session, token);
    const unsigned bit = 1u << eye;
    if (!entry->active.load(std::memory_order_acquire) || !frame || frame->invalid ||
        frame->provider != entry->ordinal || frame->poseSequence != sequence ||
        !(frame->eyes & bit) || (frame->acceptedEyes & bit) || !accepted) {
        if (frame) frame->invalid = true;
        ++session->refusedSources;
        return;
    }
    frame->acceptedEyes |= bit;
}
HRESULT WINAPI closeProvider(void* context) {
    std::lock_guard<std::mutex> providerLock(providerMutex);
    const auto ordinal = reinterpret_cast<uintptr_t>(context);
    const auto found = providerContexts.find(ordinal);
    if (found == providerContexts.end())
        return ordinal > 1 && ordinal <= lastProviderContext ? S_FALSE : E_INVALIDARG;
    auto entry = found->second;
    providerContexts.erase(found);
    entry->active.store(false, std::memory_order_release);
    auto session = entry->owner.lock();
    if (session) {
        session->providerAcquired.store(false, std::memory_order_release);
        {
            std::lock_guard<std::mutex> capabilityLock(capabilityMutex);
            if (std::atomic_load_explicit(&published(), std::memory_order_acquire) == session)
                fullFrameAvailable.store(false, std::memory_order_release);
        }
        std::lock_guard<std::mutex> lock(session->recordsMutex);
        for (auto& frame : session->frames)
            if (frame.provider == entry->ordinal && !frame.completed) frame.invalid = true;
    }
    return S_OK;
}

// Carry the message's captured admission through the state mutation; profile
// transitions must be able to revoke an edge delayed after message removal.
void applyMouseMessage(FrameSession& session, uint64_t epoch, bool down) noexcept {
    std::lock_guard<std::mutex> lock(session.recordsMutex);
    if (!admitted(session, epoch)) return;
    const bool previous = session.leftButtonDown.exchange(down, std::memory_order_acq_rel);
    if (down && !previous) session.pendingFlash.store(true, std::memory_order_release);
}
} // namespace

void mouseMessageRemoved(bool down) noexcept {
    auto session = activeSession();
    if (!session) return;
    const auto epoch = session->admissionEpoch.load(std::memory_order_acquire);
    if (!epoch) return;
    applyMouseMessage(*session, epoch, down);
}

void noteFrameCommand(ID3D11DeviceContext* context) noexcept {
    auto session = processingSession();
    if (!session || !admitted(*session, late.admissionEpoch)) return;
    const uint64_t token = currentLateRenderFrameToken();
    if (!context || !token || token != late.token || context->GetType() != D3D11_DEVICE_CONTEXT_IMMEDIATE) return;
    if (late.generation != session->generation) return;
    {
        std::lock_guard<std::mutex> lock(session->recordsMutex);
        auto* frame = findFrame(*session, token);
        if (!frame || frame->invalid || !frame->lateBegun || !frame->poseSequence) return;
    }
    Microsoft::WRL::ComPtr<ID3D11Device> device;
    context->GetDevice(&device);
    if (device.Get() != session->device.Get()) return;
    {
        std::lock_guard<std::mutex> lock(session->recordsMutex);
        auto* frame = findFrame(*session, token);
        if (!frame || !reserveMarker(*frame, Marker::RenderSubmitStart)) return;
        frame->firstCommandQpc = qpc();
        frame->commandThread = GetCurrentThreadId();
    }
    frameCommandObserver = nullptr;
    emit(session, token, Marker::RenderSubmitStart);
}

PresentFrameReceipt beginFramePresent(ID3D11Device* device, const EdupNativeReflexSource& source) noexcept {
    const uint64_t observed = qpc();
    auto session = processingSession();
    if (!session || !observed || device != session->device.Get() || !validSource(source) || source.generation != session->generation)
        return {};
    bool endRender = false;
    uint64_t attempt = 0;
    {
        std::lock_guard<std::mutex> lock(session->recordsMutex);
        auto* frame = findFrame(*session, source.frameToken);
        if (!frame || frame->invalid || frame->poseSequence != source.poseSequence || frame->eyes != 3 || frame->acceptedEyes != 3 ||
            !(frame->completedMarkers & (1u << unsigned(Marker::RenderSubmitStart)))) {
            ++session->refusedSources; return {};
        }
        if (source.frameToken < session->lastPresentAttemptToken || frame->presentPending ||
            frame->presentAccepted || frame->presentAttempts == UINT64_MAX) {
            ++session->duplicatePresents; return {};
        }
        attempt = ++frame->presentAttempts;
        frame->presentPending = true;
        if (attempt == 1) reserveMarker(*frame, Marker::PresentStart);
        session->lastPresentAttemptToken = source.frameToken;
        frame->mirrorDrawComplete = true;
        frame->mirrorCompleteQpc = observed;
        frame->presentBeginQpc = observed;
        frame->presentThread = GetCurrentThreadId();
        endRender = reserveRenderEnd(*frame);
    }
    if (endRender) emit(session, source.frameToken, Marker::RenderSubmitEnd);
    if (attempt == 1) emit(session, source.frameToken, Marker::PresentStart);
    return {session, source.frameToken, attempt};
}
bool endFramePresent(const PresentFrameReceipt& receipt, HRESULT result) noexcept {
    const uint64_t observed = qpc();
    const auto& session = receipt.owner;
    if (!session || !receipt.frameId || !session->active.load(std::memory_order_acquire)) return false;
    {
        std::lock_guard<std::mutex> lock(session->recordsMutex);
        auto* frame = findFrame(*session, receipt.frameId);
        if (!frame || !frame->presentPending || frame->presentAttempts != receipt.attempt ||
            frame->presentThread != GetCurrentThreadId() ||
            !(frame->completedMarkers & (1u << unsigned(Marker::PresentStart)))) return false;
        // Even if the source was invalidated during Present, close the SDK
        // bracket for the admitted call while the same session is still live.
        if (receipt.attempt == 1) {
            const unsigned end = 1u << unsigned(Marker::PresentEnd);
            if (frame->reservedMarkers & end) return false;
            frame->reservedMarkers |= end;
        }
    }
    // Keep the SDK start/end bracket on the first real call, even on failure.
    // The same source ID must not acquire a second pair of driver timestamps.
    if (receipt.attempt == 1) emit(session, receipt.frameId, Marker::PresentEnd);
    std::lock_guard<std::mutex> lock(session->recordsMutex);
    auto* frame = findFrame(*session, receipt.frameId);
    if (!frame || !session->active.load(std::memory_order_acquire)) return false;
    frame->presentPending = false;
    if (frame->invalid || result != S_OK) return false;
    if (!observed) { frame->invalid = true; return false; }
    frame->presentAccepted = true;
    frame->presentEndQpc = observed;
    completeRecord(*session, *frame);
    return true;
}

FrameDriver* startFrameSession(ID3D11Device* device, uint64_t generation, Mode requested) {
    if (requested == Mode::Off || !device || !generation ||
        std::atomic_load_explicit(&published(), std::memory_order_acquire)) return nullptr;
    if (!installFrameBoundaryHooks()) {
        Log::get().note("native_reflex_frames,state=unavailable,reason=%s,full_boundary=0", frameBoundaryHookStatus());
        return nullptr;
    }
    auto session = std::make_shared<FrameSession>();
    if (inputGateInstallMessageObserver()) session->pclOwner = pcl::initialize();
    session->pclReady = pcl::available(session->pclOwner);
    session->pclAdmission.store(session->pclReady ? session->pclOwner : 0, std::memory_order_relaxed);
    session->admissionEpoch.store(allocateAdmissionEpoch(), std::memory_order_release);
    session->detailedReports.store(Config::get().getBool("advanced.app_gpu_timing", false), std::memory_order_relaxed);
    session->device = device;
    session->generation = generation;
    session->producerThread = GetCurrentThreadId();
    session->driver = openFrameDriver(device);
    auto* borrowed = session->driver.get();
    {
        std::lock_guard<std::mutex> lock(capabilityMutex);
        fullFrameAvailable.store(false, std::memory_order_release);
        fullFrameFaulted.store(false, std::memory_order_release);
        std::atomic_store_explicit(&published(), std::move(session), std::memory_order_release);
    }
    setFrameBoundaryCallbacks(&callbacks);
    Log::get().note("native_reflex_frames,state=enrolled,session=%llu,sleep_boundary=app_tick_before_input,"
                   "full_boundary=0,reason=awaiting_complete_engine_source", generation);
    return borrowed;
}
void stopFrameSession(uint64_t generation) noexcept {
    auto session = std::atomic_load_explicit(&published(), std::memory_order_acquire);
    if (!session || session->generation != generation) return;
    {
        std::lock_guard<std::mutex> lock(capabilityMutex);
        fullFrameAvailable.store(false, std::memory_order_release);
        fullFrameFaulted.store(false, std::memory_order_release);
        session->admissionEpoch.store(0, std::memory_order_release);
        session->active.store(false, std::memory_order_release);
        std::atomic_store_explicit(&published(), std::shared_ptr<FrameSession>{}, std::memory_order_release);
    }
    if (session->driver) session->driver->retire();
    setFrameBoundaryCallbacks(nullptr);
    {
        std::lock_guard<std::mutex> lock(providerMutex);
        for (auto entry = providerContexts.begin(); entry != providerContexts.end();) {
            if (entry->second->owner.lock() == session) {
                entry->second->active.store(false, std::memory_order_release);
                entry = providerContexts.erase(entry);
            } else ++entry;
        }
    }
    // Session teardown does not depend on the game removing a WM_QUIT. The
    // PCL owner bounds its worker wait and retains handles on timeout.
    pcl::shutdown(session->pclOwner);
}

bool frameSourceTrackingActive() noexcept { return bool(processingSession()); }

void setFrameSessionProcessing(uint64_t generation, bool enabled) noexcept {
    auto session = activeSession();
    if (!session || session->generation != generation ||
        bool(session->admissionEpoch.load(std::memory_order_acquire)) == enabled) return;
    // Metadata stamping uses this same owner. A pause/resume cannot pass an
    // already-validated eyeSource and let its old epoch erase a newer stamp.
    std::lock_guard<std::mutex> providerLock(providerMutex);
    // The mode owner serializes this lifecycle. In-flight callbacks retain
    // their own frame epoch and PCL admission; no driver wait holds our locks.
    if (!enabled) {
        setFrameBoundaryCallbacks(nullptr);
    }
    const auto pclAdmission = enabled ? pcl::resume(session->pclOwner) : pcl::Token{0};
    const auto epoch = enabled ? allocateAdmissionEpoch() : 0;
    {
        std::lock_guard<std::mutex> lock(session->recordsMutex);
        if (!enabled) session->admissionEpoch.store(0, std::memory_order_release);
        for (auto& frame : session->frames) {
            frame.invalid = true;
            frame.reportRequested = false;
        }
        session->lastCompletedMs.store(0, std::memory_order_release);
        session->pendingFlash.store(false, std::memory_order_release);
        session->leftButtonDown.store(false, std::memory_order_release);
        if (enabled) {
            session->pclAdmission.store(pclAdmission, std::memory_order_release);
            session->admissionEpoch.store(epoch, std::memory_order_release);
        }
    }
    if (!enabled) pcl::pause(session->pclOwner);
    {
        std::lock_guard<std::mutex> lock(capabilityMutex);
        if (std::atomic_load_explicit(&published(), std::memory_order_acquire) == session)
            fullFrameAvailable.store(false, std::memory_order_release);
    }
    if (enabled && session->admissionEpoch.load(std::memory_order_acquire)) setFrameBoundaryCallbacks(&callbacks);
}

void reportFrameSession(uint64_t generation) noexcept {
    auto session = processingSession();
    if (!session || session->producerThread != GetCurrentThreadId() || (generation && session->generation != generation)) return;
    const uint64_t epoch = session->admissionEpoch.load(std::memory_order_acquire);
    const uint64_t now = GetTickCount64();
    if (session->lastPollMs && now - session->lastPollMs < 500) return;
    session->lastPollMs = now;
    const bool summaryDue = !session->lastSummaryMs || now - session->lastSummaryMs >= 5000;
    if (summaryDue) session->lastSummaryMs = now;
    const auto boundary = frameBoundaryStats();
    const uint64_t lastComplete = session->lastCompletedMs.load(std::memory_order_acquire);
    const uint64_t capabilityNow = GetTickCount64();
    const bool capable = session->providerAcquired.load(std::memory_order_acquire) &&
        session->driver && session->driver->ready() && boundary.installed &&
        lastComplete && capabilityNow >= lastComplete && capabilityNow - lastComplete <= 2000 &&
        !session->foreignSimulationTicks.load(std::memory_order_relaxed) && !session->markerFailures.load(std::memory_order_relaxed);
    {
        std::lock_guard<std::mutex> lock(capabilityMutex);
        if (admitted(*session, epoch) &&
            std::atomic_load_explicit(&published(), std::memory_order_acquire) == session)
            fullFrameAvailable.store(!frameSessionFaulted() && capable &&
                session->providerAcquired.load(std::memory_order_acquire), std::memory_order_release);
    }
    // Mode availability and SDK markers stay live independently of detailed
    // collection. Copy the ring only for an enabled capture or a health summary.
    const bool detail = Config::get().getBool("advanced.app_gpu_timing", false);
    session->detailedReports.store(detail, std::memory_order_relaxed);
    if (!detail && !summaryDue) return;
    std::array<FrameRecord, kFrameHistory> frames;
    {
        std::lock_guard<std::mutex> lock(session->recordsMutex);
        frames = session->frames;
    }
    if (detail) std::sort(frames.begin(), frames.end(), [](const FrameRecord& a, const FrameRecord& b) { return a.token < b.token; });
    // Drain at most 64 complete records in source order. A later completion
    // cannot consume an earlier source's reporting ticket.
    unsigned softwareRecords = 0;
    if (detail) for (const auto& frame : frames) {
        if (!frame.reportRequested || !frame.completed || frame.invalid || frame.softwareReported) continue;
        if (softwareRecords == 64) break;
        const bool clock = boundary.qpcFrequency && frame.poseConsumedQpc && frame.presentEndQpc >= frame.poseConsumedQpc;
        if (!clock) continue;
        // Claim a still-resident row before logging. Rotation either counts
        // it as missed or sees this claim, even if it races the log write.
        {
            std::lock_guard<std::mutex> lock(session->recordsMutex);
            auto* current = findFrame(*session, frame.token);
            if (!current || current->softwareReported || current->invalid) continue;
            current->softwareReported = true;
        }
        ++softwareRecords;
        const double milliseconds = double(frame.presentEndQpc - frame.poseConsumedQpc) * 1000.0 / double(boundary.qpcFrequency);
        Log::get().note("native_reflex_frame,session=%llu,frame=%llu,pose=%llu,pose_qpc=%llu,command_qpc=%llu,"
            "late_end_qpc=%llu,mirror_qpc=%llu,present_begin_qpc=%llu,present_end_qpc=%llu,qpc_frequency=%llu,"
            "simulation_thread=%lu,pose_thread=%lu,command_thread=%lu,present_thread=%lu,"
            "pose_to_present_cpu_ms=%.4f,driver_markers=%u,photons=unmeasured",
            session->generation, frame.token, frame.poseSequence, frame.poseConsumedQpc, frame.firstCommandQpc,
            frame.lateEndQpc, frame.mirrorCompleteQpc, frame.presentBeginQpc, frame.presentEndQpc, boundary.qpcFrequency,
            frame.simulationThread, frame.poseThread, frame.commandThread, frame.presentThread,
            milliseconds, unsigned(session->driver && !frame.driverFailed && frame.presentAttempts == 1));
    }
    unsigned driverRecords = 0;
    if (detail && session->driver) {
        LatencyBatch batch;
        // Driver completion can precede the final CPU callback. Revisit its
        // finite history and deduplicate per source, so an overlapping frame
        // is not permanently discarded by a newer frame's watermark.
        const bool haveLatency = session->driver->getLatency(batch);
        if (!admitted(*session, epoch)) return;
        if (haveLatency) {
            for (size_t i = 0; i < batch.count; ++i) {
                const auto& value = batch.frames[i];
                const auto found = std::find_if(frames.begin(), frames.end(), [&](const FrameRecord& frame) {
                    return frame.reportRequested && frame.token == value.frameId && frame.completed &&
                        !frame.invalid && !frame.driverFailed && frame.presentAttempts == 1;
                });
                if (found == frames.end() || found->driverReported) continue;
                if (session->lastDriverReported && value.frameId > session->lastDriverReported + 1)
                    session->driverFrameGaps.fetch_add(value.frameId - session->lastDriverReported - 1, std::memory_order_relaxed);
                session->lastDriverReported = (std::max)(session->lastDriverReported, value.frameId);
                ++driverRecords;
                Log::get().note("native_reflex_latency,session=%llu,frame=%llu,clock=nvapi_us,sim_start_us=%llu,"
                    "sim_end_us=%llu,render_start_us=%llu,render_end_us=%llu,present_start_us=%llu,present_end_us=%llu,"
                    "gpu_start_us=%llu,gpu_end_us=%llu,sim_to_gpu_us=%llu,photons=unmeasured",
                    session->generation, value.frameId, value.simStartUs, value.simEndUs,
                    value.renderSubmitStartUs, value.renderSubmitEndUs, value.presentStartUs, value.presentEndUs,
                    value.gpuRenderStartUs, value.gpuRenderEndUs, value.gpuRenderEndUs - value.simStartUs);
                {
                    std::lock_guard<std::mutex> lock(session->recordsMutex);
                    if (auto* current = findFrame(*session, value.frameId)) current->driverReported = true;
                }
            }
        }
    }
    unsigned recentPoses = 0, recentRenders = 0, recentStereo = 0;
    if (summaryDue) for (const auto& frame : frames) {
        recentPoses += frame.poseSequence != 0;
        recentRenders += (frame.completedMarkers & (1u << unsigned(Marker::RenderSubmitStart))) != 0;
        recentStereo += frame.acceptedEyes == 3;
    }
    if (summaryDue) Log::get().note("native_reflex_frames,state=observed,session=%llu,sleep_calls=%llu,sleep_accepted=%llu,"
        "sleep_qpc_ticks=%llu,qpc_frequency=%llu,input_calls=%llu,completed_ticks=%llu,complete_sources=%llu,"
        "overwritten_sources=%llu,missing_boundaries=%llu,refused_sources=%llu,duplicate_presents=%llu,"
        "marker_failures=%llu,foreign_simulation_ticks=%llu,unconfigured_ticks=%llu,software_records_dropped=%llu,"
        "driver_frame_id_gaps=%llu,driver_records=%u,normal_phases=%llu,late_tickets=%llu,late_workers=%llu,"
        "late_unqualified=%llu,late_refused=%llu,recent_pose_sources=%u,recent_render_sources=%u,"
        "recent_stereo_sources=%u,pcl=%u,full_boundary=%u",
        session->generation, session->sleepCalls.load(), session->sleepAccepted.load(), session->sleepTicks.load(),
        boundary.qpcFrequency, session->inputCalls.load(), session->completedTicks.load(), session->completedFrames.load(),
        session->overwrittenFrames.load(), session->missingBoundaries.load(), session->refusedSources.load(),
        session->duplicatePresents.load(), session->markerFailures.load(), session->foreignSimulationTicks.load(),
        session->unconfiguredTicks.load(), session->softwareDropped.load(), session->driverFrameGaps.load(),
        driverRecords, boundary.normalPhases, boundary.lateTickets, boundary.qualifiedLateWorkers,
        boundary.unqualifiedLateWorkers, boundary.refusedLateTickets, recentPoses, recentRenders, recentStereo,
        unsigned(pcl::available(session->pclAdmission.load(std::memory_order_acquire))),
        unsigned(availableForUser() && session->completedFrames.load() != 0));
}
void shutdownFrameTelemetry() noexcept { pcl::shutdown(); }

HRESULT acquireFrameProvider(const EdupNativeReflexFrameRequest* request, EdupNativeReflexFrameTable* table) {
    if (!request || !table || request->size < sizeof(*request) || request->version != EDUP_NATIVE_REFLEX_FRAME_VERSION_1 ||
        table->size < sizeof(*table) || table->version != EDUP_NATIVE_REFLEX_FRAME_VERSION_1 || !request->device || !request->generation)
        return E_INVALIDARG;
    auto session = processingSession();
    if (!session || session->generation != request->generation || session->device.Get() != request->device) return E_PENDING;
    std::lock_guard<std::mutex> lock(providerMutex);
    if (!session->active.load(std::memory_order_acquire)) return E_PENDING;
    for (const auto& pair : providerContexts)
        if (pair.second->owner.lock() == session) return E_PENDING;
    if (lastProviderContext == std::numeric_limits<uintptr_t>::max()) return E_OUTOFMEMORY;
    std::shared_ptr<ProviderContext> entry;
    try {
        entry = std::make_shared<ProviderContext>();
        entry->owner = session;
        entry->ordinal = lastProviderContext + 1;
        providerContexts.emplace(entry->ordinal, entry);
    } catch (const std::bad_alloc&) { return E_OUTOFMEMORY; }
    lastProviderContext = entry->ordinal;
    entry->active.store(true, std::memory_order_release);
    session->providerAcquired.store(true, std::memory_order_release);
    *table = {sizeof(*table), EDUP_NATIVE_REFLEX_FRAME_VERSION_1, reinterpret_cast<void*>(entry->ordinal),
              poseConsumed, eyeSource, eyeSubmitted, closeProvider, providerActive};
    return S_OK;
}
} // namespace edvr::native_reflex

extern "C" HRESULT WINAPI edupAcquireNativeReflexFrame(const EdupNativeReflexFrameRequest* request,
                                                        EdupNativeReflexFrameTable* table) {
    return edvr::native_reflex::acquireFrameProvider(request, table);
}
