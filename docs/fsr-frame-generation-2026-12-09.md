# FidelityFX DX12 frame generation

## Status

Implemented for the flat DX12 presenter. RC1 hardware flights (`sipertruk` on
RX 6700 with provider `3.1.6`, and `Space Pope Duce` on RX 9070 XT with
provider `4.0.2`) confirmed provider initialization and interpolation but hit
severe frame-pacing stalls from calling `WAIT_FOR_PRESENTS_DX12` and draining
the direct queue in `EndPresent()` on every rendered frame.

The backend now uses a 3-slot D3D12 ring of private input texture copies
(`motion`, `depth`, `hudless`) and `PrepareV2` command allocators/lists with a
GPU-only fence signal in `EndPresent()`, removing per-frame CPU waits. Native
Windows validation (including the 19-mutation suite) and an RC2 AMD/NVIDIA
hardware flight of this ring-buffer revision are pending. DLSS-G remains blocked
by its separate engine timing contract.

Next flight: flat Borderless on AMD (and NVIDIA), recording exact head SHA,
GPU, driver, render size, and frame-pacing/latency results. Verify smooth 2x
pacing without `WAIT_FOR_PRESENTS_DX12` stalls, FSR4 SR + FG coexistence,
HUD-less HOLD/FOLLOW and on-foot menus, supersampling > 1.0x diagnostics,
resize/fullscreen/device-loss recovery, and queue failures. Preserve the
build-verified log and observed image/pacing results.

Temporary keys: none added by this arc. `fix.frame_generation` and
`fix.frame_generation_multiplier` are the approved settings; the shipped
selector remains commented. Open hardware hypotheses are RC2 pacing/latency
under the 3-slot ring, NVIDIA provider support, image quality, and recovery;
none is ruled out by WARP.

The #363–#367 prerequisites have been merged into this branch; narrow the PR
diff after they land on `development`.

The backend asks AMD's pinned runtime for providers on the actual device,
creates one of those contexts, and confirms the selected provider. Adapter
vendor names do not establish support. The common frame-generation API
produces one intermediate image: 2x total. Higher requested multipliers
remain limited to that mode.

## Inputs and composition

The existing flat resolver supplies current motion, reversed-infinite depth,
unjittered camera rows, jitter, frame time and reset. Physical metadata comes
from the same six camera rows, including their separate world position.
Invalid, skewed, non-finite or off-centre camera data refuses interpolation.

FSR uses AMD's **HUDLessColor extraction** mode. The displayed color retains
the HUD and menus. The existing cockpit HOLD/FOLLOW decision determines the
current HUD-less picture; on foot, the existing HUD capture remains in use.
The backend requires fresh HUD-less and UI inputs, but does not register a
second UI texture over an already composed picture. Dedicated UiTexture
composition is a different SDK alternative and is not implemented here.
[Pinned AMD composition contract](https://github.com/GPUOpen-LibrariesAndSDKs/FidelityFX-SDK/blob/7539ae8b6568ad29ed78a753404351daf3b5cca7/Kits/FidelityFX/docs/techniques/frame-interpolation-api.md#ui-composition)

## Ordering and lifetime

A 3-slot backend-owned ring isolates each in-flight frame's `PrepareV2` command
allocator/list and private `DEFAULT`-heap copies of `motion`, `depth`, and
`hudless` (kept in `D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE`).
`TagRenderInputs()` and `TagPresentation()` copy the feeder's single shared
textures into the current frame's slot on the feeder's own command list, so the
feeder's existing `out12` GPU signal protects its shared textures with no
feeder sync changes. Every enabled frame follows Configure (passing the slot's
private `hudless` copy), PrepareV2 on the slot's command list on the direct
queue, then the SDK generation callback matched by `frameID` across armed ring
slots so pipelined callbacks succeed even after the next frame's `BeginPresent`.

In steady state, `EndPresent()` signals a GPU-only fence on the direct queue
for the slot and never blocks the CPU or calls `WAIT_FOR_PRESENTS_DX12` (RC1
hardware flights on RX 6700 `3.1.6` and RX 9070 XT `4.0.2` showed per-frame
`EndPresent() -> Drain()` stalled presentation). Slot reuse three frames later
polls the slot's fence (waiting only if the GPU is still behind, or calling
`WAIT_FOR_PRESENTS_DX12` outside the callback mutex only if an async callback
did not finish synchronously before `EndPresent()`). Full `Drain()` remains
restricted to resize, `Pause()`, and `Shutdown()`.
[Pinned AMD call order](https://github.com/GPUOpen-LibrariesAndSDKs/FidelityFX-SDK/blob/7539ae8b6568ad29ed78a753404351daf3b5cca7/Kits/FidelityFX/docs/techniques/frame-interpolation-ml.md#call-order),
[resource lifetime](https://github.com/GPUOpen-LibrariesAndSDKs/FidelityFX-SDK/blob/7539ae8b6568ad29ed78a753404351daf3b5cca7/Kits/FidelityFX/docs/techniques/frame-interpolation-api.md#resource-lifetime)

SR and FG share one process-pinned loader and provider-list reader, while
retaining independent contexts and provider selection. Resize disables and
drains generation before rebuilding its context. Shutdown detaches callbacks,
drains, destroys the FG context, destroys the swap-chain context, then releases
the proxy. Waits run outside the callback mutex. A failed drain retains SDK
state and input references until process exit rather than freeing GPU work
in flight. Actual presentation counts use the host's DXGI statistics; the
requested multiplier is never reported as a measured count.
[Pinned AMD shutdown contract](https://github.com/GPUOpen-LibrariesAndSDKs/FidelityFX-SDK/blob/7539ae8b6568ad29ed78a753404351daf3b5cca7/Kits/FidelityFX/docs/techniques/frame-interpolation-api.md#shutdown)

A failed resize destruction also retains that state: fallback never configures,
drains or destroys the uncertain context again. Resize logs the destruction's
return code or the replacement creation's refusal reason separately. Malformed
generation callbacks reject null user, parameters and command list before
dereferencing them.

The 2026-12-11 review fixes passed 106 boundary checks in an ignored copy of
the rig selecting Wine's default DXGI adapter instead of unavailable WARP,
with the production backend unchanged and AMD's calls replaced by the fixture.
Restoring the original resize condition and removing each of the three null
guards caused the expected failures; the restored baseline passed again.
This is a local diagnostic receipt, not native Windows/WARP validation or a
real provider/game flight. The opt-in native mutation operation is described
in [Building](building.md#dedicated-frame-generation-mutation-checks).

After integrating the completed prerequisite review fixes, the same local
adapter substitution passed 112 checks with AMD enabled and 125 with AMD and
Streamline enabled, including both backends' boundary regressions. The
SDK-disabled MSVC/Wine rig passed 69 checks. These remain diagnostic receipts;
native validation and the next-flight checklist above are still required.

Missing SDK/runtime/provider, refused contexts, rejected inputs and runtime
errors select rendered presentation or the feeder's plain fallback. Device
loss and failed GPU drains still need hardware failure testing. The native
host rig uses a fake AMD API DLL and software WARP for boundary receipts;
it does not emulate interpolation quality, pacing or hardware compatibility.
