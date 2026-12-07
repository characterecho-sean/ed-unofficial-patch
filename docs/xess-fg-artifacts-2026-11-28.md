# XeSS-FG artifacts in the flat profile: UI ghosting, HUD trails, holo-ads — 2026-11-28

## Status

- **State (2026-12-05):** the HUD-less fix is built and flown (Flights 50-57).
- **Reported (flat, XeSS-FG on):**
  - S1, S2: side panels, the docked starport menu (Flight 31), terminals.
  - S3: full-screen menus ghost on a focus move: entries fly up and swap.
  - S4: the ship HUD trails, or nearly vanishes, while the ship rotates.
  - S5: holo-adverts moving sideways, or near the screen edge, show artifacts.
  - S6: the Vista Genomics force field, the Restricted Area banners (Flight
    28), the docking slot's holo arrows (30) and pad numbers drag and smear.
  - S7: main menu and Continue cards: a focus move leaves orange splashes.
  - S8: animated holo ads (Flight 33) and scrolled terminal lists (62) smear.
  - S9: the ship boarding circle's light wall: faint artifacts by eye.
  - S10: visor lines and droplets, a cockpit holo bobblehead (43): smear on turns.
  - S11: stars on a fast turn trace a polygon (by design). S12: NPCs ghost (23).
  - S13: on-foot labels (NPCs, tools, others) tear and jump under frame gen.
  - S14: strafing past a parked SRV, its edge snaps as it comes into view.
  - S15: the Genetic Sampler ghosts on the sky, most as it is raised or lowered.
  - S16: radar contacts smear. S18: the SRV panels' backdrop drags on a drive.
  - S17 (with the HUD-less fix): on foot, radar and compass dragged the scene.
  - S19: after a load into a settlement, frame generation stays off.
  - S20: a planet's surface and scanner overlay smear in supercruise.
