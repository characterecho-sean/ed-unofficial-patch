#include "shared_texture_transfer.h"
#include "shared_texture_transfer_state.h"

#include "immediate_executor.h"
#include "gpu_work_observer.h"
#include "producer_gpu_timing.h"
#include <d3d11_1.h>
#include <dxgi1_2.h>
#include <wrl/client.h>
#include <exception>
#include <thread>
#include <utility>

namespace edvr::openxr {
namespace {

using Microsoft::WRL::ComPtr;

enum class PixelFamily { RGBA8, BGRA8 };

struct FormatChoice {
  PixelFamily family;
  DXGI_FORMAT shared;
  DXGI_FORMAT privateFormat;
};

bool formatChoice(DXGI_FORMAT format, FormatChoice& choice) noexcept {
  switch (format) {
    case DXGI_FORMAT_R8G8B8A8_TYPELESS:
    case DXGI_FORMAT_R8G8B8A8_UNORM:
    case DXGI_FORMAT_R8G8B8A8_UNORM_SRGB:
      choice = {PixelFamily::RGBA8, DXGI_FORMAT_R8G8B8A8_UNORM,
                DXGI_FORMAT_R8G8B8A8_TYPELESS};
      return true;
    case DXGI_FORMAT_B8G8R8A8_TYPELESS:
    case DXGI_FORMAT_B8G8R8A8_UNORM:
    case DXGI_FORMAT_B8G8R8A8_UNORM_SRGB:
      choice = {PixelFamily::BGRA8, DXGI_FORMAT_B8G8R8A8_UNORM,
                DXGI_FORMAT_B8G8R8A8_TYPELESS};
      return true;
    default:
      return false;
  }
}

bool sameLuid(const LUID& a, const LUID& b) noexcept {
  return a.HighPart == b.HighPart && a.LowPart == b.LowPart;
}

bool sameDevice(ID3D11Device* first, ID3D11Device* second) noexcept {
  if (!first || !second) return false;
  ComPtr<IUnknown> firstIdentity, secondIdentity;
  if (FAILED(first->QueryInterface(IID_PPV_ARGS(&firstIdentity))) ||
      FAILED(second->QueryInterface(IID_PPV_ARGS(&secondIdentity)))) return false;
  return firstIdentity.Get() == secondIdentity.Get();
}

bool adapterLuid(ID3D11Device* device, LUID& luid) noexcept {
  ComPtr<IDXGIDevice> dxgiDevice;
  ComPtr<IDXGIAdapter> adapter;
  DXGI_ADAPTER_DESC description{};
  if (!device || FAILED(device->QueryInterface(IID_PPV_ARGS(&dxgiDevice))) ||
      FAILED(dxgiDevice->GetAdapter(&adapter)) || !adapter ||
      FAILED(adapter->GetDesc(&description))) return false;
  luid = description.AdapterLuid;
  return true;
}

bool validSource(const D3D11_TEXTURE2D_DESC& description) noexcept {
  return description.Width != 0 && description.Height != 0 &&
      description.Width <= D3D11_REQ_TEXTURE2D_U_OR_V_DIMENSION &&
      description.Height <= D3D11_REQ_TEXTURE2D_U_OR_V_DIMENSION &&
      description.MipLevels == 1 && description.ArraySize == 1 &&
      description.SampleDesc.Count == 1 && description.SampleDesc.Quality == 0 &&
      description.Usage == D3D11_USAGE_DEFAULT && description.CPUAccessFlags == 0;
}

HRESULT timeoutResult() noexcept {
  return HRESULT_FROM_WIN32(ERROR_TIMEOUT);
}

}  // namespace

struct SharedTextureTransfer::Transport final {
  explicit Transport() : owner(std::this_thread::get_id()) {}

  bool onOwner() const noexcept {
    return owner == std::this_thread::get_id();
  }

