#!/usr/bin/env python3
"""Exercise the production stream-pool resize boundary against fake game objects.

--self-test compiles and runs the real SEH helper with MSVC.
--dry-run reads source and reports the plan without writes or processes.
--root selects another source tree for regression and mutation checks.
"""
import argparse
import os
from pathlib import Path
import re
import subprocess
import sys
import tempfile
from unittest.mock import patch

sys.dont_write_bytecode = True
ROOT = Path(__file__).resolve().parents[2]
CONSTANTS = (
    "kMinValidPtr", "kFresSetMaxStreamsRva", "kFresServiceGlobalRva", "kOffFresServiceSched",
    "kOffFresServiceMgr", "kOffFresMgrPool", "kOffFresMgrActive",
    "kOffFresPoolAlloc", "kOffFresPoolFree", "kOffFresPoolCap", "kOffFresActiveCount",
)


def helper(source, name):
    match = re.search(r"^__declspec\(noinline\) bool " + re.escape(name)
                      + r"\([^;{]*\) noexcept \{", source, re.M)
    if not match:
        raise ValueError("missing production pool helper")
    start = match.start()
    depth = 0
    for token in re.finditer(r'//[^\n]*|/\*.*?\*/|"(?:\\.|[^"\\])*"|[{}]', source[start:], re.S):
        if token.group() == "{":
            depth += 1
        elif token.group() == "}":
            depth -= 1
            if depth == 0:
                return source[start:start + token.end()]
    raise ValueError("unterminated production pool helper")


def translation_unit(root):
    source = (root / "src/d3d11/stream_boost.cpp").read_text(encoding="utf-8")
    declarations = []
    for name in CONSTANTS:
        matches = re.findall(r"^constexpr [^\n]*\b" + name + r"\s*=.*?;", source, re.M)
        if len(matches) != 1:
            raise ValueError("expected one production constant: " + name)
        declarations.append(matches[0])
    for pattern in (r"struct PoolSnapshot \{.*?\n\};", r"using SetMaxStreamsFn = .*?;", r"using SchedLockFn = .*?;"):
        match = re.search(pattern, source, re.S)
        if not match:
            raise ValueError("missing production type: " + pattern)
        declarations.append(match.group())
    return ('#include <windows.h>\n#include <cstdint>\n#include <cstring>\n'
            '#include "src/d3d11/stream_boost_core.h"\n'
            'using namespace edvr::stream_boost;\n'
            + "\n".join(declarations) + "\n" + helper(source, "readPoolSnapshot")
            + "\n" + helper(source, "setMaxStreamsIfPoolIdleLocked")
            + '\n#include "pool_cases.h"\nint main() { return runPoolCases(); }\n')


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--self-test", action="store_true")
    parser.add_argument("--dry-run", action="store_true")
    parser.add_argument("--root", type=Path, default=ROOT)
    args = parser.parse_args(argv)
    root = args.root.resolve()
    source = translation_unit(root)
    if args.dry_run:
        print("dry-run: compile the production pool helper and run its boundary cases; no writes")
        return 0
    if not args.self_test:
        parser.error("choose --self-test or --dry-run")
    with patch.object(tempfile, "TemporaryDirectory", side_effect=AssertionError("dry-run created a directory")), \
         patch.object(Path, "write_text", side_effect=AssertionError("dry-run wrote a file")), \
         patch.object(subprocess, "run", side_effect=AssertionError("dry-run started a process")):
        if main(["--dry-run", "--root", str(root)]) != 0:
            raise AssertionError("dry-run failed")
    env = os.environ.copy()
    compiler, runner, path = ["cl.exe"], [], str
    if os.name != "nt":
        sys.path.insert(0, str(ROOT / "tools"))
        import linux_toolchain as tc
        layout = tc.Layout(tc.toolchain_home(ROOT))
        env = tc.wine_env(layout, "stream-pool-test", [])
        env["WINEDEBUG"] = "-all"
        compiler, runner, path = ["wine", str(layout.cl)], ["wine"], tc.to_wine
    with tempfile.TemporaryDirectory(prefix="stream-pool-test-") as directory:
        work = Path(directory)
        cpp, exe = work / "pool.cpp", work / "pool.exe"
        cpp.write_text(source, encoding="utf-8")
        command = compiler + ["/nologo", "/std:c++17", "/EHsc", "/W4", "/WX", "/MT", "/DNOMINMAX",
                              "/I" + path(root), "/I" + path(Path(__file__).parent),
                              "/Fo" + path(work) + "\\", "/Fe" + path(exe), path(cpp),
                              "/link", "/INCREMENTAL:NO", "kernel32.lib"]
        subprocess.run(command, cwd=work, env=env, check=True, timeout=120)
        return subprocess.run(runner + [str(exe)], cwd=work, env=env, check=False, timeout=60).returncode


if __name__ == "__main__":
    raise SystemExit(main())
