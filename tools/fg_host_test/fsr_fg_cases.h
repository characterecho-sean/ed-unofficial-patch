// Included inside the host rig's namespace, after its check helper.

void testFsrCamera() {
    float rows[6][4] = {{2, 0, 0, 0}, {0, 1, 0, 0}, {0, 0, 0, 1},
                         {0, 0, .25f, 0}, {0, 0, 1, 0}, {12, -3, 40, 0}};
    const auto camera = fgCameraParameters(rows);
    check(camera.valid && camera.nearPlane == .25f && camera.farPlane == FLT_MAX &&
              std::abs(camera.verticalFov - 1.57079633f) < 1.e-6f && camera.viewSpaceToMeters == 1.f &&
              camera.position[0] == 12 && camera.position[1] == -3 && camera.position[2] == 40 &&
              camera.right[0] == 1 && camera.up[1] == 1 && camera.forward[2] == 1,
          "physical camera metadata carries the six-row origin, reversed infinite planes, FOV and metre units");
    rows[4][2] = -1;
    check(!fgCameraParameters(rows).valid, "an inconsistent direction receipt refuses AMD camera metadata");
    rows[4][2] = 1;
    rows[0][2] = .1f;
    check(!fgCameraParameters(rows).valid, "a non-infinite depth projection refuses AMD camera metadata");
    rows[0][2] = 0;
    rows[2][0] = .125f;
    check(!fgCameraParameters(rows).valid, "an off-centre unjittered projection refuses ambiguous AMD FOV metadata");
    rows[2][0] = 0;
    rows[5][0] = std::numeric_limits<float>::quiet_NaN();
    check(!fgCameraParameters(rows).valid, "a non-finite world position refuses AMD camera metadata");
}

// Each refusal names its check for the render-inputs log line; an accepted camera says "ok".
void testFsrCameraRefusalNames() {
    float rows[6][4] = {{2, 0, 0, 0}, {0, 1, 0, 0}, {0, 0, 0, 1},
                         {0, 0, .25f, 0}, {0, 0, 1, 0}, {12, -3, 40, 0}};
    const char* why = nullptr;
    check(fgCameraParameters(rows, &why).valid && why && std::strcmp(why, "ok") == 0, "an accepted camera names ok");
    rows[0][2] = .1f;
    check(!fgCameraParameters(rows, &why).valid && std::strcmp(why, "finite-depth-projection") == 0,
          "a finite-far camera names finite-depth-projection");
    rows[0][2] = 0;
    rows[2][0] = .125f;
    check(!fgCameraParameters(rows, &why).valid && std::strcmp(why, "off-centre") == 0, "an off-centre camera names off-centre");
    rows[2][0] = 0;
    rows[4][2] = -1;
    check(!fgCameraParameters(rows, &why).valid && std::strcmp(why, "skewed-or-direction-mismatch") == 0,
          "a direction receipt mismatch names skewed-or-direction-mismatch");
    rows[4][2] = 1;
    rows[5][0] = std::numeric_limits<float>::quiet_NaN();
    check(!fgCameraParameters(rows, &why).valid && std::strcmp(why, "non-finite-row") == 0,
          "a non-finite row names non-finite-row");
}

// fgRuntimeObject on fake COM objects: a 3DMigoto-style wrapper forwards QueryInterface(IUnknown) to the object it wraps.
struct __declspec(uuid("6b1f53ef-27bc-4789-8f4a-edc0de000001")) IFgFakeContext : IUnknown {};
struct FgFakeObject : IFgFakeContext {
    FgFakeObject* identityTarget = nullptr;   // a wrapper's runtime object; null: this object is its own identity
    bool answersInterface = true;             // false: QI for IFgFakeContext fails (an identity that cannot answer)
    ULONG refs = 1;
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** out) override {
        if (!out) return E_POINTER;
        *out = nullptr;
        if (riid == __uuidof(IUnknown)) {
            FgFakeObject* id = identityTarget ? identityTarget : this;
            id->AddRef();
            *out = static_cast<IUnknown*>(id);
            return S_OK;
        }
        if (riid == __uuidof(IFgFakeContext) && answersInterface) {
            AddRef();
            *out = static_cast<IFgFakeContext*>(this);
            return S_OK;
        }
        return E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return ++refs; }
    ULONG STDMETHODCALLTYPE Release() override { return --refs; }
};

