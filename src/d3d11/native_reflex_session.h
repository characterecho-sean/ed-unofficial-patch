#pragma once

#include <cstdint>
#include <atomic>
#include <memory>
#include "../common/native_reflex_frame.h"
#include "../common/native_reflex_setting.h"

struct ID3D11Device;
struct ID3D11DeviceContext;

namespace edvr::native_reflex {
class FrameDriver;
struct FrameSession;

// UI reads the last verified session capability without querying COM/NVAPI.
inline std::atomic<bool> fullFrameAvailable{false};
// A runtime transport fault is distinct from initial unavailability. The mode
// owner observes this latch at its next safe Present and withdraws its request.
inline std::atomic<bool> fullFrameFaulted{false};
inline bool frameSessionFaulted() noexcept { return fullFrameFaulted.load(std::memory_order_acquire); }
inline bool availableForUser() noexcept {
    return fullFrameAvailable.load(std::memory_order_acquire) && !frameSessionFaulted();
}

// A successful begin retains the exact session/device through the real
// Present. Ending a stale receipt cannot address a replacement session.
struct PresentFrameReceipt {
    std::shared_ptr<FrameSession> owner;
    uint64_t frameId = 0;
    uint64_t attempt = 0;
};

// Armed only in a qualified LateRender worker. Entry to the first tracked
// immediate-context command after pose consumption begins its CPU interval.
void noteFrameCommand(ID3D11DeviceContext*) noexcept;
PresentFrameReceipt beginFramePresent(ID3D11Device*, const EdupNativeReflexSource&) noexcept;
// Return true only when this exact attempt submitted the image (S_OK).
bool endFramePresent(const PresentFrameReceipt&, HRESULT result) noexcept;

// The input owner validates an actual removed game-window left-button message.
// Queue its press edge for the next qualified InputManager frame while this
// session admits processing. Paused and retired sessions ignore it.
void mouseMessageRemoved(bool down) noexcept;

// Normal native-session lifecycle only. The returned transport is borrowed
// until stopFrameSession for this generation. Off returns before initializing
// hooks, telemetry or NVAPI. Engine callbacks take their own
// strong snapshot before calling the driver without renderer locks held.
FrameDriver* startFrameSession(ID3D11Device*, uint64_t generation, Mode requested);
void stopFrameSession(uint64_t generation) noexcept;
// Pause/resume frame admission across profile switches without retiring the
// native session or its saved mode. Resumption requires fresh frame evidence.
void setFrameSessionProcessing(uint64_t generation, bool enabled) noexcept;
// Passive metadata-path gate. It does not query COM/NVAPI or require a
// completed source, so the first opted-in frame can establish capability.
bool frameSourceTrackingActive() noexcept;
void reportFrameSession(uint64_t generation) noexcept;

// Called from the game's removed WM_QUIT, outside DllMain/loader teardown.
void shutdownFrameTelemetry() noexcept;
} // namespace edvr::native_reflex
