#!/usr/bin/env python3
r"""Fetch and verify the pinned NVIDIA Streamline SDK subset.

    python tools/fetch_streamline.py [--dest DIR] [--dry-run]
    python tools/fetch_streamline.py --verify DIR
    python tools/fetch_streamline.py --self-test

The 28-file x64 subset contains headers, license notices, and six production
DLLs (sl.interposer, sl.common, sl.dlss_g, sl.pcl, sl.reflex, and nvngx_dlssg).
Files keep their upstream paths. By default the tool writes to
%LOCALAPPDATA%\EDUP\streamline-sdk. Use --dest third_party\streamline for a
checkout-local copy. Use a fresh directory when changing SDK versions or
replacing an earlier four-DLL cache.
"""
import argparse
import hashlib
import os
import shutil
import stat
import sys
import tempfile
import urllib.request
import zipfile
from pathlib import Path

sys.dont_write_bytecode = True  # Even --dry-run imports the destination helper.
import sdk_paths  # noqa: E402

TAG = "v2.14.16"
COMMIT = "625db07d4bca5abc67d781c42af7e7fb0761f1b6"
RELEASE = f"https://github.com/NVIDIA-RTX/Streamline/releases/download/{TAG}/streamline-sdk-{TAG}.zip"
ARCHIVE_SIZE = 276016170
ARCHIVE_SHA256 = "32041e51db0cab709a271b72a352281b690c2abbd669a827809401a5dd23956b"
LEAF = "streamline-sdk"
# Include the dependencies of sl_helpers.h, which includes other plugin headers.
# The archive pin covers transport; these pins also verify installed SDKs offline.
FILES = {
    "include/sl_appidentity.h": (206, "1337385ac9867d66fa6beb34c750e79aaf25a74a156a47e83f24937299dade87"),
    "include/sl_consts.h": (12814, "17de74afda2cb96204ff380464bed926f660d92015fe0304dff4e329509c88b9"),
    "include/sl_core_api.h": (17127, "328dc3a2c1dee579c200ca97e2d5b1ec38c893be4ba2745ef5ad506af7172e81"),
    "include/sl_core_types.h": (34283, "f420cb052ce14489fc9fa0d933c3ed81a010deb01fa13b1aa8d45da1c5ba3234"),
    "include/sl_device_wrappers.h": (205, "af7741305b1a468c3a83efaa2005ecd53d2ffd7aadb8ec6868c9dcb4a8a8e3a1"),
    "include/sl_dlss.h": (8489, "d2c8c61fa71794c8ba424cebce5b3079ebfab8e47ed98b4b00cf8b257ecfd6b5"),
    "include/sl_dlss_d.h": (8222, "6e51cf9815301c597d0657970a668147e34a20db5a76d0af254ec11248f5c4fe"),
    "include/sl_dlss_g.h": (10941, "1fc18cbe004e280df1f787276d08a1b28b8a8c4c65856fbaa659f56dff6a915d"),
    "include/sl_helpers.h": (16950, "48629edbf25dfdb6444c91235fc278f0f9a5878243fae83204c5906ce9eacd8a"),
    "include/sl_hooks.h": (4480, "cfeff70a52e1cc012cf4c955a15cc9d0b290f7e084dcb3c0168a9af06ff8f122"),
    "include/sl_nis.h": (3805, "f45be3cf149200e1eae081cd144c95726a7a290a89822a5d52b9f538e52484aa"),
    "include/sl_pcl.h": (5726, "f43c5135fc8d5349ccd345e424f8cf1f61953a9f17e9897204b0741a3ab7b0fb"),
    "include/sl_reflex.h": (10565, "3b623a1189e04a686384d224a58c4ad9974c4e6e3204077676f6ec529475164c"),
    "include/sl_result.h": (2535, "2a0f6c12863bdc00b38910a5ec85d1f083c5671ee817a920afe626ac2a9100f7"),
    "include/sl_security.h": (20501, "a36b1c20394402bee7ce738089a5a1305ff6e9dd9dd517566154ce834f7c32b4"),
    "include/sl_struct.h": (4839, "28deda67ea1a74371dd4f33ff4842b7db03b2db007001da6db06f6982297928d"),
    "include/sl_version.h": (3641, "2a43f565b45a07d4a4259dc61038ec93a7fb8ce7cb3509ea1fbeeb217f9a1ce8"),
    "bin/x64/sl.interposer.dll": (652928, "b1d7395aebd7b9722841d64dcf7433680020b6a8e421f851c16d5ba0c2182edf"),
    "bin/x64/sl.common.dll": (843904, "38eea3b4209afc455636ea372b5933d65fcc13becec6c84d101dcfc4d8648f75"),
    "bin/x64/sl.dlss_g.dll": (637056, "3ed9538df724993bea8a050195a6a78b9c8c8a566d5b05ade477aab3c390e90f"),
    "bin/x64/sl.pcl.dll": (360064, "5698c38e722318681f215c9fe68e45b9bedd51378acc699d8eee26e961e57770"),
    "bin/x64/sl.reflex.dll": (388736, "443577e869352436ff7ec8f4d9c90418d3e95368436ce219261e0f4f07a38122"),
    "bin/x64/nvngx_dlssg.dll": (7506544, "8d59d49b36410dd6b62fef2503a5871d347415bd85d943fa0848563a95dd50c7"),
    "license.txt": (1591, "7b6f23e7d6f3ad6292f9308d2b42cdc3d82ae4e9b2abb55f230279d83bedd43d"),
    "3rd-party-licenses.md": (14682, "cb251639994465f31d2178c16acedf1ff4f9cef1c370a09782ed36d4c86c1dca"),
    "bin/x64/nvngx_dlss.license.txt": (26727, "3027f23ca5a46dd9cb8183fbd522983a86f64d7daac5982912bf9f214671f294"),
    "bin/x64/reflex.license.txt": (20504, "ebf83c07fb3b2939908c3795d887afde3161c89a28ba391724efc784ce1bdabe"),
    # Publish the discovery header last so automatic lookup ignores a partial SDK.
    "include/sl.h": (2201, "e1e81a7428d15b30db37587e9469bd68a56d630d820a4accec0aee3b17e157dd"),
}


