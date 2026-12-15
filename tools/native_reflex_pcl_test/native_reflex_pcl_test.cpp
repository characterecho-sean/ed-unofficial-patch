// Substituting the transport keeps this lifecycle and ping-attribution test
// portable. Native builds compile the production transport separately.
#define EDUP_REFLEX_PCL_TEST
#include "../../src/d3d11/native_reflex_pcl.cpp"

#include <array>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstring>
#include <thread>
#include <utility>
#include <vector>

namespace {
unsigned checks = 0, failures = 0, starts = 0, stops = 0;
bool failStartup = false, joinedOutsideLocks = false;
bool workerReadyToExit = true, vendorResources = false;
std::vector<std::pair<uint32_t, uint64_t>> events;
std::vector<uint32_t> waitLimits;
std::atomic<bool> delayPublication{false};
std::mutex publicationMutex;
std::condition_variable publicationChanged;
bool publicationCaptured = false, releasePublication = false;

void check(bool condition, const char* name) {
    ++checks;
    if (!condition) { ++failures; std::printf("FAIL: %s\n", name); }
}
} // namespace

namespace edvr::native_reflex::pcl::detail {
bool beginVendor(uint32_t& messageId) noexcept {
    ++starts; vendorResources = true; messageId = 0xc123; return !failStartup;
}
bool waitVendor(uint32_t timeoutMs) noexcept {
    waitLimits.push_back(timeoutMs);
    // A joined worker may complete callbacks while shutdown is in progress.
    // Its query must return without waiting for the lifecycle owner.
    std::thread worker([] {
        joinedOutsideLocks = !available() && !initialize();
        mark(0, 0, 900);
        shutdown();
    });
    worker.join();
    return workerReadyToExit;
}
void beforeMessagePublication() noexcept {
    if (!delayPublication.load(std::memory_order_acquire)) return;
    std::unique_lock<std::mutex> lock(publicationMutex);
    publicationCaptured = true;
    publicationChanged.notify_all();
    publicationChanged.wait(lock, [] { return releasePublication; });
}
void closeVendor() noexcept { ++stops; vendorResources = false; }
void vendorMarker(uint32_t marker, uint64_t frame) noexcept { events.emplace_back(marker, frame); }
} // namespace edvr::native_reflex::pcl::detail

