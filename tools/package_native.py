#!/usr/bin/env python3
"""Build a native-only ED-UP release archive from validated build outputs.

Before anything is staged, the version stamped into each ED-UP binary being
packaged (d3d11.dll and openvr_api.dll: the FileVersion and
ProductVersion strings of their VERSIONINFO, which build.bat sets from `git
describe --tags --always --dirty`) is compared with the release version asked
for. The rule: both strings must be exactly "v<version>" -- what git prints on
a clean checkout of the tag v<version> -- or exactly "<version>". Anything
that mentions "dirty" is refused first, as a build from a tree with
uncommitted changes (the kind that has reached a field tester twice); a build
a few commits past the tag ("v0.17.0-2-g650d8a9"), "unknown" (no git), another
release's tag and a binary with no version stamp are refused as mismatches.
--dry-run makes the same check and writes nothing.

Beside the archives and split assets it writes SHA256SUMS: one "<sha256>  <name>"
line, LF-terminated, for every file a release attaches except the two manifests'
.sig files, which are made after packaging. release.yml checks it against its own list.
"""
import argparse
import hashlib
import io
import json
import os
import re
import shutil
import struct
import subprocess
import sys
import tempfile
import time
import zipfile
from pathlib import Path
from typing import NamedTuple, Optional

import sign_manifest
_reflex_bytecode_policy = sys.dont_write_bytecode
sys.dont_write_bytecode = True
try:
    import fetch_reflex
finally:
    sys.dont_write_bytecode = _reflex_bytecode_policy
from gen_installer_rc import IDR_FILE_BASE, IDR_MANIFEST, descriptor_bytes

ROOT = Path(__file__).resolve().parents[1]

# What a release carries under these archive names is stamped with EDVR's own
# version by build.bat (tools\gen_installer_rc.py writes the VERSIONINFO); the
# other files (NVIDIA's runtime, Microsoft's loader) are not ours to stamp.
STAMPED = ("d3d11.dll", "openvr/openvr_api.dll")
LINUX_EPIC_LIBRARY = "epic_library.py"
# The launcher's Linux package: the same launcher exe the Windows release publishes, run inside Elite's
# Proton prefix by tools\install_proton.py. A convenience package, not in the signed manifest.
LAUNCHER_LINUX_WRAPPER = "ed-up-launcher-linux.py"
LAUNCHER_LINUX_SH = "ed-up-launcher.sh"
LAUNCHER_LINUX_README = "README-launcher-linux.txt"
LAUNCHER_LINUX_PROTONTRICKS = "ed-up-protontricks.sh"
LAUNCHER_LINUX_BINARY = "ed-up-launcher-linux"
LAUNCHER_LINUX_DESKTOP = "ED-UP Launcher"
UNIX_EXECUTABLE = (LAUNCHER_LINUX_WRAPPER, LAUNCHER_LINUX_SH, LAUNCHER_LINUX_PROTONTRICKS, LAUNCHER_LINUX_DESKTOP)
STAMP_KEYS = ("FileVersion", "ProductVersion")

# The split assets published beside the two archives (docs\design-launcher,
# "Updates"). The core zip carries the files that change every release; DLSS and
# XeSS go in zips named by a hash of their contents, so an unchanged runtime keeps
# its asset name from release to release.
MANIFEST = sign_manifest.MANIFEST_NAME
V2_MANIFEST = sign_manifest.V2_NAME
BRIDGE = sign_manifest.BRIDGE_NAME
SUMS_NAME = "SHA256SUMS"
LAUNCHER_ASSET = "ed-up-launcher.exe"
LAUNCHER_VERSION_HEADER = ("src", "installer", "launcher_version.h")
# The licence of the code direct launch is ported from (min-ed-launcher, MIT). The launcher exe carries it
# as RCDATA 120 and prints it with --licenses; the core zip carries it as MIN-ED-LAUNCHER-LICENSE.txt.
LAUNCHER_LICENSE_FILE = ("third_party", "min_ed_launcher", "LICENSE")
LAUNCHER_LICENSE_NAME = "MIN-ED-LAUNCHER-LICENSE.txt"
LAUNCHER_LICENSE_RESOURCE = 120
# The EDHM_2DMigoto / 3Dmigoto / XXMI / PCRE2 / DirectXTK / EDHM notice (RCDATA 121)
# and full GNU GPLv3 text (RCDATA 122) carried by the launcher.
EDHM_LICENSE_FILE = ("third_party", "edhm_2dmigoto_notice", "NOTICE.txt")
EDHM_LICENSE_RESOURCE = 121
EDHM_GPL_FILE = ("third_party", "edhm_2dmigoto_notice", "LICENSE.GPL.txt")
EDHM_GPL_RESOURCE = 122
import fetch_edhm_2dmigoto
EDHM_SOURCE_ARCHIVE = fetch_edhm_2dmigoto.SOURCE_ARCHIVE_NAME
KEYS_HEADER = ("src", "installer", "update_keys.h")


class PackagedFile(NamedTuple):
    """One file of the manifest's `files`: the one place a payload file is declared."""
    id: str            # [a-z0-9_]{1,32}, the stable name the install record is keyed by
    source: str        # its path inside its zip (and an unpacked --payload folder)
    group: str         # the zip that holds it: core, dlss, xess or fsr4
    root: str          # target.root: game or openvr
    path: str          # target.path under that root
    when: Optional[dict]  # None means always; keys profile and adapter, as in the schema
    existing: str      # how a file already at the target is treated


# The profiles an install covers: both writes vr and flat, so d3d11.dll (every profile) lists both.
_VR, _FLAT, _EITHER, _NVIDIA = {"profile": ["vr"]}, {"profile": ["flat"]}, {"profile": ["vr", "flat"]}, {"adapter": "nvidia"}
_EDHM_OPT = {"option": "edhm_2dmigoto"}
# What src\installer\plan.cpp's planInstall does with each file today:
#   d3d11.dll        every profile; a foreign DLL at the target is chained to
#   openvr_api.dll   VR profiles only (flat keeps the game's own runtime); the game's original is kept
#   openxr_loader / licence   VR profiles only, replaced
#   edup.ini / edup-flat.ini  merged into the settings already there; each for its own profile. The manifest
#                    targets stay game edvr.ini / edvr-flat.ini: launchers v0.22.0-v0.22.3 refuse a settings file
#                    with any other target, and the current launcher places settings by profile, not by target.
#   nvngx_dlss.dll   only where the survey found an NVIDIA adapter; a foreign copy is left alone
#   libxess.dll and its two notices   every install; foreign copies are left alone
#   libxess_fg.dll, libxell.dll   flat profiles only (XeSS Frame Generation and Xe Low Latency); as libxess.dll
#   AMD's FSR 4 loader, upscaler and licence   every install; foreign copies are left alone. Unlike XeSS's they are
#                    REQUIRED in a release (_amd_runtime_problems): AMD's own signed DLLs, never re-signed
AMD_LOADER, AMD_UPSCALER = "amd_fidelityfx_loader_dx12.dll", "amd_fidelityfx_upscaler_dx12.dll"
AMD_LICENSE = "AMD-FIDELITYFX-LICENSE.txt"
FILES = (
    PackagedFile("graphics", "d3d11.dll", "core", "game", "d3d11.dll", _EITHER, "chain"),
    PackagedFile("runtime", "openvr/openvr_api.dll", "core", "openvr", "openvr_api.dll", _VR, "runtime"),
    PackagedFile("openxr_loader", "openvr/openxr_loader.dll", "core", "openvr", "openxr_loader.dll", _VR, "replace"),
    PackagedFile("openxr_license", "openvr/OPENXR-LOADER-LICENSE.txt", "core", "openvr",
                 "OPENXR-LOADER-LICENSE.txt", _VR, "replace"),
    PackagedFile("settings_vr", "edup.ini", "core", "game", "edvr.ini", _VR, "settings"),
    PackagedFile("settings_flat", "edup-flat.ini", "core", "game", "edvr-flat.ini", _FLAT, "settings"),
    # DittoSR is inside d3d11.dll, so these notices are manifest files, not extra
    # zip members: the launcher installs a manifest file and would otherwise
    # copy the DLL without them.
    PackagedFile("dittosr_license", "DITTOSR-LICENSE.txt", "core", "game", "DITTOSR-LICENSE.txt", _EITHER, "owned"),
    PackagedFile("dittosr_gsr_license", "DITTOSR-GSR-LICENSE.txt", "core", "game",
                 "DITTOSR-GSR-LICENSE.txt", _EITHER, "owned"),
    # The exact notice accompanies the linked graphics DLL. Back up and replace
    # a conflicting notice, as for the OpenXR loader's required notice.
    PackagedFile("reflex_license", fetch_reflex.LICENSE_NAME, "core", "game",
                 fetch_reflex.LICENSE_NAME, _EITHER, "replace"),
    PackagedFile("dlss", "nvngx_dlss.dll", "dlss", "game", "nvngx_dlss.dll", _NVIDIA, "owned"),
    PackagedFile("xess", "libxess.dll", "xess", "game", "libxess.dll", None, "owned"),
    PackagedFile("xess_license", "INTEL-XESS-LICENSE.txt", "xess", "game", "INTEL-XESS-LICENSE.txt", None, "owned"),
    PackagedFile("xess_third_party", "INTEL-XESS-THIRD-PARTY.txt", "xess", "game", "INTEL-XESS-THIRD-PARTY.txt",
                 None, "owned"),
    PackagedFile("xess_fg", "libxess_fg.dll", "xess", "game", "libxess_fg.dll", _FLAT, "owned"),
    PackagedFile("xess_ll", "libxell.dll", "xess", "game", "libxell.dll", _FLAT, "owned"),
    PackagedFile("fsr4_loader", "amd_fidelityfx_loader_dx12.dll", "fsr4", "game", "amd_fidelityfx_loader_dx12.dll", None, "owned"),
    PackagedFile("fsr4_upscaler", "amd_fidelityfx_upscaler_dx12.dll", "fsr4", "game", "amd_fidelityfx_upscaler_dx12.dll", None, "owned"),
    PackagedFile("fsr4_license", "AMD-FIDELITYFX-LICENSE.txt", "fsr4", "game", "AMD-FIDELITYFX-LICENSE.txt", None, "owned"),
    # Optional tailored 2DMigoto runtime for EDHM (schema 3 only; stripped from ed-up-manifest-v2.json
    # so v0.22.x launchers keep updating). Stored under edhm_2dmigoto/ inside the archive so a manual
    # unzip never overwrites a player's standard d3d11_edhm.dll.
    PackagedFile("edhm_2dmigoto", "edhm_2dmigoto/d3d11_edhm.dll", "edhm", "game", "d3d11_edhm.dll",
                 _EDHM_OPT, "opt_in"),
    PackagedFile("edhm_2dmigoto_license", "edhm_2dmigoto/EDHM-2DMIGOTO-LICENSE.txt", "edhm", "game",
                 "EDHM-2DMIGOTO-LICENSE.txt", _EDHM_OPT, "owned"),
    PackagedFile("edhm_2dmigoto_third_party", "edhm_2dmigoto/EDHM-2DMIGOTO-THIRD-PARTY.txt", "edhm", "game",
                 "EDHM-2DMIGOTO-THIRD-PARTY.txt", _EDHM_OPT, "owned"),
)
# Members that ship in a zip without an entry in the manifest's files: notices, and the profile
# descriptor, which the planner no longer reads (it writes its own).
_EXTRA_MEMBERS = {"core": ("edup_profile.ini", "LICENSE.txt", "DXBC-HASH-LICENSE.txt", "MINIZ-LICENSE.txt",
                           "FIDELITYFX-SDK-DX11-LICENSE.txt", "MIN-ED-LAUNCHER-LICENSE.txt"),
                  "dlss": ("NVIDIA-DLSS-LICENSE.txt",), "xess": (), "fsr4": (), "edhm": ()}


def _group_names(group):
    return tuple(f.source for f in FILES if f.group == group) + _EXTRA_MEMBERS[group]


CORE_NAMES = _group_names("core")
DLSS_NAMES = _group_names("dlss")
XESS_NAMES = _group_names("xess")
FSR4_NAMES = _group_names("fsr4")
EDHM_NAMES = _group_names("edhm")


def manifest_file_entry(file, asset, data):
    """The manifest's files[] entry for `file`, held by zip `asset`, whose bytes are `data`."""
    entry = {"id": file.id, "asset": asset, "path": file.source, "sha256": hashlib.sha256(data).hexdigest(),
             "size": len(data), "target": {"root": file.root, "path": file.path}}
    if file.when is not None:
        entry["when"] = json.loads(json.dumps(file.when))
    entry["existing"] = file.existing
    return entry
SPLIT_PATTERNS = ("ed-up-dlss-*.zip", "ed-up-xess-*.zip", "ed-up-fsr4-*.zip", "ed-up-edhm-*.zip", "ed-up-edhm-source-*.tar.gz")


def _version(value):
    if not re.fullmatch(r"[0-9]+\.[0-9]+\.[0-9]+(?:[-+][A-Za-z0-9.-]+)?", value or ""):
        raise ValueError("version must be semantic, for example 0.3.0")
    return value


def _inside(path, base):
    try:
        return os.path.commonpath([os.path.realpath(path), os.path.realpath(base)]) == os.path.realpath(base)
    except ValueError:
        return False


