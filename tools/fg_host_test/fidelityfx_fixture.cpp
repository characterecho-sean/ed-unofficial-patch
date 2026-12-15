#include "fidelityfx_fixture.h"

#include <windows.h>
#include <d3d12.h>
#include <dxgi1_6.h>

#pragma warning(push, 0)
#include <FidelityFX/framegeneration/include/ffx_framegeneration.h>
#include <FidelityFX/framegeneration/include/dx12/ffx_api_framegeneration_dx12.h>
#pragma warning(pop)

#include <cstring>
#include <new>
#include <wrl/client.h>

namespace {
struct Context {
    ffxCreateContextDescHeader* create = nullptr;
    bool fg = false;
    uint64_t id = 17;
    uint64_t configuredFrame = 0;
    uint64_t preparedFrames[4]{};
    uint32_t preparedCount = 0;
    FfxApiFrameGenerationDispatchFunc callback = nullptr;
    void* user = nullptr;
};
Context* active = nullptr;
FfxFixtureReceipt receipt;
FfxFixtureFault fault = FfxFixtureFault::None;
ffxDispatchDescFrameGeneration deferred{};
bool pending = false;
HANDLE worker = nullptr;
FfxApiFrameGenerationDispatchFunc workerCallback = nullptr;
void* workerUser = nullptr;
DWORD WINAPI generateOnWorker(void*) { return workerCallback(&deferred, workerUser); }

ffxReturnCode_t finishWorker() {
    if (!worker) return FFX_API_RETURN_OK;
    if (WaitForSingleObject(worker, 5000) != WAIT_OBJECT_0) return FFX_API_RETURN_ERROR;
    DWORD result = FFX_API_RETURN_ERROR;
    GetExitCodeThread(worker, &result);
    CloseHandle(worker);
    worker = nullptr;
    return result;
}
}

extern "C" __declspec(dllexport) void ffxFixtureFault(FfxFixtureFault value) { fault = value; }
extern "C" __declspec(dllexport) void ffxFixtureReceipt(FfxFixtureReceipt* out) { *out = receipt; }
extern "C" __declspec(dllexport) ffxReturnCode_t ffxFixtureGenerate(ffxDispatchDescFrameGeneration* params) {
    return active && active->callback ? active->callback(params, active->user) : FFX_API_RETURN_ERROR;
}
// Catch access violations only for deliberately malformed callback inputs, so
// a missing guard becomes a named failing assertion rather than a rig crash.
extern "C" __declspec(dllexport) ffxReturnCode_t ffxFixtureInvalidGenerate(
    ffxDispatchDescFrameGeneration* params, uint32_t invalid) {
    if (!active || !active->callback) return FFX_API_RETURN_ERROR;
    __try {
        if (invalid == 0) return active->callback(params, nullptr);
        if (invalid == 1) return active->callback(nullptr, active->user);
        auto missingList = *params;
        missingList.commandList = nullptr;
        return active->callback(&missingList, active->user);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return FFX_API_RETURN_ERROR;
    }
}
extern "C" __declspec(dllexport) void ffxFixtureDefer(ffxDispatchDescFrameGeneration* params) {
    deferred = *params;
    pending = true;
}
extern "C" __declspec(dllexport) ffxReturnCode_t ffxFixtureFinish() { return finishWorker(); }

extern "C" ffxReturnCode_t ffxCreateContext(ffxContext* out, ffxCreateContextDescHeader* desc, const ffxAllocationCallbacks*) {
    ++receipt.creates;
    *out = nullptr;
    if (fault == FfxFixtureFault::Create) return FFX_API_RETURN_ERROR;
    auto* context = new (std::nothrow) Context;
    if (!context) return FFX_API_RETURN_ERROR_MEMORY;
    context->create = desc;
    context->fg = desc->type == FFX_API_CREATE_CONTEXT_DESC_TYPE_FRAMEGENERATION;
    for (auto* next = desc; next; next = next->pNext)
        if (next->type == FFX_API_DESC_TYPE_OVERRIDE_VERSION)
            context->id = reinterpret_cast<ffxOverrideVersion*>(next)->versionId;
    if (desc->type == FFX_API_CREATE_CONTEXT_DESC_TYPE_FRAMEGENERATIONSWAPCHAIN_FOR_HWND_DX12) {
        auto* swap = reinterpret_cast<ffxCreateContextDescFrameGenerationSwapChainForHwndDX12*>(desc);
        Microsoft::WRL::ComPtr<IDXGIFactory2> factory;
        Microsoft::WRL::ComPtr<IDXGISwapChain1> chain;
        const HRESULT hr = swap->dxgiFactory->QueryInterface(IID_PPV_ARGS(factory.GetAddressOf()));
        if (FAILED(hr) || FAILED(factory->CreateSwapChainForHwnd(swap->gameQueue, swap->hwnd, swap->desc,
            nullptr, nullptr, chain.GetAddressOf())) || FAILED(chain->QueryInterface(IID_PPV_ARGS(swap->swapchain)))) {
            delete context;
            return FFX_API_RETURN_ERROR;
        }
    }
    *out = context;
    ++receipt.liveContexts;
    return FFX_API_RETURN_OK;
}

extern "C" ffxReturnCode_t ffxDestroyContext(ffxContext* value, const ffxAllocationCallbacks*) {
    ++receipt.destroys;
    if (fault == FfxFixtureFault::Destroy) return FFX_API_RETURN_ERROR;
    auto* context = static_cast<Context*>(*value);
    if (!context) return FFX_API_RETURN_ERROR_PARAMETER;
    if (context == active) active = nullptr;
    delete context;
    *value = nullptr;
    --receipt.liveContexts;
    return FFX_API_RETURN_OK;
}

