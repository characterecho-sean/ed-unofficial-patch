#pragma once

namespace edvr::openxr {

// Owner-thread state shared by private-copy and direct-sampling slots. The
// publishing slot remains attached through all consumer reads and copies.
struct SharedTextureTransferState final {
  const void* pendingOwner = nullptr;
  bool faulted = false;
  bool consumerHeld = false;

  bool pending() const noexcept { return pendingOwner != nullptr; }
  bool pendingFor(const void* slot) const noexcept {
    return slot && pendingOwner == slot;
  }
  bool ready() const noexcept { return !faulted && !pending(); }
  bool heldFor(const void* slot) const noexcept {
    return consumerHeld && pendingFor(slot);
  }
  bool holdFor(const void* slot) noexcept {
    if (faulted || consumerHeld || !pendingFor(slot)) return false;
    consumerHeld = true;
    return true;
  }
  bool releaseFor(const void* slot) noexcept {
    if (!heldFor(slot)) return false;
    consumerHeld = false;
    pendingOwner = nullptr;
    return true;
  }
  bool canExchange(const SharedTextureTransferState& other) const noexcept {
    return this == &other && ready();
  }
};

}  // namespace edvr::openxr
