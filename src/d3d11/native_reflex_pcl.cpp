#include "native_reflex_pcl.h"

#include <atomic>
#include <limits>
#include <mutex>

#if defined(EDUP_HAVE_REFLEX_PCL) && EDUP_HAVE_REFLEX_PCL && !defined(EDUP_REFLEX_PCL_TEST)
#include "../common/log.h"
#include <pclstats.h> // Externally fetched NVIDIA Reflex SDK, with its license.
PCLSTATS_DEFINE();
#endif

namespace edvr::native_reflex::pcl {
namespace detail {

// Like the SDK guide's deferred flag, several queued pings may be consumed by
// one simulation. Advancing the frame boundary without a ping is significant:
// a ping arriving later must wait for the next input frame.
class PendingPing final {
public:
    void received() noexcept { pending_.store(true, std::memory_order_release); }
    bool claim(uint64_t frame) noexcept {
        if (!frame || frame <= lastFrame_) return false;
        lastFrame_ = frame;
        return pending_.exchange(false, std::memory_order_acq_rel);
    }
    void reset() noexcept {
        pending_.store(false, std::memory_order_release);
        lastFrame_ = 0;
    }
private:
    std::atomic<bool> pending_{false};
    uint64_t lastFrame_ = 0; // Only read or written under the emission lock.
};

#if defined(EDUP_REFLEX_PCL_TEST)
// The policy rig substitutes only the vendor transport, retaining the actual
// public initialization, deferred-message, emission and shutdown paths.
bool beginVendor(uint32_t& messageId) noexcept;
void beforeMessagePublication() noexcept;
bool waitVendor(uint32_t timeoutMs) noexcept;
void closeVendor() noexcept;
void vendorMarker(uint32_t marker, uint64_t frame) noexcept;
#elif defined(EDUP_HAVE_REFLEX_PCL) && EDUP_HAVE_REFLEX_PCL
bool beginVendor(uint32_t& messageId) noexcept {
    // Zero selects the SDK's registered custom message. Never request its
    // optional F13/F14/F15 keyboard-input route.
    PCLSTATS_INIT(0);
    messageId = g_PCLStatsWindowMessage;
    const bool ready = messageId && g_PCLStatsQuitEvent && g_PCLStatsPingThread;
    if (ready)
        Log::get().note("native_reflex_pcl,sdk=EDUP_REFLEX_PCL_SDK_v1,state=ready,ping=custom_window_message");
    return ready;
}

bool waitVendor(uint32_t timeoutMs) noexcept {
    if (!g_PCLStatsPingThread) return true;
    if (!g_PCLStatsQuitEvent || !SetEvent(g_PCLStatsQuitEvent)) {
        Log::get().note("native_reflex_pcl,state=shutdown_pending,reason=quit_signal_failed,provider=retained");
        return false;
    }
    if (WaitForSingleObject(g_PCLStatsPingThread, timeoutMs) == WAIT_OBJECT_0) return true;
    // The engine hook pins this module. Keep the SDK's globals and handles
    // valid until a later lifecycle call confirms that its worker has exited.
    Log::get().note("native_reflex_pcl,state=shutdown_pending,reason=worker_not_joined,wait_ms=%u,provider=retained",
                   timeoutMs);
    return false;
}

void closeVendor() noexcept {
    // The SDK macro closes handles even after a timeout. Invoke it only after
    // the thread is signaled, so its additional wait returns immediately.
    PCLSTATS_SHUTDOWN();
    Log::get().note("native_reflex_pcl,state=stopped,provider=unregistered");
}

void vendorMarker(uint32_t marker, uint64_t frame) noexcept {
    PCLSTATS_MARKER(marker, frame);
}
#else
bool beginVendor(uint32_t&) noexcept { return false; }
bool waitVendor(uint32_t) noexcept { return true; }
void closeVendor() noexcept {}
void vendorMarker(uint32_t, uint64_t) noexcept {}
#endif

constexpr uint32_t kShutdownWaitMs = 1000;

// Completion is the sole permission to close the SDK's worker-owned event and
// unregister its provider. A timed-out worker retains both until a later retry.
bool endVendor(uint32_t timeoutMs) noexcept {
    if (!waitVendor(timeoutMs)) return false;
    closeVendor();
    return true;
}

} // namespace detail
namespace {
enum class State { Uninitialized, Running, Stopping, Pending, Unavailable };
std::mutex lifecycle, emission;
State state = State::Uninitialized;
State afterRetirement = State::Uninitialized;
Token providerOwner = 0, lastIdentity = 0; // Protected by lifecycle.
std::atomic<Token> activeAdmission{0};
std::atomic<uint32_t> pingMessage{0};
detail::PendingPing pending;

void retireVendor(uint32_t timeoutMs) noexcept {
    // Stop admission, drain any marker already in flight, then join the SDK
    // worker with neither wrapper lock held. The worker never uses our locks.
    {
        std::lock_guard<std::mutex> lock(emission);
        activeAdmission.store(0, std::memory_order_release);
        pending.reset();
    }
    const bool stopped = detail::endVendor(timeoutMs);
    {
        std::lock_guard<std::mutex> lock(lifecycle);
        state = stopped ? afterRetirement : State::Pending;
        if (stopped && state == State::Uninitialized) providerOwner = 0;
    }
}
} // namespace

Token initialize() noexcept {
    Token owner = 0;
    {
        std::unique_lock<std::mutex> lock(lifecycle);
        if (state == State::Pending) {
            // An earlier session already signaled the worker. Reap it without
            // waiting on this new session's startup thread, or remain inactive.
            state = State::Stopping;
            lock.unlock();
            retireVendor(0);
            lock.lock();
        }
        if (state != State::Uninitialized)
            return state == State::Running || state == State::Unavailable ? providerOwner : 0;
        // Neither a provider owner nor an emission admission is ever reused.
        if (lastIdentity == (std::numeric_limits<Token>::max)()) return 0;
        owner = providerOwner = ++lastIdentity;
        uint32_t messageId = 0;
        if (detail::beginVendor(messageId) && messageId) {
            std::lock_guard<std::mutex> emissionLock(emission);
            pending.reset();
            pingMessage.store(messageId, std::memory_order_release);
            state = State::Running;
            activeAdmission.store(owner, std::memory_order_release);
            return owner;
        }
        state = State::Stopping;
        afterRetirement = State::Unavailable;
    }
    retireVendor(detail::kShutdownWaitMs);
    return owner;
}

bool available() noexcept { return activeAdmission.load(std::memory_order_acquire) != 0; }
bool available(Token admission) noexcept {
    return admission && activeAdmission.load(std::memory_order_acquire) == admission;
}

namespace {
void shutdownProvider(Token owner, bool anyOwner) noexcept {
    {
        std::lock_guard<std::mutex> lock(lifecycle);
        if (!anyOwner && (!owner || owner != providerOwner)) return;
        // Another shutdown owns retirement. Do not wait on it from the game's
        // message thread; that owner will publish completion or pending status.
        if (state == State::Stopping || state == State::Uninitialized) return;
        if (state == State::Unavailable) {
            state = State::Uninitialized;
            providerOwner = 0;
            return;
        }
        state = State::Stopping;
        afterRetirement = State::Uninitialized;
        activeAdmission.store(0, std::memory_order_release);
        pingMessage.store(0, std::memory_order_release);
    }
    retireVendor(detail::kShutdownWaitMs);
}
} // namespace

void shutdown() noexcept { shutdownProvider(0, true); }
void shutdown(Token owner) noexcept { shutdownProvider(owner, false); }

void pause(Token owner) noexcept {
    std::lock_guard<std::mutex> lock(lifecycle);
    if (!owner || state != State::Running || owner != providerOwner) return;
    std::lock_guard<std::mutex> emissionLock(emission);
    activeAdmission.store(0, std::memory_order_release);
    pending.reset();
}

Token resume(Token owner) noexcept {
    std::lock_guard<std::mutex> lock(lifecycle);
    if (!owner || state != State::Running || owner != providerOwner) return 0;
    std::lock_guard<std::mutex> emissionLock(emission);
    if (const Token admitted = activeAdmission.load(std::memory_order_acquire)) return admitted;
    if (lastIdentity == (std::numeric_limits<Token>::max)()) return 0;
    pending.reset();
    const Token admission = ++lastIdentity;
    activeAdmission.store(admission, std::memory_order_release);
    return admission;
}

void mark(Token admission, uint32_t marker, uint64_t actualFrameId) noexcept {
    if (!actualFrameId || (marker > 5 && marker != 7) || !available(admission)) return;
    std::lock_guard<std::mutex> lock(emission);
    if (available(admission)) detail::vendorMarker(marker, actualFrameId);
}

bool messageRemoved(uint32_t messageId) noexcept {
    const Token observed = activeAdmission.load(std::memory_order_acquire);
    if (!messageId || !observed || messageId != pingMessage.load(std::memory_order_acquire)) return false;
#if defined(EDUP_REFLEX_PCL_TEST)
    detail::beforeMessagePublication();
#endif
    // Serialize publication with pause/reset and recheck the admission captured
    // before waiting, so an old message cannot become a new session's ticket.
    std::lock_guard<std::mutex> lock(emission);
    if (!available(observed) || messageId != pingMessage.load(std::memory_order_acquire)) return false;
    pending.received();
    return true;
}

void inputFrame(Token admission, uint64_t actualFrameId) noexcept {
    if (!actualFrameId || !available(admission)) return;
    std::lock_guard<std::mutex> lock(emission);
    if (available(admission) && pending.claim(actualFrameId)) detail::vendorMarker(8, actualFrameId);
}

} // namespace edvr::native_reflex::pcl
