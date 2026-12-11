#pragma once

namespace edvr::openxr {

// Owner-thread state for a transport shared by private capture slots. The
// pending slot stays attached until its consumer copy has completed.
struct SharedTextureTransferState final {
  const void* pendingOwner = nullptr;
  bool faulted = false;

  bool pending() const noexcept { return pendingOwner != nullptr; }
  bool pendingFor(const void* slot) const noexcept {
    return slot && pendingOwner == slot;
  }
  bool ready() const noexcept { return !faulted && !pending(); }
  bool canExchange(const SharedTextureTransferState& other) const noexcept {
    return this == &other && ready();
  }
};

}  // namespace edvr::openxr
