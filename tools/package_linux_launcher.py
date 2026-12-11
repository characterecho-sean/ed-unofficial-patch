#!/usr/bin/env python3
"""Build installable Linux launchers from the existing ED-UP Windows launcher."""

import argparse
from datetime import datetime, timezone
import filecmp
import hashlib
import json
import mmap
import os
from pathlib import Path
import re
import runpy
import shutil
import subprocess
import sys
import tempfile
import time
from textwrap import dedent, fill
from xml.etree import ElementTree
from xml.sax.saxutils import escape

sys.dont_write_bytecode = True  # --dry-run must leave a clean checkout untouched.
from gen_installer_rc import launcher_icon_png  # noqa: E402
from package_native import LAUNCHER_ASSET, linux_wrapper_members, wrapper_missing_helpers  # noqa: E402
from sign_manifest import MANIFEST_NAME, SIGNATURE_NAME, header_keys, load_manifest, p256_verify, read_signature  # noqa: E402


ROOT = Path(__file__).resolve().parents[1]
APP_ID = "io.github.characterecho_sean.EDUP"
COMMAND = "ed-up-launcher"
APP_NAME = "ED-UP Launcher"
APP_SUMMARY = "Install and launch ED Unofficial Patch for Elite Dangerous"
APP_DESCRIPTION = (
    "Install, update, and repair ED Unofficial Patch for Elite Dangerous: Odyssey, then launch the game "
    "on a monitor or in a VR headset. ED-UP adds on-foot stereo VR, visual fixes, and support for "
    "DLSS, FSR, and XeSS upscaling."
)
HOMEPAGE = "https://github.com/characterecho-sean/ed-unofficial-patch"
WEBSITE = "https://characterecho-sean.github.io/ed-unofficial-patch"
APP_ICON_URL = WEBSITE + "/ed-up-launcher.png"
APP_SCREENSHOT = "ed-up-launcher-screenshot.png"
APP_URLS = {
    "homepage": HOMEPAGE,
    "bugtracker": HOMEPAGE + "/issues",
    "contact": "https://discord.gg/AWJ6djKKzr",
}
APP_DIR = Path("lib/ed-up-launcher")
INSTALLER = "installed-linux-launcher.py"
DESKTOP_WINDOW = "linux_desktop_window.py"
FLATPAK_ARCH = "x86_64"
FLATPAK_RUNTIME_VERSION = "25.08"
RUNTIME_REPO = "https://dl.flathub.org/repo/flathub.flatpakrepo"


def package_version(version):
    upstream, separator, prerelease = version.partition("-")
    if separator and re.fullmatch(r"[0-9]+\.[0-9]+\.[0-9]+", upstream):
        # AppStream and Debian both sort a tilde prerelease before the stable release.
        # Provide a Debian revision when the upstream prerelease contains a hyphen.
        revision = "-1" if "-" in prerelease else ""
        return upstream + "~" + prerelease + revision
    return version


def set_package_metadata(root, executable, timestamp):
    for path in (*root.rglob("*"), root):
        path.chmod(0o755 if path.is_dir() or path == executable else 0o644)
        os.utime(path, (timestamp, timestamp))


def stage_application(destination, launcher_data, version, *, flatpak, timestamp):
    """Write the app menu entry, matching artwork, and launcher payload."""
    library = destination / APP_DIR
    library.mkdir(parents=True)
    (library / LAUNCHER_ASSET).write_bytes(launcher_data)
    (library / "desktop-app-id").write_text(APP_ID, encoding="ascii")
    for source, name in (*linux_wrapper_members(ROOT),
                         (ROOT / "release" / INSTALLER, INSTALLER),
                         (ROOT / "release" / DESKTOP_WINDOW, DESKTOP_WINDOW), (ROOT / "LICENSE", "LICENSE")):
        shutil.copyfile(source, library / name)

    menu = destination / "share/applications" / (APP_ID + ".desktop")
    menu.parent.mkdir(parents=True)
    entry = COMMAND if flatpak else f"/usr/bin/{COMMAND}"
    executable_check = "" if flatpak else f"TryExec={entry}\n"
    menu.write_text(f"[Desktop Entry]\nType=Application\nName={APP_NAME}\n"
                    f"Comment=Launch ED Unofficial Patch\nExec={entry}\nIcon={APP_ID}\n"
                    f"{executable_check}Terminal=false\nCategories=Game;\n"
                    f"StartupNotify=true\nStartupWMClass={APP_ID}\n"
                    "Keywords=Elite Dangerous;EDUP;\n", encoding="utf-8")
    icon = destination / "share/icons/hicolor/128x128/apps" / (APP_ID + ".png")
    icon.parent.mkdir(parents=True)
    icon.write_bytes(launcher_icon_png())
    if flatpak:
        large_icon = destination / "share/icons/hicolor/256x256/apps" / icon.name
        large_icon.parent.mkdir(parents=True)
        large_icon.write_bytes(launcher_icon_png(256))

    metainfo = destination / "share/metainfo" / (APP_ID + ".metainfo.xml")
    metainfo.parent.mkdir(parents=True)
    metainfo_urls = {**APP_URLS, "vcs-browser": HOMEPAGE}
    urls = "\n".join(f'  <url type="{kind}">{escape(url)}</url>' for kind, url in metainfo_urls.items())
    release_date = datetime.fromtimestamp(timestamp, timezone.utc).date().isoformat()
    release_type = "stable" if re.fullmatch(r"[0-9]+\.[0-9]+\.[0-9]+", version) else "development"
    host_requirements = (
        "\n    <p>Requires an installation of Elite Dangerous: Odyssey, Python 3, and the game's configured "
        "Proton or Wine runner on the host. This package starts the launcher on the host to use that setup, "
        "so it is not sandboxed.</p>"
        if flatpak else ""
    )
    screenshots = f"""
  <screenshots>
    <screenshot type="default">
      <image type="source" width="742" height="810">{escape(WEBSITE + '/' + APP_SCREENSHOT)}</image>
      <caption>Install and repair ED Unofficial Patch</caption>
    </screenshot>
  </screenshots>""" if flatpak else ""
    metainfo.write_text(f"""<?xml version="1.0" encoding="UTF-8"?>
<component type="desktop-application">
  <id>{APP_ID}</id>
  <name>{escape(APP_NAME)}</name>
  <summary>{escape(APP_SUMMARY)}</summary>
  <metadata_license>CC0-1.0</metadata_license>
  <project_license>MIT</project_license>
  <developer id="io.github.characterecho_sean">
    <name>ED-UP contributors</name>
  </developer>
  <description>
    <p>{escape(APP_DESCRIPTION)}</p>{host_requirements}
  </description>
  <launchable type="desktop-id">{APP_ID}.desktop</launchable>{screenshots}
  <content_rating type="oars-1.1" />
  <releases>
    <release version="{package_version(version)}" date="{release_date}" type="{release_type}">
      <url type="details">{escape(HOMEPAGE)}/releases</url>
    </release>
  </releases>
{urls}
</component>
""", encoding="utf-8")

    binary = destination / "bin" / COMMAND
    binary.parent.mkdir()
    if flatpak:
        shutil.copyfile(ROOT / "release/ed-up-flatpak-launcher.sh", binary)
    else:
        binary.write_text(f'#!/bin/sh\nexec /usr/bin/python3 /usr/{APP_DIR}/{INSTALLER} "$@"\n', encoding="utf-8")


