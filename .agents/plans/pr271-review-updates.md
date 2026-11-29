# PR 271 review follow-up

## Status

The owner authorized implementing the review fixes, validating the resulting
binary, and then running guided physical-headset tests: Bigscreen Beyond
first, Steam Frame second. This plan addresses the
[review of c399e0ef](https://github.com/characterecho-sean/ed-unofficial-patch/pull/271#pullrequestreview-6102464082).
Final validation and headset results remain pending until recorded below.

## Implementation order and acceptance criteria

1. Synchronize with current upstream `main`, preserving the shared branch's
   history. Resolve `docs/settings-menu.md` by keeping both the upstream menu
   changes and the Reflex documentation. No changes to upstream `main`.
2. Make a native VR session started with `fix.nvidia_reflex=off` inert for
   Reflex: no engine-hook installation, passive message-hook installation,
   PCL initialization, NVAPI load, Sleep, or Reflex markers. Allow saving On
   for the next session and clearly report when a restart is required.
   Switching an initialized session back to Off withdraws only owned driver
   policy and stops normal Reflex work; bounded withdrawal cleanup remains.
   Flat pauses processing until fresh VR frame admission. Off and paused
   paths avoid Reflex texture metadata work after bounded owned cleanup.
3. Tie PCL shutdown to session shutdown, without relying on `WM_QUIT`. Bound
   the worker wait and retain resources safely if the worker has not exited.
   Test repeated starts/stops and timeout behavior without stale-worker reuse.
   Bind delayed markers and pending pings to captured processing admissions.
4. Use `sdk_paths` for the Reflex fetcher's shared default and the established
   environment / checkout / EDUP / legacy EDVR build lookup. Fetch explicitly
   during setup, never from either build entry point. An absent SDK compiles
   with `EDUP_HAVE_REFLEX_PCL=0` and stages no notice. Preserve package licence
   enforcement when PCL is present. Cover explicit disable and stale notices.
5. Remove Reflex notice transactions from new developer installs. Preserve
   narrow compatibility for restoring existing receipts containing the notice.
   Keep archive and launcher-manifest distribution checks in `package_native`.
6. Document all five engine hooks in `docs/game-binary-map.md`: function,
   binding file, and re-find procedure. Put numeric build-bound locations only
   in the source and `docs/build-334925.md`.
7. Remove the 64-session exhaustion while preserving stale-callback rejection.
   Submit must use the same published pose sequence as WaitGetPoses. Add
   focused lifetime and source-identity regressions through owner capture.
   Require an acknowledged source for each Submit and preserve replacement
   texture stamps when a stale provider or callback is refused.
8. Correct the PR description: the latency tables are historical automated
   virtual-HMD measurements from a working tree based on `f09604f8`, with
   temporary keyboard instrumentation removed from this PR. The clock starts
   at arm publication before `SendInput`. The historical resolver count does
   not validate the five Reflex hooks. Describe that count as a source audit,
   not executable address admission. Retain the original numbers and limits.
9. Use ED-UP/EDUP naming for identifiers introduced by this PR. Update the
   new Reflex-only paired-module export, types and build/test macros together.
   Preserve all pre-existing upstream namespaces, ABI names, artifact names
   and intentional legacy cache fallbacks. Do not rename other features.

## Validation gates

- Run focused regressions against the unfixed code and then the fixed code.
- Run relevant tool self-tests, documentation gates, and the full native
  Windows validation build for the final source. Record source identity,
  commands, results, and unavailable checks; compile-only is not validation.
- Validate SDK-present and SDK-absent builds and package notice behavior.
- Obtain three independent final agent reviews after required validation.
- Commit the validated source, promote clean DLLs through the matching build
  receipt, and verify installation using `install_edup.py`.
- Push the existing feature branch and check the exact-head CI. A maintainer
  must approve first-time-contributor workflows when GitHub requires it.
- Do not merge the PR: the maintainer owns integration and releases.

## Guided physical-headset tests

Use the same final DLLs for both headset passes. Record commit, DLL hashes,
headset, host GPU/driver, runtime, refresh rate, per-eye resolution, upscaler,
and ED-UP mirror source. Separate user observations from log evidence.

1. Start a fresh session with Off. Verify normal VR and absence of Reflex
   startup, NVAPI, Sleep and markers attributable to this integration.
2. Save On, restart the VR/game session when required, and enter a repeatable
   training scenario. Verify `installed_build_334925`, `full_boundary=1`,
   accepted source-qualified frames, and driver mode/readback where supported.
3. Observe cockpit text, both eyes, head turns, normal controls, and menu use.
   Exercise On, On + Boost, and Off, checking owned withdrawal and stability.
4. Exit normally, verify bounded PCL cleanup, and restart to check recovery.
5. Repeat with Steam Frame. Identify whether the game uses a streamed NVIDIA
   host or a native non-NVIDIA route; interpret Reflex availability accordingly.

These flights establish compatibility and runtime admission, not optical
latency or a new performance improvement. Earlier physical-headset testing
reported by the owner is separate from this final-DLL evidence.
