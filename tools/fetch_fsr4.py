"""Fetch and verify ED-UP's pinned AMD FidelityFX SDK subset.

    python tools/fetch_fsr4.py [--dest DIR] [--dry-run]
    python tools/fetch_fsr4.py --verify DIR
    python tools/fetch_fsr4.py --self-test

Downloads the FidelityFX API, upscaling and DX12 frame generation C headers
from AMD's official FidelityFX-SDK v2.4.0, along with the SDK licence and
three signed DX12 DLLs. The shared loader discovers the FSR 4.1.2 upscaler
and FSR Frame Generation 4.0.2 providers beside it. ED-UP loads the loader
dynamically. Every file is checked against its pinned SHA-256 before staging.

The repository stores the DLLs as ordinary git blobs (no Git LFS), so
raw.githubusercontent.com serves the binaries themselves; the SHA-256 pins
would refuse an LFS pointer file if that ever changed.

The staged headers keep their SDK-relative paths so their includes resolve:

    include\\FidelityFX\\api\\include\\{ffx_api.h, ffx_api_types.h, ffx_api_loader.h}
    include\\FidelityFX\\api\\include\\dx12\\ffx_api_dx12.h
    include\\FidelityFX\\upscalers\\include\\ffx_upscale.h
    include\\FidelityFX\\framegeneration\\include\\{ffx_framegeneration.h, ffx_framegeneration_api_types.h}
    include\\FidelityFX\\framegeneration\\include\\dx12\\ffx_api_framegeneration_dx12.h
    bin\\amd_fidelityfx_{loader,upscaler,framegeneration}_dx12.dll
    LICENSE.txt                      (the SDK's docs/license.md)

Default destination is %LOCALAPPDATA%\\EDUP\\fsr4-sdk, shared by checkouts;
pass --dest third_party\\fsr4 for a self-contained checkout. If neither has a
copy, build.bat reads one from the folder from before the rename,
%LOCALAPPDATA%\\EDVR\\fsr4-sdk. --dry-run is strictly read-only.

Since the 2026-11-21 reversal of D8 (docs/fsr-upscaler-design-2026-09-16.md),
release packages ship the unmodified AMD DLLs with the SDK licence and the
launcher installs them. The DLLs retain AMD's Authenticode signatures.
"""
import argparse
import hashlib
import os
import shutil
import stat
import struct
import sys
import tempfile
import urllib.request
from pathlib import Path

sys.dont_write_bytecode = True    # a dry run must not write an import cache for the helper
import sdk_paths  # noqa: E402