def build_deb(tree, output, launcher_data, version, timestamp):
    stage_application(tree / "usr", launcher_data, version, flatpak=False, timestamp=timestamp)
    # Ubuntu App Center matches installed Debian packages to its AppStream catalog.
    catalog = tree / "usr/share/swcatalog/yaml" / (COMMAND + ".yml")
    catalog.parent.mkdir(parents=True)
    # JSON string literals are also YAML scalars. Keep DEP-11 URL types compatible
    # with older software centers that accept a fixed list of values.
    urls = "\n".join(f"  {kind}: {json.dumps(url)}" for kind, url in APP_URLS.items())
    catalog.write_text(f"""---
File: DEP-11
Version: '1.0'
Origin: {COMMAND}
---
Type: desktop-application
ID: {APP_ID}
Package: {COMMAND}
Name:
  C: {json.dumps(APP_NAME, ensure_ascii=False)}
Summary:
  C: {json.dumps(APP_SUMMARY, ensure_ascii=False)}
Description:
  C: {json.dumps('<p>' + escape(APP_DESCRIPTION) + '</p>', ensure_ascii=False)}
ProjectLicense: MIT
Categories:
- Game
Url:
{urls}
Icon:
  stock: {APP_ID}
  remote:
  - url: {json.dumps(APP_ICON_URL)}
    width: 128
    height: 128
Launchable:
  desktop-id:
  - {APP_ID}.desktop
""", encoding="utf-8")
    # Debian counts each staged directory and rounds each file up to a KiB.
    installed_size = 1 + sum(
        1 if path.is_dir() else (path.stat().st_size + 1023) // 1024 for path in tree.rglob("*")
    )
    control = tree / "DEBIAN/control"
    control.parent.mkdir()
    description = fill(APP_DESCRIPTION, width=78, initial_indent=" ", subsequent_indent=" ")
    control.write_text(f"Package: {COMMAND}\nVersion: {package_version(version)}\nArchitecture: amd64\n"
                       "Maintainer: ED-UP contributors\nSection: games\nPriority: optional\nDepends: python3\n"
                       "Recommends: zenity | kdialog, libxres1\n"
                       f"Installed-Size: {installed_size}\nHomepage: {HOMEPAGE}\n"
                       f"Description: {APP_SUMMARY}\n{description}\n", encoding="utf-8")
    set_package_metadata(tree, tree / "usr/bin" / COMMAND, timestamp)
    subprocess.run(["dpkg-deb", "--root-owner-group", "--build", str(tree), str(output)],
                   env=dict(os.environ, SOURCE_DATE_EPOCH=str(timestamp)), check=True)


def build_flatpak(tree, output, launcher_data, version, timestamp):
    files = tree / "files"
    stage_application(files, launcher_data, version, flatpak=True, timestamp=timestamp)
    (tree / "var").mkdir()
    runtime_ref = f"{FLATPAK_ARCH}/{FLATPAK_RUNTIME_VERSION}"
    (tree / "metadata").write_text(f"[Application]\nname={APP_ID}\n"
                                   f"runtime=org.freedesktop.Platform/{runtime_ref}\n"
                                   f"sdk=org.freedesktop.Sdk/{runtime_ref}\n", encoding="utf-8")
    # Software centers and flatpak info read the composed catalog from the
    # deployment. The source MetaInfo alone does not supply that catalog.
    app_info = files / "share/app-info"
    metainfo = files / "share/metainfo" / (APP_ID + ".metainfo.xml")
    subprocess.run(["appstreamcli", "validate", "--no-net", "--strict", str(metainfo)], check=True)
    subprocess.run(["appstreamcli", "compose", "--no-net", "--prefix=/", f"--origin={APP_ID}",
                    f"--result-root={files}", f"--data-dir={app_info / 'xmls'}",
                    f"--icons-dir={app_info / 'icons/flatpak'}", f"--components={APP_ID}", str(files)], check=True)
    if not (app_info / "xmls" / (APP_ID + ".xml.gz")).is_file():
        raise ValueError("AppStream Compose did not generate the launcher catalog")
    if not (app_info / "icons/flatpak/128x128" / (APP_ID + ".png")).is_file():
        raise ValueError("AppStream Compose did not generate the launcher catalog icon")

    set_package_metadata(tree, files / "bin" / COMMAND, timestamp)
    subprocess.run(["flatpak", "build-finish", "--no-inherit-permissions", f"--command={COMMAND}",
                    "--talk-name=org.freedesktop.Flatpak", str(tree)], check=True)
    repo = tree.parent / "repo"
    arch = f"--arch={FLATPAK_ARCH}"
    built_at = datetime.fromtimestamp(timestamp, timezone.utc).isoformat()
    subprocess.run(["flatpak", "build-export", arch, f"--timestamp={built_at}", str(repo), str(tree), "stable"],
                   check=True)
    subprocess.run(["flatpak", "build-bundle", arch, f"--runtime-repo={RUNTIME_REPO}", str(repo),
                    str(output), APP_ID, "stable"], check=True)


