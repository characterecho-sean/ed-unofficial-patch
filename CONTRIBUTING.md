# Contributing to ED Unofficial Patch

Contributions come in as pull requests, from a fork or, for collaborators,
from a branch in this repository. Pull requests target `development`, the
default branch; `main` holds the released state, and only the maintainer
updates it, tags, and releases.

A pull request merges once someone other than its author approves it and its
checks pass. Changes to the paths in `.github/CODEOWNERS` (workflows, signing,
packaging, release credits) also need the maintainer's approval. Pull
requests merge with a merge commit, whose subject is the pull request title,
so the title should say what the change does and name its issue. Open a pull
request as a draft while it is in progress: CI runs once it is marked ready.

## Before you open a PR

Read the project references that apply to your change:

- **[CODING_STANDARDS.md](CODING_STANDARDS.md)** — the review bar applied to
  every diff (evidence-backed claims, red-before-green tests, single ownership
  of logic and vocabulary, safe shared outputs, full route coverage, and
  address/offset hygiene).
- **[docs/building.md](docs/building.md)** — prerequisites, pinned dependency
  fetchers (`tools/fetch_*.py`), local Windows builds, Linux compile-only
  setup, and GitHub Actions artifacts.
- **[GLOSSARY.md](GLOSSARY.md)** — canonical terms for game builds, bindings,
  build-map statuses, cameras, and draw paths.

## Branch naming

Name every new pull request branch `<type>/<area>/<slug>` so reviewers can read
its intent and subsystem at a glance:

- **Lowercase ASCII only** (`a-z`, `0-9`, `-`), single hyphens inside `<slug>`,
  no underscores, and at most 72 characters total.
- **Optional leading issue number** in `<slug>` (for example,
  `fix/flat/260-ui-quality-above-ss-1`).
- **One `<area>` per branch** — keep three `/`-separated segments. When a
  change spans layers, pick the primary subsystem in this order: upscaler >
  graphics API > rendering mode > app or infrastructure (for example, an FSR 4
  D3D12 interop fix uses `fsr4`; a shared D3D12 capability probe uses `dx12`).
- **Name the change, not the tool.** Prefix new pull request branches with
  `<type>/<area>/` from the tables below rather than a tool, editor, or
  provider name.

### `<type>`

| Type | Use for |
|---|---|
| `feat` | New user-facing feature or capability |
| `fix` | Bug fix, crash fix, visual defect, or regression |
| `perf` | Frame-time, CPU, GPU, or VRAM optimisation without changing intended behaviour |
| `refactor` | Internal restructuring with no intended user-visible change |
| `diag` | Temporary diagnostic instruments, censuses, or logging probes |
| `test` | Standalone test rigs, fixtures, or CI flake fixes |
| `docs` | Documentation, wiki pages, investigation notes, or repository guides |
| `chore` | Build, CI, packaging, tooling, dependencies, localisation, or retiring obsolete keys |

### `<area>`

| Group | Areas | Covers |
|---|---|---|
| Graphics APIs | `dx11`, `dx12` | `src/d3d11/` proxy, hooks, draw path, and shaders; D3D12 caps and interop |
| Upscalers & FG | `dlss`, `fsr3`, `fsr4`, `xess`, `dittosr`, `upscaler` | DLSS/DLAA, FSR 3, FSR 4, XeSS/XeSS-FG/XeLL, DittoSR, and shared temporal/AA/sharpening pipeline (`upscaler`) |
| Modes & game | `openxr`, `vr`, `flat`, `ui`, `retarget` | `src/openxr/` and OpenVR ABI; VR stereo/on-foot/vscreen/cockpit; flat profile; HUD/menus/F8/EDHM; game-build retargeting (`retarget`) |
| App & platform | `launcher`, `linux`, `plugins`, `config`, `l10n` | `src/installer/` launcher and updater; Linux/Proton/Steam Deck packaging; `src/plugins/`; `edup.ini`/`edup-flat.ini`/hotkeys; translations |
| Core, infra & docs | `core`, `tools`, `ci`, `wiki`, `agents`, `repo` | `src/common/` shared infrastructure; `tools/` CLIs and rigs; `.github/`, `build.bat`, `package.bat`, and signing; `wiki/`; `AGENTS.md` and `.agents/`; root repo docs |

Examples: `perf/dx11/323-mapmemo-hot-paths`, `diag/dx12/256-upscaler-caps`,
`feat/fsr4/linux-amd-dxvk-conf`, `fix/xess/fg-exclusive-fullscreen`,
`fix/linux/305-steam-handoff`, `chore/retarget/build-334925`,
`docs/wiki/294-expand-faq`.

### Exceptions

These branches stay outside `<type>/<area>/<slug>`:

- Long-lived branches (`development`, `main`).
- Automated bot branches (`l10n_development`, `dependabot/*`).
- Workflow-bound hotfix release branches (`codex/release-*`).
- Pre-existing open pull request branches (leave them as named).

## Scope and config rules

- **One feature or fix per PR.** A reviewer should be able to approve it by
  understanding one change. Put an adjacent fix, a refactor the change needs,
  or a tooling change in its own PR rather than folding it in, and open a
  GitHub issue for adjacent bugs you are not fixing. Reference tracked issues
  in commits and PRs (`(#N)` or `Closes #N`).
- **Ask before removing or renaming features or config keys.** Quote the exact
  key and its current behaviour in an issue or PR discussion first.
- **Config keys describe user-visible behaviour**, not internal implementation
  names (`on`, `off`, `auto`). A fix that always helps gets no toggle.
- **Never commit or paste decompiled game code** into the repository, pull
  requests, or issues.
- **Keep tracked text clean** of hidden Unicode characters (zero-width, bidi,
  or tag characters; checked by `tools/check_agent_material.py`).

## Validation expectations

Match validation to what your PR changes, and report every check you ran, the
commit SHA it ran on, and every check you skipped with the reason:

- **Docs-only changes** (`*.md` at root, `docs/*.md`, `wiki/*.md`, issue
  templates): pass the repository's light gates (`tools/check_status_blocks.py`
  and `tools/check_agent_material.py`, including their `--self-test` modes).
- **Python tools (`tools/*.py`):** every CLI carries `--self-test` and is wired
  into `build.bat` (verified by `tools/check_tool_conventions.py`). Every
  file-writing tool supports `--dry-run`, which writes nothing at all.
- **C++ or build changes:** require a full native Windows validation build:
  - On native Windows, run `build.bat --wait-lock` (by absolute path) before
    committing.
  - On Linux or macOS, push your PR branch so GitHub Actions runs the full
    **Native Windows build** workflow (`.github/workflows/release.yml`). A
    Linux Wine `--compile-only` build is for local compile checks and Proton
    test flights only, not merge validation.
- **Bug fixes:** include a test that fails before the fix and passes after it,
  and say so in the PR description.
- **Rendering or VR changes:** name the headset, VR runtime (OpenVR, Oculus
  LibOVR, or OpenXR), and per-eye render setup you flew, or state clearly that
  a headset flight is still needed.
