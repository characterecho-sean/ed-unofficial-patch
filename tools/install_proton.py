#!/usr/bin/env python3
"""Run the ED-UP launcher (ed-up-launcher.exe) in Elite's existing Steam or Epic Wine/Proton prefix."""

import argparse
import configparser
import os
from pathlib import Path
import re
import shlex
import shutil
import subprocess
import sys


APP_ID = "359320"
PRODUCT = "Products/elite-dangerous-odyssey-64"
MAX_VDF = 4 * 1024 * 1024
OPENXR_IMPORT_ENV = "PRESSURE_VESSEL_IMPORT_OPENXR_1_RUNTIMES"
RUN_AS_USER_MESSAGE = "run as the game owner without sudo"
INSTALLED_LAUNCHER_ENV = "EDUP_LINUX_INSTALLED_LAUNCHER"
PRIME_OFFLOAD_ENV = (
    ("__NV_PRIME_RENDER_OFFLOAD", "1"),
    ("__GLX_VENDOR_LIBRARY_NAME", "nvidia"),
)
PRIME_OPT_OUT_ENV = "ED_UP_NO_PRIME"
PRIME_OVERRIDE_ENV = (
    "__NV_PRIME_RENDER_OFFLOAD",
    "__GLX_VENDOR_LIBRARY_NAME",
    "__VK_LAYER_NV_optimus",
    "DXVK_FILTER_DEVICE_NAME",
)
PRIME_OFFLOAD_NOTICE = (
    "Hybrid NVIDIA GPU detected; enabled PRIME render offload for the launcher "
    "(set ED_UP_NO_PRIME=1 to disable)."
)
PCI_DEVICES_ROOT = Path("/sys/bus/pci/devices")


def parser():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--desktop", action="store_true", help=argparse.SUPPRESS)
    p.add_argument("--managed-launcher", action="store_true", help=argparse.SUPPRESS)
    p.add_argument("--launcher", action="store_true",
                   help="accepted and ignored: this wrapper only runs the launcher. ed-up-launcher.sh passes it. "
                        "Arguments after a literal -- go to the launcher, for either store")
    p.add_argument("--launcher-exe", type=Path,
                   help="ed-up-launcher.exe (beside script or build/ by default)")
    p.add_argument("--steam-dir", type=Path, help="Steam root; otherwise use STEAM_DIR or known locations")
    p.add_argument("--store", choices=("auto", "steam", "epic"), default="auto",
                   help="select the store; auto refuses when both stores have matching installs")
    p.add_argument("--proton", type=Path,
                   help="host Proton directory or script; overrides the prefix record and bypasses Flatpak")
    p.add_argument("--prefix", type=Path,
                   help="existing Epic Wine prefix; with --store steam, Elite's Proton compatdata root (containing pfx/)")
    p.add_argument("--wine", type=Path,
                   help="explicit host Wine binary for Epic (bypasses a recorded Flatpak runner)")
    p.add_argument("--game-dir", type=Path, help="folder holding EliteDangerous64.exe inside the installed game")
    offline = p.add_mutually_exclusive_group()
    offline.add_argument("--dry-run", action="store_true",
                         help="resolve and print the exact command; start no processes and write nothing")
    offline.add_argument("--self-test", action="store_true", help=argparse.SUPPRESS)
    return p


def parse_argv(argv=None):
    """Parse argv, splitting it at the first literal -- before argparse sees it.

    args.passthrough is None when there was no --, else the words after it."""
    words = list(sys.argv[1:] if argv is None else argv)
    passthrough = None
    if "--" in words:
        cut = words.index("--")
        words, passthrough = words[:cut], words[cut + 1:]
    args = parser().parse_args(words)
    args.passthrough = passthrough
    return args


def launcher_args(args):
    """The words after -- that go to the launcher, which may not override the --dir or --store this
    wrapper selects."""
    forwarded = list(args.passthrough or [])
    if any(word.split("=", 1)[0].lower() in ("--dir", "--store") for word in forwarded):
        raise ValueError("launcher arguments cannot override the selected --dir or --store")
    return forwarded


def launcher_path(args, script):
    if args.launcher_exe is not None:
        return args.launcher_exe.expanduser().resolve()
    adjacent = script.resolve().parent / "ed-up-launcher.exe"
    return adjacent if adjacent.is_file() else script.resolve().parents[1] / "build" / "ed-up-launcher.exe"


def vdf(path):
    """Read the small KeyValues subset in Steam's local manifests, without regex scoping."""
    if not path.is_file() or path.stat().st_size > MAX_VDF:
        raise ValueError("missing or oversized Steam manifest: %s" % path)
    data = path.read_text(encoding="utf-8-sig", errors="replace")
    tokens = []
    i = 0
    while i < len(data):
        if data[i].isspace():
            i += 1
        elif data.startswith("//", i):
            end = data.find("\n", i)
            i = len(data) if end < 0 else end + 1
        elif data[i] in "{}":
            tokens.append(data[i]); i += 1
        elif data[i] == '"':
            i += 1; value = []
            while i < len(data) and data[i] != '"':
                if data[i] == "\\" and i + 1 < len(data) and data[i + 1] in ('"', "\\"):
                    i += 1
                value.append(data[i]); i += 1
            if i == len(data):
                raise ValueError("unterminated quote in %s" % path)
            tokens.append("".join(value)); i += 1
        else:
            raise ValueError("unexpected VDF character in %s" % path)
    at = 0

    def section(nested=False):
        nonlocal at
        result = {}
        while at < len(tokens):
            if tokens[at] == "}":
                if not nested:
                    raise ValueError("unexpected VDF close in %s" % path)
                at += 1
                return result
            key = tokens[at]; at += 1
            if key == "{" or at == len(tokens):
                raise ValueError("missing VDF value in %s" % path)
            value = tokens[at]; at += 1
            if value == "{":
                value = section(True)
            elif value == "}":
                raise ValueError("unexpected VDF close in %s" % path)
            if key in result:
                raise ValueError("duplicate VDF key %s in %s" % (key, path))
            result[key] = value
        if nested:
            raise ValueError("unclosed VDF section in %s" % path)
        return result

    parsed = section()
    if at != len(tokens):
        raise ValueError("trailing VDF content in %s" % path)
    return parsed


def section(mapping, key, path):
    value = mapping.get(key)
    if not isinstance(value, dict):
        raise ValueError("%s has no %s section" % (path, key))
    return value


def safe_leaf(value, label):
    if not isinstance(value, str) or value in ("", ".", "..") or re.search(r"[/\\\x00]", value):
        raise ValueError("unsafe %s in Steam manifest: %r" % (label, value))
    return value


def roots(args, home, environ):
    explicit = args.steam_dir or (Path(environ["STEAM_DIR"]) if environ.get("STEAM_DIR") else None)
    if explicit is not None:
        candidates = [explicit]
    else:
        candidates = [home / ".steam/steam", home / ".steam/root", home / ".local/share/Steam"]
        if environ.get("XDG_DATA_HOME"):
            candidates.append(Path(environ["XDG_DATA_HOME"]) / "Steam")
        candidates.append(home / ".var/app/com.valvesoftware.Steam/.local/share/Steam")
    found = []
    for candidate in candidates:
        path = candidate.expanduser().resolve()
        if path not in found and (path / "steamapps/libraryfolders.vdf").is_file():
            found.append(path)
    if not found:
        raise ValueError("Steam root not found; pass --steam-dir PATH (launch Steam once first)")
    return found


def libraries(steam_root):
    """Map each available library path to the app IDs Steam lists for it."""
    folders = section(vdf(steam_root / "steamapps/libraryfolders.vdf"), "libraryfolders", "libraryfolders.vdf")
    result = {}
    for key, entry in folders.items():
        if not key.isdigit() or not isinstance(entry, dict):
            continue
        raw = entry.get("path")
        if not isinstance(raw, str) or not raw:
            continue
        library = Path(raw).expanduser().resolve()
        if (library / "steamapps").is_dir():
            appids = result.setdefault(library, set())
            apps = entry.get("apps")
            if isinstance(apps, dict):
                appids.update(apps)
    if steam_root not in result and (steam_root / "steamapps").is_dir():
        return {steam_root: set(), **result}
    return result


def inside(path, parent):
    try:
        path.relative_to(parent)
        return True
    except ValueError:
        return False


class SteamNoInstall(ValueError):
    """The inspected Steam inventory has no matching valid game."""


class SteamAmbiguousInstalls(ValueError):
    """Steam owns matching games but needs an explicit selection."""

    def __init__(self, matches):
        super().__init__("multiple Elite installs found; pass --steam-dir and --game-dir to select one")
        self.matches = matches


class AmbiguousGameStore(ValueError):
    """Both Steam and Epic have matching games."""


def find_game(args, steam_roots):
    requested = args.game_dir.expanduser().resolve() if args.game_dir else None
    matches = []
    rejected = []
    for steam_root in steam_roots:
        for library in libraries(steam_root):
            manifest = library / "steamapps" / ("appmanifest_%s.acf" % APP_ID)
            if not manifest.is_file():
                continue
            state = section(vdf(manifest), "AppState", manifest)
            if state.get("appid") != APP_ID:
                raise ValueError("wrong appid in %s" % manifest)
            install_root = (library / "steamapps/common" / safe_leaf(state.get("installdir"), "installdir")).resolve()
            if not inside(install_root, (library / "steamapps/common").resolve()):
                raise ValueError("game install escapes Steam library: %s" % install_root)
            game = requested or (install_root / PRODUCT).resolve()
            if requested and not inside(requested, install_root):
                continue
            if not inside(game, install_root):
                rejected.append("game folder escapes Steam install: %s" % game)
                continue
            if not (game / "EliteDangerous64.exe").is_file():
                rejected.append("EliteDangerous64.exe missing in %s" % game)
                continue
            match = (steam_root, library, install_root, game)
            if match not in matches:
                matches.append(match)
    if not matches:
        detail = ("; " + "; ".join(rejected[:3])) if rejected else ""
        raise SteamNoInstall("Elite Steam app %s has no valid install%s; check --steam-dir and --game-dir" %
                         (APP_ID, detail))
    if len(matches) > 1:
        raise SteamAmbiguousInstalls(matches)
    return matches[0]


def compatdata_path(library, environ, explicit=None):
    identities = [environ[key] for key in ("SteamAppId", "SteamGameId", "STEAM_COMPAT_APP_ID")
                  if environ.get(key)]
    # A non-Steam shortcut carries its own valid prefix. Only Elite's
    # unambiguous Steam identity can authorize an inherited custom location.
    raw = environ.get("STEAM_COMPAT_DATA_PATH") if identities and all(
        value == APP_ID for value in identities) else None
    path = (explicit or (Path(raw) if raw else library / "steamapps/compatdata" / APP_ID)).expanduser().resolve()
    if not (path / "pfx/drive_c").is_dir():
        if explicit:
            raise ValueError("--prefix needs Elite's existing Proton compatdata root containing pfx/drive_c: %s" % path)
        raise ValueError("Elite Proton prefix missing at %s; launch Elite once through Steam" % path)
    return path


def recorded_proton(compatdata, host_file=None):
    record = compatdata / "config_info"
    if not record.is_file() or record.stat().st_size > 1024 * 1024:
        raise ValueError("Proton record missing in %s; launch Elite once or pass --proton PATH" % compatdata)
    lines = record.read_text(encoding="utf-8", errors="replace").splitlines()
    if len(lines) < 8:
        raise ValueError("incomplete Proton record in %s; launch Elite once or pass --proton PATH" % record)

    def base_of(value, suffixes):
        cleaned = value.rstrip("/")
        for suffix in suffixes:
            if cleaned.startswith("/") and cleaned.endswith(suffix):
                base = Path(cleaned[:-len(suffix)])
                return base if host_file else base.resolve()
        return None

    defaults = tuple("/%s/share/%s" % (tree, name)
                     for tree in ("files", "dist")
                     for name in ("default_pfx", "default_pfx_arm64"))
    # Proton 9 and older add a files/lib64 line, which moves default_pfx off line 8.
    base = None
    for line in lines:
        base = base_of(line, defaults)
        if base is not None:
            break
    resolve_file = host_file or (lambda path: path)
    if base is None or not resolve_file(base / "proton").is_file():
        raise ValueError("recorded Proton is missing or stale in %s; launch Elite once or pass --proton PATH" % record)
    fonts = base_of(lines[1], ("/files/share/fonts", "/dist/share/fonts"))
    library = base_of(lines[2], ("/files/lib", "/dist/lib"))
    if fonts != base or library != base:
        raise ValueError("inconsistent Proton paths in %s; launch Elite once or pass --proton PATH" % record)
    return base


def proton_path(args, compatdata, host_file=None):
    if args.proton is None:
        return recorded_proton(compatdata, host_file) / "proton"
    chosen = args.proton.expanduser().resolve()
    script = chosen / "proton" if chosen.is_dir() else chosen
    if script.name != "proton" or not script.is_file():
        raise ValueError("--proton needs a Proton directory or its proton script: %s" % chosen)
    return script


def runtime_path(proton, steam_roots, host_file=None):
    manifest = (host_file or (lambda path: path))(proton.parent / "toolmanifest.vdf")
    if not manifest.is_file():
        raise ValueError("Proton toolmanifest.vdf missing beside %s; reinstall it through Steam or pass --proton PATH" % proton)
    tool = section(vdf(manifest), "manifest", manifest)
    appid = tool.get("require_tool_appid")
    if appid is None:
        return None
    if not isinstance(appid, str) or not appid.isdigit():
        raise ValueError("invalid require_tool_appid in %s" % manifest)
    found = {}
    for steam_root in steam_roots:
        for library, appids in libraries(steam_root).items():
            app = library / "steamapps" / ("appmanifest_%s.acf" % appid)
            if not app.is_file():
                continue
            state = section(vdf(app), "AppState", app)
            if state.get("appid") != appid:
                raise ValueError("wrong appid in %s" % app)
            common = (library / "steamapps/common").resolve()
            runtime_root = (common / safe_leaf(state.get("installdir"), "runtime installdir")).resolve()
            if not inside(runtime_root, common):
                raise ValueError("runtime install escapes Steam library: %s" % runtime_root)
            candidate = (runtime_root / "_v2-entry-point").resolve()
            if not inside(candidate, runtime_root):
                raise ValueError("runtime entry escapes Steam install: %s" % candidate)
            if candidate.is_file():
                found[candidate] = found.get(candidate, False) or appid in appids
    if not found:
        raise ValueError("Proton requires Steam runtime app %s; install it through Steam" % appid)
    # Prefer Steam's app index when it identifies a valid copy. An absent or
    # stale index still allows a single runtime discovered on disk.
    candidates = [path for path, listed in found.items() if listed] or list(found)
    if len(candidates) > 1:
        paths = "\n".join("  %s" % path for path in candidates)
        raise ValueError("Multiple copies of Steam runtime app %s found:\n%s" % (appid, paths))
    return candidates[0]


def prefix_windows_path(host_path, prefix):
    """Translate through the selected prefix's existing drive mappings only."""
    dos = prefix / "dosdevices"
    found = []
    if not dos.is_dir():
        raise ValueError("Wine prefix has no dosdevices: %s" % dos)
    for link in dos.iterdir():
        if not re.fullmatch(r"[a-zA-Z]:", link.name) or not link.is_symlink():
            continue
        target = link.resolve()
        if target.is_dir() and inside(host_path, target):
            found.append((len(target.parts), link.name[0].upper(), host_path.relative_to(target)))
    if not found:
        raise ValueError("no existing Wine drive maps %s in %s" % (host_path, dos))
    _, drive, relative = max(found, key=lambda item: (item[0], item[1]))
    tail = "\\".join(relative.parts)
    return drive + ":\\" + tail


def windows_path(host_path, compatdata):
    return prefix_windows_path(host_path, compatdata / "pfx")


def optional_steam_roots(args, home, environ, *, require_explicit=False):
    try:
        return roots(args, home, environ)
    except ValueError:
        if require_explicit and (args.steam_dir is not None or environ.get("STEAM_DIR")):
            raise
        return []


def epic_discovery():
    # Importing a sibling module must not create __pycache__ during --dry-run.
    previous = sys.dont_write_bytecode
    try:
        sys.dont_write_bytecode = True
        import epic_library
        return epic_library
    finally:
        sys.dont_write_bytecode = previous


def flatpak_installations(home, environ):
    data = Path(environ.get("XDG_DATA_HOME", str(home / ".local/share")))
    installations = (Path(environ.get("FLATPAK_USER_DIR") or data / "flatpak"),
                     Path(environ.get("FLATPAK_SYSTEM_DIR") or "/var/lib/flatpak"))
    if any(not path.is_absolute() for path in installations):
        raise ValueError("Flatpak installation directories must be absolute; pass a host runner override")
    return installations


def require_default_flatpak_installations(environ):
    """Refuse uninspected system roots before validating a Steam sandbox runner."""
    # Flatpak 1.16.1 reads regular *.conf files here, including symlinks,
    # and extension lookup searches every configured system installation.
    # github.com/flatpak/flatpak/blob/1.16.1/common/flatpak-dir.c#L1798-L1899
    config_root = Path(environ.get("FLATPAK_CONFIG_DIR", "/etc/flatpak"))
    recovery = "; pass --proton with an installed host runner"
    if not config_root.is_absolute():
        raise ValueError("Flatpak installation configuration root must be absolute" + recovery)
    # GIO normalizes '..' lexically before following links, unlike resolve().
    if ".." in config_root.parts:
        raise ValueError("Flatpak installation configuration root has ambiguous parent navigation" + recovery)
    try:
        # An absent optional config tree means no extra installations. Walk
        # missing components to distinguish that from a dangling symlink or
        # an inaccessible ancestor, which cannot establish the search roots.
        existing = config_root
        while True:
            try:
                existing.stat()
                break
            except FileNotFoundError:
                if existing.is_symlink():
                    raise ValueError("Flatpak installation configuration has a dangling reference: %s%s" %
                                     (existing, recovery))
                existing = existing.parent
        if existing != config_root:
            return
        config_root = config_root.resolve(strict=True)
        with os.scandir(config_root) as entries:
            for entry in entries:
                if entry.name != "installations.d":
                    continue
                if not entry.is_dir():
                    raise ValueError("Flatpak installation configuration directory is invalid: %s%s" % (entry.path, recovery))
                with os.scandir(entry.path) as configs:
                    for config in configs:
                        if config.name.endswith(".conf") and config.is_file():
                            raise ValueError("Flatpak installation configuration includes unsupported system roots: %s%s" %
                                             (config.path, recovery))
    except (OSError, RuntimeError) as exc:
        raise ValueError("Flatpak installation configuration is invalid or unreadable: %s%s" % (config_root, recovery)) from exc


def flatpak_deployment(app_id, home, environ, strict=False):
    found = []
    for installation in flatpak_installations(home, environ):
        application = installation / "app" / app_id
        current = application / "current/active"
        deployments = ([current] if strict and (current / "files").is_dir() else
                       [current] + sorted(application.glob("*/*/active")))
        for deployment in deployments:
            if (deployment / "files").is_dir():
                if not strict:
                    return installation, deployment
                resolved = deployment.resolve()
                if not inside(resolved, application.resolve()):
                    raise ValueError("Flatpak application deployment escapes its installation: %s" % deployment)
                candidate = (installation, resolved)
                if candidate not in found:
                    found.append(candidate)
    if strict and len(found) == 1:
        return found[0]
    if found:
        raise ValueError("ambiguous installed Flatpak %s deployments; select an installed host --proton" % app_id)
    raise ValueError("installed Flatpak %s deployment is missing; repair the manager or pass a host runner override" % app_id)


def flatpak_metadata(deployment):
    return flatpak_keyfile(deployment / "metadata")


def flatpak_keyfile(path):
    # GKeyFile has no inherited DEFAULT section, interpolation, or colon
    # delimiter. A missing optional file is different from an unreadable one.
    config = configparser.ConfigParser(interpolation=None, delimiters=("=",),
                                       comment_prefixes=("#",), default_section="\x00", strict=False)
    config.optionxform = str
    try:
        with path.open(encoding="utf-8", newline="") as stream:
            contents = stream.read(1024 * 1024 + 1)
        if len(contents) > 1024 * 1024:
            raise ValueError("Flatpak metadata or override file is too large: %s; pass a host runner override" % path)
        if "\x00" in contents:
            raise ValueError("unsupported Flatpak NUL character; pass a host runner override")
        ascii_space = " \t\r\f"
        lines = [line[:-1] if line.endswith("\r") else line for line in contents.split("\n")]
        for line in lines:
            left = line.lstrip(ascii_space)
            if left != left.lstrip():
                raise ValueError("unsupported Flatpak whitespace; pass a host runner override")
            if "=" in left and not left.startswith(("#", "[")):
                key, value = left.split("=", 1)
                if key.rstrip(ascii_space) != key.rstrip() or value.lstrip(ascii_space) != value.lstrip():
                    raise ValueError("unsupported Flatpak whitespace; pass a host runner override")
            match = re.match(rf"\s*(?:PATH|HOST_XDG_DATA_HOME|runtime|{OPENXR_IMPORT_ENV})\s*=(.*)$", line)
            if match and match[1] != match[1].rstrip():
                raise ValueError("unsupported Flatpak trailing whitespace; pass a host runner override")
        # GKeyFile ignores indentation on each physical line. Python's INI
        # parser instead treats an indented key as the preceding value's
        # continuation, so normalize indentation before parsing the keyfile.
        config.read_string("\n".join(line.lstrip(ascii_space) for line in lines))
    except FileNotFoundError:
        pass
    except (OSError, UnicodeError, configparser.Error) as exc:
        raise ValueError("Flatpak metadata or override file is unreadable or invalid: %s; "
                         "pass a host runner override" % path) from exc
    return config


def flatpak_string(value):
    # g_key_file_get_string unescapes these characters; shell expansion is
    # never performed. Refuse unsupported spellings rather than guess a path.
    escapes = {"s": " ", "n": "\n", "t": "\t", "r": "\r", "\\": "\\"}
    if "\n" in value or "\r" in value:
        raise ValueError("unsupported Flatpak multiline environment; pass a host runner override")
    result = []
    index = 0
    while index < len(value):
        char = value[index]
        if char == "\\":
            index += 1
            if index == len(value) or value[index] not in escapes:
                raise ValueError("unsupported Flatpak environment escape; pass a host runner override")
            char = escapes[value[index]]
        result.append(char)
        index += 1
    return "".join(result)