def release_launcher(directory, version):
    data = (directory / MANIFEST_NAME).read_bytes()
    signature_path = directory / SIGNATURE_NAME
    signed = signature_path.exists() or signature_path.is_symlink()
    if signed:
        try:
            signature = read_signature(signature_path.read_text(encoding="ascii"))
        except UnicodeDecodeError:
            raise ValueError(f"invalid {SIGNATURE_NAME}") from None
        if signature is None or not any(p256_verify(key, data, signature) for key in header_keys()):
            raise ValueError(f"{SIGNATURE_NAME} does not verify against a release key")
    manifest, problems = load_manifest(data)
    if problems:
        raise ValueError(f"invalid {MANIFEST_NAME}: " + "\n  ".join(problems))
    if manifest["version"] != version:
        raise ValueError(f"release version {manifest['version']} in {MANIFEST_NAME} does not match {version}")
    launcher = manifest.get("launcher")
    if launcher is None or launcher["asset"] != LAUNCHER_ASSET:
        raise ValueError(f"{MANIFEST_NAME} must name {LAUNCHER_ASSET} as its launcher asset")
    exe = directory / LAUNCHER_ASSET
    launcher_data = exe.read_bytes()
    if len(launcher_data) != launcher["size"] or hashlib.sha256(launcher_data).hexdigest() != launcher["sha256"]:
        raise ValueError(f"{exe} does not match the size or SHA-256 in {MANIFEST_NAME}")
    if not signed:
        print(f"package_linux_launcher: {SIGNATURE_NAME} is absent; {MANIFEST_NAME} was not signature-checked",
              file=sys.stderr, flush=True)
    return exe, launcher_data, manifest["issued"]


def package(exe, version, output, formats, dry_run, *, release_dir=None):
    if not re.fullmatch(r"[0-9]+\.[0-9]+\.[0-9]+(?:[~+.-][A-Za-z0-9.+~.-]+)?", version):
        raise ValueError("use a version such as 0.3.1 or 0.3.1~preview1")
    if release_dir:
        exe, launcher, timestamp = release_launcher(release_dir, version)
    else:
        with exe.open("rb") as payload:
            launcher = payload.read()
            timestamp = os.fstat(payload.fileno()).st_mtime_ns // 1_000_000_000
    if not launcher.startswith(b"MZ"):
        raise ValueError(f"expected the Windows launcher executable: {exe}")
    helpers = wrapper_missing_helpers(ROOT, linux_wrapper_members(ROOT))
    if helpers:
        raise ValueError("the Linux wrapper's packaged modules are missing: " + ", ".join(helpers))
    timestamp = int(os.environ.get("SOURCE_DATE_EPOCH", timestamp))
    destinations = {}
    for kind in dict.fromkeys(formats):
        if not shutil.which("dpkg-deb" if kind == "deb" else "flatpak"):
            raise ValueError(f"install the Linux build tool for {kind} packaging")
        destination = output / f"ed-up-launcher-linux-{version}.{kind}"
        print(destination, flush=True)
        destinations[kind] = destination
    if "flatpak" in destinations:
        if not shutil.which("appstreamcli") or subprocess.run(
            ["appstreamcli", "compose", "--help"], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL,
            check=False,
        ).returncode:
            raise ValueError("install AppStream Compose (appstream-compose on Debian and Ubuntu) for Flatpak packaging")
    if dry_run:
        return 0

    output.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(prefix=".edup-linux-", dir=output) as tmp:
        directory = Path(tmp)
        # Build every requested format before publishing any of them, so a
        # packager failure leaves the run safe to retry.
        for kind, destination in destinations.items():
            staged = directory / destination.name
            if kind == "deb":
                build_deb(directory / "deb", staged, launcher, version, timestamp)
            else:
                build_flatpak(directory / "flatpak", staged, launcher, version, timestamp)
        # Refuse a conflicting set before publishing any missing artifact.
        for destination in destinations.values():
            staged = directory / destination.name
            if destination.is_symlink() or (destination.exists() and not filecmp.cmp(staged, destination, shallow=False)):
                raise ValueError(f"output already exists with different contents: {destination}")
        # The Flatpak bundle stores its creation time independently of the OSTree
        # commit. Publish the reproducible Deb first so an interrupted pair can
        # always be completed with a freshly generated Flatpak.
        for kind in sorted(destinations):
            destination = destinations[kind]
            staged = directory / destination.name
            try:
                os.link(staged, destination)
            except FileExistsError:
                if destination.is_symlink() or not filecmp.cmp(staged, destination, shallow=False):
                    raise ValueError(f"output already exists with different contents: {destination}") from None
    return 0


