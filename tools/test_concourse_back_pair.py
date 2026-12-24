#!/usr/bin/env python3
"""Compile the real concourse back-pair routes against a fake D3D boundary.

--self-test runs behavior checks, not source-text or log-string assertions.
--dry-run reads inputs and reports the compiler without writing anything.
--root selects another source tree for red-before-green and mutation proofs.
"""
import argparse
import os
from pathlib import Path
import re
import shutil
import subprocess
import tempfile
from unittest.mock import patch

ROOT = Path(__file__).resolve().parent.parent
FUNCTIONS = (
    "bdFrontPair", "bdFrontSize", "makeFrontPair", "storeFrontPair",
    "releaseBackPair", "ensureBackPair", "backdropPublishFront", "backdropReset",
    "vrBakeHoldsCube", "bakeTick", "concoursePaneBakeArm",
    "concoursePaneVrBakeArm", "concoursePaneBakeCancel",
)


def route(source, name):
    pattern = rf"^(?:void|bool|UINT|BackdropFrontStore&) {name}\([^\n]*\) noexcept \{{"
    matches = list(re.finditer(pattern, source, re.M))
    if len(matches) != 1:
        raise ValueError(f"expected one definition of {name}, got {len(matches)}")
    start = matches[0].start()
    depth = 0
    # Braces inside comments and ordinary strings do not delimit a function.
    tokens = r'//[^\n]*|/\*.*?\*/|"(?:\\.|[^"\\])*"|[{}]'
    for token in re.finditer(tokens, source[start:], re.S):
        if token.group() == "{":
            depth += 1
        elif token.group() == "}":
            depth -= 1
            if depth == 0:
                return source[start:start + token.end()]
    raise ValueError(f"unterminated definition of {name}")


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--self-test", action="store_true")
    parser.add_argument("--dry-run", action="store_true")
    parser.add_argument("--root", type=Path, default=ROOT)
    args = parser.parse_args(argv)
    root = args.root.resolve()
    source = (root / "src/d3d11/concourse_pane.cpp").read_text(encoding="utf-8")
    functions = "\n\n".join(route(source, name) for name in FUNCTIONS)
    compiler = shutil.which("cl" if os.name == "nt" else "g++")
    if not compiler:
        parser.error("MSVC cl (Windows) or g++ (other hosts) is required")
    if args.dry_run:
        print(f"dry-run: compile {len(FUNCTIONS)} production routes with {compiler}; no writes")
        return 0
    if args.self_test:
        with patch.object(tempfile, "TemporaryDirectory", side_effect=AssertionError("dry-run created a directory")), \
             patch.object(Path, "write_text", side_effect=AssertionError("dry-run wrote a file")), \
             patch.object(subprocess, "run", side_effect=AssertionError("dry-run started a process")):
            if main(["--dry-run", "--root", str(root)]) != 0:
                raise AssertionError("dry-run failed")
    fixture = ROOT / "tools/optimized_station_test/concourse_back_pair_routes.h"
    with tempfile.TemporaryDirectory(prefix="concourse-back-pair-") as directory:
        work = Path(directory)
        generated = work / "routes.cpp"
        generated.write_text(
            '#include "concourse_back_pair_routes.h"\n' + functions
            + '\nint main(int argc, char**) { if (argc > 1) { prepareFrontPairExitCheck(); return 0; } '
            + 'runBackPairRoutes(); concourseFrontPairTests(checkRoute); concourseCubeSizeTests(checkRoute); concourseBackPairTests(checkRoute); '
            + 'std::printf("concourse combined: %d checks, %d failures\\n", checks, failures); return failures ? 1 : 0; }\n', encoding="utf-8")
        binary = work / ("routes.exe" if os.name == "nt" else "routes")
        if os.name == "nt":
            command = [compiler, "/nologo", "/std:c++17", "/EHsc", "/W4",
                       f"/I{fixture.parent}", f"/I{root}", str(generated), f"/Fe{binary}"]
        else:
            command = [compiler, "-std=c++17", "-pthread", "-Wall", "-Wextra", "-pedantic",
                       "-I", str(fixture.parent), "-I", str(root), str(generated), "-o", str(binary)]
        subprocess.run(command, cwd=work, check=True)
        result = subprocess.run([str(binary)], cwd=work, check=False)
        if result.returncode:
            return result.returncode
        return subprocess.run([str(binary), "--process-exit"], cwd=work, check=False).returncode


if __name__ == "__main__":
    raise SystemExit(main())
