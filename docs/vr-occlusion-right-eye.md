# VR right-eye occlusion culling (MOC slot 1)

## Status

- **State (2026-12-10): OPEN -- retargeted to 337337 on `fix/vr/occlusion-right-eye-slot` (PR #356), per-view literal-slot-0 `TestSphere` sites routed, awaiting VR headset flight.**
- **Origin:** Discovered while investigating GitHub issue #343 (`edvr-logs-20261207-112905.zip`, ED-UP `v0.23.0` `6B025D2A`, Elite build `334925`, RTX 3090, SteamVR/OpenXR `2468x2740`/eye). That bundle ruled out ED-UP station/concourse culling (`fix.optimized_stations = off`, `diag.concourse_cull = auto: off`, `fix.skip_rooms_behind_doors = off`, `0` vertex-resync repairs over `12,609,006` flushes) and led to auditing Elite's `RenderOcclusionSystem` (Intel MaskedOcclusionCulling). The flat+VR Fleet Carrier doorway exemption is tracked separately in PR #355; this arc covers Elite's VR-only stereo occlusion bug.
- **Root cause (337337):** In VR stereo, `occ_update` already allocates, clears, and rasterizes Intel MOC buffers for both eyes (`slot 0` = `MainView_Primary` left eye, `slot 1` = `MainView_Secondary` right eye) and copies each eye's `0x2F0`-byte camera block into `occSys + slot * 0x2F0 + 0x1DD0`. Three query-side defects leave `slot 1` unused:
  1. `mapViewMaskToOccSlot` returns `0` for any main-view mask with `(edx & 3) != 0`, with no return path for `1`. Every right-eye query through it tests against `slot 0` (the left eye's MOC buffer).
  2. All three occlusion test routines (`TestMinMaxAABB`, `TestBox`, `TestAABB`) branch on `slot == 0` instead of `slot < 2` when selecting perspective `Proj8` vs orthographic `Proj8_nonzero`.
  3. Two per-view `TestSphere` wrappers (Site 1, 14 direct callers passing `[cullView + 0x688]`; Site 2, 8 worker-job callers whose `JobBuilder` copies `[cullView + 0x688]` into `[jobCtx + 0x34]`) bypass `mapViewMaskToOccSlot` and pass literal `slot = 0`. Three remaining literal-slot-0 callers have no `cullView + 0x688` flags in scope and are documented as known gaps below.
- **Proven matrix path:** `Proj8` is a pure 4-argument SIMD helper `(outCorners=rcx, outW=rdx, inCorners=r8, mat4x4=r9)` with no slot or global reads; `TestMinMaxAABB`, `TestBox`, and `TestAABB` index `occSys + slot * 0x2F0 + 0x1DD0` for `r9` before the `slot == 0` branch and pass `slot` to `backend->TestRect` (`vtable + 0x50`) after it.
- **What ships:** `src/d3d11/vr_occlusion_eye_core.h`, `src/d3d11/vr_occlusion_eye_hook.h/.cpp`, `tools/vr_occlusion_eye_test/vr_occlusion_eye_test.cpp` (`:rig_vr_occlusion_eye_test`). Guarded by `fix.vr_right_eye_occlusion = on | off` (VR-only, default `on`, live toggle in `edup.ini` and the F8 Fixes page). Stands down cleanly on flat-only installs or unknown builds.
- **Ruled out:** `fix.optimized_stations`, `diag.concourse_cull`, `fix.skip_rooms_behind_doors`, and stale vertex buffers (all off or zero in the `#343` reproduction log). Also ruled out: distinguishing eyes via `[RenderView + 0x18]` bit `0x2` (both `MainView_Primary` and `MainView_Secondary` share bit `0x1`; their unique 64-bit `viewBit` at `[RenderView + 0x8E0]`, copied to `[cullView + 0x570]`, distinguishes them).
- **Retarget evidence and open limits:** All 14 byte pins and 14 layout constants were verified against the 337337 executable; the RVA table lives in `src/d3d11/vr_occlusion_eye_core.h` and [build-337337.md](build-337337.md). Direct `cullView + 0x688` readers inspected on 337337 use bits `0-1`, `3`, `4-14`, `19`, and `20-23` (`0xF00000`) and do not read bit 31, but whole-binary alias/indirect-pointer safety for bit 31 and runtime VR stereo behavior remain unproved until flown.
- **Next flight:** VR headset flight on build `337337` confirming: (a) `vr occlusion eye: first VR stereo frame routed right eye (viewBit 0x...) to MOC slot 1`, (b) 10-minute heartbeat counters showing active `Proj8` (`MinMax/Box/AABB`) and per-view `TestSphere` (`Site1/Site2`) routing, (c) live `fix.vr_right_eye_occlusion = on` vs `off` comparison in front of Fleet Carrier bulkheads, doorways, and station geometry with no right-eye popping or missing geometry.

## Root cause (build `337337`)

Build-bound RVAs for every function and call site below live in `src/d3d11/vr_occlusion_eye_core.h` and [build-337337.md](build-337337.md).

Elite's software occlusion system (`RenderOcclusionSystem`) wraps Intel MaskedOcclusionCulling (`RenderOcclusionMaskedBackend`) with 10 fixed slots (`stride 0xA0`, slot-ready byte at `backend + slot * 0xA0 + 0xC0`):

- `slot 0`: `MainView_Primary` (left eye in VR, sole main view in flat).
- `slot 1`: `MainView_Secondary` (right eye in VR).
- `slots 2..9`: shadow cascades (orthographic views).

In VR stereo, the rasterization side already handles both eyes:

- `occ_update` loops over both main views (`viewMgr + 0x90` and `viewMgr + 0x98`, reading each `RenderView` at `wrap + 0x48` and its unique 64-bit `viewBit` at `RenderView + 0x8E0`), copies each view's `0x2F0`-byte camera block into `occSys + slot * 0x2F0 + 0x1DD0`, ORs each view's `viewBit` into `[occSys + 0x68]`, and synchronously calls `backend->BeginView(slot)` (`vtable + 0x38`), which sets `*(uint8_t*)(backend + slot * 0xA0 + 0xC0) = 1`.
- The inspected `BeginView` and `occ_update` paths compare `slot < 2` for perspective main views.

The query side breaks stereo in three places:

1. **`mapViewMaskToOccSlot` collapses all main views to `slot 0`.** `mapViewMaskToOccSlot` tests `dl & 0x3` and returns `0`, with no branch capable of returning `1`. Every right-eye occlusion query through `mapViewMaskToOccSlot` therefore projects and tests against `slot 0` (the left eye's buffer), causing stereo-disparity false occlusion culls in the right eye near occluder edges. Live equality of the two main-view masks on 337337 will be confirmed by the first-routed log line and nonzero tagged-view counter during the VR flight.
2. **`TestMinMaxAABB`, `TestBox`, and `TestAABB` treat `slot != 0` as orthographic.** All three routines test `slot == 0` (`test ebx, ebx` in `TestMinMaxAABB` and `TestBox`; `test edi, edi` in `TestAABB`) to choose between perspective `Proj8` and orthographic `Proj8_nonzero`. These three sites are the only callers of `Proj8_nonzero` in build `337337`. Returning `slot 1` without also routing `slot == 1` to `Proj8` would project right-eye bounds through the orthographic shadow path.
3. **Per-view `TestSphere` callers bypass `mapViewMaskToOccSlot` with literal `slot = 0`.** Auditing all direct callers of `TestMinMaxAABB`, `TestBox`, `TestAABB`, and `TestSphere` in build `337337` turns up five call sites that pass a hardcoded `slot = 0` (`xor edx, edx`). Two of them run per view with `[cullView + 0x688]` available and are now routed by this fix; the other three have no `cullView + 0x688` flags in scope and remain documented known gaps (see table below).

## Proof that `Proj8` uses slot 1's own matrices

A natural concern when redirecting `slot == 1` from `Proj8_nonzero` to `Proj8` with unmodified arguments is whether `Proj8` reads slot 0's matrices internally. Inspection of build `337337` confirms it does not:

1. **`Proj8` is a pure 4-argument SIMD helper.** It takes `(outCorners=rcx, outW=rdx, inCorners=r8, mat4x4=r9)`. It loads the 8 input box corners from `[r8 + 0x00..0x70]` and the 4 rows of the 4x4 matrix from `[r9 + 0x00..0x30]`, transforms the 8 corners with perspective division (`1/w`), writes the 8 projected corners to `[rcx + 0x00..0x70]`, and writes the clip-space `w` vectors to `[rdx]`. It reads no global camera state, no `occSys`, and no slot index. The only difference between `Proj8` and `Proj8_nonzero` is perspective divide vs orthographic projection; both consume the exact same four register arguments.
2. **`occ_update` populates `occSys + slot * 0x2F0 + 0x1DD0` per slot.** Inside `occ_update`, the per-view loop computes `cam = occSys + slot * 0x2F0 + 0x1DD0` and copies that slot's camera struct (view matrix at `cam + 0x170..0x1A0`, projection matrix at `cam + 0x1B0..0x1E0`, view-projection matrix at `cam + 0x1F0..0x220`) for every active slot, including `slot 1` (`MainView_Secondary`).
3. **All three test functions index `cam = occSys + slot * 0x2F0 + 0x1DD0` before the `slot == 0` branch and pass `slot` to `backend->TestRect` (`vtable + 0x50`) after `Proj8` returns:**
   - **`TestMinMaxAABB`:** holds `slot` in `ebx` and `occSys` in `rdi`. It computes `cam = occSys + slot * 0x2F0 + 0x1DD0`, refreshes `cam + 0x1F0` (`viewProj`) if dirty, passes `r9 = cam + 0x1F0` to `Proj8` / `Proj8_nonzero`, and then passes `edx = ebx` (`slot`) to `backend->TestRect`.
   - **`TestBox`:** holds `slot` in `ebx` and `occSys` in `rdi`. It computes `cam = occSys + slot * 0x2F0 + 0x1DD0`, refreshes `cam + 0x1F0` (`viewProj`) if dirty, multiplies the OBB's world matrix by `cam + 0x1F0..0x220` into local stack memory `[rsp + 0x20..0x50]`, passes `r9 = rsp + 0x20` to `Proj8` / `Proj8_nonzero`, and then loads `rcx = [occSys + 0x60]` (`backend`) and `edx = ebx` (`slot`) for `backend->TestRect`.
   - **`TestAABB`:** holds `slot` in `edi` and `occSys` in `rsi`. It computes `cam = occSys + slot * 0x2F0 + 0x1DD0`, transforms the AABB center by `cam + 0x170..0x1A0` (view matrix), builds the 8 view-space corners, refreshes `cam + 0x1B0` (`proj`) if dirty, passes `r9 = cam + 0x1B0` to `Proj8` / `Proj8_nonzero`, and then passes `edx = edi` (`slot`) to `backend->TestRect`.
   - **`TestSphere`:** broadcasts the sphere radius and immediately forwards `rcx` (`occSys`) and `edx` (`slot`) untouched to `TestAABB`, so routing `edx = 1` at `TestSphere` call sites automatically runs `TestAABB` through slot 1's view/projection matrices and perspective `Proj8`.

Forwarding `slot == 1` to `Proj8` with untouched registers therefore projects right-eye bounds using the right eye's own view and projection matrices and tests the resulting screen rectangle against the right eye's own MOC buffer (`slot 1`).

## Literal-slot-0 occlusion callers (routed vs known gaps)

An exhaustive direct-caller scan of `TestMinMaxAABB`, `TestBox`, `TestAABB`, and `TestSphere` on build `337337` found five call sites that pass a literal `slot = 0` (`xor edx, edx`) instead of calling `mapViewMaskToOccSlot` (exact RVAs in [build-337337.md](build-337337.md)):

| Caller role | Target | Status | Reason / mechanism |
|---|---|---|---|
| **Site 1** (per-view `TestSphere` wrapper) | `TestSphere` | **Routed** | All 14 direct callers pass `r8d = [cullView + 0x688]`; the wrapper tests `r8b & 1` and ignores the upper bits. A `CodeHook` entry stub spills `r8d` into the wrapper's unused x64 ABI `r8` home slot (`[rsp + 0x18]` at entry, untouched through `push rbx; sub rsp, 0x50` and its virtual bounds call), and its `call TestSphere` displacement redirects through a stub setting `edx = [rsp + 0x78] >> 31`. |
| **Site 2** (worker-job `TestSphere` wrapper) | `TestSphere` | **Routed** | Called from all 8 worker job classes, every one of which is constructed exclusively inside `JobBuilder`. `JobBuilder` copies `[cullView + 0x688]` into `[jobCtx + 0x34]` (passed to Site 2 in `rcx` and preserved in `rbx`), where stock job bodies never read it. Redirecting Site 2's `call TestSphere` displacement through a stub sets `edx = [rbx + 0x34] >> 31` with no extra `CodeHook`. |
| **Gap 1** (stride-`0x580` visibility-array `TestAABB` pass) | `TestAABB` | **Known gap (stock slot 0)** | Sole caller loops over a stride-`0x580` array writing per-entry visibility bytes at `entry + 0x124`; no `cullView + 0x688` flags or eye index is in scope. |
| **Gap 2** (single-descriptor camera `TestAABB` helper) | `TestAABB` | **Known gap (stock slot 0)** | Sole caller tests a standalone camera/matrix descriptor gated on a global enable byte; no `cullView` or eye index is in scope. |
| **Gap 3** (double-precision world-space `TestBox` pass) | `TestBox` | **Known gap (stock slot 0)** | Sole caller converts double-precision world bounds against a dedicated `0x400`-byte view block; no `cullView + 0x688` flags are in scope. |

All three known gaps keep stock slot-0 behavior (no regression). If a VR flight still shows right-eye culling in a scene driven by one of those three passes, they are the first candidates for a follow-up investigation.

## Patch design and off switch

1. **Identity and pin gate:** Requires the 337337 PE identity in `vr_occlusion_eye_core.h` and exact byte matches across all 14 pins (`occ_update`, `copyCullView`, `copyCullView`'s `cullView + 0x688` / `cullView + 0x570` copy block, `mapViewMaskToOccSlot`, all three `Proj8_nonzero` branches, `Proj8`, `Proj8_nonzero`, `JobBuilder`'s `[cullView + 0x688]` copy, Site 1's prologue and `call TestSphere` block, and Site 2's prologue and `call TestSphere` block, verifying that both Site 1 and Site 2 resolve to `TestSphere`). Any mismatch or flat-only install scope stands down with zero bytes patched.
2. **W^X near-module allocation:** One 8 KiB allocation within +/-2 GiB of all hooked sites (`INT32_MAX - 32 MiB` search margin covering the ~14.6 MiB span). Page 0 holds the two 44-byte `CodeHook` relays, Site 1's 19-byte entry stub, the `mapViewMaskToOccSlot` stub, the three `Proj8` dispatch stubs, and the Site 1 and Site 2 `TestSphere` call stubs, and is sealed `PAGE_EXECUTE_READ` before any inline patch is written. Page 1 stays `PAGE_READWRITE` for the five 1-byte telemetry flags (`seenMinMax`, `seenBox`, `seenAabb`, `seenSite1`, `seenSite2`) so RIP-relative stores stay within 4 KiB.
3. **Right-eye tagging via bit 31 (`0x80000000`) on `[cullView + 0x688]`:**
   - **Observed direct-offset readers (build `337337`):** Direct `[cullView + 0x688]` reads across the renderer and culling paths test bits `0-1`, `3`, `4-14`, `19`, and `20-23` (`0xF00000`, checked at three `JobBuilder` / cull-setup sites listed in [build-337337.md](build-337337.md)). None of those direct readers inspects bit 31, and the full-dword copy into `[jobCtx + 0x34]` inside `JobBuilder` has no stock reader in the 8 worker job bodies (it is now read for bit 31 by Site 2's stub).
   - **Audit limit:** This direct-offset inventory lowers collision risk, but does not statically prove bit 31 is unread through every aliased or indirect pointer path. Live VR flight testing (and the instant `fix.vr_right_eye_occlusion = off` fallback below) remains required before merge.
   - `occUpdateDetour` verifies after each frame's update that `fix.vr_right_eye_occlusion` is `on`, VR is active, `[backend + 0x160] == 1`, `rightBit != 0 && rightBit != leftBit`, and `([occSys + 0x68] & rightBit) != 0`, publishing `rightBit` (or `0` otherwise).
   - `copyCullViewDetour` tags `[cullView + 0x688] |= 0x80000000` only when `[cullView + 0x570] == rightBit` and flags are a main view (`(flags & 0x3) != 0 && (flags & 0x7FF0) == 0`).
4. **Live off switch (`fix.vr_right_eye_occlusion = on | off`):** Read at startup in `vrOcclusionEyeInstall` and polled once a second in `vrOcclusionEyePoll`, exposed in `edup.ini` under `[fix]` and on the F8 Fixes page (`Right-eye occlusion culling`). Setting it to `off` immediately closes `g_relayGate` (`0`) and clears `g_liveRightBit` (`0`), stopping all bit-31 tagging so `mapViewMaskToOccSlot` returns `0`, Site 1 and Site 2 pass `slot = 0` (`flags >> 31 == 0`), and all three `Proj8_nonzero` stubs forward straight to `Proj8_nonzero` (identical to stock behavior, no restart needed).
5. **Independence from PR #355:** PR #355 hooks `TestBox` entry, `TestSphere` entry, and `kinematic_eval_hook`. This PR hooks `occ_update`, `copyCullView`, Site 1 entry, `mapViewMaskToOccSlot`, and five mid-body 4-byte `call` displacements (the three `call Proj8_nonzero` sites and Site 1 / Site 2 `call TestSphere`). `TestSphere`'s entry bytes are intentionally not pinned, and Site 1 / Site 2 stubs jump to `TestSphere` entry, so both PRs compose cleanly in either install order with zero byte overlap.

## Flight verification checklist

Before merging PR #356, fly a VR headset session on Elite build `337337` and record headset, VR runtime (OpenVR / Oculus LibOVR / OpenXR), and per-eye render resolution:

1. Confirm install line: `vr occlusion eye: installed (build 337337 ... all 14 occlusion-slot pins verified); fix.vr_right_eye_occlusion = on (...)`.
2. Confirm first-frame routing line: `vr occlusion eye: first VR stereo frame routed right eye (viewBit 0x...) to MOC slot 1`.
3. Confirm 10-minute heartbeat shows non-zero `stereo frames`, non-zero `right-eye cull views tagged`, and active slot-1 routing counters (`slot-1 perspective Proj8 reached (MinMax=..., Box=..., AABB=...), per-view TestSphere routed (Site1=..., Site2=...)`; note `TestMinMaxAABB` has no direct `call` callers in build `337337`, while `Box`, `AABB`, `Site1`, and `Site2` are the direct call paths).
4. Toggle `fix.vr_right_eye_occlusion` live between `on` and `off` in the F8 Fixes page while viewing Fleet Carrier corridor bulkheads, doorways, and station geometry in VR; confirm no right-eye popping, holes, or missing geometry when `on`.