def self_test():
    from contextlib import redirect_stderr
    from io import StringIO
    from unittest.mock import patch

    website_icon = (ROOT / "site/ed-up-launcher.png").read_bytes()
    assert website_icon[:8] == b"\x89PNG\r\n\x1a\n"
    assert int.from_bytes(website_icon[16:20], "big") == int.from_bytes(website_icon[20:24], "big") == 128
    with tempfile.TemporaryDirectory(prefix="edup-packaging-test-") as tmp:
        root = Path(tmp)
        exe = root / "launcher.exe"
        exe.write_bytes(b"MZ preview fixture")
        for flatpak in (False, True):
            stage = root / ("flatpak" if flatpak else "native")
            stage_application(stage, exe.read_bytes(), "0.23.0-rc1", flatpak=flatpak, timestamp=1794000000)
            entry = (stage / "share/applications" / (APP_ID + ".desktop")).read_text(encoding="utf-8")
            assert "Terminal=false\n" in entry and f"Icon={APP_ID}\n" in entry
            assert (f"Exec={COMMAND}\n" if flatpak else f"Exec=/usr/bin/{COMMAND}\n") in entry
            assert "StartupWMClass=io.github.characterecho_sean.EDUP\n" in entry
            assert "StartupNotify=true\n" in entry
            assert ("TryExec=/usr/bin/ed-up-launcher\n" in entry) == (not flatpak)
            icon = stage / "share/icons/hicolor/128x128/apps" / (APP_ID + ".png")
            assert icon.read_bytes()[:8] == b"\x89PNG\r\n\x1a\n"
            if flatpak:
                large_icon = stage / "share/icons/hicolor/256x256/apps" / icon.name
                assert large_icon.read_bytes()[16:24] == b"\0\0\1\0\0\0\1\0"
            assert (stage / APP_DIR / LAUNCHER_ASSET).read_bytes() == b"MZ preview fixture"
            assert (stage / APP_DIR / INSTALLER).is_file()
            assert (stage / APP_DIR / DESKTOP_WINDOW).is_file()
            assert (stage / APP_DIR / "desktop-app-id").read_text(encoding="ascii") == (
                "io.github.characterecho_sean.EDUP"
            )
            assert not (stage / "share/swcatalog").exists()
            metainfo = ElementTree.parse(stage / "share/metainfo" / (APP_ID + ".metainfo.xml"))
            urls = {node.attrib["type"]: node.text for node in metainfo.findall("url")}
            assert urls == {
                "homepage": "https://github.com/characterecho-sean/ed-unofficial-patch",
                "bugtracker": "https://github.com/characterecho-sean/ed-unofficial-patch/issues",
                "contact": "https://discord.gg/AWJ6djKKzr",
                "vcs-browser": "https://github.com/characterecho-sean/ed-unofficial-patch",
            }
            assert "Elite Dangerous: Odyssey" in metainfo.findtext("description/p")
            assert metainfo.findtext("developer/name") == "ED-UP contributors"
            assert metainfo.find("content_rating").get("type") == "oars-1.1"
            release = metainfo.find("releases/release")
            assert release.get("version") == "0.23.0~rc1" and release.get("type") == "development"
            if flatpak:
                assert "not sandboxed" in "".join(metainfo.find("description").itertext())
                screenshot = metainfo.find("screenshots/screenshot/image")
                assert screenshot.text == (
                    "https://characterecho-sean.github.io/ed-unofficial-patch/ed-up-launcher-screenshot.png"
                )
                assert screenshot.attrib == {"type": "source", "width": "742", "height": "810"}
                screenshot_data = (ROOT / "site" / APP_SCREENSHOT).read_bytes()
                assert screenshot_data.startswith(b"\x89PNG\r\n\x1a\n")
                assert screenshot_data[16:24] == b"\0\0\x02\xe6\0\0\x03\x2a"
                flatpak_wrapper = (stage / "bin" / COMMAND).read_text(encoding="utf-8")
                for var in ("__NV_PRIME_RENDER_OFFLOAD", "__GLX_VENDOR_LIBRARY_NAME",
                            "__VK_LAYER_NV_optimus", "DXVK_FILTER_DEVICE_NAME", "ED_UP_NO_PRIME"):
                    assert var in flatpak_wrapper, f"Flatpak launcher does not forward {var}"
                if sys.platform == "linux":
                    subprocess.run(["sh", "-n", str(stage / "bin" / COMMAND)], check=True)
        if sys.platform == "linux":
            same_executable = root / "other-launcher.exe"
            shutil.copyfile(exe, same_executable)
            runs_launcher = runpy.run_path(str(root / "native" / APP_DIR / DESKTOP_WINDOW))["runs_launcher"]
            with exe.open("rb") as payload, mmap.mmap(payload.fileno(), 0, access=mmap.ACCESS_READ):
                assert runs_launcher(os.getpid(), exe.stat())
                assert not runs_launcher(os.getpid(), same_executable.stat())
            proc = root / "proc"
            process = proc / "71"
            process.mkdir(parents=True)
            (process / "root").symlink_to("/", target_is_directory=True)
            mapped = f"1000-2000 r--p 00000000 ffff:ffff {exe.stat().st_ino} "
            (process / "maps").write_bytes(os.fsencode(mapped + str(exe) + "\n"))
            assert runs_launcher(71, exe.stat(), proc=proc), "a namespace map can report a different device number"
            (process / "maps").write_bytes(os.fsencode(mapped + str(same_executable) + "\n"))
            assert not runs_launcher(71, exe.stat(), proc=proc), "a matching inode alone is insufficient"
            for package in ("native", "flatpak"):
                installed_update_self_test(root / package / APP_DIR, root / f"{package} data",
                                           flatpak=package == "flatpak")
        if shutil.which("dpkg-deb"):
            output = root / "installers"
            command = ["0.23.0-rc1", "--launcher-exe", str(exe), "--output", str(output), "--format", "deb"]
            assert main(command + ["--dry-run"]) == 0
            assert not output.exists()
            previous_umask = os.umask(0o077)
            try:
                assert main(command) == 0
            finally:
                os.umask(previous_umask)
            deb = output / "ed-up-launcher-linux-0.23.0-rc1.deb"
            version = subprocess.check_output(["dpkg-deb", "-f", str(deb), "Version"], text=True).strip()
            assert version == "0.23.0~rc1"
            recommends = subprocess.check_output(["dpkg-deb", "-f", str(deb), "Recommends"], text=True).strip()
            assert recommends == "zenity | kdialog, libxres1"
            subprocess.run(["dpkg", "--compare-versions", version, "lt", "0.23.0"], check=True)
            for tag, expected in (("0.23.0-rc-1", "0.23.0~rc-1-1"), ("0.23.0-rc.1", "0.23.0~rc.1")):
                assert main([tag, *command[1:]]) == 0
                tagged = output / f"ed-up-launcher-linux-{tag}.deb"
                assert subprocess.check_output(["dpkg-deb", "-f", str(tagged), "Version"], text=True).strip() == expected
                subprocess.run(["dpkg", "--compare-versions", expected, "lt", "0.23.0"], check=True)
            subprocess.run(["dpkg", "--compare-versions", "0.23.0~rc-1-1", "ne", "0.23.0~rc.1"], check=True)
            installed = root / "unpacked-deb"
            subprocess.run(["dpkg-deb", "-x", str(deb), str(installed)], check=True)
            catalog = installed / "usr/share/swcatalog/yaml/ed-up-launcher.yml"
            contents = catalog.read_text(encoding="utf-8")
            assert "\nPackage: ed-up-launcher\n" in contents
            assert "\nID: io.github.characterecho_sean.EDUP\n" in contents
            assert 'bugtracker: "https://github.com/characterecho-sean/ed-unofficial-patch/issues"\n' in contents
            assert 'contact: "https://discord.gg/AWJ6djKKzr"\n' in contents
            assert 'url: "https://characterecho-sean.github.io/ed-unofficial-patch/ed-up-launcher.png"\n' in contents
            assert "vcs-browser" not in contents
            assert catalog.stat().st_mode & 0o777 == 0o644
            assert catalog.parent.stat().st_mode & 0o777 == 0o755
            assert (installed / "usr/bin/ed-up-launcher").stat().st_mode & 0o777 == 0o755
            assert (installed / "usr" / APP_DIR / LAUNCHER_ASSET).stat().st_mode & 0o777 == 0o644
            installed_size = subprocess.check_output(["dpkg-deb", "-f", str(deb), "Installed-Size"], text=True).strip()
            assert installed_size.isdecimal() and int(installed_size) > 0
            larger = root / "larger.deb"
            build_deb(root / "larger", larger, exe.read_bytes() + bytes(1024), "0.23.0-rc1", 1794000000)
            assert subprocess.check_output(["dpkg-deb", "-f", str(larger), "Installed-Size"], text=True).strip() == (
                str(int(installed_size) + 1)
            )
            release_input_self_test(root)
            if sys.platform == "linux":
                failing_tools = root / "failing tools"
                failing_tools.mkdir()
                flatpak = failing_tools / "flatpak"
                flatpak.write_text("#!/bin/sh\nexit 17\n", encoding="utf-8")
                flatpak.chmod(0o700)
                composer = failing_tools / "appstreamcli"
                composer.write_text("#!/bin/sh\nexit 4\n", encoding="utf-8")
                composer.chmod(0o700)
                retry_output = root / "retry installers"
                build = ["0.23.0", "--launcher-exe", str(exe), "--output", str(retry_output)]
                with patch.dict(os.environ, PATH=str(failing_tools) + os.pathsep + os.environ.get("PATH", os.defpath)):
                    with redirect_stderr(StringIO()) as errors:
                        assert main(build + ["--dry-run"]) == 1
                        assert "install AppStream Compose" in errors.getvalue(), errors.getvalue()
                    assert not retry_output.exists()
                    composer.write_text('#!/bin/sh\n[ "$1" = validate ] && exit 0\n'
                                        '[ "$2" = --help ] && exit 0\nexit 17\n', encoding="utf-8")
                    with redirect_stderr(StringIO()) as errors:
                        assert main(build) == 1
                        assert "exit status 17" in errors.getvalue(), errors.getvalue()
                assert list(retry_output.iterdir()) == []
                publication_self_test(build + ["--format", "flatpak", "--format", "deb"], retry_output, failing_tools)
    print("package_linux_launcher: self-test passed")
    return 0