def _files(root, no_dlss):
    build = root / "build"
    result = [(build / "edvr_openxr_graphics.dll", "d3d11.dll"),
              (build / "edup_profile_vr.ini", "edup_profile.ini"),
              (build / "edvr_openxr_runtime.dll", "openvr/openvr_api.dll"),
              (build / "openxr_loader.dll", "openvr/openxr_loader.dll"),
              (build / "OPENXR-LOADER-LICENSE.txt", "openvr/OPENXR-LOADER-LICENSE.txt"),
              (root / "release" / "README.txt", "README.txt"),
              (root / "release" / "OPENVR.txt", "openvr/READ-ME-FIRST.txt")]
    reflex_notice = fetch_reflex.build_license(result[0][0], build)
    if reflex_notice is not None:
        result.append((reflex_notice, fetch_reflex.LICENSE_NAME))
    # --no-dlss permits builds made without the SDK. A build that holds the
    # runtime packs it either way.
    if not no_dlss or (build / "nvngx_dlss.dll").is_file():
        result.append((build / "nvngx_dlss.dll", "nvngx_dlss.dll"))
        result.append((build / "NVIDIA-DLSS-LICENSE.txt", "NVIDIA-DLSS-LICENSE.txt"))
    if (build / "libxess.dll").is_file():
        result.extend(((build / "libxess.dll", "libxess.dll"),
                       (build / "INTEL-XESS-LICENSE.txt", "INTEL-XESS-LICENSE.txt"),
                       (build / "INTEL-XESS-THIRD-PARTY.txt", "INTEL-XESS-THIRD-PARTY.txt")))
        # XeSS Frame Generation and Xe Low Latency: the same SDK's runtimes, under the same notices.
        for name in ("libxess_fg.dll", "libxell.dll"):
            if (build / name).is_file():
                result.append((build / name, name))
    # AMD's FSR 4 runtime: the loader, the upscaler it loads and AMD's licence, always. package() refuses a build that lacks
    # them (_amd_runtime_problems), so a release never ships a stub-only FSR 4 without saying so. They keep AMD's own
    # Authenticode signature: nothing here or in the artifact signing step re-signs them.
    result.extend(((build / AMD_LOADER, AMD_LOADER), (build / AMD_UPSCALER, AMD_UPSCALER),
                   (build / AMD_LICENSE, AMD_LICENSE)))
    if (build / "d3d11_edhm.dll").is_file():
        result.extend(((build / "d3d11_edhm.dll", "edhm_2dmigoto/d3d11_edhm.dll"),
                       (build / "EDHM-2DMIGOTO-LICENSE.txt", "edhm_2dmigoto/EDHM-2DMIGOTO-LICENSE.txt"),
                       (build / "EDHM-2DMIGOTO-THIRD-PARTY.txt", "edhm_2dmigoto/EDHM-2DMIGOTO-THIRD-PARTY.txt")))
    # Both settings files ship: edup.ini for VR, and edup-flat.ini for the flat
    # runtime (config.cpp reads edup-flat.ini first). Each keeps its own name.
    result.extend([(root / "edup.ini", "edup.ini"),
                   (build / "edup-flat.ini", "edup-flat.ini"),
                   (root / "LICENSE", "LICENSE.txt")])
    result.append((root / "third_party" / "dxbc_hash" / "LICENSE.TXT", "DXBC-HASH-LICENSE.txt"))
    result.append((root / "third_party" / "miniz" / "LICENSE", "MINIZ-LICENSE.txt"))
    # DittoSR is compiled into d3d11.dll on every build, so its MIT notice and
    # the Snapdragon Game Super Resolution BSD notice always travel with the
    # release. FSR's notice stays optional: that port is left out of some builds.
    result.append((root / "third_party" / "dittosr" / "LICENSE", "DITTOSR-LICENSE.txt"))
    result.append((root / "third_party" / "dittosr" / "licenses" / "LICENSE-snapdragon-gsr.txt",
                   "DITTOSR-GSR-LICENSE.txt"))
    result.append((root.joinpath(*LAUNCHER_LICENSE_FILE), LAUNCHER_LICENSE_NAME))
    # AMD's FSR3 D3D11 port (MIT). Unlike NVIDIA's runtime it ships no DLL --
    # it is statically linked into d3d11.dll -- so its presence in a build is
    # exactly this notice, which build.bat copies beside the binaries when it
    # links the port and deletes on every no-port path. MIT's notice
    # requirement applies to the release because the code is in the binary we
    # distribute (the review of 2026-09-16, F10).
    ffx_notice = build / "FIDELITYFX-SDK-DX11-LICENSE.txt"
    if ffx_notice.is_file():
        result.append((ffx_notice, "FIDELITYFX-SDK-DX11-LICENSE.txt"))
    return result


def version_stamp_problems(version, stamps):
    """Why the binaries in `stamps` cannot be packaged as release `version`:
    a list of messages, empty when they can. `stamps` is [(name, mapping)],
    the mapping holding the FileVersion and ProductVersion strings a binary's
    VERSIONINFO carries, or None for a binary that has no stamp. The rule is
    in the module docstring: exactly "v<version>" or "<version>", and "dirty"
    named for what it is before anything else."""
    accepted = ("v" + version, version)
    problems = []
    for name, stamp in stamps:
        if not stamp:
            problems.append("%s carries no version stamp (no VERSIONINFO FileVersion or "
                            "ProductVersion), so it cannot be told from any other build" % name)
            continue
        by_value = {}
        for key in STAMP_KEYS:
            value = stamp.get(key)
            by_value.setdefault(None if value is None else str(value), []).append(key)
        for value, keys in by_value.items():
            which = "/".join(keys)
            if value is None:
                problems.append("%s has no %s" % (name, which))
            elif "dirty" in value.lower():
                problems.append("%s is stamped %s (%s): built from a tree with uncommitted "
                                "changes" % (name, value, which))
            elif value not in accepted:
                problems.append("%s is stamped %s (%s), not release v%s" % (name, value, which, version))
    return problems


def _stamped_versions(path):
    """{"FileVersion": ..., "ProductVersion": ...} as the VERSIONINFO of the
    file at `path` says (a key it lacks is left out), or None when the file has
    no version resource. Read with the Windows version API; the file is not
    loaded or run."""
    if os.name != "nt":
        raise ValueError("reading a binary's version stamp requires Windows")
    import ctypes
    from ctypes import wintypes
    api = ctypes.WinDLL("version", use_last_error=True)
    api.GetFileVersionInfoSizeW.argtypes = [wintypes.LPCWSTR, ctypes.POINTER(wintypes.DWORD)]
    api.GetFileVersionInfoSizeW.restype = wintypes.DWORD
    api.GetFileVersionInfoW.argtypes = [wintypes.LPCWSTR, wintypes.DWORD, wintypes.DWORD, ctypes.c_void_p]
    api.GetFileVersionInfoW.restype = wintypes.BOOL
    api.VerQueryValueW.argtypes = [ctypes.c_void_p, wintypes.LPCWSTR,
                                   ctypes.POINTER(ctypes.c_void_p), ctypes.POINTER(wintypes.UINT)]
    api.VerQueryValueW.restype = wintypes.BOOL
    size = api.GetFileVersionInfoSizeW(str(path), None)
    if not size:
        return None
    block = ctypes.create_string_buffer(size)
    if not api.GetFileVersionInfoW(str(path), 0, size, block):
        return None
    data, length = ctypes.c_void_p(), wintypes.UINT()

    def query(sub_block):
        if api.VerQueryValueW(block, sub_block, ctypes.byref(data), ctypes.byref(length)) \
                and length.value and data.value:
            return data.value, length.value
        return None

    languages = []
    found = query("\\VarFileInfo\\Translation")
    if found:
        raw = ctypes.string_at(found[0], found[1])
        languages = ["%04x%04x" % struct.unpack_from("<HH", raw, offset)
                     for offset in range(0, len(raw) - 3, 4)]
    for language in languages or ["040904b0", "040904e4", "000004b0"]:
        stamp = {}
        for key in STAMP_KEYS:
            found = query("\\StringFileInfo\\%s\\%s" % (language, key))
            if found:
                stamp[key] = ctypes.wstring_at(found[0])
        if stamp:
            return stamp
    return {}


def _check_version_stamps(version, files):
    """Refuse (ValueError) unless every EDVR binary in `files` is stamped as
    release `version` (version_stamp_problems)."""
    stamps = [(name, _stamped_versions(source)) for source, name in files if name in STAMPED]
    problems = version_stamp_problems(version, stamps)
    if problems:
        raise ValueError(
            "these binaries are not release %s:\n  %s\n  build.bat stamps them from `git describe "
            "--tags --always --dirty`: check out the tag v%s with a clean tree, run build.bat, "
            "then package." % (version, "\n  ".join(problems), version))
    print("[edup] version stamps: %s all read v%s" % (", ".join(name for name, _ in stamps), version))


def _embedded_resource(executable, resource_id, required=True):
    """Read RCDATA with Windows datafile flags; never execute the file."""
    if os.name != "nt":
        raise ValueError("resource validation requires Windows")
    import ctypes
    from ctypes import wintypes
    kernel = ctypes.WinDLL("kernel32", use_last_error=True)
    kernel.LoadLibraryExW.argtypes = [wintypes.LPCWSTR, wintypes.HANDLE, wintypes.DWORD]
    kernel.LoadLibraryExW.restype = wintypes.HMODULE
    kernel.FindResourceW.argtypes = [wintypes.HMODULE, ctypes.c_void_p, ctypes.c_void_p]
    kernel.FindResourceW.restype = wintypes.HANDLE
    kernel.SizeofResource.argtypes = [wintypes.HMODULE, wintypes.HANDLE]
    kernel.SizeofResource.restype = wintypes.DWORD
    kernel.LoadResource.argtypes = [wintypes.HMODULE, wintypes.HANDLE]
    kernel.LoadResource.restype = wintypes.HANDLE
    kernel.LockResource.argtypes = [wintypes.HANDLE]
    kernel.LockResource.restype = ctypes.c_void_p
    kernel.FreeLibrary.argtypes = [wintypes.HMODULE]
    kernel.FreeLibrary.restype = wintypes.BOOL
    handle = kernel.LoadLibraryExW(str(executable), None, 0x2 | 0x20)
    if not handle:
        raise OSError(ctypes.get_last_error(), "LoadLibraryExW failed")
    try:
        resource = kernel.FindResourceW(handle, resource_id, 10)
        if not resource:
            error = ctypes.get_last_error()
            # Mandatory RCDATA is checked first; only an absent resource is an
            # expected result when probing for one an exe must not carry, or an
            # exe that carries no RCDATA at all.
            if not required and error in (1813, 1814):  # ERROR_RESOURCE_TYPE_NOT_FOUND, ..._NAME_NOT_FOUND
                return None
            raise ValueError("resource %d is missing (Windows error %d)" %
                             (resource_id, error))
        size = kernel.SizeofResource(handle, resource); loaded = kernel.LoadResource(handle, resource)
        pointer = kernel.LockResource(loaded)
        if not size or not pointer: raise ValueError("resource %d is empty" % resource_id)
        return ctypes.string_at(pointer, size)
    finally:
        kernel.FreeLibrary(handle)


def _amd_runtime_problems(root):
    """Why build\\ cannot supply AMD's FSR 4 runtime to a release: a list of messages, empty when the two DLLs and the
    licence are there and the licence is not empty (AMD's licence requires its notice with every copy)."""
    build = root / "build"
    missing = [name for name in (AMD_LOADER, AMD_UPSCALER, AMD_LICENSE) if not (build / name).is_file()]
    if missing:
        return ["the build has no AMD FSR 4 runtime (missing from build\\: %s). Fetch the SDK with "
                "tools\\fetch_fsr4.py and run the full build.bat, which copies them; a release must not ship "
                "a stub-only FSR 4" % ", ".join(missing)]
    if not (build / AMD_LICENSE).read_bytes().strip():
        return ["build\\%s is empty: AMD's licence must travel with its DLLs" % AMD_LICENSE]
    return []


def _validate_release_files(files):
    """The two checks on the loose release files that no other step makes: the profile descriptor
    declares the scope the release installs (the bytes gen_installer_rc.py writes), and a release
    that carries NVIDIA's DLSS runtime carries its licence notice, not empty."""
    by_name = {name: source for source, name in files}
    if by_name["edup_profile.ini"].read_bytes() != descriptor_bytes():
        raise ValueError("loose descriptor does not declare the packaged scope")
    if "nvngx_dlss.dll" in by_name:
        notice = by_name.get("NVIDIA-DLSS-LICENSE.txt")
        if notice is None or not notice.read_bytes().strip():
            raise ValueError("the DLSS runtime requires its NVIDIA license notice")
    if "edhm_2dmigoto/d3d11_edhm.dll" in by_name:
        for notice_name in ("edhm_2dmigoto/EDHM-2DMIGOTO-LICENSE.txt", "edhm_2dmigoto/EDHM-2DMIGOTO-THIRD-PARTY.txt"):
            notice = by_name.get(notice_name)
            if notice is None or not notice.read_bytes().strip():
                raise ValueError("the EDHM_2DMigoto runtime requires its license notices (%s)" % notice_name)


def _write_zip_entry(output, source, name):
    if name in UNIX_EXECUTABLE:
        # zipfile.write inherits Windows' non-executable mode. Record the Unix
        # mode explicitly so extracted wrappers can also be run directly.
        info = zipfile.ZipInfo(name)
        info.create_system = 3
        info.external_attr = 0o100755 << 16
        info.compress_type = zipfile.ZIP_DEFLATED
        output.writestr(info, source.read_bytes())
    else:
        output.write(source, name)


def _split_zip_bytes(members):
    """A zip of (name, bytes) members that is the same bytes on every run: sorted
    names, a fixed date, no platform attributes, deflate level 9."""
    buffer = io.BytesIO()
    with zipfile.ZipFile(buffer, "w", compression=zipfile.ZIP_DEFLATED, compresslevel=9) as output:
        for name, data in sorted(members):
            info = zipfile.ZipInfo(name, (1980, 1, 1, 0, 0, 0))
            info.compress_type = zipfile.ZIP_DEFLATED
            info.create_system = 0
            info.external_attr = 0
            output.writestr(info, data, compresslevel=9)
    return buffer.getvalue()


