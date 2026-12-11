#pragma once

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <d3d11.h>
#include <memory>
#include <windows.h>
#include "submission_measurement.h"

namespace edvr::openxr {

class ImmediateExecutor;
struct GpuWorkObserver;
class ProducerGpuTiming;

// CPU-owned handoff of one producer texture to a distinct consumer device,
// either by private copy or by a scoped shared-surface read. Construct on the
// consumer/XR owner thread and call every method below from that same thread.
// The producer context is touched only inside the supplied ImmediateExecutor.
//
// A consumer-acquire timeout leaves the published handoff pending; receive()
// can retry it without touching the original source or producer context. A
// terminal GPU/mutex fault retains the generation for diagnosis, with no reset
// or reinitialization path. The host must keep the object alive after failed
// shutdown. Destruction of an initialized transfer violates that contract and
// terminates; destruction never invokes either context or the executor.
class SharedTextureTransfer final {
 public:
  enum class Output { PrivateCopy, SharedSurface };
  SharedTextureTransfer();
  SharedTextureTransfer(const SharedTextureTransfer&) = delete;
  SharedTextureTransfer& operator=(const SharedTextureTransfer&) = delete;
  ~SharedTextureTransfer();

  // Rejects SINGLETHREADED devices. The executor outlives this object's
  // initialized lifetime and synchronously retires started callbacks. The
  // consumer context is exclusively owned by this thread; serialize its other
  // users with these calls. Sources must be live COM objects with pixels
  // stable until copy/enqueue returns.
  HRESULT initialize(ID3D11Device* producer, ID3D11Device* consumer,
                     ImmediateExecutor* producerExecutor,
                     Output outputMode = Output::PrivateCopy) noexcept;
  // Attach a private output slot to an existing transport on the same owner
  // thread. Shared surfaces, mutexes, size, pending state and faults have one
  // owner; each slot retains its own consumer-private texture. Attachment
  // requires an idle, healthy transport. Exchanges require that same transport.
  HRESULT initializeShared(SharedTextureTransfer& other) noexcept;
  bool canExchangeBuffers(const SharedTextureTransfer& other) const noexcept;
  bool exchangeBuffers(SharedTextureTransfer& other) noexcept;
  // On success output receives a borrowed consumer texture. Private outputs
  // remain valid until the next copy attempt, exchange or successful shutdown.
  // Shared outputs require releaseShared after all consumer reads are queued,
  // before any further producer callback. Callers
  // must not Release the borrowed reference. Inputs are DEFAULT-usage RGBA/BGRA8,
  // one mip/slice, non-MSAA, without CPU access. No color conversion is done.
  // Invalid input and executor refusal clear output without poisoning the
  // transfer. A new copy returns E_PENDING if either slot already left a
  // handoff pending. The call that first times out returns raw WAIT_TIMEOUT.
  // Require exactly S_OK for success: raw WAIT_TIMEOUT/WAIT_ABANDONED are
  // positive values. INFINITE is rejected. timeoutMs bounds each GPU wait,
  // not the complete operation or the executor's synchronous admission wait.
  HRESULT copy(ID3D11Texture2D* source, ID3D11Texture2D*& output,
               DWORD timeoutMs = 100, GpuWorkObserver* observer = nullptr,
               unsigned phase = 0) noexcept;
  // Snapshot the source on its producer and publish key 1, but do not wait
  // for the consumer. S_OK means EDVR owns the pending pixels; the caller may
  // immediately reuse its source. receive/shutdown complete this bounded slot
  // without another producer callback. A second enqueue returns E_PENDING.
  // producerTiming, if given, brackets this call's producer CopyResource +
  // Flush on the producer executor callback; see producer_gpu_timing.h.
  HRESULT enqueue(ID3D11Texture2D* source, DWORD timeoutMs = 100,
                  TransferWallTimes* times = nullptr,
                  ProducerGpuTiming* producerTiming = nullptr) noexcept;
  // Retries a published consumer handoff. SharedSurface acquires key 1 and
  // returns the shared texture without a private allocation or copy; the key
  // remains held until releaseShared/discard/shutdown. A producer key-0 timeout occurs
  // before publication and is returned by copy() for the caller to retry with
  // its next copy call.
  HRESULT receive(ID3D11Texture2D*& output, DWORD timeoutMs = 100,
                  GpuWorkObserver* observer = nullptr, unsigned phase = 0,
                  TransferWallTimes* times = nullptr) noexcept;
  // Flush consumer reads/copies and return key 0. Owner-only and idempotent
  // when no key is held. Never invokes the producer, even on failure.
  HRESULT releaseShared(TransferWallTimes* times = nullptr) noexcept;
  // Retire this slot's unused publication/lease without a private copy in
  // SharedSurface mode. A timeout retains it for retry; no producer callback.
  HRESULT discard(DWORD timeoutMs = 100) noexcept;
  // Retire this slot without a producer callback. A peer's pending handoff
  // returns E_PENDING; complete or retire that peer before retrying. Only the
  // final attached slot releases the shared transport's resources.
  HRESULT shutdown(DWORD timeoutMs = 5000) noexcept;

  // ready/faulted describe the common transport; pending identifies only this
  // slot's handoff, so it cannot receive another slot's unpublished output.
  bool ready() const noexcept;
  bool pending() const noexcept;
  bool faulted() const noexcept;

 private:
  struct Transport;
  struct Impl;
  std::unique_ptr<Impl> impl_;
};

}  // namespace edvr::openxr
