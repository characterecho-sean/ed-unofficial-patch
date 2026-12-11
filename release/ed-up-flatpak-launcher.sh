#!/bin/sh

# Flatpak records the host path as a GLib key file string.
app_path=$(awk '
    BEGIN { escape["\\"] = "\\"; escape["s"] = " "; escape["n"] = "\n"; escape["t"] = "\t"; escape["r"] = "\r" }
    /^\[Instance\]$/ { instance = 1; next }
    /^\[/ { instance = 0 }
    instance && /^app-path=/ {
        sub(/^app-path=/, "")
        while (match($0, /\\[\\sntr]/)) {
            printf "%s%s", substr($0, 1, RSTART - 1), escape[substr($0, RSTART + 1, 1)]
            $0 = substr($0, RSTART + RLENGTH)
        }
        print
        exit
    }
' /.flatpak-info)
case $app_path in
    /*) ;;
    *) printf '%s\n' 'ED-UP: could not locate the installed launcher.' >&2; exit 1 ;;
esac

# Steam, Proton, and the host VR runtime use the desktop session environment.
# Keep the updatable launcher copy in Flatpak-managed data without replacing
# the host XDG paths used to find the game and its runner.
case ${XDG_DATA_HOME:-} in
    /*) ;;
    *) printf '%s\n' 'ED-UP: could not locate the Flatpak data directory.' >&2; exit 1 ;;
esac

set -- -- /usr/bin/env python3 "$app_path/lib/ed-up-launcher/installed-linux-launcher.py" "$@"
for name in STEAM_DIR XR_RUNTIME_JSON PRESSURE_VESSEL_IMPORT_OPENXR_1_RUNTIMES \
    __NV_PRIME_RENDER_OFFLOAD __GLX_VENDOR_LIBRARY_NAME __VK_LAYER_NV_optimus \
    DXVK_FILTER_DEVICE_NAME ED_UP_NO_PRIME; do
    if value=$(printenv "$name"); then
        set -- "--env=$name=$value" "$@"
    fi
done
exec flatpak-spawn --host --directory="$HOME" --env="EDUP_LAUNCHER_DATA_HOME=$XDG_DATA_HOME" "$@"