- **A1 (S1, S4, S13, part of S2-S3):** UI interpolated. CONFIRMED (Flight 50).
  Fix (## Design): HOLD the HUD while the view is still, FOLLOW it while it
  turns. Clean at 1.0 degree per frame (Flight 54). Risks A3, A4: not seen.
- **A8 (S17):** see-through HUD dragged (Flight 57). Fixed by the on-foot replay.
- **Open hypotheses:**
  - A2 (S2, S3, S7): frame generation stays on under full-screen UI (Intel's
    guide says off). Supported: generated frames show what no frame had.
  - A5 (S1, S3, S7): menu content moves in generated frames, from our vectors
    (A5a) or XeSS-FG's own image motion (A5b, fits better).
  - A7 (S1): the taken HUD's bloom halo is fed back into the scene, so it
    stays in the resolve input and in a HUD-less image (Flights 16, 31).
  - A6 (S4): with the resolve above display size (game supersampling), the
    UI layer refuses every frame (`door-refused-size`), so the HUD goes
    through XeSS-SR's history and smears. CONFIRMED (Flight 14).
  - B1 (S5): the ads have no depth. CONFIRMED (Flights 7, 9): they smear with
    XeSS-SR alone. Each is a dark pass (95D01BA6/067CBE05), then a colour pass.
  - B3 (S6, S9): no depth of its own, so generated frames warp it with the
    background's motion. CONFIRMED (Flights 2-3, 13, 28, 30).
  - B4 (S8): content moves on a surface with depth, with no motion (10, 33, 62).
  - B5 (S10): the visor is head-locked but its pixels carry the world's
    motion. CONFIRMED (Flight 20). The droplets are likely the same draw.
  - B6 (S12): the NPC is skinned records with no marker, so it takes the
    camera term, 0 for a still camera. CONFIRMED (Flight 23, 2026-12-05).
  - B7 (S14): a stale slot with an off-screen previous place gets motion 0 (29).
  - B8 (S15): the claw's identical prongs match each other's priors and are
    refused as `ambiguous`, motion 0. CONFIRMED (Flight 47, 2026-12-04).
  - B9 (S16): radar contacts carry the dash's motion. CONFIRMED (Flight 55).
  - B10 (S18): the game's backdrop quad has the ground's depth and motion.
  - B11 (S13, with the fix): labels in the UI texture step at the rendered rate.
  - B12 (S20): planet pixels get the camera term with no supercruise travel.
  - C1 (S19): the probe refuses settlement frames (second camera). Inferred.
- **Ruled out:** B2 (B1 where an advert enters, Flight 7). **Issues:** A6 is #260.
- **Keys:** `hotkey.blend_probe` in flat (T2, TEMPORARY, leaves with this
  arc), `advanced.xess_fg_debug_view` (T3, a lasting Debug-tab row) and
  `advanced.xess_fg_hud_motion_threshold` (lasting, no menu row).
- **Next flight:** PR 341's review fixes with frame generation: on foot, and
  the cockpit HUD with `fix.hud_antialiasing` light and sharp.

## Environment

- Flat profile only: XeSS-FG does not run in VR.
- XeSS-SR with XeSS-FG (`fix.xess_frame_generation = on`), Borderless or
  Windowed mode. The generated frame count is 1, 2 or 3. Flight 2 recorded
  3. Record it on every flight, because the HUD fade of S4 grows with it.
- XeSS-FG 1.3.1.78 from SDK 3.0.2 (`tools/fetch_xess.py`).
- The flat UI layer (`fix.ui_quality`, default 100 in flat) must be on for
  the HUD-less mode: with it off, the HUD is in the scene, and a snapshot at
  the output copy holds the HUD too.

## Triage

| Symptom | Hypothesis | Evidence that decides it | Needs |
|---|---|---|---|
| S1 side panels | A1 | Known from code and design. The HUD-less flight confirms it. | the fix |
| S4 HUD trails and fade | A1 | Same as S1. The fade grows with the generated frame count. | the fix |
| S2 terminals | A1, A2 | `xess-fg: frame generation enabled/disabled ... <reason>` at a terminal. The draw census at a terminal. | the HUD-less flight |
| S3 Mission board | A1, A2, A5 | The same two, at the Mission board. The `motion` plane under the board while the focus moves. | the HUD-less flight |
| S5 holo-ads | B1 | Answered (Flight 7): smearing with XeSS-SR alone. The ads draw with the force field's pair and have no depth. Ruled out: B2, because the edge strip is B1. | the B1/B3 fix |
| S6 force field | B3 | Already known: XeSS-SR alone is clean. The field's hash, and the depth and motion under it. The dragged frame count. | the B1/B3 fix |
| S7 main menu cards | A1, A2, A5 | Already known: frame generation off removes it. The debug view (T3) on `tag` or `generated_only` while moving between cards: the splashes only on generated frames. The `xess-fg: frame generation enabled` line on the main menu. | the HUD-less flight |

Why A1 explains S4's fade: in a generated frame, XeSS-FG blends warped
samples from the frames on each side. For a HUD pixel, those samples come
from where the world moved, so the background shows through. At 3x or 4x,
most of the frames on screen are generated, so the HUD looks faint.

Why A2 matters even with A1 fixed: Intel's guide (`doc/xess_fg_developer_guide_english.md` in `intel/xess` v3.0.2,
## UI Handling) says "Disable frame
generation when displaying full-screen menus or loading screens to minimize
artifacts". The bridge disables generation only on a present without tagged
inputs, and XeSS-SR still tags inputs under the Mission board if the scene
renders behind it.

## Design: the HUD-less mode

What XeSS-FG offers (from `xefg_swapchain.h`, SDK 3.0.2):

| Mode | Interpolates | UI from | Needs |
|---|---|---|---|
| `NONE` (today) | the back buffer | nothing | nothing |
| `BACKBUFFER_UITEXTURE` | the back buffer | a UI texture with alpha | UI texture |
| `BACKBUFFER_HUDLESS` | the HUD-less colour | the back buffer minus the HUD-less colour | HUD-less colour |
| `HUDLESS_UITEXTURE` | the HUD-less colour | a UI texture with alpha | both |
| `BACKBUFFER_HUDLESS_UITEXTURE` | the HUD-less colour | both | both |

Choose `BACKBUFFER_HUDLESS`. The reason: the flat UI layer holds only the
HUD families it takes (holo panels, flight HUD, target sprite, the maps).
The game's own full-screen UI draws straight onto the picture after the
output copy, so no UI texture holds it. A HUD-less image taken before those
draws covers it.

Built as `BACKBUFFER_HUDLESS_UITEXTURE`, with no setting. The HUD-less
picture still covers the menus. On HOLD, the UI layer's HUD also goes to
XeSS-FG as a UI texture with alpha. On foot, the game's HUD draws are issued
once more into that texture, so the ground behind them keeps its place (A8).

### The limit: XeSS-FG's UI does not move

With UI composition on, XeSS-FG interpolates the picture without the UI and
lays the UI on top of each generated frame. The header says it composes the
UI "as-is". No mode and no input gives the UI motion of its own, and there is
no per-region choice (`xefg_swapchain.h` and `xefg_swapchain_d3d12.h`, SDK
3.0.2). So the mechanism fits UI that stays in one place on the screen: menus,
and a HUD painted onto the screen.

Elite's cockpit HUD is not that. It is part of the world: panels and
holograms that sit in the cockpit. They stay in one place on the screen only
while the view is still in the ship. When the player looks around, they move
across the screen with the cockpit. If XeSS-FG treats them as UI then, the
cockpit is expected to move smoothly in the generated frames while the HUD
does not, so the whole HUD jumps.

Leaving the cockpit HUD in the interpolated picture all the time is not an
option either: that is A1, the artifacts this work is for.

### The workaround: hold or follow the cockpit HUD

The HUD-less picture is chosen frame by frame:

| View in the ship | HUD-less picture | XeSS-FG treats the cockpit HUD as |
|---|---|---|
| still (HOLD) | without the cockpit HUD | UI, held where it is |
| turning (FOLLOW) | with the cockpit HUD | part of the scene, interpolated |

Menus drawn after the output copy are in neither picture, so XeSS-FG holds
them in both cases.

- **Where the picture comes from.** The game's output copy
  (`20F383BB/DED87960`) is issued once more, and the output is copied right
  after it, before any menu draw. HOLD issues it before the UI layer's
  composite writes the HUD into the copy's input. FOLLOW issues it after.
- **What is measured.** The camera's orientation in the ship, `M = S^T B`. `B`
  holds the camera's right, up and forward axes from the view-projection rows,
  with the jitter's part removed. `S` holds the axes of the cockpit rig's root
  record (its quaternion, the vehicle frame of issue 186). The measure is the
  angle between this frame's `M` and the last one. A turning ship with a still
  view leaves `M` unchanged. A test on camera motion in the world would not do:
  it would FOLLOW on every ship turn, which brings A1 back.
- **The rule.** One frame over the threshold starts FOLLOW. Six frames in a row
  under half of it end FOLLOW. A frame with no measurement keeps the state, and
  the seventh such frame in a row means HOLD. On foot is always HOLD.
- **The threshold** is `advanced.xess_fg_hud_motion_threshold`, in degrees per
  rendered frame, default 1.0, live, with no menu row (head tracking may want
  another value). 0 always follows and 45 or more always holds. In ship turns
  the view does not stay quite still in the ship: it moves, mostly under 0.2
  degrees a frame. This fits the camera tilting with the G-forces of the turn,
  which is not proven. At 0.05 this caused FOLLOW in ship turns, and the side
  panel artifacts came back (Flight 52). At 1.0 none was seen (Flights 53,
  54). Quick looks measured 3.9 to 17 degrees a frame at their peak.
- **Code:** `xess_fg_hud_motion.h` (the measurement and the rule), rig
  `tools\xess_fg_hud_motion_test`.
- **Frames with no HUD-less copy** (the copy declined or refused) are tagged
  from the back buffer. XeSS-FG then finds no UI and still generates.
- **Init.** Start the proxy with
  `XEFG_SWAPCHAIN_UI_MODE_BACKBUFFER_HUDLESS_UITEXTURE` and turn on UI
  composition with `xefgSwapChainSetUiCompositionState` (off is the default).
  If that call fails, frame generation does not start. Share the copy and the
  UI texture with the D3D12 device, as the back buffer
  copy is shared, and tag them `XEFG_SWAPCHAIN_RES_HUDLESS_COLOR` and
  `XEFG_SWAPCHAIN_RES_UI`.

Constraints from the guide (`doc/xess_fg_developer_guide_english.md` in `intel/xess` v3.0.2, ## HUD-less Color
Texture and ## Present Status): the HUD-less colour has the back buffer's
format, size and colour space, with all post-processing applied. FP16 is not
supported (the bridge already refuses it). If a required input is missing,
the present status is `XEFG_SWAPCHAIN_RESULT_ERROR_MISMATCH_INPUT_RESOURCES`
and only rendered frames are shown. The bridge logs that status today.

### What the workaround does not cover

- While FOLLOW is on, the cockpit HUD is interpolated again, so A1's
  artifacts can return then. The risk is expected to be highest when the ship
  turns while the player looks around, because the stars behind the HUD then
  move differently from it.
- A view that turns slower than the threshold is held, so the HUD moves in
  steps no larger than the threshold. A slow look was flown on the 2026-11-30
  check flight and showed no stepping. A lower threshold is the remedy.
- A threshold per rendered frame reads the same head speed differently at
  another frame rate.
- At a switch, XeSS-FG compares a HUD-less picture with the HUD against one
  without it. No flicker was reported.
- Only a turn of the view is measured. A head that moves without turning is
  not.
- It switches only what the UI layer takes. With `fix.ui_quality` off, the
  HUD is in the scene and is always interpolated.
- Without the cockpit rig's pose (checked on game build 334925), the state
  is HOLD, and the HUD jumps on a look around.
- A7 (the HUD's bloom halo in the scene) is unchanged.
- Floating labels on foot are UI, so they step at the rendered rate (B11,
  Journal 2026-12-04).
- The guide (## UI Handling) warns that layered see-through UI is hard to
  extract. The
  frosted panel backgrounds can show this.

Another route stays open if FOLLOW's artifacts matter: the mod draws the
cockpit HUD itself onto each frame XeSS-FG presents, turned by that frame's
part of the view's turn. The HUD then never enters interpolation. XeSS-FG
creates its swap chain through the factory the mod gives it, but whether
each presented frame can be caught and told apart is not checked.

## Tooling

- **Exists, flat:**
  - NumLock (`hotkey.dump_draws`): the flat draw census writes every draw,
    offscreen included, for 2 frames (cap 32768 lines) into the gfx log.
    The same press starts a general discovery window (1 s or 3 useful
    frames): shader, state, routing and refusal lines.
  - Shift+NumLock: the same, at the full tier (up to 120 s or 12000
    frames, slow and large). It also arms the resolve's pixel capture
    (`flat_pixels`: `color`, `depth`, `motion`, `rejection` at render size,
    `raw` and `final` at output size) and the resolve inputs. Read them with
    `tools\flat_pixels.py` and `tools\flat_resolve_inputs.py`. The pixel
    capture holds only frames that the resolve treats. Since T1 it runs on
    every SDK route (DLSS, DLAA, XeSS, FSR 3, FSR 4, DittoSR) and refuses
    only EDVR's TAA (`unsupported-route-taa-history`). Before T1, XeSS
    logged `status=unsupported-route-requires-dlss-or-dlaa` and wrote
    nothing. The resolve inputs ended `expired-arm` with no sample on the
    2026-11-28 flight, and T1 does not change them.
  - The full tier writes so much that the log's tail rotation (the newest 4
    segments are kept) can delete a census within minutes. Copy
    `edup_logs` out right after the press, or exit the game first.
  - A session that starts in VR and switches to flat now arms both tiers:
    `flatTemporalArm` takes the caller's device when `flatTemporalStart`
    never ran. The 2026-11-03 failure in
    `docs/design-flat-temporal-aa-2026-09-23.md` is from before that.
  - The `xess-fg:` log lines in `docs/xess-frame-generation-2026-11-12.md`
    (## Failure signatures).
- **Built, T1 (2026-11-28, first flown on Flight 2):** the pixel capture on every SDK
  route, above. Every SDK route evaluates into the resolve's own output0,
  so the planes keep their formats. The manifest names the route (`mode`,
  for example `xess`) and gives other routes a neutral raw provenance
  (`backend-rgba8-output0` / `backend-fp16-output0`). `tools\flat_pixels.py`
  reads them. On an Intel GPU this gives `depth` and `motion` under the
  field, the ads and the Mission board.
- **Built, T2 (2026-11-28, first flown on Flight 2):** `hotkey.blend_probe` in flat. Bind
  it in `edup-flat.ini` under `[hotkey]` (`blend_probe = F3`). It has no F8
  row. A press captures 3 frames. Each frame logs `blend probe:
  profile=flat frame` with the draws seen and those into the scene target.
  Each `blend probe row: profile=flat` line is one draw into the scene HDR
  target (R11G11B10_FLOAT with the scene depth) that blends or writes no
  depth and reaches the 96x96 window at the view centre. A row gives the
  shaders, blend and depth state, the target, `cov=` (covered samples) and
  `px=`/`dpx=` (the centre pixel before and after the draw, and the
  change). The hook sits in each flat draw thunk before the anti-aliasing
  routes split, so it works with AA off, every AA mode and XeSS-FG.
  - `dpx=[+0,+0,+0]` with `cov>0` means the draw did not change the scene
    target: ED-UP withheld or redirected it (the flat UI layer's HUD, the
    station sun skip, a concourse pane).
  - Flat has no motion grid: VR's grid reads the VR temporal pass. Use the
    pixel capture (T1) for depth and motion.
  - Expect a hitch over the 3 captured frames: every draw pays a few state
    reads while the probe collects.
- **Exists, VR:** the same key, with ED-UP's verdict per row and the motion
  grid. The flat census records blend (`bl=`) and depth (`ds=`) state per
  draw, but not which draw covers the element on screen.
- **Built, T3 (2026-11-28, first flown on Flight 4):** the XeSS-FG debug view,
  `advanced.xess_fg_debug_view` (F8, Debug tab, "XeSS-FG debug view", next
  to the motion source view; live). It turns on XeSS-FG's own debug
  features through `xefgSwapChainEnableDebugFeature`:
  - `tag` ("Mark gen"): pink quads in the corners and vertical bars on
    both sides of each generated frame, not a tint of the whole frame. The
    bars change position between frames, so consecutive frames (and
    tearing) can be told apart. At 3 generated frames per rendered one,
    the marks are on 3 frames in 4 and look steady to the eye: a
    frame-by-frame recording shows which frames carry an artifact.
  - `generated_only`: only generated frames reach the screen, so an
    artifact that comes from generation stays on screen. Where an
    interpolation fails, the rendered frame is shown.
  - `generated_only_black`: the same, with a black frame where an
    interpolation fails. Menus and other frames XeSS-FG does not generate
    may then be black too.
  - The log line `xess-fg: debug view` names what was sent and XeSS-FG's
    answer per feature, or why nothing was sent (no bridge, a fallback,
    the export missing). It is logged on a change, never per frame.
  - Visual only. The monitor panel's presented rate counts only what
    reaches the screen, so it drops under the `generated_only` values.
  - Nothing happens without the XeSS-FG bridge, after a fallback, or when
    the DLL lacks the export. The F8 row dims and says why.
  - In exclusive fullscreen, with frame generation on and a view chosen,
    the row shows a Paused badge and the hint to choose Borderless or
    Windowed. The row does not dim.
  - Rig: `tools\xess_fg_debug_test` (the value mapping, the per-context
    state across bridge recreation and fallback, the log text, and the
    wiring in `xess_fg.cpp` and `device_hook.cpp`).
- **Needed for S5 and S6 later:** depth and motion of their own for the ad's
  and the force field's draw families, as the smoke recipe does. The hashes
  are known: B1's dark pass 95D01BA6/067CBE05, B3's VS 46546443 / PS
  AD050E52 and D005EBB1/302226F2 (Flights 2-3, 7, 13).

## Flight 1 (T1 and T2 built)

A historical plan, kept as written before Flight 1. The journal records
what each flight did.

Record the generated frame count, the AA mode and the window mode. Wait for
`flat draw census` to finish before the next press: a press during a
census is ignored, and the log says so.

1. Cockpit, in space, rotating. Note S1 and S4. Press NumLock once.
2. Station or base terminal, opened. Note S2. Press NumLock once.
3. Mission board, open. Note S3. Press NumLock once. Then press
   Shift+NumLock while you move the focus from entry to entry, and read the
   `motion` plane with `tools\flat_pixels.py`: it is the resolve's motion,
   which XeSS-SR and XeSS-FG receive. Close the board.
4. Vista Genomics entrance, on foot, frame generation on. Walk toward the
   force field and away. Count how many frames a section is dragged before
   it resets (a slow-motion screen recording helps). With the field at the
   centre of the screen, press the blend probe key (T2), then
   Shift+NumLock while you walk. Copy `edup_logs` out right after.
5. Holo-ad in a station, passing sideways. Note S5. Press the blend probe
   key with the ad at the centre of the screen. Then set frame
   generation off in F8, and make sure that the log shows the disable line
   with the setting as its reason. Pass the same ad again. If the ad still
   smears, B1 holds and S5 is not an XeSS-FG problem.
6. Read the log with `python tools\edup_log.py --target steam --expect-build
   HEAD`, then grep `xess-fg:` for the enable and disable reasons at steps
   2 and 3.

What each answer decides:

- Frame generation enabled at steps 2-3: A2 holds. Turning generation off for
  those UI states is a candidate fix, next to the HUD-less mode.
- The `motion` plane under the Mission board at step 3: zero, or one even
  camera motion, rules out A5a, and A5b remains. Motion shaped like the
  entries holds A5a, and the menu then reaches the resolve's motion. That
  would also mean that the menu draws before the output copy. Both fixes
  (HUD-less, generation off) remove S3 in either case, so A5 changes only
  what the HUD-less flight must check.
- Step 4: a drag that lasts as many frames as XeSS-FG generates per
  rendered frame holds B3. The census names the field's draw. In the
  Shift+NumLock capture, `depth` and `motion` under the field show whether
  the field has depth of its own or takes the door's behind it.
- The census at step 1 shows the draws between the output copy and Present.
  Only UI draws there: A4 is ruled out for that setup. A full-screen pass
  there: A4 holds, and the HUD-less copy must be taken after that pass.
- The output copy's source and target sizes and formats in the census
  answer A3.

## HUD-less flight

Flown as Flights 50 to 54, then on later flights (## Journal).

| Check | Result |
|---|---|
| Main menu | fixed (Flight 50) |
| Side panels, view and ship still | clean (Flights 50, 52) |
| Side panels, ship turning, view still | clean at threshold 1.0 (Flights 53, 54) |
| Looking around | HUD jumps with HOLD only (Flight 50); no artifact seen at 1.0 (Flights 53, 54) |
| `hud-less 30s` in flight | all from the output copy, none refused or failed |
| Station menus from a landed ship (S2, S3) | fixed (check flight, 2026-11-30) |
| Terminals (S2) | mostly fixed; scrolling lists still smear, with XeSS-SR and TAA too (B4, Flights 61 to 66) |
| On foot: helmet UI and tool labels (S13) | no tearing (check flight); the radar and compass dragged the scene (S17), fixed by the UI texture replay on 2026-12-03 |

## Journal

- **2026-11-28, triage:** read `docs/xess-frame-generation-2026-11-12.md`,
  `docs/design-flat-ui-quality-2026-10-05.md`,
  `docs/dlss-blur-elements-2026-10-14.md`, `docs/hologram-depth-2026-09-24.md`
  and the XeSS-FG developer guide (`doc/xess_fg_developer_guide_english.md` in `intel/xess` v3.0.2) and headers.
  The UI mode, the composite
  point and the unused debug header are read from source. No flight log
  exists on this machine.
- **2026-11-28, S3 detail from the reporter:** the Mission board ghosts
  mainly when the focus moves. The newly focused entry seems to fly upward
  and trade places with the old one for a few frames, then the image clears.
  This is motion that neither rendered frame holds, so it comes from
  generated frames (A2) and from motion applied to the menu (A5). Intel's
  guide (read 2026-11-28, ## UI Handling and ## UI Composition Modes) does
  not mention optical flow or any motion
  estimate from the image. It says only that UI is left to "the frame
  generation model" by default, and that mode NONE is the same as UI
  composition off.
- **2026-11-28, S6 from the reporter:** the force field at the Vista
  Genomics entrance drags under frame generation while the commander walks
  toward or away from it, and is clean with XeSS-SR alone. So for this
  family the fault is in the generated frames only. A drag that resets
  every few frames fits a warp that each rendered frame corrects (B3).
- **2026-11-28, Flight 1, first captures (S5, S6):** two Shift+NumLock presses at
  02:43:23 and 02:44:02, log `edvr_gfx_20261128_021050`, build
  `v0.23.0-80-gf28978cc-dirty` (6B0A1349: this branch's base with local
  edits the log cannot show), Arc B580, XeSS, 3840x2160 proxy, render
  2496x1404. The log does not say which press was the field and which the
  ads.
  - `flat pixels`: `unsupported-route-requires-dlss-or-dlaa` both times, so
    no depth or motion (T1). `flat resolve inputs`: `expired-arm`, no
    sample. `flat draw pixels`: partial, 27-52 opaque scene draws, none of
    the blended ones.
  - Census #1 (02:43:23) was lost: its draw lines were in tail segments 1-9,
    which the rotation deleted. Census #2 (02:44:02) lost its first 14201
    draws of frame 0 the same way. Its frame 1 is complete: 16760 draws.
  - Census #2 frame 1: the scene HDR target (2496x1404, format 26) gets 31
    blended pairs with depth write off (`ds=1xwZ`) after the
    opaque pass, q 16470-16762. The additive and dual-source ones include
    F512712C/AFED1D4B (82 draws), 6DB587D2/B2DE0A41 (22), 98397963/66B08F89
    (35, the glass pane family of `concourse_cull_core.h`) and 0357BBB2/
    81812EF9 (6). Every pair is in the concourse cull's projection tables,
    none with a name that says field or advert. T2 is needed to pick one.
  - The XeSS-FG enable and disable lines all read `(ok)`. Every disable is
    `no XeSS-SR resolve tagged this frame`: three short ones (0.1-0.2 s) and
    gaps of 14 s (02:12:19) and 10 s (02:22:36). Frame generation was on
    from 02:22:46 to the end of the log, so on at both presses.
- **2026-11-28, T1 and T2 built (not flown):** the pixel capture runs on
  every SDK route, and the blend probe runs in flat (## Tooling). Rigs:
  `tools\flat_pixels.py --self-test` (XeSS manifests read, TAA and unknown
  provenance refused), the pixel capture GPU tests in
  `tools\flat_mono_resolve_test` (route rule, an XeSS manifest), and
  `tools\blend_probe_test` (612 checks, including a scan that pins the
  flat hook ahead of the anti-aliasing routes in all four direct draw
  thunks; moving one hook line fails it).
- **2026-11-28, Flight 2 (S6, Vista Genomics force field):** log
  `edvr_gfx_20261128_224114` (all 4 segments kept), build 6B0A3F10 (the
  T1 and T2 code, built from the working tree before it was committed;
  the log calls it `-dirty`), Arc B580, XeSS with 3 generated frames, render 2496x1404,
  output 2560x1440. F2 (blend probe) at 22:46:32, Shift+NumLock at
  22:46:39. Frame generation was on at both presses.
  - Blend probe (game frames 17352-17354): 160-161 draws into the scene
    target, 13 rows per frame. The rows that changed the centre pixel
    (1248,702) are the light volumes `0357BBB2/70E6FCA6` and
    `A1B7CFCD/2DB678B6` (`concourse-cull-2026-11-05.md`: the room's light
    cones and boxes) and `46546443FD3C3F88/AD050E528C0E8B17`: alpha blend
    (`SRC_ALPHA, INV_SRC_ALPHA`), depth test `GREATER_EQUAL`, depth write
    0, `cov=9216` (the whole 96x96 window) in every frame, a cyan shift of
    the centre pixel (`dpx=[-0.0015,+0.0010,+0.0029]`).
  - The census at the same spot has exactly two draws of that pair per
    frame, `n=48` and `n=192`, into the scene HDR target with the scene
    depth bound, sampling 256x256 and 512x512 BC1 textures. That is a
    world mesh with its own material, so this pair most likely draws the
    field. `ui_layer_math.h` lists the same pair as the on-foot HUD (F26,
    VR, `fix.native_on_foot_sharp_hud`, retired in F34 and now always on
    in VR native on-foot): the hashes alone do
    not tell the HUD from the field, as with the pad hologram's shared
    sprite pair.
  - Pixel capture (T1, `mode: xess`, frames 17528-17529, full frame): the
    hex field is in the resolve's input colour, so it is drawn before
    anti-aliasing. Depth under the field is the room behind it (z
    0.0021-0.0042, reversed), not the doorway plane (the frame reads
    0.0086). The field writes no depth: B3's premise holds. Motion was
    near zero (at most 0.0036 px): the commander stood still, so the drag
    itself was not measured.
  - Next: a Shift+NumLock press while walking toward the field, so
    `motion` under it shows the room's motion and not the field plane's.
    The fix route is depth and motion of the field's own for that pair,
    as the smoke and hologram-depth passes do, keyed so it cannot catch
    the on-foot HUD.
- **2026-11-28, Flight 3 (S6, walking toward the field):** log
  `edvr_gfx_20261128_230016`, the same build (6B0A3F10). F2 at 23:03:21,
  Shift+NumLock at 23:03:32, frame generation on at both.
  - Blend probe (game frames 11963-11965): again
    `46546443FD3C3F88/AD050E528C0E8B17`, `n=192`, alpha blend, depth
    write 0, `cov=9216`, a cyan shift of the centre pixel, in all three
    frames.
  - Pixel capture (frames 12379-12380, `mode: xess`): the field fills the
    view and has no depth of its own again. Only the right doorframe
    pillar, in the field's plane, shows the doorway's depth (z about
    0.0093; the room behind reads about 0.0032).
  - Motion is pure forward walking. On row 702, horizontal motion divided
    by (pixels from the centre x depth) is one constant per frame, -4 in
    12379 and -11 in 12380, for room and pillar pixels alike. So a pixel's
    true motion scales with its depth, and the field's pixels, carrying
    the room's depth, get about a third of the motion the field plane
    needs. At x=2400 in frame 12379 they get -18 px where the field moves
    about -43 px: 25 px wrong per rendered frame. Generated frames place
    the field along the room's motion, and each rendered frame puts it
    back. This is the drag and reset of S6. B3 confirmed from the inputs;
    no generated frame was captured.
- **2026-11-29, S7 reported (main menu, Continue screen):** moving between
  the session type cards makes bright orange splashes between the cards,
  and frame generation off removes them. The main menu is a 3D scene that
  XeSS-SR resolves (the resolve's static-scene policy is for it), so
  frame generation runs there (the 2026-11-19 entries of
  `docs/xess-frame-generation-2026-11-12.md` show it enabling on the main
  menu). The cards' orange selection highlight is UI drawn over that
  scene. A generated frame between two rendered frames, with the
  highlight on different cards, places highlight colour where neither
  rendered frame had it: the same class as S3 (A2, A5). Both fix routes
  remove it: the HUD-less mode (the highlight is extracted and not
  interpolated) or frame generation off while a full-screen menu is open.
  Not yet captured.
- **2026-11-29, Flight 4 (the on-foot HUD over a plain wall):** log
  `edvr_gfx_20261129_214136`, build 6B0B5C6D (the T1-T3 code), XeSS with
  frame generation on. F2 at 21:47:37, Shift+NumLock at 21:47:43. The
  debug view's first line, `xess-fg: debug view off ... every frame is
  presented as usual, unmarked`, shows T3 running.
  - The census (18216 draws over 2 frames, complete in the log) has no
    draw of VS `46546443FD3C3F88` with any pixel shader, and none of VS
    `95D01BA609BF7500`, the two vertex shaders `ui_layer_math.h` names for
    the on-foot HUD (F26, VR). The blend probe's rows at the centre are the
    sun quad, the light volumes and full-screen passes, nothing of that
    pair. So in flat, in this HUD state, the on-foot HUD does not draw
    with `46546443/AD050E52`, and a fix keyed on that pair does not touch
    it.
  - A second Shift+NumLock at the same wall with the on-foot transactions
    panel open (census #2, 21:52:25; frame 1 complete with 9102 draws,
    frame 0 from draw #406, the rest lost to tail rotation while the game
    ran): again no draw of VS `46546443` or VS `95D01BA6`. The open panel
    adds no shader pair: its frame uses 88 pairs, all among the 98 of the
    plain HUD frame.
  - A third set at the same wall with the menu wheel open (F2 at
    21:56:39, 21:56:48 and 21:57:01; census #3 at 21:57:04, complete,
    15114 draws): no draw of VS `46546443`, VS `95D01BA6` or PS
    `AD050E52` with any vertex shader, and nothing of that pair in the
    probe rows. The wheel adds one pair not in the plain HUD frame,
    `019E81F4EECFB371/B4660288DD10B39D`. The tool modes: Flight 19.
  - On Flight 1 the same pair drew 16 times near the holo-adverts (census
    #2), so the adverts may share the force field's material (B1).
- **2026-11-29, S5 by eye (holo-adverts, no capture):** the ads ghost and
  smear with XeSS-SR on, with frame generation off and on alike. The
  snapping that frame generation adds is hard to reproduce on them. So the
  ads' main fault is in the upscaler's inputs, as for element 3 of
  `docs/dlss-blur-elements-2026-10-14.md`, and S5 is mostly not an XeSS-FG
  artifact: B1 is supported, B2 (the edge strip) is untested. If the ads
  draw with the force field's pair (`46546443/AD050E52`, 16 draws near the
  ads on Flight 1), one fix gives both their own depth and motion and
  helps XeSS-SR and XeSS-FG together. Still needed: an F2 press with an
  ad at the centre, and Shift+NumLock while strafing past it.
- **2026-11-29, Flight 7 (holo-adverts):** the same session as Flight 4
  (log `edvr_gfx_20261129_214136`, build 6B0B5C6D), XeSS with frame
  generation on. An F2 press and two Shift+NumLock presses: 22:02:47
  while strafing past the ads, 22:03:14 walking past with an ad at the
  left screen edge. The game kept running, and the log's tail rotation
  deleted the F2 rows and the first census before the log was copied. The
  pixel captures of both presses are complete on disk.
  - Census #5 (22:03:14, frame 1 complete, 12111 draws): 12 draws per frame
    of `46546443FD3C3F88/AD050E528C0E8B17`, the force field's pair, in the
    field's state: alpha blend, depth test on, depth write off
    (`ds=17wZ`), into the scene HDR target with the scene depth bound.
    Each samples its own 512x256 or 256x512 image (BC1 or BC7), the
    posters; slots 2 and 3 are the same 128x128 and 256x256 textures as
    the field's draws. So the adverts and the field share one holographic
    material, and one fix covers both.
  - Strafe capture (frames 49688-49689, `mode: xess`): no advert appears
    in the depth. All four panels carry the depth of the concourse and
    railing behind them (z 0.0014-0.0029). The motion is a clean sideways
    translation: horizontal motion over depth is one constant per frame
    (about -4400 in 49688). Each advert therefore moves with what is
    behind it, too little when the advert is nearer. B1 confirmed.
  - Edge capture (frames 50286-50287): an advert covers the left third
    of the view. The outermost 64 columns on both sides have no
    zero-motion pixel, and the left edge carries inward motion (+15 to +68
    px) at the depth behind the advert.
  - Ruled out: B2, because the screen-edge artifact is B1 where an advert
    enters the view.
- **2026-11-29, Flight 8 (two F2 presses at the holo-adverts):** the same
  session (log `edvr_gfx_20261129_214136`), 22:06:07 with part of the
  concourse behind the ads and 22:06:31 with almost only ads on screen.
  Both reports are complete. Neither lists the ads' pair
  (`46546443/AD050E52`) among the draws that cover the 96x96 window at the
  view centre, so no poster lay on the probe point.
  - 22:06:07: the centre pixel changed only under light volumes
    (`A1B7CFCD/2DB678B6`, `A7339D1F/37649F54`) and a full-screen pass.
  - 22:06:31: the centre was a concourse window. The sky quad
    `F8FA801F2CB1E27C/84965D3C050FB01B` (blend off, no depth write; "the
    sky" in `docs/concourse-cull-2026-11-05.md`) and the window glass
    `98397963AAEC45D3/66B08F89E4926C01` (the concourse pane family,
    additive `ONE, DEST_ALPHA`, no depth write, +0.06 at the centre
    pixel) cover the window. The glass is another bright layer with no
    depth of its own, so its reflections carry the depth and motion of
    the sky behind them. Not reported as an artifact.
  - The ads' identity rests on census #5 (Flight 7). For a probe row of an
    ad, put a poster exactly at the screen centre.
- **2026-11-29, Flight 9 (two F2 presses on a poster):** the same session,
  22:09:01 from a distance and 22:09:15 close enough to see the poster's
  sub-pixels. Both put a poster on the probe point, and both show how an
  advert is drawn: alternating pairs of draws into the scene HDR target,
  depth test on and depth write off for both.
  - A dark pass, VS `95D01BA609BF7500` / PS `067CBE05E7EF7F32`,
    premultiplied (`ONE, INV_SRC_ALPHA`), darkens what is behind: the
    centre pixel goes from 1.906 to 0.852 at a distance, and from 1.297 to
    almost black close up.
  - A colour pass, VS `46546443FD3C3F88` / PS `AD050E528C0E8B17`, alpha
    blend, adds the poster: for example 0.005 to 1.297 red close up, the
    visible sub-pixels.
  - The order is dark, colour, dark, colour, with 72 vertices per draw at a
    distance and 42 close up. Census #5 (Flight 7) agrees: 12 draws per
    frame of each pair, interleaved, every dark pass sampling the same
    texture and each colour pass its own poster.
  - The force field (Flights 2-3) uses only the colour pass. None of the
    three HUD-state censuses (Flights 4-6: plain HUD, transactions panel,
    menu wheel) has a draw of either vertex shader. `ui_layer_math.h`
    lists both pairs as the on-foot HUD (F26, VR native on foot). In flat
    they draw the adverts and the force field, not the HUD.
  - So the B1/B3 fix keys on both pairs. Both carry the depth and motion
    of what is behind them, and both change the pixel strongly, so the
    "stamp only where the element supplies enough of the pixel's light"
    rule has to consider the dark pass too: it removes the background's
    light where the poster is.
- **2026-11-29, Flight 10 (S8, a rolling holo ad):** the same session.
  F2 and Shift+NumLock at about 22:12. The game kept running, and the F2
  rows had rotated out of the log before it was copied. Census #6 (frame 1
  complete, 12573 draws) and the pixel capture (frames 68217-68218,
  `mode: xess`) survive.
  - The census has the posters' two pairs again (8 dark passes, 12 colour
    passes per frame). It opens with two colour passes without a dark
    pass, 66 and 75 vertices, each sampling a 1024x128 strip texture:
    most likely the rolling band. Same state as the other colour passes:
    alpha blend, depth write off, culling off.
  - The capture shows the ad as a band on a hanging bar ("ADDER", then a
    cyan panel). The bar writes depth, and the band's pixels read the bar's
    depth (z 0.006-0.012), clearly nearer than the ceiling around it
    (0.004-0.0055). So the rolling ad does not have the posters' fault:
    its pixels already carry the right depth and motion for the bar. The
    large "APEX" banner in the same frame reads the background's depth,
    like the other posters.
  - Motion was near zero (you stood still at that frame), so the smear is
    not measured. B4: the band's content scrolls across the bar, and no
    motion vector describes the scroll, and its LED sub-pixel pattern is
    very fine at oblique angles. A temporal upscaler ghosts both. The
    B1/B3 depth fix would not change it. A responsive (reactive) mask for
    these pixels, which tells the upscaler to trust the current frame,
    is the likely route. Next: a frame generation off/on comparison on
    this ad, and whether it smears with the anti-aliasing off.
- **2026-11-29, Flight 11 (S8, F2 on the rolling ad):** the same session,
  22:13:36, complete. 9 draws cover the window, 5 change the centre pixel.
  - The band is the colour pass `46546443/AD050E528C0E8B17` with 66
    vertices (frame 0 #12199). The 75-vertex draw right after it covers the
    window too and leaves the centre pixel unchanged. No dark pass. This
    confirms Flight 10's census guess.
  - Across the 3 consecutive frames, the pixel under the band is the same
    every time (0.0247, 0.0361, 0.0508): the view and the bar did not move.
    The band's colour at that pixel changes a lot: green 1.734, 1.203,
    0.734. That is content moving across a still surface, with nothing in
    the motion vectors to describe it. B4's premise is seen. Whether the
    smear comes from it, from the fine LED pattern, or both, is not
    measured.
- **2026-11-29, S8 by eye (the rolling ad in four modes, no capture):**
  XeSS-SR with XeSS-FG smears. XeSS-SR alone smears a little less. TAA
  smears about as much as XeSS-SR. AA off does not smear.
  - So the smear comes from temporal accumulation: every temporal resolve
    (ED-UP's TAA and XeSS-SR) blends the band's old content into the new
    frame, because the band's pixels report the bar's motion (none, for a
    still bar) while their colour changes (Flight 11: green 1.73, 1.20,
    0.73 in three frames). XeSS-FG adds a little on top. The fine LED
    pattern alone is not the cause: AA off shows it without smearing.
    B4 confirmed.
  - The fix route is a responsive mask for the band's pixels, so each
    temporal resolve trusts the current frame there. Today the resolve's
    `rejection` mask reaches FSR 3 and DLSS (`flat_mono_resolve.cpp`,
    `fsr3Evaluate`, `dlaaEvaluate`), but `xessEvaluate` takes no mask at
    all (colour, depth, motion and output only). The band is evidently not
    marked in that mask, since ED-UP's own TAA smears it too. XeSS-SR's
    responsive pixel mask input in SDK 3.0.2 is to be checked before
    designing.
  - The rolling band and the posters share one colour pass
    (`46546443/AD050E52`) but need different treatment: the posters lack
    depth (B1/B3), and the band has the right depth but content that moves
    without motion (B4). The band's 1024x128 strip texture, and the bar's
    own depth under it, are the candidates to tell them apart.
- **2026-11-29, Flight 12 (the ship boarding circle, on foot):** the same
  session, Shift+NumLock at 22:24:25 (census #7, complete, 16137 draws) and
  F2 at 22:24:32, both complete in the log.
  - At the view centre the circle is VS `D005EBB14A22EA0E` / PS
    `302226F2D8C0938A`: two draws (4608 and 768 vertices), alpha blend,
    depth write off. The 768-vertex one adds the circle's cyan (blue
    0.0016 to 0.258 at the centre pixel). A 6-vertex quad just before
    them, VS `4EF6DDB075A927FA` / PS `098C0764D28FC42C` (alpha blend,
    depth write off), darkens the floor under the circle.
  - It shares no shader pair with the artifact cases: no draw of the
    colour pass (`46546443/AD050E52`) or the dark pass (`95D01BA6/067CBE05`)
    covers the window. The census's 16 draws of each are adverts elsewhere
    in view. It does share the holographic material's slot-0 texture: the
    same 6x1 resource (`res=000001C77D1E7FE0`) that the posters' colour
    pass binds in censuses #5-#7. So it is a sibling shader of the same
    material family, in the same state (alpha blend, no depth write).
  - The repo knows both pairs: `D005EBB1` is the on-foot HUD's text in the
    VR native on-foot notes (`docs/design-native-onfoot-vr-2026-10-13.md`),
    and `4EF6DDB0/098C0764` is an alpha UI quad
    (`docs/design-vr-scope-magnification-2026-10-28.md`). Both are in the
    flat projection recipes. No artifact is reported on the circle. It
    lies on the floor, so it likely reads the floor's depth, as the rolling
    band reads its bar's. Its pixel capture (22:24:25) is not analysed.
- **2026-11-29, Flight 13 (S9, the boarding circle's light wall, pixel
  capture):** Shift+NumLock at 22:27:51, frames 102978-102979, `mode: xess`.
  - The circle is a ring on the floor with a blue wall of light rising
    from it. The depth image shows only the floor and the ship: the wall
    has no depth of its own, like the force field.
  - The view was strafing: horizontal motion is about -4558 x depth for
    every sampled pixel in frame 102978. On the centre column the wall
    rises from the ring's far edge on the floor (y 860-880, z about
    0.0047). A vertical wall there should keep about that depth all the way
    up, but its pixels carry the depth of what is behind them: z 0.00386
    at y 800 (82 % of the wall's), 0.00267 at y 700 (57 %), 0.00143 at y
    600 (30 %), 0.00043 at y 520 (9 %). At y 600 the wall gets -6.5 px of
    motion instead of about -21 px, about 15 px wrong per rendered frame,
    and about twice that in frame 102979. The higher up the wall, the more
    it lags. B3's mechanism, on a third draw family.
  - Which draw paints the wall is not measured: the F2 press of Flight 12
    named `D005EBB14A22EA0E/302226F2D8C0938A` at the circle (4608 and 768
    vertices), likely the wall and the ring. So the B1/B3 fix must also
    key on that pair, or select by the shared holographic material (the 6x1
    slot-0 texture) rather than by shader pair.
- **2026-11-29, Flight 14 (S4, the flight HUD's speed numbers smear):**
  the same session, Shift+NumLock at 22:32:53, four samples (frames
  113738-113739 and 113754-113755), route `hdr`, `mode: xess`, render
  2880x1620, display 2560x1440, log intact around it.
  - The resolve's input (`color`, the scene H before the resolve)
    contains the whole flight HUD: the target marker, the side gauges, the
    radar, the speed readout. So the HUD went through XeSS-SR's temporal
    history, which smears it with or without frame generation.
  - The flat UI layer's 30 s windows show why. Until 22:32:09 it took the
    HUD every frame (`flight-hud ... taken`, `door-armed` equal to
    `copies`). At 22:32:12 the game's supersampling setter ran (`vr ssaa
    gate: SS setter call 1 ... before 0.6500 after 0.7500`), and at 22:32:15
    the route became `xess-native-aa-supersample R=2880x1620 E=2880x1620
    D=2560x1440`. From the 22:32:39 window on, every frame is
    `door-refused-size` (last copy read 2880x1620, display 2560x1440),
    `composites=0`, and no family is taken.
  - The rule is `flatUiLayerDoorArms` (`flat_ui_layer_math.h:722`): the
    layer takes the HUD only behind a frame ED-UP resolved to the display's
    size. On a route that resolves above display size, it stands down. No
    doc records this as a limit.
  - So S4 has two causes. With the resolve at or below display size, the
    layer takes the HUD and only frame generation can smear it (A1). Above
    display size, the HUD is in the scene and every temporal mode smears
    it (A6). This capture is A6. A6 is a gap in the UI layer, not in
    XeSS-FG: worth its own issue. For XeSS-FG flights, keep the resolve at
    or below display size.
- **2026-11-29, A6's origin (from the repo's history, no flight):** the door
  rule came with the flat UI layer's phase 2 (commit 130f62b0, 2026-10-09,
  "the cockpit HUD out of H into the shared UI layer"). Flat reuses the VR
  layer's machinery as eye 0, and that machinery makes the layer at the
  door's size times the UI target ("VR's rule"), with the door at the
  display size D. The rule's comment names only the case below display
  size (a negotiated evaluation size below D). The case above it falls out
  of the same equality test and is not discussed.
  - `docs/design-flat-ui-quality-2026-10-05.md` (## Resolution policy)
    planned for it: `U = D` when `R <= D`, and `U = R` when `R > D`, with
    one spatial downsample to D, and it notes that supersampled DLSS, DLAA
    and FSR evaluate at R. Its rig list includes "R below/equal/above D".
    The built layer never took the `U = R` branch, and the flights that
    shipped it ran at Supersampling 1.0 and 0.5, none above 1.0.
  - So A6 is a planned case that was never implemented, not a deliberate
    workaround for another fault.
- **2026-11-29, A6 and #260:** issue #260 (opened 2026-11-23 from a macOS
  port) already describes the door rule and proposes arming it at or above
  the display size. A comment with the Windows and XeSS evidence of Flight
  14 and the design's `U = R` plan was added to it.
- **2026-11-29, Flight 15 (S4 again, supersampling back to 0.65):** the
  same session. The setter went back at 22:38:45 (`before 0.7500 after
  0.6500`), and the route became `xess-upscale R=2496x1404 E=2560x1440
  D=2560x1440`. Shift+NumLock at 22:41:54, frames 133104-133105, `mode:
  xess`, route `sdr`, frame generation on (enabled at 22:41:16). By eye the
  UI ghosting is gone.
  - Every UI layer window from 22:40:09 to 22:42:40 is live: `door-armed`
    and `composites` equal `copies`, `door-refused-size=0`. Holo panels,
    target sprite, holograms, supercruise bars, space dust and orbit lines
    are all taken. The 22:41:39 window (a map open) has 22 frames without a
    composite and 20 tone frames unproven, at the map's opening and closing.
  - The resolve input no longer holds the HUD: the side gauges, the target
    marker, the speed readout and the text are gone. What remains in the
    scene is the radar disc with its contacts, the own-ship hologram and a
    small constellation icon: the cockpit holograms
    `docs/design-flat-ui-quality-2026-10-05.md` lists as known leftovers
    (no camera rows in flat). They still pass through XeSS-SR and XeSS-FG.
    No artifact on them is reported.
  - The motion vectors are correct for the world: against an offline
    reprojection, engine-record pixels err by 0.0002-0.0004 px (median) and
    camera pixels by 0.003 px, every sample within tolerance. About 1 % of
    the image is in the rejection footprint, all of it at the top and left
    screen edges the turn brings into view (the F4 edge strip). Between the
    two frames, 1.5 % of the pixels change visibly.
  - So this capture shows no remaining fault in the inputs. What it cannot
    show is the generated frames themselves: for that, record with the
    debug view (T3) on `tag` or `generated_only`.
- **2026-11-29, Flight 16 (S1, a side panel's highlight moving):**
  Shift+NumLock at 22:44:40, frames 139764-139765, `mode: xess`, route
  `sdr` (`xess-upscale`, render 2496x1404 to 2560x1440), frame generation on
  (enabled at 22:43:23).
  - The UI layer took every holo-panel draw in the windows around the
    capture (12960 of 12960 at 22:44:40), so the panel itself is
    composited after the upscale and only XeSS-FG touches it. Motion is
    almost nil over the whole frame (at most 0.5 px): the view was still,
    and the only change between frames is the panel's own content. The
    highlight moves about 40 render pixels in one frame with no motion
    vector. That is A1 with A5's mechanism, as on the Mission board (S3)
    and the main menu cards (S7).
  - A faint, blurred, orange copy of the panel is in the resolve input,
    up to about 49 of 255: its rows and the highlight bar. Its brightest
    row at x=1120 jumps from y about 700 to about 740 between the two
    frames, with the motion vectors there at about zero. The log's `flat ui
    layer glow: ... fed=1653` of 1659 frames shows its source: the taken
    HUD's light is fed into the game's bloom chain, so the HUD keeps its
    halo (`docs/cockpit-hud-layer-design-2026-09-27.md`). On this copy
    route the resolve works after tone mapping and bloom, so the halo is
    in XeSS-SR's input: its history and XeSS-FG both ghost it when the
    highlight moves. A7.
  - For the HUD-less design: a snapshot at the UI layer's composite holds
    this halo, so XeSS-FG would still interpolate it. The halo is dim, so
    its ghost is smaller than the panel's own, but it does not go away
    with the HUD-less mode alone. To check on the HUD-less flight.
- **2026-11-29, Flight 17 (S9 on a planet, which draw is the wall):** the
  same session, Shift+NumLock at 22:51:48 (frame 154775) and F2 at
  22:51:52, both in the log. Earlier F2 presses, if any, rotated out.
  - The capture puts the probe window on the light wall's upper part, over
    the distant terrain, well above the ring. The view was still (motion
    at most 0.002 px), so the F2 press saw the same view. The depth under
    the window is the far terrain: the wall has no depth of its own here
    either.
  - In all three frames, the 768-vertex draw of `D005EBB14A22EA0E/
    302226F2D8C0938A` covers 18432 samples, twice the window (the
    cylinder's front and back surfaces), and shifts the centre pixel to
    blue (red -0.028 to -0.034, blue +0.035 to +0.042). The 4608-vertex
    draw of the same pair covers 121-165 samples and changes nothing.
  - So the 768-vertex draw paints the wall, and the 4608-vertex draw is
    most likely the ring. Both are in the fix's scope for S9: the wall for
    its missing depth, the ring if it is not on the floor's depth.
- **2026-11-29, Flight 18 (S9, where the wall meets the terrain):** the
  same session, F2 at 22:54:12, Shift+NumLock at 22:54:15 (frame 159703),
  view from above onto the column's base, standing still.
  - The probe window straddles the wall's lower front edge. The 768-vertex
    wall draw covers about half of it (4456-4517 samples) and the centre
    pixel lies just below the edge, so no row changes it. The 4608-vertex
    draw does not touch the window, and the dashed arcs at the base are on
    the wall itself, so that draw is not the ring here: its identity is
    open (it covered 121-165 samples in Flight 17).
  - The depth is a smooth terrain gradient with no wall in it. On the
    centre column the wall's lower edge is at y 676 (z 0.0088). Up the
    wall, the depth it carries is 99.8 % of the base's at the edge, 93.8 %
    50 px up, 88 % 100 px up, 77 % 200 px up and 43 % 500 px up. So at
    the contact line the wall's motion is almost right, and the error grows
    with height: the drag shows higher up the wall, not where it meets the
    ground.
- **2026-11-29, Flight 19 (the full planetary on-foot HUD, Energylink out):**
  the same session, Shift+NumLock at 22:56:43, census #14 complete (3438
  draws over 2 frames), capture frame 164666 (`mode: xess`, route `sdr`).
  - No draw of VS `46546443`, VS `95D01BA6`, VS `D005EBB1` or the glass
    pane VS `98397963`, and no draw of PS `AD050E52` or PS `067CBE05` with
    any vertex shader. So the tool overlay, like the plain HUD, the
    transactions panel and the menu wheel (Flights 4-6), does not draw with
    the hologram pairs the B1/B3/S9 fix would key on.
  - The 29 pairs not in the station-wall census of Flight 4 are mostly the
    planet scene (terrain, sky), plus the menu wheel's pair. The resolve
    input shows the Energylink in hand with its small screen (part of the
    tool's model, through the upscaler with the scene) and the visor's
    edges. The HUD's 2D elements are not in it.
  - Other tools (Genetic Sampler, Profile Analyser, Arc Cutter) are not
    covered.
- **2026-11-29, Flight 20 (S10, the helmet visor's side lines while
  turning):** the same session, Shift+NumLock at 22:59:13, census #15
  complete, frames 169642-169643 (`mode: xess`, route `sdr`), frame
  generation on (switched off at 22:59:22). By eye: the lines ghost and
  snap with XeSS-SR and XeSS-FG, less with XeSS-SR alone, less again with
  TAA, and not at all with AA off.
  - The visor is VS `B553BB479B7C0B97` / PS `68ABCB9FEF6CA66C`: one
    3-vertex full-screen triangle per frame, the last scene draw, into the
    scene HDR target, dual-source blend (`ONE, SRC1_COLOR`), depth test on
    and depth write off. `docs/design-native-onfoot-vr-2026-10-13.md` calls
    it "one draw makes every helmet-glass effect on foot".
  - The view was turning fast: median motion 80 and 150 px in the two
    frames. No pixel has motion below 60 px (frame 169642) or 113 px
    (169643), and along the outermost 64 columns, where the visor's lines
    run, the minimum is 115 and 208 px. The lines are fixed to the head, so
    their true on-screen motion is zero, and every temporal resolve drags
    them by the world's rotation. B5 confirmed: the visor version of B1/B3
    (a draw without its own motion), but head-locked, so its correct motion
    is known exactly (zero) without any depth.
  - Fix routes: take the visor draw out of the scene into the flat UI
    layer, so it is composited after the upscale (out of TAA and XeSS-SR
    history; XeSS-FG then needs the HUD-less mode, A1), or stamp zero
    motion where the visor dominates the pixel. The draw covers the whole
    screen, so a zero-motion stamp must be limited to where it adds real
    light (its lines), or the world under it loses its motion.
- **2026-11-29, Flight 21 (S4 on foot, the compass headings while panning
  fast):** the same session. AA was switched xess, off, TAA, off and back
  to xess at 23:02:37-23:02:43. XeSS-SR's context was rebuilt at 23:02:43
  and frame generation enabled again at 23:02:43.445. Shift+NumLock at
  23:02:52, frames 177205-177206 (`mode: xess`, route `sdr`), frame
  generation on. By eye: slight smearing on the compass headings, gone with
  AA off, TAA not judged.
  - The resolve input holds the world and the visor lines, and none of the
    on-foot HUD's 2D elements: the compass never goes through XeSS-SR's
    history. Its smear can only come from XeSS-FG, which also explains why
    AA off removes it (frame generation needs XeSS). TAA runs without frame
    generation and without the compass in its input, so the prediction is
    no compass smear under TAA.
  - The pan was extreme: median motion 264 px per frame (p99 505). The
    compass headings scroll at their own rate, while XeSS-FG interpolates
    them with the world's motion behind them (A1). The HUD-less mode would
    extract them.
- **2026-11-29, T3 flown (the debug view):** at 21:49 the view was set to
  `tag`, `generated_only`, `generated_only_black` and back to `off`. Every
  `xess-fg: debug view` line reports all three features as `(ok)`, so the
  release `libxess_fg.dll` honours `xefgSwapChainEnableDebugFeature`.
- **2026-11-29, S11 (stars trace a polygon on a fast circular turn):**
  Shift+NumLock at 23:07:24, frames 187241-187242 (`mode: xess`), base
  frame rate 36 fps (present p50 27.78 ms), frame generation on.
  - The mechanism is inherent to interpolation: a motion vector gives only
    a pixel's position in the previous rendered frame, and XeSS-FG places
    the generated frames on the straight line between the two positions.
    A star moving along a circle therefore traces chords, and the circle
    becomes a polygon with one corner per rendered frame. A hexagon to an
    octagon means 6-8 rendered frames per circle. Not an ED-UP fault, and
    nothing in the inputs can fix it: only a higher base frame rate (more
    corners) makes the polygon rounder.
  - The capture does not measure the corner count: between its two frames
    the median motion turns by about 170 degrees and the field is far from
    uniform (90th-percentile deviation over 100 px), so the camera's
    per-frame motion was not a smooth circle at that moment.
- **2026-11-30, Flight 23 (S12, a walking NPC ghosts heavily):** a new
  session, log `edvr_gfx_20261130_012620`, the same build (6B0B5C6D).
  Shift+NumLock at 01:57:23, census #1 complete (24003 draws), frames
  49155-49156 (`mode: xess`, route `sdr`, render 2496x1404 to
  2560x1440), frame generation on (enabled at 01:36:03, off at 01:58:05).
  Not yet compared with frame generation off, TAA or AA off.
  - The view was still: no pixel in either frame has motion above 0.0006
    px. An NPC walks across the middle of the frame (render x about
    1090-1370, y 680-1150). Between the two consecutive frames the NPC's
    box changes by a mean of 60 (of 765 summed over RGB), the rest of the
    frame by 2.6, and its torso silhouette (from the depth) moves by
    (+31.5, -5.2) px. Every motion vector on it is zero.
  - The capture's engine analysis joins the NPC: in its box, 2970 of 7150
    samples are `engine_joined` (the NPC), and the rest
    `camera_unmarked_record` (the floor and wall behind it, correct for a
    still camera). The offline replay of the engine records matches the
    emitted vectors to 0.0001 px, and that replay uses the same records, so
    the joined record's previous pose equals its current pose: the record
    supplies zero motion for a walking NPC.
  - `docs/kinematic-motion-injection-2026-09-19.md` built NPC motion from
    engine records (the body's overall motion, "no bones") and flew it OK in
    VR Explorer Cam, and lists walkers as open work. This capture is flat.
    B6: in flat, a walking NPC's joined record has a stale previous pose.
    Every temporal mode then ghosts it, XeSS-FG included.
  - Next: the same NPC with frame generation off, with TAA and with AA off;
    and the engine records' 30 s lines for that minute, to see whether NPC
    records join with a previous pose at all in flat.
- **2026-11-30, Flight 23 continued (S12 by eye, and a correction):** TAA
  ghosts the walking NPCs too, and AA off does not. So the cause is temporal
  history, as B6 predicts: every temporal resolve is told that a walking
  NPC stands still. B6 confirmed.
  - Correction to the entry above: the full-tier capture stalls the game.
    The log has `monitor: FREEZE -- 775.0 ms between Presents` ending at
    frame 49155, and 2300 ms ending at 49156. The 31.5 px the NPC moved
    between the two captured frames took 775 ms, not one normal frame. At
    36 fps that is about 1 px a frame. The finding stands (it moved, its
    vectors are 0), but per-frame speeds measured between captured frames
    are not normal-frame speeds when a freeze sits between them.
  - The engine-motion summary at 01:57:27 (30 s, 621 frames): 648016 of
    649688 pool records joined, 76207 of them with motion, 1672 masked. So
    in flat, records join with a previous pose and carry motion. The
    walking NPC's own record does not move. The likeliest reason is the one
    `docs/kinematic-motion-injection-2026-09-19.md` states for its NPC
    path, "no bones": the walk lives in the skeleton, and the record's
    overall pose stays put. Inferred, not measured: no line names which
    record is the NPC's.
- **2026-11-30, Flight 24 (S13, NPC name labels tear and jump):** the same
  session. Two Shift+NumLock captures, 02:15:15 (frames 74572-74573) and
  02:15:35 (frames 74754-74755), both `mode: xess`, route `sdr`. By eye:
  the labels tear and jump with frame generation, and seem not to with
  XeSS-SR alone, hard to judge at the base frame rate. The frame generation
  lines for that minute rotated out of the log, so its state at the
  captures is from the report only. Each capture stalled the game (2.2 s
  and 4.4 s between Presents), so movement between captured frames is not
  per-frame speed (as in Flight 23).
  - The resolve input shows the NPCs without their labels, and the UI
    layer was live in the windows around the captures (02:15:54 and
    02:16:24: `door-armed` and `composites` equal `copies`; the flight-HUD
    family taken, 2752 and 2980 draws). So the labels are drawn outside the
    scene and never pass through XeSS-SR's history, which fits "not with
    XeSS-SR alone".
  - Under XeSS-FG they are interpolated with the motion vectors under them
    (A1): those of the NPC (zero while it walks, B6) or of the background,
    not the label's own screen motion. That tears and moves them in the
    generated frames. The HUD-less mode would extract them, so they would
    step at the rendered rate (36 fps here) instead of tearing.
- **2026-11-30, Flight 25 (S13, the Profile Analyser's label):** the same
  session, Shift+NumLock at 02:18:16, frames 77340-77341 (`mode: xess`,
  route `sdr`), frame generation on (switched off at 02:18:49). By eye: the
  tool's label tears and jumps like the NPC labels. Census #4 keeps frame 1
  whole (13162 draws) and frame 0 from draw #8418.
  - The resolve input shows the tool in hand and an NPC, with no label: the
    label is drawn outside the scene, like the NPC labels (Flight 24). Same
    mechanism (A1): only XeSS-FG touches it, with the motion under it.
  - E8, with the Profile Analyser out: no draw of VS `95D01BA6` (the ads'
    dark pass), `D005EBB1` (the boarding circle) or PS `067CBE05`. The
    census has 4 draws of the colour pass `46546443/AD050E52`, two per
    frame (648 and 504 vertices, 512x512 and 256x512 textures, no dark
    pass, depth-tested into the scene target), and 32 of the glass pane
    `98397963/66B08F89`. No colour-pass content is visible in the captured
    frame, and the draws look like a force field or poster elsewhere in the
    station (the field's pattern: colour pass only, a 512x512 texture),
    hidden behind this room's walls. Inferred, not proven: only an F2
    press with the tool's label at the screen centre would name the
    tool's own draws.
- **2026-11-30, Flight 26 (F2 at the Profile Analyser's label):** the same
  session, 02:20:21, frame generation on. Five draws cover the window at the
  view centre, the same in all three frames: the sun quad
  (`7E38A6AA/7CECABDE`) and four light volumes (`B121A79E/AC3CE66F`,
  `0357BBB2/81812EF9`, `0357BBB2/70E6FCA6`, `A7339D1F/37649F54`), all
  additive. No draw of the colour pass `46546443/AD050E52` or any other
  hologram pair covers the label. The label is not a scene draw (Flight 25:
  it is not in the resolve input), so the probe, which lists draws into the
  scene target only, cannot see it. Either way, the 4 colour-pass draws in
  Flight 25's census are not the tool's label. E8 for the Profile Analyser:
  nothing it draws at its label uses the hologram pairs.
- **2026-11-30, Flight 27 (S13, more on-foot labels):** the same session,
  Shift+NumLock at 02:22:27, frames 81767-81768 (`mode: xess`, route
  `sdr`), frame generation on (switched off at 02:22:55 for the comparison,
  back on at 02:23:02). By eye: other on-foot labels tear under frame
  generation and do not with XeSS-SR alone. The resolve input shows the
  room, its terminals and lockers, and none of the labels: they are drawn
  outside the scene like the NPC and tool labels (Flights 24-26). Same
  mechanism (A1), covered by the HUD-less mode.
- **2026-11-30, by eye (S13):** the Arc Cutter's label tears under frame
  generation, like the Energylink's and the Profile Analyser's. No capture.
- **2026-11-30, Flight 28 (S6, the Restricted Area banners):** the same
  session, Shift+NumLock at 02:24:44, frames 84350-84351 (`mode: xess`,
  route `sdr`), frame generation on since 02:23:02. By eye: the banners
  ("ENTERING RESTRICTED AREA", across the view at about y 910-1050) drag
  like the force field. The census draws one 216-vertex colour pass
  `46546443/AD050E52` per frame in the field's state (`ds=17wZ`: depth
  test on, depth write off), and 6 glass-pane draws `98397963/66B08F89`.
  The depth image has no trace of the banner. Through it, depth and motion
  are the floor's and change smoothly from row 880 to row 1080: at x 300,
  depth 0.00317 to 0.00571 and motion (+26,-7) to (+46,-22) px, so the
  banner's pixels carry the floor's motion. B3, a third use of the colour
  pass after the adverts and the field. The same fix covers it.
- **2026-11-30, Flight 29 (S14, a parked SRV at the screen edge):** the
  same session, Shift+NumLock at 02:33:53, frames 93855-93856 (`mode:
  xess`, route `sdr`), on foot in a settlement, strafing past a broken-down
  SRV. By eye: the SRV snaps and shows frame generation artifacts where it
  comes into view. The log's switch lines for frame generation were already
  rotated out, but the capture shows the frame-generation edge rule at work
  (below), so it was on.
  - The motion is previous minus current position, in pixels. It is +x
    everywhere (frame 93855: about 95 px median, up to 420 px on the near
    SRV), so the view content moves left and new content comes in at the
    right edge.
  - At the right edge, a strip of pixels has motion 0. In each row its
    width equals the motion just inside it: 242 px wide where that motion
    is 242 px, 311 px where it is 311 px. These are the pixels whose
    previous position is off the screen. All 254110 such pixels (x 1997 to
    2495) are rejected, and all have an engine record (slots 9751, 11587,
    11595, 12251 and others).
  - Frame generation's edge rule (`keepOffscreenMotion`, `flat_mono_resolve.h`) was
    active: 65369 rejected pixels in the same strip kept their motion.
    51532 of them have no record (slot -1). The rest have records, so
    the rule says they were exact records (kind 1), not stale ones.
  - Cause, from the prep shader (`flat_mono_shader_source.h`, the
    `offscreenOnly` test): the rule keeps the camera motion of a pixel
    refused only because its previous position is off screen, but never for
    a stale slot (kind 3). A stale slot's camera term must be confirmed
    against last frame's depth, and an off-screen position cannot be. The
    settlement's static geometry and the SRV are stale-slot pixels (the
    refusal census: about 37% of all pixels stale-kept, 02:34). So their
    strip reaches XeSS-FG with motion 0, read as "not moving", and the
    generated frames place it wrongly. This is B7.
  - Ruled out: B2 for the ads, because the ads have no record (Flight 7).
  - The rule exists only under frame generation, so XeSS-SR alone gets 0
    in the whole strip, as before. Fix route: under frame generation, also
    keep the camera motion of an off-screen stale-slot pixel. The vehicle
    exclusion stays, because a cockpit surface has a long camera vector.
- **2026-11-30, Flight 30 (S6, the docking slot's holo arrows):** the same
  session, docked in the ship facing the slot (the "toast rack"). By eye:
  the yellow-green chevrons smear strongly from some angles.
  - F2 at 02:48:35 (frame generation on), arrows at the view centre: the
    arrow at the centre pixel is the colour pass `46546443/AD050E52` (96
    vertices) in all three frames, alpha-blended (`SRC_ALPHA,INV_SRC_ALPHA`),
    depth test `GREATER_EQUAL`, depth write 0. It is the only draw that
    changes the centre pixel (f=0 to 1.81,0.56,0.27; f=1 to 0.73,1.20,0.58;
    f=2 not covered at the centre, so the arrows move or flash).
  - Shift+NumLock at 02:46:47, frames 113203-113204 (`mode: xess`): the
    census lists the colour pass several times per frame (1620, 288, 96, 60
    and 120 vertices), each with its own texture. Along row 720 through the
    arrows (x 1180 to 1555), depth and motion alternate between two records
    behind the arrows: slot 697 (depth about 0.00008, motion about (-0.3,
    -1.0) px) and slot 2203 (about 0.00005, (+0.2, -2.0) px). The arrow's
    bright pixels show the same mix as the pixels next to them. So the
    arrows have no depth or motion of their own, and each pixel takes what
    lies behind it. The ship moved little in this frame (motion about 2 px).
  - B3, a fourth use of the colour pass after the adverts, the force field
    and the Restricted Area banners. The smear depends on the angle because
    the error is the difference between the arrow's motion and that of the
    structure behind it, which grows with the depth gap between them.
- **2026-11-30, Flight 31 (S1, the starport services menu):** the same
  session, docked inside the station. By eye: the docked interaction menu
  (repairs, launch and the other services) shows the same frame generation
  interpolation as the side panels and the Mission board. Shift+NumLock at
  02:51:30, frames 118309-118310 (`mode: xess`). Neither the resolve input
  (color) nor XeSS-SR's output (final) shows the menu: only the scene, the
  cockpit and the radar ring. The UI layer's 30 s line at 02:51:36: 419
  copies, 419 doors armed, none refused (`door-refused-size=0`, copy and
  display both 2560x1440), and every holo-panel draw taken (5028 of 5028).
  So the menu leaves the scene, is composited after the upscale, and
  reaches XeSS-FG inside the image it interpolates. Same mechanism as the
  side panels (A1), covered by the HUD-less mode.
  - The menu's glow is in both images, as the user saw: a soft orange bar
    where the selection was, at x 1052 to 1442 (render pixels). Along x
    1100 to 1400 it rises from about 24 of 255 at y 1165 to 70 at y 1210,
    and falls to 31 at y 1255, the same in both frames and in color and
    final. No sharp edge, so it is the halo, not the panel. The same 30 s
    line says `glow: ... fed=419` of 419 frames: the taken menu's light
    goes into the game's bloom chain, as for the side panel in Flight 16.
    A7: the HUD-less image holds this halo, so XeSS-FG still interpolates
    it when the selection moves.
- **2026-11-30, Flight 32 (S3, the station services menu):** the same
  session, docked and lowered into the hangar. By eye: the full-screen
  station services menu is interpolated like the Mission board.
  Shift+NumLock at 02:56:33, frames 127352-127353 (`mode: xess`). The
  resolve input shows the hangar and the cockpit behind the menu, and no
  menu. The UI layer's 30 s line at 02:56:37: 540 copies, 540 doors armed,
  none refused, display size, and every holo-panel draw taken (6480 of
  6480). So the menu is composited after the upscale and only XeSS-FG
  touches it (A1). Frame generation stays on while it is open (A2), as
  for the Mission board (S3). The HUD-less mode covers it; A2's design
  (frame generation off under a full-screen UI) would as well.
- **2026-11-30, Flight 33 (S8, two animated holo ads):** the same session,
  on foot in the station. By eye: one ad has bubbles rising across it, the
  other has rows of text sliding past each other in opposite directions.
  Both smear under XeSS-SR and TAA, not with AA off. The text ad also
  snaps where the two text layers cross.
  - Shift+NumLock at 03:02:44, frames 134001-134002 (`mode: xess`). Frame
    generation was off at this time (switched on at 03:03:10), so this is
    XeSS-SR alone.
  - The census at the capture: the ads are the advert pairs, the dark pass
    `95D01BA6/067CBE05` and the colour pass `46546443/AD050E52` (20 and 17
    draws, mostly 42 and 72 vertices), all in the field's state (`ds=17wZ`:
    depth test on, depth write off).
  - Unlike the posters of Flights 7 and 9, these two ads sit on a screen
    that writes depth: records 943 (the bubble ad) and 969 (the text ad)
    cover them, with smooth depth from 0.0155 to 0.0162 across them.
    So the panels have the right depth, and B1 is not the cause here.
  - The view was still: motion under 0.001 px over the whole frame. So the
    only movement is the ads' own content, which has motion 0. That is
    B4, as for the rolling band (Flight 10): the history is blended at the
    wrong place, so TAA and XeSS-SR smear, and AA off, with no history,
    does not. Under frame generation, XeSS-FG gets the same 0.
  - The snapping where the text layers cross: one pixel has one motion
    vector, but there it shows two layers moving in opposite directions.
    No vector fits both, so even a B4 fix that gives the content its own
    motion leaves the crossing to XeSS-FG's own image matching.
- **2026-11-30, offline evidence from the saved logs and captures (E1, E2,
  E8):** no flight; every census and pixel capture copied out during
  Flights 2-33. The E labels name open evidence questions:
  - E1: what draws after the game's output copy.
  - E2: what the Flight 12 capture shows.
  - E5: how the main menu is drawn (its census and pixels).
  - E8: which other draws use the three hologram pairs.
  - E9: which boarding circle draw is the ring and which the wall.
  - E10: the force field's draws while the commander walks toward it.
  - Flight 22 has no entry of its own. Its census is read here.
  - E1, the output copy. 23 censuses have the end of frame 0 (Flight 1's
    second, Flights 6, 7, 12-22, 24-25 and 27-33): on foot in stations and
    on planets, the cockpit in flight, docked, in the hangar, and with the
    full-screen station services menu open (Flight 32). Flight 1's first
    and Flights 2-4 and 23 lost that part of the frame to log rotation,
    and Flight 5's frame-0 rows are mixed. All 23 end the same way: one
    `CopyResource` (census `DCC ... R`) from a 2560x1440 texture in format
    28 (R8G8B8A8_UNORM) to another 2560x1440 texture in format 28, then
    only query ends. No draw, dispatch or other copy comes after it. In
    the session of Flights 6-22 the copy's source and target are the same
    two resources in every census checked (6, 14, 16, 22). So A3 (a scaled output copy) and A4 (a full-screen pass
    after it) do not occur in any covered screen, and the UI layer's
    composite at that copy is the last image before Present. Screens no
    census covers: the main menu (S7), the Mission board itself (S3;
    Flight 32's full-screen menu is the same kind of screen), terminals on
    foot (S2), the galaxy and system maps, and the SRV.
  - E2, the Flight 12 capture (22:24:25, frames 95915-95916, `mode:
    xess`, the view still): the boarding circle stands as a blue cylinder
    of light on the floor. Its depth image shows no trace of it. Down the
    centre column, every sampled row inside the cylinder (x 1000 to 1600)
    has the same depth and record as outside it (x 700 and 1900): the
    floor (record 3359, depth 0.00104 at y 620 to 0.00569 at y 1000) below,
    the hangar's back wall and the ship above. The ring lies on the floor,
    so the floor's depth is right for it. The wall rising from the ring
    takes the depth of what is behind it, as Flight 13 measured on the
    planet. The view was still, so no motion error showed on this flight.
    B3 for `D005EBB1/302226F2`.
  - E8, other users of the three pairs, in the censuses:
    - The cockpit in flight (Flights 16 and 22, open space): no draw of the
      colour pass, the dark pass or the circle pair. But the cockpit uses
      VS `46546443` with another pixel shader: `46546443/7A0CBF59`, 3
      draws per frame (60, 120 and 90 vertices) into the scene target, in
      the colour pass's state (`ds=17wZ`, alpha blend). Flight 22 also
      has 3 draws of the visor pair `B553BB47/68ABCB9F` per frame. Both
      are also in every docked census.
    - Docked (Flights 30-32): the colour and dark passes draw the station's
      adverts and arrows (8 to 22 colour-pass draws per frame), and
      `D005EBB1` draws with `302226F2` and `E92C14AA` (1296 vertices) into
      the scene target. Some of these passes also draw into a 256x256
      target with its own depth buffer: `46546443/EFDF9BCB`, `95D01BA6/
      067CBE05`, `D005EBB1/FAB048F3` and `D005EBB1/8439746B`.
    - For the B1/B3 fix's design: a fix keyed on VS `46546443` alone would also
      catch the cockpit's holograms (PS `7A0CBF59`). Key it on the full
      pairs, and only for draws into the scene target, so that the 256x256
      copies are left alone.
- **2026-11-30, Flight 34 (E1 at an on-foot terminal):** a new session,
  log `edvr_gfx_20261130_031017`, XeSS with frame generation on (enabled
  at 03:17:33). NumLock at 03:21:52 at an open terminal in an on-foot area
  (census #1, both frames complete in the log's tail segments 1-4).
  - Both frames end like every other screen: one `CopyResource` from a
    2560x1440 texture in format 28 to another 2560x1440 texture in format
    28, then only query ends. The same two resources in both frames. No
    draw, dispatch or copy after it, so no A3 or A4 at a terminal either.
  - The UI layer's 30 s lines from 03:21:19 to 03:22:19: every frame armed
    and composited (507, 607 and 636 copies), none refused, display size.
    The terminal's draws fall in the `flight-hud` family, all taken (6608
    to 9615 per window), with no holo-panel draw. So the terminal is
    composited after the upscale like the side panels (A1).
  - E1 is now open only for the main menu (S7), the ship's Mission board,
    the galaxy and system maps, and the SRV.
- **2026-11-30, Flight 35 (E1 at an on-foot jobs board):** the same
  session, frame generation on. NumLock at 03:23:46 with the jobs board
  open (census #2, both frames complete in tail segments 4-7). Both frames
  end with the same `CopyResource`, 2560x1440 format 28 to 2560x1440
  format 28, into the same two resources as at the terminal, then only
  query ends. The UI layer's lines at 03:23:19 and 03:23:49: every frame
  composited (572 and 705), none refused, and every `flight-hud` draw
  taken (7585 and 8753), no holo-panel draw. So the on-foot jobs board,
  the on-foot kin of the Mission board (S3), is composited after the
  upscale (A1), with nothing after the copy (no A3 or A4).
- **2026-11-30, Flight 36 (E10, census half):** the same session, frame
  generation on. NumLock at 03:24:57.074 while walking toward the Vista Genomics
  force field (census #3, both frames complete). Each frame draws the
  colour pass `46546443/AD050E52` twice into the scene target, and no dark
  pass or circle pair. Both frames end with the same 1:1 `CopyResource`
  (2560x1440, format 28) and nothing after it. No before-state screen
  recording is needed (the user, 2026-11-30), so E10 is closed.
- **2026-11-30, Flight 37 (E9, census at the boarding circle):** the same
  session. NumLock at 03:27:26 with the circle's centre at the screen
  centre (census #4, both frames complete). Per frame, in this order: the
  floor quad `4EF6DDB0/098C0764` (6 vertices), then `D005EBB1/302226F2`
  with 4608 vertices, then `D005EBB1/302226F2` with 768 vertices. All three
  draw into the scene target with alpha blend and no depth write
  (`ds=17wZ`). Both circle draws bind the holographic material's 6x1
  slot-0 texture and a 256x256 texture in format 70 (BC1). The 4608-vertex
  draw's third texture is 1x1, the 768-vertex draw's is 256x256 BC1. A
  census does not say which pixels a draw covers, so E9 (which draw is the
  ring and which the wall) would need F2 at the circle. For the fix this
  matters little: both draws share the pair and the state, so a fix keyed
  on `D005EBB1/302226F2` covers both. E9 is closed here (the user,
  2026-11-30), without the F2 press.
- **2026-11-30, Flight 38 (the in-game Esc menu):** the same session. By
  eye: moving the highlight in the Esc menu leaves artifacts on the menu
  items under frame generation, and not under XeSS-SR or the other
  upscalers alone. Frame generation switched on at 03:30:28; NumLock at
  03:30:32 (census #5, both frames complete). Both frames end with the
  same 1:1 `CopyResource` (2560x1440, format 28) and nothing after it.
  The UI layer's 30 s line at 03:31:19: all 780 frames composited, none
  refused, every UI draw taken (9360 holo-panel and 10306 `flight-hud`
  draws). So the Esc menu is composited after the upscale and only
  XeSS-FG interpolates it: A1, with A5's mechanism (the highlight moves
  with no motion vector), as on the Mission board (S3). The HUD-less mode
  covers it, and E1 now covers the Esc menu too.
- **2026-11-30, Flight 39 (E5, census of the main menu):** the same
  session, frame generation on (enabled at 03:32:20). NumLock at 03:32:58
  on the main menu screen (census #6, both frames complete, 689 and 692
  rows).
  - The frame ends with the same 1:1 `CopyResource` as in game (2560x1440
    format 28 to 2560x1440 format 28), nothing after it (no A3 or A4).
  - The scene and its post-processing draw at render size (2496x1404 and
    smaller). Then 16 draws go into the copy's source, the 2560x1440
    output texture: a 3-vertex full-screen blit (`20F383BB/DED87960`,
    no blend), then the menu's quads and text, alpha-blended
    (`4EF6DDB0/8ADB2A81` with 384 vertices, `C4B4B334/0146ABCC`,
    `A888D510/9107E72C` and `/015EF934`, `B018D143/DB6BCB63`,
    `1D65FB79/9F366C4E` with 282 vertices). So the menu UI is drawn
    after the upscale, and is not in the resolve input. Inferred from the
    draw order: no pixel capture was taken here.
  - The UI layer takes none of it: its 30 s line at 03:33:19 has every
    family at 0 and `composite-none=990` of 990. The game draws the menu
    straight into the output texture, so XeSS-FG gets it inside the image
    it interpolates (A1).
  - For the HUD-less design: on the main menu, a snapshot at the UI
    layer's composite already holds the menu. A HUD-less image there must
    be taken from the output texture after the full-screen blit and before
    the first menu draw, or the main menu needs frame generation off (A2).
  - Corrected on 2026-11-30: the first sentence of the point above is wrong.
    `20F383BB/DED87960` is the game's output copy itself (`kCopyVs` and
    `kCopyPs` in `flat_mono_frame.h`), the "full-screen blit" of this list.
    The UI layer writes the HUD into that copy's input before it draws, and
    the menu is drawn into the output after it. So the output right after the
    copy holds no menu, and the HUD-less picture can be taken there.
- **2026-11-30, Flight 40 (E5, pixels of the main menu):** the same
  session. Shift+NumLock at 03:35:15 while scrolling through the main
  menu's entries, frames 43295-43296 and 43311 (`mode: xess`). The resolve
  input (color) and XeSS-SR's output (final) show only the 3D hangar and
  the ship: no menu and no orange highlight. The orange ring on the floor
  is a static marking of the scene. So the highlight is in the menu
  draws after the upscale (Flight 39), and not in XeSS-SR's input. S7's
  orange splashes are XeSS-FG interpolating the menu (A1). A HUD-less
  image taken before the first menu draw, or frame generation off on the
  main menu, covers them. E5 is closed.
- **2026-11-30, Flight 41 (S7, census of the Continue screen):** the same
  session. NumLock at 03:38:39 while scrolling through the Continue
  screen's session cards (census #8, both frames complete). The frame is
  built as on the main menu (Flight 39): the same 1:1 `CopyResource` at
  the end with nothing after it, and the cards drawn into the 2560x1440
  output texture after the upscale, with the same shader pairs (34 draws
  in frame 0: `C4B4B334/0146ABCC`, `A888D510/9107E72C` and `/015EF934`,
  `B018D143/DB6BCB63`, `20F383BB/DED87960`, `1D65FB79/9F366C4E`,
  `4EF6DDB0/8ADB2A81`). The UI layer composites nothing there. So S7's
  orange splashes come from XeSS-FG interpolating the cards (A1), covered
  as for the main menu.
- **2026-11-30, Flight 42 (E1 in the galaxy map):** the same session.
  NumLock at 03:40:20 in the galaxy map (census #9, both frames complete,
  299 and 300 rows). The frame ends with the same 1:1 `CopyResource`
  (2560x1440 format 28) and nothing after it. Frame generation was off
  for the whole visit: `xess-fg: frame generation disabled at frame 54187:
  no XeSS-SR resolve tagged this frame` at 03:40:08, enabled again at
  03:40:41 after the map closed. The map has no XeSS-SR resolve, so
  XeSS-FG makes no frames there, and the HUD-less mode has nothing to do
  in it. The UI layer's map path took the map's draws (canvas 72817 of
  72847, sprite 68866 of 68921 in the 30 s to 03:40:20; the rest refused
  as `tone-unproven`).
- **2026-11-30, Flight 43 (S10, a holographic bobblehead in the cockpit):**
  a new session. By eye: a holographic bobblehead ornament on the dash
  smears while the ship rotates, under XeSS-SR and TAA, not with AA off.
  Frame generation makes no visible difference. NumLock at 03:55:51
  (census #1). The only draws of the holographic family are the cockpit's
  three `46546443/7A0CBF59` per frame (60, 120 and 90 vertices), alpha
  blend, depth write off (`ds=17wZ`), into the scene target, as in every
  cockpit census (E8). So the bobblehead is most likely one of them
  (inferred: no F2 or pixel capture names it). With no depth of its own,
  its pixels take the motion of what lies behind the cockpit glass, the
  world turning past, while the bobblehead rides the ship. That is B5's
  mechanism (the visor): TAA and XeSS-SR blend history at the wrong place,
  and AA off has no history. A fix gives these cockpit holograms the
  ship's motion, as the visor needs the head's: the B5 fix's scope, keyed on
  `46546443/7A0CBF59`.
  - The bobblehead also wobbles on its own. The ship's motion removes the
    large error (the world's motion behind the glass, tens to hundreds of
    pixels per frame on a turn). What remains is the wobble, a small motion
    around a fixed point that the vectors would not describe. TAA's and
    XeSS-SR's history limits keep an error that small to slight softness
    at most. To cover the wobble too: if the game moves the bobblehead as
    an object with its own engine record (positions this frame and last),
    the B5 fix can use that record instead of the ship's motion and get the
    wobble exactly. If the wobble is made in its vertex shader, the record
    does not see it, and the ship's motion is the limit. Check which,
    during the B5 fix's design: no flight is needed for it now.
- **2026-11-30, Flight 44 (E1 and E8 in the SRV, driving):** a new session.
  NumLock at 04:01:32 while driving the SRV (census #2, both frames
  complete). The frame ends with the same 1:1 `CopyResource` (2560x1440
  format 28) and nothing after it, so E1 holds in the SRV too. No draw of
  the colour pass, the dark pass, the circle pair, the visor pair or the
  cockpit holograms (`46546443/7A0CBF59`) in either frame: for E8, the SRV
  draws none of the holographic pairs. The UI layer's 30 s lines from
  04:01:55 to 04:02:55: every frame composited (1035 to 1060), none
  refused, and every UI draw taken (about 11500 holo-panel and 3200 to
  4100 `flight-hud` draws per window). The vehicle frame was on for the
  SRV's cockpit (`rig="TestBuggy_Cockpit"`, every frame with a frame).
  The log kept no frame generation switch line for this session.
- **2026-11-30, Flight 45 (E8 with the Genetic Sampler out):** the same
  session. NumLock at 04:09:48 (census #3, both frames complete). The only
  holographic pair is the visor's, `B553BB47/68ABCB9F` (1 draw per frame).
  No colour pass, dark pass, circle pair or cockpit hologram. So the
  Genetic Sampler draws none of the pairs the depth fix keys on.
  - By eye (new, S15): the Genetic Sampler ghosts against the sky when a
    sprint starts or ends. Not explained yet. A guess, not tested: the
    tool's sprint animation moves it against the camera, and its vectors
    may carry only the camera's motion, as for the NPCs' skeletal motion
    (B6). Against the sky the ghost shows most, because the sky behind
    has no detail of its own to hide it. Whether XeSS-SR alone or TAA show
    it, and the motion plane over the tool while sprinting (Shift+NumLock),
    would test it.
- **2026-11-30, Flight 46 (S15, the Genetic Sampler while raised or
  lowered):** the same session. By eye: the sampler ghosts against the sky
  while running, and more while it is raised or lowered at a sprint's
  start or end. Shift+NumLock at 03:11:41 (capture time) during the
  animation, frames 54669-54670 and 54685 (`mode: xess`).
  - The arm, wrist and canister carry first-person records (slots -325 and
    -221) and their own motion: (-51,+10) to (-31,+28) px in frame 54669.
  - The claw head at the top of the tool (about x 1760-2200, y 80-500) is
    refused: rejection 255, motion 0, under first-person records that
    change from frame to frame (-663, then -461). The sky behind it moves
    about 2 px.
  - Over the whole tool: 118426 of 621012 first-person pixels are refused
    in frame 54669 (19 %), 129856 of 645225 in frame 54670 (20 %), and
    44906 of 414978 in frame 54685, when the tool had moved off most of the
    sample points. Nearly all of them (114263, 116463 and 43391) have
    motion 0. Their records (about -1079 to -675) are many small ones.
  - So about a fifth of a fast-moving tool reaches XeSS-SR, and XeSS-FG,
    with motion 0. XeSS-SR takes no rejection input, so it reads its
    history at the same place and the claw ghosts. The faster the tool
    moves (raise, lower), the further apart the two, so the ghost grows.
    This is B8, new. Which first-person refusal rule refuses these draws
    is not read yet: the log's foreground refusal lines for the frame
    rotated out. The next step is a capture whose log keeps those lines
    (copy right after the press), then reading the rule in the
    foreground code.
- **2026-11-30, Flight 47 (S15 again, the refusal's reason):** the same
  session, frame generation on. Shift+NumLock at 04:14:40 while the
  Genetic Sampler was raised or lowered, frames 60341-60342, the log
  copied at once.
  - The capture repeats Flight 46: 124393 of 629517 first-person pixels
    refused in frame 60341 (125453 of 646362 in 60342), 114806 of them with
    motion 0, while the rest of the tool moves about 33 px.
  - Not a capture refusal: the foreground summary's per-pixel refused
    draws (574: `history-budget` 53, other 521) are session totals and do
    not change from 04:14:32 to 04:14:56. The history held 93 of its 128
    records. Its `history-budget` line names an older frame (50141).
  - The refusal census of the captured frame (04:14:46): `refused=129352`,
    `weapon-refused=124393`, by reason `unspecified=9587
    ambiguous=114806`. The ambiguous count equals the count of refused
    pixels with motion 0. In the next windows, `ambiguous` is still over
    99 % of the refused tool pixels (841651 of 845273, then 1090528 of
    1096895).
  - `ambiguous` is `kFlatMonoWeaponReasonAmbiguous`
    (`flat_mono_refusal.h:53`): several priors matched and their previous
    positions or phases differ. The foreground map finds more than one
    draw in the previous frame that fits the pixel's current draw, with
    different previous positions, so it gives the pixel no history and no
    motion. The changing small records over the claw (Flight 46) fit a
    claw built of several identical parts, each of which matches the
    others' priors. That is inferred: no capture names the claw's draws.
  - B8's cause: the first-person map refuses ambiguous prior matches, and
    on a fast-moving tool made of repeated identical parts this covers
    about a fifth of it. XeSS-SR, which takes no rejection input, reads
    motion 0 as still and ghosts it. A fix direction for its own PR: tell
    the repeated parts apart (draw order within the frame, or the
    instance) so that each finds its own prior, or, where the matches
    disagree, take the camera-plus-tool motion of the draw's neighbours
    instead of 0.
- **2026-11-30, Flight 48 (E8, the Genetic Sampler lowered, its label in
  view):** the same session. Flights 45-47 had the sampler raised or being
  raised, with its holographic label out of frame; this NumLock (04:18:37,
  census #6, both frames complete) has it lowered with the label on
  screen. The only holographic-family draws are 3 per frame of the visor
  pair `B553BB47/68ABCB9F` (3 vertices each). No colour pass, dark pass,
  circle pair or cockpit hologram. So the sampler's label, like the other
  tool labels (S13, Flights 24-27), does not use the pairs the depth fix
  keys on. The frame ends with the same 1:1 copy, nothing after it.
- **2026-11-30, Flight 49 (E8, the Arc Cutter):** the same session. NumLock
  at 04:20:51 with the Arc Cutter out, lowered (census #7, both frames
  complete). The only holographic-family draws are 4 per frame of the
  visor pair `B553BB47/68ABCB9F` (3 vertices each). No colour pass, dark
  pass, circle pair or cockpit hologram. The frame ends with the same 1:1
  copy, nothing after it. E8 is closed: of everything checked (the hand
  tools, the SRV, the cockpit in flight and docked), only the station's
  adverts, banners, arrows and force fields draw with the colour and dark
  passes, and only the boarding circle with `D005EBB1/302226F2`. The
  cockpit's holograms use VS `46546443` with PS `7A0CBF59`, and some
  passes also draw into a 256x256 target (Offline evidence, E8). The fix
  keys on full pairs, in the scene target only.
- **2026-11-30, Flight 50 (HUD-less mode, HOLD only):** Steam, Arc B580,
  3840x2160 at 144 Hz, 3 generated frames, `fix.ui_quality` 100. The cockpit
  HUD was always left out of the HUD-less picture. An earlier try flew an
  older DLL by mistake and tested nothing.
  - By eye: the main menu is fixed, and in the ship the artifacts are gone,
    the side panels included. New: while the view turns to the side panels or
    back, the whole ship HUD jumps and shows artifacts.
  - Log: `hud-less picture on`; the 30 s windows around the turn have every
    frame from the output copy, none refused or failed.
  - Pixel capture at 09:53:19: the view turns about 3.5 degrees in one frame
    (the capture was slowing the game). It holds the resolve's textures only,
    no generated frame.
- **2026-11-30, Flight 51 (the same, `fix.ui_quality` off):** the HUD is then
  in the scene and in the HUD-less picture. By eye: the jumping on free look
  is gone. The upscaler also processed the HUD, so this is not a clean
  comparison. Also by eye: motion in turns feels like 25 to 30 frames a second
  under a high frame counter. Not examined: the log has 48 rendered frames a
  second with 3 generated each on 144 Hz, and many 5 s windows with long
  frames. Set aside.
- **2026-11-30, Flight 52 (HOLD/FOLLOW at 0.05):**
  - By eye: side panel highlight changes are clean while the ship is steady.
    While the ship turns with the view still, the old artifacts show. The
    reporter's guess: the camera's tilt under the turn's G-forces trips the
    switch.
  - Log: with the ship still, the view measures under 0.01 degrees a frame.
    In ship turns it is often 0.05 to 0.2, so FOLLOW was on in most of those
    frames (821 of 898 in one 30 s window).
- **2026-11-30, Flight 53 (HOLD/FOLLOW at 1.0, set through the
  threshold key):** by eye, no remaining artifacts.
  - `hud_motion_20261130_112710.csv`, 16090 frames, all at 1.0.
  - FOLLOW came on 25 times. 24 had a peak of 3.9 to 17 degrees a frame (taken
    to be quick looks). One peaked at 1.41 during a ship turn and lasted 18
    frames, probably a false switch.
  - Of 13757 measured frames in HOLD, 229 moved more than 0.2 degrees and 13
    more than 0.4. The largest was 0.89.
  - The quaternion's sense is the right one: with the ship turning 1 to 2
    degrees a frame, the view in the ship has a median of 0.04 degrees; with
    the other sense, 2.1. The remaining movement does not grow in step with
    the ship's turn.
  - 15144 frames were measured. Of the rest, most had no camera in that
    frame, and 64 had a camera but no ship pose.
- **2026-11-30, Flight 54 (HOLD/FOLLOW, 1.0 as the built-in default):** by
  eye, the fix is successful.
  - `hud_motion_20261130_120841.csv` (a per-frame file of the flight builds),
    9597 frames, 8402 measured.
  - FOLLOW came on 18 times, each at a peak of 8.3 to 14.1 degrees a frame
    (taken to be quick looks). No false switch.
  - In HOLD the view never moved more than 0.4 degrees a frame.
  - The flight builds of Flights 52-54 logged each frame's measurement and the
    switches. That logging is not in the committed code.
- **2026-11-30, Flight 55 (S16, radar contacts, Shift+NumLock):** log
  `edvr_gfx_20261130_120817`, build `v0.23.0-131-ga176563a-dirty`, XeSS with
  frame generation, render 2496x1404, output 2560x1440. Pixel capture frames
  12806 and 12807 (12:12:12), in the cockpit, with the radar in view.
  - By eye: the green ship contacts on the radar smear when they move fast.
  - The radar is drawn in the scene, not by the UI layer. It is in the
    resolve input (`color`) with the rest of the dash.
  - Contacts and their stems have depth (0.011 to 0.012), like the radar
    disc and the dash around them (0.011 to 0.015).
  - Every sampled contact pixel has the dash's motion, about (0.00, +0.05)
    px. The sky has about (+1.6, -2.7) px.
  - Between the two frames, 8082 pixels in the radar area change by more
    than 60 (sum of RGB), against 1300 in a dash area of the same size.
    The contacts move on the radar, but their vectors say they stand still
    on the dash.
  - B9's cause: the radar's contacts move over a surface fixed to the ship,
    and their pixels get the ship's motion, not their own. XeSS-SR and
    frame generation then blend or warp them with the wrong history. It is
    the same family as B4 (content that moves without motion) and as the
    bobblehead's own wobble (Flight 43). It is not A1, because the radar
    is not UI. A fix needs each contact's own motion. Flight 56 looks for
    the contact draws.
- **2026-11-30, Flight 56 (S16, NumLock and F2 with the radar in view):** log
  `edvr_gfx_20261130_124744`, census #1 (12:49:24, frame 6832). The F2 press
  logged nothing: this build has no `hotkey.blend_probe` key bound.
  - The census names no pixels, so no draw is proven to paint a contact.
    Two groups in the scene target fit, both blended with depth test on and
    depth write off (`17wZ`), late in the frame, before the cockpit
    holograms (`46546443/7A0CBF59`):
    - VS `9AEC596A` / PS `3789CA20`: 20 small draws (30 or 36 indices), all
      from one vertex buffer. Their start offsets change from frame 0 to
      frame 1 (for example 102, 252, 0 become 96, 258, 0). So the game
      rebuilds this geometry each frame, and its draw order does not keep
      one contact on one draw. This is the best fit for the contacts.
    - VS `2CECEC30` / PS `A4D03619`: 12 quads and 3 draws of 18 indices,
      the same counts as in Flight 43. It fits the stems and base marks less
      well, because its counts did not change.
  - Because the contacts write no depth, Flight 55's depth at a contact is
    the radar disc's. That fits.
  - Design input for B9's fix: per-frame geometry with no stable draw
    identity means the vertex history cannot pair a contact with its prior
    by draw order. It can pair by position in the buffer only if the game
    keeps each contact's vertices together. The fix design must prove the
    pairing first. An F10 draw-window capture at a contact pixel proves
    which pair paints it.
- **2026-11-30, Flight 57 (S17, on foot with the HUD-less fix, two
  Shift+NumLock presses):** log `edvr_gfx_20261130_144929`, the Flight 54
  build (HOLD/FOLLOW at 1.0), XeSS with frame generation, render 2496x1404,
  output 2560x1440. Pixel captures `20261130_135120_852_25204_1` (frames
  8220 and 8221) and `20261130_135803_159_25204_5` (frames 14516 and 14517,
  14:58:06, during a fast turn).
  - By eye: on foot, the geometry behind the radar and the compass snaps and
    is dragged along with them. Close geometry drags most. With frame
    generation off and XeSS-SR on, it is gone. In the SRV, the dark
    backdrop of the side panels drags too, but the panel text does not.
    Flight 58 shows that the SRV case has another cause (B10).
  - The log: the HUD-less picture is on (`BACKBUFFER_HUDLESS`), with no
    refused or failed frames. On foot the switch is always HOLD (526 of 526
    frames in one 30-second window), so the HUD stays UI.
  - The radar and the compass are not in the resolve input or in XeSS-SR's
    output. They are UI, drawn after the scene.
  - The scene's motion behind them is right. Frame 14516, moved by frame
    14517's vectors, matches frame 14517 with a mean error of 1.0 under the
    compass (29.2 with no motion) and 4.4 under the radar (8.2 with no
    motion). The median motion is 218 px a frame, so the turn was fast.
    Frames 8220 and 8221 give the same result under the radar (5.4, against
    10.5 with no motion).
  - A8's cause (inferred, because no generated frame is captured): in
    `BACKBUFFER_HUDLESS` mode XeSS-FG gets no UI alpha. It finds the UI as
    the difference between the back buffer and the HUD-less picture. Under
    a see-through dark backdrop, that difference also holds the scene that
    shows through, so a rendered frame's scene is pasted into each
    generated frame. Close geometry moves most between frames, so its copy
    is the most visible. The design warned of this (## Design).
  - A fix direction, not checked: mode
    `BACKBUFFER_HUDLESS_UITEXTURE`, with the flat UI layer given to
    XeSS-FG as a UI texture with alpha. The layer keeps a colour multiply
    for each channel, which one alpha value cannot hold, so tinted
    backdrops need an approximation.
- **2026-11-30, the check flight (log `edvr_gfx_20261130_142022`, build
  `6B0D5411`, frame generation on):** main menu and Continue clean. In the
  cockpit, including a slow look, no stepping and the glow fine. On foot, the
  helmet UI and the tool labels do not tear, and the visor reflections still
  jump (B5). Station menus from a landed ship are fixed. Terminals are mostly
  fixed. `hud-less 30s` shows no refused or failed take.
- **2026-11-30 to 2026-12-02, Flights 58-60 and 67-68 and two F2 captures
  (S18, the SRV side panel backdrop):** logs `edvr_gfx_20261130_144929`
  (58-60), `edvr_gfx_20261130_231654` (67-68) and
  `edvr_gfx_20261202_123015`. Pixel captures `20261130_140307_465_25204_9`,
  `20261130_141908_865_25204_13`, `20261130_223337_455_13320_1`,
  `20261130_223621_004_13320_9`, `20261202_114741_509_30808_1` and
  `20261202_120000_513_30808_5`.
  - The panel's dark backdrop is in the resolve input with frame generation
    on (Flight 58) and off (Flight 60), and with `fix.ui_quality` on
    (Flight 67) and off (Flight 68). XeSS-SR's output keeps it. So the box
    is part of the scene picture. It is not a leftover of ED-UP's UI layer.
  - F2 at the box centre names the draw: VS `2CECEC3065EF0D4A` / PS
    `A4D03619D631B186`, one quad, blend ONE / INV_SRC_ALPHA, depth test
    GREATER_EQUAL, no depth write. It makes the centre about 98 percent
    black. It comes right before the panel's own draw (`81216C77` /
    `A2965EC2`), which the UI layer takes.
  - The same pair draws about 20 other HUD quads a frame, some of them
    stencil-only. Only its place right before a `81216C77` draw tells the
    backdrop from the others.
  - The box stays fixed on the screen: colour error 1.0 to 1.6 with no
    shift, and 3.0 to 4.8 with a shift by its own vectors. But its pixels have
    the ground's depth and motion. In the moving capture of 2026-12-02 the
    box core has (+308, -10) px, the ground (+304, +2) and the SRV body
    (+2.5, +13). Generated frames move the box with the ground by up to one
    rendered step, so it drags.
  - B10: a see-through scene draw with no depth or motion of its own, the
    same family as B3. Its right motion is the cab's, about 0 on the screen.
- **2026-11-30, Flight 61 (S8, a settlement terminal's staff list,
  Shift+NumLock while scrolling):** log `edvr_gfx_20261130_155110`, build
  `v0.23.0-131-ga176563a-dirty`, XeSS, render 2496x1404. Pixel capture
  `20261130_145647_418_17392_1`, frames 18172 and 18173.
  - By eye: scrolling a long list (the station's personnel) blurs under
    XeSS-SR and TAA. Frame generation adds nothing visible.
  - The terminal screen, the list included, is in the resolve input with
    depth (about 0.04), so it is a surface in the scene, not UI.
  - Every sampled pixel of the screen has motion 0, the same as the still
    terminal frame around it: list text, list rows, header and side panel.
  - The list did not move between the two captured frames: the best match
    of the list area is no shift (mean error 1.1, against 2.1 for one
    pixel). So the capture shows the premise but not a scrolling frame.
  - B4's premise holds for the terminal: its content can only get the
    surface's motion. When the list scrolls, its rows move with motion 0,
    and XeSS-SR and TAA blend each row with the one that was there before.
    That fits the blur. Flight 62 captures a moving list.
- **2026-11-30, Flight 62 (S8, the same terminal, Shift+NumLock while
  holding the scroll key):** the same log, pixel capture
  `20261130_150116_491_17392_5`, frames 25978 and 25979.
  - The list moves between the two frames: it jumps by three whole rows
    (about 490 px in the render). The row that was the highlighted top row
    in frame 25978 is the fourth row in frame 25979, and three new rows
    are above it. The side panel does not change (mean difference 0.1).
  - The list's motion is 0 in both frames (largest value 0.0003 px), and
    its depth is the screen's (about 0.04).
  - B4 for the terminal: CONFIRMED. The list's rows move up to hundreds of
    pixels a frame, while their vectors say they stand still, so XeSS-SR
    and TAA blend each row with a different row. A fix needs the scroll's
    own offset as the motion of the list's pixels, as the B4 fix
    needs for the ads. The game scrolls in whole rows, so each frame's
    offset is a whole number of rows. Where in the frame the list's draws
    are, and how to read the scroll offset, is not measured: a NumLock
    census while scrolling names the draws.
- **2026-11-30, Flights 63-64 (S8, the same terminal: NumLock and F2 with
  the list still and while scrolling):** the same log. Kept: F2 probes at
  16:03:01 and 16:03:38, census #4 (16:03:36) from frame 0 draw #9615 on,
  census #5 (16:04:57) from frame 0 draw #6443 on. Census #2, #3 and the
  starts of #4 and #5 were lost to log rotation.
  - The flat census stops at 32768 lines (2 frames). In a settlement the
    shadow passes fill most of it, and frame 1 never reaches the scene.
  - The F2 probe names no list draw. It tests only the scene target
    (`R11G11B10_FLOAT`), and at the centre it found only lights, fog and
    the visor.
  - The slot probe at the centre (census #4): every pixel is on the screen
    (depth 0.0405), joined to one engine record (slot 943), with a stored
    depth change of 0.
  - Best candidate for the list (both censuses): VS `5B4D8E894EEDA8B4` /
    PS `4375B72964F386CD`, 209 small draws (3 to 15 indices) into a
    2496x1404 G-buffer target (format 23), blended, depth test on and
    depth write off (`17wZ`). Each draw is instanced (8 instances), with
    two instance buffers. The vertex buffer, index buffer and index range
    are the same in both censuses, and the start instance differs (1612
    against 1601). That fits a list whose rows are placed by per-frame
    instance data. It is not proven: no capture ties these draws to the
    list's pixels.
  - Design input for B4 on terminals: the screen surface has an engine
    record with motion 0, and the list sits on it as instanced quads
    written each frame. A fix could find each row's offset by comparing
    its instance data with the last frame's, as the animated vertex
    history does for vertices. That needs a way to pair a row with its
    previous instance, which the game's whole-row jumps (Flight 62) make
    hard: a row's quads can move to another instance slot.
  - The draws that build these quads are drawn before the scene's light
    pass, so this list's blur is not frame generation's: it fits the user's
    report (XeSS-SR and TAA, no change with frame generation).
- **2026-11-30, Flight 65 (a starport terminal, Shift+NumLock, menu held
  still):** log `edvr_gfx_20261130_155110`, capture `20261130_213829_751_17392_9`
  (frames 872118-872119), census #6 at 22:38:30. Census #6 is complete
  (18970 lines, not truncated): a starport has no large shadow pass.
  - The screen showed the station main menu. No list was on screen, so
    this capture does not show B4.
  - The slot probe at the centre: every pixel is on the screen (depth
    0.0394), joined to one engine record, with a stored depth change of 0.
  - Ruled out: the Flight 63-64 candidate as the list's draw, because it
    is not list-specific. In census #6 frame 1,
    VS `5B4D8E89` / PS `4375B729` makes 47 draws into the same G-buffer
    target, with 6 to 114 indices and 1 to 6 instances each. It is a
    general shader that the station also uses. The list's draws are still
    not named.
- **2026-11-30, Flight 66 (the same starport terminal, Shift+NumLock while
  scrolling the public message board):** capture
  `20261130_214154_382_17392_13` (frames 876002-876003), census #7 at
  22:41:55, complete (17862 lines, not truncated).
  - This list scrolls smoothly, not in whole rows. Between the two frames
    the text moves up 47 px (the best colour match over the list), but the
    motion vectors on the list are 0 and its depth is the screen's
    (0.040-0.043). B4 on terminal lists is confirmed for smooth scrolls
    too.
  - Census #7 against the still menu's census #6: no new draw that fits
    the text. The only new G-buffer draw, VS `0B71713B` / PS `FA7411BF`
    (96 indices, two 1024x2048 compressed textures), fits the portrait
    that appears beside the board. The text's draws are still not named.
    They are not drawn in the scene pass.
  - The terminal's whole screen is built off-screen and then drawn onto
    the screen surface as one texture. At the start of each frame, about
    40 draws (VS `666EF0C4` / PS `C0C4E641` and VS `1012E00B` /
    PS `5A887A68`) write a panel texture: logged as 5907x3323, sRGB
    (format 27), with its own depth buffer. Later in the same frame, one
    draw (VS `889A5279` / PS `EBA95E15`, 54 indices) reads that texture
    and writes the screen surface into the G-buffer. No copy joins the
    two. The same draw reads a 5907x3323 panel texture in census #6 (the
    still menu) and in the settlement's census #5 (Flight 64).
  - That size is not the game's own. `fix.ui_quality` was on, and its log
    line says that the game sizes panels x1.5385 (render 2496x1404, display
    2560x1440, target 150%). Without that factor the panel is 3840x2160.
    The factor follows the setting, so a fix must not find the screen by the
    panel's size.
  - Design input for B4 on terminals: a fix does not need the text's
    motion. It can mark the pixels of the screen draw (`889A5279` /
    `EBA95E15`) and keep them out of XeSS-SR's history, for example
    through the reactive mask. This covers every list, scroll style and
    animation on the screen.
- **2026-12-02, F2 at a holo landing pad number (S6):** 13:23:34, frames
  120398 to 120400. Two draws of the S6 colour pair (VS `46546443` / PS
  `AD050E52`) have 36 indices each. They cover about 21700 and 5400 of the
  9216 window pixels. Blend SRC_ALPHA / INV_SRC_ALPHA, write mask RGB, depth test
  GREATER_EQUAL, no depth write. The centre's blue is 0.32, 1.78 and 1.03 in
  the three frames, so the number flickers by itself. It is a B3 case.
- **2026-12-03, the on-foot HUD replay (S17), by eye and by log:** logs
  `edvr_gfx_20261203_194509` (key on) and `edvr_gfx_20261203_200216` (key
  off), build `6B10113B`. The test version replays the on-foot radar and
  compass draws into XeSS-FG's UI texture, with alpha as coverage.
  - By eye: on foot, the ground behind the radar and the compass no longer
    snaps. The A/B with `advanced.xess_fg_ui_texture` off (a key until
    2026-12-07) shows the snapping,
    so the replay causes the fix. The main menu, a station menu and the ship
    HUD show no change.
  - Log: each on-foot frame replays all 6 draws (`frames=1006 draws=6036
    replayed=6036`), with `size-mismatch`, `no-rtv` and `no-blend` at 0. The
    UI texture counters show `copy-failed=0 tag-failed=0`. The menus replay
    nothing, so the on-foot flag keeps them out.
  - Not measured: the texture's alpha values. Two bare NumLock presses made
    draw censuses #1 (22:29:26) and #2 (22:32:07) in log
    `edvr_gfx_20261203_222734`. A census lists draws, not pixels. A later
    Shift+NumLock press made pixel capture `20261203_213651_196_31932_1`
    (frames 6543 and 6544, log `edvr_gfx_20261203_223528`). Its files are
    colour, depth, motion, rejection, raw, final, slots and pool: the UI
    texture is not among them, so its alpha under the radar and the compass
    is still not read. Reading it needs a capture of the UI texture in the
    dump. Log rotation
    cut both censuses: #1 keeps 10319 draws of frame 0 (the HUD is in the
    lost frame 1), and #2 keeps only the end of frame 1 (draws 6071 on).
  - What census #2 frame 1 shows (draws 14994 to 15006, all into the
    display picture `r=@595`, 2560x1440):
    - The output draw `20F383BB/DED87960`, then six `D46473DB/602C97FB`
      draws, then the six on-foot HUD draws: `C4B4B334/0146ABCC` (3600
      indices), `B10B032B/DB899F4B` (6, 3600 and 624) and `A888D510/015EF934`
      (6, twice). That is the table in the plan, except that `C4B4B334` comes
      before the first `B10B032B` draw.
    - Every one of them has colour write mask `bm=7`: RGB, no alpha. This
      confirms that the game drops the HUD's alpha through the mask.
    - `A888D510` writes the stencil (`so=r00/w04`, write mask 4, read mask
      0). With no read mask, its stencil test cannot depend on the buffer's
      contents, so the replay loses nothing by leaving the stencil writes off.
    - The census lists only the game's six draws, so the replay's own six are
      not in it.
  - Design decision: the replay issues each draw a second time. Another way
    is to draw the six HUD draws only into the UI texture, then lay that
    texture over the display picture in one pass (`out = ui.rgb + screen *
    (1 - ui.a)`). It gives the same picture, apart from 8-bit rounding. It is
    not built, for three reasons:
    - The one pass reads and writes the whole 2560x1440 frame. The six
      replay draws touch only the HUD's pixels, so the saving may be zero or
      negative.
    - The game's draws would have to be redirected away from the screen. The
      six opaque `D46473DB/602C97FB` draws between the output draw and the
      HUD sample the picture and must stay untouched. The stencil test of
      `A888D510` must behave the same. Until the pass runs, anything that
      reads the picture sees no HUD. The replay never changes the game's own
      frame.
    - The ship HUD's UI layer composite costs about 0.25 ms a frame in all
      (GPU census). The replay's six small draws are expected to be well
      below that, but they are not timed.
  - Revisit it if a GPU timing of the replay shows more than about 0.1 ms a
    frame. The replay then needs its own timing owner in the GPU census.
- **2026-12-04, floating labels step at the rendered rate (B11, a follow-up
  to S13):** log `edvr_gfx_20261204_231326`, on foot, frame generation at 4x.
  - By eye: at a low frame rate, the floating labels over NPCs, tools and
    objects move only on rendered frames. The world under them moves at the
    presented rate, so the labels look jumpy. The tool's own screens are
    scene draws with the right motion (frame 32650), and they are fine.
  - Log at 23:21:03: `on-foot hud 30s: frames=459 draws=3289
    replayed=3289`, about 15 rendered and 61 presented frames a second.
  - Cause: the labels are part of the on-foot HUD (`B10B032B/DB899F4B`,
    `C4B4B334/0146ABCC`, `A888D510/015EF934`, which draws is not known). The
    replay puts them into the UI texture, and XeSS-FG lays that texture
    unchanged over every generated frame. Flight 24 predicted this trade.
    Before the fix the labels were interpolated with the motion of what is
    under them, and they tore. Now they step.
  - A fix needs each label's own screen motion. Labels are quads inside
    batched draws, so the motion must be found for each quad or group of
    quads. A pixel capture cannot show the labels, because its planes are
    taken before the game's UI draws.
- **2026-12-04, B8's cause, from a probe build (S15):** two Shift+NumLock
  captures (frames 18049 and 8118), and a probe that logged each repeated
  draw for 32 frames after a press, in five windows of two sessions.
  - The claw: VS `8B589D25B2A0ADDC` / PS `7268762D11A610F2`, the same pair
    as the tool body. It is rings of eight identical prongs, 45 degrees
    apart, radius about 10 mm and 22 mm. Each prong is its own draw call,
    not an instanced draw. A frame has one key drawn 2 times and three keys
    drawn 8 times.
  - 33,000 claw pixels have rejection 255 and motion exactly 0. The pixels
    around them move 14 to 150 px a frame. `ambiguous` (reason 7) is 98 to
    99 % of the weapon refusals.
  - Why: the map matches a draw to the previous frame's draws of its mesh
    key by pool identity. 677 of 710 live pool rows share one identity, so
    every prong matches every prior of its key. The priors sit at different
    places, so the draw is refused. The sibling pass keeps reason 7
    refused, so no prong can be a donor.
  - Position, rotation and pool slot cannot tell the prongs apart. The
    prongs are 40 to 90 px apart, and the tool moves 120 to 250 px a frame.
    They spin faster than the spacing. In frames 7477 and 7478 every prong
    moved to the other row of its pool pair and back.
  - Draw order can. In all five windows (held still twice, moving, scanner
    pulse, spin), the k-th draw of a key wrote the same record in every
    frame: 806 of 806, 802 of 802 and 1,608 of 1,608 pairs, and all of
    them in the still windows.
  - Not part of B8:
    - `unspecified` refusals, about 3,100 per 5 s.
    - Tool-body pixels at the screen's bottom edge, refused with motion.
    - 34,464 refused pixels outside first-person depth (the `range` class).
- **2026-12-04, frame generation stays off after a load (S19):** log
  `edvr_gfx_20261204_131740`, on foot at a planetary settlement.
  - 13:18:23: the stand-down starts at the load screen (`refused for
    no-3d-scene`), as normal.
  - For 5 minutes in a normal 3D view, frame generation does not come back.
    Every probe is refused with `conflicting-hdr-target-or-camera` (156, 175
    and 195 probes in the `still stood down` lines). `flat deferred
    second-camera` lines through the stand-down show a second camera on the
    HDR target: first camera `FCBB6030568E9578`, offender
    `4435F2E50020E7F3`, residual 0.0058 against a bound of 2.1e-8.
  - 13:23:46: a Shift+NumLock press ends it after 323.1 s and 210 probes.
    The line says `an F10 audit asked for everything`, because the capture
    asks for the same audit. Frame generation came on at 13:23:56. In an
    earlier session of the same day, a menu stand-down resumed after 11 s.
  - C1 (not proven): the stand-down resumes only on a probe frame whose
    chain it recognises, and the settlement's second camera fails every
    probe. Open: which draws form the second camera, and why the probe
    refuses a frame that the treated path accepts after the audit. The log
    does not write the first bad draw.
- **2026-12-04, a planet's surface smears in supercruise (S20):** log
  `edvr_gfx_20261204_231326`, census 5 (frames 50808 and 50809) and pixel
  capture `20261204_225306_144_36356_17` (frame 50811). The ship was near a
  planet after a Detailed Surface Scanner map, with a signal filter that
  shades areas blue. Render 2880x1620, output 3840x2160.
  - By eye: at some view angles, large blue areas smear and jump. In a
    turn, an area that the ship's structure uncovers shows a seam against
    the area that was already in view.
  - XeSS-SR's own output smears the planet already. Its high-frequency
    energy against the bicubic input is 0.47 on terrain and 0.36 on the
    blue. On the cockpit and the ship's nose it is 0.80 to 0.82. Blue and white boundaries sit about 15 px from their input place.
  - Every planet pixel has the plain camera term (`camera_no_slot`). The
    offline reprojection matches the motion to 0.005 px median. The camera
    moved 0.12 m that frame, so the term holds no supercruise travel. The
    planet motion path gave these pixels nothing. The surface is about 200
    to 300 km away.
  - The supercruise gate flips. The log has 14 `gate OFF ... no Flags read
    from Status.json` lines, each followed by `gate ON` one frame later,
    and each on a frame of 250 to 900 ms. After a flip, planets take the
    camera term for 2 frames or more. The approach had such long frames
    about every second.
  - Candidate overlay draws (not proven): `D95905C1/5BCB6B95`,
    `D1281DF4/97DBC87F` and `5E417E9D/BD801F2F` (with a 1024x512 map
    texture). They blend SRC_ALPHA / ONE after the planet shell and write
    no depth, so they take the planet's depth and motion.
  - B12: in supercruise the planet's pixels carry the turn but not the
    travel. XeSS-SR reprojects their history to the wrong place, and XeSS-FG
    gets the same vectors. The error is the travel's parallax, so it is
    largest across the direction of travel. The seam is a new pixel (no
    history, sharp) next to a smeared one. Open: why the planet path gave
    nothing, whether the gate flips are the whole cause, and whether the
    overlay also animates by itself (B4).
  - Also seen: about 11.5 % of the ship's nose pixels carry the world's
    camera term, not the ship's.
- **2026-12-05, B6 corrected (S12, no flight):** a second read of the Flight
  23 capture (`flat_pixels\20261130_005723_350_18448_1`, frames 49155 and
  49156).
  - The NPC is ten skinned pool records (slots 4013-4022, then 4038-4047),
    40448 px. Its centroid moves +29 px between the frames. No record is
    joined: the marker word is 0, so the prep gives them the camera term.
    Each record's previous block equals its current one, because skinned
    records never reach the emit.
  - The `engine_joined` records in the NPC's box (slots 543, 758, 880 and
    155) are the background at about 7.8 m, not the NPC at about 4.8 m.
  - Ruled out: Flight 23's "a joined record with a stale previous pose",
    because the joined records are the background. In flat, a skinned
    record has no motion source.
  - The engine keeps the previous bone palette (two buffers, by frame
    parity). The second skin (`docs/kinematic-motion-injection-2026-09-19.md`,
    F2) uses it in VR, with 0.19 to 0.26 px residual on a walking NPC. The
    flat prep can read its target, but in flat nothing writes it. The
    Flight 23 log has all five flat skinned pairs.
- **2026-12-05, visor droplets (S10):** after a long sprint, water droplets
  on the visor smear and drag across the ground under XeSS-FG, XeSS-SR and
  TAA. Log `edvr_gfx_20261205_151135` (render 2880x1620, display
  3840x2160), censuses #6 (standing) and #7 (sprinting). Log
  `edvr_gfx_20261205_154113`, censuses #1 and #2.
  - Both pairs of censuses hold the same shader pairs, so no extra draw
    makes the droplets. They are content of a draw that runs in every
    on-foot frame.
  - Candidate (inferred): B5's visor pass (`B553BB47/68ABCB9F`), one
    full-screen triangle with dual-source blend. It reads a copy of the
    scene and two small textures, and a droplet normal map fits one of
    them. Then the droplets get the ground's motion, as the visor lines do.
    F2 at 15:37:47 had no droplet at the centre (`dpx` 0), so it proves
    nothing.
  - A droplet refracts the moving ground, so its inside changes in every
    frame. Zero motion fits its shape, but its pixels also need their
    history dropped.
- **2026-12-05, a capture glitch:** the first Shift+NumLock press of a
  session can stop the jitter. In log `edvr_gfx_20261205_205703`, one frame
  after the press (frame 12161), the log has `flat projection failure event
  ... branch=private-first-seen-live code=9`. The capture's frame (12163)
  has jitter (0, 0) now and before, so the history is dropped and the
  capture cannot show ghosting. The second press restored normal jitter.
  The same happened on 2026-12-06 (frame 9399). If the capture's json
  has `jitter` (0, 0), press again. The cause is not
  investigated.
