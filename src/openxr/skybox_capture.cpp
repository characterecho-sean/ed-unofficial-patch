#include "skybox_capture.h"
#include "shared_texture_transfer.h"

#include <exception>
#include <new>
#include <thread>
#include <utility>

using Microsoft::WRL::ComPtr;

namespace edvr::openxr {
namespace {

bool IsSupportedFormat(DXGI_FORMAT format) {
  return format == DXGI_FORMAT_R8G8B8A8_TYPELESS ||
         format == DXGI_FORMAT_R8G8B8A8_UNORM ||
         format == DXGI_FORMAT_R8G8B8A8_UNORM_SRGB ||
         format == DXGI_FORMAT_B8G8R8A8_TYPELESS ||
         format == DXGI_FORMAT_B8G8R8A8_UNORM ||
         format == DXGI_FORMAT_B8G8R8A8_UNORM_SRGB;
}

DXGI_FORMAT TypelessFamily(DXGI_FORMAT format) {
  if (format == DXGI_FORMAT_R8G8B8A8_TYPELESS ||
      format == DXGI_FORMAT_R8G8B8A8_UNORM ||
      format == DXGI_FORMAT_R8G8B8A8_UNORM_SRGB) {
    return DXGI_FORMAT_R8G8B8A8_TYPELESS;
  }
  return DXGI_FORMAT_B8G8R8A8_TYPELESS;
}

bool SameDevice(ID3D11Device* expected, ID3D11Texture2D* source) {
  if (!expected || !source) return false;

  ComPtr<ID3D11Device> owner;
  source->GetDevice(&owner);
  ComPtr<IUnknown> expectedIdentity;
  ComPtr<IUnknown> ownerIdentity;
  return owner &&
         SUCCEEDED(expected->QueryInterface(IID_PPV_ARGS(&expectedIdentity))) &&
         SUCCEEDED(owner->QueryInterface(IID_PPV_ARGS(&ownerIdentity))) &&
         expectedIdentity.Get() == ownerIdentity.Get();
}

}  // namespace

SkyboxCapture::SkyboxCapture() = default;
SkyboxCapture::~SkyboxCapture() {
  if (sharedInitialized_) std::terminate();
  shutdown();
}

HRESULT SkyboxCapture::initialize(ID3D11Device* device) {
  if (sharedInitialized_) return E_PENDING;
  shutdown();
  if (!device) return E_INVALIDARG;
  if (FAILED(device->GetDeviceRemovedReason())) return DXGI_ERROR_DEVICE_REMOVED;

  device_ = device;
  device_->GetImmediateContext(&context_);
  if (!context_) {
    shutdown();
    return E_FAIL;
  }
  initialized_ = true;
  return S_OK;
}

HRESULT SkyboxCapture::initializeShared(ID3D11Device* producer,
                                        ID3D11Device* consumer,
                                        ImmediateExecutor* producerExecutor) {
  if (sharedInitialized_) return E_PENDING;
  if (initialized_) shutdown();
  if (!producer || !consumer || !producerExecutor) return E_INVALIDARG;
  try {
    auto first = std::make_unique<SharedTextureTransfer>();
    const HRESULT validated = first->initialize(producer, consumer, producerExecutor);
    if (validated != S_OK) return validated;
    resources_.bank(0)[0] = std::move(first);
    sharedProducer_ = producer;
    sharedConsumer_ = consumer;
    sharedExecutor_ = producerExecutor;
    sharedOwner_ = std::this_thread::get_id();
    sharedInitialized_ = true;
    return S_OK;
  } catch (...) {
    sharedProducer_.Reset();
    sharedConsumer_.Reset();
    sharedExecutor_ = nullptr;
    sharedOwner_ = {};
    return E_OUTOFMEMORY;
  }
}

void SkyboxCapture::clear() {
  resources_.clear();
}

void SkyboxCapture::shutdown() {
  if (sharedInitialized_) std::terminate();
  clear();
  context_.Reset();
  device_.Reset();
  initialized_ = false;
}

HRESULT SkyboxCapture::shutdownShared(DWORD timeoutMs) {
  if (!sharedInitialized_) return S_OK;
  if (sharedOwner_ != std::this_thread::get_id()) return E_ACCESSDENIED;
  if (timeoutMs == INFINITE) return E_INVALIDARG;
  HRESULT result = S_OK;
  for (unsigned bank = 0; bank < 2; ++bank) {
    for (auto& transfer : resources_.bank(bank)) {
      if (!transfer) continue;
      const HRESULT current = transfer->shutdown(timeoutMs);
      if (current != S_OK && result == S_OK) result = current;
    }
  }
  if (result != S_OK) return result;
  clear();
  for (unsigned bank = 0; bank < 2; ++bank) {
    for (auto& transfer : resources_.bank(bank)) transfer.reset();
  }
  sharedProducer_.Reset();
  sharedConsumer_.Reset();
  sharedExecutor_ = nullptr;
  sharedOwner_ = {};
  sharedInitialized_ = false;
  return S_OK;
}

vr::EVRCompositorError SkyboxCapture::setShared(const vr::Texture_t* textures,
                                                uint32_t count) {
  if (!sharedInitialized_ || sharedOwner_ != std::this_thread::get_id() ||
      !sharedProducer_ || !sharedConsumer_ || !sharedExecutor_ ||
      !textures || count != 6)
    return vr::VRCompositorError_InvalidTexture;
  if (FAILED(sharedProducer_->GetDeviceRemovedReason()))
    return vr::VRCompositorError_InvalidTexture;

  ComPtr<ID3D11Texture2D> sources[6];
  D3D11_TEXTURE2D_DESC descriptions[6]{};
  for (unsigned face = 0; face < 6; ++face) {
    const vr::Texture_t& texture = textures[face];
    if (!texture.handle || texture.eType != vr::API_DirectX ||
        texture.eColorSpace < vr::ColorSpace_Auto ||
        texture.eColorSpace > vr::ColorSpace_Linear)
      return vr::VRCompositorError_InvalidTexture;
    if (FAILED(static_cast<IUnknown*>(texture.handle)->QueryInterface(
            IID_PPV_ARGS(&sources[face]))))
      return vr::VRCompositorError_InvalidTexture;
    if (!SameDevice(sharedProducer_.Get(), sources[face].Get()))
      return vr::VRCompositorError_TextureIsOnWrongDevice;
    sources[face]->GetDesc(&descriptions[face]);
    const D3D11_TEXTURE2D_DESC& desc = descriptions[face];
    if (!desc.Width || !desc.Height || desc.ArraySize != 1 ||
        desc.MipLevels != 1 || desc.SampleDesc.Count != 1 ||
        desc.SampleDesc.Quality != 0 || desc.Usage != D3D11_USAGE_DEFAULT ||
        desc.CPUAccessFlags != 0)
      return vr::VRCompositorError_InvalidTexture;
    if (!IsSupportedFormat(desc.Format))
      return vr::VRCompositorError_TextureUsesUnsupportedFormat;
  }

  const unsigned inactive = resources_.inactiveBank();
  auto& bank = resources_.bank(inactive);
  ComPtr<ID3D11Texture2D> outputs[6];
  try {
    for (unsigned face = 0; face < 6; ++face) {
      auto& transfer = bank[face];
      if (!transfer) transfer = std::make_unique<SharedTextureTransfer>();
      if (!transfer->ready() && !transfer->pending() && !transfer->faulted()) {
        const HRESULT initialized = transfer->initialize(
            sharedProducer_.Get(), sharedConsumer_.Get(), sharedExecutor_);
        if (initialized != S_OK) return vr::VRCompositorError_InvalidTexture;
      }
      if (transfer->pending()) {
        ID3D11Texture2D* pendingOutput = nullptr;
        if (transfer->receive(pendingOutput) != S_OK)
          return vr::VRCompositorError_InvalidTexture;
      }
      if (transfer->faulted()) return vr::VRCompositorError_InvalidTexture;
      ID3D11Texture2D* output = nullptr;
      if (transfer->copy(sources[face].Get(), output) != S_OK || !output)
        return vr::VRCompositorError_InvalidTexture;
      outputs[face] = output;
    }
  } catch (...) {
    return vr::VRCompositorError_InvalidTexture;
  }

  // Only this final fixed-size commit changes the published all-six set.
  Resources::Snapshot next{};
  for (unsigned face = 0; face < 6; ++face) {
    next[face].copy = std::move(outputs[face]);
    next[face].color = textures[face].eColorSpace;
  }
  resources_.commit(std::move(next), int(inactive));
  return vr::VRCompositorError_None;
}

vr::EVRCompositorError SkyboxCapture::set(const vr::Texture_t* textures,
                                          uint32_t count) {
  if (sharedInitialized_) return setShared(textures, count);
  if (!initialized_ || !device_ || !context_ || !textures || count != 6) {
    return vr::VRCompositorError_InvalidTexture;
  }
  if (FAILED(device_->GetDeviceRemovedReason())) {
    return vr::VRCompositorError_InvalidTexture;
  }

  ComPtr<ID3D11Texture2D> sources[6];
  D3D11_TEXTURE2D_DESC descriptions[6]{};
  ComPtr<ID3D11Texture2D> fresh[6];

  // Validate every face before changing any device or published state.
  for (unsigned face = 0; face < 6; ++face) {
    const vr::Texture_t& texture = textures[face];
    if (!texture.handle || texture.eType != vr::API_DirectX ||
        texture.eColorSpace < vr::ColorSpace_Auto ||
        texture.eColorSpace > vr::ColorSpace_Linear) {
      return vr::VRCompositorError_InvalidTexture;
    }

    HRESULT query = static_cast<IUnknown*>(texture.handle)->QueryInterface(
        IID_PPV_ARGS(&sources[face]));
    if (FAILED(query)) return vr::VRCompositorError_InvalidTexture;
    if (!SameDevice(device_.Get(), sources[face].Get())) {
      return vr::VRCompositorError_TextureIsOnWrongDevice;
    }

    sources[face]->GetDesc(&descriptions[face]);
    const D3D11_TEXTURE2D_DESC& desc = descriptions[face];
    if (!desc.Width || !desc.Height || desc.ArraySize != 1 ||
        desc.MipLevels != 1 || desc.SampleDesc.Count != 1 ||
        desc.SampleDesc.Quality != 0) {
      return vr::VRCompositorError_InvalidTexture;
    }
    if (!IsSupportedFormat(desc.Format)) {
      return vr::VRCompositorError_TextureUsesUnsupportedFormat;
    }
  }

  // Allocate all six private textures before enqueuing any copy.
  for (unsigned face = 0; face < 6; ++face) {
    D3D11_TEXTURE2D_DESC desc = descriptions[face];
    desc.Format = TypelessFamily(desc.Format);
    desc.Usage = D3D11_USAGE_DEFAULT;
    desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    desc.CPUAccessFlags = 0;
    desc.MiscFlags = 0;
    if (FAILED(device_->CreateTexture2D(&desc, nullptr, &fresh[face]))) {
      return vr::VRCompositorError_InvalidTexture;
    }
  }

  for (unsigned face = 0; face < 6; ++face) {
    context_->CopyResource(fresh[face].Get(), sources[face].Get());
  }
  context_->Flush();
  if (FAILED(device_->GetDeviceRemovedReason())) {
    return vr::VRCompositorError_InvalidTexture;
  }

  Resources::Snapshot next{};
  for (unsigned face = 0; face < 6; ++face) {
    next[face].copy = std::move(fresh[face]);
    next[face].color = textures[face].eColorSpace;
  }
  resources_.commit(std::move(next));
  return vr::VRCompositorError_None;
}

ID3D11Texture2D* SkyboxCapture::texture(unsigned face) const {
  return face < 6 && resources_.ready()
             ? resources_.face(face).copy.Get()
             : nullptr;
}

vr::EColorSpace SkyboxCapture::colorSpace(unsigned face) const {
  return face < 6 && resources_.ready()
             ? resources_.face(face).color
             : vr::ColorSpace_Auto;
}

HRESULT SkyboxCapture::shaderView(unsigned face, ID3D11ShaderResourceView** output) const {
  if (!output) return E_POINTER;
  *output = nullptr;
  if (sharedInitialized_ && sharedOwner_ != std::this_thread::get_id()) return E_ACCESSDENIED;
  if (!texture(face)) return E_INVALIDARG;
  HRESULT result = S_OK;
  const auto view = resources_.shaderView(face, [&](const auto& copy, vr::EColorSpace color) {
    ComPtr<ID3D11ShaderResourceView> created;
    D3D11_TEXTURE2D_DESC td{};
    copy->GetDesc(&td);
    const bool gamma = color != vr::ColorSpace_Linear;
    D3D11_SHADER_RESOURCE_VIEW_DESC sd{};
    if (td.Format == DXGI_FORMAT_R8G8B8A8_TYPELESS)
      sd.Format = gamma ? DXGI_FORMAT_R8G8B8A8_UNORM_SRGB : DXGI_FORMAT_R8G8B8A8_UNORM;
    else if (td.Format == DXGI_FORMAT_B8G8R8A8_TYPELESS)
      sd.Format = gamma ? DXGI_FORMAT_B8G8R8A8_UNORM_SRGB : DXGI_FORMAT_B8G8R8A8_UNORM;
    else {
      result = E_INVALIDARG;
      return created;
    }
    sd.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
    sd.Texture2D.MipLevels = 1;
    ComPtr<ID3D11Device> device;
    copy->GetDevice(&device);
    result = device->CreateShaderResourceView(copy.Get(), &sd, &created);
    if (FAILED(result)) created.Reset();
    return created;
  });
  if (FAILED(result)) return result;
  return view ? view.CopyTo(output) : E_FAIL;
}

}  // namespace edvr::openxr
