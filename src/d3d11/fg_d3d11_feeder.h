#pragma once

#include <cstdint>
#include "../common/frame_generation_policy.h"

#include "fg_hud_motion.h"

struct IUnknown;
struct ID3D11DeviceContext;
struct ID3D11Resource;
struct ID3D11Texture2D;
struct ID3D11UnorderedAccessView;
struct ID3D11RenderTargetView;
struct IDXGIOutput;
struct IDXGISwapChain;
struct DXGI_MODE_DESC;
struct DXGI_FRAME_STATISTICS;
typedef struct HWND__* HWND;
typedef long HRESULT;
typedef int BOOL;
typedef unsigned int UINT;

namespace edvr {

// device_hook.cpp, the game factory's swap chain creation, before the real
// call. When the bridge is wanted and its D3D12 side could be made, returns
// the hidden window to create Elite's swap chain on (and fills a zero size
// from the real window's client area); otherwise null, and the swap chain is
// created as it always was.
HWND xessFgBeginCreate(IUnknown* device, HWND realWindow, UINT* width, UINT* height, UINT format);
// After the real call made `hidden` on that window: makes the proxy on the
// real window. False tears the bridge down; the caller then releases `hidden`
// and creates the swap chain on the real window as before.
bool xessFgFinishCreate(IDXGISwapChain* hidden, HWND realWindow);
// After a failed finish (and after the caller released the hidden swap chain): drops the bridge and its window.
void xessFgAbandon();
// Elite is making another swap chain on the bridged window: drops the bridge so that one can own the window. The
// hidden window stays (the old swap chain may still be alive on it).
void xessFgRelease();

// True when `swapChain` is the bridged one: its Present, resize and window
// queries go through the functions below instead of DXGI.
bool xessFgOwns(const void* swapChain);
HRESULT xessFgPresent(IDXGISwapChain* hidden, UINT syncInterval, UINT flags);
// Around the real ResizeBuffers of the hidden swap chain. Before fills a zero
// size from the real window; after makes the presenting swap chain follow the
// hidden one's back buffer (Present does the same if a resize was missed).
void xessFgBeforeResize(UINT* width, UINT* height);
HRESULT xessFgAfterResize(HRESULT hiddenResult);
HWND xessFgWindow();
HRESULT xessFgSetFullscreenState(BOOL fullscreen, IDXGIOutput* target);
HRESULT xessFgGetFullscreenState(BOOL* fullscreen, IDXGIOutput** target);
HRESULT xessFgResizeTarget(const DXGI_MODE_DESC* mode);
HRESULT xessFgGetContainingOutput(IDXGIOutput** output);
HRESULT xessFgGetFrameStatistics(DXGI_FRAME_STATISTICS* stats);
HRESULT xessFgGetLastPresentCount(UINT* count);
// End of hookedPresent: XeLL's frame start (its sleep, then the frame's first markers).
void xessFgFrameStart();

// Before xessEvaluate records its native tags on the shared D3D12 queue.
void xessFgNoteCamera(const float rows[4][4], float frameMs);

struct FgD3d11TemporalInputs {
    ID3D11Texture2D* motion;
    ID3D11Texture2D* depth;
    uint32_t width, height;
    const float (*camera)[4];  // unjittered row-vector clip rows, with the near plane used by depth
    float jitterX, jitterY, frameMs;
    bool reset, xessSr;
};

// Flat resolve success, on the feeder's immediate context. Motion is RG16F
// current -> previous in render pixels. Depth is reversed infinite R32F.
// Sources are borrowed for the copy recorded here. Only this Present may
// consume the publication. A native XeSS-SR tag on the shared queue skips
// the copy.
void fgD3d11PublishTemporalInputs(ID3D11DeviceContext*, const FgD3d11TemporalInputs&);
// The flat resolve's slot-0 frames while frame generation wants inputs, for the "render inputs 30s" line: `skipped` names
// why the resolve did not publish (a static string), or is null when it went on to publish.
void fgD3d11NoteResolveForInputs(const char* skipped);

// The HUD-less picture (XEFG_SWAPCHAIN_UI_MODE_BACKBUFFER_HUDLESS): XeSS-FG takes the UI as the difference between the back buffer and this.
// True while the bridge can use one this frame. The render thread's.
bool xessFgWantsHudless();
// `output` holds the game's output copy without the HUD layer and before any menu draw: it is copied for this frame. The render thread's.
void xessFgNoteHudless(ID3D11Resource* output);

// The UI texture (XEFG_SWAPCHAIN_UI_MODE_BACKBUFFER_HUDLESS_UITEXTURE): where the cockpit HUD with
// its alpha goes on a HOLD frame (RGBA8, the proxy's size); null without the HUD-less mode. After writing it, say so with
// xessFgNoteUiTexture; a frame that does not is given an empty UI texture. The render thread's.
ID3D11UnorderedAccessView* xessFgUiTarget(uint32_t* width, uint32_t* height);
void xessFgNoteUiTexture();
// The on-foot HUD replay (docs\xess-fg-artifacts-2026-11-28.md, A8): the game draws the on-foot HUD into the display picture after
// the HUD-less take; it is issued once more into the UI texture so XeSS-FG gets its alpha. Wanted: on foot, this frame's HUD-less picture was
// taken, and the UI texture exists. xessFgClearUiTexture: alpha 0 everywhere for this frame, when the layer wrote nothing. The render
// thread's. (Clear: only when the texture is not already this frame's.)
bool xessFgOnFootHudWanted();
void xessFgClearUiTexture();
ID3D11RenderTargetView* xessFgUiRenderTarget(uint32_t* width, uint32_t* height);
// The 30 s on-foot line's counts. Draw: a draw of the set (and, once a frame, the frame); `pair` names the first Replayed draw.
enum class XessFgOnFootHud { Draw, Replayed, SizeMismatch, NoRenderTarget, NoBlend };
void xessFgOnFootHudCount(XessFgOnFootHud what, const char* pair);

// Once per rendered frame at the output copy. FOLLOW keeps the cockpit HUD
// in the HUD-less picture instead of writing it to the UI texture.
using XessFgShipPose = FgHudPose;
bool xessFgHudFollows(const XessFgShipPose& ship);

bool fgD3d11HasFeeder();
const char* fgD3d11LogTag();

struct FgSessionBackend {
    FgChoice choice = FgChoice::Off;
    uint32_t maxGeneratedFrames = 0;
};
// Last installed session backend and its limit, published together for menus.
FgSessionBackend fgD3d11SessionBackend();

// The flat resolver keeps offscreen motion only when the feeder can use it.
bool fgD3d11WantsTemporalInputs();

}  // namespace edvr