URL = "https://raw.githubusercontent.com/GPUOpen-LibrariesAndSDKs/FidelityFX-SDK"
COMMIT = "7539ae8b6568ad29ed78a753404351daf3b5cca7"  # FidelityFX SDK v2.4.0 (tag v2.4.0, 2026-10-28)
SDK_VERSION = "2.4.0"
RUNTIME_VERSION = "FSR 4.1.2 and Frame Generation 4.0.2"
FILES = {
    "include/FidelityFX/api/include/ffx_api.h": (
        "Kits/FidelityFX/api/include/ffx_api.h",
        "4d9dcf243ef5efbf03340a02f16b51a22053243a22e8a9a0b3ce91c26982b4bf"),
    "include/FidelityFX/api/include/ffx_api_types.h": (
        "Kits/FidelityFX/api/include/ffx_api_types.h",
        "53f07c113a9ba493f297656e4481b6539aed0afc9f3cc8da682aa477d270c46c"),
    "include/FidelityFX/api/include/ffx_api_loader.h": (
        "Kits/FidelityFX/api/include/ffx_api_loader.h",
        "18d1901dbbc881e8131b91c65ad44bb3b4a1de6c31435d5b75236f16727ba80e"),
    "include/FidelityFX/api/include/dx12/ffx_api_dx12.h": (
        "Kits/FidelityFX/api/include/dx12/ffx_api_dx12.h",
        "c9afbc3c4c673723e9e5369a666f0ff54560543b5a93537f8ff453bf1c3bf530"),
    "include/FidelityFX/upscalers/include/ffx_upscale.h": (
        "Kits/FidelityFX/upscalers/include/ffx_upscale.h",
        "13091e7fe5fd9c82b1fb7c044b9f08f664d9653f599d2ea500738709236fca4d"),
    "include/FidelityFX/framegeneration/include/ffx_framegeneration.h": (
        "Kits/FidelityFX/framegeneration/include/ffx_framegeneration.h",
        "bc78a18aa95f5157b4699b0602700592b624788c5bc55d1762cb46a1b6557ca1"),
    "include/FidelityFX/framegeneration/include/ffx_framegeneration_api_types.h": (
        "Kits/FidelityFX/framegeneration/include/ffx_framegeneration_api_types.h",
        "396596af3df63310674e8036abd2ad0fcd061e61334e7a2c76653a2be3c686b4"),
    "include/FidelityFX/framegeneration/include/dx12/ffx_api_framegeneration_dx12.h": (
        "Kits/FidelityFX/framegeneration/include/dx12/ffx_api_framegeneration_dx12.h",
        "8ddb1cb78f83caf3598509df4968e84c851504cd6c00d9923261a5fc2c7ef0ed"),
    "bin/amd_fidelityfx_loader_dx12.dll": (
        "Kits/FidelityFX/signedbin/amd_fidelityfx_loader_dx12.dll",
        "e2191d3c0828be45eb8affd4e3ec0378f2293adc345b772a7170edcf3b021ecb"),
    "bin/amd_fidelityfx_upscaler_dx12.dll": (
        "Kits/FidelityFX/signedbin/amd_fidelityfx_upscaler_dx12.dll",
        "aad4fccccb29084a655f9a4f9f613bd22c8c03fb4a0f8840148cc6543b4ccace"),
    "bin/amd_fidelityfx_framegeneration_dx12.dll": (
        "Kits/FidelityFX/signedbin/amd_fidelityfx_framegeneration_dx12.dll",
        "e6843252f58b0341a0d80f6a20bc0d840643ee95bc48c22cac08745344577bb6"),
    "LICENSE.txt": (
        "docs/license.md",
        "410f9c138e766e846acf2dc93db768198def0293a017d7e3296815b451688dbe"),
}
DLLS = tuple(rel for rel in FILES if rel.endswith(".dll"))


def default_dest():
    return sdk_paths.default_dest("fsr4-sdk")


def sha256_bytes(data):
    return hashlib.sha256(data).hexdigest()


def pe_problem(name, data):
    """Why `data` is not an x64 PE image, or None when it is."""
    if len(data) < 0x40 or data[:2] != b"MZ":
        return "%s is not a valid PE image" % name
    pe_offset = struct.unpack_from("<I", data, 0x3C)[0]
    if pe_offset + 6 > len(data) or data[pe_offset:pe_offset + 4] != b"PE\0\0":
        return "%s has no valid PE header" % name
    if struct.unpack_from("<H", data, pe_offset + 4)[0] != 0x8664:
        return "%s is not x64" % name
    return None


def verify(dest, quiet=False):
    problems = []
    root = Path(dest)
    for rel, (_source, expected) in FILES.items():
        path = root / Path(rel)
        if not path.is_file():
            problems.append("missing: %s" % path)
            continue
        data = path.read_bytes()
        got = sha256_bytes(data)
        if got != expected:
            problems.append("%s SHA-256 is %s, pin is %s" % (rel, got.upper(), expected.upper()))
        elif rel in DLLS:
            problem = pe_problem(rel, data)
            if problem:
                problems.append(problem)
    if not problems and not quiet:
        print("FidelityFX SDK %s (%s runtime) verified at %s (commit %s)" %
              (SDK_VERSION, RUNTIME_VERSION, dest, COMMIT[:12]))
    return problems


def download_file(source, timeout=300):
    request = urllib.request.Request("%s/%s/%s" % (URL, COMMIT, source),
                                     headers={"User-Agent": "EDVR-pinned-sdk-fetch/1"})
    with urllib.request.urlopen(request, timeout=timeout) as response:
        return response.read()


def check_destination(dest):
    """Resolve trusted parent aliases, but refuse a linked or non-directory SDK leaf."""
    # System paths such as macOS /var may be links. Resolve only the parent:
    # resolving the SDK leaf would hide a symlink or Windows junction there.
    dest = dest.parent.resolve() / dest.name
    for path in (*reversed(dest.parents), dest):
        try:
            info = path.lstat()
        except FileNotFoundError:
            continue
        if stat.S_ISLNK(info.st_mode) or getattr(info, "st_file_attributes", 0) & stat.FILE_ATTRIBUTE_REPARSE_POINT:
            raise ValueError("SDK destination crosses a link or reparse point: %s" % path)
        if not stat.S_ISDIR(info.st_mode):
            raise ValueError("SDK destination crosses a non-directory: %s" % path)
    return dest


