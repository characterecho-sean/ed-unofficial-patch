# The install engine

The install engine is the code in `src\installer\` that finds the game, installs
or updates ED-UP, preserves the settings you have changed, keeps other mods
working, and can put everything back. `ed-up-launcher.exe` runs it, installing
from the release's files, which it has downloaded and checked
(`docs\design-launcher-2026-11-07.md`, `docs\design-manifest-schema2-2026-11-12.md`).

A standalone `edvr-installer.exe` used to be built from the same sources, with
the native pair, `openxr_loader.dll`, the notices, `edvr.ini`, `edvr-flat.ini`
and the DLSS and XeSS runtimes embedded in it as resources. It was dropped on
2026-11-16. The release assets are now the launcher, `ed-up-<version>.zip` (the
files for a manual install), the split assets the launcher updates from, and
the Linux launcher package. Below, "the installer" means this engine as the
launcher runs it. The dated evidence further down names the standalone
installer where it was the program under test.

This file is why the engine does what it does. Using it is the player guide:
[Windows](../wiki/Install-on-Windows.md) and
[Linux](../wiki/Install-on-Linux.md).

## Status

- **One engine:** the launcher covers VR and flat; the flat installer is
  retired, and so is the standalone `edvr-installer.exe` (2026-11-16).
- **Scope:** "Install ED-UP for:" offers VR and flat (recommended), VR only, or
  Flat only; `--scope both|vr|flat` does the same. A new install gets both; an
  existing install keeps its scope.
- **Scope on disk:** the canonical `edvr_profile.ini` decides the scope. When
  the record (`edvr_install\state.ini`) names another scope, it is stale and
  Update refreshes it.
- **Settings:** `edvr.ini` (VR) and `edvr-flat.ini` (flat), each merged against
  its own kept default, `edvr_install\edvr.ini.base` and
  `edvr_install\edvr-flat.ini.base`. A scope change deletes no settings file.
- **Which profile runs** is set by Elite's 3D mode, not the installer.
- **Windows Epic folders:** Browse and `--dir` retain the store recorded in Epic's
  manifests. The install record keeps that store so Play, runtime settings
  saves and recovery agree even when older mirror copies remain.
- **Older folder mirrors:** The installer and runtime reuse a generic mirror
  owned by the same store, or an unbound generic mirror that is the sole
  candidate, preserving settings and seat memory through relabelling and wipes.
  Without a store record, runtime lookup also retains a sole unclaimed or
  matching-owner legacy mirror despite a different suffix.
- **Linux Epic:** the native Epic Launcher Preview, Heroic/Legendary, Lutris
  and existing Wine Epic records identify the game and its existing prefix.
  `tools/install_proton.py` uses the recorded runner to run the launcher
  (`ed-up-launcher.exe`) in that prefix, with `--store epic`. The route was
  removed with `edvr-installer.exe` and restored for the launcher on
  2026-11-16, and has not been run on Linux hardware. Play is a Steam action,
  so the game starts from the original Epic manager.
- **Installs by `tools\install_edup.py` (2026-10-14):** the game's original
  runtime is recovered from the newest receipt that still holds it, so an
  update, a switch to flat-only and an uninstall work after two tool installs
  (see "Receipts from the tool"). `installer_test` pins it over real files.
- **Linux Steam wrapper:** `tools/install_proton.py` ships in
  `ed-up-launcher-linux-<version>.zip` as `ed-up-launcher-linux.py`, run by
  `ed-up-launcher.sh`, and runs only the launcher. It uses Steam's existing
  Elite prefix, recorded Proton runner, and required runtime; Flatpak Steam
  uses its selected sandbox, including installed compatibility-tool extensions.
  Steam identity is passed explicitly, and unrelated shortcut prefixes are
  ignored. Protontricks is no longer needed. On 2026-10-16, the direct route
  reached the Odyssey folder with the standalone installer of that day. The
  launcher through this wrapper has not been flown on Linux, and the game
  session logs do not establish VR rendering behavior.
- **Windows validation:** Run the full `build.bat --wait-lock` on native
  Windows; local Wine cannot pass the process-monitor self-tests. A build
  result and an installer test are separate evidence.

## Why it exists

The manual install is five steps: place the native pair and bundled loader,
preserve the original OpenVR DLL, and keep any existing graphics-mod chain.

**Preserve the game's original `openvr_api.dll` for uninstall.** ED-UP provides
the compatibility entry points itself and sends frames to native OpenXR. It
does not load the original library. Keeping that original lets uninstall
restore the game without requiring launcher file verification.

**One `d3d11.dll` name, several mods that want it.** EDHM installs as
`d3d11.dll`. So does anything built on 3Dmigoto. Copying ED-UP's file over it
uninstalls the other mod silently — nothing reports an error, the other mod's
effects are simply gone. The fix is a rename plus one line in `edvr.ini`, which
is fine as an instruction and unreliable as a habit.

The installer validates the Elite executable profile and native payload before
writing. Horizons and an unreadable executable fail closed. An Odyssey revision
this build was not checked against installs with a warning instead: the game
starts, the fixes tied to the game build stand down and the gfx log names each
one. The installer never chooses a legacy OpenVR or LibOVR route.

## Finding the game

Nothing is guessed from a fixed path. Each store is asked in its own terms:

| Store | Asked | Then |
|---|---|---|
| Steam | `HKCU\Software\Valve\Steam\SteamPath`, then every library in `steamapps\libraryfolders.vdf` | `steamapps\common\Elite Dangerous\Products\*` |
| Epic | `%ProgramData%\Epic\EpicGamesLauncher\Data\Manifests\*.item` (`InstallLocation`) | `<location>\Products\*` |
| Frontier | `%LOCALAPPDATA%\Frontier_Developments`, the uninstall registry (both views), and `Frontier\EDLaunch` on every fixed drive | `<root>\Products\*` |

Every answer is then **confirmed by finding `EliteDangerous64.exe`**, and
anything that fails that test is not offered. A folder the user browses to goes
through the same confirmation. Odyssey products sort first, since that is what
ED-UP is for. Three storefronts on one machine is not unusual, so when more than
one install is found the window pre-selects the one that already has ED-UP in
it.

Epic's `InstallLocation` is decoded as JSON, including Unicode escapes. The
game folder can have any name or drive; neither the display name nor the
install path needs to contain "Elite". Malformed manifests and locations
without the game executable are ignored. Browse and `--dir` match the
confirmed product folder against the store records, retaining its store for
launching and for the settings mirror outside the game directory.

On Linux, the wrapper reads the native Epic Launcher Preview, native and
Flatpak Heroic, standalone Legendary, Lutris, and existing Wine Epic
installation records. It confirms the game executable, associates the
existing prefix and recorded runner, and passes `--store epic` with that
exact product folder to the launcher.

The installer records the store in `edvr_install\state.ini`. The F8 settings
menu and saved seat positions use that record to select the same mirror as
Repair, including for custom paths with no store name. Repair also updates
this metadata when the patch files are already current. Older records without
the store keep the previous lookup behavior until the next Repair.

Epic licences require starting through the Epic launcher
([Frontier's platform requirements](https://customersupport.frontier.co.uk/hc/en-us/articles/25577492149788-Elite-Dangerous-Versions-Memberships-Account-Limitations-and-Activation-Keys)).
ED-UP's Play and `--headless` hand detected Epic installs to Epic; they do not
ask for a Frontier-store login. `--direct-dry-run` reports that requirement
without signing in or starting anything. After a game update, use Repair to
restore ED-UP and recover saved settings. Starting the game from Epic does
not reapply the patch. A game build that the patch does not support still
needs a compatible ED-UP release.

Older Browse or `--dir` installs may have saved settings under
`<product>-folder-you-chose`. When the store-specific mirror is absent, the
installer and runtime reuse a generic mirror whose record names the same
store. An unbound generic mirror is reused only when it is the sole candidate.
Its settings, generations and seat memory remain available even if the install
record is relabelled before a game update wipes the game folder. An existing
store-specific mirror takes precedence. Conflicting ownership and ambiguous
unbound candidates require manual ownership confirmation before recovery.
Without a game store record, runtime lookup can also retain a sole legacy
mirror with a different suffix when its owner is unclaimed or matches the store
hint. The path hint does not establish ownership; a conflicting recorded owner
is refused.

The `Openvr` folder is found by **file, not by name**: `Openvr\win64`, then
`Openvr`, then the game folder, and whichever holds `openvr_api.dll` *or*
`openvr_api_orig.dll` is the one. Both layouts are in the field, and after an
install the renamed original is the only openvr file with a familiar name.

## Whose file is this?

Every decision below depends on telling ED-UP's DLLs from the game's, from
another mod's. That question is answered by **mapping the file read-only and
parsing its export table** — never by loading it. Loading a stranger's
`d3d11.dll` to ask what it is runs that stranger's `DllMain` inside the
installer, and the file we are least sure about is exactly the one we would be
executing.

The discriminator is the same one `tools/gen_exports.py` uses to refuse
building a proxy of a proxy: **an ED-UP build exports `edvr_*` symbols** and
nothing else in this world does. It is tested first and unconditionally — an
ED-UP proxy also exports everything the DLL it stands in for exports, so testing
for `VR_InitInternal` or `D3D11CreateDevice` first would file every one of our
own installs as the thing it replaced, and the installer would rename our proxy
aside believing it had found the game's original.

`VERSIONINFO` then gives a foreign file a name — ReShade, 3Dmigoto (which is
what EDHM ships), or DXVK — which is both what the report calls it and what it
gets renamed to (`d3d11_edhm.dll`). An unrecognised one becomes
`d3d11_other.dll` rather than being called by a name it might not deserve.

### Receipts from the tool

`tools/install_edup.py` leaves a receipt beside the game for each install:
`edup_native_receipt.json` (and `edup_flat_receipt.json` for the flat profile).
Folders installed before the ED-UP rename hold `edvr_*` names instead, and those
are still read. An install rotates the receipt at the plain name to
`<name>.pre-<tag>-<its own last write>.bak`, then writes the new one under the
plain name, so the plain name is the newest after an install. One case leaves it
empty: a failed install that puts the files back but cannot rename the previous
receipt back. That receipt stays under its backup name and is the current one.
Readers rank the receipts by that stamp, then by the plain name, then by the edup
spelling, then by the collision counter (`receipt_paths_newest_first`). The
newest receipt is the evidence of who owns the files now, and it is the only one
the installer reads for that.

Its backup of the runtime is the runtime the tool replaced. After one tool
install that is the game's own `openvr_api.dll`. After two it is the first ED-UP
runtime, and the game's own is in the older receipt's backup. The installer
therefore looks for the original in the current receipt first and then in the
older native receipts, newest first (`readNativeReceiptHistory`,
`adoptToolOriginal`). An older receipt gets no softer proof than the current
one: it must be an installed receipt for this folder, name this folder's
`openvr_api.dll`, keep the backup beside it, record the backup's hash, and the
backup must probe as a genuine OpenVR runtime and not as ED-UP's. Without one
that passes, nothing is adopted, and flat conversion and uninstall stay blocked
as before.

## The two halves

**`d3d11.dll`**, in the game folder:

| What is there | What happens |
|---|---|
| nothing | ours is written |
| ours, same build | left alone (Repair rewrites it anyway) |
| ours, older | backed up, replaced |
| another mod | backed up, renamed `d3d11_<mod>.dll`, ours takes the name, `advanced.real_dll` in `edvr.ini` points at it (one value for both profiles, below) |
| another mod, and we were installed here before | the same, reported as "it has replaced ED-UP's d3d11.dll" |
| another mod, and its own older copy is already parked under that name | the older copy goes to the backup folder, the newcomer takes its place in the chain |
| unreadable (locked, or not a PE) | nothing is touched, and the report says why |

A chain target that has gone away — the other mod was uninstalled properly —
clears `advanced.real_dll` rather than leaving it naming a file that is not
there. That question is asked on every run, including one that does not touch
`d3d11.dll` at all.

### The chain is one value, in `edvr.ini`

`advanced.real_dll` is one decision for the install, not one per profile
(`src/common/real_dll_choice.h`). The game reads it from `edvr.ini` for both
the VR and the flat profile. `edvr-flat.ini` is read for this key only to
override it with another name, or to say `none`, which runs the flat profile
without the chain. The game logs one line that names the value and the file
that supplied it:

```
real dll: d3d11_edhm.dll (from edvr.ini, shared)
real dll: d3d11_edhm.dll (from edvr-flat.ini, the flat override)
real dll: none: chain disabled for the flat profile by edvr-flat.ini
real dll: d3d11_edhm.dll (from edvr-flat.ini; the installer will move it to edvr.ini)
```

The last line is the layout from before this rule (the value in
`edvr-flat.ini` and none in `edvr.ini`). It is honoured, and the installer
moves it on its next run: it copies the value to `edvr.ini`, empties it in
`edvr-flat.ini`, backs both up, and says so in the plan and in `--dry-run`:

```
- Moving advanced.real_dll (d3d11_edhm.dll) from edvr-flat.ini to edvr.ini, so it is set once and applies to both the VR and flat profiles. Both files are backed up first; edvr-flat.ini keeps no value for it (write real_dll = none there to run flat without the chain).
```

A value or a `none` that someone wrote on purpose is never moved or
overwritten. A chain found in the `d3d11.dll` slot is written to `edvr.ini`
only (a name left in `edvr-flat.ini` is cleared, since the new chain
supersedes it). A chain the installer keeps is written into an `edvr.ini` that
is made new (absent, or replaced by `--replace-settings`); an `edvr.ini` whose
chain was emptied by hand stays emptied. A flat-only install does not manage
`edvr.ini`, but writes this one key into it (a new file holding only the key
if there is none), because that is where the flat profile reads it from.
`tools/install_edup.py` does the same move on a run that leaves the settings
alone; `--ini` replaces both files with their templates and says so.

**Consequence for VR.** Once the value is set, EDHM (or whatever is chained)
runs in VR too. That is the agreed expectation: it is set once and applies to
both. The risks that kept it out of VR are resolved: the LoadLibrary-redirect
failure was fixed (the chain target is resolved by full path) and confirmed,
and the black-cockpit report was the game's shaders, not EDHM
(`docs/edhm-black-cockpit-2026-09-15.md`). **Pre-release VR check:** one VR
session with EDHM chained on the build being released. The EDHM HUD shows, the
gfx log carries the `real dll: ... (from edvr.ini, shared)` line, and the
openxr log has no `error,D3D11Device,80070005`.

Repair is for when another mod's installer overwrites ED-UP's files. A common
case is EDHM's uninstaller running `del d3d11.dll`, which after an ED-UP install
deletes *ours*. Repair puts both back, side by side.

**Native `openvr_api.dll` and the preserved original**, in `Openvr\win64`:

| current | `openvr_api_orig.dll` | What happens |
|---|---|---|
| absent | absent or present | native runtime is written; an existing original is preserved for uninstall |
| ours | present | native update; original remains untouched |
| ours | absent | native update proceeds; uninstall will require a recoverable original |
| game/OpenComposite runtime | absent | backed up, renamed to the original slot, then replaced by native OpenXR |
| newer game runtime | older original | both are backed up; the newer runtime becomes the uninstall original |
| another readable library | any | backed up before native installation; an existing original is preserved |
| unreadable destination | any | installation is refused before writing |

The native package does not require or select OpenComposite. The Windows Active
OpenXR Runtime is selected by the bundled Khronos loader, which the installer
places beside the native runtime. It does not search for or load a SteamVR or
vendor loader.

## Keeping your settings

An update ships a new `edvr.ini`: new settings, new defaults, rewritten
explanations. Copying it over the installed one throws away every value tuned
in a headset. Leaving the installed one in place means new settings arrive
undocumented and a changed default never reaches anybody. Both are silent, and
the second is worse, because the file still looks right.

So the installer keeps a copy of the shipped default of the version it
installed, in `edvr_install\edvr.ini.base`, and does a **three-way merge**. The
output is the new file, line for line, with your values written back into it:

| Your file vs the version you had | Result |
|---|---|
| you changed a value | your value, in the new file's line |
| you enabled an expert setting (`#fss_res = 0` → `fss_res = 1`) | stays enabled, at your value |
| you never touched it | the new default, comments and all |
| you deleted the line | the new file's line, commented out |
| the setting no longer exists | carried to the end of its section, with a note |
| a key that was never ours | carried verbatim |
| the installer must set it (chaining) | forced, and reported as the installer's doing |

