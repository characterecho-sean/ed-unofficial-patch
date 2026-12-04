#pragma once

#include <cstdint>

namespace edvr::native_reflex::pcl {

using Token = uint64_t;

// Session-owned PCL telemetry. A failed initialization is not retried until the
// next session. Shutdown stops emission immediately, waits at most one second
// for the SDK worker, and unregisters after confirmed exit. A timeout retains
// its resources and prevents restart until a later lifecycle call reaps it.
// Neither operation belongs in DllMain.
// The returned owner identifies this initialization attempt even if the SDK is
// unavailable. On success it is also the first emission admission. Keep the
// owner for pause/resume/shutdown; capture an admission with each frame's work.
Token initialize() noexcept;
bool available() noexcept;
bool available(Token admission) noexcept;
void shutdown() noexcept;
void shutdown(Token owner) noexcept;

// A profile pause revokes all earlier admissions and pending pings while
// retaining this owner's worker. Resume returns a fresh admission after pause,
// or the existing admission when already enabled. Zero never owns a provider.
void pause(Token owner) noexcept;
Token resume(Token owner) noexcept;

// Mark actual engine work with its carried simulation ID. IDs 0..5 and 7 use
// NVIDIA's marker values. Deprecated INPUT_SAMPLE and direct ping emission are
// excluded. Overlapping simulation and rendering remain the caller's concern.
// A delayed callback must pass its captured admission, never a newly read one.
void mark(Token admission, uint32_t marker, uint64_t actualFrameId) noexcept;

// The input owner calls this only for a removed message. Recognizing a ping
// records a pending ticket without guessing which frame will consume it.
// Returning true identifies the SDK ping and does not alter the game message.
bool messageRemoved(uint32_t messageId) noexcept;

// Call once before the actual input read of each proven simulation iteration.
// Pending pings are attributed here only while the captured admission is live.
// Repeated or older frame IDs leave a newly arrived ping for the next frame.
void inputFrame(Token admission, uint64_t actualFrameId) noexcept;

} // namespace edvr::native_reflex::pcl
