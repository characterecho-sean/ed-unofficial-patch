# The launcher

The launcher installs ED-UP, keeps it up to date, and has a Play button. You can start Elite yourself and ignore Play, or copy the files by hand from `ed-up-<version>.zip` instead. [Install on Windows](Install-on-Windows.md) and [Install on Linux](Install-on-Linux.md) say how.

## What it talks to

It asks GitHub whether a newer release exists, and it downloads a release only after you press Download & install. Each request carries the launcher's name and version. A release — including its core files and any optional signed runtime assets (DLSS, XeSS, and the optional tailored 2DMigoto runtime for EDHM) — is offered only when its manifest signature matches a public key built into the launcher. A changed or substituted release is refused. If GitHub cannot be reached, the launcher says so in one line and carries on.

With direct launch turned on, described below, it also signs in to Frontier at `api.zaonce.net`. That is the whole list.

## Play

Play starts Elite through Steam, Epic, or Frontier's launcher, and waits until the game exits. It closes the Frontier launcher window left behind. While you play, the launcher sits minimised on the taskbar and returns when Elite exits. **Close after start** closes the launcher once Elite is running.

In **Launch Mode**, select **VR** or **FLAT**, choose a settings preset, then press **Play**. If your install includes only one mode, the launcher selects it. **VR 3D mode** appears when **VR** is selected on a route that writes `Settings.xml`, and the **Settings** tab follows the selected mode.

**Default** uses that mode's usual settings and writes edits immediately — reaching Elite within a second while **Default** is active (or saving straight to your preserved **Default** while a named preset is active, ready for your next **Play** with **Default**). Named presets edit in a draft until you save them:

- **Save changes** updates the selected named preset.
- **Save as new** saves a copy under **New name** (from **Default** or from a named preset draft), preserves the original, and selects the new preset.
- **Discard changes** reverts unsaved edits on a named preset.

VR and FLAT each keep their own preset list. Press **Play** to apply the selected preset and start Elite. Removing a preset leaves the live game configuration alone; choose **Default** and press **Play** to restore your usual settings. If you edit settings in the in-game F8 menu while a named preset is active, the next **Play** detects those changes and asks whether to save them back to that preset, discard them, or cancel launch. Starting Elite outside the launcher uses the last settings applied for that mode.

If your flat install has no `edup-flat.ini` of its own, it keeps following `edup.ini` unless a named VR preset is currently active. Launching flat (through **Play** or `--headless --novr`) while a named VR preset is active creates `edup-flat.ini` seeded from VR's **Default** so flat does not inherit the VR preset; once created, flat uses `edup-flat.ini` instead of following `edup.ini`.

It reopens on the install you last pressed Play for.

From a script, Steam Launch Options, or another launcher such as `min-ed-launcher`, `--headless` starts Elite the way Play does with no launcher window, and waits until Elite exits.

- Pass `--vr` / `/vr` or `--novr` / `/novr` to pick the mode, or omit them to use the installed scope, the last mode used for that folder, or Elite's `Settings.xml`.
- Add `--close-after-start` to exit as soon as Elite is running.
- Add `--update` to check for and download a signed release before launching (non-blocking if offline).
- Add `--frontier-login` on a Steam install to sign in with a Frontier email/password instead of Steam's session ticket.
- In Steam's **Launch Options**, wrap `%command%` using the full path to `ed-up-launcher.exe` (Steam does not expand `%LOCALAPPDATA%` in Launch Options; replace `<your-name>` with your Windows user name) so ED-UP runs its pre-launch steps and then starts Steam's wrapped `EDLaunch.exe` directly with `/vr` or `/novr` instead of re-entering `steam://rungameid`:

```text
"C:\Users\<your-name>\AppData\Local\EDUP\launcher\ed-up-launcher.exe" --headless %command%
```

- As a pre-launch update hook in `min-ed-launcher` (without launching the game through ED-UP):

```text
"%LOCALAPPDATA%\EDUP\launcher\ed-up-launcher.exe" --update --install --dir "C:\Path\To\Products\elite-dangerous-odyssey-64"
```