def flatpak_runtime_deployment(config, home, environ):
    runtime = config.get("Application", "runtime", fallback="")
    parts = runtime.split("/")
    if len(parts) != 3 or any(not re.fullmatch(r"[A-Za-z0-9_.-]+", part) for part in parts):
        raise ValueError("installed Flatpak runtime metadata is missing or invalid; pass a host runner override")
    # flatpak run resolves its runtime independently of the app deployment,
    # searching the user installation before the default system installation.
    for installation in flatpak_installations(home, environ):
        deployment = installation / "runtime" / Path(*parts) / "active"
        if (deployment / "files").is_dir():
            if not (deployment / "metadata").is_file():
                raise ValueError("installed Flatpak runtime metadata is missing; pass a host runner override")
            return deployment
    raise ValueError("installed Flatpak runtime metadata is missing; pass a host runner override")


def flatpak_extension_file(path, deployment, home, environ):
    """Resolve an unconditional app extension mount, refusing ambiguous deployments."""
    # Flatpak binds an extension's files directory at its declared mount;
    # subdirectories appends the extension ID's suffix to that directory.
    # github.com/flatpak/flatpak/blob/main/common/flatpak-run.c (flatpak_run_add_extension_args)
    config = flatpak_metadata(deployment)
    runtime = config.get("Application", "runtime", fallback="").split("/")
    if len(runtime) != 3:
        raise ValueError("installed Flatpak runtime metadata is missing or invalid")
    for section_name in config.sections():
        if not section_name.startswith("Extension "):
            continue
        extension_id = section_name[len("Extension "):]
        directory = Path(flatpak_string(config.get(section_name, "directory", fallback="")))
        if directory.is_absolute() or ".." in directory.parts or not directory.parts:
            continue
        mount = Path("/app") / directory
        if not inside(path, mount):
            continue
        if config.has_option(section_name, "enable-if") or config.has_option(section_name, "subdirectory-suffix"):
            raise ValueError("unsupported conditional Flatpak extension mount; pass an installed host --proton")
        relative = path.relative_to(mount)
        full_extension_id = extension_id
        subdirectories = config.get(section_name, "subdirectories", fallback="false")
        if subdirectories == "true" and relative.parts:
            extension_id += "." + relative.parts[0]
            relative = Path(*relative.parts[1:])
        elif subdirectories != "false":
            raise ValueError("unsupported Flatpak extension subdirectories")
        versions = config.get(section_name, "versions", fallback=config.get(
            section_name, "version", fallback="")).split(";")
        versions = list(dict.fromkeys(value for value in versions if value))
        if not versions or any(not re.fullmatch(r"[A-Za-z0-9_.-]+", value)
                               for value in (extension_id, runtime[1], *versions)):
            raise ValueError("invalid Flatpak extension metadata; pass an installed host --proton")
        found = []
        for installation in flatpak_installations(home, environ):
            for version in versions:
                # add_extension() prefers full extensions and also mounts local
                # unmaintained extensions. Refuse either shadow rather than
                # validating a subextension that Flatpak will not execute.
                # github.com/flatpak/flatpak/blob/1.16.1/common/flatpak-dir-utils.c#L433-L457
                full = installation / "runtime" / full_extension_id / runtime[1] / version / "active/files"
                if subdirectories == "true" and full.is_dir():
                    raise ValueError("full Flatpak extension shadows the recorded subextension: %s; "
                                     "pass --proton with an installed host runner" % full_extension_id)
                for identifier in {full_extension_id, extension_id}:
                    unmaintained = installation / "extension" / identifier / runtime[1] / version
                    if unmaintained.exists() or unmaintained.is_symlink():
                        raise ValueError("unmaintained Flatpak extension may shadow the recorded runner: %s; "
                                         "pass --proton with an installed host runner" % unmaintained)
                extension = installation / "runtime" / extension_id / runtime[1] / version / "active"
                if (extension / "files").is_dir():
                    if not (extension / "metadata").is_file():
                        raise ValueError("installed Flatpak extension metadata is missing")
                    candidate = extension.resolve() / "files" / relative
                    if candidate not in found:
                        found.append(candidate)
        if len(found) > 1:
            raise ValueError("ambiguous installed Flatpak extension for %s; pass an installed host --proton" % path)
        if len(found) == 1 and found[0].is_file():
            return found[0]
        raise ValueError("recorded runner file is missing from installed Flatpak extension: %s" % path)
    return None


def flatpak_sandbox_path(path):
    """Translate a recorded Pressure Vessel parent mount to the outer Flatpak namespace."""
    for tree in ("app", "usr"):
        if inside(path, Path("/run/parent") / tree):
            return Path("/") / path.relative_to("/run/parent")
    return path


def flatpak_host_file(path, app_id, home, environ, selected=None):
    """Resolve sandbox /app and /usr paths from installed deployment metadata, without a process."""
    path = Path(path)
    if not path.is_absolute():
        raise ValueError("recorded runner must be an absolute path: %s" % path)
    if selected:
        path = flatpak_sandbox_path(path)
    _, deployment = selected or flatpak_deployment(app_id, home, environ)
    if not inside(path, Path("/app")) and not inside(path, Path("/usr")):
        return path
    if inside(path, Path("/app")):
        candidate = deployment / "files" / path.relative_to("/app")
    else:
        runtime_deployment = flatpak_runtime_deployment(flatpak_metadata(deployment), home, environ)
        candidate = runtime_deployment / "files" / path.relative_to("/usr")
    if selected and inside(path, Path("/app")):
        extension = flatpak_extension_file(path, deployment, home, environ)
        if extension is not None:
            return extension
    if candidate.is_file():
        return candidate
    raise ValueError("recorded runner file is missing from installed Flatpak %s: %s; "
                     "repair the manager or pass --wine/--proton with an installed host runner" % (app_id, path))


def _flatpak_layers(app_id, home, environ, selected=None):
    installation, deployment = selected or flatpak_deployment(app_id, home, environ)
    config = flatpak_metadata(deployment)
    user_installation, system_installation = flatpak_installations(home, environ)
    layers = []
    runtime = config.get("Application", "runtime", fallback="")
    if runtime:
        layers.append(flatpak_metadata(flatpak_runtime_deployment(config, home, environ)))
    layers.append(config)
    # flatpak_deploy_get_overrides merges system-global, system-app,
    # user-global, user-app, with system layers only for system installs:
    # github.com/flatpak/flatpak/blob/main/common/flatpak-dir.c
    override_dirs = ([system_installation / "overrides"] if installation != user_installation else [])
    override_dirs.append(user_installation / "overrides")
    for directory in override_dirs:
        layers.extend(flatpak_keyfile(directory / name) for name in ("global", app_id))
    return layers


def _flatpak_prime_suppressed(layers):
    """Return True when Flatpak metadata or overrides set a GPU selection
    variable, opt out with ED_UP_NO_PRIME, or unset a PRIME offload variable."""
    state = {}
    offload_keys = {key for key, _ in PRIME_OFFLOAD_ENV}
    tracked = (*PRIME_OVERRIDE_ENV, PRIME_OPT_OUT_ENV)
    for layer in layers:
        for key in tracked:
            if layer.has_option("Environment", key):
                state[key] = flatpak_string(layer.get("Environment", key))
        unset = layer.get("Context", "unset-environment", fallback="")
        if "\\" in unset:
            raise ValueError("unsupported Flatpak unset-environment; pass a host runner override")
        for key in unset.split(";"):
            if key in tracked:
                state[key] = None
    if _prime_opt_out(state.get(PRIME_OPT_OUT_ENV) or ""):
        return True
    if any(state.get(key) for key in PRIME_OVERRIDE_ENV):
        return True
    return any(key in state and state[key] is None for key in offload_keys)


def _flatpak_prime_override_suppressed(app_id, home, environ, layers=None):
    if layers is None:
        try:
            selected = flatpak_deployment(app_id, home, environ)
        except ValueError:
            selected = None
        if selected is not None:
            layers = _flatpak_layers(app_id, home, environ, selected)
        else:
            user_installation, _ = flatpak_installations(home, environ)
            layers = [flatpak_keyfile(user_installation / "overrides" / name) for name in ("global", app_id)]
    return _flatpak_prime_suppressed(layers)


def flatpak_runtime_environment(app_id, home, environ, selected=None, *, layers=None):
    if layers is None:
        layers = _flatpak_layers(app_id, home, environ, selected)
    values = {"PATH": "/app/bin:/usr/bin", "HOST_XDG_DATA_HOME": (
        environ.get("XDG_DATA_HOME") or str(home / ".local/share"))}
    tracked_keys = tuple(values)
    if app_id == "com.valvesoftware.Steam":
        tracked_keys += (OPENXR_IMPORT_ENV,)
    for layer in layers:
        for key in tracked_keys:
            if layer.has_option("Environment", key):
                values[key] = flatpak_string(layer.get("Environment", key))
        # Context.unset-environment wins over Environment in the same file;
        # a later layer can set it again (flatpak_context_load_metadata).
        unset = layer.get("Context", "unset-environment", fallback="")
        if "\\" in unset:
            raise ValueError("unsupported Flatpak unset-environment; pass a host runner override")
        for key in unset.split(";"):
            if key in tracked_keys:
                values[key] = None
    path = values["PATH"]
    if path is None:
        raise ValueError("Flatpak PATH is unset; pass a host runner override")
    if any(not Path(part).is_absolute() or "\x00" in part for part in path.split(":")):
        raise ValueError("installed Flatpak PATH must contain absolute directories; pass a host runner override")
    host_data = values["HOST_XDG_DATA_HOME"]
    if host_data is None or not Path(host_data).is_absolute() or "\x00" in host_data:
        raise ValueError("Flatpak HOST_XDG_DATA_HOME must be an absolute directory; pass a host runner override")
    # flatpak-run exports host XDG_DATA_HOME as HOST_XDG_DATA_HOME. UMU's
    # container=flatpak branch uses that value, not the sandbox XDG_DATA_HOME:
    # github.com/Open-Wine-Components/umu-launcher/blob/main/umu/umu_consts.py
    return values


def flatpak_path_runner(binary, fallback, app_id, home, environ, sandbox_env):
    for directory in sandbox_env["PATH"].split(":"):
        candidate = Path(directory) / binary
        try:
            if flatpak_host_file(candidate, app_id, home, environ).is_file():
                return candidate
        except ValueError:
            continue
    if binary != "umu-run":
        raise ValueError("Flatpak %s is missing from its effective PATH; pass a host runner override" % binary)
    return fallback


def existing_prefix(path):
    path = path.expanduser().resolve()
    if (path / "pfx/drive_c").is_dir():
        prefix, compatdata = (path / "pfx").resolve(), path
    else:
        prefix, compatdata = path, None
    if not all((prefix / name).exists() for name in ("drive_c", "dosdevices", "system.reg", "user.reg")):
        raise ValueError("existing Epic prefix is incomplete at %s; launch Elite in its original manager first" % path)
    return prefix, compatdata


def clean_epic_env(environ):
    result = dict(environ)
    for key in list(result):
        upper = key.upper()
        if upper.startswith(("STEAM", "WINE", "PROTON", "UMU_", "LGDRY_")) or upper in ("GAMEID", "STORE", "RUNTIMEPATH"):
            del result[key]
    return result


def umu_runtime(proton_host, home, environ, flatpak_id):
    """Require the selected tool's installed runtime rather than letting UMU install one."""
    manifest = proton_host.parent / "toolmanifest.vdf"
    tool = section(vdf(manifest), "manifest", manifest)
    appid = tool.get("require_tool_appid")
    if appid is None:
        return None
    variants = {"1391110": "steamrt2", "1628350": "steamrt3", "4183110": "steamrt4", "4185400": "steamrt4-arm64"}
    if appid not in variants:
        raise ValueError("unsupported UMU runtime app %s in %s; select a supported installed runner" % (appid, manifest))
    data_key = "HOST_XDG_DATA_HOME" if flatpak_id else "XDG_DATA_HOME"
    data = Path(environ.get(data_key, str(home / ".local/share")))
    runtime = data / "umu" / variants[appid]
    if not all((runtime / name).exists() for name in (
            "_v2-entry-point", "VERSIONS.txt", "pressure-vessel", ".installed.ok")):
        raise ValueError("UMU runtime missing or incomplete at %s; launch Elite in its original manager first" % runtime)
    return runtime


def build_epic_plan(args, launcher, forwarded, home, env_in, *, pci_root=PCI_DEVICES_ROOT):
    library = epic_discovery()

    if args.wine and args.proton:
        raise ValueError("choose one Epic runner override: --wine or --proton")
    try:
        selected = library.select_install(args.game_dir, home=home, environ=env_in)
    except library.InventoryLimitError:
        raise
    except ValueError:
        # A complete explicit binding is also the escape hatch for competing owners.
        if not (args.game_dir and args.prefix and (args.wine or args.proton)):
            raise
        selected = None
    game = selected.game_dir if selected else args.game_dir.expanduser().resolve()
    if not (game / "EliteDangerous64.exe").is_file():
        raise ValueError("EliteDangerous64.exe missing in --game-dir %s" % game)
    install_root = selected.install_root if selected else game
    configured = args.prefix or (selected.compatdata or selected.prefix if selected else None)
    if configured is None:
        raise ValueError("Epic prefix is not recorded; pass --prefix PATH for Elite's existing prefix")
    prefix, compatdata = existing_prefix(configured)
    flatpak_id = selected.flatpak_id if selected and not (args.wine or args.proton) else None
    recorded_env = dict(selected.env) if selected else {}
    kind = "wine" if args.wine else ("proton" if args.proton else selected.runner_kind)
    if kind == "proton" and compatdata is None:
        raise ValueError("selected Proton needs an existing compatdata root with pfx/; "
                         "pass that root with --prefix or select --wine for a raw Wine prefix")
    if args.wine:
        runner = args.wine.expanduser().resolve()
    elif args.proton:
        runner = proton_path(args, compatdata)
    elif selected.manager == "epic-preview":
        # The native launcher caches several runtimes. The prefix's ordinary
        # Proton record identifies the one Elite actually used most recently.
        runner = proton_path(args, compatdata)
    else:
        runner = selected.runner
    sandbox_env = {}
    flatpak_layers = None
    if flatpak_id:
        lookup = "umu-run" if kind == "umu" else getattr(selected, "runner_lookup", None)
        if lookup:
            flatpak_layers = _flatpak_layers(flatpak_id, home, env_in)
            sandbox_env = flatpak_runtime_environment(flatpak_id, home, env_in, layers=flatpak_layers)
            runner = flatpak_path_runner(lookup, runner, flatpak_id, home, env_in, sandbox_env)
    if kind not in ("wine", "proton", "umu") or runner is None:
        raise ValueError("Epic runner is not resolved; pass --wine PATH or --proton PATH for Elite's installed runner")
    runner = Path(runner).expanduser()
    runner_host = flatpak_host_file(runner, flatpak_id, home, env_in) if flatpak_id else runner
    if not runner.is_absolute() or not runner_host.is_file():
        raise ValueError("recorded Epic runner is missing: %s; pass --wine PATH or --proton PATH" % runner)
    env = clean_epic_env(env_in)
    env.update(recorded_env)
    env.update(sandbox_env)
    # Identity and prefix always belong to the selected Epic game, never the invoking Steam shortcut.
    for key in list(env):
        if key.upper().startswith("STEAM"):
            del env[key]
    env["WINEPREFIX"] = str(prefix)
    env["STEAM_COMPAT_INSTALL_PATH"] = str(install_root)
    env.pop(INSTALLED_LAUNCHER_ENV, None)
    if args.managed_launcher:
        env[INSTALLED_LAUNCHER_ENV] = "1"
    runtime = None
    if kind == "wine":
        env.pop("PROTONPATH", None)
        command = [str(runner)]
    elif kind == "proton":
        steam_roots = optional_steam_roots(args, home, env_in)
        # Heroic with UMU disabled runs its selected Proton directly. A Steam
        # toolmanifest dependency describes Steam's wrapper, not this manager's
        # runinprefix route; that verb also skips Proton's Steam-dependent prefix setup.
        command = [str(runner), "runinprefix"]
        env["STEAM_COMPAT_DATA_PATH"] = str(compatdata)
        if steam_roots:
            env["STEAM_COMPAT_CLIENT_INSTALL_PATH"] = str(steam_roots[0])
    else:
        raw_proton = recorded_env.get("PROTONPATH", "")
        proton_root = Path(raw_proton)
        if not raw_proton or not proton_root.is_absolute():
            raise ValueError("UMU needs a recorded absolute installed PROTONPATH; pass --proton PATH")
        proton = proton_root / "proton"
        proton_host = flatpak_host_file(proton, flatpak_id, home, env_in) if flatpak_id else proton
        if not proton_host.is_file():
            raise ValueError("recorded UMU Proton is missing at %s; pass --proton PATH" % proton)
        runtime = umu_runtime(proton_host, home, env, flatpak_id)
        env.update(WINEPREFIX=str(compatdata or prefix), PROTONPATH=str(proton_root),
                   PROTON_VERB="runinprefix", UMU_RUNTIME_UPDATE="0", PROTONFIXES_DISABLE="1",
                   GAMEID="umu-0", STORE="egs")
        command = [str(runner)]
    game_windows = prefix_windows_path(game.resolve(), prefix)
    command += [str(launcher), "--store", "epic", "--dir", game_windows] + forwarded
    prime_env = nvidia_prime_offload_env(env, pci_root=pci_root)
    if prime_env and flatpak_id and _flatpak_prime_override_suppressed(flatpak_id, home, env_in, flatpak_layers):
        prime_env = {}
    env.update(prime_env)
    if flatpak_id:
        flatpak = shutil.which("flatpak", path=env_in.get("PATH"))
        if not flatpak:
            raise ValueError("Flatpak executable missing; install the recorded manager or pass a host runner override")
        permissions = {launcher.parent if args.managed_launcher else launcher, install_root.resolve(),
                       configured.expanduser().resolve()}
        if kind == "umu":
            permissions.add(Path(env["HOST_XDG_DATA_HOME"]) / "umu")
        for candidate in (runner, Path(recorded_env.get("PROTONPATH", "/app")), runtime):
            if candidate and candidate.is_absolute() and not inside(candidate, Path("/app")) and not inside(candidate, Path("/usr")):
                permissions.add(candidate if candidate.is_dir() else candidate.parent)
        command = [flatpak, "run", "--command=" + command[0]] + [
            "--filesystem=" + str(path) for path in sorted(permissions, key=str)
        ] + ["--unset-env=" + key for key in sorted(env_in.keys() - env.keys())
        ] + ["--env=%s=%s" % (key, env[key]) for key in sorted(env)
             if key in recorded_env or key in sandbox_env or key in prime_env
             or key.startswith(("WINE", "PROTON", "UMU_", "STEAM_COMPAT_"))
             or key in ("GAMEID", "STORE", INSTALLED_LAUNCHER_ENV)
        ] + [flatpak_id] + command[1:]
        env = dict(env_in)
    return command, env, (game, compatdata or prefix, runner, runtime)


