# OpenXR submit overlap and recurring measurements

## Status

- **2026-12-11:** #373 implements direct shared-eye sampling with a private
  replay pair, dependent on #372. Rebase onto `development` after #372 merges
  remains pending. See the December audit below for the lifetime argument.
- **Estimate relative to #372:** two 2700x2700 RGBA8 eye textures, 58,320,000
  bytes (55.6 MiB). No measured memory or frame-time saving. With
  `resubmitEnabled=1`, one consumer copy per fresh eye remains after stereo
  blit; replay frames do not copy pixels.
- Native Windows validation passed at
  `9359db2f63d54da8a3c3a6f4081e4f72274067f4`, including 468 shared-texture
  checks. Earlier capture refusals remain unexplained; the quiet-phase pass
  does not prove their cause.
- **Pending:** hardware TYPELESS sharing/typed views, hyperspace, station load,
  menu pause, alt-tab and repeated replay/resume flights; same-scene VRAM and
  GPU measurements against #372. Record headset, OpenXR runtime, per-eye
  dimensions and upscaler with those results.
- No temporary investigation key was added by this handoff change.
- Historical September measurements and ruled-out hypotheses follow.

## Baseline and hypotheses

The September 15 Frontier flight loaded `v0.16.2-132-gc5e88dc-dirty` and used
the Windows-selected SteamVR OpenXR runtime at approximately 90 Hz. Sean
reported normal rendering and exit, with a possible roughly 1 ms frame-time
disadvantage against the former OpenVR path at a similar resolution. Similar
resolution and a monitor reading do not establish a controlled regression: the
runtime, actual input/output dimensions, cull guard, scene and timing
boundaries must match.

The matching native log is `edvr_openxr_20260915_063113_245_14688.log`, paired
with `edvr_gfx_20260915_063111.log` in Frontier's `edvr_logs`. The runtime eye
target was 4068 by 4016. The active cull guard widened the game recommendation
to 4857 by 4016 (+19.4% horizontally), and the submitted DLSS input became 3157
by 2610. DLSS was enabled after the original, single 256-pair diagnostic window
had completed.

Across 29 five-second snapshots from 06:32:36 through 06:34:56, the median
logged consumer-copy GPU pair was 0.075 ms and composition GPU pair was 0.084
ms. Their combined narrow spans had a median of 0.158 ms. Submit wall had a
median of 1.378 ms and transfer wall 0.359 ms. These are medians of snapshots,
not per-frame percentiles, and the GPU spans omit the game's producer work and
runtime compositor. The initial detailed window recorded six graphics callbacks
per pair and four cached scene SRVs.

Ruled out: hidden-area masks already reducing work in that flight, because the
runtime supplied zero mask triangles and the modified-frustum path exposed no
mask. The real refresh-rate response and its landable-body LOD/exit fix remain
unchanged; see the [compatibility
qualification](openxr-capabilities-2026-09-15.md).

Three questions motivate this change:

- Can the first Submit return after its producer snapshot without waiting for
  consumer acquisition? The shared-texture fixture must preserve the original
  pixels after the producer overwrites the source, and the hardware comparison
  measures first-eye and pair wall time.
- Can the final scene draw avoid recording and restoring a command list on
  EDVR's separate XR device? The stereo fixture compares pixels, image
  ownership and failure behavior across both paths, and a hardware comparison
  measures CPU submission wall time.
- Is remaining time in producer dispatch, mutex acquisition, swapchain wait, or
  `xrEndFrame`? Recurring windows expose these separately after startup and
  after the user chooses DLSS and a scene.

## Ownership and submission

The producer still snapshots the selected FSS/temporal/sharpen/menu output into
an EDVR-owned shared texture before Submit returns. Its copy, flush and
keyed-mutex publication remain synchronous on the bound render thread. Source
pointers are not retained for later producer work. Each eye has one bounded
pending slot; a second enqueue cannot overwrite an unresolved slot.

The September implementation acquired and copied both pending slots into
private textures before stereo composition, then exchanged completed capture
banks without copying. The December direct-sampling change below replaces that
separate-device consumer path. Reuse and shutdown still retire pending
transfers on the consumer without invoking a stopped producer.

Captured scenes draw directly on EDVR's owned immediate context. Every pass
still binds all required state, unbinds its resources and flushes before
releasing the runtime image. GPU retirement is marked before commands are
issued. The borrowed-device path retains command-list execution with state
restoration; the owned mode rejects a graphics provider/executor and
foreign-thread scene calls. Diagnostic triangle and skybox paths retain their
existing behavior.