void testRuntimeObjectBehindWrapper() {
    FgFakeObject runtime, wrapper;
    wrapper.identityTarget = &runtime;
    IFgFakeContext* found = fgRuntimeObject<IFgFakeContext>(&wrapper);
    check(found == &runtime, "a wrapper that forwards its identity yields the runtime's object");
    check(runtime.refs == 2 && wrapper.refs == 1, "the runtime object comes back with one reference and nothing leaks");
    if (found) found->Release();

    FgFakeObject plain;
    found = fgRuntimeObject<IFgFakeContext>(&plain);
    check(found == &plain && plain.refs == 2, "an unwrapped object yields itself with a reference");
    if (found) found->Release();

    FgFakeObject mute, muted;
    mute.answersInterface = false;
    muted.identityTarget = &mute;
    found = fgRuntimeObject<IFgFakeContext>(&muted);
    check(found == &muted && muted.refs == 2 && mute.refs == 1,
          "a wrapper whose identity cannot answer yields the wrapper, and the identity is released");
    if (found) found->Release();
    check(fgRuntimeObject<IFgFakeContext>(nullptr) == nullptr, "null yields null");
}

// Frame generation's frame time comes from the high-resolution counter, not the 15.6 ms tick clock that reads 0 ms on
// about one frame in three at 90 fps (the flight of 2026-12-13: 712 of 2516 tags refused as frame-time).
void testFrameTimeFromCounter() {
    const int64_t hz = 10000000;   // a 10 MHz counter, as Windows reports on most machines
    check(std::fabs(fgFrameTimeMs(1000000 + 111111, 1000000, hz, 0.f) - 11.1111f) < 1.e-3f,
          "an 11.1 ms frame whose tick-clock delta read 0 ms times at 11.1 ms");
    check(fgFrameTimeMs(1000000, 0, hz, 0.f) == 16.667f, "the first publication, with no tick delta either, times at 16.667 ms");
    check(fgFrameTimeMs(1000000, 0, hz, 15.f) == 15.f, "the first publication takes a positive tick delta");
    check(fgFrameTimeMs(1000000, 1000000, hz, 0.f) > 0.f, "a counter that did not advance still gives a positive frame time");
    check(fgFrameTimeMs(1000000 + 3 * hz, 1000000, hz, 16.f) == 16.f, "a gap over a second (a pause, a load) takes the fallback");
}

// Refused render-input tags say why: the host's own checks first, then the backend's.
void testRenderInputRefusalNames() {
    auto fsr = makeFsrFgBackend();
    check(!fsr->TagRenderInputs({}) && fsr->LastInputRefusal() && fsr->LastInputRefusal()[0],
          "an FSR backend that refuses render inputs names a reason");
    unsigned shutdowns = 0, attempts = 0;
    FgHost host(std::make_unique<Backend>(shutdowns, attempts, false), "fg-host-test", "");
    check(std::strcmp(host.LastInputRefusal(), "") == 0, "a host with no tags yet names no refusal");
    check(!host.TagRenderInputs({}) && std::strcmp(host.LastInputRefusal(), "no-presenter") == 0,
          "a host without a presenter names no-presenter");
}

void testFsrFailOpen() {
    char why[200]{};
    auto backend = makeFsrFgBackend();
    check(!backend->Prepare(nullptr, 8, 8, DXGI_FORMAT_R8G8B8A8_UNORM, why, sizeof(why)) &&
              backend->MaxGeneratedFrames() == 0 && !backend->SetGeneratedFrames(1),
          "an unavailable FSR device or SDK cannot advertise frame generation");
    check(!backend->TagRenderInputs({}) && !backend->TagPresentation({}).hudlessAccepted &&
              !backend->EndPresent(1, true).valid,
          "unavailable FSR refuses input tags and never invents a presented count");
    backend->Shutdown();
}