  bool hasResources() const noexcept {
    return sharedProducer && sharedConsumer &&
        producerMutex && consumerMutex && consumerEvent;
  }

  void clearResources() noexcept {
    consumerEvent.Reset();
    consumerMutex.Reset();
    producerMutex.Reset();
    pendingTexture.Reset();
    sharedConsumer.Reset();
    sharedProducer.Reset();
    sourceWidth = sourceHeight = 0;
    sourceFamily = PixelFamily::RGBA8;
  }

  HRESULT validateInitialize(ID3D11Device* producerDevice,
                             ID3D11Device* consumerDevice,
                             ImmediateExecutor* executor) noexcept {
    if (!onOwner() || initialized || state.pending() || state.faulted ||
        !producerDevice || !consumerDevice || !executor ||
        sameDevice(producerDevice, consumerDevice) ||
        (producerDevice->GetCreationFlags() & D3D11_CREATE_DEVICE_SINGLETHREADED) ||
        (consumerDevice->GetCreationFlags() & D3D11_CREATE_DEVICE_SINGLETHREADED))
      return E_INVALIDARG;

    LUID consumerLuid{};
    if (!adapterLuid(consumerDevice, consumerLuid)) return E_NOINTERFACE;

    ComPtr<ID3D11DeviceContext> producerImmediate;
    LUID producerLuid{};
    bool producerValid = false;
    bool invoked = false;
    try {
      invoked = executor->invoke([&] {
        producerValid = adapterLuid(producerDevice, producerLuid);
        producerDevice->GetImmediateContext(&producerImmediate);
        producerValid = producerValid && producerImmediate &&
            sameLuid(producerLuid, consumerLuid);
      });
    } catch (...) {}
    if (!invoked || !producerValid) return invoked ? E_INVALIDARG : E_ABORT;

    ComPtr<ID3D11DeviceContext> consumerImmediate;
    consumerDevice->GetImmediateContext(&consumerImmediate);
    if (!consumerImmediate) return E_NOINTERFACE;

    ComPtr<ID3D11Device1> consumer1;
    if (FAILED(consumerDevice->QueryInterface(IID_PPV_ARGS(&consumer1))) || !consumer1)
      return E_NOINTERFACE;

    producer = producerDevice;
    consumer = consumerDevice;
    producerContext = std::move(producerImmediate);
    consumerContext = std::move(consumerImmediate);
    producerExecutor = executor;
    consumerDevice1 = std::move(consumer1);
    initialized = true;
    return S_OK;
  }