Afterwards it tells you which settings kept your value and which took the new
default.

Indentation, the shipped spelling of the key, the spacing around `=` and any
inline comment all survive a rewrite, so a diff against the shipped file stays
readable. The parser follows `src/common/config.cpp` exactly — sections, `#`
and `;`, inline comments needing whitespace in front, last value wins, BOM
skipped — because a merge that disagreed with the game's reader about which
value is live would write a file whose settings are not the ones it reports.

With no base copy (a hand-installed rig meeting the installer for the first
time) it falls back to comparing against the new defaults, which keeps
everything that differs. That over-preserves — a default that moved between
versions reads as an edit — and the report says so rather than pretending it
was a three-way merge. In that mode it does **not** infer deletions: a setting
your older file never had must arrive live, not commented out.

### Two settings files: VR and flat

The VR profile reads `edvr.ini` and the flat profile reads `edvr-flat.ini`, so
the two never share tuning. The flat runtime reads `edvr-flat.ini` first and
falls back to `edvr.ini` only while there is none (`config.cpp`). The installer
follows the same split for every operation:

- **The scope** says which files an install carries. VR and flat (`both`) keeps
  both. VR only (`vr`) carries `edvr.ini` and the OpenXR runtime. Flat only
  (`flat`) carries `edvr-flat.ini` and no runtime, so the game's own
  `openvr_api.dll` stays.
