#!/usr/bin/env python3
"""Break approved FSR behaviors in temporary copies and require their rig failures.

--dry-run writes nothing. --self-test checks anchors and that dry-run creates
no directory or process. --run uses the existing rig's isolated API fixture;
it never changes production sources or a shared SDK.
"""
import argparse
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
from unittest.mock import patch

ROOT = Path(__file__).resolve().parents[2]
CAMERA = "src/d3d11/fg_camera_parameters.h"
BACKEND = "src/d3d11/fsr_fg_backend.cpp"
HOST = "src/d3d11/fg_host.cpp"
UNITS = ("tools/fg_host_test/fg_host_test.cpp", HOST,
         "src/d3d11/dlss_fg_backend.cpp", BACKEND, "src/d3d11/fidelityfx_runtime.cpp",
         "src/common/config.cpp", "src/common/log.cpp")
RESIZE_FIXED = '''            const auto result = s.api.destroy(&s.context, nullptr);
            if (result != FFX_API_RETURN_OK) {
                // Destruction may have partially changed SDK state. Retain
                // its descriptors/resources and never configure or retry it.
                s.drainFailed = true;
                Fail("resize context destruction", result); return;
            }
            if (!MakeContext(desc.Width, desc.Height, desc.Format, why, sizeof(why))) {
                Fail("resize context creation", 0, why); return;
            }'''
RESIZE_ORIGINAL = '''            if (s.api.destroy(&s.context, nullptr) != FFX_API_RETURN_OK ||
                !MakeContext(desc.Width, desc.Height, desc.Format, why, sizeof(why))) {
                Fail("resize context", 0); return;
            }'''
MUTATIONS = (
    ("origin", CAMERA, "out.position[i] = rows[5][i];", "out.position[i] = 0.f;",
     "physical camera metadata carries", False),
    ("direction", CAMERA, "directionError > 1.e-6", "false", "inconsistent direction receipt", False),
    ("projection", CAMERA, "rows[0][2] != 0.f", "false", "non-infinite depth projection", False),
    ("finite-origin", CAMERA, "if (!std::isfinite(value)) return out;", "if (false) return out;",
     "non-finite world position", False),
    ("off-centre", CAMERA, "std::abs(shiftX) > 2.e-6", "false",
     "off-centre unjittered projection", False),
    ("no-sdk-tags", BACKEND, "bool FsrFgBackend::TagRenderInputs(const FgRenderInputs&) { return false; }",
     "bool FsrFgBackend::TagRenderInputs(const FgRenderInputs&) { return true; }", "unavailable FSR refuses input tags", False),
    ("two-times", BACKEND, "maximum_ = 1;", "maximum_ = 2;", "runtime-confirmed FSR provider", True),
    ("hud-follow", BACKEND, "bool HudCanFollow() const override { return false; }",
     "bool HudCanFollow() const override { return true; }", "FSR-FG finds the UI by comparing", False),
    ("hud-hold", HOST, "const bool forceHold = pose.onFoot || !s.backend->HudCanFollow();",
     "const bool forceHold = pose.onFoot;", "cannot carry FOLLOW holds the HUD", False),
    ("com-unwrap", "src/d3d11/fg_com_identity.h", "    return inner;\n}",
     "    inner->Release();\n    object->AddRef();\n    return object;\n}", "forwards its identity yields the runtime", False),
    ("frame-time-counter", "src/d3d11/fg_frame_time.h", "    return static_cast<float>(ms);",
     "    return std::isfinite(fallback) ? fallback : 0.f;", "tick-clock delta read 0 ms times at 11.1 ms", False),
    ("hud-source", BACKEND, "if (hudless) config.HUDLessColor", "if (false) config.HUDLessColor",
     "HOLD/FOLLOW and on-foot+menus", True),
    ("camera-receipt", BACKEND, "prepare.viewSpaceToMetersFactor = camera.viewSpaceToMeters;",
     "prepare.viewSpaceToMetersFactor = 0.f;", "AMD receives physical camera/jitter/reset/motion inputs", True),
    ("callback-wait", BACKEND, "State& s = *state_;\n    // No render-thread Present",
     "State& s = *state_;\n    std::lock_guard<std::recursive_mutex> held(s.mutex);\n    // No render-thread Present",
     "SDK worker callback drains without holding", True),
    ("freshness", BACKEND, "slot->renderId == id && slot->presentationId == id &&",
     "true && slot->presentationId == id &&",
     "stale render tags fail open", True),
    ("runtime-failure", BACKEND,
     'Fail("prepare dispatch", result != FFX_API_RETURN_OK ? result : static_cast<uint32_t>(hr));',
     ';', "runtime preparation failure disables", True),
    ("coexistence", BACKEND,
     "\n        if (s.context && s.api.destroy(&s.context, nullptr) != FFX_API_RETURN_OK) {\n            state_.release(); return;",
     "\n        if (false) {\n            state_.release(); return;", "FG shutdown releases its contexts while the SR client", True),
    ("resize-destroy", BACKEND, RESIZE_FIXED, RESIZE_ORIGINAL,
     "failed resize destroy retains SDK state", True),
    ("null-user", BACKEND, "!user || !params || !params->commandList", "false || !params || !params->commandList",
     "null callback user is rejected", True),
    ("null-params", BACKEND, "!user || !params || !params->commandList", "!user || false || !params->commandList",
     "null callback params are rejected", True),
    ("null-command-list", BACKEND, "!user || !params || !params->commandList", "!user || !params || false",
     "null callback command list is rejected", True),
    ("end-present-wait", BACKEND,
     "// Steady-state presentation records a GPU-only fence; never block the CPU here.",
     "Drain();", "steady-state presentation never stalls on WAIT_FOR_PRESENTS_DX12", True),
    ("frame-id-slot", BACKEND,
     "candidate.armed && static_cast<uint64_t>(candidate.renderId) == params->frameID",
     "candidate.armed && static_cast<uint64_t>(s.currentId) == params->frameID",
     "pipelined out-of-order generation callback for frame N succeeds after BeginPresent(N+1)", True),
)