  HRESULT createResources(const D3D11_TEXTURE2D_DESC& sourceDescription,
                          const FormatChoice& choice, DWORD timeoutMs) noexcept {
    if (hasResources() && sourceWidth == sourceDescription.Width &&
        sourceHeight == sourceDescription.Height && sourceFamily == choice.family)
      return S_OK;

    if (hasResources()) {
      const HRESULT drained = drainConsumer(timeoutMs);
      if (drained != S_OK) return drained;
    }

    D3D11_TEXTURE2D_DESC sharedDescription = sourceDescription;
    sharedDescription.Format = choice.shared;
    sharedDescription.Usage = D3D11_USAGE_DEFAULT;
    // These resources are copy destinations, never render targets. Keeping
    // the RTV flag off also excludes the producer allocation from the game's
    // FSS/surface-size hooks, which otherwise rewrite matching RT dimensions.
    sharedDescription.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    sharedDescription.CPUAccessFlags = 0;
    sharedDescription.MiscFlags = D3D11_RESOURCE_MISC_SHARED_NTHANDLE |
        D3D11_RESOURCE_MISC_SHARED_KEYEDMUTEX;

    ComPtr<ID3D11Texture2D> nextSharedProducer;
    ComPtr<IDXGIKeyedMutex> nextProducerMutex;
    HANDLE nextHandle = nullptr;
    HRESULT producerResult = E_FAIL;
    bool callbackRan = false;
    try {
      (void)producerExecutor->invoke([&] {
        callbackRan = true;
        producerResult = producer->CreateTexture2D(&sharedDescription, nullptr,
                                                   &nextSharedProducer);
        if (producerResult != S_OK) return;
        producerResult = nextSharedProducer.As(&nextProducerMutex);
        if (producerResult != S_OK) return;
        ComPtr<IDXGIResource1> resource;
        producerResult = nextSharedProducer.As(&resource);
        if (producerResult != S_OK) return;
        producerResult = resource->CreateSharedHandle(nullptr,
            DXGI_SHARED_RESOURCE_READ | DXGI_SHARED_RESOURCE_WRITE,
            nullptr, &nextHandle);
      });
    } catch (...) {}
    if (!callbackRan) {
      if (nextHandle) CloseHandle(nextHandle);
      return E_ABORT;
    }
    if (producerResult != S_OK) {
      if (nextHandle) CloseHandle(nextHandle);
      return producerResult;
    }

    ComPtr<ID3D11Texture2D> nextSharedConsumer;
    ComPtr<IDXGIKeyedMutex> nextConsumerMutex;
    ComPtr<ID3D11Query> nextEvent;
    HRESULT result = consumerDevice1->OpenSharedResource1(
        nextHandle, IID_PPV_ARGS(&nextSharedConsumer));
    CloseHandle(nextHandle);
    nextHandle = nullptr;
    if (result == S_OK && nextSharedConsumer)
      result = nextSharedConsumer.As(&nextConsumerMutex);
    if (result == S_OK && nextConsumerMutex) {
      const D3D11_QUERY_DESC queryDescription{D3D11_QUERY_EVENT, 0};
      result = consumer->CreateQuery(&queryDescription, &nextEvent);
    }
    if (result != S_OK || !nextSharedConsumer || !nextConsumerMutex ||
        !nextEvent) {
      if (nextHandle) CloseHandle(nextHandle);
      return result == S_OK ? E_FAIL : result;
    }

    // No handoff is pending here, so replacing a resized/reformatted slot
    // cannot strand a producer mutex. Old COM resources are released only
    // after the prior transfer has completed.
    clearResources();
    sharedProducer = std::move(nextSharedProducer);
    sharedConsumer = std::move(nextSharedConsumer);
    producerMutex = std::move(nextProducerMutex);
    consumerMutex = std::move(nextConsumerMutex);
    consumerEvent = std::move(nextEvent);
    sourceWidth = sourceDescription.Width;
    sourceHeight = sourceDescription.Height;
    sourceFamily = choice.family;
    return S_OK;
  }

  HRESULT producerCopy(ID3D11Texture2D* source, DWORD timeoutMs,
                       TransferWallTimes* times, ProducerGpuTiming* producerTiming,
                       const void* slot, ID3D11Texture2D* destination) noexcept {
    if (!source || !hasResources()) return E_INVALIDARG;
    HRESULT mutexResult = E_FAIL;
    bool callbackRan = false;
    bool callbackCompleted = false;
    try {
      SubmissionWallScope dispatch(times?&times->producerDispatch:nullptr);
      (void)producerExecutor->invoke([&] {
        callbackRan = true;
        { SubmissionWallScope measured(times?&times->producerAcquire:nullptr);
          mutexResult = producerMutex->AcquireSync(0, timeoutMs); }
        if (mutexResult != S_OK) { callbackCompleted = true; return; }
        if (producerTiming) {
          producerTiming->poll(GetTickCount64());
          producerTiming->beginCopy(producer.Get(), producerContext.Get());
        }
        producerContext->CopyResource(sharedProducer.Get(), source);
        { SubmissionWallScope measured(times?&times->producerFlush:nullptr);
          producerContext->Flush(); }
        if (producerTiming) producerTiming->endCopy();
        const HRESULT deviceResult = producer->GetDeviceRemovedReason();
        const HRESULT releaseResult = producerMutex->ReleaseSync(1);
        mutexResult = deviceResult == S_OK ? releaseResult : deviceResult;
        callbackCompleted = true;
      });
    } catch (...) {}
    if (!callbackRan) return E_ABORT;
    if (!callbackCompleted) { state.faulted = true; return E_FAIL; }
    if (mutexResult == WAIT_TIMEOUT) {
      return mutexResult;
    }
    if (mutexResult != S_OK) {
      state.faulted = true;
      return mutexResult;
    }
    state.pendingOwner = slot;
    pendingTexture = destination;
    return S_OK;
  }

