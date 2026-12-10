# Install on Linux

The Linux launcher runs on x86-64 desktop PCs with Intel or AMD processors and on Steam Deck. It uses Python 3 on the host and the Proton or Wine already set up for Elite. [Ask for help](Ask-for-help.md).

## Installed launcher

Download `ed-up-launcher-linux-<version>.deb` for Debian or Ubuntu, or `ed-up-launcher-linux-<version>.flatpak` for a software center with Flatpak support, from the [release](https://github.com/characterecho-sean/ed-unofficial-patch/releases/latest). Both installers are unsigned convenience downloads. Check them against `SHA256SUMS-linux`.

Open the download with your software center and install it once. Then open **ED-UP Launcher** from your app menu. The menu entry uses the ED-UP icon and launches without a terminal. The Flatpak requests `--talk-name=org.freedesktop.Flatpak` so it can start the launcher on the host and reach your existing game prefix, Proton or Wine runner, and OpenXR runtime. Because it runs on the host, the Flatpak is not sandboxed in practice.

If both Steam and Epic copies of Elite are installed, choose the store when the launcher opens. If Steam or Epic has multiple copies, choose the game folder. The chooser uses Zenity or KDialog from your desktop. The installed command also accepts `--store steam` and `--store epic`.

Use the launcher's **Download & update** button when a signed release is available. If it includes a newer launcher, ED-UP updates your user copy and reopens automatically. If the patch also needs updating, ED-UP asks before changing the game files. This works with both the Debian package and the Flatpak bundle.

The installed launcher opens one window at a time. Starting it again prints a notice and shows a desktop notification or message; use your desktop's task switcher to return to the existing window.

## Steam

This section is for a Steam copy. That includes Flatpak Steam, when Steam's files are available to your user, and the Steam Deck. An Epic copy is [further down](#epic-on-linux).

1. Install Odyssey in Steam, run it once, and close it. If you change Elite's Proton version, launch it once more and close it, so the prefix matches that Proton.
2. On a Steam Deck, switch to Desktop Mode.
3. Open **ED-UP Launcher** from the app menu after [installing it](#installed-launcher). For a portable copy, download `ed-up-launcher-linux-<version>.zip` from the [release](https://github.com/characterecho-sean/ed-unofficial-patch/releases/latest) and check it against `SHA256SUMS`.
4. For the ZIP, extract it and double-click **ED-UP Launcher** in a host-installed file manager such as GNOME Files or your distribution's Dolphin. If Dolphin asks whether to run it, choose **Launch**. Keep the other files beside it. The ZIP's file-manager launcher needs glibc 2.34 or newer. If the entry point is absent, run `./ed-up-launcher.sh` from the extracted folder.

If Flatpak Dolphin shows **Open With** or **No Apps available**, open the extracted folder in a host-installed file manager. That prompt appears before ED-UP starts.

Run it as your normal user, without sudo. The launcher window opens on your Odyssey folder. Install, Update, Repair and Uninstall are buttons in that window. The launcher installs from a release it has downloaded: press **Download & install** when it says an update is available.

If Steam is waiting for the shared prefix after **Play**, close ED-UP to let Steam start Elite.

The shell script included in the ZIP can show what would run:

```sh
./ed-up-launcher.sh --dry-run
```

`--dry-run` prints the command and writes nothing. Options for the launcher itself go after a lone `--`, for example `./ed-up-launcher.sh -- --channel rc`.

Start Elite from Steam afterwards, or press **Play**, which starts it through Steam. [Playing](Playing.md) says how to tell that the patch loaded. [The launcher](The-launcher.md#linux) has the rest.

### If Steam is in an unusual place

When the prefix record is missing or stale, point the script at the Proton you use:

```sh
./ed-up-launcher.sh --proton '/path/to/Proton'
```

`--proton` accepts the Proton directory or its `proton` script. For a custom prefix, use `--store steam --prefix` with the existing compatdata folder, the one that contains `pfx`. `pfx/drive_c` has to exist already. Launch Elite once so that prefix exists. The script uses the Proton recorded for it.

`--steam-dir`, or the variable `STEAM_DIR`, selects a Steam folder in a nonstandard place. `--game-dir` selects one product folder when several are installed.

Headset software under Proton is your own setup. This package places ED-UP's files and leaves Elite's launch options as they are. On hybrid-GPU laptops (an integrated GPU plus an NVIDIA discrete GPU bound to the `nvidia` driver), the Linux launcher sets `__NV_PRIME_RENDER_OFFLOAD=1 __GLX_VENDOR_LIBRARY_NAME=nvidia` automatically so ED-UP sees the NVIDIA GPU (set `ED_UP_NO_PRIME=1` to disable, or set your own PRIME / `DXVK_FILTER_DEVICE_NAME` variables). On Steam, Elite itself still uses Steam's launch options, so keep `__NV_PRIME_RENDER_OFFLOAD=1 __GLX_VENDOR_LIBRARY_NAME=nvidia %command%` there if the game picks the integrated GPU.

## Repair, uninstall, and logs

Repair and Uninstall are buttons in the launcher window.

**Save logs** writes a zip to your Downloads folder, or to your home folder when Downloads is missing. **Copy path** and **Show folder** appear beside it afterwards.

## Epic on Linux

**ED-UP Launcher** also opens an Epic copy of Elite under the Wine or Proton that copy already uses. The Epic path still needs testing on Linux hardware.

The script can find:

| The game was installed with | What the script reads |
| --- | --- |
| Epic's native Linux launcher (the Preview) | Epic's install journal, and the matching Proton prefix |
| Heroic, normally or as a Flatpak | Heroic's Legendary records, or default `~/Games/Heroic/EliteDangerous` and prefix |
| Legendary on its own | Legendary's install list |
| Lutris, normally or as a Flatpak | Lutris's game and runner settings |
| The Windows Epic launcher in an existing Wine prefix | Epic's records inside that prefix |

The script requires `EliteDangerous64.exe` in the recorded folder. A journal folder without that executable is skipped. It then uses the Wine or Proton already recorded for that copy.

1. Run Odyssey once from that program, then close it. After you change its runner, launch it once more before you run the launcher.
2. Open **ED-UP Launcher** from the app menu after [installing it](#installed-launcher). Choose **Epic** if the launcher asks which store to use.

For a portable command-line launch, use the shell script from the ZIP.

```sh
./ed-up-launcher.sh --store epic --dry-run
./ed-up-launcher.sh --store epic
```

`--dry-run` prints the command and writes nothing. `--game-dir` picks one copy when several Epic installs exist. The launcher window opens on that copy. Options for the launcher itself go after a lone `--`, for example `./ed-up-launcher.sh --store epic -- --install --scope both`.

When the records do not name the runner, pass the prefix you already play in, and the Wine or Proton that runs it:

```sh
./ed-up-launcher.sh --store epic --prefix '/existing/prefix' --wine '/path/to/wine'
```

`--proton` with an installed Proton works the same way. When a record is missing, the script reports it and stops. Launch the game once so the prefix already exists. The script uses that prefix, or the prefix and runner you pass.

Play starts Elite through Steam, so it is not for an Epic copy. Start the game from Heroic, Legendary, Lutris, or Epic, so that program can sign you in.