- **Changing the scope** is an ordinary Update. Moving to flat only removes the
  runtime, and moving from it installs the runtime. No settings file is
  deleted.
- **Install, update and repair** merge into each file the scope carries, and
  never read, back up, replace or remove a file outside it, with one
  exception: the chain (`advanced.real_dll`) is one value in the shared
  `edvr.ini`, so a flat-only install that has to write it writes that one key
  there (see "The chain is one value", above).
- **A flat install that finds only `edvr.ini`** (one made before the split, or a
  fresh flat install over a VR one) starts `edvr-flat.ini` from it through the
  same merge, so the settings the flat runtime was reading carry over; the
  chain value stays in `edvr.ini` alone, which is left exactly as it is.
  `--replace-settings` gives fresh defaults instead. `tools/install_edup.py`
  seeds the file too, by copying `edvr.ini` as it stands.
- **The kept defaults** are two files, `edvr_install\edvr.ini.base` and
  `edvr_install\edvr-flat.ini.base`. Each is the shipped default of the version
  that last wrote its file, and a merge uses only its own file's base. Where a
  base does not describe its file (an older install kept one shared base, which
  a flat-only record does not vouch for), the merge is two-way, as described
  above.
- **Uninstall** removes the settings files of the installed scope when asked
  (`--remove-settings`): both files for VR and flat, and only one for a single
  scope. A flat install that never had its own file was reading the shared
  `edvr.ini`, which the VR profile uses too, and that stays.