Frontier's launcher takes `/vr` or `/novr` on its command line. For Steam and Epic without direct launch, the launcher updates `<StereoscopicMode>` in Elite's `Settings.xml` before opening Steam or Epic, keeping a one-time original backup at `backups\Settings.xml.ed-up-original` and a rolling backup of the previous state at `backups\Settings.xml.bak` (rolling `Settings.xml` back if opening the store client fails):

- **FLAT** leaves `0` (Off) and `1` (Anaglyph) untouched, rewrites `2`..`6` to `0` (or inserts `0` if absent), and never changes your saved VR preference.
- **VR** writes your chosen **VR 3D mode** from the **Launch Mode** panel (saved as `vr_3d_mode` in `launcher.ini`):
  - **Not Set** (`not_set`, default): if `Settings.xml` already holds a VR mode (`3`..`6`), the launcher seeds and saves that mode automatically; otherwise it stops before launching in VR and prompts you to choose your preferred 3D mode first.
  - **HMD (Headphones)** (`hmd_headphones`)
  - **HMD (Speakers)** (`hmd_speakers`)
  - **HMD Cinema (Headphones)** (`hmd_cinema_headphones`)
  - **HMD Cinema (Speakers)** (`hmd_cinema_speakers`)

See [Playing](Playing.md).

An Epic copy is handed to the Epic launcher. Play does not ask for a Frontier password for that install.

## Starting through Steam, past the Steam window

On Windows, a checkbox can start the game directly and let you pick headset or monitor. The launcher then signs in to Frontier with your Steam login. It sends what Frontier's own launcher sends: a sign-in ticket from Steam, and an ID for this PC. It stores no password and no token. The checkbox stays off until you turn it on. Frontier has not approved this sign-in.

If your Steam-installed copy uses a separate Frontier email/password account, tick **Use Frontier account login** under Launch (or pass `--frontier-login`).

Because direct launch starts `EliteDangerous64.exe` directly outside Steam, leave direct launch unchecked if you want Steam itself to launch Elite.

If any part of the sign-in fails, the launcher says why and starts the game through Steam instead.