The producer timing markers remain after Submit. This wave does not reduce the
six graphics callbacks per stereo pair and does not move GPU markers to
manufacture a lower monitor reading.

## Measurement contract

`native_submit_path` identifies deferred consumer capture and direct scene
submission at startup. A `native_submit_window_begin` line arms a bounded
window at startup and, after a completed window, no sooner than 30 seconds from
its start. A window skips 64 eligible consecutive pairs and retains the next
256. Interrupted sequences, input/output dimension changes, selected treatment
bits and feature-epoch changes restart warmup. An unfinished window is never
declared complete merely because time elapsed.

The treatment bits identify FSS healing, a produced temporal output, sharpening
output and menu output. They are not a complete configuration hash or proof of
a stable scene. Keep the scene and settings fixed while measuring, and
correlate the log with actual AA mode and runtime configuration. A begin line
without its completed report is distinguishable from a successful measurement.

Each completed window emits `native_submit_window` and `native_submit_phases`,
including sequence range, input and output sizes, runtime targets, selected
treatments and p50/p95/p99 wall milliseconds. New phase fields are:

| Field | Interval |
|---|---|
| `producer_dispatch` | Copy callback rendezvous, including its work |
| `producer_acquire`, `producer_flush` | Producer keyed-mutex acquisition and explicit flush |
| `consumer_acquire`, `consumer_flush` | Consumer keyed-mutex acquisition and explicit flush |
| `receive` | Both pending consumer transfers, including the private copies |
| `xr_acquire`, `xr_wait` | Runtime image acquisition and waiting for permission to render |
| `xr_draw_submit` | Final scene draw setup, submission and flush |
| `xr_release` | Runtime image release |
| `xr_end_frame` | Session end-frame call |

These intervals are nested CPU wall measurements, not exclusive CPU or GPU
work. Do not sum them or subtract independent percentiles to derive another
percentile. The total Submit boundary stays unchanged. The existing transfer
wall field now covers producer publication; compose wall includes the deferred
consumer receive. Comparing those two nested fields with older builds must
account for the changed boundaries. The separate-device GPU fields still cover
the same private-copy and final-draw commands.

Storage is fixed, sampling adds no GPU waits, and detailed clocks stop after
the window fills until the next window arms. Reports are bounded log records,
with no per-frame file output. There is no new INI setting or hotkey.

## Desktop qualification

The native-host fixture runs the actual treatment/capture route with separate
WARP devices, overwrites the final treatment output after the first Submit
returns, and verifies distinct left/right snapshots after producer admission
closes. Shared-transfer fixtures cover both eye orders, all supported format
families, pending-slot rejection, partial pairs, discarded metadata and
shutdown without producer callbacks. Stereo fixtures cover both rendering paths
across formats, gamma/linear interpretation, crops/flips, asymmetric views and
runtime errors; borrowed-context state preservation remains checked.

The RTX 5090 stereo comparison uses fixed 4068 by 4016 eyes, 32 warmup pairs
and 128 samples per round, in A/B/B/A order. A one-pixel staging readback
completes both draws between samples, outside the timed submission interval.
The median submission results were 0.1212 ms (deferred/restored), 0.0735 ms
(direct), 0.0896 ms (direct), and 0.1108 ms (deferred/restored). The readback
barrier itself had medians of 1.06–1.11 ms. These isolated CPU results support
a small reduction in submission overhead, not a 1 ms GPU saving or a measured
improvement in Elite.

The original per-sample event-query drain spent about four seconds waiting on
this hardware after drawing. Its first run reached the 240-second watchdog; an
instrumented retry confirmed repeated roughly 4,015 ms drains and was stopped.
The transfer harness exhibited the same completion-wait limitation and was also
changed to a readback barrier outside its timed interval. Those aborted runs
provide no timing comparison. This is a desktop benchmark limitation, not
evidence that a game frame or native runtime waits four seconds. Production
completion and shutdown code is unchanged.

The transfer comparison uses the same adapter, dimensions, warmup, sample count
and A/B/B/A ordering. Both paths enqueue the same producer snapshots and
consumer-private copies inside the pair interval; a readback barrier is outside
it. No synthetic game work is inserted between eyes. Results in CPU wall
milliseconds:

| Round | Consumer scheduling | First eye p50 | Pair p50 | Pair p95 | Pair p99 |
|---|---|---:|---:|---:|---:|
| A1 | Immediately after each producer copy | 0.1201 | 0.2250 | 0.2802 | 0.3597 |
| B1 | After both producer copies | 0.0690 | 0.1922 | 0.2428 | 0.3259 |
| B2 | After both producer copies | 0.0706 | 0.1982 | 0.2422 | 0.2664 |
| A2 | Immediately after each producer copy | 0.1202 | 0.2249 | 0.2822 | 0.3390 |

This supports deferring the first consumer wait without simply moving all of
its measured cost onto the second eye in this isolated workload. It does not
establish a game-frame improvement under concurrent Elite GPU work. Do not add
the transfer and draw medians from separate benchmarks to predict an in-game
saving.

The successful records are archived in `build/submit-overlap/benchmark-3.log`
(stereo) and `build/submit-overlap/benchmark-4.log` (transfer). Reproduce the
comparisons with `openxr_stereo_test.exe --benchmark` and
`openxr_shared_texture_test.exe --benchmark`, with Elite closed and a
240-second process timeout. Neither creates an OpenXR session or changes game
files. The WARP correctness fixtures passed 622 native-host checks, 16,284
stereo checks and 361 shared-transfer checks. The RTX 5090 shared-transfer
fixture also passed 361 checks, with no failures.

The absolute-path full `build.bat` passed every gate for
`v0.16.2-134-g7b0859f-dirty`, including the same native/stereo/transfer counts
above, the 255-key configuration contract and installer payload verification.
DLSS 310.7.0 matched the pinned SDK. The final build log, source hashes, binary
hashes and installation report are under
`build/frontier-lod-callers-20260915/attempt-7/`. No C++ source changed after
qualification.

The sanctioned installer installed and independently verified the native pair,
loader and bootstrap configuration in Frontier after a successful dry run. The
live `edvr.ini` was byte-unchanged. The backup receipt is
`edvr_native_receipt.json.pre-openxr-submit-overlap-20260915-20260915-072435.bak`.
The installed runtime SHA-256 is
`7c2c643abbec5050df0f107d3e4704e72a5c060157bf85cfc672c49c172b3c82`; the
graphics DLL is
`a2084bb91dde8030c0be7e3ef5b01ece8bef2e3d86fbb39dc1a72aa8c39b9660`. The build
retains its pre-commit version stamp; use that stamp and these hashes to
identify the next flight. No game or headset session was launched during
qualification.

## Combined Frontier flight

Launch Frontier normally with the Windows-selected runtime. Use a fixed menu or
cockpit scene and unchanged DLSS/render-resolution settings for at least 40
seconds, then check motion, scene geometry and text in both eyes. Check F8 and
the floating GPU/CPU monitor, sharpening, recenter and an Insert eye dump.
Revisit a landable body to confirm LOD still updates, and exit normally. Repeat
the same scene/settings on another runtime when convenient; runtime-specific
performance cannot be inferred from the desktop fixture.

Read the matching native and graphics logs through `tools/edup_log.py`,
checking the build first. Confirm a completed recurring window, valid GPU
timings, treatment activity and clean shutdown. A correct flight qualifies
integration; a speedup requires a controlled comparison against the baseline at
matching dimensions and settings.

## 2026-12-11: direct sampling and private replay audit (#373)

The pre-implementation audit on December 9 used #372 baseline
`0ccf51f38d316107e95882942aa1dfeec8bcc0f2`. Direct shared-surface replay was
rejected: after successful pair A, a fresh frame B can overwrite shared eye 0
and never submit eye 1. The next pose wait closes B empty while history still
names A. Replaying shared surfaces would show B0/A1 with A's metadata. A
fresh-to-withheld switch between eyes in one frame is prevented by the
once-per-frame latch, but the next-frame counterexample remains.

Holding A's consumer keys across frames cannot fix this: the XR owner
synchronously invokes producer work, which waits for key 0. Only that owner
could release the held keys, so it would stall until the bounded wait fails.
The implemented fallback keeps independent private replay pixels.

### Frame state and invalidation

`EyeFrameState` owns the latch/history policy used by `NativeRuntimeHost`.
Capture, transport policy and replay metadata run on the serialized XR owner;
producer copies run only through the synchronous producer executor.