def build_plan(args, *, script=Path(__file__), home=Path.home(), environ=None, pci_root=PCI_DEVICES_ROOT):
    env_in = os.environ if environ is None else environ
    forwarded = launcher_args(args)
    launcher = launcher_path(args, script)
    if not launcher.is_file() and not (args.dry_run and args.managed_launcher):
        raise ValueError("launcher not found: %s (pass --launcher-exe PATH)" % launcher)
    store = args.store
    if store == "auto":
        epic = epic_discovery().matching_installs(args.game_dir, home=home, environ=env_in)
        steam_roots = optional_steam_roots(args, home, env_in, require_explicit=True)
        steam_error = None
        try:
            find_game(args, steam_roots)
            has_steam = True
        except SteamAmbiguousInstalls as exc:
            steam_error = exc
            has_steam = True
        except SteamNoInstall as exc:
            steam_error = exc
            has_steam = False
        if epic and has_steam:
            raise AmbiguousGameStore("multiple Steam/Epic installs found; pass --store steam or --store epic and --game-dir")
        if epic:
            store = "epic"
        elif has_steam:
            store = "steam"
        elif args.prefix or args.wine:
            store = "epic"
        elif steam_roots:
            raise steam_error
        else:
            raise ValueError("no valid Elite Steam or Epic install found; pass --store epic --game-dir PATH "
                             "--prefix PATH and --wine PATH (or --proton PATH) for an unowned install")
    if store == "epic":
        return build_epic_plan(args, launcher, forwarded, home, env_in, pci_root=pci_root)
    if args.wine:
        raise ValueError("--wine is an Epic option; use --store epic")
    steam_roots = roots(args, home, env_in)
    steam_root, library, install_root, game = find_game(args, steam_roots)
    compatdata = compatdata_path(library, env_in, args.prefix)
    flatpak_id = "com.valvesoftware.Steam"
    selected = None
    host_file = None
    sandbox_env = {}
    flatpak_layers = None
    flatpak_data = home / ".var/app" / flatpak_id
    if not args.proton and (inside(steam_root, flatpak_data.resolve()) or
                            steam_root == (flatpak_data / ".local/share/Steam").resolve()):
        require_default_flatpak_installations(env_in)
        selected = flatpak_deployment(flatpak_id, home, env_in, strict=True)
        flatpak_layers = _flatpak_layers(flatpak_id, home, env_in, selected)
        sandbox_env = flatpak_runtime_environment(flatpak_id, home, env_in, selected, layers=flatpak_layers)
        host_file = lambda path: flatpak_host_file(path, flatpak_id, home, env_in, selected)
    proton = proton_path(args, compatdata, host_file)
    runtime = runtime_path(proton, [steam_root], host_file)
    game_windows = windows_path(game, compatdata)
    sandbox_proton = flatpak_sandbox_path(proton) if selected else proton
    payload_proton = sandbox_proton
    if selected and runtime and (inside(sandbox_proton, Path("/app")) or inside(sandbox_proton, Path("/usr"))):
        # Pressure Vessel's Flatpak subsandbox exposes the parent /app and
        # /usr under /run/parent and forwards the payload argv unchanged.
        # gitlab.steamos.cloud/steamrt/steam-runtime-tools/-/blob/e8724b354362b197f56772f5d88e49d70104826e/pressure-vessel/runtime.c#L352-362
        payload_proton = Path("/run/parent") / sandbox_proton.relative_to("/")
    command = ([str(runtime), "--verb=run", "--"] if runtime else [])
    command += [str(payload_proton), "runinprefix", str(launcher), "--store", "steam", "--dir", game_windows] + forwarded
    env = dict(env_in)
    for key in list(env):
        if key.startswith("WINE") or key == "PROTON_VERSION":
            del env[key]
    env.update(SteamAppId=APP_ID, SteamGameId=APP_ID, STEAM_COMPAT_APP_ID=APP_ID,
               STEAM_COMPAT_CLIENT_INSTALL_PATH=str(steam_root), STEAM_COMPAT_DATA_PATH=str(compatdata),
               STEAM_COMPAT_INSTALL_PATH=str(install_root),
               STEAM_COMPAT_LIBRARY_PATHS=":".join(str(lib / "steamapps") for lib in libraries(steam_root)))
    env.pop(INSTALLED_LAUNCHER_ENV, None)
    if args.managed_launcher:
        env[INSTALLED_LAUNCHER_ENV] = "1"
    if OPENXR_IMPORT_ENV in sandbox_env:
        sandbox_import = sandbox_env.pop(OPENXR_IMPORT_ENV)
        if sandbox_import is None:
            env.pop(OPENXR_IMPORT_ENV, None)
        else:
            env[OPENXR_IMPORT_ENV] = sandbox_import
    elif runtime:
        # The launcher runs outside Steam's game launch options. Import the host runtime
        # into its own Pressure Vessel container so the OpenXR probe can reach it.
        env.setdefault(OPENXR_IMPORT_ENV, "1")
    prime_env = nvidia_prime_offload_env(env, pci_root=pci_root)
    if prime_env and selected and _flatpak_prime_suppressed(flatpak_layers):
        prime_env = {}
    env.update(prime_env)
    if selected:
        installation, deployment = selected
        config = flatpak_metadata(deployment)
        relative = deployment.relative_to((installation / "app" / flatpak_id).resolve())
        if (len(relative.parts) != 3 or relative.parts[0] == "current" or
                any(not re.fullmatch(r"[A-Za-z0-9_.-]+", part) for part in relative.parts[:2]) or
                config.get("Application", "name", fallback="") != flatpak_id):
            raise ValueError("installed Flatpak Steam app reference is missing or invalid; pass an installed host --proton")
        flatpak = shutil.which("flatpak", path=env_in.get("PATH"))
        if not flatpak:
            raise ValueError("Flatpak executable missing; install the selected Steam Flatpak")
        user_installation, _ = flatpak_installations(home, env_in)
        selector = "--user" if installation == user_installation else "--system"
        permissions = {launcher.parent if args.managed_launcher else launcher, steam_root, compatdata,
                       *libraries(steam_root)}
        if not inside(sandbox_proton, Path("/app")) and not inside(sandbox_proton, Path("/usr")):
            permissions.add(sandbox_proton.parent)
        env.update(sandbox_env)
        command = [flatpak, "run", selector, "--arch=" + relative.parts[0],
                   "--branch=" + relative.parts[1], "--command=" + command[0]] + [
            "--filesystem=" + str(path) for path in sorted(permissions, key=str)
        ] + ["--unset-env=" + key for key in sorted(env_in.keys() - env.keys())
        ] + ["--env=%s=%s" % (key, env[key]) for key in sorted(env)
             if key in sandbox_env or key in prime_env
             or key in ("SteamAppId", "SteamGameId", OPENXR_IMPORT_ENV, INSTALLED_LAUNCHER_ENV)
             or key.startswith("STEAM_COMPAT_")
        ] + [flatpak_id] + command[1:]
        env = dict(env_in)
    return command, env, (game, compatdata, proton, runtime)


def _prime_opt_out(value):
    return bool(value) and value.strip().lower() not in ("0", "false", "no", "off")


def _pci_driver_name(device):
    """Return the kernel driver bound to a PCI sysfs device, or None if unbound."""
    try:
        return Path(os.readlink(device / "driver")).name
    except OSError:
        pass
    try:
        for line in (device / "uevent").read_text(encoding="ascii", errors="ignore").splitlines():
            if line.startswith("DRIVER="):
                name = line.split("=", 1)[1].strip()
                return name or None
    except OSError:
        pass
    return None


def nvidia_hybrid_gpu(pci_root=PCI_DEVICES_ROOT):
    """Return True when pci_root shows an NVIDIA display controller bound to the
    nvidia kernel driver alongside a display controller from another vendor."""
    if pci_root is None or not pci_root.is_dir():
        return False
    vendors = set()
    nvidia_bound = False
    try:
        devices = list(pci_root.iterdir())
    except OSError:
        return False
    for dev in devices:
        cls = dev / "class"
        vendor = dev / "vendor"
        try:
            if not cls.is_file() or not vendor.is_file():
                continue
            class_text = cls.read_text(encoding="ascii", errors="ignore").strip().lower()
            # PCI base class 0x03 = Display controller (VGA 0x0300, 3D 0x0302, other 0x0380).
            if not class_text.startswith("0x03"):
                continue
            vendor_id = vendor.read_text(encoding="ascii", errors="ignore").strip().lower()
        except OSError:
            continue
        if not vendor_id:
            continue
        vendors.add(vendor_id)
        if vendor_id == "0x10de" and _pci_driver_name(dev) == "nvidia":
            nvidia_bound = True
    return nvidia_bound and len(vendors) > 1


def nvidia_prime_offload_env(environ, *, pci_root=PCI_DEVICES_ROOT):
    """Return NVIDIA PRIME render offload variables when running on a hybrid
    NVIDIA system bound to the nvidia driver and the player has not opted out
    or already chosen GPU selection variables."""
    if _prime_opt_out(environ.get(PRIME_OPT_OUT_ENV, "")):
        return {}
    if any(environ.get(key) for key in PRIME_OVERRIDE_ENV):
        return {}
    if not nvidia_hybrid_gpu(pci_root):
        return {}
    return dict(PRIME_OFFLOAD_ENV)


def choose_desktop_option(environ, message, heading, labels, unavailable):
    title = "ED-UP Launcher"
    keys = [str(index) for index in range(len(labels))]
    zenity = ["zenity", "--list", "--radiolist", "--title", title, "--text", message, "--column", "Use",
              "--column", "ID", "--column", heading, "--hide-column=2", "--print-column=2"]
    kdialog = ["kdialog", "--title", title, "--radiolist", message]
    for index, (key, label) in enumerate(zip(keys, labels)):
        zenity.extend(("TRUE" if index == 0 else "FALSE", key, label))
        kdialog.extend((key, label, "on" if index == 0 else "off"))
    commands = (zenity, kdialog)
    for command in commands:
        try:
            selected = subprocess.run(command, env=environ, stdout=subprocess.PIPE, text=True, check=False)
        except OSError:
            continue
        if selected.returncode == 1:
            return None
        if selected.returncode == 0:
            key = selected.stdout.strip()
            return keys.index(key) if key in keys else None
    raise ValueError(unavailable)


def choose_desktop_store(environ):
    index = choose_desktop_option(environ, "Which Elite Dangerous installation do you want to use?", "Store",
                                  ("Steam", "Epic"), "Both Steam and Epic copies were found. Install Zenity or "
                                  "KDialog to choose from the app menu, or pass --store steam or --store epic.")
    return ("steam", "epic")[index] if index is not None else None


def choose_desktop_steam_install(environ, matches):
    labels = [f"{game} (Steam: {steam_root})" for steam_root, _, _, game in matches]
    index = choose_desktop_option(environ, "Which Steam copy of Elite Dangerous do you want to use?", "Game folder",
                                  labels, "Multiple Steam copies were found. Install Zenity or KDialog to choose from "
                                  "the app menu, or pass --steam-dir and --game-dir.")
    return matches[index] if index is not None else None


def run(args, *, script=Path(__file__), home=Path.home(), environ=None,
        launch=subprocess.run, platform=sys.platform, geteuid=getattr(os, "geteuid", lambda: 1),
        pci_root=PCI_DEVICES_ROOT):
    if platform != "linux" and not args.dry_run:
        raise ValueError("run this wrapper on Linux; use ed-up-launcher.exe on Windows")
    env_check = os.environ if environ is None else environ
    effective_pci_root = pci_root if platform == "linux" else None
    while True:
        try:
            command, env, (game, compatdata, proton, runtime) = build_plan(
                args, script=script, home=home, environ=env_check, pci_root=effective_pci_root)
            break
        except AmbiguousGameStore:
            if not args.desktop or args.dry_run:
                raise
            store = choose_desktop_store(env_check)
            if store is None:
                return 0
            args.store = store
        except SteamAmbiguousInstalls as exc:
            if not args.desktop or args.dry_run or (args.steam_dir is not None and args.game_dir is not None):
                raise
            chosen = choose_desktop_steam_install(env_check, exc.matches)
            if chosen is None:
                return 0
            args.store = "steam"
            args.steam_dir, _, _, args.game_dir = chosen
        except epic_discovery().EpicAmbiguousInstalls as exc:
            if not args.desktop or args.dry_run or args.game_dir is not None or len(exc.game_paths) < 2:
                raise
            index = choose_desktop_option(
                env_check, "Which Epic copy of Elite Dangerous do you want to use?", "Game folder",
                [str(game) for game in exc.game_paths],
                "Multiple Epic copies were found. Install Zenity or KDialog to choose from the app menu, "
                "or pass --game-dir.")
            if index is None:
                return 0
            args.store = "epic"
            args.game_dir = exc.game_paths[index]
    prime_applied = (
        all("--env=%s=%s" % item in command for item in PRIME_OFFLOAD_ENV)
        if command[1:2] == ["run"]
        else all(not env_check.get(key) and env.get(key) == value for key, value in PRIME_OFFLOAD_ENV)
    )
    gpu_note = PRIME_OFFLOAD_NOTICE if prime_applied else None
    if args.dry_run:
        print("EDVR resolved launch plan (nothing executed or written):")
        print("  program: launcher")
        print("  game: %s" % game)
        print("  prefix: %s" % compatdata)
        print("  runner: %s" % proton)
        print("  runtime: %s" % (runtime or "none"))
        # Flatpak's sandbox environment is printed in argv; its host process
        # retains the invoking environment, which may contain stale identities.
        display_env = {} if command[1:2] == ["run"] else env
        for key in ("SteamAppId", "SteamGameId", "STEAM_COMPAT_APP_ID",
                    "STEAM_COMPAT_CLIENT_INSTALL_PATH", "STEAM_COMPAT_DATA_PATH",
                    "STEAM_COMPAT_INSTALL_PATH", "STEAM_COMPAT_LIBRARY_PATHS", OPENXR_IMPORT_ENV,
                    INSTALLED_LAUNCHER_ENV):
            if key in display_env:
                print("  %s=%s" % (key, shlex.quote(display_env[key])))
        for key in ("WINEPREFIX", "PROTONPATH", "PROTON_VERB", "UMU_RUNTIME_UPDATE"):
            if key in display_env:
                print("  %s=%s" % (key, shlex.quote(display_env[key])))
        for key, _ in PRIME_OFFLOAD_ENV:
            if key in display_env:
                print("  %s=%s" % (key, shlex.quote(display_env[key])))
        print("  command: %s" % shlex.join(command))
        if gpu_note:
            print("  note: %s" % gpu_note)
        return 0
    if gpu_note:
        print("EDVR: %s" % gpu_note, file=sys.stderr)
    if geteuid() == 0:
        raise ValueError(RUN_AS_USER_MESSAGE)
    try:
        return launch(command, env=env, check=False).returncode
    except OSError as exc:
        raise ValueError("could not start the selected Wine/Proton runtime: %s" % exc) from exc


def launcher_self_test(parse, root, script, home, env, launch, calls):
    import io
    from contextlib import redirect_stderr, redirect_stdout

    # Default exe resolution: beside the script, else <repo>/build.
    exe = script.parent / "ed-up-launcher.exe"
    exe.unlink()
    launcher_args_ns = parse("--launcher")
    assert launcher_path(launcher_args_ns, script) == script.resolve().parents[1] / "build" / "ed-up-launcher.exe"
    exe.write_bytes(b"exe")
    assert launcher_path(launcher_args_ns, script) == exe.resolve()
    override = root / "elsewhere" / "my-launcher.exe"
    assert launcher_path(parse("--launcher", "--launcher-exe", str(override)), script) == override.resolve()
    # The launcher is the only program: with or without the accepted --launcher, the same exe is chosen.
    assert launcher_path(parse(), script) == exe.resolve()

    # Passthrough: split at the first --, kept verbatim, later -- stay in it.
    ns = parse("--launcher", "--dry-run", "--", "--direct-dry-run", "--vr", "--", "--channel", "rc")
    assert ns.dry_run and ns.passthrough == ["--direct-dry-run", "--vr", "--", "--channel", "rc"]
    assert parse("--launcher").passthrough is None
    assert launcher_args(parse("--launcher")) == [] and launcher_args(parse()) == []
    # What the wrapper selects, --dir and --store, cannot be overridden from the passthrough.
    for override_words in (("--store=steam",), ("--STORE", "epic"), ("--dir", "C:\\other"), ("--dir=C:\\other",)):
        try:
            launcher_args(parse("--", *override_words))
            raise AssertionError("launcher accepted %s" % override_words[0])
        except ValueError as exc:
            assert "override" in str(exc)

    # Explicit store identity survives custom drive aliases; passthrough stays verbatim.
    plan_args = parse("--launcher", "--dry-run", "--", "--direct-dry-run", "--vr")
    before = set(root.rglob("*"))
    buf = io.StringIO()
    count = len(calls)
    with redirect_stdout(buf):
        assert run(plan_args, script=script, home=home, environ=env, launch=launch,
                   platform="linux", geteuid=lambda: 1000) == 0
    assert len(calls) == count and set(root.rglob("*")) == before, "launcher --dry-run touched something"
    command, process_env, _details = build_plan(plan_args, script=script, home=home, environ=env)
    start = command.index("runinprefix")
    assert command[start:start + 5] == ["runinprefix", str(exe.resolve()), "--store", "steam", "--dir"]
    assert command[start + 6:] == ["--direct-dry-run", "--vr"]
    assert "--install" not in command
    assert "program: launcher" in buf.getvalue() and shlex.join(command) in buf.getvalue()
    assert process_env["SteamAppId"] == APP_ID and "WINEPREFIX" not in process_env
    bare = build_plan(parse("--launcher", "--dry-run"), script=script, home=home, environ=env)[0]
    assert bare[-5:-1] == [str(exe.resolve()), "--store", "steam", "--dir"]
    # A real launcher run uses the same command and returns the launcher's exit code.
    assert run(parse("--launcher", "--", "--channel", "rc"), script=script, home=home, environ=env,
               launch=launch, platform="linux", geteuid=lambda: 1000) == 23
    assert calls[-1][0][-2:] == ["--channel", "rc"] and str(exe.resolve()) in calls[-1][0]
    calls.pop()
    # A missing launcher names --launcher-exe.
    exe.unlink()
    try:
        build_plan(parse("--launcher", "--dry-run"), script=script, home=home, environ=env)
        raise AssertionError("missing launcher accepted")
    except ValueError as exc:
        assert "--launcher-exe" in str(exc)
    exe.write_bytes(b"exe")

    # The installer's options are gone: argparse refuses each (exit 2), so an old command line cannot
    # quietly start the launcher instead.
    for gone in (("--install",), ("--repair",), ("--uninstall",), ("--collect-logs",), ("--preview",),
                 ("--scope", "flat"), ("--replace-settings",), ("--remove-settings",),
                 ("--installer", str(exe))):
        with redirect_stderr(io.StringIO()) as refusal:
            try:
                parse(*gone)
                raise AssertionError("accepted removed option %s" % gone[0])
            except SystemExit as exc:
                assert exc.code == 2 and "unrecognized arguments" in refusal.getvalue(), gone


def epic_plan_self_test():
    """The Epic plan from fixture records, on any host: store selection, runner and prefix resolution,
    the launcher command, the environment and the refusals.

    Nothing here needs a Linux filesystem. Elite's Windows path inside the prefix is taken from the prefix's
    dosdevices symlinks, which a Windows host cannot make, so prefix_windows_path is replaced by a function
    that maps the game folder to G:. What the real one does with those symlinks, and the Flatpak, native
    Epic Preview and Steam-prefix cases, are epic_self_test's, preview_self_test's and
    steam_context_self_test's, which only a Linux host runs."""
    import io
    import json
    from contextlib import redirect_stdout
    from tempfile import TemporaryDirectory

    parse = lambda *words: parse_argv(list(words))
    real_prefix_windows_path = globals()["prefix_windows_path"]
    with TemporaryDirectory() as tmp:
        root = Path(tmp).resolve()
        home = root / "home"
        script = root / "tools" / "install_proton.py"
        script.parent.mkdir()
        launcher_exe = script.parent / "ed-up-launcher.exe"
        launcher_exe.write_bytes(b"launcher")
        install = home / "Games" / "Elite Epic"
        game = install / PRODUCT
        game.mkdir(parents=True)
        (game / "EliteDangerous64.exe").write_bytes(b"game")
        game_windows = "G:\\Products\\elite-dangerous-odyssey-64"

        def fake_windows_path(host_path, prefix):
            return "G:\\" + "\\".join(Path(host_path).relative_to(install).parts)

        def wine_prefix(name):
            path = home / "prefixes" / name
            (path / "drive_c").mkdir(parents=True)
            (path / "dosdevices").mkdir()
            for entry in ("system.reg", "user.reg"):
                (path / entry).write_bytes(b"registry")
            return path

        def file(path, mode=0o644):
            path.parent.mkdir(parents=True, exist_ok=True)
            path.write_bytes(b"fixture")
            path.chmod(mode)
            return path

        wine = file(home / "runners" / "Wine 9 $()" / "bin" / "wine", 0o755)
        other_wine = file(home / "runners" / "Other Wine" / "bin" / "wine", 0o755)
        proton_dir = home / "runners" / "GE-Proton10-1"
        proton = file(proton_dir / "proton", 0o755)
        (proton_dir / "toolmanifest.vdf").write_text('"manifest" { "version" "2" }', encoding="utf-8")
        config = home / ".config" / "heroic"
        installed = config / "legendaryConfig/legendary/installed.json"
        installed.parent.mkdir(parents=True)
        installed.write_text(json.dumps({"ELITE": {"app_name": "ELITE", "title": "Elite Dangerous",
                             "install_path": str(install), "executable": "EDLaunch.exe"}}), encoding="utf-8")
        settings = config / "GamesConfig" / "ELITE.json"
        settings.parent.mkdir()

        def record(prefix, binary, kind, umu=False, environment=()):
            settings.write_text(json.dumps({"ELITE": {
                "winePrefix": str(prefix), "wineVersion": {"bin": str(binary), "name": "chosen", "type": kind},
                "disableUMU": not umu,
                "enviromentOptions": [{"key": key, "value": value} for key, value in environment]}}), encoding="utf-8")

        env = {"PATH": str(root / "nobin"), "HOME": str(home), "EPIC_AUTH_TOKEN": "secret-not-for-output",
               "SteamAppId": "359320", "STEAM_COMPAT_DATA_PATH": "/wrong", "WINESERVER": "/wrong/server",
               "PROTON_VERSION": "old", "PROTONPATH": "/wrong"}
        plain = wine_prefix("plain")
        record(plain, wine, "wine", environment=(("WINEDEBUG", "-all"), ("NOT_ON_THE_LIST", "dropped")))

        def plan(*words, environment=None, directory=None):
            return build_plan(parse(*words), script=script, home=directory or home,
                              environ=env if environment is None else environment)

        def refuses(reason, *words, environment=None, directory=None):
            try:
                plan(*words, environment=environment, directory=directory)
                raise AssertionError("accepted %r, which should say %r" % (words, reason))
            except ValueError as exc:
                assert reason in str(exc), (reason, str(exc))
                assert "secret-not-for-output" not in str(exc)

        def snapshot():
            return {str(path): (path.read_bytes() if path.is_file() else None) for path in root.rglob("*")}

        globals()["prefix_windows_path"] = fake_windows_path
        try:
            # Wine, from Heroic's record: the program is the launcher, under the recorded runner, with the
            # folder and the store the wrapper chose and the words after -- on the end.
            before = snapshot()
            command, launch_env, details = plan("--dry-run", "--", "--install", "--scope", "flat")
            assert command == [str(wine), str(launcher_exe), "--store", "epic", "--dir", game_windows,
                               "--install", "--scope", "flat"], command
            assert launch_env["WINEPREFIX"] == str(plain) and launch_env["WINEDEBUG"] == "-all"
            assert "NOT_ON_THE_LIST" not in launch_env and launch_env["STEAM_COMPAT_INSTALL_PATH"] == str(install)
            for stale in ("SteamAppId", "STEAM_COMPAT_DATA_PATH", "WINESERVER", "PROTON_VERSION", "PROTONPATH"):
                assert stale not in launch_env, stale
            assert details == (game, plain, wine, None)
            assert plan("--store", "epic")[0] == command[:6]
            # Nothing is written, and a dry run starts nothing and prints neither the token nor a Steam id.
            calls = []

            def launch(argv, **kwargs):
                calls.append((argv, kwargs))
                return subprocess.CompletedProcess(argv, 17)

            output = io.StringIO()
            with redirect_stdout(output):
                assert run(parse("--dry-run", "--", "--install"), script=script, home=home, environ=env,
                           launch=launch, platform="linux", geteuid=lambda: 1000) == 0
            assert not calls and snapshot() == before
            assert "secret-not-for-output" not in output.getvalue() and "program: launcher" in output.getvalue()
            assert "WINEPREFIX=" in output.getvalue() and "SteamAppId" not in output.getvalue()
            assert shlex.join(command[:6] + ["--install"]) in output.getvalue()
            # A real run uses that command and environment, and returns the launcher's exit code.
            assert run(parse("--store", "epic", "--", "--repair"), script=script, home=home, environ=env,
                       launch=launch, platform="linux", geteuid=lambda: 1000) == 17
            assert calls[0][0] == command[:6] + ["--repair"]
            assert calls[0][1]["env"]["WINEPREFIX"] == str(plain)
            try:
                run(parse("--store", "epic"), script=script, home=home, environ=env, launch=launch,
                    platform="linux", geteuid=lambda: 0)
                raise AssertionError("root accepted")
            except ValueError as exc:
                assert "sudo" in str(exc)

            # What the wrapper selects, the store and the folder, is not the launcher's to override.
            refuses("override", "--store", "epic", "--", "--store=steam")
            refuses("override", "--", "--dir", "C:\\other")
            # Runner overrides: --wine replaces the record's runner, --proton needs a compatdata root,
            # and the two together are refused.
            assert plan("--wine", str(other_wine))[0][0] == str(other_wine)
            refuses("choose one Epic runner override", "--wine", str(wine), "--proton", str(proton))
            refuses("missing", "--store", "epic", "--wine", str(root / "missing"))
            refuses("selected Proton needs an existing compatdata root", "--store", "epic", "--proton", str(proton))
            (plain / "system.reg").unlink()
            refuses("incomplete", "--store", "epic")
            (plain / "system.reg").write_bytes(b"registry")
            # --wine is Epic's option: with --store steam it is refused before anything is read.
            refuses("--wine is an Epic option", "--store", "steam", "--wine", str(wine))
            # The launcher itself has to be there, and the message says how to name another.
            launcher_exe.unlink()
            refuses("--launcher-exe", "--store", "epic")
            launcher_exe.write_bytes(b"launcher")

            # Proton without UMU runs the chosen Proton's own runinprefix verb in the compatdata root.
            compat = home / "prefixes" / "proton"
            (compat / "pfx" / "drive_c").mkdir(parents=True)
            (compat / "pfx" / "dosdevices").mkdir()
            for entry in ("system.reg", "user.reg"):
                (compat / "pfx" / entry).write_bytes(b"registry")
            record(compat, proton, "proton")
            command, launch_env, details = plan("--store", "epic")
            assert command == [str(proton), "runinprefix", str(launcher_exe), "--store", "epic", "--dir", game_windows]
            assert launch_env["WINEPREFIX"] == str(compat / "pfx") and launch_env["STEAM_COMPAT_DATA_PATH"] == str(compat)
            assert details[1] == compat and details[2] == proton
            record(plain, proton, "proton")
            refuses("selected Proton needs an existing compatdata root", "--store", "epic")
            # A runner the record does not name a kind for is not guessed.
            record(plain, wine, "unknown")
            refuses("Epic runner is not resolved", "--store", "epic")
            record(plain, root / "no such wine", "wine")
            refuses("Epic runner is not resolved", "--store", "epic")

            # UMU: Heroic's default for a Proton. The program is umu-run, with Proton's directory, the verb
            # and the store in its environment, and the Steam runtime Proton's manifest names must be installed.
            umu_run = file(root / "bin" / ("umu-run.exe" if os.name == "nt" else "umu-run"), 0o755)
            umu_env = dict(env, PATH=str(umu_run.parent), XDG_DATA_HOME=str(home / "data"))
            raw = wine_prefix("umu")
            record(raw, proton, "proton", umu=True)
            command, launch_env, details = plan("--store", "epic", environment=umu_env)
            assert command == [str(umu_run), str(launcher_exe), "--store", "epic", "--dir", game_windows], command
            assert launch_env["WINEPREFIX"] == str(raw) and launch_env["PROTONPATH"] == str(proton_dir)
            assert (launch_env["PROTON_VERB"], launch_env["GAMEID"], launch_env["STORE"],
                    launch_env["UMU_RUNTIME_UPDATE"]) == ("runinprefix", "umu-0", "egs", "0")
            assert details[3] is None
            (proton_dir / "toolmanifest.vdf").write_text(
                '"manifest" { "require_tool_appid" "1628350" }', encoding="utf-8")
            refuses("UMU runtime missing or incomplete", "--store", "epic", environment=umu_env)
            runtime = home / "data" / "umu" / "steamrt3"
            for entry in ("_v2-entry-point", "VERSIONS.txt", "pressure-vessel", ".installed.ok"):
                file(runtime / entry)
            assert plan("--store", "epic", environment=umu_env)[2][3] == runtime
            (proton_dir / "toolmanifest.vdf").write_text(
                '"manifest" { "require_tool_appid" "999999" }', encoding="utf-8")
            refuses("unsupported UMU runtime", "--store", "epic", environment=umu_env)
            (proton_dir / "toolmanifest.vdf").write_text('"manifest" { "version" "2" }', encoding="utf-8")
            record(plain, wine, "wine")

            # Store selection. Only Epic is found: it is chosen. A Steam copy beside it needs the player's
            # word, and --game-dir or --store epic then names the Epic one.
            assert plan("--dry-run")[0][0] == str(wine)
            steam = home / ".local" / "share" / "Steam"
            steam_game = steam / "steamapps" / "common" / "Elite Dangerous" / PRODUCT
            steam_game.mkdir(parents=True)
            (steam_game / "EliteDangerous64.exe").write_bytes(b"game")
            (steam / "steamapps" / "libraryfolders.vdf").write_text('"libraryfolders" {}', encoding="utf-8")
            (steam / "steamapps" / "appmanifest_359320.acf").write_text(
                '"AppState" { "appid" "359320" "installdir" "Elite Dangerous" }', encoding="utf-8")
            refuses("multiple Steam/Epic installs", "--dry-run")
            refuses("multiple Steam/Epic installs", "--dry-run", "--prefix", str(plain))
            assert plan("--game-dir", str(game))[0][:2] == [str(wine), str(launcher_exe)]
            assert plan("--store", "epic")[0][:2] == [str(wine), str(launcher_exe)]

            # An install no manager recorded is bound by hand: the folder, its prefix and a runner.
            bare = root / "bare home"
            bare.mkdir()
            refuses("no valid Elite Steam or Epic install found", "--dry-run", directory=bare)
            refuses("No confirmed Linux Epic Elite install", "--store", "epic", "--wine", str(wine),
                    "--game-dir", str(game), directory=bare)
            refuses("incomplete", "--store", "epic", "--wine", str(wine), "--game-dir", str(game),
                    "--prefix", str(plain / "missing"), directory=bare)
            command = plan("--dry-run", "--game-dir", str(game), "--prefix", str(plain), "--wine", str(wine),
                           directory=bare)[0]
            assert command == [str(wine), str(launcher_exe), "--store", "epic", "--dir", game_windows], command
            assert plan("--dry-run", "--game-dir", str(game), "--prefix", str(compat), "--proton", str(proton),
                        directory=bare)[0][1] == "runinprefix"
            refuses("EliteDangerous64.exe missing", "--store", "epic", "--game-dir", str(root / "no game"),
                    "--prefix", str(plain), "--wine", str(wine), directory=bare)
        finally:
            globals()["prefix_windows_path"] = real_prefix_windows_path


