# FidelityFX DX12 frame generation

## Status

Implemented for the flat DX12 presenter. Native CI passed at the previous
head `76f47775c2d0fe1884b547f2688ccca56baaf8a4`
([run 48608874423](https://github.com/characterecho-sean/ed-unofficial-patch/actions/runs/48608874423));
that receipt does not validate the subsequent review fixes. Current native
validation is pending. No AMD, Intel, or NVIDIA hardware flight has been
performed. DLSS-G remains blocked by its separate engine timing contract.

Next flight: flat Borderless, recording exact head SHA, GPU, driver and render
size. Check offered/refused providers (AMD and NVIDIA), FSR4 SR + FG coexistence,
HUD-less HOLD/FOLLOW and on-foot menus, resize/fullscreen/device-loss recovery,
queue failures, and the per-frame drain cost. Preserve the build-verified log
and observed image/pacing results. These are merge gates, not CI claims.

Temporary keys: none added by this arc. `fix.frame_generation` and
`fix.frame_generation_multiplier` are the approved settings; the shipped
selector remains commented. Any diagnostic settings enabled for the flight
must be recorded and restored afterward. Open hardware hypotheses are provider
support, image quality, recovery and drain cost; none is ruled out by WARP.

The #363–#367 prerequisites remain unmerged stack scope. Narrow the PR diff
after they land; their branches and history are retained.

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

A backend-owned command list runs preparation on the presenter's direct
queue, after the feeder submission. Every enabled frame follows Configure,
PrepareV2, then the SDK generation callback. Interpolation uses the direct
queue; presentation and composition belong to AMD's swap chain. SDK presents
and the direct queue drain before the feeder's single shared resource set
can be reused. This conservative synchronization needs performance flights.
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