namespace {
void pendingPolicy() {
    using edvr::native_reflex::pcl::detail::PendingPing;
    PendingPing ping;
    check(!ping.claim(10), "an input frame with no pending ping emits nothing");
    ping.received();
    check(!ping.claim(0) && !ping.claim(9) && !ping.claim(10), "invalid and repeated boundaries retain the pending ticket");
    check(ping.claim(11) && !ping.claim(12), "the next actual input frame consumes the pending ticket once");
    ping.received(); ping.received();
    check(ping.claim(13) && !ping.claim(14), "multiple messages may coalesce at one actual input boundary");
    ping.received(); ping.reset();
    check(!ping.claim(15), "shutdown discards an unconsumed ticket");
}

void publicLifecycle() {
    using namespace edvr::native_reflex::pcl;
    shutdown(); shutdown();
    check(starts == 0 && stops == 0, "closing an inactive Off session performs no vendor work");
    mark(0, 0, 1); inputFrame(0, 1);
    check(!available() && !messageRemoved(0xc123) && events.empty(), "an inactive provider does not claim messages or emit markers");
    std::array<std::thread, 4> starters;
    std::array<Token, 4> started{};
    for (size_t i = 0; i < starters.size(); ++i) starters[i] = std::thread([&, i] { started[i] = initialize(); });
    for (auto& thread : starters) thread.join();
    Token admission = started[0];
    check(starts == 1 && available(admission) &&
          started == std::array<Token, 4>{admission, admission, admission, admission},
          "concurrent initialization creates one session provider");
    check(!messageRemoved(0) && !messageRemoved(0xc124), "ordinary messages are left unclaimed");
    inputFrame(admission, 100);
    check(messageRemoved(0xc123) && events.empty(), "a removed ping only records a ticket");
    inputFrame(admission, 100); inputFrame(admission, 99); inputFrame(admission, 0);
    check(events.empty(), "a late ping is not attributed to an already sampled frame");
    inputFrame(admission, 101);
    check(events == std::vector<std::pair<uint32_t, uint64_t>>{{8, 101}}, "the next real input frame owns the ping marker");
    mark(admission, 0, 102); mark(admission, 2, 102); mark(admission, 1, 102);
    mark(admission, 4, 102); mark(admission, 5, 102); mark(admission, 3, 102); mark(admission, 7, 102);
    check(events.size() == 8 && events.back() == std::pair<uint32_t, uint64_t>{7, 102},
          "the wrapper preserves legitimate overlapping simulation, rendering and Present order");
    mark(admission, 6, 102); mark(admission, 8, 102); mark(admission, 0, 0); mark(admission, 99, 102);
    check(events.size() == 8, "deprecated, unsupported, guessed-ping and zero-frame markers are excluded");
    check(messageRemoved(0xc123), "a final ping can be pending before normal shutdown");
    shutdown(); shutdown();
    check(stops == 1 && joinedOutsideLocks && !available(),
          "normal session shutdown joins outside locks and unregisters once");
    inputFrame(admission, 103); mark(admission, 0, 103);
    check(!messageRemoved(0xc123) && events.size() == 8, "a stopped provider cannot retain or emit another marker");
    admission = initialize();
    check(available(admission) && starts == 2, "a later enabled VR session creates a fresh provider");
    check(messageRemoved(0xc123), "a restarted provider accepts its own ping");
    inputFrame(admission, 1);
    check(events.size() == 9 && events.back() == std::pair<uint32_t, uint64_t>{8, 1},
          "a new session resets pending attribution to its own frame sequence");
    shutdown(); shutdown();
    check(stops == 2 && !available(), "each successful provider lifetime unregisters exactly once");
}

void boundedShutdown() {
    using namespace edvr::native_reflex::pcl;
    Token admission = initialize();
    check(available(admission), "a timeout fixture starts with an active session provider");
    const unsigned stoppedBefore = stops, startedBefore = starts;
    const auto eventsBefore = events.size();
    workerReadyToExit = false;
    shutdown();
    check(!available() && stops == stoppedBefore && vendorResources && waitLimits.back() == 1000,
          "shutdown bounds its worker wait and retains resources when exit is unconfirmed");
    check(!initialize() && starts == startedBefore && stops == stoppedBefore && vendorResources && waitLimits.back() == 0,
          "startup checks a pending worker without blocking or overwriting its resources");
    mark(admission, 0, 2); inputFrame(admission, 2);
    check(!messageRemoved(0xc123) && events.size() == eventsBefore,
          "a pending shutdown stops admission and all marker emission");
    shutdown();
    check(stops == stoppedBefore && vendorResources && waitLimits.back() == 1000,
          "another session close may retry a bounded join without closing live resources");
    workerReadyToExit = true;
    admission = initialize();
    check(available(admission) && starts == startedBefore + 1 && stops == stoppedBefore + 1 &&
          vendorResources && waitLimits.back() == 0,
          "confirmed deferred exit unregisters the old provider before a new one starts");
    shutdown(); shutdown();
    check(stops == stoppedBefore + 2 && !vendorResources && joinedOutsideLocks,
          "shutdown reentry stays nonblocking and every completed lifetime releases resources once");
}

void capturedAdmissions() {
    using namespace edvr::native_reflex::pcl;
    const Token oldOwner = initialize();
    const Token oldAdmission = oldOwner;
    const auto eventsBefore = events.size();
    const auto delayedMarker = [oldAdmission] { mark(oldAdmission, 0, 700); };
    shutdown(oldOwner);
    const Token newOwner = initialize();
    check(available(newOwner) && newOwner != oldOwner, "a replacement provider has a distinct admission");
    delayedMarker();
    check(events.size() == eventsBefore, "a delayed old marker cannot emit into a replacement provider");
    shutdown(oldOwner); shutdown(0);
    check(available(newOwner), "neither a stale owner nor zero can stop a replacement provider");
    check(messageRemoved(0xc123), "the replacement provider can receive a new ping");
    inputFrame(oldAdmission, 2);
    check(events.size() == eventsBefore, "an old input callback cannot claim the replacement's pending ping");
    inputFrame(newOwner, 3);
    check(events.size() == eventsBefore + 1 && events.back() == std::pair<uint32_t, uint64_t>{8, 3},
          "the replacement's captured admission attributes its own pending ping");
    shutdown(newOwner);

    const Token owner = initialize();
    const auto beforePause = events.size();
    check(messageRemoved(0xc123), "a profile can pause with an old pending ping");
    pause(owner);
    check(!available() && !available(owner), "a profile pause revokes the earlier admission");
    const Token resumed = resume(owner);
    check(available(resumed) && resumed != owner && resume(owner) == resumed,
          "resume creates one fresh admission while keeping the provider owner");
    mark(owner, 0, 701); inputFrame(owner, 1); inputFrame(resumed, 1);
    check(events.size() == beforePause, "resumed providers reject old markers and discard pre-pause pending pings");
    mark(resumed, 0, 702);
    check(events.size() == beforePause + 1 && events.back() == std::pair<uint32_t, uint64_t>{0, 702},
          "new profile work can emit through its captured admission");
    pause(oldOwner);
    check(available(resumed) && !resume(oldOwner) && !resume(0) && !available(0),
          "stale and zero owners cannot pause, resume or certify a current admission");
    shutdown(owner);
}

void delayedPendingPublication(bool profilePause) {
    using namespace edvr::native_reflex::pcl;
    Token owner = initialize();
    const auto eventsBefore = events.size();
    {
        std::lock_guard<std::mutex> lock(publicationMutex);
        publicationCaptured = releasePublication = false;
    }
    delayPublication.store(true, std::memory_order_release);
    bool claimed = true;
    std::thread message([&] { claimed = messageRemoved(0xc123); });
    {
        std::unique_lock<std::mutex> lock(publicationMutex);
        check(publicationChanged.wait_for(lock, std::chrono::seconds(2), [] { return publicationCaptured; }),
              "a removed message is delayed after observing its old admission");
    }
    Token admission = 0;
    if (profilePause) {
        pause(owner);
        admission = resume(owner);
    } else {
        shutdown(owner);
        admission = owner = initialize();
    }
    {
        std::lock_guard<std::mutex> lock(publicationMutex);
        releasePublication = true;
    }
    publicationChanged.notify_all();
    message.join();
    delayPublication.store(false, std::memory_order_release);
    inputFrame(admission, 10);
    check(!claimed && events.size() == eventsBefore,
          "publication delayed across reset cannot create a pending ping in the new admission");
    check(messageRemoved(0xc123), "a newly observed message still belongs to the new admission");
    inputFrame(admission, 11);
    check(events.size() == eventsBefore + 1 && events.back() == std::pair<uint32_t, uint64_t>{8, 11},
          "new admission input consumes only its own pending publication");
    shutdown(owner);
}
} // namespace

