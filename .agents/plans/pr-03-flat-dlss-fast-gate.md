# PR 3 (#362): perf(dx11): add minimal flat-DLSS fast gate to trim on-foot CPU overhead (refs #215)

> **Draft scaffold (code-empty):** This branch starts from `upstream/development` (`951bb20d`) and currently contains only this agent working plan (zero production code changes). Collaborators and agents can commit directly on `perf/dx11/215-flat-dlss-fast-gate` and remove or finalize this file before marking the PR ready for review (`.agents/**` is `export-ignore`).

## Scope & Goal

Deliver a minimal, low-risk DX11 render-thread CPU and pre-resolve GPU cut for flat DLSS on draw-heavy on-foot scenes (refs #215), intentionally scoped to avoid a throwaway full rewrite of all 44 D3D11 context hooks ahead of the DX12 backend switch.

## DX11 -> DX12 Transfer Contract

Intentionally minimal DX11-only change (kept small and surgical because DX12 is coming soon; design policy on lightweight flat DLSS motion still transfers).

## Stack & Cross-Links

| Slot | PR | Branch | Base | Prerequisites | Status |
|---|---|---|---|---|---|
| PR 1 | #360 | `feat/dlss/preset-e-and-drs-override` | `development` | None (independent) | Draft scaffold (code-empty) |
| PR 2 | #361 | `feat/upscaler/flat-exact-render-scales` | `development` | None (independent) | Draft scaffold (code-empty) |
| PR 3 | **#362 (this PR)** | `perf/dx11/215-flat-dlss-fast-gate` | `development` | None (independent; refs #215; requires 60s `flat_cpu_timing = on` capture first) | Draft scaffold (code-empty) |
| PR 4 | #363 | `refactor/dx12/shared-fg-host-bridge` | `development` | None (independent; **foundation branch for PR 5 (#364), PR 7 (#366), PR 9 (#368)**) | Draft scaffold (code-empty) |
| PR 5 | #364 | `feat/xess/decouple-fg-from-xess-sr` | `refactor/dx12/shared-fg-host-bridge` | Stacked on **PR 4 (#363)** (`refactor/dx12/shared-fg-host-bridge`) | Draft scaffold (code-empty) |
| PR 6 | #365 | `chore/dlss/fetch-streamline-sdk` | `development` | None (independent; CODEOWNERS; **SDK prereq for PR 7 (#366)**) | Draft scaffold (code-empty) |
| PR 7 | #366 | `feat/dlss/streamline-dlss-g-frame-gen` | `refactor/dx12/shared-fg-host-bridge` | Stacked on **PR 4 (#363)**; requires **PR 6 (#365)** (`chore/dlss/fetch-streamline-sdk`); coordinates with upstream `#271` (NVIDIA Reflex) | Draft scaffold (code-empty) |
| PR 8 | #367 | `chore/fsr4/fetch-fidelityfx-fg-sdk` | `development` | None (independent; CODEOWNERS; **SDK prereq for PR 9 (#368)**) | Draft scaffold (code-empty) |
| PR 9 | #368 | `feat/fsr4/fidelityfx-frame-gen` | `refactor/dx12/shared-fg-host-bridge` | Stacked on **PR 4 (#363)**; requires **PR 8 (#367)** (`chore/fsr4/fetch-fidelityfx-fg-sdk`) | Draft scaffold (code-empty) |

## Existing Owners to Reuse (`CODING_STANDARDS.md`: One Owner)

- `src/d3d11/flat_runtime.cpp` (flat draw gate, offscreen fast path, foreground motion trigger)
- `src/d3d11/engine_velocity.cpp` (MRT6 pool-family substitution, snapshot copies, flat overlay guard)
- `src/d3d11/flat_foreground_motion.h` (`capture` / `prepareH` state save/restore)
- `src/d3d11/vscreen.cpp` (`hookedDrawIndexed` flat fast-exit ordering)

## Config / Policy Gate (`CONTRIBUTING.md`)

- Per `CONTRIBUTING.md`, a fix that always helps gets no toggle. Only propose a user-facing speed-vs-motion-accuracy option in `#215` if measurements show a visual trade-off.
- CODEOWNERS impact: **No**

## Explicit Non-Goals

- Do not rewrite all 44 `ID3D11DeviceContext` hooks or touch any VR draw path.
- Do not fold in ship `HDR HUD depth-stencil seed` (separate adjacent issue).

## Validation & Flight Checklist

- [ ] Prerequisite before coding: capture one 60 s on-foot flat log with `F8 > Debug > CPU timing in the log = on` (`advanced.flat_cpu_timing = on`) to pin exact `cpu-pre` buckets.
- [ ] Red-before-green unit tests in `tools/flat_temporal_test/` pinning the new fast-gate invariants.
- [ ] Full `Native Windows build` CI workflow + before/after on-foot flat flight log proving `cpu-pre` reduction without ghosting regressions.
- [ ] Light gates: `python3 tools/check_status_blocks.py --self-test && python3 tools/check_status_blocks.py && python3 tools/check_agent_material.py --self-test && python3 tools/check_agent_material.py`
- [ ] Report every check run, exact commit SHA, and every skipped check with its reason.