def fetch(dest, dry_run=False, downloader=download_file):
    dest = str(check_destination(Path(os.path.abspath(dest))))
    if dry_run:
        print("Would fetch AMD FidelityFX SDK %s (%s) at %s from %s" % (SDK_VERSION, RUNTIME_VERSION, COMMIT, URL))
        for rel, (source, digest) in FILES.items():
            print("Would stage %s from %s (SHA-256 %s)" % (rel, source, digest.upper()))
        print("(dry run) no network, directories, or files were touched")
        return 0

    problems = verify(dest, quiet=True)
    if not problems:
        print("FidelityFX SDK already verified at %s" % dest)
        return 0

    payload = {}
    for rel, (source, expected) in FILES.items():
        data = downloader(source)
        got = sha256_bytes(data)
        if got != expected:
            raise ValueError("downloaded %s SHA-256 is %s, pin is %s" %
                             (source, got.upper(), expected.upper()))
        payload[rel] = data

    # Validate the runtime DLLs before creating anything at the destination.
    for rel in DLLS:
        problem = pe_problem("downloaded " + os.path.basename(rel), payload[rel])
        if problem:
            raise ValueError(problem)

    parent = os.path.dirname(os.path.abspath(dest))
    staged = tempfile.mkdtemp(prefix=".fsr4-stage-")
    backup = None
    publish = None
    try:
        for rel, data in payload.items():
            path = Path(staged) / Path(rel)
            path.parent.mkdir(parents=True, exist_ok=True)
            path.write_bytes(data)
        check_destination(Path(dest))
        os.makedirs(parent, exist_ok=True)
        publish = tempfile.mkdtemp(prefix=".fsr4-publish-", dir=parent)
        shutil.rmtree(publish)
        shutil.copytree(staged, publish)
        check_destination(Path(dest))
        if os.path.exists(dest):
            backup = dest + ".fsr4-old"
            if os.path.lexists(backup):
                raise OSError("refusing to overwrite existing backup %s" % backup)
            os.replace(dest, backup)
        try:
            os.replace(publish, dest)
        except Exception:
            if backup is not None:
                os.replace(backup, dest)
                backup = None
            raise
        if backup is not None:
            shutil.rmtree(backup)
            backup = None
    finally:
        shutil.rmtree(staged, ignore_errors=True)
        if publish is not None:
            shutil.rmtree(publish, ignore_errors=True)
    problems = verify(dest)
    if problems:
        raise ValueError("staged SDK failed verification: " + "; ".join(problems))
    return 0


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--dest", default=None, help="SDK destination (default: %%LOCALAPPDATA%%\\EDUP\\fsr4-sdk)")
    ap.add_argument("--verify", default=None, metavar="DIR", help="verify an existing SDK copy and exit")
    ap.add_argument("--dry-run", action="store_true", help="show the pinned files without network or writes")
    ap.add_argument("--self-test", action="store_true", help="run offline fixture checks and exit")
    args = ap.parse_args(argv)
    if args.self_test:
        return self_test()
    if args.verify:
        problems = verify(args.verify)
        for problem in problems:
            print("fetch_fsr4: " + problem)
        return 2 if problems else 0
    try:
        return fetch(args.dest or default_dest(), dry_run=args.dry_run)
    except (OSError, ValueError) as error:
        print("fetch_fsr4: " + str(error), file=sys.stderr)
        return 2