def release_input_self_test(root):
    from contextlib import redirect_stderr
    from io import StringIO
    from unittest.mock import patch
    from sign_manifest import RFC_KEY, RFC_PUBLIC, _fixture_manifest, p256_sign

    release = root / "staged release"
    release.mkdir()
    exe = release / LAUNCHER_ASSET
    launcher = b"MZ preview fixture"
    manifest, _ = _fixture_manifest()
    manifest["launcher"] = {"version": "0.3.0", "asset": LAUNCHER_ASSET,
                            "sha256": hashlib.sha256(launcher).hexdigest(), "size": len(launcher)}
    manifest_path = release / MANIFEST_NAME
    manifest_path.write_text(json.dumps(manifest), encoding="ascii")
    output = root / "release installers"
    command = ["1.0.0", "--release-dir", str(release), "--output", str(output), "--format", "deb"]
    exe.write_bytes(b"MZ changed fixture")  # Same size and MZ header as the staged launcher.
    result = subprocess.run([sys.executable, __file__, *command], capture_output=True, text=True, check=False)
    assert result.returncode == 1 and "does not match the size or SHA-256" in result.stderr, result.stderr
    assert not output.exists()
    exe.write_bytes(launcher)
    with redirect_stderr(StringIO()) as errors:
        assert main(command + ["--dry-run"]) == 0
    assert SIGNATURE_NAME in errors.getvalue() and "not signature-checked" in errors.getvalue(), errors.getvalue()
    assert not output.exists()

    signature_path = release / SIGNATURE_NAME
    signature_path.write_text("0" * 128, encoding="ascii")
    result = subprocess.run([sys.executable, __file__, *command], capture_output=True, text=True, check=False)
    assert result.returncode == 1 and "does not verify against a release key" in result.stderr, result.stderr
    assert not output.exists()

    signature = p256_sign(int(RFC_KEY, 16), manifest_path.read_bytes())
    signature_path.write_text(signature.hex(), encoding="ascii")
    with patch(__name__ + ".header_keys", return_value=[bytes.fromhex(RFC_PUBLIC)]):
        with redirect_stderr(StringIO()) as errors:
            assert main(command) == 0
        assert errors.getvalue() == "", errors.getvalue()
        manifest_path.write_bytes(manifest_path.read_bytes() + b"\n")
        with redirect_stderr(StringIO()) as errors:
            assert main(command + ["--dry-run"]) == 1
        assert "does not verify against a release key" in errors.getvalue(), errors.getvalue()
    unpacked = root / "release deb"
    subprocess.run(["dpkg-deb", "-x", str(output / "ed-up-launcher-linux-1.0.0.deb"), str(unpacked)], check=True)
    assert (unpacked / "usr" / APP_DIR / LAUNCHER_ASSET).read_bytes() == b"MZ preview fixture"