def epic_self_test():
    import io
    import json
    from contextlib import redirect_stdout
    from tempfile import TemporaryDirectory

    if os.name == "nt":
        # Wine drive links and Linux Flatpak deployments require POSIX filesystem semantics.
        return
    parse = lambda *words: parse_argv(list(words))
    with TemporaryDirectory(dir="/dev/shm" if Path("/dev/shm").is_dir() else None) as tmp:
        root = Path(tmp).resolve()
        home = root / "home"
        script = root / "tools/install_proton.py"
        script.parent.mkdir()
        exe = script.parent / "ed-up-launcher.exe"
        exe.write_bytes(b"launcher")
        install = home / "Custom Elite's $() folder"
        game = install / PRODUCT
        game.mkdir(parents=True)
        (game / "EliteDangerous64.exe").write_bytes(b"game")
        prefix = home / "Existing Wine prefix"
        (prefix / "drive_c").mkdir(parents=True)
        (prefix / "dosdevices").mkdir()
        (prefix / "dosdevices/g:").symlink_to(install, target_is_directory=True)
        for name in ("system.reg", "user.reg"):
            (prefix / name).write_bytes(b"registry")
        wine = home / "Selected Wine's $() runner/bin/wine"
        wine.parent.mkdir(parents=True)
        wine.write_bytes(b"runner")
        config = home / ".config/heroic"
        installed = config / "legendaryConfig/legendary/installed.json"
        installed.parent.mkdir(parents=True)
        installed.write_text(json.dumps({"ELITE": {"app_name": "ELITE", "title": "Elite Dangerous",
                             "install_path": str(install), "executable": "EDLaunch.exe"}}), encoding="utf-8")
        settings = config / "GamesConfig/ELITE.json"
        settings.parent.mkdir()

        def save_settings(base, binary, kind="wine", umu=False, path=settings):
            path.write_text(json.dumps({"ELITE": {"winePrefix": str(base), "wineVersion": {
                "bin": str(binary), "name": "selected", "type": kind}, "disableUMU": not umu}}), encoding="utf-8")

        save_settings(prefix, wine)
        env = {"PATH": "/mock", "HOME": str(home), "SteamAppId": "359320", "SteamGameId": "wrong",
               "STEAM_COMPAT_DATA_PATH": "/wrong", "WINEPREFIX": "/wrong", "PROTONPATH": "/wrong",
               "EPIC_AUTH_TOKEN": "secret-not-for-output"}
        expected_windows = "G:\\Products\\elite-dangerous-odyssey-64"
        expected = [str(wine), str(exe), "--store", "epic", "--dir", expected_windows,
                    "--install", "--scope", "flat"]
        args = parse("--dry-run", "--", "--install", "--scope", "flat")
        command, launch_env, _ = build_plan(args, script=script, home=home, environ=env)
        assert command == expected
        assert launch_env["WINEPREFIX"] == str(prefix)
        assert "PROTONPATH" not in launch_env and "SteamAppId" not in launch_env
        assert "SteamGameId" not in launch_env and "STEAM_COMPAT_DATA_PATH" not in launch_env
        before = {str(p): (p.read_bytes() if p.is_file() else None) for p in root.rglob("*")}
        calls = []

        def launch(command, **kwargs):
            calls.append((command, kwargs))
            return subprocess.CompletedProcess(command, 17)

        output = io.StringIO()
        with redirect_stdout(output):
            assert run(args, script=script, home=home, environ=env, launch=launch,
                       platform="linux", geteuid=lambda: 1000) == 0
        assert not calls and before == {str(p): (p.read_bytes() if p.is_file() else None) for p in root.rglob("*")}
        assert "secret-not-for-output" not in output.getvalue() and shlex.join(expected) in output.getvalue()
        assert run(parse("--store", "epic", "--", "--install", "--scope", "flat"), script=script,
                   home=home, environ=env, launch=launch, platform="linux", geteuid=lambda: 1000) == 17
        assert calls[0][0] == expected and calls[0][1]["env"]["WINEPREFIX"] == str(prefix)

        def refuses(words, reason):
            try:
                build_plan(parse(*words), script=script, home=home, environ=env)
                raise AssertionError("accepted invalid Epic plan: %r" % (words,))
            except ValueError as exc:
                assert reason in str(exc), str(exc)

        # What the wrapper selects, the store and the folder, is not the launcher's to override.
        refuses(("--store", "epic", "--", "--store=steam"), "override")
        refuses(("--store", "epic", "--", "--dir", "C:\\other"), "override")
        refuses(("--store", "epic", "--wine", str(root / "missing")), "missing")
        (prefix / "system.reg").unlink()
        refuses(("--store", "epic"), "incomplete")
        (prefix / "system.reg").write_bytes(b"registry")

        # Two recorded owners of one product need a choice; a full manual binding is that choice.
        competing = root / "competing-legendary"
        competing.mkdir()
        other_prefix = home / "Other existing prefix"
        (other_prefix / "drive_c").mkdir(parents=True)
        (other_prefix / "dosdevices").mkdir()
        (other_prefix / "dosdevices/g:").symlink_to(install, target_is_directory=True)
        for name in ("system.reg", "user.reg"):
            (other_prefix / name).write_bytes(b"registry")
        competing_installed = competing / "installed.json"
        competing_installed.write_text(json.dumps({"ELITE": {
            "title": "Elite Dangerous", "install_path": str(install)}}), encoding="utf-8")
        (competing / "config.ini").write_text(
            "[ELITE]\nwine_prefix=" + str(other_prefix) + "\nwine_executable=" + str(wine)
            + "\n[ELITE.env]\nWINEDEBUG=owner-only\n", encoding="utf-8")
        env["LEGENDARY_CONFIG_PATH"] = str(competing)
        incoming_prefix = env.pop("WINEPREFIX")
        refuses(("--store", "epic", "--game-dir", str(game)), "configurations match")
        command, launch_env, _ = build_plan(parse("--store", "epic", "--game-dir", str(game),
            "--prefix", str(prefix), "--wine", str(wine)), script=script, home=home, environ=env)
        assert command == expected[:-3] and launch_env["WINEPREFIX"] == str(prefix)
        assert "WINEDEBUG" not in launch_env
        env["WINEPREFIX"] = incoming_prefix
        env.pop("LEGENDARY_CONFIG_PATH")
        competing_installed.unlink()

        # A real Steam install and Epic install require a store selection; game-dir disambiguates.
        steam = home / ".local/share/Steam"
        steam_game = steam / "steamapps/common/Elite Dangerous" / PRODUCT
        steam_game.mkdir(parents=True)
        (steam_game / "EliteDangerous64.exe").write_bytes(b"game")
        (steam / "steamapps/libraryfolders.vdf").write_text('"libraryfolders" {}', encoding="utf-8")
        steam_manifest = steam / "steamapps/appmanifest_359320.acf"
        steam_manifest.write_text('"AppState" { "appid" "359320" "installdir" "Elite Dangerous" }', encoding="utf-8")
        refuses(("--dry-run",), "multiple Steam/Epic")
        assert build_plan(parse("--game-dir", str(game)), script=script, home=home, environ=env)[0][:2] == expected[:2]
        steam_manifest.unlink()
        (steam / "steamapps/libraryfolders.vdf").unlink()

        # The configured Proton root remains distinct from its actual Wine prefix.
        compat = home / "Existing Proton root"
        compat.mkdir()
        prefix.rename(compat / "pfx")
        prefix = compat / "pfx"
        proton = home / "Selected Proton/proton"
        proton.parent.mkdir()
        proton.write_bytes(b"runner")
        toolmanifest = proton.parent / "toolmanifest.vdf"
        toolmanifest.write_text('"manifest" { "require_tool_appid" "1628350" }', encoding="utf-8")
        save_settings(compat, proton, "proton")
        command, launch_env, _ = build_plan(parse("--store", "epic"), script=script, home=home, environ=env)
        assert command == [str(proton), "runinprefix", str(exe), "--store", "epic", "--dir", expected_windows]
        assert launch_env["STEAM_COMPAT_DATA_PATH"] == str(compat)
        assert launch_env["WINEPREFIX"] == str(prefix)
        assert "STEAM_COMPAT_CLIENT_INSTALL_PATH" not in launch_env
        optional_client = dict(env, STEAM_DIR=str(root / "missing optional Steam"))
        assert build_plan(parse("--store", "epic"), script=script, home=home,
                          environ=optional_client)[0] == command

        # UMU uses the manager's pinned Proton and existing runtime, with no automatic selection.
        umu = config / "tools/runtimes/umu/umu_run.py"
        umu.parent.mkdir(parents=True)
        umu.write_bytes(b"runner")
        save_settings(compat, proton, "proton", umu=True)
        toolmanifest.write_text('"manifest" { "require_tool_appid" "1628350" }', encoding="utf-8")
        refuses(("--store", "epic"), "UMU runtime missing")
        runtime = home / ".local/share/umu/steamrt3"
        (runtime / "pressure-vessel").mkdir(parents=True)
        for name in ("_v2-entry-point", "VERSIONS.txt", ".installed.ok"):
            (runtime / name).write_bytes(b"runtime")
        command, launch_env, _ = build_plan(parse("--store", "epic"), script=script, home=home, environ=env)
        assert command == [str(umu), str(exe), "--store", "epic", "--dir", expected_windows]
        assert {key: launch_env[key] for key in ("WINEPREFIX", "PROTONPATH", "PROTON_VERB", "UMU_RUNTIME_UPDATE", "GAMEID", "STORE")} == {
            "WINEPREFIX": str(compat), "PROTONPATH": str(proton.parent), "PROTON_VERB": "runinprefix",
            "UMU_RUNTIME_UPDATE": "0", "GAMEID": "umu-0", "STORE": "egs"}
        assert "SteamAppId" not in launch_env

        # A fully explicit unowned Wine prefix does not need any launcher metadata or Steam.
        installed.unlink()
        command, _, _ = build_plan(parse("--store", "epic", "--game-dir", str(game), "--prefix", str(prefix),
                                        "--wine", str(wine)), script=script, home=home, environ=env)
        assert command == expected[:-3]

        # A Flatpak-only Wine binary is checked in its installed deployment and executed inside it.
        flat_id = "com.heroicgameslauncher.hgl"
        flat_config = home / ".var/app" / flat_id / "config/heroic"
        flat_installed = flat_config / "legendaryConfig/legendary/installed.json"
        flat_installed.parent.mkdir(parents=True)
        flat_installed.write_text(json.dumps({"ELITE": {"title": "Elite Dangerous", "install_path": str(install)}}), encoding="utf-8")
        flat_settings = flat_config / "GamesConfig/ELITE.json"
        flat_settings.parent.mkdir()
        save_settings(prefix, Path("/app/bin/wine"), path=flat_settings)
        deployed_wine = home / ".local/share/flatpak/app" / flat_id / "current/active/files/bin/wine"
        deployed_wine.parent.mkdir(parents=True)
        deployed_wine.write_bytes(b"runner")
        fake_flatpak = root / "bin/flatpak"
        fake_flatpak.parent.mkdir()
        fake_flatpak.write_bytes(b"runner")
        fake_flatpak.chmod(0o700)
        env["PATH"] = str(fake_flatpak.parent)
        command, launch_env, _ = build_plan(parse("--store", "epic"), script=script, home=home, environ=env)
        assert command[:3] == [str(fake_flatpak), "run", "--command=/app/bin/wine"]
        assert command[-6:] == [flat_id, str(exe), "--store", "epic", "--dir", expected_windows]
        assert "--env=WINEPREFIX=" + str(prefix) in command
        assert "--filesystem=" + str(exe) in command and "--filesystem=" + str(install) in command
        assert "secret-not-for-output" not in shlex.join(command)
        installed, _, _ = build_plan(parse("--store", "epic", "--managed-launcher"),
                                     script=script, home=home, environ=env)
        assert "--filesystem=" + str(exe.parent) in installed and "--filesystem=" + str(exe) not in installed
        assert "--env=EDUP_LINUX_INSTALLED_LAUNCHER=1" in installed
        deployed_wine.unlink()
        refuses(("--store", "epic"), "installed Flatpak")

        # Flatpak exports the host XDG data directory as HOST_XDG_DATA_HOME.
        # Heroic searches its sandbox PATH before the bundled UMU fallback.
        shared_data = home / "Custom Shared Data"
        flat_deployment = shared_data / "flatpak/app" / flat_id / "current/active"
        flat_deployment.mkdir(parents=True)
        (flat_deployment / "metadata").write_text(
            "[Environment]\nPATH=/app/libexec/manager:/app/bin:/usr/bin\n", encoding="utf-8")
        sandbox_umu = flat_deployment / "files/libexec/manager/umu-run"
        sandbox_umu.parent.mkdir(parents=True)
        sandbox_umu.write_bytes(b"sandbox runner")
        app_bin_umu = flat_deployment / "files/bin/umu-run"
        app_bin_umu.parent.mkdir(parents=True)
        app_bin_umu.write_bytes(b"secondary sandbox runner")
        host_umu = fake_flatpak.parent / "umu-run"
        host_umu.write_bytes(b"host runner must not run inside Flatpak")
        host_umu.chmod(0o700)
        bundled_umu = flat_config / "tools/runtimes/umu/umu_run.py"
        bundled_umu.parent.mkdir(parents=True)
        bundled_umu.write_bytes(b"fallback runner")
        save_settings(compat, proton, "proton", umu=True, path=flat_settings)
        flat_options = json.loads(flat_settings.read_text(encoding="utf-8"))
        flat_options["ELITE"]["enviromentOptions"] = [
            {"key": "WINEDEBUG", "value": "manager-only"}, {"key": "TOKEN", "value": "manager-secret"}]
        flat_settings.write_text(json.dumps(flat_options), encoding="utf-8")
        flat_runtime = home / "Custom Shared Data/umu/steamrt3"
        (flat_runtime / "pressure-vessel").mkdir(parents=True)
        for name in ("_v2-entry-point", "VERSIONS.txt", ".installed.ok"):
            (flat_runtime / name).write_bytes(b"runtime")
        flat_env = dict(env, XDG_DATA_HOME=str(shared_data))
        flat_env.update(WINEARCH="host-arch", WINEPREFIX="must-not-print-unset-value",
                        WINEDEBUG="host-debug", PROTON_VERSION="host-proton",
                        UMU_LOG="host-umu", LGDRY_TOKEN="must-not-print-unset-value")
        flat_env.pop("HOST_XDG_DATA_HOME", None)
        command, launch_env, details = build_plan(parse("--store", "epic"), script=script, home=home, environ=flat_env)
        assert command[:3] == [str(fake_flatpak), "run", "--command=/app/libexec/manager/umu-run"]
        assert details[3] == flat_runtime
        assert launch_env == flat_env, "Epic sandbox environment leaked into host flatpak process"
        for key in ("SteamAppId", "SteamGameId", "STEAM_COMPAT_DATA_PATH", "WINEARCH", "PROTON_VERSION",
                    "UMU_LOG", "LGDRY_TOKEN"):
            assert "--unset-env=" + key in command, "Epic inherited a removed host variable: " + key
        assert "--unset-env=WINEDEBUG" not in command, "recorded manager environment was removed"
        assert "--env=WINEDEBUG=manager-only" in command
        assert "manager-secret" not in shlex.join(command) and "must-not-print-unset-value" not in shlex.join(command)
        assert "--env=HOST_XDG_DATA_HOME=" + str(shared_data) in command
        assert "--env=PATH=/app/libexec/manager:/app/bin:/usr/bin" in command
        assert "--env=PROTONPATH=" + str(proton.parent) in command
        assert "--env=PROTON_VERB=runinprefix" in command and "--env=UMU_RUNTIME_UPDATE=0" in command
        assert str(host_umu) not in command and str(bundled_umu) not in command
        flat_output = io.StringIO()
        before_flat_run = {str(path): (path.read_bytes() if path.is_file() else None) for path in root.rglob("*")}
        with redirect_stdout(flat_output):
            assert run(parse("--store", "epic", "--dry-run"), script=script, home=home,
                       environ=flat_env, launch=launch) == 0
        assert shlex.join(command) in flat_output.getvalue()
        assert "must-not-print-unset-value" not in flat_output.getvalue()
        assert "manager-secret" not in flat_output.getvalue() and "secret-not-for-output" not in flat_output.getvalue()
        assert before_flat_run == {str(path): (path.read_bytes() if path.is_file() else None) for path in root.rglob("*")}

        # Persistent overrides select the same UMU that Heroic finds, with
        # per-app values overriding global values without exporting secrets.
        overrides = shared_data / "flatpak/overrides"
        overrides.mkdir()
        (overrides / "global").write_text("[Environment]\nPATH=/app/bin\n", encoding="utf-8")
        custom_umu = flat_deployment / "files/custom runneré/umu-run"
        custom_umu.parent.mkdir()
        custom_umu.write_bytes(b"selected overridden runner")
        for indentation in (" \t ", "\r\f "):
            (overrides / flat_id).write_text(
                "[Environment]\nTOKEN=must-not-be-exported\n" + indentation
                + "PATH=/app/custom\\srunneré:/app/bin\n", encoding="utf-8")
            before_plan = {str(path.relative_to(root)): (path.lstat().st_mtime_ns, path.lstat().st_size)
                           for path in root.rglob("*")}
            command, launch_env, details = build_plan(parse("--store", "epic"), script=script, home=home, environ=flat_env)
            assert before_plan == {str(path.relative_to(root)): (path.lstat().st_mtime_ns, path.lstat().st_size)
                                   for path in root.rglob("*")}
            assert command[:3] == [str(fake_flatpak), "run", "--command=/app/custom runneré/umu-run"]
            assert "--env=PATH=/app/custom runneré:/app/bin" in command
            assert "must-not-be-exported" not in shlex.join(command) and "TOKEN" not in launch_env
        for unsupported in ("\u00a0PATH=/app/bin", "PATH\u00a0=/app/bin", "PATH=\u00a0/app/bin",
                            "\vPATH=/app/bin", "NOTE=fixture\x00value", "  keyless continuation"):
            (overrides / flat_id).write_text(
                "[Environment]\nTOKEN=must-not-be-exported\n" + unsupported + "\n", encoding="utf-8")
            try:
                build_plan(parse("--store", "epic"), script=script, home=home, environ=flat_env)
                raise AssertionError("unsupported Flatpak syntax accepted: %r" % unsupported)
            except ValueError as exc:
                assert "override" in str(exc)
        (overrides / flat_id).write_text(
            "[Environment]\nPATH=/app/bin\n[Context]\nunset-environment=PATH;\n", encoding="utf-8")
        try:
            build_plan(parse("--store", "epic"), script=script, home=home, environ=flat_env)
            raise AssertionError("unset Flatpak PATH accepted")
        except ValueError as exc:
            assert "PATH" in str(exc) and "override" in str(exc)
        (overrides / flat_id).unlink()
        (overrides / "global").unlink()

        # System overrides apply only to system deployments. Within them the
        # effective order is runtime, app, system-global, system-app,
        # user-global, user-app; a later set also replaces an earlier unset.
        system_installation = root / "system-flatpak"
        system_overrides = system_installation / "overrides"
        system_overrides.mkdir(parents=True)
        (system_overrides / "global").write_text("[Environment]\nPATH=/app/unselected\n", encoding="utf-8")
        system_env = dict(flat_env, FLATPAK_SYSTEM_DIR=str(system_installation),
                          FLATPAK_USER_DIR=str(shared_data / "flatpak"))
        command, _, _ = build_plan(parse("--store", "epic"), script=script, home=home, environ=system_env)
        assert command[:3] == [str(fake_flatpak), "run", "--command=/app/libexec/manager/umu-run"]
        system_deployment = system_installation / "app" / flat_id / "current/active"
        system_deployment.parent.mkdir(parents=True)
        flat_deployment.rename(system_deployment)
        for name in ("runtime", "system-global", "system-app", "user-global", "user-app"):
            binary = system_deployment / "files" / name / "umu-run"
            binary.parent.mkdir()
            binary.write_bytes(b"override runner")
        runtime_deployment = system_installation / "runtime/org.example.Platform/x86_64/1/active"
        (runtime_deployment / "files").mkdir(parents=True)
        (runtime_deployment / "metadata").write_text("[Environment]\nPATH=/app/runtime\n", encoding="utf-8")
        (system_deployment / "metadata").write_text(
            "[Application]\nruntime=org.example.Platform/x86_64/1\n", encoding="utf-8")
        (system_overrides / "global").unlink()
        command, _, _ = build_plan(parse("--store", "epic"), script=script, home=home, environ=system_env)
        assert command[:3] == [str(fake_flatpak), "run", "--command=/app/runtime/umu-run"]
        user_runtime = shared_data / "flatpak/runtime/org.example.Platform/x86_64/1/active"
        user_runtime.parent.mkdir(parents=True)
        runtime_deployment.rename(user_runtime)
        (runtime_deployment / "files").mkdir(parents=True)
        (runtime_deployment / "metadata").write_text("[Environment]\nPATH=/app/system-global\n", encoding="utf-8")
        command, _, _ = build_plan(parse("--store", "epic"), script=script, home=home, environ=system_env)
        assert command[:3] == [str(fake_flatpak), "run", "--command=/app/runtime/umu-run"]
        user_metadata = user_runtime / "metadata"
        recorded_metadata = user_metadata.read_bytes()
        user_metadata.unlink()
        try:
            build_plan(parse("--store", "epic"), script=script, home=home, environ=system_env)
            raise AssertionError("corrupt user runtime silently selected a system runtime")
        except ValueError as exc:
            assert "runtime metadata is missing" in str(exc), str(exc)
        user_metadata.write_bytes(recorded_metadata)
        for path, directory in ((system_overrides / "global", "system-global"),
                                (system_overrides / flat_id, "system-app"),
                                (overrides / "global", "user-global"), (overrides / flat_id, "user-app")):
            path.write_text("[Environment]\nPATH=/app/" + directory + "\n", encoding="utf-8")
            command, _, _ = build_plan(parse("--store", "epic"), script=script, home=home, environ=system_env)
            assert command[:3] == [str(fake_flatpak), "run", "--command=/app/" + directory + "/umu-run"]
        (overrides / "global").write_text("[Context]\nunset-environment=PATH;HOST_XDG_DATA_HOME;\n", encoding="utf-8")
        (overrides / flat_id).write_text(
            "[Environment]\nPATH=/app/user-app\nHOST_XDG_DATA_HOME=" + str(shared_data) + "\n", encoding="utf-8")
        command, _, details = build_plan(parse("--store", "epic"), script=script, home=home, environ=system_env)
        assert command[:3] == [str(fake_flatpak), "run", "--command=/app/user-app/umu-run"]
        assert details[3] == flat_runtime
        (overrides / flat_id).write_text("[Environment]\nPATH=/app/bad\\q\n", encoding="utf-8")
        try:
            build_plan(parse("--store", "epic"), script=script, home=home, environ=system_env)
            raise AssertionError("invalid Flatpak escape accepted")
        except ValueError as exc:
            assert "escape" in str(exc) and "override" in str(exc)
        (overrides / flat_id).unlink()
        (overrides / "global").unlink()

        # Lutris's System Wine means `wine` on the sandbox PATH; a custom
        # absolute /usr/bin/wine selection remains that exact executable.
        flat_installed.unlink()
        manifests = prefix / "drive_c/ProgramData/Epic/EpicGamesLauncher/Data/Manifests"
        manifests.mkdir(parents=True)
        (manifests / "elite.item").write_text(json.dumps({"AppName": "ELITE", "DisplayName": "Elite Dangerous",
                                                        "InstallLocation": "G:\\"}), encoding="utf-8")
        lutris_id = "net.lutris.Lutris"
        flat_lutris = home / ".var/app" / lutris_id / "config/lutris/games/epic.yml"
        flat_lutris.parent.mkdir(parents=True)
        lutris_game = "game:\n  prefix: " + json.dumps(str(prefix)) + "\n"
        flat_lutris.write_text(lutris_game + "wine:\n  version: system\n", encoding="utf-8")
        lutris_deployment = home / ".local/share/flatpak/app" / lutris_id / "current/active"
        app_wine = lutris_deployment / "files/bin/wine"
        app_wine.parent.mkdir(parents=True)
        app_wine.write_bytes(b"selected system wine")
        (lutris_deployment / "metadata").write_text(
            "[Application]\nruntime=org.gnome.Platform/x86_64/51\n[Environment]\nPATH=/app/bin:/usr/bin\n", encoding="utf-8")
        runtime_wine = home / ".local/share/flatpak/runtime/org.gnome.Platform/x86_64/51/active/files/bin/wine"
        runtime_wine.parent.mkdir(parents=True)
        runtime_wine.write_bytes(b"unselected runtime wine")
        (runtime_wine.parent.parent.parent / "metadata").write_text("[Runtime]\n", encoding="utf-8")
        command, _, _ = build_plan(parse("--store", "epic"), script=script, home=home, environ=env)
        assert command[:3] == [str(fake_flatpak), "run", "--command=/app/bin/wine"]
        # System Wine follows a persistent user-global PATH before the
        # deployment default; an explicit custom executable stays exact.
        lutris_overrides = home / ".local/share/flatpak/overrides"
        lutris_overrides.mkdir()
        (lutris_overrides / "global").write_text("[Environment]\nPATH=/usr/bin:/app/bin\n", encoding="utf-8")
        command, _, _ = build_plan(parse("--store", "epic"), script=script, home=home, environ=env)
        assert command[:3] == [str(fake_flatpak), "run", "--command=/usr/bin/wine"]
        (lutris_overrides / "global").write_text("[Environment]\nPATH=/app/missing\n", encoding="utf-8")
        refuses(("--store", "epic"), "effective PATH")
        (lutris_overrides / "global").unlink()
        flat_lutris.write_text(lutris_game + "wine:\n  version: custom\n  custom_wine_path: /usr/bin/wine\n", encoding="utf-8")
        command, _, _ = build_plan(parse("--store", "epic"), script=script, home=home, environ=env)
        assert command[:3] == [str(fake_flatpak), "run", "--command=/usr/bin/wine"]
        flat_lutris.unlink()

        # Standalone Legendary and Lutris metadata drive the same bound launcher route.
        legendary = home / ".config/legendary"
        legendary.mkdir()
        legendary_installed = legendary / "installed.json"
        legendary_installed.write_text(json.dumps({"ELITE": {
            "title": "Elite Dangerous", "install_path": str(install)}}), encoding="utf-8")
        (legendary / "config.ini").write_text(
            "[ELITE]\nwine_prefix=" + str(prefix) + "\nwine_executable=" + str(wine)
            + "\n[ELITE.env]\nWINEDEBUG=-all\n", encoding="utf-8")
        manager_env = dict(env)
        manager_env.pop("WINEPREFIX")
        command, launch_env, _ = build_plan(parse("--store", "epic"), script=script,
                                           home=home, environ=manager_env)
        assert command == expected[:-3] and launch_env["WINEDEBUG"] == "-all"
        legendary_installed.unlink()
        lutris = home / ".config/lutris"
        (lutris / "games").mkdir(parents=True)
        (lutris / "games/epic.yml").write_text(
            "game:\n  prefix: " + json.dumps(str(prefix)) + "\n"
            "wine:\n  version: custom\n  custom_wine_path: " + json.dumps(str(wine)) + "\n", encoding="utf-8")
        manifests = prefix / "drive_c/ProgramData/Epic/EpicGamesLauncher/Data/Manifests"
        manifests.mkdir(parents=True, exist_ok=True)
        (manifests / "elite.item").write_text(json.dumps({"AppName": "ELITE", "DisplayName": "Elite Dangerous",
                                                        "InstallLocation": "G:\\"}), encoding="utf-8")
        command, launch_env, _ = build_plan(parse("--store", "epic"), script=script,
                                           home=home, environ=manager_env)
        assert command == expected[:-3] and launch_env["WINEPREFIX"] == str(prefix)