def default_dest():
    return sdk_paths.default_dest(LEAF)


def check_file(name, stream):
    size, expected = FILES[name]
    data = stream.read(size + 1)
    if len(data) != size:
        raise ValueError(f"{name}: expected {size} bytes")
    observed = hashlib.sha256(data).hexdigest()
    if observed != expected:
        raise ValueError(f"{name}: SHA-256 is {observed}, expected {expected}")
    if name.endswith(".dll"):
        from openxr_pe import Image, PEError

        try:
            Image(data)
        except PEError as error:
            raise ValueError(f"{name}: invalid x64 PE image ({error})") from error
    return data


def verify(dest):
    problems = []
    for name in FILES:
        try:
            with (dest / name).open("rb") as stream:
                check_file(name, stream)
        except OSError as error:
            problems.append(f"{name}: {error}")
        except ValueError as error:
            problems.append(str(error))
    return problems


def download_archive(target):
    digest = hashlib.sha256()
    size = 0
    request = urllib.request.Request(RELEASE, headers={"User-Agent": "EDUP-pinned-sdk-fetch/1"})
    with urllib.request.urlopen(request, timeout=120) as response:
        while block := response.read(1024 * 1024):
            size += len(block)
            if size > ARCHIVE_SIZE:
                raise ValueError("release archive exceeds its pinned size")
            digest.update(block)
            target.write(block)
    if size != ARCHIVE_SIZE or digest.hexdigest() != ARCHIVE_SHA256:
        raise ValueError("release archive size or SHA-256 differs from the pin")


def read_payload():
    with tempfile.TemporaryFile() as download:
        download_archive(download)
        with zipfile.ZipFile(download) as archive:
            payload = {}
            for name in FILES:
                with archive.open(name) as stream:
                    payload[name] = check_file(name, stream)
            return payload


def check_destination(dest):
    # Existing ancestors are trusted (macOS /var is linked). Inspect the SDK
    # folder itself without following links, including Windows junctions.
    for ancestor in reversed(dest.parents):
        try:
            info = ancestor.stat()
        except FileNotFoundError:
            try:
                ancestor.lstat()
            except FileNotFoundError:
                continue
            raise ValueError(f"SDK destination crosses a dangling link or reparse point: {ancestor}")
        if not stat.S_ISDIR(info.st_mode):
            raise ValueError(f"SDK destination crosses a non-directory: {ancestor}")
    try:
        info = dest.lstat()
    except FileNotFoundError:
        return
    if stat.S_ISLNK(info.st_mode) or getattr(info, "st_file_attributes", 0) & stat.FILE_ATTRIBUTE_REPARSE_POINT:
        raise ValueError(f"SDK destination is a link or reparse point: {dest}")
    if not stat.S_ISDIR(info.st_mode):
        raise ValueError(f"SDK destination is a non-directory: {dest}")