def self_test():
    import io
    import contextlib
    import re
    import tempfile
    from unittest import mock
    failures = []

    def expect(name, condition, detail=""):
        if not condition:
            failures.append("%s: %s" % (name, detail))

    def pe_fixture(machine=0x8664):
        return (b"MZ" + b"\0" * (0x3C - 2) + struct.pack("<I", 0x40) +
                b"\0" * (0x40 - 0x3C - 4) + b"PE\0\0" + struct.pack("<H", machine))

    def verify_cli(dest):
        output = io.StringIO()
        with contextlib.redirect_stdout(output):
            code = main(["--verify", dest])
        return code, output.getvalue()

    def fetch_cli(dest, dry_run=False):
        output = io.StringIO()
        with contextlib.ExitStack() as guards:
            if dry_run:
                # A rejected plan must be just as read-only as an accepted one.
                for name in ("os.mkdir", "os.makedirs", "os.replace", "os.rename",
                             "os.remove", "os.unlink", "os.rmdir",
                             "tempfile.mkdtemp", "tempfile.mkstemp",
                             "shutil.copyfile", "shutil.copytree", "shutil.rmtree",
                             "pathlib.Path.write_bytes", "pathlib.Path.write_text"):
                    guards.enter_context(mock.patch(name, side_effect=AssertionError("dry-run write: " + name)))
                network = mock.patch("urllib.request.urlopen", side_effect=AssertionError("dry-run network"))
            else:
                network = mock.patch("urllib.request.urlopen", side_effect=lambda req, **_kw: io.BytesIO(responses[req.full_url]))
            guards.enter_context(network)
            guards.enter_context(contextlib.redirect_stdout(output))
            guards.enter_context(contextlib.redirect_stderr(output))
            code = main(["--dest", str(dest)] + (["--dry-run"] if dry_run else []))
        return code, output.getvalue()

    # The production pins: well formed, one source and one destination per file, the licence staged under
    # its published name, and the include tree laid out the way ffx_upscale.h's own includes need.
    expect("pins", len(FILES) == 12 and re.fullmatch(r"[0-9a-f]{40}", COMMIT) is not None,
           "unexpected file count or commit pin")
    expect("pin-digests", all(re.fullmatch(r"[0-9a-f]{64}", digest) for _s, digest in FILES.values()),
           "a pinned digest is not 64 lowercase hex digits")
    expect("pin-sources", len({source for source, _d in FILES.values()}) == len(FILES),
           "two staged files share one source")
    expect("pin-layout", all(rel in FILES for rel in DLLS) and "LICENSE.txt" in FILES and
           "include/FidelityFX/upscalers/include/ffx_upscale.h" in FILES and
           "include/FidelityFX/api/include/ffx_api.h" in FILES and
           "include/FidelityFX/api/include/dx12/ffx_api_dx12.h" in FILES,
           "the staged layout lost a file the engine includes")
    fg_dll = "bin/amd_fidelityfx_framegeneration_dx12.dll"
    fg_headers = (
        "include/FidelityFX/framegeneration/include/ffx_framegeneration.h",
        "include/FidelityFX/framegeneration/include/ffx_framegeneration_api_types.h",
        "include/FidelityFX/framegeneration/include/dx12/ffx_api_framegeneration_dx12.h",
    )

    with tempfile.TemporaryDirectory(prefix="edvr-fetch-fsr4-") as base:
        fixtures = {rel: (pe_fixture() if rel in DLLS else b"fixture:" + rel.encode()) for rel in FILES}
        # The self-test substitutes fixture pins without affecting production constants.
        saved_files = dict(FILES)
        try:
            for rel, data in fixtures.items():
                source, _digest = FILES[rel]
                FILES[rel] = (source, sha256_bytes(data))
            by_source = {src: fixtures[rel] for rel, (src, _h) in FILES.items()}
            dest = os.path.join(base, "install")
            responses = {"%s/%s/%s" % (URL, COMMIT, source): data for source, data in by_source.items()}
            with mock.patch("urllib.request.urlopen", side_effect=lambda req, **_kw: io.BytesIO(responses[req.full_url])):
                code = main(["--dest", dest])
            expect("staging", code == 0 and main(["--verify", dest]) == 0, "valid fixture did not stage and verify")
            expect("staged-frame-generation", all((Path(dest) / rel).is_file() for rel in (*fg_headers, fg_dll)),
                   "the public DX12 frame-generation headers and DLL did not stage")
            expect("staged-include-tree",
                   (Path(dest) / "include/FidelityFX/upscalers/include" / "../../api/include/ffx_api.h").is_file(),
                   "ffx_upscale.h's ../../api/include/ffx_api.h does not resolve in the staged tree")
            expect("staged-dlls", all((Path(dest) / rel).is_file() for rel in DLLS), "a runtime DLL was not staged")
            Path(dest, "include/FidelityFX/upscalers/include/ffx_upscale.h").write_bytes(b"corrupt")
            expect("corrupt-header", bool(verify(dest, quiet=True)), "corrupt header passed")
            Path(dest, "include/FidelityFX/upscalers/include/ffx_upscale.h").write_bytes(
                fixtures["include/FidelityFX/upscalers/include/ffx_upscale.h"])
            for dll in DLLS:
                Path(dest, dll).write_bytes(b"wrong runtime")
                code, output = verify_cli(dest)
                expect("corrupt-" + dll, code == 2 and dll + " SHA-256" in output,
                       "verification accepted a runtime with the wrong hash")
                Path(dest, dll).write_bytes(fixtures[dll])
            Path(dest, "LICENSE.txt").unlink()
            expect("missing-licence", bool(verify(dest, quiet=True)), "a missing licence passed")
            Path(dest, "LICENSE.txt").write_bytes(fixtures["LICENSE.txt"])
            expect("restored", not verify(dest, quiet=True), "restoring every file did not verify")

            # An SDK with valid upscaling files and no frame-generation DLL must be refetched.
            if fg_dll in fixtures:
                fg_path = Path(dest, fg_dll)
                fg_path.unlink()
                code, output = verify_cli(dest)
                expect("missing-fg", code == 2 and "missing:" in output and fg_path.name in output,
                       "verification accepted an old SDK with no frame-generation DLL")
                fg_path.write_bytes(fixtures[fg_dll])

            # A DLL whose hash matches its pin but that is not an x64 PE image must still be refused.
            x86 = pe_fixture(0x14C)
            x86_dest = os.path.join(base, "x86")
            for dll in ("bin/amd_fidelityfx_upscaler_dx12.dll", fg_dll):
                if dll not in fixtures:
                    continue
                source, digest = FILES[dll]
                FILES[dll] = (source, sha256_bytes(x86))
                Path(dest, dll).write_bytes(x86)
                code, output = verify_cli(dest)
                expect("x86-verify-" + dll, code == 2 and dll + " is not x64" in output,
                       "a pinned x86 runtime passed verification")
                try:
                    fetch(x86_dest, downloader=lambda name: x86 if name == source else by_source[name])
                    expect("x86-fetch-" + dll, False, "an x86 runtime was staged")
                except ValueError:
                    expect("x86-fetch-" + dll, not os.path.exists(x86_dest), "an x86 fetch left a destination")
                FILES[dll] = (source, digest)
                Path(dest, dll).write_bytes(fixtures[dll])

            bad_dest = os.path.join(base, "failed")

            def bad_download(source):
                if source == FILES["bin/amd_fidelityfx_upscaler_dx12.dll"][0]:
                    return b"wrong runtime"
                return by_source[source]
            try:
                fetch(bad_dest, downloader=bad_download)
                expect("failed-fetch", False, "bad runtime accepted")
            except ValueError:
                expect("failed-fetch", not os.path.exists(bad_dest), "failed fetch left destination")
            # An already-verified destination is not fetched again.
            expect("already-verified", fetch(dest, downloader=bad_download) == 0,
                   "a verified destination was fetched again")
            Path(dest, "LICENSE.txt").write_bytes(b"stale")
            before = {str(p.relative_to(dest)): p.read_bytes()
                      for p in Path(dest).rglob("*") if p.is_file()}
            try:
                fetch(dest, downloader=bad_download)
                expect("failed-replacement", False, "bad replacement accepted")
            except ValueError:
                after = {str(p.relative_to(dest)): p.read_bytes()
                         for p in Path(dest).rglob("*") if p.is_file()}
                expect("failed-replacement", before == after,
                       "failed fetch changed existing destination")
            code = fetch(dest, downloader=lambda source: by_source[source])
            expect("replacement", code == 0 and not verify(dest, quiet=True) and
                   not os.path.exists(dest + ".fsr4-old"), "a good replacement did not land cleanly")

            # The SDK leaf itself must not redirect an upgrade, even below trusted ancestors.
            for route in ("destination", "dangling"):
                owner = Path(base, "linked-owner-" + route)
                owner.mkdir()
                Path(owner, "LICENSE.txt").write_bytes(b"owner's existing SDK")
                linked = Path(base, "linked-sdk-" + route)
                try:
                    linked.symlink_to(owner if route == "destination" else owner / "absent", target_is_directory=True)
                except OSError:
                    print("fetch_fsr4: native link fixture skipped (symlinks unavailable)")
                else:
                    for dry_run in (False, True):
                        code, output = fetch_cli(linked, dry_run)
                        expect("linked-" + route + ("-dry-run" if dry_run else ""),
                               code == 2 and "link or reparse point" in output,
                               "a linked SDK leaf was not refused")
                    expect("linked-owner-kept", linked.is_symlink() and
                           sorted(p.name for p in owner.iterdir()) == ["LICENSE.txt"] and
                           (owner / "LICENSE.txt").read_bytes() == b"owner's existing SDK",
                           "fetch changed a link or its owning SDK")
                    expect("linked-no-backup", not os.path.lexists(str(linked) + ".fsr4-old"),
                           "fetch left a backup while refusing a linked SDK")

            # Model macOS /var -> /private/var above a default temporary root.
            real_var = Path(base, "private", "var")
            real_var.mkdir(parents=True)
            var_alias = Path(base, "var")
            try:
                var_alias.symlink_to(real_var, target_is_directory=True)
            except OSError:
                print("fetch_fsr4: trusted ancestor fixture skipped (symlinks unavailable)")
            else:
                with tempfile.TemporaryDirectory(prefix="folders-", dir=var_alias) as temp_root:
                    ancestor_dest = Path(temp_root, "missing-parent", "sdk")
                    code, output = fetch_cli(ancestor_dest, dry_run=True)
                    expect("trusted-ancestor-dry-run", code == 0 and not ancestor_dest.parent.exists(),
                           "a valid plan below a system alias failed or wrote files")
                    code, output = fetch_cli(ancestor_dest)
                    expect("trusted-ancestor-fetch", code == 0 and not verify(ancestor_dest, quiet=True),
                           "a temporary SDK below a trusted linked ancestor did not stage")
                    expect("trusted-ancestor-kept", var_alias.is_symlink(), "fetch replaced the ancestor alias")
                    # Canonicalizing the parent must never hide a linked SDK leaf.
                    linked_leaf = Path(temp_root, "linked-sdk")
                    linked_leaf.symlink_to(ancestor_dest, target_is_directory=True)
                    expect("linked-verify", verify_cli(str(linked_leaf))[0] == 0,
                           "read-only verification refused a valid SDK link")
                    for dry_run in (False, True):
                        code, output = fetch_cli(linked_leaf, dry_run)
                        expect("trusted-ancestor-linked-leaf" + ("-dry-run" if dry_run else ""),
                               code == 2 and "link or reparse point" in output and linked_leaf.is_symlink(),
                               "resolving ancestors hid a linked SDK leaf")

            occupied = Path(base, "not-a-directory")
            occupied.write_bytes(b"keep this file")
            for invalid in (occupied, occupied / "sdk"):
                for dry_run in (False, True):
                    code, output = fetch_cli(invalid, dry_run)
                    expect("non-directory" + ("-dry-run" if dry_run else ""),
                           code == 2 and "non-directory" in output and occupied.read_bytes() == b"keep this file",
                           "an occupied file destination or ancestor was accepted or changed")

            # A dangling backup link is occupied too, and must never be replaced.
            blocked = Path(base, "blocked-sdk")
            blocked.mkdir()
            (blocked / "LICENSE.txt").write_bytes(b"existing SDK")
            backup_link = Path(str(blocked) + ".fsr4-old")
            try:
                backup_link.symlink_to(Path(base, "absent-backup-owner"), target_is_directory=True)
            except OSError:
                print("fetch_fsr4: dangling backup fixture skipped (symlinks unavailable)")
            else:
                output = io.StringIO()
                with mock.patch("urllib.request.urlopen", side_effect=lambda req, **_kw: io.BytesIO(responses[req.full_url])), \
                        contextlib.redirect_stdout(output), contextlib.redirect_stderr(output):
                    code = main(["--dest", str(blocked)])
                expect("dangling-backup", code == 2 and "refusing to overwrite existing backup" in output.getvalue() and
                       backup_link.is_symlink() and sorted(p.name for p in blocked.iterdir()) == ["LICENSE.txt"] and
                       (blocked / "LICENSE.txt").read_bytes() == b"existing SDK",
                       "fetch replaced a dangling backup link or the existing SDK")

            # Failure after moving the old SDK aside restores its exact contents.
            rollback_dest = Path(base, "rollback-sdk")
            rollback_dest.mkdir()
            (rollback_dest / "LICENSE.txt").write_bytes(b"old SDK licence")
            original_replace = os.replace

            def fail_publish(source, target):
                if Path(source).name.startswith(".fsr4-publish-"):
                    raise OSError("fixture publish failure")
                return original_replace(source, target)

            with mock.patch("os.replace", side_effect=fail_publish):
                code, output = fetch_cli(rollback_dest)
            expect("publish-rollback", code == 2 and "fixture publish failure" in output and
                   rollback_dest.is_dir() and
                   sorted(p.name for p in rollback_dest.iterdir()) == ["LICENSE.txt"] and
                   (rollback_dest / "LICENSE.txt").read_bytes() == b"old SDK licence" and
                   not os.path.lexists(str(rollback_dest) + ".fsr4-old") and
                   not list(Path(base).glob(".fsr4-publish-*")),
                   "failed publication changed the old SDK or left a backup/publication directory")

            # Exercise Windows junction/reparse metadata even without symlink privileges.
            from types import SimpleNamespace
            original_lstat = Path.lstat
            # Inject metadata on the physical fixture, also when TMPDIR contains an alias.
            physical_dest = Path(dest).resolve()
            for reparse in (physical_dest, physical_dest.parent):
                def lstat(path, *args, **kwargs):
                    if path == reparse:
                        return SimpleNamespace(st_mode=stat.S_IFDIR, st_file_attributes=stat.FILE_ATTRIBUTE_REPARSE_POINT)
                    return original_lstat(path, *args, **kwargs)

                for dry_run in (False, True):
                    with mock.patch.object(Path, "lstat", lstat):
                        code, output = fetch_cli(dest, dry_run)
                    expect("reparse-destination" + ("-dry-run" if dry_run else ""),
                           code == 2 and "link or reparse point" in output,
                           "an SDK behind a junction/reparse point was reused")
            sdk_paths.check_fetch_default(default_dest, "fsr4-sdk", expect, main)
            dry_parent = os.path.join(base, "dry-parent")
            dry_dest = os.path.join(dry_parent, "dry")
            output = io.StringIO()
            # Guard writes everywhere, not just inside the proposed destination:
            # a cache, temporary file or backup is also forbidden in dry-run.
            with contextlib.ExitStack() as guards:
                for name in ("os.mkdir", "os.makedirs", "os.replace", "os.rename",
                             "os.remove", "os.unlink", "os.rmdir",
                             "tempfile.mkdtemp", "tempfile.mkstemp",
                             "shutil.copyfile", "shutil.copytree", "shutil.rmtree",
                             "pathlib.Path.write_bytes", "pathlib.Path.write_text"):
                    guards.enter_context(mock.patch(name, side_effect=AssertionError("dry-run write: " + name)))
                guards.enter_context(contextlib.redirect_stdout(output))
                fetch(dry_dest, dry_run=True, downloader=lambda _source: (_ for _ in ()).throw(AssertionError("network")))
            expect("dry-run", not os.path.exists(dry_parent) and "no network" in output.getvalue(), "dry-run touched filesystem/network")
            # The same through the command line, which must not reach the network either.
            output = io.StringIO()
            with mock.patch("urllib.request.urlopen", side_effect=AssertionError("network")), \
                    contextlib.redirect_stdout(output):
                code = main(["--dry-run", "--dest", dry_dest])
            expect("dry-run-cli", code == 0 and not os.path.exists(dry_parent), "--dry-run through main() wrote or fetched")
            expect("dry-run-fg", all("Would stage " + rel in output.getvalue() for rel in (*fg_headers, fg_dll)),
                   "the dry-run plan omits a frame-generation file")
            expect("dry-run-runtime-versions", "FSR 4.1.2 and Frame Generation 4.0.2" in output.getvalue(),
                   "the dry-run description omits a staged runtime version")
        finally:
            FILES.clear()
            FILES.update(saved_files)
    if failures:
        print("fetch_fsr4: self-test FAILED")
        for failure in failures:
            print("  " + failure)
        return 1
    print("fetch_fsr4: self-test OK")
    return 0


if __name__ == "__main__":
    sys.exit(main())
