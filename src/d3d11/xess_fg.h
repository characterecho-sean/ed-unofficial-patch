#pragma once

#include "fg_d3d11_feeder.h"  // flat hook compatibility declarations

namespace edvr {

// XeSS Frame Generation and Xe Low Latency in the flat profile
// (docs/xess-frame-generation-2026-11-12.md).
//
// Intel's XeSS-FG and XeLL are D3D12 only, and XeSS-FG works by owning the
// window's swap chain. Elite is D3D11, so EDVR bridges: when
// fix.xess_frame_generation is on as the flat profile creates its swap chain,
// Elite's D3D11 swap chain is made on a hidden window of EDVR's, and each
// Present is copied over the XeSS-SR D3D11/D3D12 device pair (xess_engine.cpp)
// into an XeSS-FG proxy swap chain on Elite's real window, which XeSS-FG paces
// with XeLL. The motion vectors and depth XeSS-SR already receives are tagged
// for frame generation on the same D3D12 command list.
//
// A fault in the bridge (a GPU wait that times out, a resize the proxy refuses,
// a format XeSS-FG cannot present) stops frame generation for the session and
// hands the real window to a plain D3D11 flip swap chain of EDVR's, so Elite's
// frame keeps reaching the screen.
//
// Settings, read live (on a configuration change) while the bridge exists:
//   fix.xess_frame_generation  on | off    frames are generated only on frames
//                                          the flat XeSS-SR resolve ran
//   fix.xess_generated_frames  1 | 2 | 3   generated frames per rendered frame,
//                                          clamped to the GPU's maximum
//   advanced.xess_fg_debug_view  off | tag | generated_only | generated_only_black
//                                          XeSS-FG's own debug features (mark generated
//                                          frames, show only them), a row of the flat
//                                          panel's Debug tab
// Turning the first on when the bridge was not made at launch takes effect at
// the next launch: the bridge can only be made when Elite creates its swap chain.

// The settings panel's view.
// True when the bridge owns Elite's window this session.
bool xessFgBridged();
// True while the bridge's window is in exclusive fullscreen (Elite's Fullscreen
// display mode). XeSS-FG makes no frames there, only in Borderless or Windowed.
bool xessFgExclusiveFullscreen();
// The GPU's maximum generated frames per rendered frame (Intel Arc: up to 3,
// other vendors: 1). A non-Intel GPU's 1 is known from Elite's swap chain
// creation on; an Intel GPU's stays 0 (unknown) until a bridge asks XeSS-FG.
uint32_t xessFgMaxGeneratedFrames();
// Why frame generation did not start this session, or stopped: null when it
// did not fail (never tried, or running). The text stays the same once set.
const char* xessFgProblem();
// True once a bridge was made this session, and stays true after it stopped (fell back, was torn down): the Monitor and the frame-rate readout show a
// presented rate whenever this is true, so a bridge that stopped is told from a session that never had one.
bool xessFgBridgeThisSession();
// The generated frames per rendered frame the bridge is making right now: 0 while frame generation is off, not wanted or stopped. The render thread's.
uint32_t xessFgActiveGeneratedFrames();
// Frames that reached the screen: the cumulative count and the QPC time of its latest sample, and the source's name (a static string). False when there is
// no count: no bridge this session, nothing sampled yet, or neither source works (xessFgPresentUnavailableWhy says which, "" before the first sample).
// Any thread. Never rendered * (1 + generated) (xess_fg_presented.h).
bool xessFgPresentStats(uint64_t* presented, uint64_t* qpc, const char** source);
// Why no presented count is available, a static string; "" while it is only not sampled yet.
const char* xessFgPresentUnavailableWhy();
// advanced.xess_fg_debug_view (docs\xess-fg-artifacts-2026-11-28.md): XeSS-FG's own debug features (xess_fg_debug_view.h), applied by the bridged Present (xessFgPresent).
// The panel's view: null while the view can act (a bridge whose XeSS-FG context is live and whose library exports
// xefgSwapChainEnableDebugFeature), else why not, a short static string. Any thread.
const char* xessFgDebugViewUnavailable();
// device_hook.cpp's Present hook, flat profile, for a swap chain the bridge does not own: says, once per change of the key, why the view
// does nothing. Never calls XeSS-FG. The render thread's.
void xessFgDebugViewUnbridged();

}  // namespace edvr