def fetch(dest, dry_run=False):
    check_destination(dest)
    if dry_run:
        print(f"Would fetch Streamline SDK {TAG} ({COMMIT}) into {dest}")
        print(f"  {RELEASE} ({ARCHIVE_SIZE} bytes, SHA-256 {ARCHIVE_SHA256})")
        for name, (size, digest) in FILES.items():
            print(f"  {name} ({size} bytes, SHA-256 {digest})")
        return 0
    if dest.is_dir():
        problems = verify(dest)
        if problems:
            raise ValueError("existing SDK failed verification; use a fresh --dest or inspect --verify:\n  "
                             + "\n  ".join(problems))
        print(f"Streamline SDK {TAG} already verified at {dest}")
        return 0

    payload = read_payload()
    check_destination(dest)
    dest.parent.mkdir(parents=True, exist_ok=True)
    dest.mkdir()  # Claim the destination exclusively before publishing any files.
    try:
        for name, data in payload.items():
            path = dest / name
            path.parent.mkdir(parents=True, exist_ok=True)
            with path.open("xb") as stream:
                stream.write(data)
    except BaseException:
        # Ctrl+C must not leave a partial cache that a later fetch refuses.
        shutil.rmtree(dest)
        raise
    print(f"Streamline SDK {TAG} verified and installed to {dest} (commit {COMMIT})")
    return 0


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--dest", type=Path, help="SDK destination")
    mode = parser.add_mutually_exclusive_group()
    mode.add_argument("--verify", type=Path, metavar="DIR", help="check an existing SDK and exit")
    mode.add_argument("--dry-run", action="store_true", help="show the pins without network access or writes")
    mode.add_argument("--self-test", action="store_true", help="run offline fixture checks")
    args = parser.parse_args(argv)
    if args.self_test:
        return self_test()
    if args.verify is not None:
        problems = verify(args.verify)
        if problems:
            print("fetch_streamline: " + "\n  ".join(problems), file=sys.stderr)
            return 2
        print(f"Streamline SDK {TAG} verified at {args.verify} (commit {COMMIT})")
        return 0

    dest = Path(os.path.abspath(args.dest or default_dest()))
    try:
        return fetch(dest, dry_run=args.dry_run)
    except (OSError, ValueError, KeyError, zipfile.BadZipFile) as error:
        print(f"fetch_streamline: {error}", file=sys.stderr)
        return 2