def _content_asset_name(prefix, members):
    """prefix-<16 hex>.zip: the hash is taken over the sorted lines
    name, NUL, sha256 of the file, newline."""
    lines = b"".join(name.encode("ascii") + b"\0" + hashlib.sha256(data).hexdigest().encode("ascii") + b"\n"
                     for name, data in sorted(members))
    return "%s-%s.zip" % (prefix, hashlib.sha256(lines).hexdigest()[:16])


def _launcher_version(root):
    """The version string in src\\installer\\launcher_version.h: the first quoted
    x.y.z in the file."""
    text = root.joinpath(*LAUNCHER_VERSION_HEADER).read_text(encoding="utf-8")
    found = re.search(r'"([0-9]+\.[0-9]+\.[0-9]+(?:[-+][A-Za-z0-9.-]+)?)"', text)
    if not found:
        raise ValueError("no launcher version string in " + "\\".join(LAUNCHER_VERSION_HEADER))
    return found.group(1)


def _validate_launcher(root):
    """Refuse (ValueError) a release whose launcher is not one. The launcher is an asset like
    the others, but it is also what installed copies replace themselves with, so a bad one is
    worse than a missing one:

      * build\\ed-up-launcher.exe exists (build.bat writes it);
      * its FileVersion and ProductVersion are exactly src\\installer\\launcher_version.h's;
      * it carries no embedded payload resources (100 up to the table's last file), and carries the min-ed-launcher
        licence as resource 120, byte for byte the file in third_party;
      * src\\installer\\update_keys.h lists two distinct keys, and neither is the public test key
        of RFC 6979, whose private half is in every library's tests."""
    launcher = root / "build" / LAUNCHER_ASSET
    if not launcher.is_file():
        raise ValueError("build\\%s is missing: build.bat writes it, and a release without a launcher "
                         "leaves installed copies with nothing to update to" % LAUNCHER_ASSET)
    version = _launcher_version(root)
    stamp = _stamped_versions(launcher) or {}
    problems = []
    for key in STAMP_KEYS:
        if stamp.get(key) != version:
            problems.append("%s %s is %s, but launcher_version.h says %s" % (LAUNCHER_ASSET, key, stamp.get(key), version))
    for resource_id in range(IDR_MANIFEST, IDR_FILE_BASE + len(FILES) + 1):
        if resource_id in (LAUNCHER_LICENSE_RESOURCE, EDHM_LICENSE_RESOURCE, EDHM_GPL_RESOURCE):
            continue
        if _embedded_resource(launcher, resource_id, required=False) is not None:
            problems.append("%s carries resource %d: the launcher has no embedded payload" % (LAUNCHER_ASSET, resource_id))
    licence = _embedded_resource(launcher, LAUNCHER_LICENSE_RESOURCE, required=False)
    licence_file = root.joinpath(*LAUNCHER_LICENSE_FILE)
    if licence is None:
        problems.append("%s does not carry resource %d, the min-ed-launcher licence" % (LAUNCHER_ASSET, LAUNCHER_LICENSE_RESOURCE))
    elif not licence_file.is_file() or licence != licence_file.read_bytes():
        problems.append("%s resource %d differs from %s" % (LAUNCHER_ASSET, LAUNCHER_LICENSE_RESOURCE, "/".join(LAUNCHER_LICENSE_FILE)))
    edhm_licence = _embedded_resource(launcher, EDHM_LICENSE_RESOURCE, required=False)
    edhm_licence_file = root.joinpath(*EDHM_LICENSE_FILE)
    if edhm_licence is None:
        problems.append("%s does not carry resource %d, the EDHM_2DMigoto licence notice" % (LAUNCHER_ASSET, EDHM_LICENSE_RESOURCE))
    elif not edhm_licence_file.is_file() or edhm_licence != edhm_licence_file.read_bytes():
        problems.append("%s resource %d differs from %s" % (LAUNCHER_ASSET, EDHM_LICENSE_RESOURCE, "/".join(EDHM_LICENSE_FILE)))
    edhm_gpl = _embedded_resource(launcher, EDHM_GPL_RESOURCE, required=False)
    edhm_gpl_file = root.joinpath(*EDHM_GPL_FILE)
    if edhm_gpl is None:
        problems.append("%s does not carry resource %d, the EDHM_2DMigoto GPLv3 text" % (LAUNCHER_ASSET, EDHM_GPL_RESOURCE))
    elif not edhm_gpl_file.is_file() or edhm_gpl != edhm_gpl_file.read_bytes():
        problems.append("%s resource %d differs from %s" % (LAUNCHER_ASSET, EDHM_GPL_RESOURCE, "/".join(EDHM_GPL_FILE)))
    keys = sign_manifest.header_keys(root.joinpath(*KEYS_HEADER))
    if len(keys) != 2:
        problems.append("update_keys.h lists %d keys; a release needs the main key and the recovery key" % len(keys))
    if len(set(keys)) != len(keys):
        problems.append("update_keys.h lists the same key twice")
    if bytes.fromhex(sign_manifest.RFC_PUBLIC) in keys:
        problems.append("update_keys.h lists the public test key, so anyone could sign an update")
    if problems:
        raise ValueError("the launcher cannot be released:\n  " + "\n  ".join(problems))


def _split_outputs(root, version, files):
    """The split assets and the three unsigned manifests (schema 3, schema 2 for v0.22.x
    launchers, and the schema-1 bridge) as [(file name, bytes)], all in memory so a dry run
    builds and checks them and writes nothing. The launcher exe, build\\ed-up-launcher.exe,
    is required (_validate_launcher)."""
    present = {name: source for source, name in files}
    data = {name: present[name].read_bytes() for name in CORE_NAMES + DLSS_NAMES + XESS_NAMES + FSR4_NAMES + EDHM_NAMES
            if name in present}
    groups = [("ed-up-core-%s.zip" % version, [name for name in CORE_NAMES if name in data])]
    if DLSS_NAMES[0] in data:
        groups.append(("ed-up-dlss", [name for name in DLSS_NAMES if name in data]))
    if XESS_NAMES[0] in data:
        groups.append(("ed-up-xess", [name for name in XESS_NAMES if name in data]))
    if FSR4_NAMES[0] in data:
        groups.append(("ed-up-fsr4", [name for name in FSR4_NAMES if name in data]))
    if EDHM_NAMES[0] in data:
        groups.append(("ed-up-edhm", [name for name in EDHM_NAMES if name in data]))
    outputs, assets, held = [], [], {}
    for name, members in groups:
        pairs = [(member, data[member]) for member in members]
        if not name.endswith(".zip"):
            name = _content_asset_name(name, pairs)
        blob = _split_zip_bytes(pairs)
        outputs.append((name, blob))
        assets.append({"name": name, "sha256": hashlib.sha256(blob).hexdigest(), "size": len(blob)})
        held.update((member, name) for member in members)
    stamp = _stamped_versions(present["d3d11.dll"]) or {}
    if not stamp.get("FileVersion"):
        raise ValueError("d3d11.dll carries no FileVersion for the manifest's build")
    manifest = {"schema": sign_manifest.MANIFEST_SCHEMA, "version": version, "build": stamp["FileVersion"],
                "tag": "v" + version,
                "issued": int(os.environ["SOURCE_DATE_EPOCH"]) if os.environ.get("SOURCE_DATE_EPOCH")
                else int(time.time())}
    launcher = root / "build" / LAUNCHER_ASSET
    if not launcher.is_file():
        raise ValueError("build\\%s is missing" % LAUNCHER_ASSET)
    blob = launcher.read_bytes()
    manifest["launcher"] = {"version": _launcher_version(root), "asset": LAUNCHER_ASSET,
                            "sha256": hashlib.sha256(blob).hexdigest(), "size": len(blob)}
    outputs.append((LAUNCHER_ASSET, blob))
    manifest["assets"] = assets
    manifest["files"] = [manifest_file_entry(file, held[file.source], data[file.source])
                         for file in FILES if file.source in held]
    problems = sign_manifest.validate_manifest(manifest)
    if problems:
        raise ValueError("the manifest is not valid:\n  " + "\n  ".join(problems))
    outputs.append((MANIFEST, (json.dumps(manifest, indent=2, ensure_ascii=True) + "\n").encode("ascii")))
    # Schema 2 for v0.22.x launchers: strictly free of schema-3-only files and keys.
    manifest_v2 = sign_manifest.make_v2_manifest(manifest)
    problems = sign_manifest.validate_manifest_v2(manifest_v2) + sign_manifest.v2_agreement(manifest_v2, manifest)
    if problems:
        raise ValueError("the schema-2 manifest is not valid:\n  " + "\n  ".join(problems))
    outputs.append((V2_MANIFEST, (json.dumps(manifest_v2, indent=2, ensure_ascii=True) + "\n").encode("ascii")))
    # The schema-1 bridge for launcher 0.1.0 (v0.22.0), which reads only ed-up-manifest.json at
    # schema 1: it sends that launcher to this release's launcher.
    bridge = sign_manifest.make_bridge(manifest_v2)
    problems = sign_manifest.validate_bridge(bridge) + sign_manifest.bridge_agreement(bridge, manifest_v2)
    if problems:
        raise ValueError("the schema-1 bridge is not valid:\n  " + "\n  ".join(problems))
    outputs.append((BRIDGE, (json.dumps(bridge, indent=2, ensure_ascii=True) + "\n").encode("ascii")))
    return outputs


def _sha256_file(path):
    digest = hashlib.sha256()
    with open(path, "rb") as handle:
        for block in iter(lambda: handle.read(1 << 20), b""):
            digest.update(block)
    return digest.hexdigest()


def sha256sums_bytes(entries):
    """[(published name, path holding its bytes)] -> SHA256SUMS, ASCII with LF line ends."""
    return "".join("%s  %s\n" % (_sha256_file(path), name) for name, path in entries).encode("ascii")


def linux_wrapper_members(root):
    return [(root / "tools" / "install_proton.py", LAUNCHER_LINUX_WRAPPER),
            (root / "tools" / LINUX_EPIC_LIBRARY, LINUX_EPIC_LIBRARY)]


def _launcher_linux_members(root):
    """(source, archive name) of the launcher's Linux ZIP."""
    binary = root / "build" / LAUNCHER_LINUX_BINARY
    native = [(binary, LAUNCHER_LINUX_DESKTOP)] if binary.is_file() else []
    return native + [(root / "build" / LAUNCHER_ASSET, LAUNCHER_ASSET), *linux_wrapper_members(root),
            (root / LAUNCHER_LINUX_SH, LAUNCHER_LINUX_SH),
            (root / "release" / LAUNCHER_LINUX_PROTONTRICKS, LAUNCHER_LINUX_PROTONTRICKS),
            (root / "release" / LAUNCHER_LINUX_README, LAUNCHER_LINUX_README)]


def _validate_linux_launcher(path):
    with path.open("rb") as handle:
        header = handle.read(64)
    if (len(header) != 64 or header[:7] != b"\x7fELF\x02\x01\x01" or
            struct.unpack_from("<HH", header, 16) != (2, 62)):
        raise ValueError("%s must be a Linux x86-64 ELF executable" % path)


def wrapper_missing_helpers(root, members):
    """The modules of tools/ that tools/install_proton.py imports and the launcher's Linux ZIP does not
    carry, sorted. The wrapper runs from that ZIP with nothing else beside it, so a helper left out
    (epic_library, which it reads Epic's records through, is the one it has) would stop it on a
    player's machine; here it stops the packaging."""
    import ast
    imported = set()
    for node in ast.walk(ast.parse((root / "tools" / "install_proton.py").read_text(encoding="utf-8"))):
        if isinstance(node, ast.Import):
            imported.update(alias.name.split(".")[0] for alias in node.names)
        elif isinstance(node, ast.ImportFrom) and node.level == 0 and node.module:
            imported.add(node.module.split(".")[0])
    siblings = {path.stem for path in (root / "tools").glob("*.py")} - {"install_proton"}
    shipped = {Path(name).stem for _, name in members}
    return sorted((imported & siblings) - shipped)