def preview_self_test():
    """Native Epic uses the game's last-run Proton, not another cached runtime."""
    import io
    import json
    from contextlib import redirect_stdout
    from tempfile import TemporaryDirectory

    if os.name == "nt":
        return
    with TemporaryDirectory(dir="/dev/shm" if Path("/dev/shm").is_dir() else None) as tmp:
        root = Path(tmp).resolve()
        home = root / "home"
        data = home / "Custom data é"
        native = data / "com.epicgames.eglv2"
        install = home / "Games é/Custom name"
        game = install / PRODUCT
        game.mkdir(parents=True)
        (game / "EliteDangerous64.exe").write_bytes(b"game")
        compat = native / "compat/compatdata/ELITE"
        prefix = compat / "pfx"
        (prefix / "drive_c").mkdir(parents=True)
        (prefix / "dosdevices").mkdir()
        (prefix / "dosdevices/g:").symlink_to(install, target_is_directory=True)
        for name in ("system.reg", "user.reg"):
            (prefix / name).write_bytes(b"registry")
        proton = native / "compat/runtime/GE-Proton10-34/proton"
        other = native / "compat/runtime/GE-Proton10-35/proton"
        for runner in (proton, other):
            runner.parent.mkdir(parents=True)
            runner.write_bytes(b"runner")
        (compat / "config_info").write_text("\n".join((
            "GE-Proton10-34", str(proton.parent / "files/share/fonts"),
            str(proton.parent / "files/lib"), "", "0", "0", "0",
            str(proton.parent / "files/share/default_pfx"))), encoding="utf-8")
        (native / "installations.jsonl").write_text(
            json.dumps({"version": 1, "writtenAt": "2026-10-16T08:40:42Z", "entries": 0}) + "\n" +
            json.dumps({"installationId": "one", "complete": True, "dir": str(install),
                        "platform": "Windows", "artifactId": "ELITE", "itemId": "elite"}) + "\n",
            encoding="utf-8")
        script = root / "install_proton.py"
        launcher_exe = root / "ed-up-launcher.exe"
        launcher_exe.write_bytes(b"launcher")
        env = {"HOME": str(home), "XDG_DATA_HOME": str(data), "PATH": "/missing",
               "SteamAppId": "wrong", "STEAM_COMPAT_DATA_PATH": "/wrong",
               "EPIC_AUTH_TOKEN": "must-not-appear"}
        args = parse_argv(["--dry-run"])
        command, resolved, _ = build_plan(args, script=script, home=home, environ=env)
        assert command == [str(proton), "runinprefix", str(launcher_exe), "--store", "epic",
                           "--dir", "G:\\Products\\elite-dangerous-odyssey-64"]
        assert resolved["STEAM_COMPAT_DATA_PATH"] == str(compat)
        assert resolved["WINEPREFIX"] == str(prefix)
        assert "SteamAppId" not in resolved and "STEAM_COMPAT_CLIENT_INSTALL_PATH" not in resolved
        before = {str(p): (p.read_bytes() if p.is_file() else None) for p in root.rglob("*")}
        output = io.StringIO()

        def never_launch(*args, **kwargs):
            raise AssertionError("dry-run started the native Epic runner")

        with redirect_stdout(output):
            assert run(args, script=script, home=home, environ=env, launch=never_launch,
                       platform="linux", geteuid=lambda: 1000) == 0
        assert "must-not-appear" not in output.getvalue()
        assert before == {str(p): (p.read_bytes() if p.is_file() else None) for p in root.rglob("*")}
        try:
            build_plan(parse_argv(["--store", "epic", "--prefix", str(prefix)]),
                       script=script, home=home, environ=env)
            raise AssertionError("native Epic accepted a raw pfx without its Proton root")
        except ValueError as exc:
            assert "compatdata root with pfx/" in str(exc), str(exc)
        (compat / "config_info").unlink()
        try:
            build_plan(args, script=script, home=home, environ=env)
            raise AssertionError("native Epic guessed an unrecorded Proton runtime")
        except ValueError as exc:
            assert "Proton record missing" in str(exc), str(exc)
        override = parse_argv(["--store", "epic", "--proton", str(other)])
        assert build_plan(override, script=script, home=home, environ=env)[0][:2] == [str(other), "runinprefix"]


def auto_selection_self_test():
    """Select stores from confirmed ownership, without starting any binary."""
    if os.name == "nt":
        return
    import io
    import json
    from contextlib import redirect_stderr, redirect_stdout
    from tempfile import TemporaryDirectory

    cases = ("steam-hint", "steam-env-hint", "epic-root", "epic-product", "steam-prefix",
             "steam-wine", "manual-epic", "both-stores", "both-prefix", "both-wine",
             "ambiguous-steam", "ambiguous-epic", "malformed-steam", "epic-overflow-auto", "epic-overflow-manual")
    failures = []
    for case in cases:
        with TemporaryDirectory() as tmp:
            root = Path(tmp).resolve()
            home = root / "home"
            script = root / "tools/install_proton.py"
            script.parent.mkdir()
            launcher_exe = script.parent / "ed-up-launcher.exe"
            launcher_exe.write_bytes(b"fixture")
            steam = home / ".local/share/Steam"
            steam_game = steam / "steamapps/common/Elite Dangerous" / PRODUCT
            steam_game.mkdir(parents=True)
            (steam_game / "EliteDangerous64.exe").write_bytes(b"fixture")
            (steam / "steamapps/libraryfolders.vdf").write_text('"libraryfolders" {}', encoding="utf-8")
            manifest = steam / "steamapps/appmanifest_359320.acf"
            manifest.write_text('"AppState" { "appid" "359320" "installdir" "Elite Dangerous" }', encoding="utf-8")
            compat = root / "explicit compatdata"
            prefix = compat / "pfx"
            (prefix / "drive_c").mkdir(parents=True)
            (prefix / "dosdevices").mkdir()
            (prefix / "dosdevices/z:").symlink_to(root, target_is_directory=True)
            (prefix / "system.reg").write_bytes(b"registry")
            (prefix / "user.reg").write_bytes(b"registry")
            proton = root / "Proton/proton"
            proton.parent.mkdir()
            proton.write_bytes(b"fixture")
            (proton.parent / "toolmanifest.vdf").write_text('"manifest" {}', encoding="utf-8")
            wine = root / "wine"
            wine.write_bytes(b"fixture")
            epic_root = home / "Epic Elite"
            epic_game = epic_root / PRODUCT
            epic_game.mkdir(parents=True)
            (epic_game / "EliteDangerous64.exe").write_bytes(b"fixture")
            legendary = home / ".config/legendary"
            legendary.mkdir(parents=True)
            installed = legendary / "installed.json"
            installed.write_text(json.dumps({"ELITE": {"install_path": str(epic_root)}}), encoding="utf-8")
            (legendary / "config.ini").write_text(
                "[ELITE]\nwine_prefix=" + str(prefix) + "\nwine_executable=" + str(wine) + "\n", encoding="utf-8")
            env = {"PATH": "/fixture/host", "HOME": str(home)}
            words = []
            expected_error = None
            expected_store = "epic"
            if case in ("steam-hint", "steam-env-hint"):
                expected_error = "Steam root not found; pass --steam-dir"
                if case == "steam-hint":
                    words = ["--steam-dir", str(root / "missing Steam")]
                else:
                    env["STEAM_DIR"] = str(root / "missing Steam")
            elif case in ("epic-root", "epic-product"):
                words = ["--game-dir", str(epic_root if case == "epic-root" else epic_game)]
            elif case in ("steam-prefix", "steam-wine"):
                installed.unlink()
                if case == "steam-prefix":
                    expected_store = "steam"
                    words = ["--prefix", str(compat), "--proton", str(proton)]
                else:
                    words = ["--wine", str(wine)]
                    expected_error = "--wine is an Epic option; use --store epic"
            elif case == "manual-epic":
                installed.unlink()
                manifest.unlink()
                (steam / "steamapps/libraryfolders.vdf").unlink()
                words = ["--game-dir", str(epic_game), "--prefix", str(prefix), "--wine", str(wine)]
            elif case in ("both-stores", "both-prefix", "both-wine", "ambiguous-steam", "ambiguous-epic"):
                expected_error = "multiple Steam/Epic installs"
                if case == "both-prefix":
                    words = ["--prefix", str(compat)]
                elif case == "both-wine":
                    words = ["--wine", str(wine)]
                if case == "ambiguous-steam":
                    second = home / ".steam/steam"
                    second_game = second / "steamapps/common/Another Elite" / PRODUCT
                    second_game.mkdir(parents=True)
                    (second_game / "EliteDangerous64.exe").write_bytes(b"fixture")
                    (second / "steamapps/libraryfolders.vdf").write_text('"libraryfolders" {}', encoding="utf-8")
                    (second / "steamapps/appmanifest_359320.acf").write_text(
                        '"AppState" { "appid" "359320" "installdir" "Another Elite" }', encoding="utf-8")
                elif case == "ambiguous-epic":
                    second_epic = home / "Second Epic Elite"
                    second_epic_game = second_epic / PRODUCT
                    second_epic_game.mkdir(parents=True)
                    (second_epic_game / "EliteDangerous64.exe").write_bytes(b"fixture")
                    second_epic_prefix = root / "Second Epic prefix"
                    (second_epic_prefix / "drive_c").mkdir(parents=True)
                    (second_epic_prefix / "dosdevices").mkdir()
                    (second_epic_prefix / "dosdevices/z:").symlink_to(root, target_is_directory=True)
                    (second_epic_prefix / "system.reg").write_bytes(b"registry")
                    (second_epic_prefix / "user.reg").write_bytes(b"registry")
                    second_wine = root / "second-wine"
                    second_wine.write_bytes(b"fixture")
                    installed.write_text(json.dumps({"ELITE": {"install_path": str(epic_root)},
                                                     "SecondApp": {"install_path": str(second_epic)}}), encoding="utf-8")
                    with (legendary / "config.ini").open("a", encoding="utf-8") as config:
                        config.write(f"\n[SecondApp]\nwine_prefix={second_epic_prefix}\nwine_executable={second_wine}\n")
            elif case == "malformed-steam":
                manifest.write_text('"AppState" { "appid" "wrong" }', encoding="utf-8")
                expected_error = "wrong appid"
            elif case.startswith("epic-overflow"):
                games = home / ".config/lutris/games"
                games.mkdir(parents=True)
                for number in range(513):
                    (games / (str(number) + ".yml")).write_bytes(b"fixture")
                expected_error = "512"
                if case == "epic-overflow-manual":
                    words = ["--store", "epic", "--game-dir", str(epic_game),
                             "--prefix", str(prefix), "--wine", str(wine)]

            def snapshot():
                return {str(path.relative_to(root)): ("link", str(path.readlink())) if path.is_symlink()
                        else ("file", path.read_bytes()) if path.is_file() else ("directory",)
                        for path in root.rglob("*")}

            before = snapshot()
            output, errors = io.StringIO(), io.StringIO()
            original_run = globals()["run"]

            def fixture_run(args):
                return original_run(args, script=script, home=home, environ=env,
                    launch=lambda *_a, **_k: (_ for _ in ()).throw(AssertionError("dry-run started a process")))

            globals()["run"] = fixture_run
            try:
                with redirect_stdout(output), redirect_stderr(errors):
                    status = main(["--dry-run", *words])
                if expected_error:
                    assert status == 2 and expected_error in errors.getvalue(), (status, errors.getvalue())
                else:
                    assert status == 0, errors.getvalue()
                    command, launch_env, _ = build_plan(parse_argv(words), script=script, home=home, environ=env)
                    assert command[command.index("--store") + 1] == expected_store, command
                    if case == "steam-prefix":
                        assert launch_env["STEAM_COMPAT_DATA_PATH"] == str(compat)
                    assert shlex.join(command) in output.getvalue()
                assert snapshot() == before, "auto dry-run wrote files"
                if case in ("both-stores", "ambiguous-steam", "ambiguous-epic"):
                    chosen_steam = second if case == "ambiguous-steam" else steam
                    steam_prefix = chosen_steam / "steamapps/compatdata/359320/pfx"
                    (steam_prefix / "drive_c").mkdir(parents=True)
                    (steam_prefix / "dosdevices").mkdir()
                    (steam_prefix / "dosdevices/z:").symlink_to(root, target_is_directory=True)
                    (steam_prefix.parent / "config_info").write_text("\n".join(("11.0-100",
                        str(proton.parent / "files/share/fonts"), str(proton.parent / "files/lib"), str(chosen_steam),
                        "0", "0", "0", str(proton.parent / "files/share/default_pfx"))) + "\n", encoding="utf-8")
                    launches = []

                    def launch_desktop(command, *, env, check):
                        launches.append((command, env))
                        return subprocess.CompletedProcess(command, 0)

                    def run_desktop(args):
                        return original_run(args, script=script, home=home, environ=env, platform="linux",
                                            geteuid=lambda: 1000, launch=launch_desktop)

                    globals()["run"] = run_desktop
                    desktop_choice = globals().get("choose_desktop_store")
                    desktop_install = globals().get("choose_desktop_steam_install")
                    desktop_error = globals()["desktop_launch_error"]
                    desktop_option = globals()["choose_desktop_option"]
                    globals()["desktop_launch_error"] = lambda _message: None

                    def choose_fixture_install(_environment, matches):
                        assert case == "ambiguous-steam"
                        assert {match[3] for match in matches} == {steam_game, second_game}
                        return next(match for match in matches if match[3] == second_game)

                    globals()["choose_desktop_steam_install"] = choose_fixture_install
                    if case == "ambiguous-epic":
                        def choose_epic_folder(_env, _message, _heading, labels, _unavailable):
                            assert set(labels) == {str(epic_game), str(second_epic_game)}
                            return labels.index(str(second_epic_game))

                        globals()["choose_desktop_option"] = choose_epic_folder
                    try:
                        epic_runner = second_wine if case == "ambiguous-epic" else wine
                        for store, expected_runner in (("steam", proton), ("epic", epic_runner), (None, None)):
                            globals()["choose_desktop_store"] = lambda _environment: store
                            launches.clear()
                            desktop_errors = io.StringIO()
                            with redirect_stderr(desktop_errors):
                                assert main(["--desktop", "--managed-launcher"]) == 0, (store, desktop_errors.getvalue())
                            if store is None:
                                assert launches == [], launches
                                continue
                            [(command, launch_env)] = launches
                            assert command[0] == str(expected_runner)
                            assert command[command.index("--store") + 1] == store
                            assert launch_env[INSTALLED_LAUNCHER_ENV] == "1"
                            if store == "steam":
                                assert launch_env["STEAM_COMPAT_DATA_PATH"] == str(steam_prefix.parent)
                            elif case == "ambiguous-epic":
                                assert launch_env["WINEPREFIX"] == str(second_epic_prefix)
                                assert command[command.index("--dir") + 1] == (
                                    r"Z:\home\Second Epic Elite\Products\elite-dangerous-odyssey-64")
                            else:
                                assert launch_env["WINEPREFIX"] == str(prefix)
                    finally:
                        globals()["desktop_launch_error"] = desktop_error
                        globals()["choose_desktop_option"] = desktop_option
                        if desktop_choice is None:
                            del globals()["choose_desktop_store"]
                        else:
                            globals()["choose_desktop_store"] = desktop_choice
                        if desktop_install is None:
                            del globals()["choose_desktop_steam_install"]
                        else:
                            globals()["choose_desktop_steam_install"] = desktop_install
            except (AssertionError, ValueError) as exc:
                failures.append(case + ": " + str(exc))
            finally:
                globals()["run"] = original_run
    assert not failures, "; ".join(failures)