int main(int argc, char** argv) {
    if (argc != 2) return 2;
    if (std::strcmp(argv[1], "--dry-run") == 0) return 0;
    if (std::strcmp(argv[1], "--self-test-failed-init") == 0) {
        failStartup = true;
        const auto failedOwner = edvr::native_reflex::pcl::initialize();
        check(failedOwner && !edvr::native_reflex::pcl::available(failedOwner) &&
              starts == 1 && stops == 1 && joinedOutsideLocks,
              "partial initialization is retired outside the lifecycle lock");
        check(edvr::native_reflex::pcl::initialize() == failedOwner && starts == 1,
              "an unavailable provider is not retried on every frame");
        edvr::native_reflex::pcl::shutdown(failedOwner);
        check(starts == 1 && stops == 1 && !vendorResources,
              "closing a failed session does not repeat vendor teardown");
        failStartup = false;
        const auto nextOwner = edvr::native_reflex::pcl::initialize();
        check(nextOwner && nextOwner != failedOwner && edvr::native_reflex::pcl::available(nextOwner) && starts == 2,
              "a later session can retry a failed initialization");
        edvr::native_reflex::pcl::shutdown(nextOwner);
        check(stops == 2 && !vendorResources, "the retried provider is also released once");
    } else if (std::strcmp(argv[1], "--self-test") == 0) {
        pendingPolicy(); publicLifecycle(); boundedShutdown(); capturedAdmissions();
        delayedPendingPublication(false); delayedPendingPublication(true);
    } else return 2;
    std::printf("native_reflex_pcl_test: %u checks, %u failures\n", checks, failures);
    return failures ? 1 : 0;
}