def package(root, version, no_dlss=False, dry_run=False):
    version = _version(version); root = root.resolve()
    dist = root / "dist"; stage = dist / (".edvr-stage-" + version); final_stage = dist / ("ed-up-" + version)
    archive = dist / ("ed-up-" + version + ".zip"); temporary_archive = dist / (".edvr-" + version + ".zip.tmp")
    if not _inside(stage, dist) or not _inside(final_stage, dist) or not _inside(archive, dist):
        raise ValueError("resolved staging destination escapes repository dist")
    amd = _amd_runtime_problems(root)
    if amd:
        raise ValueError("cannot package a release:" + chr(10) + "  " + (chr(10) + "  ").join(amd))
    files = _files(root, no_dlss)
    missing = [str(src) for src, _ in files if not src.is_file()]
    if missing:
        raise ValueError("missing release payload:\n  " + "\n  ".join(missing))
    launcher_linux = _launcher_linux_members(root)
    # The launcher exe itself is checked, with a clearer message, by _validate_launcher below.
    missing = [str(src) for src, name in launcher_linux if name != LAUNCHER_ASSET and not src.is_file()]
    if missing:
        raise ValueError("missing release payload:\n  " + "\n  ".join(missing))
    linux_binary = root / "build" / LAUNCHER_LINUX_BINARY
    if linux_binary.exists() or linux_binary.is_symlink():
        _validate_linux_launcher(linux_binary)
        print("[edup] optional Linux desktop entry point: %s (sha256 %s; not covered by full_build_receipt.json)" % (
            linux_binary, _sha256_file(linux_binary)[:16]))
    else:
        print("[edup] optional Linux desktop entry point absent; the portable ZIP includes its shell launcher")
    wrapper = (root / "tools" / "install_proton.py").read_bytes()
    if not wrapper.startswith(b"#!/usr/bin/env python3\n") or b"\r" in wrapper:
        raise ValueError("Linux launcher wrapper needs a Python 3 shebang and LF line endings")
    helpers = wrapper_missing_helpers(root, launcher_linux)
    if helpers:
        raise ValueError("tools/install_proton.py imports %s, which the launcher's Linux ZIP does not carry: "
                         "add it to _launcher_linux_members" % ", ".join(helpers))
    for source, name in launcher_linux:
        if name.endswith(".sh"):
            script = source.read_bytes()
            if not script.startswith(b"#!/bin/sh\n") or b"\r" in script:
                raise ValueError("launcher Linux shell script %s needs a /bin/sh shebang and LF line endings" % name)
    _check_version_stamps(version, files)
    try:
        import openxr_pe
        openxr_pe.native_graphics_exports(str(files[0][0]))
        openxr_pe.native_exports(str(root / "build" / "edvr_openxr_runtime.dll"))
    except (ImportError, OSError, ValueError) as exc:
        raise ValueError("native payload validation failed: %s" % exc)
    try:
        from fetch_openxr_loader import verify
        verify(str(root / "build"))
    except (ImportError, OSError, ValueError) as exc:
        raise ValueError("bundled OpenXR loader validation failed: %s" % exc)
    _validate_release_files(files)
    _validate_launcher(root)
    print("[edup] package plan: %s" % archive)
    for _, name in files: print("       %s" % name)
    launcher_linux_archive = dist / ("ed-up-launcher-linux-" + version + ".zip")
    print("[edup] Linux launcher plan: %s (%s)" % (
        launcher_linux_archive, ", ".join(name for _, name in launcher_linux)))
    split = _split_outputs(root, version, files)
    if (root / "build" / "d3d11_edhm.dll").is_file():
        edhm_source = root / "build" / EDHM_SOURCE_ARCHIVE
        if not edhm_source.is_file():
            raise ValueError(
                "EDHM_2DMigoto runtime is staged without its GPLv3 Corresponding Source archive: %s" % edhm_source)
        split.append((EDHM_SOURCE_ARCHIVE, edhm_source.read_bytes()))
    for name, blob in split:
        print("[edup] split asset plan: %s (%d bytes)" % (dist / name, len(blob)))
    sums = dist / SUMS_NAME
    print("[edup] checksum plan: %s (%d files)" % (sums, 2 + len(split)))
    if dry_run:
        print("[edup] dry run: wrote nothing."); return 0
    dist.mkdir(parents=True, exist_ok=True)
    if stage.exists(): shutil.rmtree(stage)
    temporary_launcher_linux = dist / (".edvr-launcher-linux-" + version + ".zip.tmp")
    split_temporaries = [dist / (".edvr-" + name + ".tmp") for name, _ in split]
    temporary_sums = dist / (".edvr-" + SUMS_NAME + ".tmp")
    for temporary in (temporary_archive, temporary_launcher_linux, *split_temporaries, temporary_sums):
        if temporary.exists(): temporary.unlink()
    try:
        for (_, blob), temporary in zip(split, split_temporaries):
            temporary.write_bytes(blob)
        for source, name in files:
            destination = stage / Path(name)
            if not _inside(destination, stage): raise ValueError("payload path traversal")
            destination.parent.mkdir(parents=True, exist_ok=True); shutil.copy2(source, destination)
        with zipfile.ZipFile(temporary_archive, "w", compression=zipfile.ZIP_DEFLATED) as output:
            for path in sorted(stage.rglob("*")):
                if path.is_file(): _write_zip_entry(output, path, path.relative_to(stage).as_posix())
        with zipfile.ZipFile(temporary_launcher_linux, "w", compression=zipfile.ZIP_DEFLATED) as output:
            for source, name in launcher_linux:
                _write_zip_entry(output, source, name)
        # Hashed from the temporaries, which are moved into place unchanged below.
        sum_entries = [(archive.name, temporary_archive),
                       (launcher_linux_archive.name, temporary_launcher_linux)]
        sum_entries += [(name, temporary) for (name, _), temporary in zip(split, split_temporaries)]
        temporary_sums.write_bytes(sha256sums_bytes(sum_entries))
    except Exception:
        for temporary in (temporary_archive, temporary_launcher_linux, *split_temporaries, temporary_sums):
            if temporary.exists(): temporary.unlink()
        raise
    old_stage = dist / (".edvr-old-stage-" + version)
    archives = ((temporary_archive, archive, dist / (".edvr-old-" + version + ".zip")),
                (temporary_launcher_linux, launcher_linux_archive,
                 dist / (".edvr-old-launcher-linux-" + version + ".zip")))
    archives += tuple((temporary, dist / name, dist / (".edvr-old-" + name))
                      for temporary, (name, _) in zip(split_temporaries, split))
    # Last, so SHA256SUMS is replaced only once every file it lists has been.
    archives += ((temporary_sums, sums, dist / (".edvr-old-" + SUMS_NAME)),)
    # DLSS and XeSS zips from earlier packages are named by content, so a changed
    # runtime leaves the old name behind; it goes in the same replace-or-roll-back.
    new_names = {name for name, _ in split}
    stale = sorted(path for pattern in SPLIT_PATTERNS for path in dist.glob(pattern)
                   if path.name not in new_names)
    stale_backups = [dist / (".edvr-old-stale-%d" % number) for number in range(len(stale))]
    if old_stage.exists(): shutil.rmtree(old_stage)
    for backup in [backup for _, _, backup in archives] + stale_backups:
        if backup.exists(): backup.unlink()
    if final_stage.exists(): final_stage.replace(old_stage)
    replaced, backed_up = [], []
    try:
        stage.replace(final_stage)
        for temporary, destination, backup in archives:
            if destination.exists():
                os.replace(destination, backup)
                backed_up.append((destination, backup))
            os.replace(temporary, destination)
            replaced.append(destination)
        for path, backup in zip(stale, stale_backups):
            os.replace(path, backup)
            backed_up.append((path, backup))
    except Exception:
        if final_stage.exists(): shutil.rmtree(final_stage)
        if old_stage.exists(): old_stage.replace(final_stage)
        for destination in replaced:
            destination.unlink()
        for destination, backup in backed_up:
            os.replace(backup, destination)
        for temporary, _, _ in archives:
            if temporary.exists(): temporary.unlink()
        raise
    if old_stage.exists(): shutil.rmtree(old_stage)
    for backup in [backup for _, _, backup in archives] + stale_backups:
        if backup.exists(): backup.unlink()
    for written in (archive, launcher_linux_archive, *(dist / name for name, _ in split), sums):
        print("[edup] wrote %s (%d bytes)" % (written, written.stat().st_size))
    return 0


