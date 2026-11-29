#pragma once

#include "../common/native_reflex_frame.h"
#include <mutex>

namespace edvr::openxr {
// Optional CPU-only capability. Each call borrows the provider under this
// mutex, so close cannot retire it during a game-thread receipt. No lock spans
// runtime dispatch, original game work, a context call, or a driver's Sleep.
class NativeReflexFrameClient final {
 public:
  HRESULT acquire(HMODULE provider, ID3D11Device* device, uint64_t generation) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (table_.context) return E_PENDING;
    if (!provider || !device || !generation) return E_INVALIDARG;
    const auto entry = GetProcAddress(provider, "edupAcquireNativeReflexFrame");
    if (!owned(provider, entry)) return E_NOINTERFACE;
    EdupNativeReflexFrameRequest request{sizeof(request), EDUP_NATIVE_REFLEX_FRAME_VERSION_1, device, generation};
    EdupNativeReflexFrameTable candidate{sizeof(candidate), EDUP_NATIVE_REFLEX_FRAME_VERSION_1};
    const auto result = reinterpret_cast<decltype(&edupAcquireNativeReflexFrame)>(entry)(&request, &candidate);
    if (result != S_OK) return FAILED(result) ? result : E_NOINTERFACE;
    if (candidate.size != sizeof(candidate) || candidate.version != EDUP_NATIVE_REFLEX_FRAME_VERSION_1 ||
        !candidate.context || !owned(provider, candidate.poseConsumed) ||
        !owned(provider, candidate.eyeSource) || !owned(provider, candidate.eyeSubmitted) ||
        !owned(provider, candidate.close) || !owned(provider, candidate.active)) {
      if (candidate.context && owned(provider, candidate.close)) candidate.close(candidate.context);
      return E_NOINTERFACE;
    }
    table_ = candidate; generation_ = generation; return S_OK;
  }
  // Passive admission is separate from capability: a paused provider keeps
  // its table so it can resume, but must not enroll textures while paused.
  bool active() {
    std::lock_guard<std::mutex> lock(mutex_);
    return activeLocked();
  }
  uint64_t poseConsumed(uint64_t sequence) {
    std::lock_guard<std::mutex> lock(mutex_);
    return activeLocked() && sequence ? table_.poseConsumed(table_.context, sequence) : 0;
  }
  bool eyeSource(ID3D11Texture2D* texture, unsigned eye, uint64_t sequence, EdupNativeReflexSource* acknowledged = nullptr) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (acknowledged) *acknowledged = {};
    if (!activeLocked()) return false;
    if (!texture || eye > 1 || !sequence) return false;
    // Only the provider owns raw-input metadata mutation: it validates this
    // worker's processing epoch under its stamp lock. A refused old worker
    // or malformed reply must not erase a replacement owner's receipt here.
    EdupNativeReflexSource source{};
    const auto result = table_.eyeSource(table_.context, texture, eye, sequence, &source);
    EdupNativeReflexSource stamped{};
    const bool valid = result == S_OK && native_reflex::validSource(source) &&
        source.generation == generation_ && source.poseSequence == sequence &&
        activeLocked() &&
        native_reflex::readSource(texture, stamped) && native_reflex::sameSource(stamped, source);
    if (valid && acknowledged) *acknowledged = source;
    return valid;
  }
  void eyeSubmitted(unsigned eye, uint64_t sequence, bool accepted) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (activeLocked() && eye < 2 && sequence)
      table_.eyeSubmitted(table_.context,eye,sequence,accepted?1u:0u);
  }
  HRESULT close() {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!table_.context) return S_FALSE;
    const auto result = table_.close(table_.context);
    if (SUCCEEDED(result)) { table_ = {}; generation_ = 0; }
    return result;
  }
 private:
  bool activeLocked() const { return table_.context && table_.active(table_.context) == 1u; }
  template<class T> static bool owned(HMODULE provider, T address) {
    if (!address) return false;
    HMODULE implementation = nullptr;
    return GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
        reinterpret_cast<LPCWSTR>(address), &implementation) && implementation == provider;
  }
  std::mutex mutex_;
  EdupNativeReflexFrameTable table_{};
  uint64_t generation_ = 0;
};
} // namespace edvr::openxr