  HRESULT acquireConsumer(DWORD timeoutMs, TransferWallTimes* times = nullptr) noexcept {
    if (!hasResources() || !state.pending()) return E_INVALIDARG;
    if (state.consumerHeld) return S_OK;
    HRESULT mutexResult;
    { SubmissionWallScope measured(times?&times->consumerAcquire:nullptr);
      mutexResult = consumerMutex->AcquireSync(1, timeoutMs); }
    if (mutexResult == WAIT_TIMEOUT) {
      return mutexResult;
    }
    if (mutexResult != S_OK) {
      state.faulted = true;
      return mutexResult;
    }
    if (!state.holdFor(state.pendingOwner)) { state.faulted = true; return E_UNEXPECTED; }
    return S_OK;
  }

  HRESULT releaseConsumer(TransferWallTimes* times = nullptr) noexcept {
    if (!state.consumerHeld) return state.faulted ? E_FAIL : S_OK;
    { SubmissionWallScope measured(times?&times->consumerFlush:nullptr);
      consumerContext->Flush(); }
    const HRESULT deviceResult = consumer->GetDeviceRemovedReason();
    const HRESULT releaseResult = consumerMutex->ReleaseSync(0);
    const HRESULT mutexResult = deviceResult == S_OK ? releaseResult : deviceResult;
    if (mutexResult != S_OK) {
      state.faulted = true;
      return mutexResult;
    }
    (void)state.releaseFor(state.pendingOwner);
    pendingTexture.Reset();
    return S_OK;
  }

  HRESULT consume(DWORD timeoutMs, GpuWorkObserver* observer = nullptr, unsigned phase = 0,
                  TransferWallTimes* times = nullptr) noexcept {
    const HRESULT acquired = acquireConsumer(timeoutMs, times);
    if (acquired != S_OK) return acquired;
    if (pendingTexture) {
      if(observer) observer->beginGpuWork(phase, consumerContext.Get());
      consumerContext->CopyResource(pendingTexture.Get(), sharedConsumer.Get());
      if(observer) observer->endGpuWork(phase, consumerContext.Get());
    }
    return releaseConsumer(times);
  }

  HRESULT drainConsumer(DWORD timeoutMs) noexcept {
    if (!hasResources()) return S_OK;
    if (!consumerContext || !consumerEvent) {
      state.faulted = true;
      return E_FAIL;
    }
    consumerContext->End(consumerEvent.Get());
    consumerContext->Flush();
    const ULONGLONG started = GetTickCount64();
    for (;;) {
      const HRESULT deviceResult = consumer->GetDeviceRemovedReason();
      if (deviceResult != S_OK) {
        state.faulted = true;
        return deviceResult;
      }
      BOOL complete = FALSE;
      // Let the driver flush while polling. On RTX 5090, DONOTFLUSH stalled
      // resize drains despite End/Flush; flags=0 completed the same fixture
      // with the same deadline. This still touches only the consumer context.
      const HRESULT result = consumerContext->GetData(
          consumerEvent.Get(), &complete, sizeof(complete), 0);
      if (result == S_OK && complete) return S_OK;
      if (FAILED(result)) {
        state.faulted = true;
        return result;
      }
      if (GetTickCount64() - started >= timeoutMs) return timeoutResult();
      Sleep(1);
    }
  }

