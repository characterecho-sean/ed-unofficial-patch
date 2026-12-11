#pragma once

// The production route bodies are compiled by test_concourse_back_pair.py.
// D3D, logging and the clock use deterministic fakes. Unused domain dependencies
// abort if entered; these checks start from a completed prepare.
#include "src/d3d11/concourse_cull_core.h"
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <initializer_list>

namespace cc = edvr::concourse;
using UINT = unsigned;
using FLOAT = float;
using HRESULT = int;
constexpr HRESULT E_FAIL = -1;
constexpr bool FAILED(HRESULT hr) { return hr < 0; }
constexpr UINT D3D11_BIND_UNORDERED_ACCESS = 1, D3D11_RESOURCE_MISC_TEXTURECUBE = 2, D3D11_UAV_DIMENSION_TEXTURE2DARRAY = 3;
struct D3D11_TEXTURE2D_DESC {
    UINT Width = 2048, Height = 2048, MipLevels = 12, ArraySize = 6, Format = 0, BindFlags = 0, MiscFlags = 0;
};
struct D3D11_UNORDERED_ACCESS_VIEW_DESC {
    UINT Format = 0, ViewDimension = 0;
    struct { UINT MipSlice = 0, FirstArraySlice = 0, ArraySize = 0; } Texture2DArray;
};
struct ID3D11Texture2D {
    static inline int live = 0;
    int refs = 1;
    D3D11_TEXTURE2D_DESC desc;
    ID3D11Texture2D() { ++live; }
    void GetDesc(D3D11_TEXTURE2D_DESC* out) { *out = desc; }
    void Release() { if (--refs == 0) { --live; delete this; } }
};
struct ID3D11UnorderedAccessView {
    static inline int live = 0;
    ID3D11Texture2D* texture;
    explicit ID3D11UnorderedAccessView(ID3D11Texture2D* tex) : texture(tex) { ++live; ++tex->refs; }
    void Release() { texture->Release(); --live; delete this; }
};
struct ID3D11ShaderResourceView {};
struct ID3D11DeviceContext {
    void ClearUnorderedAccessViewFloat(ID3D11UnorderedAccessView*, const FLOAT*) {}
    void CopySubresourceRegion(ID3D11Texture2D*, UINT, UINT, UINT, UINT, ID3D11Texture2D*, UINT, const void*) {}
    void GenerateMips(ID3D11ShaderResourceView*) {}
    void Release() {}
};
struct ID3D11Device {
    ID3D11DeviceContext context;
    bool contextAvailable = true;
    HRESULT CreateTexture2D(const D3D11_TEXTURE2D_DESC* desc, const void*, ID3D11Texture2D** out) {
        *out = new ID3D11Texture2D;
        (*out)->desc = *desc;
        return 0;
    }
    HRESULT CreateUnorderedAccessView(ID3D11Texture2D* tex, const D3D11_UNORDERED_ACCESS_VIEW_DESC*, ID3D11UnorderedAccessView** out) {
        *out = new ID3D11UnorderedAccessView(tex);
        return 0;
    }
    void GetImmediateContext(ID3D11DeviceContext** out) { *out = contextAvailable ? &context : nullptr; }
};
struct FlatComputeInternalScope { FlatComputeInternalScope() {} ~FlatComputeInternalScope() {} };
UINT D3D11CalcSubresource(UINT mip, UINT slice, UINT mips) { return mip + slice * mips; }
UINT bdMipCount() { return 12; }
bool bdRefuse(const char*) { return false; }
uint64_t GetTickCount64() { return 100; }
struct Log {
    int lines = 0;
    static Log& get() { static Log log; return log; }
    template<class... Args> void note(const char*, Args...) { ++lines; }
};
enum class ConcourseBackdropPhase : uint8_t { kIdle, kArmed };
std::atomic<ID3D11Texture2D*> g_bdBack{nullptr}, g_bdDistBack{nullptr}, g_bdFront{nullptr}, g_bdDistFront{nullptr};
std::atomic<ID3D11UnorderedAccessView*> g_bdBackUav{nullptr}, g_bdDistBackUav{nullptr};
std::atomic<ID3D11ShaderResourceView*> g_bdFrontSrv{nullptr}, g_bdDistFrontSrv{nullptr};
bool g_bdBackPublished = false, g_bdBackAbandoned = false;
std::atomic<bool> g_bdCubeValid{false}, g_bdOriginSet{false};
std::atomic<uint32_t> g_bdCaptures{0};
std::atomic<uint8_t> g_bdPhase{0};
std::atomic<bool> g_bakeWatch{false}, g_bakeWantPrepare{false}, g_bakeHoldSave{false}, g_bakeHoldShow{false}, g_bakeWantRelease{false};
std::atomic<bool> g_bakeCapturing{false}, g_bakePeopleOff{false}, g_bakeBaked{false}, g_vrWantPrepare{false}, g_vrRunning{false};
bool g_bakeArmedNow = false, g_bakeReady = false, g_bakeHeldValid = false, g_bakeAtCentre = false, g_bakeReleasing = false, g_vrArmedNow = false;
uint32_t g_bakeCapHeight = 0, g_bakeSeenAway = 0, g_bakeReleaseTicks = 0;
uint64_t g_bakeHoldStartMs = 0;
template<class T> void releaseAtomic(std::atomic<T*>& a) noexcept { if (T* p = a.exchange(nullptr)) p->Release(); }
void releaseBackPair() noexcept;
bool ensureBackPair(ID3D11Device*, bool) noexcept;
void backdropPublishFront(ID3D11DeviceContext*) noexcept;
void backdropReset(ID3D11Device*) noexcept;
void bakeTick(ID3D11Device*, uint64_t) noexcept;
void concoursePaneBakeArm(bool) noexcept;
void concoursePaneVrBakeArm(bool) noexcept;
void concoursePaneBakeCancel() noexcept;
bool makeBackdropResources(ID3D11Device*) { std::abort(); }
bool bakeMakeCompute(ID3D11Device*) { std::abort(); }
void releaseBackdrop() { std::abort(); }
void bakeEndHold(const char*, uint64_t) { std::abort(); }