def self_test():
    def stamp(value, product=None):
        return {"FileVersion": value, "ProductVersion": value if product is None else product}

    def refused(version, stamps, *needles):
        problems = version_stamp_problems(version, stamps)
        text = " | ".join(problems)
        assert problems and all(needle in text for needle in needles), (version, stamps, problems)
        return text

    # The release version check, on fixture strings (no binaries): the rule is
    # exactly "v<version>" or "<version>" in both FileVersion and ProductVersion.
    assert version_stamp_problems("1.2.3", [("d3d11.dll", stamp("v1.2.3")),
                                            ("openvr/openvr_api.dll", stamp("1.2.3"))]) == []
    assert version_stamp_problems("1.2.3-rc.1", [("d3d11.dll", stamp("v1.2.3-rc.1"))]) == []
    assert version_stamp_problems("1.2.3", []) == []
    text = refused("1.2.3", [("d3d11.dll", stamp("v1.2.2"))], "d3d11.dll is stamped v1.2.2",
                   "(FileVersion/ProductVersion)", "not release v1.2.3")
    assert "uncommitted" not in text
    for wrong in ("v1.2.30", "v1.2.3.1", "v1.2.3-1-g0123abc", "1.2.3-rc.1", "unknown", "", " v1.2.3"):
        refused("1.2.3", [("d3d11.dll", stamp(wrong))], "not release v1.2.3")
    refused("1.2.3-rc.1", [("d3d11.dll", stamp("v1.2.3"))], "d3d11.dll is stamped v1.2.3 ")
    for dirty in ("v1.2.3-dirty", "v1.2.3-2-g0123abc-dirty", "V1.2.3-DIRTY", "unknown-dirty"):
        text = refused("1.2.3", [("d3d11.dll", stamp(dirty))], "is stamped " + dirty, "uncommitted changes")
        assert "not release" not in text, text
    text = refused("1.2.3", [("d3d11.dll", stamp("v1.2.3", "v1.2.3-dirty"))], "(ProductVersion)", "uncommitted")
    assert "FileVersion" not in text, text
    refused("1.2.3", [("d3d11.dll", None)], "d3d11.dll carries no version stamp")
    refused("1.2.3", [("d3d11.dll", {})], "d3d11.dll carries no version stamp")
    refused("1.2.3", [("d3d11.dll", {"FileVersion": "v1.2.3"})], "d3d11.dll has no ProductVersion")
    text = refused("1.2.3", [("d3d11.dll", stamp("v1.2.3")), ("openvr/openvr_api.dll", stamp("v1.2.3-dirty")),
                             ("extra.dll", None)],
                   "openvr/openvr_api.dll is stamped", "extra.dll carries no version stamp")
    assert "d3d11.dll" not in text, "a binary that matches is not named: " + text
    if os.name == "nt":
        # The real reader: a system DLL carries strings, a file with no version
        # resource carries none.
        system = _stamped_versions(Path(os.environ.get("SystemRoot", r"C:\Windows")) / "System32" / "kernel32.dll")
        assert system and system.get("FileVersion") and system.get("ProductVersion"), system
        with tempfile.TemporaryDirectory(prefix="edvr-package-stamp-") as folder:
            bare = Path(folder) / "bare.dll"
            bare.write_bytes(b"MZ, but no version resource")
            assert _stamped_versions(bare) is None

    with tempfile.TemporaryDirectory(prefix="edvr-package-test-") as temp:
        # Windows TEMP may use an 8.3 alias; match package()'s resolved paths.
        root = Path(temp).resolve(); (root / "build").mkdir(); (root / "release").mkdir()
        for source, _ in _files(root, True):
            source.parent.mkdir(parents=True, exist_ok=True); source.write_bytes(b"payload")
        (root / "tools").mkdir(exist_ok=True)
        wrapper_source = root / "tools" / "install_proton.py"
        wrapper_fixture = b"#!/usr/bin/env python3\nprint('fixture')\n"
        wrapper_source.write_bytes(wrapper_fixture)
        epic_library_source = root / "tools" / LINUX_EPIC_LIBRARY
        epic_library_source.write_bytes(b"# Epic discovery fixture\n")
        launcher_sh_source = root / LAUNCHER_LINUX_SH
        launcher_sh_source.write_bytes((ROOT / LAUNCHER_LINUX_SH).read_bytes())
        launcher_protontricks_source = root / "release" / LAUNCHER_LINUX_PROTONTRICKS
        launcher_protontricks_source.write_bytes((ROOT / "release" / LAUNCHER_LINUX_PROTONTRICKS).read_bytes())
        launcher_readme_source = root / "release" / LAUNCHER_LINUX_README
        launcher_readme_source.write_bytes(b"launcher readme")
        linux_binary = root / "build" / LAUNCHER_LINUX_BINARY
        linux_fixture = bytearray(64)
        linux_fixture[:7] = b"\x7fELF\x02\x01\x01"
        struct.pack_into("<HH", linux_fixture, 16, 2, 62)
        linux_binary.write_bytes(linux_fixture)
        vr_descriptor = b"[install]\r\nschema = 2\r\nscope = both\r\n"
        (root / "build" / "edup_profile_vr.ini").write_bytes(vr_descriptor)
        # The launcher: an exe, its version header and the keys header. The release's own
        # update_keys.h is copied, so the self-test also holds the repository to two real keys.
        (root / "build" / LAUNCHER_ASSET).write_bytes(b"launcher exe")
        header = root.joinpath(*LAUNCHER_VERSION_HEADER)
        header.parent.mkdir(parents=True, exist_ok=True)
        header.write_text('inline constexpr const char* kLauncherVersion = "0.1.0";\n', encoding="ascii")
        keys_header = root.joinpath(*KEYS_HEADER)
        keys_header.write_bytes((ROOT.joinpath(*KEYS_HEADER)).read_bytes())
        real_keys_text = keys_header.read_text(encoding="utf-8")
        (root / "build" / "OPENXR-LOADER-LICENSE.txt").write_bytes(b"notice")
        import openxr_pe
        old_native, old_graphics = openxr_pe.native_exports, openxr_pe.native_graphics_exports
        old_verify = None
        import fetch_openxr_loader
        old_verify = fetch_openxr_loader.verify
        old_resource = globals()['_embedded_resource']
        # The launcher carries the min-ed-launcher licence as resource 120, the bytes of the file in third_party;
        # a case puts a payload resource into it, or spoils the licence. It is the one exe whose resources
        # the release reads.
        edhm_notice_file = root.joinpath(*EDHM_LICENSE_FILE)
        edhm_notice_file.parent.mkdir(parents=True, exist_ok=True)
        edhm_notice_file.write_bytes(b"EDHM_2DMigoto GPLv3 third-party notice")
        edhm_gpl_file = root.joinpath(*EDHM_GPL_FILE)
        edhm_gpl_file.parent.mkdir(parents=True, exist_ok=True)
        edhm_gpl_file.write_bytes(b"GNU GENERAL PUBLIC LICENSE Version 3")
        launcher_resources = {
            LAUNCHER_LICENSE_RESOURCE: root.joinpath(*LAUNCHER_LICENSE_FILE).read_bytes(),
            EDHM_LICENSE_RESOURCE: edhm_notice_file.read_bytes(),
            EDHM_GPL_RESOURCE: edhm_gpl_file.read_bytes(),
        }

        def fake_resource(executable, resource_id, required=True):
            assert Path(executable).name == LAUNCHER_ASSET, "the release reads resources of the launcher only: " + str(executable)
            return launcher_resources.get(resource_id)
        openxr_pe.native_exports = lambda path: None; openxr_pe.native_graphics_exports = lambda path: None
        fetch_openxr_loader.verify = lambda path: None
        globals()['_embedded_resource'] = fake_resource
        # The fixture binaries are not real PEs. Each reads as stamped with the
        # release being packaged, unless a case overrides one by file name; the
        # local package() below tells the reader which release that is, so the
        # older cases (every version they package is different) need no change.
        old_stamps = globals()['_stamped_versions']
        stamps = {"version": "0.0.0", "override": {}}

        def fake_stamps(path):
            if path.name in stamps["override"]:
                return stamps["override"][path.name]
            if path.name == LAUNCHER_ASSET:   # its own number, not the release's: launcher_version.h says 0.1.0
                return {"FileVersion": "0.1.0", "ProductVersion": "0.1.0"}
            return stamp("v" + stamps["version"])

        real_package = globals()['package']

        def package(root, version, *args, **kwargs):
            stamps["version"] = version
            return real_package(root, version, *args, **kwargs)

        globals()['_stamped_versions'] = fake_stamps
        try:
            assert package(root, "1.2.3", no_dlss=True, dry_run=True) == 0
            assert not (root / "dist").exists()
            try: package(root, "../escape", dry_run=True); raise AssertionError("bad version accepted")
            except ValueError: pass
            assert package(root, "1.2.3", no_dlss=True) == 0
            # SHA256SUMS lists what release.yml's rule lists (the two ZIPs, both manifests, the manifest's
            # assets and its launcher), each with its hash, in LF lines, and no .sig.
            sums_bytes = (root / "dist" / SUMS_NAME).read_bytes()
            assert sums_bytes.endswith(b"\n") and b"\r" not in sums_bytes
            listed = {}
            for line in sums_bytes.decode("ascii").splitlines():
                assert re.fullmatch(r"[0-9a-f]{64}  \S+", line), line
                digest, name = line.split("  ", 1)
                listed[name] = digest
            manifest_doc = json.loads((root / "dist" / MANIFEST).read_text(encoding="ascii"))
            expected = {name + "-1.2.3.zip" for name in ("ed-up", "ed-up-launcher-linux")}
            expected |= {MANIFEST, V2_MANIFEST, BRIDGE} | {asset["name"] for asset in manifest_doc["assets"]}
            if manifest_doc.get("launcher"): expected.add(manifest_doc["launcher"]["asset"])
            assert set(listed) == expected, sorted(listed)
            for name, digest in listed.items():
                assert hashlib.sha256((root / "dist" / name).read_bytes()).hexdigest() == digest, name
            assert not [p for p in (root / "dist").iterdir() if p.name.startswith(".edvr-")]
            # The installer is gone: no archive of that name is published, and the launcher is the only
            # executable in dist.
            assert not list((root / "dist").glob("ed-up-installer*")), "an installer archive was published"
            assert sorted(p.name for p in (root / "dist").glob("*.exe")) == [LAUNCHER_ASSET]
            # The Linux ZIP carries the same exe as Windows and the assets for both Linux launch paths.
            with zipfile.ZipFile(root / "dist" / "ed-up-launcher-linux-1.2.3.zip") as launcher_archive:
                assert set(launcher_archive.namelist()) == {LAUNCHER_ASSET, LAUNCHER_LINUX_WRAPPER,
                                                           LINUX_EPIC_LIBRARY, LAUNCHER_LINUX_SH,
                                                           LAUNCHER_LINUX_PROTONTRICKS, LAUNCHER_LINUX_README,
                                                           LAUNCHER_LINUX_DESKTOP}
                assert launcher_archive.read(LAUNCHER_ASSET) == b"launcher exe"
                assert launcher_archive.read(LAUNCHER_ASSET) == (root / "dist" / LAUNCHER_ASSET).read_bytes()
                assert launcher_archive.read(LAUNCHER_LINUX_WRAPPER) == wrapper_source.read_bytes()
                assert launcher_archive.read(LINUX_EPIC_LIBRARY) == epic_library_source.read_bytes()
                assert launcher_archive.read(LAUNCHER_LINUX_SH) == launcher_sh_source.read_bytes()
                assert launcher_archive.read(LAUNCHER_LINUX_PROTONTRICKS) == launcher_protontricks_source.read_bytes()
                assert launcher_archive.read(LAUNCHER_LINUX_README) == b"launcher readme"
                assert launcher_archive.read(LAUNCHER_LINUX_DESKTOP) == linux_fixture
                for name in (LAUNCHER_LINUX_WRAPPER, LAUNCHER_LINUX_SH, LAUNCHER_LINUX_PROTONTRICKS,
                             LAUNCHER_LINUX_DESKTOP):
                    assert launcher_archive.getinfo(name).create_system == 3
                    assert launcher_archive.getinfo(name).external_attr >> 16 == 0o100755
                assert launcher_archive.getinfo(LAUNCHER_ASSET).external_attr >> 16 != 0o100755
                if os.name != "nt":
                    launcher_extracted = root / "launcher release with spaces"
                    launcher_archive.extractall(launcher_extracted)
                    (launcher_extracted / LAUNCHER_LINUX_SH).chmod(0o755)
                    (launcher_extracted / LAUNCHER_LINUX_PROTONTRICKS).chmod(0o755)
            if os.name != "nt":
                fake_bin = root / "fake bin"
                fake_bin.mkdir()
                fake_python = fake_bin / "python3"
                fake_python.write_bytes(b"#!/bin/sh\nprintf '%s\\n' \"$@\" > \"$EDUP_ARGS_FILE\"\nexit 37\n")
                fake_python.chmod(0o755)
                elsewhere = root / "other cwd"
                elsewhere.mkdir()
                args_file = root / "arguments"
                env = dict(os.environ, PATH=str(fake_bin), EDUP_ARGS_FILE=str(args_file))
                # The launcher script puts --launcher before the player's own arguments.
                launcher_script = launcher_extracted / LAUNCHER_LINUX_SH
                launcher_wrapper = launcher_extracted / LAUNCHER_LINUX_WRAPPER
                for args in ([], ["--dry-run", "--", "--vr", "a b"]):
                    result = subprocess.run([str(launcher_script), *args], cwd=elsewhere, env=env,
                                            capture_output=True, check=False)
                    assert result.returncode == 37, result.stderr
                    assert args_file.read_bytes().splitlines() == [
                        str(launcher_wrapper).encode(), b"--launcher", *(arg.encode() for arg in args)]
                built_linux_launcher = ROOT / "build" / LAUNCHER_LINUX_BINARY
                if sys.platform == "linux" and built_linux_launcher.is_file():
                    native_launcher = launcher_extracted / LAUNCHER_LINUX_DESKTOP
                    shutil.copyfile(built_linux_launcher, native_launcher)
                    native_launcher.chmod(0o755)
                    result = subprocess.run([str(native_launcher)], cwd=elsewhere, env=env,
                                            capture_output=True, check=False, timeout=10)
                    assert result.returncode == 37, result.stderr
                    assert args_file.read_bytes().splitlines() == [str(launcher_wrapper).encode(), b"--desktop"]
                fake_protontricks = fake_bin / "protontricks-launch"
                fake_protontricks.write_bytes(
                    b"#!/bin/sh\nprintf '%s\\n' \"${XDG_CONFIG_DIRS-unset}\" \"$PRESSURE_VESSEL_IMPORT_OPENXR_1_RUNTIMES\" "
                    b"\"$@\" > \"$EDUP_ARGS_FILE\"\nexit 37\n")
                fake_protontricks.chmod(0o755)
                protontricks_script = launcher_extracted / LAUNCHER_LINUX_PROTONTRICKS
                protontricks_env = dict(env, PATH=str(fake_bin) + os.pathsep + os.defpath,
                                      XDG_CONFIG_DIRS="/host/xdg", PRESSURE_VESSEL_IMPORT_OPENXR_1_RUNTIMES="0")
                result = subprocess.run([str(protontricks_script), LAUNCHER_ASSET], cwd=launcher_extracted,
                                        env=protontricks_env, capture_output=True, check=False)
                assert result.returncode == 37, result.stderr
                assert args_file.read_bytes().splitlines() == [
                    b"unset", b"0", b"--no-term", b"--appid", b"359320",
                    str(launcher_extracted / LAUNCHER_ASSET).encode()]
                del protontricks_env["PRESSURE_VESSEL_IMPORT_OPENXR_1_RUNTIMES"]
                result = subprocess.run([str(protontricks_script), LAUNCHER_ASSET], cwd=launcher_extracted,
                                        env=protontricks_env, capture_output=True, check=False)
                assert result.returncode == 37
                assert args_file.read_bytes().splitlines()[:2] == [b"unset", b"1"]
                launcher_source_dir = root / "launcher source with spaces"
                (launcher_source_dir / "tools").mkdir(parents=True)
                source_sh = launcher_source_dir / LAUNCHER_LINUX_SH
                shutil.copy2(launcher_sh_source, source_sh)
                source_sh.chmod(0o755)
                shutil.copy2(wrapper_source, launcher_source_dir / "tools" / "install_proton.py")
                result = subprocess.run([str(source_sh), "--dry-run"], cwd=elsewhere, env=env,
                                        capture_output=True, check=False)
                assert result.returncode == 37 and args_file.read_bytes().splitlines() == [
                    str(launcher_source_dir / "tools" / "install_proton.py").encode(), b"--launcher", b"--dry-run"]
                (launcher_source_dir / "tools" / "install_proton.py").unlink()
                result = subprocess.run([str(source_sh)], cwd=elsewhere, env=env,
                                        capture_output=True, check=False)
                assert result.returncode != 0 and b"Python wrapper missing" in result.stderr
                result = subprocess.run([str(launcher_script)], cwd=elsewhere,
                                        env=dict(env, PATH=""), capture_output=True, check=False)
                assert result.returncode != 0 and b"python3 is required" in result.stderr
            archives = [root / "dist" / (name + "-1.2.3.zip") for name in ("ed-up", "ed-up-launcher-linux")]
            checksums = root / "dist" / SUMS_NAME
            artifacts = [*archives, checksums]
            old_archives = {path: path.read_bytes() for path in artifacts}
            linux_binary.unlink()
            import contextlib, io
            without_elf_out = io.StringIO()
            with contextlib.redirect_stdout(without_elf_out):
                assert package(root, "1.2.3", no_dlss=True, dry_run=True) == 0
            assert "optional Linux desktop entry point absent" in without_elf_out.getvalue(), without_elf_out.getvalue()
            assert "full_build_receipt.json" not in without_elf_out.getvalue(), without_elf_out.getvalue()
            assert all(path.read_bytes() == old_archives[path] for path in artifacts)
            assert package(root, "1.2.3", no_dlss=True) == 0
            with zipfile.ZipFile(archives[1]) as archive_without_elf:
                assert LAUNCHER_LINUX_DESKTOP not in archive_without_elf.namelist()
                assert {LAUNCHER_LINUX_SH, LAUNCHER_LINUX_WRAPPER, LAUNCHER_ASSET} <= set(archive_without_elf.namelist())
            assert archives[0].read_bytes() == old_archives[archives[0]]
            linux_binary.write_bytes(linux_fixture)
            with_elf_out = io.StringIO()
            with contextlib.redirect_stdout(with_elf_out):
                assert package(root, "1.2.3", no_dlss=True) == 0
            assert _sha256_file(linux_binary)[:16] in with_elf_out.getvalue(), with_elf_out.getvalue()
            assert "not covered by full_build_receipt.json" in with_elf_out.getvalue(), with_elf_out.getvalue()
            assert all(path.read_bytes() == old_archives[path] for path in archives)
            # Each successful package can get a new manifest issuance time and checksum.
            old_archives[checksums] = checksums.read_bytes()

            for missing_file in (wrapper_source, epic_library_source, launcher_sh_source,
                                 launcher_protontricks_source, launcher_readme_source):
                saved = missing_file.read_bytes()
                missing_file.unlink()
                for dry_run in (True, False):
                    try:
                        package(root, "1.2.3", no_dlss=True, dry_run=dry_run)
                        raise AssertionError("missing Linux release payload accepted")
                    except ValueError as error:
                        assert str(missing_file) in str(error), str(error)
                assert all(path.read_bytes() == old_archives[path] for path in artifacts)
                assert not (root / "dist" / ".edvr-stage-1.2.3").exists()
                missing_file.write_bytes(saved)
            linux_binary.write_bytes(b"MZ")
            try:
                package(root, "1.2.3", no_dlss=True, dry_run=True)
                raise AssertionError("an invalid native Linux launcher was accepted")
            except ValueError as error:
                assert "Linux x86-64 ELF executable" in str(error), str(error)
            linux_binary.write_bytes(linux_fixture)
            wrapper_source.write_bytes(b"#!/usr/bin/env python3\r\nprint('fixture')\r\n")
            for dry_run in (True, False):
                try:
                    package(root, "1.2.3", no_dlss=True, dry_run=dry_run)
                    raise AssertionError("CRLF Python wrapper accepted")
                except ValueError as error:
                    assert "Linux launcher wrapper" in str(error), str(error)
            wrapper_source.write_bytes(wrapper_fixture)
            # The wrapper runs from the ZIP with nothing else beside it: a module of tools/ that it imports and
            # the ZIP does not carry fails the packaging, naming the module.
            ghost = root / "tools" / "ghost_helper.py"
            ghost.write_bytes(b"# a helper the ZIP does not carry\n")
            wrapper_source.write_bytes(b"#!/usr/bin/env python3\nimport epic_library\nfrom ghost_helper import x\n")
            for dry_run in (True, False):
                try:
                    package(root, "1.2.3", no_dlss=True, dry_run=dry_run)
                    raise AssertionError("a wrapper importing a helper the ZIP lacks accepted")
                except ValueError as error:
                    assert "ghost_helper" in str(error) and "epic_library" not in str(error), str(error)
            ghost.unlink()
            wrapper_source.write_bytes(wrapper_fixture)
            # And the real wrapper, against the real list, imports only what the ZIP carries.
            assert wrapper_missing_helpers(ROOT, _launcher_linux_members(ROOT)) == []
            assert "epic_library" in {Path(name).stem for _, name in _launcher_linux_members(ROOT)}
            launcher_sh_source.write_bytes(b"#!/bin/sh\r\nexit 0\r\n")
            for dry_run in (True, False):
                try:
                    package(root, "1.2.3", no_dlss=True, dry_run=dry_run)
                    raise AssertionError("CRLF launcher shell script accepted")
                except ValueError as error:
                    assert "launcher Linux shell script" in str(error), str(error)
            launcher_sh_source.write_bytes((ROOT / LAUNCHER_LINUX_SH).read_bytes())
            assert all(path.read_bytes() == old_archives[path] for path in artifacts)
            assert not (root / "dist" / ".edvr-stage-1.2.3").exists()
            old_replace = os.replace
            # The launcher's ZIP is published after the manual-install ZIP, so a failure there rolls that one back.
            launcher_temporary = root / "dist" / ".edvr-launcher-linux-1.2.3.zip.tmp"
            launcher_destination = root / "dist" / "ed-up-launcher-linux-1.2.3.zip"

            def fail_launcher_publish(source, destination):
                if Path(source) == launcher_temporary and Path(destination) == launcher_destination:
                    raise OSError("simulated launcher archive publish failure")
                return old_replace(source, destination)

            os.replace = fail_launcher_publish
            try:
                try:
                    package(root, "1.2.3", no_dlss=True)
                    raise AssertionError("failed launcher publish accepted")
                except OSError as error:
                    assert "simulated launcher archive publish failure" in str(error)
            finally:
                os.replace = old_replace
            assert all(path.read_bytes() == old_archives[path] for path in artifacts)
            assert not launcher_temporary.exists()
            assert not [p for p in (root / "dist").iterdir() if p.name.startswith(".edvr-old")]
            (root / "build" / "edvr_openxr_runtime.dll").unlink()
            try:
                package(root, "1.2.3", no_dlss=True)
                raise AssertionError("missing native payload accepted")
            except ValueError:
                pass
            assert all(path.read_bytes() == old_archives[path] for path in artifacts)
            with zipfile.ZipFile(root / "dist" / "ed-up-1.2.3.zip") as archive:
                names = set(archive.namelist())
                # The manual-install zip: the files to copy by hand and the notices. It carries no executable.
                assert names == {"d3d11.dll", "edup_profile.ini", "openvr/openvr_api.dll", "openvr/openxr_loader.dll",
                                 "openvr/OPENXR-LOADER-LICENSE.txt",
                                 "README.txt", "openvr/READ-ME-FIRST.txt", "edup.ini", "edup-flat.ini",
                                 "LICENSE.txt", "DXBC-HASH-LICENSE.txt", "MINIZ-LICENSE.txt",
                                 "DITTOSR-LICENSE.txt", "DITTOSR-GSR-LICENSE.txt", LAUNCHER_LICENSE_NAME,
                                 AMD_LOADER, AMD_UPSCALER, AMD_LICENSE}
                assert not [name for name in names if name.endswith((".exe", ".sh", ".py"))], names
            (root / "build" / "edvr_openxr_runtime.dll").write_bytes(b"payload")
            dlss = root / "build" / "nvngx_dlss.dll"
            notice = root / "build" / "NVIDIA-DLSS-LICENSE.txt"
            # A build that holds the DLSS runtime packs it, --no-dlss or not, and the runtime travels with its
            # NVIDIA notice: with no notice file the release is refused, and so it is with an empty one.
            dlss.write_bytes(b"embedded-dlss")
            try:
                package(root, "1.2.4", no_dlss=True)
                raise AssertionError("DLSS runtime accepted without its notice")
            except ValueError:
                pass
            assert not (root / "dist" / ".edvr-stage-1.2.4").exists()
            notice.write_bytes(b"NVIDIA runtime notice")
            assert package(root, "1.2.4", no_dlss=True) == 0
            with zipfile.ZipFile(root / "dist" / "ed-up-1.2.4.zip") as archive:
                assert archive.read("nvngx_dlss.dll") == b"embedded-dlss"
                assert archive.read("NVIDIA-DLSS-LICENSE.txt") == notice.read_bytes()
            notice.write_bytes(b" \n")
            for dry_run in (True, False):
                try:
                    package(root, "1.2.5", no_dlss=True, dry_run=dry_run)
                    raise AssertionError("empty DLSS notice accepted")
                except ValueError as error:
                    assert "NVIDIA license notice" in str(error), str(error)
            assert not (root / "dist" / "ed-up-1.2.5.zip").exists()
            # The loose profile descriptor must be the bytes gen_installer_rc.py writes.
            descriptor_file = root / "build" / "edup_profile_vr.ini"
            descriptor_file.write_bytes(b"[install]\r\nschema = 2\r\nscope = vr\r\n")
            notice.write_bytes(b"NVIDIA runtime notice")
            for dry_run in (True, False):
                try:
                    package(root, "1.2.5", no_dlss=True, dry_run=dry_run)
                    raise AssertionError("a descriptor that does not declare the packaged scope accepted")
                except ValueError as error:
                    assert "loose descriptor" in str(error), str(error)
            assert not (root / "dist" / "ed-up-1.2.5.zip").exists()
            descriptor_file.write_bytes(vr_descriptor)
            # AMD's FSR3 port notice: absent from every archive above (no
            # such file in the fixture build), carried when build.bat has put
            # one there. The port links statically, so this notice IS the
            # release's only trace of it.
            notice.write_bytes(b"NVIDIA runtime notice")
            ffx = root / "build" / "FIDELITYFX-SDK-DX11-LICENSE.txt"
            assert not ffx.exists()
            ffx.write_bytes(b"MIT, FidelityFX SDK DX11 port")
            assert package(root, "1.2.6", no_dlss=True) == 0
            with zipfile.ZipFile(root / "dist" / "ed-up-1.2.6.zip") as archive:
                assert archive.read("FIDELITYFX-SDK-DX11-LICENSE.txt") == ffx.read_bytes()
            ffx.unlink()
            assert package(root, "1.2.7", no_dlss=True) == 0
            with zipfile.ZipFile(root / "dist" / "ed-up-1.2.7.zip") as archive:
                assert "FIDELITYFX-SDK-DX11-LICENSE.txt" not in set(archive.namelist())

            # The release version check through package(): read before anything is
            # staged, so a refused release writes nothing -- dry run or not -- and
            # the message names the binary and what it is stamped.
            graphics, runtime = "edvr_openxr_graphics.dll", "edvr_openxr_runtime.dll"
            for label, override, needle in (
                    ("a dirty DLL", {graphics: stamp("v3.0.0-dirty")},
                     "d3d11.dll is stamped v3.0.0-dirty"),
                    ("a runtime from another release", {runtime: stamp("v2.9.9")},
                     "openvr/openvr_api.dll is stamped v2.9.9"),
                    ("a dev-build DLL", {graphics: stamp("v3.0.0-4-g0123abc")},
                     "d3d11.dll is stamped v3.0.0-4-g0123abc"),
                    ("an unstamped DLL", {graphics: None}, "d3d11.dll carries no version stamp")):
                stamps["override"] = {name: value for name, value in override.items()}
                for dry_run in (True, False):
                    try:
                        package(root, "3.0.0", no_dlss=True, dry_run=dry_run)
                        raise AssertionError("%s accepted (dry_run=%s)" % (label, dry_run))
                    except ValueError as error:
                        assert needle in str(error) and "3.0.0" in str(error), (label, str(error))
                assert not (root / "dist" / "ed-up-3.0.0.zip").exists(), "a refused release wrote: " + label
                assert not (root / "dist" / "ed-up-launcher-linux-3.0.0.zip").exists()
                assert not (root / "dist" / ".edvr-launcher-linux-3.0.0.zip.tmp").exists()
                assert not (root / "dist" / ".edvr-stage-3.0.0").exists(), "a refused release staged: " + label
                assert not (root / "dist" / "ed-up-3.0.0").exists(), "a refused release staged: " + label
            stamps["override"] = {}
            assert package(root, "3.0.0", no_dlss=True, dry_run=True) == 0
            assert not (root / "dist" / "ed-up-3.0.0.zip").exists()
            assert not (root / "dist" / "ed-up-launcher-linux-3.0.0.zip").exists()
            assert not (root / "dist" / ".edvr-launcher-linux-3.0.0.zip.tmp").exists()
            assert package(root, "3.0.0", no_dlss=True) == 0 and (root / "dist" / "ed-up-3.0.0.zip").is_file()

            # One release: there is no flat archive, and --profile is no longer an option.
            # The manual-install archive carries both settings files.
            with zipfile.ZipFile(root / "dist" / "ed-up-1.2.7.zip") as archive:
                assert "edup-flat.ini" in set(archive.namelist()) and "edup.ini" in set(archive.namelist())
            refusal = io.StringIO()  # argparse's usage text: expected, so not echoed raw
            try:
                with contextlib.redirect_stderr(refusal):
                    main(["1.2.8", "--root", str(root), "--profile", "flat"])
                raise AssertionError("--profile flat accepted")
            except SystemExit as error:
                assert error.code == 2
                assert "unrecognized arguments: --profile flat" in refusal.getvalue()
                print("expected-error: argparse refused --profile flat (exit 2)")
            assert not (root / "dist" / "ed-up-flat-1.2.8.zip").exists()
            xess_files = ["libxess.dll", "INTEL-XESS-LICENSE.txt", "INTEL-XESS-THIRD-PARTY.txt",
                          "libxess_fg.dll", "libxell.dll"]
            for name in xess_files:
                (root / "build" / name).write_bytes(("XeSS fixture " + name).encode("ascii"))
            assert package(root, "3.0.3", no_dlss=True) == 0
            with zipfile.ZipFile(root / "dist" / "ed-up-3.0.3.zip") as archive:
                for name in xess_files:
                    assert archive.read(name) == (root / "build" / name).read_bytes()

            # The split assets and the unsigned manifests, beside the two archives.
            old_epoch = os.environ.get("SOURCE_DATE_EPOCH")
            os.environ["SOURCE_DATE_EPOCH"] = "1794000000"
            dist = root / "dist"
            dlss_names = {"nvngx_dlss.dll", "NVIDIA-DLSS-LICENSE.txt"}
            xess_names = set(xess_files)
            fsr4_files = [AMD_LOADER, AMD_UPSCALER, AMD_LICENSE]
            fsr4_names = set(fsr4_files)
            core_names = {"d3d11.dll", "openvr/openvr_api.dll", "openvr/openxr_loader.dll",
                          "openvr/OPENXR-LOADER-LICENSE.txt", "edup.ini", "edup-flat.ini",
                          "edup_profile.ini", "LICENSE.txt", "DXBC-HASH-LICENSE.txt", "MINIZ-LICENSE.txt",
                          "DITTOSR-LICENSE.txt", "DITTOSR-GSR-LICENSE.txt", LAUNCHER_LICENSE_NAME}

            def snapshot():
                return {path.relative_to(dist).as_posix(): (path.read_bytes() if path.is_file() else None)
                        for path in dist.rglob("*")}

            def split_assets(directory):
                return {kind: sorted(p.name for p in directory.glob("ed-up-%s-*.zip" % kind))
                        for kind in ("dlss", "xess", "fsr4")}

            def members(path):
                with zipfile.ZipFile(path) as opened:
                    return set(opened.namelist())

            before = snapshot()
            assert package(root, "4.0.0", no_dlss=True, dry_run=True) == 0
            assert snapshot() == before, "a dry run wrote under dist"
            assert package(root, "4.0.0", no_dlss=True) == 0
            core = dist / "ed-up-core-4.0.0.zip"
            found = split_assets(dist)
            assert len(found["dlss"]) == 1 and len(found["xess"]) == 1 and len(found["fsr4"]) == 1, found
            dlss_zip, xess_zip = dist / found["dlss"][0], dist / found["xess"][0]
            fsr4_zip = dist / found["fsr4"][0]
            assert members(core) == core_names, members(core)
            assert members(dlss_zip) == dlss_names and members(xess_zip) == xess_names
            assert members(fsr4_zip) == fsr4_names
            assert not list(dist.rglob("*.sig")), "packaging wrote a signature"
            assert not [p for p in dist.iterdir() if p.name.startswith(".")], "a temporary was left"
            # The two archives keep their member lists.
            with zipfile.ZipFile(dist / "ed-up-4.0.0.zip") as archive:
                assert set(archive.namelist()) == core_names | dlss_names | xess_names | fsr4_names | {
                    "README.txt", "openvr/READ-ME-FIRST.txt"}
            assert members(dist / "ed-up-launcher-linux-4.0.0.zip") == {
                LAUNCHER_ASSET, LAUNCHER_LINUX_WRAPPER, LINUX_EPIC_LIBRARY, LAUNCHER_LINUX_SH,
                LAUNCHER_LINUX_PROTONTRICKS, LAUNCHER_LINUX_README, LAUNCHER_LINUX_DESKTOP}
            # The manifest: valid, ASCII, LF, the real hashes, and the launcher the release carries.
            manifest_bytes = (dist / MANIFEST).read_bytes()
            assert manifest_bytes.decode("ascii") and b"\r" not in manifest_bytes and manifest_bytes.endswith(b"\n")
            parsed, problems = sign_manifest.load_manifest(manifest_bytes)
            assert problems == [], problems
            assert (parsed["schema"], parsed["version"], parsed["build"], parsed["tag"], parsed["issued"]) == (
                sign_manifest.MANIFEST_SCHEMA, "4.0.0", "v4.0.0", "v4.0.0", 1794000000)
            assert "min_launcher" not in parsed
            assert parsed["launcher"] == {"version": "0.1.0", "asset": LAUNCHER_ASSET,
                                          "sha256": hashlib.sha256(b"launcher exe").hexdigest(), "size": 12}
            assert (dist / LAUNCHER_ASSET).read_bytes() == b"launcher exe"
            assert [asset["name"] for asset in parsed["assets"]] == [core.name, dlss_zip.name, xess_zip.name, fsr4_zip.name]
            assert [entry["id"] for entry in parsed["files"]] == [file.id for file in FILES
                                                                 if file.group != "edhm" and file.id != "reflex_license"]
            # Pin v0.22.x compatibility: ed-up-manifest-v2.json is strictly schema 2 and stays
            # byte-for-byte identical whether or not the optional EDHM_2DMigoto asset is staged.
            v2_without_edhm = (dist / V2_MANIFEST).read_bytes()
            v2_parsed, v2_problems = sign_manifest.load_manifest_v2(v2_without_edhm)
            assert v2_problems == [] and v2_parsed["schema"] == 2, v2_problems
            # Stage EDHM_2DMigoto with notices: schema 3 adds ed-up-edhm-*.zip and its 3 entries,
            # while ed-up-manifest-v2.json stays completely unchanged for v0.22.x launchers.
            (root / "build" / "d3d11_edhm.dll").write_bytes(b"2dmigoto runtime")
            try:
                package(root, "4.0.0", no_dlss=True, dry_run=True)
                raise AssertionError("EDHM_2DMigoto accepted without license notices")
            except ValueError:
                pass
            (root / "build" / "EDHM-2DMIGOTO-LICENSE.txt").write_bytes(b"GPLv3 text")
            (root / "build" / "EDHM-2DMIGOTO-THIRD-PARTY.txt").write_bytes(b"PCRE2 + DirectXTK notices")
            try:
                package(root, "4.0.0", no_dlss=True, dry_run=True)
                raise AssertionError("EDHM_2DMigoto accepted without Corresponding Source archive")
            except ValueError:
                pass
            (root / "build" / EDHM_SOURCE_ARCHIVE).write_bytes(b"pinned GPLv3 corresponding source tarball")
            assert package(root, "4.0.0", no_dlss=True) == 0
            assert (dist / EDHM_SOURCE_ARCHIVE).read_bytes() == b"pinned GPLv3 corresponding source tarball"
            sums_edhm = (dist / SUMS_NAME).read_text(encoding="ascii")
            assert (hashlib.sha256(b"pinned GPLv3 corresponding source tarball").hexdigest() + "  " + EDHM_SOURCE_ARCHIVE) in sums_edhm
            assert (dist / V2_MANIFEST).read_bytes() == v2_without_edhm, "ed-up-manifest-v2.json changed when EDHM was added!"
            v3_with_edhm, v3_problems = sign_manifest.load_manifest((dist / MANIFEST).read_bytes())
            assert v3_problems == [], v3_problems
            assert [entry["id"] for entry in v3_with_edhm["files"]] == [file.id for file in FILES if file.id != "reflex_license"]
            v3_by_id = {entry["id"]: entry for entry in v3_with_edhm["files"]}
            assert v3_by_id["edhm_2dmigoto"]["existing"] == "opt_in"
            assert v3_by_id["edhm_2dmigoto"]["when"] == {"option": "edhm_2dmigoto"}
            assert v3_by_id["edhm_2dmigoto"]["target"] == {"root": "game", "path": "d3d11_edhm.dll"}
            # Golden schema-2 structural pin matching main's v0.22.x manifest contract:
            # exact top-level keys, per-file schema-2 descriptors (id, target, when, existing),
            # and strictly non-EDHM assets so v0.22.x launchers cannot break over time.
            assert set(v2_parsed.keys()) == {"schema", "version", "tag", "build", "issued", "launcher", "assets", "files"}
            golden_v2_descriptors = [
                ("graphics", {"root": "game", "path": "d3d11.dll"}, {"profile": ["vr", "flat"]}, "chain"),
                ("runtime", {"root": "openvr", "path": "openvr_api.dll"}, {"profile": ["vr"]}, "runtime"),
                ("openxr_loader", {"root": "openvr", "path": "openxr_loader.dll"}, {"profile": ["vr"]}, "replace"),
                ("openxr_license", {"root": "openvr", "path": "OPENXR-LOADER-LICENSE.txt"}, {"profile": ["vr"]}, "replace"),
                ("settings_vr", {"root": "game", "path": "edvr.ini"}, {"profile": ["vr"]}, "settings"),
                ("settings_flat", {"root": "game", "path": "edvr-flat.ini"}, {"profile": ["flat"]}, "settings"),
                ("dittosr_license", {"root": "game", "path": "DITTOSR-LICENSE.txt"}, {"profile": ["vr", "flat"]}, "owned"),
                ("dittosr_gsr_license", {"root": "game", "path": "DITTOSR-GSR-LICENSE.txt"}, {"profile": ["vr", "flat"]}, "owned"),
                ("dlss", {"root": "game", "path": "nvngx_dlss.dll"}, {"adapter": "nvidia"}, "owned"),
                ("xess", {"root": "game", "path": "libxess.dll"}, None, "owned"),
                ("xess_license", {"root": "game", "path": "INTEL-XESS-LICENSE.txt"}, None, "owned"),
                ("xess_third_party", {"root": "game", "path": "INTEL-XESS-THIRD-PARTY.txt"}, None, "owned"),
                ("xess_fg", {"root": "game", "path": "libxess_fg.dll"}, {"profile": ["flat"]}, "owned"),
                ("xess_ll", {"root": "game", "path": "libxell.dll"}, {"profile": ["flat"]}, "owned"),
                ("fsr4_loader", {"root": "game", "path": "amd_fidelityfx_loader_dx12.dll"}, None, "owned"),
                ("fsr4_upscaler", {"root": "game", "path": "amd_fidelityfx_upscaler_dx12.dll"}, None, "owned"),
                ("fsr4_license", {"root": "game", "path": "AMD-FIDELITYFX-LICENSE.txt"}, None, "owned"),
            ]
            assert [(e["id"], e["target"], e.get("when"), e["existing"]) for e in v2_parsed["files"]] == golden_v2_descriptors
            assert all("edhm" not in a["name"] for a in v2_parsed["assets"])
            assert sign_manifest.verify_directory(dist, allow_unsigned=True, out=lambda line: None)
            for name in ("d3d11_edhm.dll", "EDHM-2DMIGOTO-LICENSE.txt", "EDHM-2DMIGOTO-THIRD-PARTY.txt", EDHM_SOURCE_ARCHIVE):
                (root / "build" / name).unlink()
            assert package(root, "4.0.0", no_dlss=True) == 0
            assert "edup_profile.ini" not in {entry["path"] for entry in parsed["files"]}
            by_id = {entry["id"]: entry for entry in parsed["files"]}
            assert by_id["graphics"]["existing"] == "chain" and by_id["graphics"]["when"] == {"profile": ["vr", "flat"]}
            assert by_id["runtime"]["target"] == {"root": "openvr", "path": "openvr_api.dll"}
            # Launchers v0.22.0-v0.22.3 (install_manifest.cpp targetProblem / checkFiles) refuse a settings
            # file that does not target game edvr.ini (vr) or edvr-flat.ini (flat), which would refuse the
            # whole update. The member names inside the zip may change; these targets may not.
            assert by_id["settings_vr"]["target"] == {"root": "game", "path": "edvr.ini"}
            assert by_id["settings_flat"]["target"] == {"root": "game", "path": "edvr-flat.ini"}
            assert by_id["settings_vr"]["when"] == {"profile": ["vr"]} and by_id["settings_flat"]["when"] == {"profile": ["flat"]}
            legacy_reserved = ("edvr_install/", "edvr_backup/")
            legacy_written = {"edvr_profile.ini", "edvr_openxr.ini", "openvr_api_orig.dll"}
            for entry in parsed["files"]:
                folded = entry["target"]["path"].lower()
                assert not folded.startswith(legacy_reserved) and folded not in legacy_written, entry
                assert not folded.endswith(".base"), entry
            assert by_id["dlss"]["when"] == {"adapter": "nvidia"} and "when" not in by_id["xess"]
            # The schema-1 bridge for launcher 0.1.0: valid under that release's rules, it sends that
            # launcher to this release's, and it lists the same bytes the schema-2 manifest does.
            v2_current, _ = sign_manifest.load_manifest_v2((dist / V2_MANIFEST).read_bytes())
            bridge_bytes = (dist / BRIDGE).read_bytes()
            assert bridge_bytes.decode("ascii") and b"\r" not in bridge_bytes and bridge_bytes.endswith(b"\n")
            bridge, problems = sign_manifest.load_bridge(bridge_bytes)
            assert problems == [] and sign_manifest.validate_manifest_v1(bridge) == [], problems
            assert (bridge["schema"], bridge["version"], bridge["build"], bridge["tag"], bridge["issued"]) == (
                1, "4.0.0", "v4.0.0", "v4.0.0", 1794000000)
            assert bridge["min_launcher"] == bridge["launcher"]["version"] == parsed["launcher"]["version"]
            assert bridge["launcher"] == parsed["launcher"] and bridge["launcher"]["asset"] == LAUNCHER_ASSET
            assert bridge["assets"] == v2_current["assets"]
            assert sign_manifest.bridge_agreement(bridge, v2_current) == []
            assert {entry["item"] for entry in bridge["files"]} <= set(sign_manifest.ITEMS)
            assert [entry["item"] for entry in bridge["files"]] == [
                item for item in sign_manifest.ITEMS if item in {
                    sign_manifest.BRIDGE_ITEM_OF_FILE[entry["id"]] for entry in parsed["files"]
                    if entry["id"] in sign_manifest.BRIDGE_ITEM_OF_FILE}]
            assert {entry["path"] for entry in bridge["files"]} == {
                entry["path"] for entry in parsed["files"] if entry["id"] in sign_manifest.BRIDGE_ITEM_OF_FILE}
            assert sign_manifest.load_manifest(bridge_bytes)[1], "the schema-2 reader must refuse the bridge"
            assert by_id["xess_fg"]["when"] == {"profile": ["flat"]} and by_id["xess_ll"]["when"] == {"profile": ["flat"]}
            assert by_id["xess_fg"]["asset"] == by_id["xess"]["asset"] == by_id["xess_ll"]["asset"]
            # AMD's runtime: always listed, no condition, owned like XeSS's, one zip, and none of it in the schema-1 bridge.
            assert all(by_id[i]["existing"] == "owned" and "when" not in by_id[i] and by_id[i]["asset"] == fsr4_zip.name
                       for i in ("fsr4_loader", "fsr4_upscaler", "fsr4_license"))
            assert not {"fsr4_loader", "fsr4_upscaler", "fsr4_license"} & set(sign_manifest.BRIDGE_ITEM_OF_FILE)
            lines = []
            assert sign_manifest.verify_directory(dist, allow_unsigned=True, out=lines.append), lines
            assert not sign_manifest.verify_directory(dist, out=lambda line: None), "unsigned dist verified"
            dlss = next(entry for entry in parsed["files"] if entry["id"] == "dlss")
            assert dlss["asset"] == dlss_zip.name and dlss["path"] == "nvngx_dlss.dll"
            # Two runs give the same bytes, and a new version keeps the DLSS and XeSS names.
            first = {path: path.read_bytes() for path in (core, dlss_zip, xess_zip, fsr4_zip, dist / MANIFEST, dist / BRIDGE)}
            assert package(root, "4.0.0", no_dlss=True) == 0
            assert all(path.read_bytes() == data for path, data in first.items()), "packaging is not deterministic"
            assert package(root, "4.0.1", no_dlss=True) == 0
            assert split_assets(dist) == found and (dist / "ed-up-core-4.0.1.zip").is_file()
            assert dlss_zip.read_bytes() == first[dlss_zip] and xess_zip.read_bytes() == first[xess_zip]
            assert json.loads((dist / MANIFEST).read_text(encoding="ascii"))["version"] == "4.0.1"
            # A build without AMD's runtime is refused whole, naming what is missing, and writes nothing; an empty
            # licence is refused too. The files return afterwards.
            for victim in (AMD_LOADER, AMD_UPSCALER, AMD_LICENSE):
                held = (root / "build" / victim).read_bytes()
                (root / "build" / victim).unlink()
                for dry in (True, False):
                    before_refusal = snapshot()
                    try:
                        package(root, "4.0.1", no_dlss=True, dry_run=dry)
                        raise AssertionError("a release without %s was packaged" % victim)
                    except ValueError as error:
                        assert "no AMD FSR 4 runtime" in str(error) and victim in str(error), str(error)
                        print("expected-error: " + str(error).splitlines()[1].strip()[:96])
                    assert snapshot() == before_refusal, "a refused release wrote under dist"
                (root / "build" / victim).write_bytes(held)
            held = (root / "build" / AMD_LICENSE).read_bytes()
            (root / "build" / AMD_LICENSE).write_bytes(b"   ")
            try:
                package(root, "4.0.1", no_dlss=True, dry_run=True)
                raise AssertionError("an empty AMD licence was packaged")
            except ValueError as error:
                assert "licence must travel" in str(error), str(error)
            (root / "build" / AMD_LICENSE).write_bytes(held)
            # PCL is incorporated into graphics, so its exact SDK notice must
            # travel through both the manual archive and launcher manifest.
            # A leftover notice alone must never enable it for a later build.
            graphics = root / "build" / "edvr_openxr_graphics.dll"
            graphics_before = graphics.read_bytes()
            reflex_notice = root / "build" / fetch_reflex.LICENSE_NAME
            reflex_payload = b"NVIDIA Reflex SDK fixture license"
            reflex_pin = fetch_reflex.FILES[fetch_reflex.LICENSE]
            fetch_reflex.FILES[fetch_reflex.LICENSE] = (len(reflex_payload), hashlib.sha256(reflex_payload).hexdigest())
            try:
                reflex_notice.write_bytes(b"stale notice")
                assert fetch_reflex.LICENSE_NAME not in {name for _, name in _files(root, True)}
                graphics.write_bytes(graphics_before + fetch_reflex.PCL_BINARY_MARKER)
                for invalid in (b"stale notice", None):
                    if invalid is None:
                        reflex_notice.unlink()
                    else:
                        reflex_notice.write_bytes(invalid)
                    for dry in (True, False):
                        before_refusal = snapshot()
                        try:
                            package(root, "4.0.1", no_dlss=True, dry_run=dry)
                            raise AssertionError("PCL build without the pinned notice was packaged")
                        except ValueError as error:
                            assert "PCL-enabled graphics requires" in str(error), str(error)
                        assert snapshot() == before_refusal
                reflex_notice.write_bytes(reflex_payload)
                before_dry = snapshot()
                assert package(root, "4.0.1", no_dlss=True, dry_run=True) == 0
                assert snapshot() == before_dry
                assert package(root, "4.0.1", no_dlss=True) == 0
                for archive_name in ("ed-up-4.0.1.zip", "ed-up-core-4.0.1.zip"):
                    with zipfile.ZipFile(dist / archive_name) as archive:
                        assert archive.read(fetch_reflex.LICENSE_NAME) == reflex_payload
                for manifest_name in (MANIFEST, V2_MANIFEST):
                    pcl_manifest = json.loads((dist / manifest_name).read_text(encoding="ascii"))
                    entry = next(item for item in pcl_manifest["files"] if item["id"] == "reflex_license")
                    assert entry["target"] == {"root": "game", "path": fetch_reflex.LICENSE_NAME}
                    assert entry["sha256"] == hashlib.sha256(reflex_payload).hexdigest()
                    assert entry["existing"] == "replace", "a conflicting Reflex notice must be backed up and replaced"
                graphics.write_bytes(graphics_before)
                assert package(root, "4.0.1", no_dlss=True) == 0
                with zipfile.ZipFile(dist / "ed-up-core-4.0.1.zip") as archive:
                    assert fetch_reflex.LICENSE_NAME not in archive.namelist()
            finally:
                graphics.write_bytes(graphics_before)
                fetch_reflex.FILES[fetch_reflex.LICENSE] = reflex_pin
                if reflex_notice.exists(): reflex_notice.unlink()
            # A changed runtime gets a new name and the old one goes.
            dlss_dll = root / "build" / "nvngx_dlss.dll"
            kept = dlss_dll.read_bytes()
            dlss_dll.write_bytes(b"another DLSS runtime")
            assert package(root, "4.0.1", no_dlss=True) == 0
            renamed = split_assets(dist)
            assert len(renamed["dlss"]) == 1 and renamed["dlss"] != found["dlss"] and renamed["xess"] == found["xess"]
            assert sign_manifest.verify_directory(dist, allow_unsigned=True, out=lambda line: None)
            # No DLSS runtime in the tree: no DLSS asset and no dlss file.
            dlss_dll.unlink(); notice.unlink()
            assert package(root, "4.0.2", no_dlss=True) == 0
            assert split_assets(dist)["dlss"] == [] and split_assets(dist)["xess"] == found["xess"]
            parsed = json.loads((dist / MANIFEST).read_text(encoding="ascii"))
            assert "dlss" not in {entry["id"] for entry in parsed["files"]}
            assert all("dlss" not in asset["name"] for asset in parsed["assets"])
            assert sign_manifest.verify_directory(dist, allow_unsigned=True, out=lambda line: None)
            with zipfile.ZipFile(dist / "ed-up-4.0.2.zip") as archive:
                assert not dlss_names & set(archive.namelist())
            dlss_dll.write_bytes(kept)
            notice.write_bytes(b"NVIDIA runtime notice")
            # A failed publish puts the earlier split assets back.
            before = snapshot()
            old_replace = os.replace
            target = dist / "ed-up-core-4.0.3.zip"

            def fail_core_publish(source, destination):
                if Path(destination) == target:
                    raise OSError("simulated split asset publish failure")
                return old_replace(source, destination)

            os.replace = fail_core_publish
            try:
                try:
                    package(root, "4.0.3", no_dlss=True)
                    raise AssertionError("failed split publish accepted")
                except OSError as error:
                    assert "simulated split asset" in str(error)
            finally:
                os.replace = old_replace
            after = snapshot()
            assert {k: v for k, v in after.items() if not k.startswith("ed-up-4.0.3")} == \
                {k: v for k, v in before.items() if not k.startswith("ed-up-4.0.3")}, "a failed publish changed dist"
            assert not target.exists() and not [p for p in dist.iterdir() if p.name.startswith(".")]
            # The launcher exe is listed and copied.
            assert package(root, "4.0.4", no_dlss=True) == 0
            parsed = json.loads((dist / MANIFEST).read_text(encoding="ascii"))
            assert parsed["launcher"] == {"version": "0.1.0", "asset": LAUNCHER_ASSET,
                                          "sha256": hashlib.sha256(b"launcher exe").hexdigest(), "size": 12}
            assert (dist / LAUNCHER_ASSET).read_bytes() == b"launcher exe"
            assert sign_manifest.verify_directory(dist, allow_unsigned=True, out=lambda line: None)
            header.write_text("// no version here\n", encoding="ascii")
            try:
                package(root, "4.0.5", no_dlss=True, dry_run=True)
                raise AssertionError("launcher without a version accepted")
            except ValueError as error:
                assert "launcher version" in str(error)
            header.write_text('inline constexpr const char* kLauncherVersion = "0.1.0";\n', encoding="ascii")

            # The launcher is required, and a bad one is refused, each for its own reason.
            def refused_launcher(label, needle):
                try:
                    package(root, "4.0.6", no_dlss=True, dry_run=True)
                except ValueError as error:
                    assert needle in str(error), (label, str(error))
                    return str(error)
                raise AssertionError("accepted: " + label)

            launcher_exe = root / "build" / LAUNCHER_ASSET
            launcher_exe.unlink()
            print("expected-error: " + refused_launcher("no launcher", "ed-up-launcher.exe is missing").splitlines()[0])
            launcher_exe.write_bytes(b"launcher exe")
            stamps["override"][LAUNCHER_ASSET] = {"FileVersion": "0.0.9", "ProductVersion": "0.1.0"}
            print("expected-error: " + refused_launcher("stale launcher version", "FileVersion is 0.0.9").splitlines()[1].strip())
            stamps["override"][LAUNCHER_ASSET] = None
            refused_launcher("launcher without a version resource", "FileVersion is None")
            del stamps["override"][LAUNCHER_ASSET]
            for resource_id in (100, 101, 102, 111):
                launcher_resources[resource_id] = b"payload"
                refused_launcher("launcher with resource %d" % resource_id, "carries resource %d" % resource_id)
                del launcher_resources[resource_id]
            good_licence = launcher_resources.pop(LAUNCHER_LICENSE_RESOURCE)
            refused_launcher("launcher without the licence", "does not carry resource 120")
            launcher_resources[LAUNCHER_LICENSE_RESOURCE] = good_licence + b" "
            refused_launcher("launcher with another licence", "resource 120 differs from third_party/min_ed_launcher/LICENSE")
            launcher_resources[LAUNCHER_LICENSE_RESOURCE] = good_licence
            good_edhm = launcher_resources.pop(EDHM_LICENSE_RESOURCE)
            refused_launcher("launcher without EDHM notice", "does not carry resource 121")
            launcher_resources[EDHM_LICENSE_RESOURCE] = good_edhm + b" "
            refused_launcher("launcher with wrong EDHM notice", "resource 121 differs from third_party/edhm_2dmigoto_notice/NOTICE.txt")
            launcher_resources[EDHM_LICENSE_RESOURCE] = good_edhm
            good_gpl = launcher_resources.pop(EDHM_GPL_RESOURCE)
            refused_launcher("launcher without EDHM GPLv3", "does not carry resource 122")
            launcher_resources[EDHM_GPL_RESOURCE] = good_gpl + b" "
            refused_launcher("launcher with wrong EDHM GPLv3", "resource 122 differs from third_party/edhm_2dmigoto_notice/LICENSE.GPL.txt")
            launcher_resources[EDHM_GPL_RESOURCE] = good_gpl
            rfc = sign_manifest.RFC_PUBLIC.lower()
            real_pair = [k for k in re.findall(r'"([0-9a-f]{128})"', real_keys_text)]
            assert len(real_pair) == 2 and real_pair[0] != rfc and real_pair[1] != rfc, "the repository's own keys"
            keys_header.write_text('inline constexpr const char* kUpdatePublicKeys[] = {"%s", "%s", nullptr};\n'
                                   % (real_pair[0], rfc), encoding="ascii")
            print("expected-error: " + refused_launcher("the test key", "public test key").splitlines()[1].strip())
            keys_header.write_text('inline constexpr const char* kUpdatePublicKeys[] = {"%s", nullptr};\n' % real_pair[0],
                                   encoding="ascii")
            refused_launcher("one key", "lists 1 keys")
            keys_header.write_text('inline constexpr const char* kUpdatePublicKeys[] = {"%s", "%s", nullptr};\n'
                                   % (real_pair[0], real_pair[0]), encoding="ascii")
            refused_launcher("the same key twice", "same key twice")
            keys_header.write_text(real_keys_text, encoding="utf-8")
            assert package(root, "4.0.6", no_dlss=True, dry_run=True) == 0   # and the good one passes again

            # AMD's DLLs keep AMD's own Authenticode signature: no signing step of the build or of artifact_signing.py
            # names them (AMD's licence allows redistribution unmodified, and re-signing would modify them).
            for signing_text in ((ROOT / "build.bat").read_text(encoding="utf-8", errors="replace"),
                                 (ROOT / "tools" / "artifact_signing.py").read_text(encoding="utf-8")):
                for line in signing_text.splitlines():
                    if "artifact_signing.py sign" in line or "signtool" in line.lower():
                        assert "amd_fidelityfx" not in line.lower() and "fsr4" not in line.lower(), line
            # Every table entry is a legal target and the table passes the manifest's own rules, on a
            # manifest of nothing but the table.
            legal = {"schema": sign_manifest.MANIFEST_SCHEMA, "version": "1.0.0", "build": "b", "tag": "t",
                     "issued": 1,
                     "assets": [{"name": name + ".zip", "sha256": "0" * 64, "size": 1}
                                for name in ("core", "dlss", "xess", "fsr4", "edhm")],
                     "files": [manifest_file_entry(file, file.group + ".zip", b"x") for file in FILES]}
            assert sign_manifest.validate_manifest(legal) == [], sign_manifest.validate_manifest(legal)
            assert len({file.id for file in FILES}) == len(FILES)
            for file in FILES:
                assert sign_manifest.target_path_problem(file.id, file.path) is None, file
                assert file.root in sign_manifest.ROOTS and file.existing in sign_manifest.EXISTING, file
                assert file.group in _EXTRA_MEMBERS, file
            # The schema number is the one the C++ parser reads.
            found = re.search(r"kManifestSchema\s*=\s*(\d+)\s*;", ROOT.joinpath(
                "src", "installer", "install_manifest.h").read_text(encoding="utf-8"))
            assert found and int(found.group(1)) == sign_manifest.MANIFEST_SCHEMA, \
                "install_manifest.h's kManifestSchema and sign_manifest.MANIFEST_SCHEMA differ"
            if old_epoch is None:
                del os.environ["SOURCE_DATE_EPOCH"]
            else:
                os.environ["SOURCE_DATE_EPOCH"] = old_epoch
        finally:
            openxr_pe.native_exports, openxr_pe.native_graphics_exports = old_native, old_graphics
            fetch_openxr_loader.verify = old_verify
            globals()['_embedded_resource'] = old_resource
            globals()['_stamped_versions'] = old_stamps
    print("package_native: self-test passed"); return 0


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("version", nargs="?"); parser.add_argument("--root", type=Path, default=ROOT)
    parser.add_argument("--no-dlss", action="store_true",
                        help="allow a build without DLSS; a runtime and notice the build holds are still packed")
    parser.add_argument("--dry-run", action="store_true")
    parser.add_argument("--self-test", action="store_true")
    args = parser.parse_args(argv)
    if args.self_test: return self_test()
    return package(args.root, args.version, args.no_dlss, args.dry_run)


if __name__ == "__main__":
    try: raise SystemExit(main())
    except (OSError, ValueError, zipfile.BadZipFile) as exc:
        print("[edup] packaging failed: %s" % exc); raise SystemExit(1)