  HRESULT shutdown(DWORD timeoutMs) noexcept {
    if (!onOwner()) return E_ACCESSDENIED;
    if (timeoutMs == INFINITE) return E_INVALIDARG;
    if (!initialized) return S_OK;
    if (state.faulted) return E_FAIL;
    if (state.pending()) {
      const HRESULT received = consume(timeoutMs);
      if (received != S_OK) return received == WAIT_TIMEOUT ? E_PENDING : received;
    }
    const HRESULT drained = drainConsumer(timeoutMs);
    if (drained != S_OK) return drained;
    clearResources();
    state.pendingOwner = nullptr;
    pendingTexture.Reset();
    consumerDevice1.Reset();
    consumerContext.Reset();
    producerContext.Reset();
    consumer.Reset();
    producer.Reset();
    producerExecutor = nullptr;
    initialized = false;
    return S_OK;
  }

  std::thread::id owner;
  ComPtr<ID3D11Device> producer;
  ComPtr<ID3D11Device> consumer;
  ComPtr<ID3D11DeviceContext> producerContext;
  ComPtr<ID3D11DeviceContext> consumerContext;
  ComPtr<ID3D11Device1> consumerDevice1;
  ImmediateExecutor* producerExecutor = nullptr;
  bool initialized = false;
  SharedTextureTransferState state;
  ComPtr<ID3D11Texture2D> sharedProducer;
  ComPtr<ID3D11Texture2D> sharedConsumer;
  ComPtr<ID3D11Texture2D> pendingTexture;
  ComPtr<IDXGIKeyedMutex> producerMutex;
  ComPtr<IDXGIKeyedMutex> consumerMutex;
  ComPtr<ID3D11Query> consumerEvent;
  UINT sourceWidth = 0, sourceHeight = 0;
  PixelFamily sourceFamily = PixelFamily::RGBA8;
};

struct SharedTextureTransfer::Impl final {
  const std::thread::id owner = std::this_thread::get_id();
  std::shared_ptr<Transport> transport;
  ComPtr<ID3D11Texture2D> privateTexture;
  Output outputMode = Output::PrivateCopy;

  bool onOwner() const noexcept { return owner == std::this_thread::get_id(); }