The sign-in comes from [min-ed-launcher](https://github.com/rfvgyhn/min-ed-launcher) (MIT). `ed-up-launcher.exe --licenses` prints that licence and the optional EDHM 2DMigoto third-party notices.

## Experimental EDHM 2DMigoto runtime

Under **Settings** (available in both the VR and Flat views), **EDHM compatibility** offers an opt-in toggle: **(Experimental) Use tailored 2DMigoto dll for EDHM compatibility improvements.**

- It is off by default and asks for confirmation before turning on. Opted-out users never download or cache the optional 2DMigoto asset.
- The tailored `d3d11_edhm.dll` comes strictly from ED-UP's own signed release (pinned at build time from [Fenris159/EDHM_2DMigoto](https://github.com/Fenris159/EDHM_2DMigoto/tree/716157b88f7895b46e08f3b376e8a9902d2d94fa)) and is installed and removed through the EDHM-only installer plan, with no separate download or unsigned cache.
- When enabled in an install where EDHM is present, ED-UP backs up your current standard `d3d11_edhm.dll` into `edup_backup\` and installs the signed 2DMigoto build together with its licence notices (`EDHM-2DMIGOTO-LICENSE.txt` and `EDHM-2DMIGOTO-THIRD-PARTY.txt`). If `d3dx.ini` is present and explicitly disables `[System] allow_platform_update` or enables `[Device] upscaling`, ED-UP backs up those keys and sets them to `1` and `0` (already-compatible files, including stock `d3dx.ini`, are left untouched). Read-only or UTF-16 `d3dx.ini` files are never unlocked or edited: if incompatible settings cannot be updated, the Settings toggle refuses to enable 2DMigoto and core ED-UP installs/updates stand 2DMigoto down with a warning so core updates still succeed. While the option stays on, the next install or repair puts 2DMigoto back by itself once `d3dx.ini` can be read and edited again (unless you updated EDHM yourself in the meantime, below).
- Turning the option off, standing down after an external EDHM update, or uninstalling ED-UP restores your backed-up original standard `d3d11_edhm.dll`, restores any backed-up `d3dx.ini` settings that still hold ED-UP's values (leaving later player or EDHM-UI edits intact), and removes the 2DMigoto notices. If `d3d11_edhm.dll` goes missing while the option is enabled, the launcher asks before restoring your backup so an intentional EDHM uninstall is not undone.
- Below the experimental toggle, two checkboxes read and toggle `[Logging] show_reload_message` (**Hide Refresh/Reload messages from EDHM**) and `[Logging] show_warnings` (**Hide Warnings from EDHM**) in `d3dx.ini` while 2DMigoto is active and Elite is closed. Original values are backed up in `state.ini` and restored on uncheck, opt-out, stand-down, or uninstall; the checkboxes are greyed out when 2DMigoto is inactive, Elite is running, or `d3dx.ini` is missing, read-only, unreadable, or UTF-16.
- If you update EDHM yourself while the option is enabled, ED-UP stands down, restores backed-up `d3dx.ini` settings, and leaves your own EDHM DLL in place across subsequent EDHM updates, ED-UP updates, and repairs until you explicitly reapply 2DMigoto.
- Licences & source offer: `EDHM_2DMigoto` (derived from `3Dmigoto` and `XXMI-Libs-Package`) is licensed under GNU GPLv3, with bundled PCRE2 (BSD 3-clause) and DirectXTK (MIT) notices. EDHM itself is a separate community project (`psychicEgg/EDHM`). Every ED-UP release carrying `ed-up-edhm-*.zip` also attaches the verified pinned source archive (`ed-up-edhm-source-*.tar.gz`, listed in `SHA256SUMS`), and `ed-up-launcher.exe --licenses` prints the complete third-party notice, pinned commit/source archive offer, build instructions, and full GNU GPLv3 text.

## Frontier's own store

The same checkbox exists for a game bought from Frontier. The launcher asks for your Frontier email and password in its own window and sends them to Frontier's servers, the way Frontier's launcher does.

The first time on a PC, Frontier emails a code. The launcher asks for it and sends it back. Frontier answers with a token for this PC.

The launcher keeps `frontier-login.dat` in `%LOCALAPPDATA%\EDUP\launcher\`:

- your email, stored in the clear
- that token, locked to your Windows user
- your password, locked the same way, only while **Remember my password on this PC** is ticked

The lock is Windows' protection for the current user. A program running as you can still ask Windows to unlock it. Under Wine or Proton that protection is weak. The password is sent on every sign-in, saved or typed.

If Frontier refuses the saved login, the launcher forgets the saved password and token and asks again. Unticking the checkbox deletes `frontier-login.dat`. Removing the launcher deletes it too.

If a sign-in fails for another reason, the launcher says why and starts Frontier's launcher with your headset or monitor choice. Cancelling a window starts nothing.

## Linux

Download `ed-up-launcher-linux-<version>.zip` from the [release](https://github.com/characterecho-sean/ed-unofficial-patch/releases/latest). Run Elite once from Steam, close it, then:

```sh
./ed-up-launcher.sh
```

`--dry-run` prints what would run and writes nothing. Options for the launcher itself go after a lone `--`, for example `./ed-up-launcher.sh -- --channel rc`.

It runs inside Elite's Proton prefix. Downloads and settings stay there, under `drive_c/users/steamuser/AppData/Local/EDUP` in `steamapps/compatdata/359320/pfx`.

On Linux, **Play** requests the Steam launch option that matches your selected mode.
If Steam is waiting for the Proton prefix, close ED-UP to let it start Elite. If Elite still has
not started, check Steam on the host. Starting the game directly, without Steam, is a Windows checkbox. On Linux, Play is for a Steam install. An Epic copy can be installed with the launcher, which is run under the copy's own Wine or Proton ([Epic on Linux](Install-on-Linux.md#epic-on-linux)), and it starts from Heroic, Legendary, Lutris or Epic.

The window, the updater, and Play are new on Linux. If one of them fails, send the log. [Ask for help](Ask-for-help.md).

## Removing the launcher

Remove **ED-UP** from Windows' list of installed programs, or run:

```text
ed-up-launcher.exe --unregister
```

That removes the Start menu shortcut, the launcher's files, and a saved Frontier login. The patch stays in the game folders, and your settings copies stay.