def steam_context_self_test(only=None):
    """Exercise real Linux prefixes/deployments without starting any installed binary."""
    if os.name == "nt":
        return
    import io
    from contextlib import redirect_stdout
    from tempfile import TemporaryDirectory

    parse = lambda *words: parse_argv(list(words))
    failures = []
    for case in ("prefix", "store", "flatpak", "flatpak-usr", "flatpak-full",
                 "flatpak-local-full", "flatpak-local-sub", "flatpak-parent-app", "flatpak-parent-usr",
                 "flatpak-config", "flatpak-config-link", "flatpak-config-dangling", "flatpak-config-relative",
                 "flatpak-config-file", "flatpak-config-installations-file", "flatpak-config-unreadable",
                 "flatpak-config-missing", "flatpak-config-parent"):
        if only is not None and case != only:
            continue
        with TemporaryDirectory() as tmp:
            root = Path(tmp).resolve()
            home = root / "home"
            steam = home / (".var/app/com.valvesoftware.Steam/.local/share/Steam" if case.startswith("flatpak")
                            else ".local/share/Steam")
            script = root / "tools/install_proton.py"
            script.parent.mkdir()
            (script.parent / "ed-up-launcher.exe").write_bytes(b"fixture only")
            game_root = root / "external Steam library/steamapps/common/Custom title"
            game = game_root / PRODUCT
            game.mkdir(parents=True)
            (game / "EliteDangerous64.exe").write_bytes(b"fixture only")
            library = game_root.parents[2]
            (library / "steamapps/appmanifest_359320.acf").write_text(
                '\"AppState\" { \"appid\" \"359320\" \"installdir\" \"Custom title\" }', encoding="utf-8")
            (steam / "steamapps").mkdir(parents=True)
            (steam / "steamapps/libraryfolders.vdf").write_text(
                '\"libraryfolders\" { \"0\" { \"path\" \"' + str(library) + '\" } }', encoding="utf-8")
            compat = library / "steamapps/compatdata/359320"
            alternate = root / "explicit Elite prefix"
            shortcut = root / "shortcut prefix"
            proton = root / "installed Proton"
            proton.mkdir()
            (proton / "proton").write_bytes(b"fixture only")
            (proton / "toolmanifest.vdf").write_text('\"manifest\" { \"version\" \"2\" }', encoding="utf-8")

            def record(prefix, selected=proton):
                (prefix / "config_info").write_text("\n".join(("11.0-100",
                    str(selected / "files/share/fonts"), str(selected / "files/lib"), str(steam),
                    "0", "0", "0", str(selected / "files/share/default_pfx"))) + "\n", encoding="utf-8")

            for prefix in (compat, alternate, shortcut):
                (prefix / "pfx/drive_c").mkdir(parents=True)
                (prefix / "pfx/dosdevices").mkdir()
                (prefix / "pfx/dosdevices/q:").symlink_to(library, target_is_directory=True)
                record(prefix)
            config_root = root / "flatpak-config"
            config_root.mkdir()
            env = {"STEAM_DIR": str(steam), "PATH": str(root / "bin"),
                   "FLATPAK_SYSTEM_DIR": str(root / "system-flatpak"), "FLATPAK_CONFIG_DIR": str(config_root)}

            def plan(*words, environment=None):
                return build_plan(parse("--store", "steam", *words), script=script, home=home,
                                  environ=env if environment is None else environment)

            def refuses(reason, *words):
                try:
                    plan(*words)
                    raise AssertionError("accepted invalid Steam context: " + reason)
                except ValueError as exc:
                    assert reason in str(exc), str(exc)
                    return str(exc)

            def snapshot():
                return {str(path.relative_to(root)): ("link", str(path.readlink())) if path.is_symlink()
                        else ("file", path.read_bytes()) if path.is_file() else ("directory",)
                        for path in root.rglob("*")}

            def dry_run(*words):
                before = snapshot()
                output = io.StringIO()
                original_run = globals()["run"]

                def fixture_run(args):
                    return original_run(args, script=script, home=home, environ=env,
                        launch=lambda *_a, **_k: (_ for _ in ()).throw(AssertionError("dry-run started a process")))

                globals()["run"] = fixture_run
                try:
                    with redirect_stdout(output):
                        assert main(["--store", "steam", "--dry-run", *words]) == 0
                finally:
                    globals()["run"] = original_run
                assert snapshot() == before, "Steam dry-run wrote files"
                return output.getvalue()

            try:
                if case == "prefix":
                    env.update(STEAM_COMPAT_DATA_PATH=str(shortcut), SteamAppId="1000000001",
                               SteamGameId="4294967296000000001", STEAM_COMPAT_APP_ID="1000000001")
                    assert plan()[1]["STEAM_COMPAT_DATA_PATH"] == str(compat), "inherited shortcut prefix selected"
                    assert plan("--prefix", str(alternate))[1]["STEAM_COMPAT_DATA_PATH"] == str(alternate)
                    dry_run("--prefix", str(alternate))
                    elite_env = dict(env, SteamAppId=APP_ID, SteamGameId=APP_ID, STEAM_COMPAT_APP_ID=APP_ID,
                                     STEAM_COMPAT_DATA_PATH=str(alternate))
                    assert plan(environment=elite_env)[1]["STEAM_COMPAT_DATA_PATH"] == str(alternate)
                    elite_env["SteamGameId"] = "4294967296000000001"
                    assert plan(environment=elite_env)[1]["STEAM_COMPAT_DATA_PATH"] == str(compat)
                    markerless = {key: value for key, value in env.items()
                                  if key not in ("SteamAppId", "SteamGameId", "STEAM_COMPAT_APP_ID")}
                    assert plan(environment=markerless)[1]["STEAM_COMPAT_DATA_PATH"] == str(compat)
                    refuses("compatdata root", "--prefix", str(alternate / "pfx"))
                elif case == "store":
                    for words in ((), ("--launcher",)):
                        output = dry_run(*words)
                        command, _, _ = plan(*words)
                        start = command.index("runinprefix")
                        expected_exe = script.parent / "ed-up-launcher.exe"
                        assert command[start:start + 6] == ["runinprefix", str(expected_exe), "--store", "steam",
                                                          "--dir", "Q:\\steamapps\\common\\Custom title\\Products\\elite-dangerous-odyssey-64"], command
                        assert shlex.join(command) in output
                else:
                    flat_id = "com.valvesoftware.Steam"
                    installation = home / ".local/share/flatpak"
                    app = installation / "app" / flat_id
                    deployment = app / "x86_64/stable/fixture-commit"
                    (deployment / "files").mkdir(parents=True)
                    (app / "x86_64/stable/active").symlink_to("fixture-commit", target_is_directory=True)
                    (app / "current").symlink_to("x86_64/stable", target_is_directory=True)
                    metadata = ("[Application]\nname=" + flat_id + "\nruntime=org.example.Platform/x86_64/1\n"
                                "[Extension com.valvesoftware.Steam.CompatibilityTool]\n"
                                "directory=share/steam/compatibilitytools.d\nsubdirectories=true\n"
                                "version=stable\nversions=stable;beta;test;\n")
                    (deployment / "metadata").write_text(metadata, encoding="utf-8")
                    platform = installation / "runtime/org.example.Platform/x86_64/1/active"
                    (platform / "files").mkdir(parents=True)
                    (platform / "metadata").write_text("[Runtime]\nname=org.example.Platform\n", encoding="utf-8")
                    extension_id = flat_id + ".CompatibilityTool.Proton-GE"
                    extension = installation / "runtime" / extension_id / "x86_64/stable/active"
                    (extension / "files").mkdir(parents=True)
                    (extension / "files/proton").write_bytes(b"fixture only")
                    (extension / "metadata").write_text("[Runtime]\nname=" + extension_id + "\n", encoding="utf-8")
                    (extension / "files/toolmanifest.vdf").write_text(
                        '\"manifest\" { \"require_tool_appid\" \"1628350\" }', encoding="utf-8")
                    recorded = Path("/app/share/steam/compatibilitytools.d/Proton-GE")
                    record(compat, recorded)
                    runtime = library / "steamapps/common/SteamLinuxRuntime_sniper"
                    runtime.mkdir()
                    (runtime / "_v2-entry-point").write_bytes(b"fixture only")
                    runtime_manifest = library / "steamapps/appmanifest_1628350.acf"
                    runtime_manifest.write_text(
                        '\"AppState\" { \"appid\" \"1628350\" \"installdir\" \"SteamLinuxRuntime_sniper\" }', encoding="utf-8")
                    if case == "flatpak":
                        stale_runtime = steam / "steamapps/common/SteamLinuxRuntime_sniper"
                        stale_runtime.mkdir(parents=True)
                        (stale_runtime / "_v2-entry-point").write_bytes(b"stale copy")
                        shutil.copyfile(runtime_manifest, steam / runtime_manifest.relative_to(library))
                        (steam / "steamapps/libraryfolders.vdf").write_text(
                            f'"libraryfolders" {{ "0" {{ "path" "{steam}" "apps" {{ }} }} '
                            f'"1" {{ "path" "{library}" "apps" {{ "1628350" "1" }} }} }}', encoding="utf-8")
                    flatpak = root / "bin/flatpak"
                    flatpak.parent.mkdir()
                    flatpak.write_bytes(b"fixture only")
                    flatpak.chmod(0o700)
                    env.update(WINEARCH="host-arch", WINEPREFIX="must-not-print-unset-value",
                               WINEDEBUG="host-debug", PROTON_VERSION="host-proton", SteamAppId="wrong-host-id")
                    if case == "flatpak-config-missing":
                        config_root.rmdir()
                        output = dry_run()
                        assert "--command=" + str(runtime / "_v2-entry-point") in plan()[0]
                        assert "/run/parent/app/share/steam/compatibilitytools.d/Proton-GE/proton" in output
                        continue
                    if case.startswith("flatpak-config"):
                        from unittest.mock import patch

                        if case == "flatpak-config-parent":
                            # GIO collapses '..' lexically, while resolve() follows
                            # the symlink first. The lexical config has an extra
                            # installation; the physical sibling is empty.
                            (root / "elsewhere/child").mkdir(parents=True)
                            (root / "config-alias").symlink_to(root / "elsewhere/child", target_is_directory=True)
                            (root / "elsewhere/flatpak-config").mkdir()
                            (config_root / "installations.d").mkdir()
                            (config_root / "installations.d/named.conf").write_text(
                                '[Installation "extra"]\nPath=' + str(root / "extra-system") + "\n", encoding="utf-8")
                            env["FLATPAK_CONFIG_DIR"] = str(root / "config-alias/../flatpak-config")
                        elif case in ("flatpak-config", "flatpak-config-link"):
                            configs = config_root / "installations.d"
                            configs.mkdir()
                            extra = root / "extra.conf"
                            extra.write_text('[Installation "extra"]\nPath=' + str(root / "extra-system") + "\n", encoding="utf-8")
                            if case == "flatpak-config":
                                extra.rename(configs / "extra.conf")
                            else:
                                (configs / "extra.conf").symlink_to(extra)
                        elif case == "flatpak-config-dangling":
                            config_root.rmdir()
                            config_root.symlink_to(root / "missing-config", target_is_directory=True)
                        elif case == "flatpak-config-relative":
                            env["FLATPAK_CONFIG_DIR"] = os.path.relpath(config_root)
                        elif case == "flatpak-config-file":
                            config_root.rmdir()
                            config_root.write_bytes(b"not a directory")
                        elif case == "flatpak-config-installations-file":
                            (config_root / "installations.d").write_bytes(b"not a directory")
                        before = snapshot()
                        if case == "flatpak-config-unreadable":
                            original_scandir = os.scandir

                            def unreadable_config(path):
                                if Path(path) == config_root:
                                    raise PermissionError("fixture access denied")
                                return original_scandir(path)

                            with patch.object(os, "scandir", unreadable_config):
                                error = refuses("Flatpak installation configuration")
                        else:
                            error = refuses("Flatpak installation configuration")
                        if case == "flatpak-config-relative":
                            assert "root must be absolute" in error, error
                        assert "--proton" in error and "host runner" in error
                        assert snapshot() == before, "refused Steam configuration wrote files"
                        # A host runner is an explicit recovery from unsupported sandbox configuration.
                        assert plan("--proton", str(proton))[0][:2] == [str(proton / "proton"), "runinprefix"]
                        continue
                    if case in ("flatpak-full", "flatpak-local-full", "flatpak-local-sub"):
                        # Flatpak prefers full extension mounts to subextensions, and local
                        # unmaintained mounts can also replace the installed runner's files.
                        base_id = flat_id + ".CompatibilityTool"
                        if case == "flatpak-full":
                            shadow = installation / "runtime" / base_id / "x86_64/stable/active/files/Proton-GE"
                        elif case == "flatpak-local-full":
                            shadow = installation / "extension" / base_id / "x86_64/stable/Proton-GE"
                        else:
                            shadow = installation / "extension" / extension_id / "x86_64/stable"
                        shadow.mkdir(parents=True)
                        if case == "flatpak-full":
                            (shadow.parents[1] / "metadata").write_text("[Runtime]\nname=" + base_id + "\n", encoding="utf-8")
                        (shadow / "proton").write_bytes(b"different shadowing runner")
                        (shadow / "toolmanifest.vdf").write_text(
                            '\"manifest\" { \"require_tool_appid\" \"999999\" }', encoding="utf-8")
                        refuses("shadow")
                        continue
                    if case in ("flatpak-usr", "flatpak-parent-usr"):
                        recorded = Path("/usr/share/Proton")
                        extension = platform
                        runner_files = platform / "files/share/Proton"
                        runner_files.mkdir(parents=True)
                        (runner_files / "proton").write_bytes(b"fixture only")
                        (runner_files / "toolmanifest.vdf").write_text(
                            '\"manifest\" { \"require_tool_appid\" \"1628350\" }', encoding="utf-8")
                        record(compat, recorded)
                        expected_payload = "/run/parent/usr/share/Proton/proton"
                    else:
                        runner_files = extension / "files"
                        expected_payload = "/run/parent/app/share/steam/compatibilitytools.d/Proton-GE/proton"
                    if case in ("flatpak-parent-app", "flatpak-parent-usr"):
                        recorded = Path("/run/parent") / recorded.relative_to("/")
                        record(compat, recorded)
                    # Model the nested namespace: the parent app/runtime is under
                    # /run/parent, not the nested runtime's /app or /usr.
                    nested = root / "runtime namespace"
                    nested_runner = nested / Path(expected_payload).relative_to("/")
                    nested_runner.parent.parent.mkdir(parents=True)
                    nested_runner.parent.symlink_to(runner_files, target_is_directory=True)
                    for words in ((), ("--launcher",)):
                        output = dry_run(*words)
                        command, resolved, details = plan(*words)
                        assert details[2] == recorded / "proton", "recorded runner details changed"
                        assert shlex.join(command) in output
                        assert command[:3] == [str(flatpak), "run", "--user"]
                        assert "--arch=x86_64" in command and "--branch=stable" in command
                        assert "--command=" + str(runtime / "_v2-entry-point") in command
                        start = command.index(flat_id)
                        assert command[start + 1:start + 6] == ["--verb=run", "--", expected_payload,
                                                               "runinprefix", str(script.parent / "ed-up-launcher.exe")]
                        payload = nested / Path(command[start + 3]).relative_to("/")
                        assert payload.read_bytes() == b"fixture only", "runner is unavailable in runtime namespace"
                        assert "--env=STEAM_COMPAT_CLIENT_INSTALL_PATH=" + str(steam) in command
                        assert "--env=STEAM_COMPAT_DATA_PATH=" + str(compat) in command
                        assert "--filesystem=" + str(library) in command
                        assert "--env=SteamAppId=" + APP_ID in command
                        assert "--env=SteamGameId=" + APP_ID in command
                        assert "--env=STEAM_COMPAT_APP_ID=" + APP_ID in command
                        assert "--env=PRESSURE_VESSEL_IMPORT_OPENXR_1_RUNTIMES=1" in command
                        assert resolved == env, "Steam sandbox environment leaked into host flatpak process"
                        for key in ("WINEARCH", "WINEPREFIX", "WINEDEBUG", "PROTON_VERSION"):
                            assert "--unset-env=" + key in command, "Steam inherited a removed host variable: " + key
                        assert "--unset-env=SteamAppId" not in command
                        assert "must-not-print-unset-value" not in output
                        assert "--env=PATH=/app/bin:/usr/bin" in command
                    installed, _, _ = plan("--managed-launcher")
                    assert "--filesystem=" + str(script.parent) in installed
                    assert "--filesystem=" + str(script.parent / "ed-up-launcher.exe") not in installed
                    assert "--env=EDUP_LINUX_INSTALLED_LAUNCHER=1" in installed
                    if case == "flatpak-usr":
                        override = installation / "overrides" / flat_id
                        override.parent.mkdir(exist_ok=True)
                        host_import = dict(env, PRESSURE_VESSEL_IMPORT_OPENXR_1_RUNTIMES="1")
                        tool_manifest = runner_files / "toolmanifest.vdf"
                        runtime_record = tool_manifest.read_bytes()
                        for record in (runtime_record, b'"manifest" { "version" "2" }'):
                            tool_manifest.write_bytes(record)
                            override.write_text("[Environment]\nPRESSURE_VESSEL_IMPORT_OPENXR_1_RUNTIMES=0\n",
                                                encoding="utf-8")
                            override_plan, _, _ = plan(environment=host_import)
                            assert "--env=PRESSURE_VESSEL_IMPORT_OPENXR_1_RUNTIMES=0" in override_plan, override_plan
                            assert "--env=PRESSURE_VESSEL_IMPORT_OPENXR_1_RUNTIMES=1" not in override_plan
                        tool_manifest.write_bytes(runtime_record)
                        override.write_text("[Environment]\nPRESSURE_VESSEL_IMPORT_OPENXR_1_RUNTIMES=0 \n",
                                            encoding="utf-8")
                        refuses("unsupported Flatpak trailing whitespace")
                        override.write_text("[Context]\nunset-environment=PRESSURE_VESSEL_IMPORT_OPENXR_1_RUNTIMES;\n",
                                            encoding="utf-8")
                        unset, _, _ = plan()
                        assert not any(word.startswith("--env=PRESSURE_VESSEL_IMPORT_OPENXR_1_RUNTIMES=") for word in unset)
                        inherited, _, _ = plan(environment=host_import)
                        assert "--unset-env=PRESSURE_VESSEL_IMPORT_OPENXR_1_RUNTIMES" in inherited, inherited
                        assert not any(word.startswith("--env=PRESSURE_VESSEL_IMPORT_OPENXR_1_RUNTIMES=")
                                       for word in inherited)
                        override.unlink()
                    if case in ("flatpak-usr", "flatpak-parent-usr", "flatpak-parent-app"):
                        (runner_files / "toolmanifest.vdf").write_text('\"manifest\" { \"version\" \"2\" }', encoding="utf-8")
                        direct = ("/app/share/steam/compatibilitytools.d/Proton-GE/proton" if case == "flatpak-parent-app"
                                  else "/usr/share/Proton/proton")
                        assert "--command=" + direct in plan()[0]
                        continue
                    (extension / "files/proton").unlink()
                    refuses("missing")
                    (extension / "files/proton").write_bytes(b"fixture only")
                    duplicate = installation / "runtime" / extension_id / "x86_64/beta/active"
                    (duplicate / "files").mkdir(parents=True)
                    (duplicate / "metadata").write_text("[Runtime]\nname=" + extension_id + "\n", encoding="utf-8")
                    (duplicate / "files/proton").write_bytes(b"fixture only")
                    refuses("ambiguous")
                    shutil.rmtree(duplicate.parents[0])
                    second = Path(env["FLATPAK_SYSTEM_DIR"]) / "app" / flat_id / "x86_64/stable/active"
                    (second / "files").mkdir(parents=True)
                    (second / "metadata").write_text(metadata, encoding="utf-8")
                    refuses("ambiguous")
                    shutil.rmtree(second.parents[3])
                    # Without a Steam runtime dependency, Proton itself is the sandbox command.
                    (extension / "files/toolmanifest.vdf").write_text('\"manifest\" { \"version\" \"2\" }', encoding="utf-8")
                    assert "--command=" + str(recorded / "proton") in plan()[0]
                    (extension / "files/toolmanifest.vdf").write_text(
                        '\"manifest\" { \"require_tool_appid\" \"1628350\" }', encoding="utf-8")
                    # The system deployment is pinned even when the app data remains in ~/.var/app.
                    system_app = Path(env["FLATPAK_SYSTEM_DIR"]) / "app" / flat_id
                    system_app.parent.mkdir(parents=True)
                    app.rename(system_app)
                    assert plan()[0][:3] == [str(flatpak), "run", "--system"]
                    system_app.rename(app)
                    platform.rename(platform.with_name("unavailable"))
                    refuses("runtime metadata is missing")
                    # An explicit host override recovers a missing Flatpak deployment without fallback guessing.
                    shutil.rmtree(app)
                    override, _, _ = plan("--proton", str(proton))
                    assert override[:2] == [str(proton / "proton"), "runinprefix"]
                    refuses("deployment is missing")
            except (AssertionError, ValueError) as exc:
                failures.append(case + ": " + str(exc))
    assert not failures, "; ".join(failures)