- **The settings screen** has a VR/Flat selector, limited to the scope, that
  picks which file the list edits. It starts on `edvr.ini`, or on
  `edvr-flat.ini` for a flat-only install. With no `edvr-flat.ini` yet it shows
  what the runtime is reading (`edvr.ini`), and the first change starts
  `edvr-flat.ini` from it.
- **The mirror** keeps both files, and an `edvr-flat.ini` alone is enough for
  the restore offer and the copy back. A restore that could not copy back every
  settings file it holds says which one failed and reports failure, so a flat
  file lost behind a shared file that did come back is not a success.
- **The release** carries both shipped defaults, `edvr.ini` and
  `edvr-flat.ini`, in its core zip and in `ed-up-<version>.zip`.

## The settings screen

The second tab is every ED-UP setting, with what it does, the value it ships
with, and the range it will accept — edited there instead of in Notepad.
Changes to **Default** are written straight into `edup.ini` (or `edup-flat.ini`
when **FLAT** is selected), keeping its layout and comments, and the game
re-reads that file about once a second, so when **Default** is active there is
no Apply button: the change is live by the time the mouse is up.

### Saved settings presets

The launcher adds per-mode saved presets (`presets\vr\preset-<name>.ini` and
`presets\flat\preset-<name>.ini` under the install's settings folder):

- **Default stays live.** Editing **Default** writes immediately — directly to
  the live `edup.ini` / `edup-flat.ini` while **Default** is active, or to the
  preserved `presets\<mode>\default.ini` snapshot while a named preset is
  active (applied the next time you press **Play** with **Default**).
- **Named presets edit in a draft.** Edits to a named preset stay in memory
  until you click **Save changes**, **Save as new**, or **Discard changes**.
- **In-game edits are protected.** When a named preset is activated on **Play**,
  the launcher records its name (`presets\<mode>\active.txt`) and the applied
  INI (`presets\<mode>\active.ini`). Before the next **Play** replaces the live
  INI (whether replaying the same preset, switching presets, or returning to
  **Default**), it compares the live file against `active.ini` (ignoring
  installer-managed `advanced.real_dll` updates). If you made edits in the
  in-game F8 menu, **Play** prompts you to save them back to the active preset,
  discard them, or cancel launch.
- **Headless flat isolation.** A flat install with no `edup-flat.ini` normally
  follows `edup.ini`. Both **Play** in **FLAT** (on **Default**) and headless
  `--novr` launches leave `edup-flat.ini` absent unless a named VR preset is
  currently active (`presets\vr\active.txt` + `presets\vr\default.ini`). Only
  in that case does ED-UP create `edup-flat.ini` seeded from VR's preserved
  `default.ini` (keeping `advanced.real_dll` inherited) so flat does not pick
  up the active VR preset; once `edup-flat.ini` exists, flat reads it directly
  instead of following `edup.ini`.

**Under each control, one line: the word it is set to, and one link.** A switch
shows a position, not a word, and nothing else on the row says that on writes
`steady` and off writes `stock` — so that word sits underneath, quietly. Beside
it, and only when the value is not the recommended one, a single link: *reset*
where the recommendation is the shipped default, *try 0.7* where it is not (a
0.3 curve with a 0.7 distance is a tested pairing, and neither number is the
default). Only the link is clickable, and the pointer turns to a hand over it.

That line used to name the value instead — "use splash", in the link colour,
directly under a switch — and the field read it as a label for the switch's
state rather than as a button, then read "use auto" beside an auto/on/off
control as the control being wrong about itself. The whole line was one click
target too, recommendation and "default splash" together, so one line of two
phrases read as two links.

**The table is generated, not written.** `tools/gen_settings_schema.py` builds
it from the two places the facts already live:

- the **accessor call** in the code gives the type, the declared range and the
  compiled default (`getIntInRange("fix.remlok_line_angle", 46, 20, 60)`);
- the **comment block** above the key in `edvr.ini` gives the explanation, and
  its first sentence becomes the one-line summary in the row.

Writing that down a third time in C++ would be a fourth list to forget to
update — which is the failure `tools/check_config_contract.py` exists to catch
between the other two.

A key is usually read in more than one place, and not always the same way. The
*typed* read — `getBool`, `getInt`, `getFloat` — is the one that says what the
value is; a `getString` read of the same key beside it is the raw text wanted
for a log line or a status echo, and never overrides it. Among typed reads, one
that declares a range wins, because it is the read that clamps the value to
those bounds. Two typed reads that disagree, on the kind or on the range, fail
the build. The rule used to be "the first file walked wins", and that is how
the Sharpening row shipped as a text box for three releases: the in-headset
menu echoes `fix.render_sharpness` with `getString` from a file that sorts
before the pass reading it with `getFloat`, and a text box that shows
percentages wrote a typed `20` as `20` and showed it back as `2000%`
([#35](https://github.com/characterecho-sean/ed-unofficial-patch/issues/35)).
The generator's `--self-test` holds that shape, and `build.bat` runs it before
generating.

What neither source can know is added by hand, on one annotation line above the
key: what to call the setting in a list, which value is recommended (usually
the default, sometimes a tested pairing like a 0.3 curve with a 0.7 distance),
the choices where the value is a word, and the bounds where they are documented
in prose rather than declared in code.

```ini
# ui: Screen curve (on foot, intro, splash) | recommended 0.3 | range 0..1
panel_curvature = 0.0

# ui: Sun glare | choices vivid, realistic, stock
sun_glare = vivid

# ui: Scanner: heal the black squares | choices 1=on, 2=both eyes, 0=off
fss_eye_heal = 1

# ui: hidden -- the installer sets this when it chains another mod
real_dll =
```

**Only `[fix]` is shown.** `[advanced]` and `[experimental]` are safety valves
and developer instruments — the log names one when it wants you to change it,
and that is the only way anybody should arrive at them; a list that offers them
invites changing things nobody asked you to change. The remaining sections
(`[hotkey]`, `[log]`, `[d3d11]`) are plumbing named after the
halves of ED-UP that read them. A `ui:` line outside `[fix]` is a build error,
so the rule cannot drift by accident.

**Every row says when it takes effect.** Most settings are live — ED-UP re-reads
`edvr.ini` about once a second — and those that are not are marked *restart the
game*: at present `openxr_resolution`,
and the two `vscreen_res_*` sizes. That fact is not a fourth list either: it
comes from what the comment block in `edvr.ini` already says ("Live." or the
sentence naming a restart), and a setting whose prose says neither fails the
build. Somebody who changes a setting and sees nothing happen otherwise has no
way to tell a fix that needs a restart from one that is not working.

**A setting that is live in `edvr.ini` must have one of those lines, or the
build fails.** Uncommenting a key is what promoting a fix to shipped-on looks
like, and a fix that ships on but never appears in the settings window is
invisible to everybody who does not edit ini files — while nothing else in the
build notices, because the game reads it, the log names it, and only the window
that was supposed to expose it is silent. `hidden` is a valid answer, with a
reason; forgetting is not. Commented-out expert settings are exempt: annotate
one and it appears, leave it and it stays where it is.

## Save logs

**Save logs** writes one zip to the Desktop: the most recent session's logs,
`edvr_breadcrumbs.txt`, any `edvr_FATAL.txt`, `edvr.ini` and the install
record. That is the list [Ask for
help](../wiki/Ask-for-help.md) asks for — four things in three
folders, named in a paragraph somebody reads while annoyed — collected by the
program that is already open and already knows which folder the game is in and
where `log.dir` moved the logs to.

The same zip is also put on the clipboard as a copied file (`CF_HDROP`, what
Explorer's Copy puts there), so Ctrl+V in a Discord message or a GitHub comment
attaches it without a trip to the Desktop. Only the log zip goes there; the
crash dump zip, which holds a copy of the game's memory, never does. A clipboard
that is busy or refuses the copy is reported in the window and changes nothing
about the file on the Desktop. Under Wine and Proton the format reaches the
host as `text/uri-list`; because an X11 copy can go when the process that made
it exits, the window tells a Linux user to paste before closing it. The command
line's `--collect-logs` leaves the clipboard alone. The block's layout is
checked in `installer_test` with the shell's own `DragQueryFileW`; the rig does
not touch the clipboard.

Under Wine, Proton or CrossOver the Desktop is inside the prefix, so the zip
goes to the host instead. The installer reads `WINEHOMEDIR` (`\??\Z:\home\deck`
normally), drops the `\??\` prefix, and tries `<home>\Downloads`, then `<home>`,
then the prefix Desktop, using the first that exists and takes a test file. A
value with no drive letter (`\??\unix\home\deck`) or no value means the home is
unknown. The report shows the host path (`/home/deck/Downloads/edvr-logs-....zip`),
found with `wine_get_unix_file_name` looked up at run time, and falls back to the
`C:\` path if that fails. After a save, **Copy path** puts the host path on the
clipboard as text and **Show folder** starts `winebrowser.exe` on the folder,
which hands it to `xdg-open` (`open` on a Mac). `--collect-logs` makes the same
folder choice and prints the host path; with `--dry-run` it only prints the
folder it would save to and writes nothing, not even the test file. None of this runs on real Windows. The
string handling is a pure function, covered in `installer_test`; the Wine calls
themselves have not been run on a Wine host.

*Most recent session* is meant literally. ED-UP names its logs
`edvr_<gfx|vr>_YYYYMMDD_HHMMSS.log` and writes two a few seconds apart at each
launch, so the newest stamp and everything within three minutes of it is one
session; older sessions are left out, because an attachment with six launches
in it is harder to read, not more informative. The stamp is taken from the
**name** rather than the write time, since copying a folder, restoring a backup
or unpacking somebody else's zip rewrites write times — all things that happen
to a folder on its way into a bug report.

The zip is written by hand (stored, not deflated) rather than by linking a
compression library or shelling out to PowerShell: logs are small, every tool
opens a stored zip, and the installer stays one file with nothing behind it. It
is the one action that stays available while the game is running, which is
exactly when somebody wants it. `--collect-logs` does the same from the command
line. Planned enhancements (including bundling flat `shaders/` diagnostic
dumps, post-crash alert banners, and active process guards) are documented in
[diagnostic-reporting-automation-2026-09-26.md](diagnostic-reporting-automation-2026-09-26.md).


## Doing it safely

- **Nothing happens without a yes.** The plan is worked out in full, shown, and
  confirmed before a file moves. Both confirmations default to *No*, because
  Install is the window's default push button and two stray Return presses at a
  window that has just taken focus should not be able to modify a game folder.
- **A stale plan does nothing.** The plan records what each file was when it
  was made; if any of them changed while the confirmation was open — another
  installer ran, a game update landed, a second copy of this window did the job
  — the run is refused before the first step rather than executed against a
  folder it no longer describes.
- **Names that come from `edvr.ini` are checked to be names.**
  `advanced.real_openvr_dll` ends up as a rename destination, and a value with
  a path in it would move the game's runtime somewhere else entirely while the
  report said otherwise. Anything that is not a plain sibling filename falls
  back to the default.
- **Everything replaced is copied into `edvr_backup\<timestamp>\` first.** That
  is also what makes a lost `openvr_api_orig.dll` recoverable later.
- **A failed step rolls the run back.** Each step records its own undo, and
  rollback restores the bytes of files that were replaced or deleted. Writes go
  to a temp file and are moved into place, so a failure part-way cannot leave a
  truncated DLL where a working one was.
- **A file that is busy for a moment does not fail the run.** A real-time
  scanner, the search indexer or a backup tool has a file it just looked at open
  for a few milliseconds, and the classic rename refuses to replace a file while
  ANY handle to it is open. Writing a DLL over another, and moving the game's
  runtime aside, go through the same replace as the settings writer
  (`replaceFileAtomic`): a POSIX-semantics rename first, which goes through
  under a reader that shares delete access, the classic one where the volume
  cannot do that, and either tried again for up to two seconds while the answer
  is a sharing violation, access denied or a lock violation. Until 2026-09-29
  the first refusal failed the run and rolled it back with "Access is denied";
  the rig, under a stand-in for a scanner, saw it in a few runs in a hundred.
  Copies, deletes and the rollback itself still do not wait.
- **Uninstall never leaves the folder without an `openvr_api.dll`.** If the
  game's original is missing it is restored from an ED-UP backup, and if there
  is no backup either, ours stays where it is with an explanation — removing it
  would be worse than leaving it.
- **The install record is written last**, so a run interrupted half way leaves
  the previous one, which still describes the folder better than a half-true
  new one.
- **`asInvoker`.** A Steam library on another drive needs no elevation;
  demanding it every time trains people to click through a UAC prompt they did
  not need. When a folder does need it, the installer says so and relaunches
  itself already confirmed. It asks for administrator rights only if the game
  is under `Program Files`, and only when it reaches that step.
- **The game must be closed**, and it says which it is rather than failing on a
  locked file halfway through. *This* game: the running `EliteDangerous64.exe`
  is asked where it was launched from, and only a copy running out of the
  folder being installed into stops the run. A machine with two installs — a
  Frontier launcher one and a Steam one — plays one while the other is patched,
  and a refusal that went by the executable's name alone stopped the folder
  nobody was in. The other install being up is said out loud rather than passed
  over in silence. A process whose path cannot be read at all counts as this
  one, since a refusal is the direction somebody can recover from.

## NVIDIA's DLSS runtime

`temporal_aa = dlaa` and `dlss` hand each frame to NVIDIA's history, which
lives in `nvngx_dlss.dll`. The driver does not ship that file (on the rig this
was built on the driver store holds the NGX loader and the frame-generation
library, and NGX keeps an over-the-air model cache under
`ProgramData\NVIDIA\NGX`, but no super-resolution runtime), so the application
has to carry it, and the DLSS SDK licence allows exactly that: the runtime may
be distributed as incorporated into an application, not as a stand-alone
download. So it rides in the release, unmodified, and is placed beside
the game's executable, where NGX looks for it, under three rules. Only where an
NVIDIA adapter is present, by DXGI's vendor id (a machine with an AMD
integrated GPU beside an RTX card counts): it is 59 MB, and on any other card
the pass falls back to its own history regardless. Only when the slot is empty
or holds the copy a previous ED-UP install placed: a copy you put there
yourself, or one NVIDIA's updater replaced, is left alone, and the report says
so. And uninstall removes only the copy ED-UP placed, by the hash in the install
record. A build made without the DLSS SDK ships a release without the
runtime, and the window and the report say so when the payload has none.

## The install record keyed by file id

`edvr_install\state.ini` keeps one `[file.<id>]` section for every payload file
the installer placed, keyed by the manifest's file id: `root` (`game` or
`openvr`), `path` (under the root), `existing` (the behaviour), `sha256` (what
was written) and, when a file was displaced, `before_sha256` and `backup`. It is
what ownership means: a file is ED-UP's to remove while its bytes on disk are
still the recorded hash (a tool receipt from `install_edup.py` is a second source
of provenance). Uninstall works from the records and the receipts alone and
needs no payload; an edited copy is kept and the plan says so. An update removes
a recorded id the new install no longer places (dropped from the manifest, or
outside the scope) under the same rule. A record whose path leaves its root is
refused, not followed. A `state.ini` from installer 0.22 or launcher 0.1.0 has
no file sections and is read into records from its component fields; the
compatibility sections are still written beside the records, for a downgrade and
for `install_edup.py`'s flat-receipt check. When a lost record leaves a folder
with files only the payload can vouch for, a caller that has a payload still
passes it, and it adds candidates for those files.

## What it does not do

The engine itself makes no network call and sends no telemetry. It reads the
registry only to find the game, and it writes nothing outside the game folder,
`edvr_backup\` and `edvr_install\`, apart from the settings mirror under
`%LOCALAPPDATA%\EDVR`. The launcher around it does what the standalone installer
never did: it asks GitHub for releases, downloads their files into its cache and
checks each, and on its first run copies itself to `%LOCALAPPDATA%\EDVR\launcher\`
and adds a Start menu shortcut and an Add/Remove Programs entry
(`docs\design-launcher-2026-11-07.md`).

## The command line

The window is the product; the command line is what makes it testable and
scriptable.

```
ed-up-launcher.exe --install [--dir D] [--scope both|vr|flat] [--dry-run]
ed-up-launcher.exe --repair [--dir D]
ed-up-launcher.exe --uninstall [--dir D] [--remove-settings]
ed-up-launcher.exe --collect-logs [--dir D]
ed-up-launcher.exe --help
```

The launcher installs from a release it has downloaded (`--update`, or Download
in the window) or from `--payload <dir>`: the unpacked files of
`ed-up-<version>.zip` with `ed-up-manifest-v2.json` beside them. The zip does not
carry that manifest; it is an asset of the release. With neither, there is
nothing to install from, and the window says so. That is what replaced the
standalone installer's embedded files: an install with no network now needs the
release's files and its manifest copied across by hand. `--help` lists the
launcher's own options (`--check-update`, `--update`, `--channel`, `--payload`,
`--data-root`, `--unregister`, `--headless`).

`--scope` is the window's "Install ED-UP for:" choice: `both` (VR and flat),
`vr` or `flat`. Without it, the scope already installed is kept, and a new
install gets `both`. `--replace-settings` does what it says. Without `--dir` it
finds the installs itself and refuses to guess when there is more than one.
`--dry-run` prints the plan and touches nothing. The launcher is a GUI-subsystem program,
so a command-line run borrows the calling console; run it with `start /wait` if
the interleaved prompt bothers you.

### Linux launcher wrapper

`tools/install_proton.py` runs the launcher inside Elite's Proton prefix. It
ships as `ed-up-launcher-linux.py` in `ed-up-launcher-linux-<version>.zip`,
beside `ed-up-launcher.exe`, `ed-up-launcher.sh`, `epic_library.py` and
`README-launcher-linux.txt`. The wrapper used to run the standalone installer
too. That mode is deleted (2026-11-16) with its `--install`, `--repair`,
`--uninstall`, `--collect-logs`, `--preview`, `--scope`, `--replace-settings`,
`--remove-settings` and `--installer` options: argparse now refuses them, and the
launcher's own options go after `--` for either store. `--launcher` is still
accepted and ignored, because `ed-up-launcher.sh` passes it.

The launcher needs Python 3 and Steam's existing Proton installation, with no
Protontricks or system Wine dependency. Run Elite once from Steam, close it,
then run `./ed-up-launcher.sh` as your normal user. On Steam Deck, use Desktop
Mode. The launcher window opens on the Odyssey product folder. Options for the
launcher itself go after a lone `--`, and the wrapper refuses a `--dir` or
`--store` there, since it sets both. The window installs, updates, repairs and
uninstalls from the release the launcher has downloaded, and its Save logs
writes to Downloads.

The wrapper discovers native or Flatpak Steam roots, reads Steam's library and
app manifests, and requires an existing Elite prefix (`pfx/drive_c`). It uses
the Proton runner recorded as configuring that prefix in `config_info`, then
finds the runtime named by the runner's `require_tool_appid` in Steam's
installed app manifests. Windows paths are formed from the prefix's existing
DOS drive links. If you change Elite's Proton version in Steam, launch Elite
once before running the wrapper so the prefix record reflects that version.
`--proton` accepts a Proton directory or script as an explicit override.

Flatpak Steam runs the recorded Proton and runtime inside the installed Steam
sandbox. The wrapper checks the selected deployment and its compatibility-tool
extension metadata without starting Flatpak. Missing or ambiguous deployments
and extension mounts are refused rather than replaced with another runner.
For Steam, named system Flatpak installations are also refused because their
global extension search order is not evaluated here. An explicit `--proton`
selects a host runner and bypasses the sandbox.

The wrapper's own options are `--game-dir` for a different product folder inside
the installed game tree, `--launcher-exe` for a separate exe, `--steam-dir`
or `STEAM_DIR` for a nonstandard Steam root, and `--store`, `--prefix`, `--wine`
and `--proton`, which the Epic section below covers. Use `--store steam --prefix` to
select an existing custom compatdata directory (the parent of `pfx`);
`pfx/drive_c` must already exist. An inherited `STEAM_COMPAT_DATA_PATH` is used
only when its Steam app identity identifies Elite; a different shortcut's prefix
is ignored. The launcher receives `--store steam` even when a DOS drive alias
prevents Windows-side discovery from recognizing the folder again.

Under Wine and Proton, **Play** requests `steam://launch/359320/VR` with **VR**
selected and `steam://launch/359320/option1` with **FLAT** selected. Elite's Steam launch
configuration maps those options to `/VR` and `/novr` respectively.
[Proton's Steam helper](https://github.com/ValveSoftware/Proton/blob/proton_11.0/steam_helper/steam.c)
forwards those addresses to Steam and treats bare `launch` and `rungameid`
addresses for its own app as restart requests. Steam applies the game's launch
options, including any user-configured wrapper. ED-UP continues to write the
selected stereo setting to Elite's `Settings.xml`.

The shell accepting the Steam address only means the request was submitted.
ED-UP keeps its window open until it sees Elite start. If Steam is waiting on
the shared Proton prefix, close ED-UP to release it. If Elite still does not
start, open it from Steam. When Frontier Launcher appears first, press **Play**
on the desktop running Steam.

The Steam wrapper sets `PRESSURE_VESSEL_IMPORT_OPENXR_1_RUNTIMES=1` when it
finds a Pressure Vessel runtime and the variable is unset. This includes
existing users of the portable wrapper. Set it to `0` before starting the
wrapper to opt out.

The launcher uses a resizable window with a compact title bar under Wine and
Proton. The desktop wrapper prompts for the store when Steam and Epic copies
are both installed, then prompts for the folder if the chosen store has
multiple copies. Command-line launches can use `--store` and `--game-dir`.

### Linux Epic: the launcher under the Epic copy's runner

The wrapper uses `epic_library.py` for one read-only inventory, shared with
`install_edup.py --target epic`. It confirms `EliteDangerous64.exe` beneath
the manager's recorded install root and associates the existing prefix;
journal directories alone do not identify a game install. Local records may
name custom drives and Unicode paths.

| Manager | Records read |
|---|---|
| Native Epic Launcher Preview | `installations.jsonl` beneath `$XDG_DATA_HOME/com.epicgames.eglv2` (default `~/.local/share/com.epicgames.eglv2`), with the matching existing `compat/compatdata/<artifactId>` prefix |
| Heroic, native and Flatpak | `legendaryConfig/legendary/installed.json` and the matching `GamesConfig/<app>.json` under its configuration directory |
| Standalone Legendary | `installed.json` and `config.ini`, including the configured prefix and Wine environment |
| Lutris, native and Flatpak | Game and runner YAML, with Epic `.item` records inside the selected prefix |
| Epic Games Launcher in Wine | Existing prefixes' Epic `.item` records; an unrecorded runner requires an explicit override |

The schemas follow the manager owners:
[Heroic](https://github.com/Heroic-Games-Launcher/HeroicGamesLauncher/blob/main/src/backend/game_config.ts),
[Legendary](https://github.com/derrod/legendary/blob/master/legendary/core.py),
and [Lutris](https://github.com/lutris/lutris/blob/master/lutris/config.py).
The native Preview's package evidence and journal format are documented in
[Native Epic Linux Preview](epic-linux-preview.md).
Discovery reads their files directly. It does not invoke a manager's launch
or authentication commands, including Legendary's authenticated dry-run.

With only an Epic copy found, or with `--store epic`, `install_proton.py` runs
the launcher under that copy's runner, in its prefix, with `--store epic --dir
<Windows path of the verified product folder>` and then the words after `--`
(`./ed-up-launcher.sh --store epic -- --install --scope flat`). With no words
after `--` the launcher opens its window. A graphical launch offers a store
choice when both Steam and Epic copies are found. From the command line, pass
`--store steam` or `--store epic`. The `--wine` option is available with Epic.

Choose `--store epic` when Steam is also present. `--game-dir` selects one
confirmed product when several Epic copies exist. The wrapper requires an
existing prefix and its recorded installed Wine/Proton/UMU runner. Use
`--prefix` with `--wine`, or an explicit installed `--proton`, when the
metadata cannot supply that relationship; a complete `--game-dir`, `--prefix`
and runner binding is also the way past competing records. It reports missing or
ambiguous records instead of choosing another prefix or replacement runner.

For the native Epic Preview, the prefix's Proton `config_info` identifies the
runner used by the game's last launch. Other cached runtime versions are not
substitutes. After a runner change, start Elite once through Epic before
running the launcher. A missing or stale Proton record needs that first launch
or an explicit `--proton` override. Journal deletion and incomplete records
are respected even when older game files remain on disk.

Epic's direct Proton route invokes the recorded Proton with `runinprefix`;
it does not require a Steam installation or Steam-managed runtime. Steam's
own route retains its recorded Steam runtime. UMU uses the selected installed
Proton and requires its existing runtime rather than downloading one.

Flatpak runners use their manager's sandbox and invocation-only filesystem
access. Explicit `--wine` and `--proton` paths instead select host runners.
PATH-based Wine and UMU selection respects runtime/application metadata and
applicable system/user Flatpak overrides. An unreadable override or unset
PATH requires an explicit host runner. `--dry-run` starts no process and
writes no files.

The explicit store is restricted to the exact product folder the launcher is
given. Play is a Steam action on Linux (see above), so an Epic copy starts from
its original Heroic, Legendary, Lutris or Epic manager, which supplies its
normal authentication. The launcher's window, its updates and the options
after `--` are the launcher's own; none of them has been run through this
route on Linux hardware.

This route is the one the standalone installer's wrapper had. It was removed
with `edvr-installer.exe` (commit 26ac5972) and restored the same day for the
launcher: `build_epic_plan`, the Epic runner helpers and `--wine` come from the
text before that commit, with the launcher exe as the program run and the
launcher's options after `--` in place of the installer's action options.
`tools/install_proton.py --self-test` holds it: `epic_plan_self_test` runs on
any host with the Windows path of the game folder replaced; `epic_self_test`,
`preview_self_test` and the Epic cases of `auto_selection_self_test` need Linux
symlinks and Flatpak layouts and run only there (`.github/workflows/linux-tools.yml`).
`tools/package_native.py` refuses a package whose wrapper imports a module of
`tools/` that the launcher's Linux ZIP does not carry, as it would with
`epic_library.py` missing.

## How it is built and tested

`build.bat` builds the native graphics/runtime pair first. A full build then runs
`tools/gen_installer_rc.py --release-files`, which validates the native graphics
marker/providers, native runtime exports, bundled loader and notice, and writes
the two release settings files nothing else makes (`edvr-flat.ini` and
`edvr_profile_vr.ini`). A missing or mismatched native file fails the build.
`tools/package_native.py` packs the release from `build\` and checks the
launcher before it does: its version stamp, no embedded payload resources, the
min-ed-launcher licence, and the update keys.

The launcher is one of the test rigs (`:rig_launcher`). It is built twice, under
two different `EDUP_VER` values, and the two exes must be the same bytes. The
linker's own manifest is turned off with `/MANIFEST:NO` — two `RT_MANIFEST`
resources in one image is a program Windows refuses to start. Two guards exist
because the failure they catch is invisible: the resource generator refuses a
manifest that is not valid XML, and the rig runs the finished launcher with
`--help` and fails if it does not start. A bad manifest links perfectly and
dies before `main()`.

The installed game's exact executable profile is checked separately by the
engine before any mutation.

`tools/installer_test` is the reason the planner is a pure function of a survey
of the folder. Every case worth getting right is a state of somebody else's
machine — EDHM in the `d3d11.dll` slot, another mod's installer having
overwritten ours, a game update that put the stock `openvr_api.dll` back, an
original lost to a double rename, an `edvr.ini` full of tuned values — and none
of them can be produced to order on the machine doing the build. They are all
written down there instead, along with an end-to-end install, uninstall and
rollback against real files in a scratch folder. `tools/launcher_test` covers
the launcher around the engine.

## History: the standalone installer's Linux wrapper

These two records are from 2026-10-16, when the wrapper ran `edvr-installer.exe`.
They are kept because the `ruled out` lines are still true.

#### 2026-10-16 preview evidence

Native Protontricks 1.14.1 is installed. A wrapper preview against the actual
Elite Steam prefix exits 1 before the installer prints output, with stderr
`wine client error:0: version mismatch 962/931`. Installed Proton 11.0 and
Proton Experimental files include `wine` and `wineserver`, but no `winepath`;
the wrapper's unqualified `winepath` therefore invokes system Wine.

ruled out: Protontricks PATH supplies a matching winepath, because Proton ships
no winepath launcher and the live preview hit Wine protocol mismatch 962/931.

The user requested removing the Protontricks dependency. The first direct
`waitforexitandrun` auxiliary preview exceeded 90 seconds without installer
output. ruled out: `waitforexitandrun` as the auxiliary preview route, because
it timed out while `runinprefix --help` under the same Proton runner and
runtime returned 0 in 2.02 seconds. This does not identify the precise cause of
the timeout.

The final direct wrapper reached the actual Odyssey folder in 2.53 seconds with
`--preview` and propagated installer exit code 1. The available
`edvr-installer.exe` is an older VR-only `v0.19.1-10-g99476a02-dirty` build
without `--scope`, while the installed edition is flat. A matching older
`edvr-flat-installer.exe` `v0.19.1-22-g75848439` preview launched in 2.44
seconds and identified both as flat, then reached its normal "Elite Dangerous
is running" guard and returned 1, refusing installer mutation. A game session
was active during the checks; its installed build `v0.19.1-35-ga5ed7827` is
stale relative to HEAD. The session logs give no VR rendering conclusion.
`runinprefix --help` returned 0 with usage in 2.02 seconds. The wrapper, path
selection, and runtime launch have live smoke evidence; preview with a current
unified installer and an actual installation remain unverified.

#### 2026-10-16 native Windows build handoff

The latest-main source's local MSVC build under Wine stopped before compilation
at `tools/run_jobs.py --self-test`: eight process-tree, window, and CPU-time
checks failed (log: `/tmp/edvr-installer-latest-main-full-build.log`). Ruled
out: accepting a Wine-hosted full build as Windows validation, because those
required gates did not pass. The temporary Windows test-build workflow was
removed at the maintainer's request; full validation uses the unchanged
`build.bat --wait-lock` on native Windows. A green build does not establish an
installer flight.