def publication_self_test(command, output, packagers):
    from unittest.mock import patch

    (packagers / "appstreamcli").write_text(dedent("""\
        #!/bin/sh
        [ "$1" = validate ] && exit 0
        [ "$2" = --help ] && exit 0
        for arg do
            case "$arg" in
                --data-dir=*) catalog=${arg#*=} ;;
                --icons-dir=*) icons=${arg#*=}/128x128 ;;
                --components=*) component=${arg#*=} ;;
            esac
        done
        mkdir -p "$catalog" "$icons"
        touch "$catalog/$component.xml.gz" "$icons/$component.png"
        """), encoding="utf-8")
    (packagers / "flatpak").write_text(dedent("""\
        #!/bin/sh
        if [ "$1" = build-bundle ]; then
            printf 'fixture bundle' > "$5"
        fi
        """), encoding="utf-8")
    link = os.link

    def interrupt_after_publish(source, target):
        link(source, target)
        raise OSError("fixture interrupted after first publish")

    deb = output / "ed-up-launcher-linux-0.23.0.deb"
    bundle = output / "ed-up-launcher-linux-0.23.0.flatpak"
    env = {"PATH": str(packagers) + os.pathsep + os.environ.get("PATH", os.defpath)}
    with patch.dict(os.environ, env):
        with patch("os.link", side_effect=interrupt_after_publish):
            assert main(command) == 1
        assert list(output.iterdir()) == [deb]
        original = deb.read_bytes()
        assert main(command) == 0
        assert deb.read_bytes() == original
        assert bundle.read_bytes() == b"fixture bundle"
        deb.unlink()
        bundle.write_bytes(b"different bundle")
        assert main(command) == 1
        assert not deb.exists()
        assert bundle.read_bytes() == b"different bundle"