// Camera rows whose forward axis is turned `deg` about up from +z (fg_hud_motion.h cameraBasis reads columns 0, 1 and 3).
static void hudCameraRows(float deg, float rows[4][4]) {
    const float r = deg * 3.14159265f / 180.f;
    const float right[3] = {std::cos(r), 0.f, -std::sin(r)}, up[3] = {0.f, 1.f, 0.f}, forward[3] = {std::sin(r), 0.f, std::cos(r)};
    std::memset(rows, 0, sizeof(float) * 16);
    for (int i = 0; i < 3; ++i) {
        rows[i][0] = right[i];
        rows[i][1] = up[i];
        rows[i][3] = forward[i];
    }
    rows[3][3] = 1.f;
}

// Two frames with a still ship and a 5 degree view turn in it: FOLLOW at the default threshold, unless the backend cannot carry it.
static FgHudMotion hudAfterViewTurn(bool canFollow) {
    unsigned shutdowns = 0, attempts = 0;
    auto backend = std::make_unique<Backend>(shutdowns, attempts, false);
    backend->hudCanFollow_ = canFollow;
    FgHost host(std::move(backend), "fg-host-test", "");
    FgHudPose pose;
    pose.valid = true;
    const float still[4] = {0.f, 0.f, 0.f, 1.f};
    std::memcpy(pose.quatNow, still, sizeof(still));
    std::memcpy(pose.quatPrev, still, sizeof(still));
    FgHudMotion motion = FgHudMotion::Hold;
    for (float deg : {0.f, 5.f}) {
        FgCamera camera;
        hudCameraRows(deg, camera.rows);
        camera.valid = true;
        host.NoteCamera(camera);
        motion = host.HudDecision(pose, hudmotion::kDefaultThresholdDeg).motion;
        host.DropFrame("hud test");
    }
    return motion;
}

void testHudFollowByBackend() {
    check(hudAfterViewTurn(true) == FgHudMotion::Follow, "a view turn in the ship follows on a backend with a UI texture");
    check(hudAfterViewTurn(false) == FgHudMotion::Hold,
          "a backend that cannot carry FOLLOW holds the HUD through the same view turn");
    check(!makeFsrFgBackend()->HudCanFollow(),
          "FSR-FG finds the UI by comparing HUD-less and back buffer, so it never takes FOLLOW");
}