extern "C" ffxReturnCode_t ffxQuery(ffxContext* value, ffxQueryDescHeader* desc) {
    if (desc->type == FFX_API_QUERY_DESC_TYPE_GET_VERSIONS) {
        auto* query = reinterpret_cast<ffxQueryDescGetVersions*>(desc);
        if (fault == FfxFixtureFault::NoProvider) { *query->outputCount = 0; return FFX_API_RETURN_OK; }
        if (query->versionIds) query->versionIds[0] = 17;
        if (query->versionNames) query->versionNames[0] = "boundary fixture";
        *query->outputCount = 1;
        return FFX_API_RETURN_OK;
    }
    if (value && *value && desc->type == FFX_API_QUERY_DESC_TYPE_GET_PROVIDER_VERSION) {
        auto* query = reinterpret_cast<ffxQueryGetProviderVersion*>(desc);
        query->versionId = static_cast<Context*>(*value)->id;
        query->versionName = "boundary fixture";
        return FFX_API_RETURN_OK;
    }
    return FFX_API_RETURN_ERROR_UNKNOWN_DESCTYPE;
}

extern "C" ffxReturnCode_t ffxConfigure(ffxContext* value, const ffxConfigureDescHeader* desc) {
    ++receipt.configures;
    if (fault == FfxFixtureFault::Configure) return FFX_API_RETURN_ERROR;
    if (desc->type == FFX_API_CONFIGURE_DESC_TYPE_FRAMEGENERATION) {
        auto* config = reinterpret_cast<const ffxConfigureDescFrameGeneration*>(desc);
        auto* context = static_cast<Context*>(*value);
        context->configuredFrame = config->frameID;
        context->callback = config->frameGenerationCallback;
        context->user = config->frameGenerationCallbackUserContext;
        active = context;
        receipt.enabled = config->frameGenerationEnabled;
        receipt.frameId = static_cast<uint32_t>(config->frameID);
        receipt.hudless = config->HUDLessColor.resource;
        // Read creation pointees again after MakeContext has returned.
        const auto* create = reinterpret_cast<const ffxCreateContextDescFrameGeneration*>(context->create);
        receipt.width = create->displaySize.width;
        receipt.height = create->displaySize.height;
        return FFX_API_RETURN_OK;
    }
    if (desc->type == FFX_API_CONFIGURE_DESC_TYPE_FRAMEGENERATIONSWAPCHAIN_REGISTERUIRESOURCE_DX12)
        ++receipt.uiRegistrations;
    return FFX_API_RETURN_OK;
}

extern "C" ffxReturnCode_t ffxDispatch(ffxContext* value, const ffxDispatchDescHeader* desc) {
    if (desc->type == FFX_API_DISPATCH_DESC_TYPE_FRAMEGENERATIONSWAPCHAIN_WAIT_FOR_PRESENTS_DX12) {
        ++receipt.waits;
        if (pending) {
            pending = false;
            workerCallback = active->callback;
            workerUser = active->user;
            if (!workerCallback) return FFX_API_RETURN_ERROR;
            worker = CreateThread(nullptr, 0, &generateOnWorker, nullptr, 0, nullptr);
            if (!worker) return FFX_API_RETURN_ERROR;
        }
        return finishWorker();
    }
    auto* context = static_cast<Context*>(*value);
    if (desc->type == FFX_API_DISPATCH_DESC_TYPE_FRAMEGENERATION_PREPARE_V2) {
        if (fault == FfxFixtureFault::Prepare) return FFX_API_RETURN_ERROR;
        const auto* prepare = reinterpret_cast<const ffxDispatchDescFrameGenerationPrepareV2*>(desc);
        if (context->configuredFrame != prepare->frameID) ++receipt.orderErrors;
        context->preparedFrames[context->preparedCount % 4] = prepare->frameID;
        ++context->preparedCount;
        ++receipt.prepares;
        receipt.nearPlane = prepare->cameraNear; receipt.farPlane = prepare->cameraFar;
        receipt.fov = prepare->cameraFovAngleVertical; receipt.meters = prepare->viewSpaceToMetersFactor;
        receipt.frameMs = prepare->frameTimeDelta; receipt.reset = prepare->reset;
        receipt.jitterX = prepare->jitterOffset.x; receipt.jitterY = prepare->jitterOffset.y;
        receipt.motionX = prepare->motionVectorScale.x; receipt.motionY = prepare->motionVectorScale.y;
        std::memcpy(receipt.position, prepare->cameraPosition, sizeof(receipt.position));
        std::memcpy(receipt.right, prepare->cameraRight, sizeof(receipt.right));
        std::memcpy(receipt.up, prepare->cameraUp, sizeof(receipt.up));
        std::memcpy(receipt.forward, prepare->cameraForward, sizeof(receipt.forward));
        return FFX_API_RETURN_OK;
    }
    if (desc->type == FFX_API_DISPATCH_DESC_TYPE_FRAMEGENERATION) {
        if (fault == FfxFixtureFault::Generate) return FFX_API_RETURN_ERROR;
        const auto* generate = reinterpret_cast<const ffxDispatchDescFrameGeneration*>(desc);
        bool prepared = false;
        const uint32_t entries = context->preparedCount < 4 ? context->preparedCount : 4;
        for (uint32_t i = 0; i < entries; ++i) {
            if (context->preparedFrames[i] == generate->frameID) {
                prepared = true;
                break;
            }
        }
        if (!prepared || generate->numGeneratedFrames != 1) ++receipt.orderErrors;
        ++receipt.generates;
        receipt.presentColor = generate->presentColor.resource;
        return FFX_API_RETURN_OK;
    }
    return FFX_API_RETURN_ERROR_UNKNOWN_DESCTYPE;
}