def run(args):
    selected = [m for m in MUTATIONS if args.sdk or not m[-1]]
    if args.sdk:
        # The no-SDK branch has separate compile coverage in the same run.
        selected = [m for m in selected if m[0] != "no-sdk-tags"]
    if args.only:
        selected = [m for m in selected if m[0] in args.only.split(",")]
        if not selected:
            raise ValueError("no matching mutations")
    if args.dry_run:
        for name, *_ in selected:
            print("would compile and require protected failure:", name)
        return 0
    if not args.fixture_dir:
        raise ValueError("--fixture-dir is required for --run")
    env = os.environ.copy()
    compiler, runner = ["cl.exe"], []
    path = str
    if os.name != "nt":
        sys.path.insert(0, str(ROOT / "tools"))
        import linux_toolchain as tc
        layout = tc.Layout(tc.toolchain_home(ROOT))
        env = tc.wine_env(layout, "mutation-check", [])
        compiler, runner, path = ["wine", str(layout.cl)], ["wine"], tc.to_wine
    bad = 0
    with tempfile.TemporaryDirectory(prefix="fg_mutants_") as temp:
        base = Path(temp)
        for name, source, old, new, expected, sdk_required in selected:
            tree = base / name
            for folder in ("src/common", "src/d3d11", "src/openxr", "tools/fg_host_test"):
                destination = tree / folder
                destination.mkdir(parents=True)
                for item in (ROOT / folder).iterdir():
                    if item.is_file() and item.suffix in (".h", ".inl"):
                        shutil.copy2(item, destination / item.name)
            for unit in UNITS:
                shutil.copy2(ROOT / unit, tree / unit)
            target = tree / source
            text = target.read_text(encoding="utf-8")
            if text.count(old) != 1:
                raise ValueError("mutation anchor is ambiguous: " + name)
            target.write_text(text.replace(old, new), encoding="utf-8")
            use_sdk = bool(args.sdk and name != "no-sdk-tags")
            exe = tree / "fg_host_test.exe"
            flags = ["/nologo", "/O2", "/MT", "/std:c++17", "/EHsc", "/W4", "/DWIN32_LEAN_AND_MEAN",
                     "/DNOMINMAX", "/DUNICODE", "/D_UNICODE", "/D_CRT_SECURE_NO_WARNINGS",
                     "/DEDVR_HAVE_FSR4=" + str(int(use_sdk)), "/I" + path(tree / "src/d3d11"),
                     "/Fo" + path(tree) + "\\", "/Fe" + path(exe)]
            if use_sdk:
                flags += ["/I" + path(Path(args.sdk).resolve() / "include")]
                for dll in ("amd_fidelityfx_loader_dx12.dll", "amd_fidelityfx_framegeneration_dx12.dll"):
                    shutil.copy2(Path(args.fixture_dir) / dll, tree / dll)
            built = subprocess.run(compiler + flags + [path(tree / unit) for unit in UNITS] +
                                   ["/link", "/INCREMENTAL:NO", "kernel32.lib", "user32.lib", "advapi32.lib"],
                                   env=env, cwd=tree, capture_output=True, text=True, timeout=120)
            if built.returncode:
                print(name + ": compile failure\n" + built.stdout + built.stderr)
                bad += 1
                continue
            result = subprocess.run(runner + [str(exe), "--self-test"], env=env, cwd=ROOT,
                                    capture_output=True, text=True, timeout=120)
            caught = result.returncode != 0 and any(line.startswith("FAIL: ") and expected in line
                                                   for line in result.stdout.splitlines())
            print(name + (": caught" if caught else ": NOT CAUGHT\n" + result.stdout + result.stderr))
            bad += not caught
    return int(bad != 0)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--self-test", action="store_true")
    parser.add_argument("--run", action="store_true")
    parser.add_argument("--dry-run", action="store_true")
    parser.add_argument("--sdk")
    parser.add_argument("--fixture-dir")
    parser.add_argument("--only")
    args = parser.parse_args()
    if args.self_test:
        for name, source, old, new, expected, _ in MUTATIONS:
            assert (ROOT / source).read_text(encoding="utf-8").count(old) == 1, name
            assert old != new and expected in (ROOT / "tools/fg_host_test/fsr_fg_cases.h").read_text(encoding="utf-8"), name
        args.dry_run = True
        with patch("tempfile.TemporaryDirectory", side_effect=AssertionError("dry-run wrote")), \
             patch("subprocess.run", side_effect=AssertionError("dry-run started a process")):
            assert run(args) == 0
        print("fg_host mutants: self-test passed")
        return 0
    if not args.run and not args.dry_run:
        parser.error("choose --self-test, --run or --dry-run")
    return run(args)


if __name__ == "__main__":
    raise SystemExit(main())