def self_test():
    import contextlib
    import io
    import struct
    import unittest
    from unittest import mock

    marker = "include/sl.h"
    dll = "bin/x64/sl.interposer.dll"
    header = b"header\n"
    header_pin = (7, "565f129f4727ecb986814e0278dd2d0b21521159ac19a1292403826302d62462")
    x64_pin = (257, "3d762a78bc4cec42eddb9f39864b6a7efff73377f34469d321f06cfa82118a6a")
    x86_pin = (257, "941b214f05506f6ffccbd2c1c9f58e7468d53c6161d626968ba9d65f48a12492")
    production_pins = FILES

    def image(machine):
        data = bytearray(257)
        data[:2] = b"MZ"
        struct.pack_into("<I", data, 0x3C, 0x40)
        data[0x40:0x44] = b"PE\0\0"
        struct.pack_into("<HHIIIHH", data, 0x44, machine, 1, 0, 0, 0, 112, 0x2022)
        struct.pack_into("<H", data, 0x58, 0x20B)
        struct.pack_into("<IIII", data, 0xD0, 1, 0x1000, 1, 0x100)
        return bytes(data)

    class FetchTests(unittest.TestCase):
        def setUp(self):
            stack = contextlib.ExitStack()
            self.addCleanup(stack.close)
            base = stack.enter_context(tempfile.TemporaryDirectory(prefix="edup-streamline-test-"))
            self.dest = Path(base) / "test sdk"
            self.x64 = image(0x8664)
            self.files = {marker: header, dll: self.x64}
            self.pins = {marker: header_pin, dll: x64_pin}
            stack.enter_context(mock.patch.dict(globals(), {"FILES": self.pins}))
            self.urlopen = stack.enter_context(mock.patch.object(
                urllib.request, "urlopen", side_effect=AssertionError("unexpected download")))

        def run_cli(self, args, code):
            output = io.StringIO()
            with contextlib.redirect_stdout(output), contextlib.redirect_stderr(output):
                result = main(args)
            self.assertEqual(result, code, output.getvalue())
            return output.getvalue()

        def fetch_archive(self, code, archive_pin=None):
            buf = io.BytesIO()
            with zipfile.ZipFile(buf, "w") as archive:
                for name, data in self.files.items():
                    archive.writestr(name, data)
            data = buf.getvalue()
            self.urlopen.side_effect = None
            self.urlopen.return_value = io.BytesIO(data)
            with mock.patch.dict(globals(), {"ARCHIVE_SIZE": len(data),
                                             "ARCHIVE_SHA256": archive_pin or hashlib.sha256(data).hexdigest()}):
                return self.run_cli(["--dest", str(self.dest)], code)

        def test_fetch_under_default_temp_verify_and_reuse(self):
            self.files["extra.dll"] = b"not part of the SDK subset"
            self.fetch_archive(0)
            installed = {path.relative_to(self.dest).as_posix(): path.read_bytes()
                         for path in self.dest.rglob("*") if path.is_file()}
            self.assertEqual(installed, {marker: header, dll: self.x64})
            self.urlopen.side_effect = AssertionError("verified caches must be reused")
            self.run_cli(["--verify", str(self.dest)], 0)
            self.run_cli(["--dest", str(self.dest)], 0)

        def link_directory(self, link, target):
            try:
                link.symlink_to(target, target_is_directory=True)
            except (OSError, NotImplementedError) as error:
                self.skipTest(f"directory symlinks unavailable: {error}")

        def test_fetch_under_linked_temp_ancestor_and_dry_run(self):
            real_parent = self.dest.parent / "real temp"
            real_parent.mkdir()
            linked_parent = self.dest.parent / "linked temp"
            self.link_directory(linked_parent, real_parent)
            with tempfile.TemporaryDirectory(dir=linked_parent) as base:
                root = Path(base)
                self.dest = root / "missing parent" / "test sdk"
                with mock.patch.object(tempfile, "TemporaryFile", side_effect=AssertionError("unexpected temp file")):
                    self.run_cli(["--dest", str(self.dest), "--dry-run"], 0)
                self.assertEqual(list(root.iterdir()), [])
                self.fetch_archive(0)
                self.assertEqual((self.dest / marker).read_bytes(), header)
                self.assertEqual((self.dest / dll).read_bytes(), self.x64)
                self.run_cli(["--verify", str(self.dest)], 0)
                self.urlopen.side_effect = AssertionError("verified caches must be reused")
                self.run_cli(["--dest", str(self.dest)], 0)

        def test_reject_linked_destination_and_preserve_target(self):
            self.fetch_archive(0)
            target = self.dest.parent / "existing sdk"
            self.dest.rename(target)
            self.urlopen.side_effect = AssertionError("linked destinations must not download")
            for linked_target in (target, self.dest.parent / "missing sdk"):
                with self.subTest(target=linked_target.name):
                    self.link_directory(self.dest, linked_target)
                    try:
                        for mode in ([], ["--dry-run"]):
                            with self.subTest(mode=mode):
                                self.assertIn("link or reparse point", self.run_cli(["--dest", str(self.dest), *mode], 2))
                        self.assertTrue(self.dest.is_symlink())
                    finally:
                        self.dest.unlink()
            self.assertEqual((target / marker).read_bytes(), header)
            self.assertEqual((target / dll).read_bytes(), self.x64)
            self.assertFalse((self.dest.parent / "missing sdk").exists())

        def test_reject_dangling_ancestor_before_download(self):
            root = self.dest.parent
            missing = root / "missing target"
            dangling = root / "dangling parent"
            self.link_directory(dangling, missing)
            self.dest = dangling / "nested" / "test sdk"
            with mock.patch.object(tempfile, "TemporaryFile", side_effect=AssertionError("invalid ancestor started a download")) as download:
                for mode in ([], ["--dry-run"]):
                    with self.subTest(mode=mode):
                        output = self.run_cli(["--dest", str(self.dest), *mode], 2)
                        self.assertIn("dangling link or reparse point", output)
                download.assert_not_called()
            self.urlopen.assert_not_called()
            self.assertTrue(dangling.is_symlink())
            self.assertFalse(missing.exists())
            self.assertEqual(list(root.iterdir()), [dangling])

        def test_reject_non_directory_destination_without_writes(self):
            self.dest.write_bytes(b"existing user data")
            original_lstat = Path.lstat

            def missing_child(path, *args, **kwargs):
                # The child error may not identify its non-directory ancestor.
                if path == self.dest / "sdk":
                    raise FileNotFoundError(str(path))
                return original_lstat(path, *args, **kwargs)

            with mock.patch.object(tempfile, "TemporaryFile", side_effect=AssertionError("unexpected temp file")), \
                 mock.patch.object(Path, "mkdir", side_effect=AssertionError("unexpected directory creation")), \
                 mock.patch.object(Path, "open", side_effect=AssertionError("unexpected file access")), \
                 mock.patch.object(Path, "lstat", missing_child):
                for dest in (self.dest, self.dest / "sdk"):
                    for mode in ([], ["--dry-run"]):
                        with self.subTest(dest=dest, mode=mode):
                            output = self.run_cli(["--dest", str(dest), *mode], 2)
                            if dest == self.dest:
                                self.assertIn("non-directory", output)
                            self.assertNotIn("Would fetch", output)
            self.assertEqual(self.dest.read_bytes(), b"existing user data")
            self.assertEqual(list(self.dest.parent.iterdir()), [self.dest])

        def test_reject_unpinned_archive_before_writing(self):
            self.assertIn("archive size or SHA-256", self.fetch_archive(2, archive_pin="0" * 64))
            self.assertFalse(self.dest.exists())

        def test_interrupted_publication_can_be_retried(self):
            original_open = Path.open

            def interrupt(path, mode="r", *args, **kwargs):
                if path == self.dest / dll and mode == "xb":
                    raise KeyboardInterrupt
                return original_open(path, mode, *args, **kwargs)

            with mock.patch.object(Path, "open", interrupt):
                with self.assertRaises(KeyboardInterrupt):
                    self.fetch_archive(0)
            self.assertFalse(self.dest.exists(), "interrupted fetch left an unusable SDK cache")
            self.fetch_archive(0)
            self.run_cli(["--verify", str(self.dest)], 0)

        def test_reject_file_hash_mismatch_before_writing(self):
            self.files[marker] = b"wrong!\n"
            self.assertIn(f"{marker}: SHA-256", self.fetch_archive(2))
            self.assertFalse(self.dest.exists())

        def test_reject_x86_image_with_matching_hash_before_writing(self):
            self.files[dll] = image(0x14C)
            self.pins[dll] = x86_pin
            self.assertIn(f"{dll}: invalid x64 PE image", self.fetch_archive(2))
            self.assertFalse(self.dest.exists())

        def test_verify_reports_missing_and_modified_files(self):
            self.assertIn(marker, self.run_cli(["--verify", str(self.dest)], 2))
            self.assertFalse(self.dest.exists())
            self.fetch_archive(0)
            (self.dest / marker).write_bytes(b"wrong!\n")
            self.assertIn(f"{marker}: SHA-256", self.run_cli(["--verify", str(self.dest)], 2))
            self.urlopen.side_effect = AssertionError("existing failed SDK must be preserved")
            self.assertIn("existing SDK failed verification", self.run_cli(["--dest", str(self.dest)], 2))
            self.assertEqual((self.dest / marker).read_bytes(), b"wrong!\n")

        def test_dry_run_shows_pins_without_downloading_or_creating_paths(self):
            with mock.patch.object(tempfile, "TemporaryFile", side_effect=AssertionError("unexpected temp file")):
                output = self.run_cli(["--dest", str(self.dest), "--dry-run"], 0)
            self.assertIn(str(self.dest), output)
            self.assertIn(x64_pin[1], output)
            self.assertEqual(list(self.dest.parent.iterdir()), [])

        def test_dry_run_lists_dlss_g_runtime_dependencies(self):
            with mock.patch.dict(globals(), {"FILES": production_pins}):
                output = self.run_cli(["--dest", str(self.dest), "--dry-run"], 0)
            for name in ("bin/x64/sl.reflex.dll", "bin/x64/nvngx_dlssg.dll"):
                with self.subTest(name=name):
                    self.assertIn(f"\n  {name} (", output)

    suite = unittest.defaultTestLoader.loadTestsFromTestCase(FetchTests)
    return 0 if unittest.TextTestRunner().run(suite).wasSuccessful() else 1


if __name__ == "__main__":
    sys.exit(main())