def installed_update_self_test(library, data, *, flatpak):
    # Resolve a real wrapper plan using a fixture Steam prefix and runner.
    steam = data.with_name(data.name + " Steam")
    apps = steam / "steamapps"
    game = apps / "common/Elite Dangerous/Products/elite-dangerous-odyssey-64"
    game.mkdir(parents=True)
    (game / "EliteDangerous64.exe").write_bytes(b"game")
    logs = game / "log files"
    logs.mkdir()
    manifest = apps / "appmanifest_359320.acf"
    manifest.write_text('"AppState" { "appid" "359320" "installdir" "Elite Dangerous" }', encoding="utf-8")
    (apps / "libraryfolders.vdf").write_text('"libraryfolders" { }', encoding="utf-8")
    prefix = apps / "compatdata/359320/pfx"
    (prefix / "drive_c").mkdir(parents=True)
    (prefix / "dosdevices").mkdir()
    (prefix / "dosdevices/z:").symlink_to("/", target_is_directory=True)

    runner = steam / "test-runner/proton"
    runner.parent.mkdir()
    (runner.parent / "toolmanifest.vdf").write_text('"manifest" { }', encoding="utf-8")
    runner.write_text(f"#!{sys.executable}\n" + dedent("""\
        import os
        import sys
        import time
        from pathlib import Path

        assert sys.argv[1] == 'runinprefix'
        assert os.environ['EDUP_LINUX_INSTALLED_LAUNCHER'] == '1'
        assert 'EDUP_LAUNCHER_DATA_HOME' not in os.environ
        assert os.environ['XDG_DATA_HOME'] == os.environ['EDUP_TEST_HOST_DATA']
        exe = Path(sys.argv[2])
        assert exe.parents[2] == Path(os.environ['EDUP_TEST_APP_DATA'])
        assert sys.argv[3:5] == ['--store', 'steam']
        assert sys.argv[7:9] == ['--channel', 'rc']
        barrier = os.environ.get('EDUP_TEST_LAUNCHER_BARRIER')
        if barrier:
            marker = Path(barrier)
            marker.with_suffix('.ready').touch()
            expires = time.monotonic() + 5
            while marker.is_file() and time.monotonic() < expires:
                time.sleep(0.01)
            sys.exit(0)
        backup = exe.with_name(exe.name + '.old')
        started = exe.read_bytes().decode('ascii')
        service = os.environ.get('EDUP_TEST_DETACHED_SERVICE')
        if service and os.fork() == 0:
            os.setsid()
            with open(os.devnull, 'rb+') as devnull:
                for descriptor in (0, 1, 2):
                    os.dup2(devnull.fileno(), descriptor)
            marker = Path(service)
            marker.with_suffix('.ready').touch()
            deadline = time.monotonic() + 10
            while marker.is_file() and time.monotonic() < deadline:
                time.sleep(0.01)
            os._exit(0)
        assert sys.argv.count('--updated') <= 1
        if '--updated' in sys.argv:
            backup.unlink()
            print('resumed', started)
            if started == 'MZ v2' and 'EDUP_TEST_SECOND_UPDATE' in os.environ:
                exe.replace(backup)
                exe.write_bytes(os.environ['EDUP_TEST_SECOND_UPDATE'].encode('ascii'))
        else:
            backup.unlink(missing_ok=True)
            print('started', started)
            if started == 'MZ preview fixture':
                requests = exe.parent / 'open-folders'
                for stem, path, expected in (
                    ('a' * 32, os.environ['EDUP_TEST_LOG_FOLDER'], b'ok'),
                    ('b' * 32, os.environ['EDUP_TEST_LOG_FOLDER'] + '/missing', b'error'),
                ):
                    request = requests / (stem + '.request')
                    staged = request.with_suffix('.tmp')
                    staged.write_bytes(os.fsencode(path))
                    staged.rename(request)
                    reply = request.with_suffix('.reply')
                    deadline = time.monotonic() + 3
                    while not reply.exists() and time.monotonic() < deadline:
                        time.sleep(0.01)
                    assert reply.read_bytes() == expected
            replacement = os.environ.get('EDUP_TEST_LAUNCHER_UPDATE')
            if replacement:
                exe.replace(backup)
                exe.write_bytes(replacement.encode('ascii'))
            if 'EDUP_TEST_STEAM_MANIFEST' in os.environ:
                manifest = Path(os.environ['EDUP_TEST_STEAM_MANIFEST'])
                manifest.rename(manifest.with_suffix('.updating'))
            sys.exit(int(os.environ.get('EDUP_TEST_LAUNCHER_EXIT', '0')))
        """), encoding="utf-8")
    runner.chmod(0o700)
    host_data = data.with_name("host flatpak data") if flatpak else data
    opener = steam / "bin/xdg-open"
    opener.parent.mkdir()
    opener.write_text('#!/bin/sh\nprintf "%s\\n" "$1" >> "$EDUP_TEST_OPENED_FOLDER"\n', encoding="utf-8")
    opener.chmod(0o700)
    opened = steam / "opened-folder"
    env = dict(HOME=str(data.parent / "home"), DISPLAY="", PATH=str(opener.parent), XDG_DATA_HOME=str(host_data),
               EDUP_TEST_LOG_FOLDER=str(logs), EDUP_TEST_OPENED_FOLDER=str(opened),
               EDUP_TEST_HOST_DATA=str(host_data), EDUP_TEST_APP_DATA=str(data),
               EDUP_TEST_LAUNCHER_UPDATE="", EDUP_TEST_LAUNCHER_EXIT="0")
    if flatpak:
        env["EDUP_LAUNCHER_DATA_HOME"] = str(data)
    launch = [sys.executable, str(library / INSTALLER), "--store", "steam", "--steam-dir", str(steam),
              "--proton", str(runner)]
    dry_run = subprocess.check_output(launch + ["--dry"], env=env, text=True)
    assert "EDUP_LINUX_INSTALLED_LAUNCHER=1" in dry_run
    assert not data.exists()
    override = subprocess.run(launch + ["--launcher-exe", str(library / LAUNCHER_ASSET)], env=env,
                              capture_output=True, text=True, check=False)
    assert override.returncode == 2 and "--launcher-exe" in override.stderr
    assert not data.exists()
    # Simulate a root invocation without requiring privileges or changing ownership.
    root_launch = [sys.executable, "-c", "import os, runpy, sys; "
                   "os.geteuid = lambda: 0; sys.argv.pop(0); "
                   "sys.path.insert(0, os.path.dirname(sys.argv[0])); "
                   "runpy.run_path(sys.argv[0], run_name='__main__')", *launch[1:]]
    refused = subprocess.run(root_launch, env=env, capture_output=True, text=True)
    assert refused.returncode == 2 and "without sudo" in refused.stderr
    assert not data.exists(), "refusing a launch as root must leave launcher data untouched"
    launch += ["--", "--channel", "rc"]
    if os.geteuid() == 0:
        return
    updated = subprocess.check_output(launch, text=True, env=dict(
        env, EDUP_TEST_LAUNCHER_UPDATE="MZ v2", EDUP_TEST_SECOND_UPDATE="MZ v3", EDUP_TEST_STEAM_MANIFEST=str(manifest)))
    assert updated.splitlines() == ["started MZ preview fixture", "resumed MZ v2", "resumed MZ v3"], updated
    assert opened.read_text(encoding="utf-8") == str(logs) + "\n"
    assert not manifest.exists()
    manifest.with_suffix(".updating").rename(manifest)
    reopened = subprocess.check_output(launch, env=env, text=True)
    assert reopened.splitlines() == ["started MZ v3"]
    stopped = subprocess.run(launch, env=dict(env, EDUP_TEST_LAUNCHER_UPDATE="MZ v4", EDUP_TEST_LAUNCHER_EXIT="37"),
                             capture_output=True, text=True)
    assert stopped.returncode == 37 and stopped.stdout.splitlines() == ["started MZ v3"]
    recovered = subprocess.check_output(launch, env=env, text=True)
    assert recovered.splitlines() == ["started MZ v4"]
    assert (library / LAUNCHER_ASSET).read_bytes() == b"MZ preview fixture"
    if flatpak:
        assert not (host_data / "ed-up-launcher").exists()

    service = data / "detached-service"
    service.touch()
    try:
        assert subprocess.check_output(launch, env=dict(env, EDUP_TEST_DETACHED_SERVICE=str(service)),
                                       text=True, timeout=5).splitlines() == ["started MZ v4"]
        deadline = time.monotonic() + 5
        while not service.with_suffix(".ready").is_file() and time.monotonic() < deadline:
            time.sleep(0.01)
        assert service.with_suffix(".ready").is_file(), "the detached process did not start"
        assert subprocess.check_output(launch, env=env, text=True, timeout=5).splitlines() == ["started MZ v4"]
    finally:
        service.unlink()

    barrier = data / "lease"
    barrier.touch()
    supervisor = subprocess.Popen(launch, env=dict(env, EDUP_TEST_LAUNCHER_BARRIER=str(barrier)))
    try:
        deadline = time.monotonic() + 5
        while not barrier.with_suffix(".ready").is_file() and time.monotonic() < deadline:
            time.sleep(0.01)
        assert barrier.with_suffix(".ready").is_file(), "the runner did not start"
        supervisor.kill()
        supervisor.wait(timeout=5)
        notified = steam / "already-running-notice"
        recorder = '#!/bin/sh\nprintf "%s\\n" "$0" "$@" > "$EDUP_TEST_NOTICE_LOG"\nexit 0\n'
        for name in ("notify-send", "zenity", "kdialog"):
            tool = opener.parent / name
            tool.write_text(recorder, encoding="utf-8")
            tool.chmod(0o700)
        headless = subprocess.run(launch, env=dict(env, EDUP_TEST_NOTICE_LOG=str(notified)),
                                  capture_output=True, text=True, timeout=5, check=False)
        assert headless.returncode == 0 and headless.stdout == ""
        assert "already open" in headless.stderr, headless.stderr
        assert not notified.exists(), "headless second start should not invoke a desktop notifier"
        desktop_notify = subprocess.run(launch, env=dict(env, DISPLAY=":99", EDUP_TEST_NOTICE_LOG=str(notified)),
                                        capture_output=True, text=True, timeout=5, check=False)
        assert desktop_notify.returncode == 0 and desktop_notify.stdout == ""
        assert "already open" in desktop_notify.stderr, desktop_notify.stderr
        lines = notified.read_text(encoding="utf-8").splitlines()
        assert lines[0].endswith("/notify-send") and "already open" in lines[-1], lines
        (opener.parent / "notify-send").write_text("#!/bin/sh\nexit 1\n", encoding="utf-8")
        notified.unlink()
        desktop_zenity = subprocess.run(launch, env=dict(env, DISPLAY=":99", EDUP_TEST_NOTICE_LOG=str(notified)),
                                        capture_output=True, text=True, timeout=5, check=False)
        assert desktop_zenity.returncode == 0 and desktop_zenity.stdout == ""
        lines = notified.read_text(encoding="utf-8").splitlines()
        assert lines[0].endswith("/zenity") and "--info" in lines and "already open" in lines[-1], lines
        (opener.parent / "zenity").write_text("#!/bin/sh\nexit 1\n", encoding="utf-8")
        notified.unlink()
        desktop_kdialog = subprocess.run(launch, env=dict(env, WAYLAND_DISPLAY="wayland-0",
                                                          EDUP_TEST_NOTICE_LOG=str(notified)),
                                         capture_output=True, text=True, timeout=5, check=False)
        assert desktop_kdialog.returncode == 0 and desktop_kdialog.stdout == ""
        lines = notified.read_text(encoding="utf-8").splitlines()
        assert lines[0].endswith("/kdialog") and "--msgbox" in lines and "already open" in lines[-1], lines
    finally:
        barrier.unlink()
        if supervisor.poll() is None:
            supervisor.kill()
            supervisor.wait(timeout=5)


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("version", nargs="?")
    inputs = parser.add_mutually_exclusive_group()
    inputs.add_argument("--release-dir", type=Path, help="check the launcher against this release manifest and verify its signature if present")
    inputs.add_argument("--launcher-exe", type=Path, default=ROOT / "build" / LAUNCHER_ASSET,
                        help="use a raw launcher for CI handoff or a preview (default: build/ed-up-launcher.exe)")
    parser.add_argument("--output", type=Path, default=ROOT / "dist")
    parser.add_argument("--format", choices=("deb", "flatpak"), action="append")
    parser.add_argument("--dry-run", action="store_true")
    parser.add_argument("--self-test", action="store_true")
    args = parser.parse_args(argv)
    if args.self_test:
        return self_test()
    if args.version is None:
        parser.error("version is required")
    try:
        return package(args.launcher_exe, args.version, args.output.resolve(), args.format or ("deb", "flatpak"),
                       args.dry_run, release_dir=args.release_dir)
    except (ValueError, OSError, subprocess.CalledProcessError) as error:
        print(f"package_linux_launcher: {error}", file=sys.stderr)
        return 1


if __name__ == "__main__":
    sys.exit(main())