| Event | Current frame | Replay history |
|---|---|---|
| Pose wait | Retire unused direct publications; reset latch and fresh-eye mask | Retain last successful pair unless invalidated |
| First accepted pixel-bearing eye | Latch withhold once; fresh eyes publish separately | Never promote an incomplete pair |
| Complete fresh pair | Acquire both, stereo blit, optionally preserve replay, release keys, finish XR frame | Invalidate before preservation; promote only after both copies and XR finish succeed |
| Withheld pair | Skip producer copies and sample private history | Require resubmit, valid pair, matching space and reference generation; otherwise no scene layer |
| Partial, empty, no-render or background frame | No complete fresh scene pair | No promotion or replay pixel writes |
| Clear, resubmit edge, FOV-trim change, origin/reference change or session restart | Reset affected state | Invalidate history; geometry checks also reject stale replay |
| Compose/end failure or fatal state | Reject usable scene work | Invalidate history; terminal transport faults remain faulted |

Hyperspace and station-load markers use the same latched withhold path.
Skybox/loading uses `composeBackground`, never scene-pair promotion. Menu pause
with continued submits follows the ordinary fresh/withheld path; pause or
alt-tab without submits can leave a partial publication to retire. Loss of
focus alone does not establish whether history is valid.

### Shared leases, replay and retirement

Each direct eye follows idle -> published key 1 -> consumer-held key 1 ->
flushed/released key 0. Both consumer leases cover stereo draws, including
cross-eye sampling, and the optional post-blit preservation copies.
`SharedReadRelease` covers early compose exits and releases acquired eyes even
if the other eye fails. No producer callback occurs under these leases; they
end before another submit, pose wait or replay interval. The consumer flushes
before releasing key 0, ordering future producer writes after its queued reads.
Deferred finish is FIFO before the next wait/submit.

`EyeCapture::preserveReplay` copies both eyes only after a successful fresh
stereo blit with resubmit enabled. Old validity is cleared before its first
write. Promotion also saves views, origin, space, reference, placement, zoom,
bounds and color interpretation. Repeated withheld frames read that private
pair, independent of a partial shared publication. Replay reads and replacement
writes use the same consumer immediate context.

Unused publications retire by consumer acquire/release without a producer
callback or replay copy, on the next pose wait or empty finish. Metadata reset
cannot hide them. Resize/reformat requires retirement and consumer drain before
replacement. Acquire timeouts retain pending work for bounded retry/retirement;
terminal acquire/release/device faults poison the common transport. Close
drains stereo and retires published/held eyes without a producer callback; a
terminal fault retains the failed generation.

Direct sampling uses TYPELESS RGBA8/BGRA8 surfaces with typed sRGB/UNORM views;
copy-only skybox transport retains UNORM. Allocation/open failures propagate.
Hardware support still needs qualification against Microsoft's [extended shared
Texture2D
requirements](https://learn.microsoft.com/en-us/windows/win32/direct3d11/direct3d-11-1-features#extended-support-for-shared-texture2d-resources)
and [typed SRV
rules](https://learn.microsoft.com/en-us/windows/win32/api/d3d11/nf-d3d11-id3d11device-createshaderresourceview).
[AcquireSync](https://learn.microsoft.com/en-us/windows/win32/api/dxgi/nf-dxgi-idxgikeyedmutex-acquiresync)
must return exactly `S_OK`; positive timeout/abandoned results are failures.

### Allocation estimate and evidence limits

Relative to #372's two shared plus four private eye allocations, #373 keeps two
shared plus two private replay allocations. The current capture aliases the
shared output; it is not another pixel allocation. The estimated delta is two
RGBA8 2700x2700 textures: 2 x 2700 x 2700 x 4 = **58,320,000 bytes (55.6
MiB)**, excluding driver overhead. No measured saving is claimed. With
`resubmitEnabled=1`, one consumer copy per complete fresh eye remains, moved
after stereo blit. Disabled resubmit and withheld replay do not make that copy.
Timing collection accepts post-blit phases and absent-copy frames without
inventing work; duplicate/missing required phases invalidate samples.

The December 9 audit recorded portable frame/queue/transport results of 19/85/9
checks and 19 caught behavior mutants, following API-level failing baseline
builds. Those are historical results, not new hardware evidence. [Native
Windows validation at
`9359db2f`](https://github.com/characterecho-sean/ed-unofficial-patch/actions/runs/48619962415/job/149415846118)
later passed, including 468 shared-texture checks with clean D3D11 debug layers
after moving execution to the quiet phase. That pass supports a contention
hypothesis without proving earlier capture refusals' cause. Hardware TYPELESS
sharing, transition/replay flights and controlled VRAM/GPU measurements remain
pending as listed in Status. #372 must merge before the pending rebase onto
`development`; neither PR is merged by this audit.