  HRESULT prepareTexture(const D3D11_TEXTURE2D_DESC& source,
                         const FormatChoice& choice, DWORD timeoutMs) noexcept {
    if (privateTexture) {
      D3D11_TEXTURE2D_DESC old{};
      privateTexture->GetDesc(&old);
      if (old.Width == source.Width && old.Height == source.Height &&
          old.Format == choice.privateFormat) return S_OK;
    }
    D3D11_TEXTURE2D_DESC description = source;
    description.Format = choice.privateFormat;
    description.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    description.MiscFlags = 0;
    ComPtr<ID3D11Texture2D> next;
    const HRESULT result = transport->consumer->CreateTexture2D(&description, nullptr, &next);
    if (result != S_OK || !next) return result == S_OK ? E_FAIL : result;
    // The transport's event covers commands from both capture slots, including
    // stereo reads of the private texture being replaced.
    if (privateTexture) {
      const HRESULT drained = transport->drainConsumer(timeoutMs);
      if (drained != S_OK) return drained;
    }
    privateTexture = std::move(next);
    return S_OK;
  }
};

SharedTextureTransfer::SharedTextureTransfer() : impl_(new Impl()) {}

SharedTextureTransfer::~SharedTextureTransfer() {
  if (impl_ && impl_->transport) std::terminate();
}

HRESULT SharedTextureTransfer::initialize(ID3D11Device* producer,
                                          ID3D11Device* consumer,
                                          ImmediateExecutor* producerExecutor,
                                          Output outputMode) noexcept {
  if (!impl_ || !impl_->onOwner()) return E_ACCESSDENIED;
  if (impl_->transport) return E_INVALIDARG;
  try {
    auto transport = std::make_shared<Transport>();
    const HRESULT result = transport->validateInitialize(producer, consumer, producerExecutor);
    if (result == S_OK) {
      impl_->transport = std::move(transport);
      impl_->outputMode = outputMode;
    }
    return result;
  } catch (...) {
    return E_FAIL;
  }
}

HRESULT SharedTextureTransfer::initializeShared(SharedTextureTransfer& other) noexcept {
  if (!impl_ || !impl_->onOwner() || !other.impl_ || !other.impl_->onOwner())
    return E_ACCESSDENIED;
  if (impl_->transport || !other.impl_->transport ||
      other.impl_->outputMode != Output::PrivateCopy) return E_INVALIDARG;
  if (!other.impl_->transport->state.ready()) return E_PENDING;
  impl_->transport = other.impl_->transport;
  impl_->outputMode = Output::PrivateCopy;
  return S_OK;
}

bool SharedTextureTransfer::canExchangeBuffers(const SharedTextureTransfer& other) const noexcept {
  return this != &other && impl_ && other.impl_ && impl_->onOwner() && other.impl_->onOwner() &&
      impl_->transport && other.impl_->transport &&
      impl_->outputMode == Output::PrivateCopy && other.impl_->outputMode == Output::PrivateCopy &&
      impl_->transport->state.canExchange(other.impl_->transport->state);
}

bool SharedTextureTransfer::exchangeBuffers(SharedTextureTransfer& other) noexcept {
  if (!canExchangeBuffers(other)) return false;
  std::swap(impl_->privateTexture, other.impl_->privateTexture);
  return true;
}

HRESULT SharedTextureTransfer::copy(ID3D11Texture2D* source,
                                    ID3D11Texture2D*& output,
                                    DWORD timeoutMs, GpuWorkObserver* observer,
                                    unsigned phase) noexcept {
  output = nullptr;
  const HRESULT queued=enqueue(source,timeoutMs);
  return queued==S_OK ? receive(output,timeoutMs,observer,phase) : queued;
}

HRESULT SharedTextureTransfer::enqueue(ID3D11Texture2D* source, DWORD timeoutMs,
                                       TransferWallTimes* times,
                                       ProducerGpuTiming* producerTiming) noexcept {
  if (!impl_ || !impl_->onOwner()) return E_ACCESSDENIED;
  if (timeoutMs == INFINITE) return E_INVALIDARG;
  if (!impl_->transport || impl_->transport->state.faulted) return E_FAIL;
  auto& transport = *impl_->transport;
  try {
    if (transport.state.pending()) return E_PENDING;
    if (!source) return E_INVALIDARG;
    D3D11_TEXTURE2D_DESC sourceDescription{};
    source->GetDesc(&sourceDescription);
    FormatChoice choice{};
    if (!validSource(sourceDescription) || !formatChoice(sourceDescription.Format, choice))
      return E_INVALIDARG;
    // Direct sampling needs both linear and sRGB views of the same bits.
    // Copy-only callers retain their existing shared-format requirements.
    if (impl_->outputMode == Output::SharedSurface) choice.shared = choice.privateFormat;
    ComPtr<ID3D11Device> sourceDevice;
    source->GetDevice(&sourceDevice);
    if (!sameDevice(sourceDevice.Get(), transport.producer.Get())) return E_INVALIDARG;
    const HRESULT resources = transport.createResources(sourceDescription, choice, timeoutMs);
    if (resources != S_OK) return resources;
    if (impl_->outputMode == Output::PrivateCopy) {
      const HRESULT prepared = impl_->prepareTexture(sourceDescription, choice, timeoutMs);
      if (prepared != S_OK) return prepared;
    }
    return transport.producerCopy(source, timeoutMs, times, producerTiming,
                                  impl_.get(), impl_->privateTexture.Get());
  } catch (...) {
    transport.state.faulted = true;
    return E_FAIL;
  }
}

HRESULT SharedTextureTransfer::receive(ID3D11Texture2D*& output,
                                       DWORD timeoutMs, GpuWorkObserver* observer,
                                       unsigned phase, TransferWallTimes* times) noexcept {
  output = nullptr;
  if (!impl_ || !impl_->onOwner()) return E_ACCESSDENIED;
  if (timeoutMs == INFINITE) return E_INVALIDARG;
  if (!impl_->transport || impl_->transport->state.faulted) return E_FAIL;
  auto& transport = *impl_->transport;
  if (!transport.state.pendingFor(impl_.get())) return E_UNEXPECTED;
  try {
    const bool direct = impl_->outputMode == Output::SharedSurface;
    const HRESULT result = direct ? transport.acquireConsumer(timeoutMs, times)
                                  : transport.consume(timeoutMs, observer, phase, times);
    if (result == S_OK) output = direct ? transport.sharedConsumer.Get() : impl_->privateTexture.Get();
    return result;
  } catch (...) {
    transport.state.faulted = true;
    return E_FAIL;
  }
}

HRESULT SharedTextureTransfer::releaseShared(TransferWallTimes* times) noexcept {
  if (!impl_ || !impl_->onOwner()) return E_ACCESSDENIED;
  if (!impl_->transport || impl_->outputMode != Output::SharedSurface) return E_INVALIDARG;
  auto& transport = *impl_->transport;
  if (transport.state.pending() && !transport.state.pendingFor(impl_.get())) return E_PENDING;
  return transport.releaseConsumer(times);
}

HRESULT SharedTextureTransfer::discard(DWORD timeoutMs) noexcept {
  if (!impl_ || !impl_->onOwner()) return E_ACCESSDENIED;
  if (timeoutMs == INFINITE) return E_INVALIDARG;
  if (!impl_->transport) return E_FAIL;
  auto& transport = *impl_->transport;
  if (transport.state.faulted) return E_FAIL;
  if (!transport.state.pending()) return S_OK;
  if (!transport.state.pendingFor(impl_.get())) return E_PENDING;
  return transport.consume(timeoutMs);
}

HRESULT SharedTextureTransfer::shutdown(DWORD timeoutMs) noexcept {
  if (!impl_ || !impl_->onOwner()) return E_ACCESSDENIED;
  if (timeoutMs == INFINITE) return E_INVALIDARG;
  if (!impl_->transport) return S_OK;
  auto& transport = *impl_->transport;
  try {
    if (transport.state.faulted) return E_FAIL;
    if (transport.state.pending()) {
      if (!transport.state.pendingFor(impl_.get())) return E_PENDING;
      const HRESULT received = transport.consume(timeoutMs);
      if (received != S_OK) return received == WAIT_TIMEOUT ? E_PENDING : received;
    }
    // All private outputs use this consumer context. Even an empty slot must
    // retire outstanding reads before detaching; the last slot owns teardown.
    const HRESULT drained = impl_->transport.use_count() == 1
        ? transport.shutdown(timeoutMs) : transport.drainConsumer(timeoutMs);
    if (drained != S_OK) return drained;
    impl_->privateTexture.Reset();
    impl_->transport.reset();
    return S_OK;
  } catch (...) {
    transport.state.faulted = true;
    return E_FAIL;
  }
}

bool SharedTextureTransfer::ready() const noexcept {
  return impl_ && impl_->onOwner() && impl_->transport && impl_->transport->state.ready();
}

bool SharedTextureTransfer::pending() const noexcept {
  return impl_ && impl_->onOwner() && impl_->transport &&
      impl_->transport->state.pendingFor(impl_.get());
}

bool SharedTextureTransfer::faulted() const noexcept {
  return impl_ && impl_->onOwner() && impl_->transport && impl_->transport->state.faulted;
}

}  // namespace edvr::openxr