def self_test():
    import io
    from contextlib import redirect_stderr, redirect_stdout
    from functools import partial
    from tempfile import TemporaryDirectory
    from unittest.mock import patch

    parse = lambda *words: parse_argv(list(words))
    assert parse("--store", "epic", "--prefix", "/existing", "--wine", "/selected/wine").store == "epic"
    assert launcher_args(parse()) == [] and launcher_args(parse("--launcher")) == []
    assert launcher_args(parse("--launcher", "--", "--vr", "a b")) == ["--vr", "a b"]
    with patch.object(subprocess, "run", side_effect=[
            subprocess.CompletedProcess("zenity", 0, ""),
            subprocess.CompletedProcess("kdialog", 0, "1")]):
        assert choose_desktop_option({}, "Choose", "Store", ["Steam", "Epic"], "No dialog available") is None
    displayed = []

    def notify_fixture(command, *, check):
        if command[0] == "zenity":
            return subprocess.CompletedProcess(command, 1)
        displayed.append((command[0], command[-1]))
        return subprocess.CompletedProcess(command, 0)

    with patch.object(subprocess, "run", side_effect=notify_fixture):
        desktop_launch_error("Launcher failed")
    assert displayed == [("kdialog", "Launcher failed")]
    for invalid in (("--dry-run", "--self-test"),):
        with redirect_stderr(io.StringIO()):
            try:
                parse(*invalid)
                raise AssertionError("accepted mutually exclusive arguments")
            except SystemExit as exc:
                assert exc.code == 2

    with TemporaryDirectory() as tmp:
        # Windows TEMP may use an 8.3 alias; match build_plan()'s resolved paths.
        root = Path(tmp).resolve()
        home = root / "home"
        steam = home / ".local/share/Steam"
        other = home / "other Steam"
        script = root / "tools/install_proton.py"
        script.parent.mkdir()
        exe = script.parent / "ed-up-launcher.exe"
        exe.write_bytes(b"exe")
        proton = steam / "steamapps/common/Proton's $() Experimental"
        if os.name == "nt":
            proton = Path("//?/" + proton.resolve().as_posix())
        (proton / "files/share/default_pfx").mkdir(parents=True)
        (proton / "proton").write_bytes(b"script")
        (proton / "toolmanifest.vdf").write_text(
            '"manifest" { "require_tool_appid" "4183110" }', encoding="utf-8")
        runtime = steam / "steamapps/common/SteamLinuxRuntime_4"
        runtime.mkdir(parents=True)
        (runtime / "_v2-entry-point").write_bytes(b"script")
        (steam / "steamapps/appmanifest_4183110.acf").write_text(
            '"AppState" { "appid" "4183110" "installdir" "SteamLinuxRuntime_4" "StateFlags" "4" }',
            encoding="utf-8")
        game_root = steam / "steamapps/common/Elite's $() Dangerous"
        game = game_root / PRODUCT
        game.mkdir(parents=True)
        (game / "EliteDangerous64.exe").write_bytes(b"game")
        (steam / "steamapps/appmanifest_359320.acf").write_text(
            '"AppState" { "appid" "359320" "installdir" "Elite\'s $() Dangerous" }', encoding="utf-8")
        (steam / "steamapps/libraryfolders.vdf").write_text(
            '"libraryfolders" { "0" { "path" "' + str(steam) + '" "apps" { "359320" "1" } } }',
            encoding="utf-8")
        compat = steam / "steamapps/compatdata/359320"
        (compat / "pfx/drive_c").mkdir(parents=True)
        record_lines = ["11.0-100", str(proton / "files/share/fonts"),
                        str(proton / "files/lib"), str(steam), "0", "0", "0",
                        str(proton / "files/share/default_pfx")]
        (compat / "config_info").write_text(
            "\n".join(path.replace("\\", "/") for path in record_lines) + "\n", encoding="utf-8")
        dos = compat / "pfx/dosdevices"
        dos.mkdir()
        if os.name != "nt":
            (dos / "z:").symlink_to("/", target_is_directory=True)
            (dos / "s:").symlink_to(steam, target_is_directory=True)
        else:
            # Build gate on Windows has no POSIX symlink privilege. Mock the
            # mapping at the function seam; the parser/runner tests still run.
            original_windows_path = globals()["windows_path"]
            globals()["windows_path"] = lambda path, _compat: "S:\\" + "\\".join(path.relative_to(steam).parts)
        env = {"WINEPREFIX": "/wrong", "WINESERVER": "/wrong/server", "PROTON_VERSION": "old",
               "STEAM_DIR": str(steam), "PATH": "/mock"}
        args = parse("--dry-run")
        before = set(root.rglob("*"))
        buf = io.StringIO()
        calls = []

        def launch(command, **kwargs):
            calls.append((command, kwargs))
            return subprocess.CompletedProcess(command, 23)

        try:
            with redirect_stdout(buf):
                assert run(args, script=script, home=home, environ=env, launch=launch,
                           platform="linux", geteuid=lambda: 1000) == 0
            assert not calls and set(root.rglob("*")) == before
            command, process_env, details = build_plan(args, script=script, home=home, environ=env)
            assert command[:3] == [str(runtime / "_v2-entry-point"), "--verb=run", "--"]
            assert command[3:9] == [str(proton / "proton"), "runinprefix", str(exe), "--store", "steam", "--dir"]
            assert "waitforexitandrun" not in command
            assert command[-2] == "--dir" and "--install" not in command
            assert str(game) in buf.getvalue() and shlex.join(command) in buf.getvalue()
            assert "WINEPREFIX" not in process_env and "WINESERVER" not in process_env
            assert "PROTON_VERSION" not in process_env and process_env["SteamAppId"] == APP_ID
            assert process_env["STEAM_COMPAT_DATA_PATH"] == str(compat)
            assert process_env.get("PRESSURE_VESSEL_IMPORT_OPENXR_1_RUNTIMES") == "1"
            assert "PRESSURE_VESSEL_IMPORT_OPENXR_1_RUNTIMES=1" in buf.getvalue()
            opted_out = dict(env, PRESSURE_VESSEL_IMPORT_OPENXR_1_RUNTIMES="0")
            _, opted_out_env, _ = build_plan(args, script=script, home=home, environ=opted_out)
            assert opted_out_env["PRESSURE_VESSEL_IMPORT_OPENXR_1_RUNTIMES"] == "0"
            inconsistent = list(record_lines)
            inconsistent[1] = str(other / "files/share/fonts")
            (compat / "config_info").write_text(
                "\n".join(path.replace("\\", "/") for path in inconsistent) + "\n", encoding="utf-8")
            try:
                recorded_proton(compat)
                raise AssertionError("inconsistent Proton record accepted")
            except ValueError as exc:
                assert "inconsistent" in str(exc)
            arm64_record = list(record_lines)
            arm64_record[7] = str(proton / "files/share/default_pfx_arm64")
            (compat / "config_info").write_text(
                "\n".join(path.replace("\\", "/") for path in arm64_record) + "\n", encoding="utf-8")
            assert recorded_proton(compat) == proton
            proton9_record = ["9.0-203", str(proton / "files/share/fonts"),
                              str(proton / "files/lib"), str(proton / "files/lib64"),
                              str(steam), "1793056620.0", "1793056626.0", "1516738214.0",
                              str(proton / "files/share/default_pfx")]
            (compat / "config_info").write_text(
                "\n".join(path.replace("\\", "/") for path in proton9_record) + "\n", encoding="utf-8")
            assert recorded_proton(compat) == proton
            (compat / "config_info").write_text(
                "\n".join(path.replace("\\", "/") for path in record_lines) + "\n", encoding="utf-8")
            assert run(parse(), script=script, home=home, environ=env,
                       launch=launch, platform="linux", geteuid=lambda: 1000) == 23
            assert calls[-1][0][-2] == "--dir" and str(exe) in calls[-1][0]
            if os.name != "nt":
                original_game = game.with_name("original-product")
                game.rename(original_game)
                outside = root / "outside product"
                outside.mkdir()
                game.symlink_to(outside, target_is_directory=True)
                try:
                    find_game(parse(), [steam])
                    raise AssertionError("default game symlink escape accepted")
                except ValueError as exc:
                    assert "escapes Steam install" in str(exc)
                game.unlink()
                original_game.rename(game)
                entry = runtime / "_v2-entry-point"
                entry.unlink()
                outside_entry = root / "outside runtime"
                outside_entry.write_bytes(b"script")
                entry.symlink_to(outside_entry)
                try:
                    runtime_path(proton / "proton", [steam])
                    raise AssertionError("runtime entry symlink escape accepted")
                except ValueError as exc:
                    assert "runtime entry escapes" in str(exc)
                entry.unlink()
                entry.write_bytes(b"script")
            second_runtime = other / "steamapps/common/SteamLinuxRuntime_4"
            second_runtime.mkdir(parents=True)
            second_entry = second_runtime / "_v2-entry-point"
            second_entry.write_bytes(b"script")
            (other / "steamapps/appmanifest_4183110.acf").write_text(
                '"AppState" { "appid" "4183110" "installdir" "SteamLinuxRuntime_4" "StateFlags" "6" }',
                encoding="utf-8")
            library_folders = steam / "steamapps/libraryfolders.vdf"
            original_folders = library_folders.read_bytes()
            game_app = '"apps" { "359320" "1" }'
            runtime_app = '"apps" { "4183110" "1" }'
            runtime_entry = runtime / "_v2-entry-point"
            conflict_header = "Multiple copies of Steam runtime app 4183110 found:"
            conflict_paths = sorted((str(runtime_entry), str(second_entry)))

            def write_libraries(*libraries):
                entries = [f'"{index}" {{ "path" "{path.as_posix()}" {apps} }}'
                           for index, (path, apps) in enumerate(libraries)]
                library_folders.write_text('"libraryfolders" { ' + " ".join(entries) + " }", encoding="utf-8")

            for primary_apps, secondary_apps, expected in (
                (game_app, runtime_app, second_entry),
                (game_app, '"apps" { }', None),
                (runtime_app, runtime_app, None),
            ):
                write_libraries((steam, primary_apps), (other, secondary_apps))
                if expected is not None:
                    command, _, _ = build_plan(args, script=script, home=home, environ=env)
                    assert command[0] == str(expected), command
                    continue
                try:
                    runtime_path(proton / "proton", [steam])
                    raise AssertionError("ambiguous runtime accepted")
                except ValueError as exc:
                    header, *paths = str(exc).splitlines()
                    assert header == conflict_header, str(exc)
                    assert sorted(path.strip() for path in paths) == conflict_paths, str(exc)

            write_libraries((steam, ""), (other, runtime_app))
            second_entry.unlink()
            command, _, _ = build_plan(args, script=script, home=home, environ=env)
            assert command[0] == str(runtime_entry), command
            second_entry.write_bytes(b"script")

            write_libraries((steam, ""), (other, ""), (other, runtime_app))
            assert runtime_path(proton / "proton", [steam]) == second_entry

            third = home / "third Steam library"
            third_apps = third / "steamapps"
            third_apps.mkdir(parents=True)
            shutil.copyfile(other / "steamapps/appmanifest_4183110.acf", third_apps / "appmanifest_4183110.acf")
            if os.name != "nt":
                # Library records are distinct, but both resolve to one entry point.
                (third_apps / "common").symlink_to(second_runtime.parent, target_is_directory=True)
                write_libraries((steam, ""), (other, runtime_app), (third, runtime_app))
                assert runtime_path(proton / "proton", [steam]) == second_entry
                (third_apps / "common").unlink()
            third_entry = third_apps / "common/SteamLinuxRuntime_4/_v2-entry-point"
            third_entry.parent.mkdir(parents=True)
            third_entry.write_bytes(b"script")
            write_libraries((steam, runtime_app), (other, runtime_app), (third, ""))
            stderr = io.StringIO()
            fixture_run = partial(run, script=script, home=home, environ=env, launch=launch,
                                  platform="linux", geteuid=lambda: 1000)
            with patch.dict(globals(), {"run": fixture_run}), redirect_stderr(stderr):
                assert main(["--dry-run"]) == 2
            header, *paths = stderr.getvalue().splitlines()
            assert header == "EDVR: " + conflict_header, stderr.getvalue()
            assert sorted(path.strip() for path in paths) == conflict_paths, stderr.getvalue()
            library_folders.write_bytes(original_folders)
            try:
                run(parse(), script=script, home=home, environ=env,
                    launch=launch, platform="linux", geteuid=lambda: 0)
                raise AssertionError("root accepted")
            except ValueError as exc:
                assert "sudo" in str(exc)
            assert len(calls) == 1
            launcher_self_test(parse, root, script, home, env, launch, calls)
            (compat / "config_info").unlink()
            try:
                build_plan(args, script=script, home=home, environ=env)
                raise AssertionError("missing record accepted")
            except ValueError as exc:
                assert "--proton" in str(exc)
            assert build_plan(parse("--proton", str(proton), "--dry-run"), script=script,
                              home=home, environ=env)[0][3] == str(proton / "proton")
            (compat / "pfx/drive_c").rmdir()
            try:
                build_plan(parse("--proton", str(proton), "--dry-run"), script=script,
                           home=home, environ=env)
                raise AssertionError("missing prefix accepted")
            except ValueError as exc:
                assert "launch Elite once" in str(exc)
            (compat / "pfx/drive_c").mkdir()
            (proton / "toolmanifest.vdf").write_text(
                '"manifest" { "require_tool_appid" "999999" }', encoding="utf-8")
            try:
                build_plan(parse("--proton", str(proton), "--dry-run"), script=script,
                           home=home, environ=env)
                raise AssertionError("missing runtime accepted")
            except ValueError as exc:
                assert str(exc) == "Proton requires Steam runtime app 999999; install it through Steam", str(exc)
            (proton / "toolmanifest.vdf").unlink()
            try:
                build_plan(parse("--proton", str(proton), "--dry-run"), script=script,
                           home=home, environ=env)
                raise AssertionError("missing toolmanifest accepted")
            except ValueError as exc:
                assert "toolmanifest.vdf" in str(exc)
            (proton / "toolmanifest.vdf").write_text('"manifest" { "version" "2" }', encoding="utf-8")
            assert build_plan(parse("--proton", str(proton), "--dry-run"), script=script,
                              home=home, environ=env)[0][0] == str(proton / "proton")
            second = other / "steamapps/common/Elite Dangerous" / PRODUCT
            second.mkdir(parents=True)
            (second / "EliteDangerous64.exe").write_bytes(b"game")
            (other / "steamapps/appmanifest_359320.acf").write_text(
                '"AppState" { "appid" "359320" "installdir" "Elite Dangerous" }', encoding="utf-8")
            write_libraries((steam, game_app), (other, ""))
            (second / "EliteDangerous64.exe").unlink()
            assert find_game(parse(), [steam])[3] == game  # stale second manifest is skipped
            (second / "EliteDangerous64.exe").write_bytes(b"game")
            try:
                find_game(parse(), [steam])
                raise AssertionError("ambiguous libraries accepted")
            except ValueError as exc:
                assert "multiple" in str(exc)
            assert find_game(parse("--game-dir", str(game)), [steam])[3] == game
            assert find_game(parse("--game-dir", str(second)), [steam])[3] == second
            try:
                safe_leaf("../escape", "test")
                raise AssertionError("unsafe leaf accepted")
            except ValueError:
                pass
            try:
                vdf(root / "missing.vdf")
                raise AssertionError("missing VDF accepted")
            except ValueError:
                pass
        finally:
            if os.name == "nt":
                globals()["windows_path"] = original_windows_path
    epic_plan_self_test()
    auto_selection_self_test()
    epic_self_test()
    preview_self_test()
    steam_context_self_test()
    nvidia_prime_self_test()
    print("install_proton: self-test passed")