int failures = 0, checks = 0;
void checkRoute(bool ok, const char* label) {
    ++checks;
    if (!ok) { ++failures; std::printf("FAIL: %s\n", label); }
}
void resetRoutes() {
    releaseBackPair();
    releaseAtomic(g_bdFront);
    releaseAtomic(g_bdDistFront);
    g_bdFrontSrv = g_bdDistFrontSrv = nullptr;
    g_bdCubeValid = g_bdOriginSet = false;
    g_bdCaptures = 0;
    g_bdPhase = 0;
    g_bakeWatch = g_bakeWantPrepare = g_bakeHoldSave = g_bakeHoldShow = g_bakeWantRelease = false;
    g_bakeCapturing = g_bakePeopleOff = g_bakeBaked = g_vrWantPrepare = g_vrRunning = false;
    g_bakeArmedNow = g_bakeReady = g_bakeHeldValid = g_bakeAtCentre = g_bakeReleasing = g_vrArmedNow = false;
    Log::get().lines = 0;
}
void preparePair(ID3D11Device& device) {
    // A completed prepare: the real allocator, then ready empty scratch.
    g_bdFront = new ID3D11Texture2D;
    g_bdDistFront = new ID3D11Texture2D;
    checkRoute(ensureBackPair(&device, false), "fixture allocates the back pair");
    g_bakeReady = true;
}
int runBackPairRoutes() {
    ID3D11Device device;
    resetRoutes();
    // No allocation: cancellation and repeated idle ticks are silent and clear
    // stale publication/abandonment/readiness, including failed preparation.
    concoursePaneBakeCancel();
    Log::get().lines = 0;
    g_bdBackPublished = true;
    g_bakeReady = true;
    bakeTick(&device, 100);
    bakeTick(&device, 101);
    checkRoute(Log::get().lines == 0, "C1 no resource produces no release notification");
    checkRoute(!g_bdBackPublished && !g_bdBackAbandoned && !g_bakeReady, "C1 no resource clears stale lifetime and ready state");

    for (bool vr : {false, true}) {
        resetRoutes();
        preparePair(device);
        if (vr) g_vrArmedNow = true; else g_bakeArmedNow = true;
        if (vr) concoursePaneVrBakeArm(false); else concoursePaneBakeArm(false);
        bakeTick(&device, 100);
        checkRoute(ID3D11Texture2D::live == 2 && ID3D11UnorderedAccessView::live == 0 && !g_bakeReady,
                   vr ? "C3 VR disarm before begin releases scratch, preserves front" : "C2 flat disarm before begin releases scratch, preserves front");
        checkRoute(Log::get().lines == 1, "disarm reports one allocated release");
        bakeTick(&device, 101);
        checkRoute(Log::get().lines == 1, "repeated idle tick does not repeat release");
    }
    // Disarm before the render tick must also cancel deferred preparation.
    for (bool vr : {false, true}) {
        resetRoutes();
        if (vr) { concoursePaneVrBakeArm(true); concoursePaneVrBakeArm(false); }
        else { concoursePaneBakeArm(true); concoursePaneBakeArm(false); }
        checkRoute(!g_bakeWantPrepare && !g_vrWantPrepare, vr ? "C3 VR disarm cancels queued preparation" : "C2 flat disarm cancels queued preparation");
    }
    for (bool vr : {false, true}) {
        resetRoutes();
        concoursePaneBakeArm(true);
        concoursePaneVrBakeArm(true);
        if (vr) concoursePaneVrBakeArm(false); else concoursePaneBakeArm(false);
        checkRoute(g_bakeWantPrepare, "disarm preserves the other armed writer's queued preparation");
    }
    // The usual flat route disarms immediately before begin; the watch then
    // owns the pair. VR may likewise disarm while a running bake still owns it.
    for (bool vr : {false, true}) {
        resetRoutes();
        preparePair(device);
        if (vr) { g_vrArmedNow = true; concoursePaneVrBakeArm(false); g_vrRunning = true; }
        else { g_bakeArmedNow = true; concoursePaneBakeArm(false); g_bakeWatch = true; }
        bakeTick(&device, 100);
        checkRoute(ID3D11Texture2D::live == 4 && g_bakeReady && Log::get().lines == 0, "active capture keeps disarmed prepared scratch");
        g_vrRunning = g_bakeWatch = false;
        bakeTick(&device, 101);
        checkRoute(ID3D11Texture2D::live == 2 && !g_bakeReady && Log::get().lines == 1, "scratch releases after active capture ends");
    }
    // Reset's real allocator succeeds, but the D3D context boundary fails.
    resetRoutes();
    g_bdFront = new ID3D11Texture2D;
    g_bdDistFront = new ID3D11Texture2D;
    g_bdCubeValid = true;
    device.contextAvailable = false;
    backdropReset(&device);
    Log::get().lines = 0;
    bakeTick(&device, 100);
    checkRoute(ID3D11Texture2D::live == 2 && ID3D11UnorderedAccessView::live == 0, "C4 failed reset context releases allocated scratch");
    checkRoute(!g_bdCubeValid && !g_bdOriginSet && Log::get().lines == 1, "C4 failed reset keeps front invalid and reports allocated release");
    device.contextAvailable = true;

    // Any partial allocation counts: a lone texture or a lone UAV must be
    // released, but the next tick is silent. Exercise all four resource slots.
    for (int slot = 0; slot < 4; ++slot) {
        resetRoutes();
        ID3D11Texture2D* texture = new ID3D11Texture2D;
        if (slot == 0) g_bdBack = texture;
        else if (slot == 1) g_bdDistBack = texture;
        else {
            auto* view = new ID3D11UnorderedAccessView(texture);
            texture->Release();
            if (slot == 2) g_bdBackUav = view; else g_bdDistBackUav = view;
        }
        g_bdBackAbandoned = true;
        bakeTick(&device, 100);
        bakeTick(&device, 101);
        checkRoute(ID3D11Texture2D::live == 0 && ID3D11UnorderedAccessView::live == 0 && Log::get().lines == 1, "C1 partial pair releases exactly once");
    }
    // Published/abandoned pairs must respect each independent writer guard.
    for (int writer = 0; writer < 4; ++writer) {
        resetRoutes();
        preparePair(device);
        g_bdBackPublished = g_bdBackAbandoned = true;
        g_bakeArmedNow = writer == 0;
        g_bakeWatch = writer == 1;
        g_vrRunning = writer == 2;
        g_bdPhase = writer == 3 ? static_cast<uint8_t>(ConcourseBackdropPhase::kArmed) : 0;
        bakeTick(&device, 100);
        checkRoute(ID3D11Texture2D::live == 4 && Log::get().lines == 0, "C5 each active writer prevents release");
    }
    resetRoutes();
    checkRoute(ID3D11Texture2D::live == 0 && ID3D11UnorderedAccessView::live == 0, "all fixture resources are released");
    std::printf("concourse back-pair routes: %d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