#if EDVR_HAVE_FSR4
void testFsrRuntimeBoundary() {
    using Microsoft::WRL::ComPtr;
    char why[240]{};
    FidelityFxApi api, otherClient;
    check(fidelityFxLoad(api, why, sizeof(why)) && fidelityFxLoad(otherClient, why, sizeof(why)) &&
              api.create == otherClient.create && api.dispatch == otherClient.dispatch,
          "SR and FG clients resolve the same pinned loader exports");
    if (!api.create) return;
    const HMODULE module = GetModuleHandleW(L"amd_fidelityfx_loader_dx12.dll");
    using SetFault = void (*)(FfxFixtureFault);
    using Receipt = void (*)(FfxFixtureReceipt*);
    using Generate = ffxReturnCode_t (*)(ffxDispatchDescFrameGeneration*);
    using InvalidGenerate = ffxReturnCode_t (*)(ffxDispatchDescFrameGeneration*, uint32_t);
    using Defer = void (*)(ffxDispatchDescFrameGeneration*);
    using Finish = ffxReturnCode_t (*)();
    SetFault fault = nullptr;
    Receipt receipt = nullptr;
    Generate generate = nullptr;
    InvalidGenerate invalidGenerate = nullptr;
    Defer defer = nullptr;
    Finish finish = nullptr;
    check(loadProc(module, "ffxFixtureFault", fault) && loadProc(module, "ffxFixtureReceipt", receipt) &&
              loadProc(module, "ffxFixtureGenerate", generate) && loadProc(module, "ffxFixtureDefer", defer) &&
              loadProc(module, "ffxFixtureFinish", finish) && loadProc(module, "ffxFixtureInvalidGenerate", invalidGenerate),
          "the isolated AMD boundary fixture is loaded");
    if (!fault || !receipt || !generate || !defer || !finish || !invalidGenerate) return;

    HMODULE dxgi = LoadLibraryExW(L"dxgi.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    HMODULE d12 = LoadLibraryExW(L"d3d12.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    using Factory = HRESULT (WINAPI*)(UINT, REFIID, void**);
    using Device = HRESULT (WINAPI*)(IUnknown*, D3D_FEATURE_LEVEL, REFIID, void**);
    Factory createFactory = nullptr;
    Device createDevice = nullptr;
    ComPtr<IDXGIFactory4> factory;
    ComPtr<IDXGIAdapter> adapter;
    ComPtr<ID3D12Device> device;
    const bool ready = loadProc(dxgi, "CreateDXGIFactory2", createFactory) &&
        loadProc(d12, "D3D12CreateDevice", createDevice) &&
        SUCCEEDED(createFactory(0, IID_PPV_ARGS(factory.GetAddressOf()))) &&
        SUCCEEDED(factory->EnumWarpAdapter(IID_PPV_ARGS(adapter.GetAddressOf()))) &&
        SUCCEEDED(createDevice(adapter.Get(), D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(device.GetAddressOf())));
    check(ready, "the AMD boundary rig has an isolated DX12 WARP device");
    if (!ready) return;

    fault(FfxFixtureFault::NoProvider);
    auto unavailable = makeFsrFgBackend();
    check(!unavailable->Prepare(device.Get(), 8, 8, DXGI_FORMAT_R8G8B8A8_UNORM, why, sizeof(why)) &&
              unavailable->MaxGeneratedFrames() == 0, "no runtime-offered provider keeps FSR unavailable");
    unavailable->Shutdown();
    fault(FfxFixtureFault::Create);
    check(!unavailable->Prepare(device.Get(), 8, 8, DXGI_FORMAT_R8G8B8A8_UNORM, why, sizeof(why)),
          "a refused runtime context keeps FSR unavailable");
    unavailable->Shutdown();
    fault(FfxFixtureFault::None);

    // A second feature client keeps an SR context while FG comes and goes.
    ffxCreateContextDescHeader srDesc{};
    srDesc.type = 0x00010001;  // fixture's independent effect, not an SR ABI imitation
    ffxContext sr = nullptr;
    check(otherClient.create(&sr, &srDesc, nullptr) == FFX_API_RETURN_OK, "an independent SR client owns its context");
    auto backend = makeFsrFgBackend();
    check(backend->Prepare(device.Get(), 8, 8, DXGI_FORMAT_R8G8B8A8_UNORM, why, sizeof(why)) &&
              backend->MaxGeneratedFrames() == 1 && backend->SetGeneratedFrames(3),
          "a runtime-confirmed FSR provider offers one generated frame even for a larger requested multiplier");

    ComPtr<ID3D12CommandQueue> queue;
    D3D12_COMMAND_QUEUE_DESC queueDesc{};
    check(SUCCEEDED(device->CreateCommandQueue(&queueDesc, IID_PPV_ARGS(queue.GetAddressOf()))), "the fixture has a direct presentation queue");
    HWND window = CreateWindowExW(0, L"STATIC", L"FG boundary rig", WS_OVERLAPPEDWINDOW, 0, 0, 32, 32,
                                   nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
    DXGI_SWAP_CHAIN_DESC1 desc{};
    desc.Width = desc.Height = 8;
    desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    desc.SampleDesc.Count = 1;
    desc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    desc.BufferCount = 3;
    desc.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
    ComPtr<IDXGISwapChain4> swap;
    const bool presenter = backend->CreatePresenter(window, desc, queue.Get(), factory.Get(), swap.GetAddressOf(), why, sizeof(why)) &&
                           backend->BeginPresentation(why, sizeof(why));
    check(presenter, "FSR builds and begins its runtime-provided presenter");
    if (!presenter) {
        std::printf("FSR fixture presenter refusal: %s\n", why);
        swap.Reset(); backend->Shutdown(); otherClient.destroy(&sr, nullptr); DestroyWindow(window); return;
    }
    const auto texture = [&](DXGI_FORMAT format, uint32_t width = 8, uint32_t height = 8) {
        ComPtr<ID3D12Resource> resource;
        D3D12_HEAP_PROPERTIES heap{}; heap.Type = D3D12_HEAP_TYPE_DEFAULT;
        D3D12_RESOURCE_DESC rd{};
        rd.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
        rd.Width = width; rd.Height = height; rd.DepthOrArraySize = rd.MipLevels = 1;
        rd.Format = format; rd.SampleDesc.Count = 1;
        check(SUCCEEDED(device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &rd,
            D3D12_RESOURCE_STATE_COMMON, nullptr, IID_PPV_ARGS(resource.GetAddressOf()))), "the fixture texture is allocated");
        return resource;
    };
    auto motion = texture(DXGI_FORMAT_R16G16_FLOAT), depth = texture(DXGI_FORMAT_R32_FLOAT);
    auto bigMotion = texture(DXGI_FORMAT_R16G16_FLOAT, 16, 16), bigDepth = texture(DXGI_FORMAT_R32_FLOAT, 16, 16);
    auto color = texture(desc.Format), hold = texture(desc.Format), follow = texture(desc.Format), ui = texture(desc.Format);
    ComPtr<ID3D12CommandAllocator> allocator, genAllocator;
    ComPtr<ID3D12GraphicsCommandList> list, genList;
    ComPtr<ID3D12Fence> feederFence;
    HANDLE feederEvent = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    uint64_t feederFenceValue = 0;
    const bool listsReady =
        SUCCEEDED(device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(allocator.GetAddressOf()))) &&
        SUCCEEDED(device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, allocator.Get(), nullptr, IID_PPV_ARGS(list.GetAddressOf()))) &&
        SUCCEEDED(list->Close()) &&
        SUCCEEDED(device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(genAllocator.GetAddressOf()))) &&
        SUCCEEDED(device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, genAllocator.Get(), nullptr, IID_PPV_ARGS(genList.GetAddressOf()))) &&
        SUCCEEDED(genList->Close()) &&
        SUCCEEDED(device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(feederFence.GetAddressOf()))) &&
        feederEvent != nullptr;
    check(listsReady, "the fixture feeder command lists and sync fence are created");
    if (!listsReady) {
        if (feederEvent) CloseHandle(feederEvent);
        swap.Reset(); backend->Shutdown(); otherClient.destroy(&sr, nullptr); DestroyWindow(window); return;
    }
    const auto drainFeeder = [&]() {
        if (feederFenceValue && feederFence->GetCompletedValue() < feederFenceValue) {
            feederFence->SetEventOnCompletion(feederFenceValue, feederEvent);
            WaitForSingleObject(feederEvent, 5000);
        }
    };
    const auto beginFeeder = [&]() {
        drainFeeder();
        check(SUCCEEDED(allocator->Reset()) && SUCCEEDED(list->Reset(allocator.Get(), nullptr)),
              "the fixture feeder command list resets cleanly");
    };
    const auto submitFeeder = [&]() {
        check(SUCCEEDED(list->Close()), "the fixture feeder copy list closes cleanly");
        ID3D12CommandList* cmdLists[] = {list.Get()};
        queue->ExecuteCommandLists(1, cmdLists);
        const uint64_t done = ++feederFenceValue;
        check(SUCCEEDED(queue->Signal(feederFence.Get(), done)), "the fixture feeder copy signals completion");
    };
    float rows[6][4] = {{2, 0, 0, 0}, {0, 1, 0, 0}, {0, 0, 0, 1},
                         {0, 0, .25f, 0}, {0, 0, 1, 0}, {12, -3, 40, 0}};
    FgRenderInputs render;
    render.list = list.Get(); render.width = render.height = 8;
    render.motion.resource = motion.Get(); render.depth.resource = depth.Get();
    render.camera.valid = true; render.camera.frameMs = 20;
    render.camera.parameters = fgCameraParameters(rows);
    render.jitter = {.25f, -.5f}; render.reset.history = true;
    FgPresentationInputs picture;
    picture.list = list.Get(); picture.width = picture.height = 8;
    picture.color.resource = color.Get(); picture.uiTexture.resource = ui.Get();
    // Each source represents the feeder's existing composed picture; AMD's
    // extraction route must retain color including menus and copy the current
    // HOLD/FOLLOW/on-foot HUD-less picture into a private per-slot ring texture.
    FfxFixtureReceipt beforeLoop; receipt(&beforeLoop);
    void* seenHudless[4]{};
    for (uint32_t id = 1; id <= 4; ++id) {
        render.frameId = picture.frameId = id;
        picture.hudless.resource = id == 2 ? follow.Get() : hold.Get();
        picture.hud.motion = id == 2 ? FgHudMotion::Follow : FgHudMotion::Hold;
        picture.hud.onFoot = id == 3;
        beginFeeder();
        check(backend->TagRenderInputs(render) && backend->TagPresentation(picture).hudlessAccepted,
              "current render and HUD composition inputs are accepted");
        submitFeeder();
        backend->SetEnabled(true, id, "fixture");
        backend->BeginPresent(id, true);
        ffxDispatchDescFrameGeneration params{};
        params.header.type = FFX_API_DISPATCH_DESC_TYPE_FRAMEGENERATION;
        params.commandList = genList.Get(); params.frameID = id; params.numGeneratedFrames = 1;
        params.presentColor = ffxApiGetResourceDX12(color.Get(), FFX_API_RESOURCE_STATE_COMPUTE_READ);
        check(generate(&params) == FFX_API_RETURN_OK, "the SDK generation callback dispatches the current prepared frame");
        const auto status = backend->EndPresent(id, true);
        FfxFixtureReceipt got; receipt(&got);
        seenHudless[id - 1] = got.hudless;
        check(got.enabled && got.hudless != nullptr && got.hudless != picture.hudless.resource &&
                  got.presentColor == color.Get() && got.uiRegistrations == 0 && !status.valid,
              "HOLD/FOLLOW and on-foot+menus use current HUD extraction without double UI composition or guessed counts");
    }
    FfxFixtureReceipt got; receipt(&got);
    check(seenHudless[0] != seenHudless[1] && seenHudless[1] != seenHudless[2] &&
              seenHudless[0] != seenHudless[2] && seenHudless[3] == seenHudless[0],
          "consecutive frames use distinct private HUD-less ring textures and recycle safely");
    check(got.waits == beforeLoop.waits,
          "steady-state presentation never stalls on WAIT_FOR_PRESENTS_DX12");
    check(got.width == 8 && got.height == 8 && got.prepares == 4 && got.generates == 4 && got.orderErrors == 0 &&
              got.nearPlane == FLT_MAX && got.farPlane == .25f && got.meters == 1 && got.frameMs == 20 &&
              got.position[0] == 12 && got.position[1] == -3 && got.position[2] == 40 &&
              got.right[0] == 1 && got.up[1] == 1 && got.forward[2] == 1 &&
              std::abs(got.fov - 1.57079633f) < 1.e-6f && got.jitterX == .25f && got.jitterY == -.5f &&
              got.motionX == 1 && got.motionY == 1 && got.reset,
          "AMD receives physical camera/jitter/reset/motion inputs in Configure-Prepare-Generate order");

    // Pipelined out-of-order callback: BeginPresent(N) -> EndPresent(N) ->
    // BeginPresent(N+1) -> Generate(N), followed by Generate(N+1).
    render.frameId = picture.frameId = 5;
    picture.hudless.resource = hold.Get();
    beginFeeder();
    check(backend->TagRenderInputs(render) && backend->TagPresentation(picture).hudlessAccepted,
          "pipelined frame N inputs are accepted");
    submitFeeder();
    backend->BeginPresent(5, true);
    backend->EndPresent(5, true);
    render.frameId = picture.frameId = 6;
    picture.hudless.resource = follow.Get();
    beginFeeder();
    check(backend->TagRenderInputs(render) && backend->TagPresentation(picture).hudlessAccepted,
          "pipelined frame N+1 inputs are accepted");
    submitFeeder();
    backend->BeginPresent(6, true);
    ffxDispatchDescFrameGeneration pipelined{};
    pipelined.header.type = FFX_API_DISPATCH_DESC_TYPE_FRAMEGENERATION;
    pipelined.commandList = genList.Get(); pipelined.frameID = 5; pipelined.numGeneratedFrames = 1;
    pipelined.presentColor = ffxApiGetResourceDX12(color.Get(), FFX_API_RESOURCE_STATE_COMPUTE_READ);
    check(generate(&pipelined) == FFX_API_RETURN_OK && !fsrFgBackendFailed(*backend),
          "pipelined out-of-order generation callback for frame N succeeds after BeginPresent(N+1)");
    pipelined.frameID = 6;
    check(generate(&pipelined) == FFX_API_RETURN_OK && !fsrFgBackendFailed(*backend),
          "generation callback for frame N+1 succeeds after pipelined frame N");
    backend->EndPresent(6, true);
    receipt(&got);
    check(got.prepares == 6 && got.generates == 6 && got.orderErrors == 0 && got.waits == beforeLoop.waits,
          "pipelined callbacks preserve Prepare-Generate order without present waits");

    ffxDispatchDescFrameGeneration deferred{};
    deferred.header.type = FFX_API_DISPATCH_DESC_TYPE_FRAMEGENERATION;
    deferred.commandList = genList.Get(); deferred.frameID = 6; deferred.numGeneratedFrames = 1;
    deferred.presentColor = ffxApiGetResourceDX12(color.Get(), FFX_API_RESOURCE_STATE_COMPUTE_READ);
    check(invalidGenerate(&deferred, 0) == FFX_API_RETURN_ERROR_PARAMETER,
          "a null callback user is rejected before dereference");
    check(invalidGenerate(&deferred, 1) == FFX_API_RETURN_ERROR_PARAMETER,
          "null callback params are rejected before dereference");
    check(invalidGenerate(&deferred, 2) == FFX_API_RETURN_ERROR_PARAMETER,
          "a null callback command list is rejected before resource transitions");
    receipt(&got);
    check(got.generates == 6 && !fsrFgBackendFailed(*backend),
          "malformed callback inputs never reach AMD dispatch or invalidate the current prepared frame");
    defer(&deferred);
    fsrFgBackendPause(*backend);
    const bool finished = finish() == FFX_API_RETURN_OK;
    receipt(&got);
    check(finished && !fsrFgBackendFailed(*backend) && got.generates == 7 && !got.enabled,
          "an SDK worker callback drains without holding its dispatch mutex during Pause");
    backend->SetEnabled(true, 7, "fixture resumes");
    // Current picture + stale render metadata must disable interpolation.
    picture.frameId = 7;
    beginFeeder();
    backend->TagPresentation(picture);
    submitFeeder();
    backend->BeginPresent(7, true);
    backend->EndPresent(7, true);
    receipt(&got);
    check(!got.enabled && got.prepares == 6, "stale render tags fail open to the composed rendered picture");
    // Supersampled render size above maxRenderSize disables interpolation cleanly.
    FgRenderInputs bigRender = render;
    bigRender.frameId = picture.frameId = 8;
    bigRender.width = bigRender.height = 16;
    bigRender.motion.resource = bigMotion.Get();
    bigRender.depth.resource = bigDepth.Get();
    beginFeeder();
    check(backend->TagRenderInputs(bigRender) && backend->TagPresentation(picture).hudlessAccepted,
          "oversized render inputs tag cleanly before display-size gating");
    submitFeeder();
    backend->BeginPresent(8, true);
    backend->EndPresent(8, true);
    receipt(&got);
    check(!got.enabled && got.prepares == 6 && !fsrFgBackendFailed(*backend),
          "render size exceeding maxRenderSize disables interpolation without faulting");
    fault(FfxFixtureFault::Prepare);
    render.frameId = picture.frameId = 9;
    beginFeeder();
    backend->TagRenderInputs(render);
    backend->TagPresentation(picture);
    submitFeeder();
    backend->BeginPresent(9, true);
    fault(FfxFixtureFault::None);
    backend->EndPresent(9, true);
    receipt(&got);
    check(fsrFgBackendFailed(*backend) && !got.enabled, "a runtime preparation failure disables generation for fallback");
    swap.Reset();
    backend->Shutdown();
    receipt(&got);
    check(got.liveContexts == 1 && GetModuleHandleW(L"amd_fidelityfx_loader_dx12.dll") == module,
          "FG shutdown releases its contexts while the SR client and pinned loader remain alive");
    check(otherClient.destroy(&sr, nullptr) == FFX_API_RETURN_OK, "the independent SR context remains usable after FG shutdown");
    receipt(&got);
    check(got.liveContexts == 0, "SR and FG context lifetimes end independently without leaking a drained presenter");

    // Recreation failure remains safely drainable; destruction failure must
    // retain the unknown SDK state, including the proxy and its descriptors.
    for (auto resizeFault : {FfxFixtureFault::Create, FfxFixtureFault::Destroy}) {
        backend = makeFsrFgBackend();
        const bool started = backend->Prepare(device.Get(), 8, 8, desc.Format, why, sizeof(why)) &&
            backend->CreatePresenter(window, desc, queue.Get(), factory.Get(), swap.GetAddressOf(), why, sizeof(why)) &&
            backend->BeginPresentation(why, sizeof(why));
        check(started, "the resize boundary starts with a valid presenter");
        if (!started) { swap.Reset(); backend->Shutdown(); break; }
        check(SUCCEEDED(swap->ResizeBuffers(3, 16, 16, desc.Format, 0)), "the fixture resizes its presenter");
        FfxFixtureReceipt before; receipt(&before);
        fault(resizeFault);
        backend->BeginPresent(10, false);
        receipt(&got);
        check(fsrFgBackendFailed(*backend) && got.destroys == before.destroys + 1 &&
                  got.creates == before.creates + (resizeFault == FfxFixtureFault::Create ? 1u : 0u),
              "resize failures stop generation and a failed destroy never creates a replacement");
        const auto failed = got;
        fault(FfxFixtureFault::None);
        backend->EndPresent(10, false);
        fsrFgBackendPause(*backend);
        swap.Reset();
        backend->Shutdown();
        backend.reset();
        receipt(&got);
        if (resizeFault == FfxFixtureFault::Destroy) {
            check(got.configures == failed.configures && got.waits == failed.waits &&
                      got.destroys == failed.destroys && got.creates == failed.creates && got.liveContexts == 2,
                  "a failed resize destroy retains SDK state without Configure, draining or another destroy during fallback and shutdown");
        } else {
            check(got.configures == failed.configures && got.liveContexts == 0 && got.destroys == failed.destroys + 1,
                  "a refused resize creation releases the safely drained swap context without configuring a missing FG context");
        }
    }
    drainFeeder();
    CloseHandle(feederEvent);
    genList.Reset(); genAllocator.Reset();
    list.Reset(); allocator.Reset();
    DestroyWindow(window);
}
#endif