def nvidia_prime_self_test():
    """Verify hybrid NVIDIA PRIME render offload detection, opt-out, user
    overrides, and propagation across native and Flatpak Steam/Epic routes."""
    import io
    import json
    from contextlib import redirect_stderr, redirect_stdout
    from tempfile import TemporaryDirectory

    parse = lambda *words: parse_argv(list(words))
    expected_prime = dict(PRIME_OFFLOAD_ENV)

    def make_pci(root, name, devices):
        pci = root / name
        pci.mkdir()
        for dev_name, pci_class, vendor, driver, use_symlink in devices:
            dev = pci / dev_name
            dev.mkdir()
            (dev / "class").write_text(pci_class + "\n", encoding="ascii")
            (dev / "vendor").write_text(vendor + "\n", encoding="ascii")
            if driver is not None:
                if use_symlink:
                    (dev / "driver").symlink_to("../../../../bus/pci/drivers/" + driver)
                else:
                    (dev / "uevent").write_text("DRIVER=" + driver + "\n", encoding="ascii")
        return pci

    with TemporaryDirectory() as tmp:
        root = Path(tmp).resolve()
        assert nvidia_prime_offload_env({}, pci_root=None) == {}
        assert nvidia_prime_offload_env({}, pci_root=root / "absent") == {}
        # Single-vendor and non-NVIDIA systems never enable NVIDIA PRIME offload.
        assert nvidia_prime_offload_env({}, pci_root=make_pci(root, "intel-only", [
            ("gpu0", "0x030000", "0x8086", "i915", False)])) == {}
        assert nvidia_prime_offload_env({}, pci_root=make_pci(root, "amd-only", [
            ("gpu0", "0x038000", "0x1002", "amdgpu", False)])) == {}
        assert nvidia_prime_offload_env({}, pci_root=make_pci(root, "nvidia-only", [
            ("gpu0", "0x030000", "0x10de", "nvidia", False)])) == {}
        assert nvidia_prime_offload_env({}, pci_root=make_pci(root, "dual-nvidia", [
            ("gpu0", "0x030000", "0x10de", "nvidia", False),
            ("gpu1", "0x030200", "0x10de", "nvidia", False)])) == {}
        assert nvidia_prime_offload_env({}, pci_root=make_pci(root, "intel-amd", [
            ("gpu0", "0x030000", "0x8086", "i915", False),
            ("gpu1", "0x030000", "0x1002", "amdgpu", False)])) == {}
        # Non-display NVIDIA functions (audio, USB) do not count as a GPU.
        assert nvidia_prime_offload_env({}, pci_root=make_pci(root, "nvidia-audio", [
            ("gpu0", "0x030000", "0x8086", "i915", False),
            ("audio0", "0x040300", "0x10de", "nvidia", False),
            ("usb0", "0x0c0330", "0x10de", "nvidia", False)])) == {}
        # Hybrid NVIDIA without the nvidia driver bound must stay off so GLX is not broken.
        unbound_pci = make_pci(root, "hybrid-unbound", [
            ("gpu0", "0x030000", "0x8086", "i915", False),
            ("gpu1", "0x030200", "0x10de", None, False)])
        assert nvidia_prime_offload_env({}, pci_root=unbound_pci) == {}
        nouveau_pci = make_pci(root, "hybrid-nouveau", [
            ("gpu0", "0x030000", "0x8086", "i915", False),
            ("gpu1", "0x030200", "0x10de", "nouveau", False)])
        assert nvidia_prime_offload_env({}, pci_root=nouveau_pci) == {}
        vfio_pci = make_pci(root, "hybrid-vfio", [
            ("gpu0", "0x030000", "0x8086", "i915", False),
            ("gpu1", "0x030200", "0x10de", "vfio-pci", False)])
        assert nvidia_prime_offload_env({}, pci_root=vfio_pci) == {}
        # Hybrid Intel+NVIDIA and AMD+NVIDIA with the nvidia driver bound enable offload.
        hybrid_intel = make_pci(root, "hybrid-intel-nvidia", [
            ("gpu0", "0x030000", "0x8086", "i915", False),
            ("gpu1", "0x030200", "0x10de", "nvidia", False)])
        hybrid_amd = make_pci(root, "hybrid-amd-nvidia", [
            ("gpu0", "0x038000", "0x1002", "amdgpu", False),
            ("gpu1", "0x030000", "0x10de", "nvidia", False)])
        assert nvidia_prime_offload_env({}, pci_root=hybrid_intel) == expected_prime
        assert nvidia_prime_offload_env({}, pci_root=hybrid_amd) == expected_prime
        # Respect player overrides and ED_UP_NO_PRIME opt-out.
        for override in (
            {"__NV_PRIME_RENDER_OFFLOAD": "1"},
            {"__NV_PRIME_RENDER_OFFLOAD": "0"},
            {"__GLX_VENDOR_LIBRARY_NAME": "mesa"},
            {"__VK_LAYER_NV_optimus": "NVIDIA_only"},
            {"DXVK_FILTER_DEVICE_NAME": "NVIDIA"},
            {"ED_UP_NO_PRIME": "1"},
            {"ED_UP_NO_PRIME": "true"},
            {"ED_UP_NO_PRIME": "YES"},
        ):
            assert nvidia_prime_offload_env(override, pci_root=hybrid_intel) == {}, override
        for enabled in ("", "0", "false", "no", "off", " 0 "):
            assert nvidia_prime_offload_env({"ED_UP_NO_PRIME": enabled}, pci_root=hybrid_intel) == expected_prime
        if os.name != "nt":
            sym_nvidia = make_pci(root, "sym-nvidia", [
                ("gpu0", "0x030000", "0x8086", "i915", True),
                ("gpu1", "0x030200", "0x10de", "nvidia", True)])
            assert nvidia_prime_offload_env({}, pci_root=sym_nvidia) == expected_prime
            sym_nouveau = make_pci(root, "sym-nouveau", [
                ("gpu0", "0x030000", "0x8086", "i915", True),
                ("gpu1", "0x030200", "0x10de", "nouveau", True)])
            # driver symlink takes precedence over any uevent text.
            (sym_nouveau / "gpu1/uevent").write_text("DRIVER=nvidia\n", encoding="ascii")
            assert nvidia_prime_offload_env({}, pci_root=sym_nouveau) == {}
            sym_vfio = make_pci(root, "sym-vfio", [
                ("gpu0", "0x030000", "0x8086", "i915", True),
                ("gpu1", "0x030200", "0x10de", "vfio-pci", True)])
            assert nvidia_prime_offload_env({}, pci_root=sym_vfio) == {}

        # Native Steam and native Epic plans + run() on all hosts.
        home = root / "home"
        script = root / "tools/install_proton.py"
        script.parent.mkdir()
        (script.parent / "ed-up-launcher.exe").write_bytes(b"launcher")
        steam = home / ".local/share/Steam"
        steam_apps = steam / "steamapps"
        steam_game = steam_apps / "common/Elite Dangerous" / PRODUCT
        steam_game.mkdir(parents=True)
        (steam_game / "EliteDangerous64.exe").write_bytes(b"game")
        (steam_apps / "appmanifest_359320.acf").write_text(
            '"AppState" { "appid" "359320" "installdir" "Elite Dangerous" }', encoding="utf-8")
        (steam_apps / "libraryfolders.vdf").write_text('"libraryfolders" { }', encoding="utf-8")
        compat = steam_apps / "compatdata/359320"
        (compat / "pfx/drive_c").mkdir(parents=True)
        (compat / "pfx/dosdevices").mkdir()
        proton_dir = steam_apps / "common/Proton - Experimental"
        if os.name == "nt":
            proton_dir = Path("//?/" + proton_dir.resolve().as_posix())
        proton_dir.mkdir(parents=True)
        (proton_dir / "proton").write_bytes(b"proton")
        (proton_dir / "toolmanifest.vdf").write_text('"manifest" { "version" "2" }', encoding="utf-8")
        record_lines = ("11.0-1", str(proton_dir / "files/share/fonts"), str(proton_dir / "files/lib"),
                        str(steam), "0", "0", "0", str(proton_dir / "files/share/default_pfx"))
        (compat / "config_info").write_text(
            "\n".join(line.replace("\\", "/") for line in record_lines) + "\n", encoding="utf-8")
        epic_install = home / "Games/Elite Epic"
        epic_game = epic_install / PRODUCT
        epic_game.mkdir(parents=True)
        (epic_game / "EliteDangerous64.exe").write_bytes(b"game")
        epic_prefix = home / "prefixes/epic"
        (epic_prefix / "drive_c").mkdir(parents=True)
        (epic_prefix / "dosdevices").mkdir()
        for reg in ("system.reg", "user.reg"):
            (epic_prefix / reg).write_bytes(b"reg")
        wine = home / "runners/wine"
        wine.parent.mkdir(parents=True)
        wine.write_bytes(b"wine")
        wine.chmod(0o755)
        if os.name != "nt":
            (compat / "pfx/dosdevices/z:").symlink_to("/", target_is_directory=True)
            (epic_prefix / "dosdevices/z:").symlink_to("/", target_is_directory=True)
        base_env = {"HOME": str(home), "PATH": str(root / "nobin")}
        orig_win = globals()["windows_path"]
        orig_pfx = globals()["prefix_windows_path"]
        if os.name == "nt":
            globals()["windows_path"] = lambda p, _c: "Z:\\" + str(p)
            globals()["prefix_windows_path"] = lambda p, _c: "Z:\\" + str(p)
        try:
            _, steam_env, _ = build_plan(parse("--store", "steam"), script=script, home=home,
                                         environ=base_env, pci_root=hybrid_intel)
            assert steam_env["__NV_PRIME_RENDER_OFFLOAD"] == "1"
            assert steam_env["__GLX_VENDOR_LIBRARY_NAME"] == "nvidia"
            for suppressed_env in (
                dict(base_env, ED_UP_NO_PRIME="1"),
                dict(base_env, __NV_PRIME_RENDER_OFFLOAD="0"),
                dict(base_env, DXVK_FILTER_DEVICE_NAME="Intel"),
            ):
                _, res_env, _ = build_plan(parse("--store", "steam"), script=script, home=home,
                                           environ=suppressed_env, pci_root=hybrid_intel)
                assert res_env.get("__NV_PRIME_RENDER_OFFLOAD") == suppressed_env.get("__NV_PRIME_RENDER_OFFLOAD")
                assert res_env.get("__GLX_VENDOR_LIBRARY_NAME") == suppressed_env.get("__GLX_VENDOR_LIBRARY_NAME")
            _, nouv_env, _ = build_plan(parse("--store", "steam"), script=script, home=home,
                                        environ=base_env, pci_root=nouveau_pci)
            assert "__NV_PRIME_RENDER_OFFLOAD" not in nouv_env and "__GLX_VENDOR_LIBRARY_NAME" not in nouv_env

            # --dry-run and real run() notices + non-Linux guard + no writes on --dry-run.
            before = set(root.rglob("*"))
            out, err = io.StringIO(), io.StringIO()
            with redirect_stdout(out), redirect_stderr(err):
                assert run(parse("--store", "steam", "--dry-run"), script=script, home=home,
                           environ=base_env, platform="linux", geteuid=lambda: 1000, pci_root=hybrid_intel) == 0
            assert set(root.rglob("*")) == before, "PRIME dry-run wrote files"
            assert "__NV_PRIME_RENDER_OFFLOAD=1" in out.getvalue()
            assert "__GLX_VENDOR_LIBRARY_NAME=nvidia" in out.getvalue()
            assert "note: " + PRIME_OFFLOAD_NOTICE in out.getvalue()
            assert err.getvalue() == ""
            win_out = io.StringIO()
            with redirect_stdout(win_out):
                assert run(parse("--store", "steam", "--dry-run"), script=script, home=home,
                           environ=base_env, platform="win32", geteuid=lambda: 1000, pci_root=hybrid_intel) == 0
            assert "__NV_PRIME_RENDER_OFFLOAD" not in win_out.getvalue() and "note:" not in win_out.getvalue()
            launched = []

            def fake_launch(command, *, env, check):
                launched.append((command, env))
                return subprocess.CompletedProcess(command, 0)

            err = io.StringIO()
            with redirect_stderr(err):
                assert run(parse("--store", "steam"), script=script, home=home, environ=base_env,
                           launch=fake_launch, platform="linux", geteuid=lambda: 1000, pci_root=hybrid_intel) == 0
            assert "EDVR: " + PRIME_OFFLOAD_NOTICE in err.getvalue()
            assert launched[-1][1]["__NV_PRIME_RENDER_OFFLOAD"] == "1"
            assert launched[-1][1]["__GLX_VENDOR_LIBRARY_NAME"] == "nvidia"
            err = io.StringIO()
            with redirect_stderr(err):
                assert run(parse("--store", "steam"), script=script, home=home,
                           environ=dict(base_env, ED_UP_NO_PRIME="1"),
                           launch=fake_launch, platform="linux", geteuid=lambda: 1000, pci_root=hybrid_intel) == 0
            assert err.getvalue() == ""
            assert "__NV_PRIME_RENDER_OFFLOAD" not in launched[-1][1]

            # Native Epic route propagates PRIME offload and honors ED_UP_NO_PRIME.
            epic_args = ("--store", "epic", "--game-dir", str(epic_game),
                         "--prefix", str(epic_prefix), "--wine", str(wine))
            _, epic_env, _ = build_plan(parse(*epic_args), script=script, home=home,
                                        environ=base_env, pci_root=hybrid_intel)
            assert epic_env["__NV_PRIME_RENDER_OFFLOAD"] == "1"
            assert epic_env["__GLX_VENDOR_LIBRARY_NAME"] == "nvidia"
            epic_out = io.StringIO()
            with redirect_stdout(epic_out):
                assert run(parse(*epic_args, "--dry-run"), script=script, home=home, environ=base_env,
                           platform="linux", geteuid=lambda: 1000, pci_root=hybrid_intel) == 0
            assert "__NV_PRIME_RENDER_OFFLOAD=1" in epic_out.getvalue()
            assert "note: " + PRIME_OFFLOAD_NOTICE in epic_out.getvalue()
            _, epic_optout, _ = build_plan(parse(*epic_args), script=script, home=home,
                                           environ=dict(base_env, ED_UP_NO_PRIME="1"), pci_root=hybrid_intel)
            assert "__NV_PRIME_RENDER_OFFLOAD" not in epic_optout
        finally:
            globals()["windows_path"] = orig_win
            globals()["prefix_windows_path"] = orig_pfx

        # Flatpak Steam and Flatpak Epic routes + Flatpak overrides (Linux).
        if os.name == "nt":
            return
        flatpak_bin = root / "bin/flatpak"
        flatpak_bin.parent.mkdir()
        flatpak_bin.write_bytes(b"fixture")
        flatpak_bin.chmod(0o700)
        fp_install = home / ".local/share/flatpak"
        fp_env = {"HOME": str(home), "PATH": str(flatpak_bin.parent),
                  "FLATPAK_USER_DIR": str(fp_install), "FLATPAK_SYSTEM_DIR": str(root / "sys-flatpak"),
                  "FLATPAK_CONFIG_DIR": str(root / "fp-config")}
        # Flatpak Steam deployment
        steam_id = "com.valvesoftware.Steam"
        fp_steam = home / ".var/app" / steam_id / ".local/share/Steam"
        fp_steam_apps = fp_steam / "steamapps"
        fp_game = fp_steam_apps / "common/Elite Dangerous" / PRODUCT
        fp_game.mkdir(parents=True)
        (fp_game / "EliteDangerous64.exe").write_bytes(b"game")
        (fp_steam_apps / "appmanifest_359320.acf").write_text(
            '"AppState" { "appid" "359320" "installdir" "Elite Dangerous" }', encoding="utf-8")
        (fp_steam_apps / "libraryfolders.vdf").write_text('"libraryfolders" { }', encoding="utf-8")
        fp_compat = fp_steam_apps / "compatdata/359320"
        (fp_compat / "pfx/drive_c").mkdir(parents=True)
        (fp_compat / "pfx/dosdevices").mkdir()
        (fp_compat / "pfx/dosdevices/z:").symlink_to("/", target_is_directory=True)
        fp_proton = fp_steam_apps / "common/Proton - Experimental"
        fp_proton.mkdir(parents=True)
        (fp_proton / "proton").write_bytes(b"proton")
        (fp_proton / "toolmanifest.vdf").write_text('"manifest" { "version" "2" }', encoding="utf-8")
        (fp_compat / "config_info").write_text(
            "\n".join(("11.0-1", str(fp_proton / "files/share/fonts"), str(fp_proton / "files/lib"),
                       str(fp_steam), "0", "0", "0", str(fp_proton / "files/share/default_pfx"))) + "\n",
            encoding="utf-8")
        steam_app = fp_install / "app" / steam_id / "x86_64/stable/commit1"
        (steam_app / "files").mkdir(parents=True)
        (steam_app / "metadata").write_text("[Application]\nname=" + steam_id + "\n", encoding="utf-8")
        (fp_install / "app" / steam_id / "x86_64/stable/active").symlink_to("commit1", target_is_directory=True)
        (fp_install / "app" / steam_id / "current").symlink_to("x86_64/stable", target_is_directory=True)
        fp_steam_args = ("--store", "steam", "--steam-dir", str(fp_steam))
        cmd, host_env, _ = build_plan(parse(*fp_steam_args), script=script, home=home,
                                      environ=fp_env, pci_root=hybrid_intel)
        assert "--env=__NV_PRIME_RENDER_OFFLOAD=1" in cmd, cmd
        assert "--env=__GLX_VENDOR_LIBRARY_NAME=nvidia" in cmd, cmd
        assert host_env == fp_env, "PRIME vars leaked into host flatpak process"
        fp_out = io.StringIO()
        with redirect_stdout(fp_out):
            assert run(parse(*fp_steam_args, "--dry-run"), script=script, home=home,
                       environ=fp_env, platform="linux", geteuid=lambda: 1000, pci_root=hybrid_intel) == 0
        assert "note: " + PRIME_OFFLOAD_NOTICE in fp_out.getvalue()
        # Host ED_UP_NO_PRIME=1 or player PRIME env suppresses Flatpak Steam PRIME injection.
        for host_override in (
            dict(fp_env, ED_UP_NO_PRIME="1"),
            dict(fp_env, __NV_PRIME_RENDER_OFFLOAD="1", __GLX_VENDOR_LIBRARY_NAME="nvidia"),
            dict(fp_env, DXVK_FILTER_DEVICE_NAME="NVIDIA"),
        ):
            optout_cmd, _, _ = build_plan(parse(*fp_steam_args), script=script, home=home,
                                          environ=host_override, pci_root=hybrid_intel)
            assert not any(w.startswith("--env=__NV_PRIME_RENDER_OFFLOAD=") for w in optout_cmd), host_override
            assert not any(w.startswith("--env=__GLX_VENDOR_LIBRARY_NAME=") for w in optout_cmd), host_override
        # Flatpak overrides suppress auto-PRIME; per-app ED_UP_NO_PRIME=0 re-enables it.
        overrides = fp_install / "overrides"
        overrides.mkdir()
        steam_override = overrides / steam_id
        for text in (
            "[Environment]\n__NV_PRIME_RENDER_OFFLOAD=0\n",
            "[Environment]\nDXVK_FILTER_DEVICE_NAME=Intel\n",
            "[Environment]\nED_UP_NO_PRIME=1\n",
            "[Context]\nunset-environment=__NV_PRIME_RENDER_OFFLOAD;\n",
        ):
            steam_override.write_text(text, encoding="utf-8")
            ov_cmd, _, _ = build_plan(parse(*fp_steam_args), script=script, home=home,
                                      environ=fp_env, pci_root=hybrid_intel)
            assert not any(w.startswith("--env=__NV_PRIME_RENDER_OFFLOAD=") for w in ov_cmd), (text, ov_cmd)
            assert not any(w.startswith("--env=__GLX_VENDOR_LIBRARY_NAME=") for w in ov_cmd), (text, ov_cmd)
        (overrides / "global").write_text("[Environment]\nED_UP_NO_PRIME=1\n", encoding="utf-8")
        steam_override.write_text("[Environment]\nED_UP_NO_PRIME=0\n", encoding="utf-8")
        reenabled, _, _ = build_plan(parse(*fp_steam_args), script=script, home=home,
                                     environ=fp_env, pci_root=hybrid_intel)
        assert "--env=__NV_PRIME_RENDER_OFFLOAD=1" in reenabled
        assert "--env=__GLX_VENDOR_LIBRARY_NAME=nvidia" in reenabled
        (overrides / "global").unlink()
        steam_override.unlink()

        # Flatpak Epic (Heroic non-lookup /app/bin/wine AND UMU lookup)
        heroic_id = "com.heroicgameslauncher.hgl"
        heroic_cfg = home / ".var/app" / heroic_id / "config/heroic"
        (heroic_cfg / "legendaryConfig/legendary").mkdir(parents=True)
        (heroic_cfg / "legendaryConfig/legendary/installed.json").write_text(
            json.dumps({"ELITE": {"title": "Elite Dangerous", "install_path": str(epic_install)}}),
            encoding="utf-8")
        (heroic_cfg / "GamesConfig").mkdir()
        heroic_game_cfg = heroic_cfg / "GamesConfig/ELITE.json"
        heroic_game_cfg.write_text(json.dumps({"ELITE": {
            "winePrefix": str(epic_prefix),
            "wineVersion": {"bin": "/app/bin/wine", "name": "Wine", "type": "wine"},
            "disableUMU": True,
        }}), encoding="utf-8")
        heroic_deploy = fp_install / "app" / heroic_id / "current/active"
        heroic_wine = heroic_deploy / "files/bin/wine"
        heroic_wine.parent.mkdir(parents=True)
        heroic_wine.write_bytes(b"wine")
        (heroic_deploy / "metadata").write_text("[Environment]\nPATH=/app/bin:/usr/bin\n", encoding="utf-8")
        h_cmd, h_env, _ = build_plan(parse("--store", "epic"), script=script, home=home,
                                     environ=fp_env, pci_root=hybrid_intel)
        assert "--env=__NV_PRIME_RENDER_OFFLOAD=1" in h_cmd, h_cmd
        assert "--env=__GLX_VENDOR_LIBRARY_NAME=nvidia" in h_cmd, h_cmd
        assert h_env == fp_env, "Epic PRIME vars leaked into host flatpak process"
        heroic_override = overrides / heroic_id
        heroic_override.write_text("[Environment]\nED_UP_NO_PRIME=1\n", encoding="utf-8")
        h_sup, _, _ = build_plan(parse("--store", "epic"), script=script, home=home,
                                 environ=fp_env, pci_root=hybrid_intel)
        assert not any(w.startswith("--env=__NV_PRIME_RENDER_OFFLOAD=") for w in h_sup)
        heroic_override.unlink()
        # Switch Flatpak Heroic to UMU (sandbox lookup path).
        epic_compat = home / "prefixes/epic-umu"
        (epic_compat / "pfx/drive_c").mkdir(parents=True)
        (epic_compat / "pfx/dosdevices").mkdir()
        (epic_compat / "pfx/dosdevices/z:").symlink_to("/", target_is_directory=True)
        for reg in ("system.reg", "user.reg"):
            (epic_compat / "pfx" / reg).write_bytes(b"reg")
        heroic_umu = heroic_deploy / "files/bin/umu-run"
        heroic_umu.write_bytes(b"umu")
        heroic_game_cfg.write_text(json.dumps({"ELITE": {
            "winePrefix": str(epic_compat),
            "wineVersion": {"bin": str(proton_dir / "proton"), "name": "Proton", "type": "proton"},
            "disableUMU": False,
        }}), encoding="utf-8")
        u_cmd, u_env, _ = build_plan(parse("--store", "epic"), script=script, home=home,
                                     environ=fp_env, pci_root=hybrid_intel)
        assert "--env=__NV_PRIME_RENDER_OFFLOAD=1" in u_cmd, u_cmd
        assert "--env=__GLX_VENDOR_LIBRARY_NAME=nvidia" in u_cmd, u_cmd
        assert u_env == fp_env
        heroic_override.write_text("[Context]\nunset-environment=__NV_PRIME_RENDER_OFFLOAD;\n", encoding="utf-8")
        u_sup, _, _ = build_plan(parse("--store", "epic"), script=script, home=home,
                                 environ=fp_env, pci_root=hybrid_intel)
        assert not any(w.startswith("--env=__NV_PRIME_RENDER_OFFLOAD=") for w in u_sup)
        heroic_override.unlink()


def desktop_launch_error(message):
    for command in (("zenity", "--error", "--no-markup", "--title", "ED-UP Launcher", "--text", message),
                    ("kdialog", "--title", "ED-UP Launcher", "--error", message),
                    ("notify-send", "--urgency=critical", "ED-UP Launcher", message)):
        try:
            result = subprocess.run(command, check=False)
        except OSError:
            continue
        if result.returncode == 0:
            return


def main(argv=None, *, launch=None):
    args = parse_argv(argv)
    if args.self_test:
        self_test()
        return 0
    try:
        result = run(args) if launch is None else run(args, launch=launch)
    except ValueError as exc:
        print("EDVR: " + str(exc), file=sys.stderr)
        if args.desktop and not args.dry_run:
            desktop_launch_error(str(exc))
        return 2
    if result and args.desktop and not args.dry_run:
        desktop_launch_error("Wine or Proton exited with code %d. Check that Elite starts from its game library."
                             % result)
    return result


if __name__ == "__main__":
    sys.exit(main())
