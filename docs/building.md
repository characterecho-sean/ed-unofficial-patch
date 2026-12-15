# Building ED Unofficial Patch

How to build ED-UP from source, check the build without the game or a headset,
and what the optional DLSS mode and the release package need.

Building needs Visual Studio 2022 with the C++ workload, and Python with the
numpy and Pillow packages, which several of the tools the build runs import:

```
python -m pip install --require-hashes --only-binary :all: -r tools\requirements.txt
```

### Python requirements

`tools\requirements.txt` is a hash-pinned lock compiled from
`tools\requirements.in`; edit the `.in` and regenerate, never the lock by hand.
`--require-hashes` refuses any downloaded file whose SHA-256 is not in the
lock, and `--only-binary :all:` refuses source distributions, which run
arbitrary code at install time. CI installs the same way, so a package that
PyPI republishes or a compromised release cannot reach the build that makes
release assets.

To bump a version, run from the repository root:

```
python -m piptools compile --generate-hashes --strip-extras tools\requirements.in -o tools\requirements.txt
```

Read the new release's notes and PyPI release history first, since the hashes
are taken from PyPI at that moment, then review the diff and run the build.
Use a clean virtual environment, with only this lock installed, for
`tools\sign_manifest.py` and `tools\artifact_signing.py`: they hold the signing
keys and need nothing beyond the standard library.

For a release-capable build, fetch the pinned dependencies. The fetch tools
verify their sources and staged files; the build verifies them again:

```
python tools\fetch_ngx.py
python tools\fetch_ffx_dx11.py
python tools\fetch_xess.py
python tools\fetch_fsr4.py
python tools\fetch_openxr_loader.py
```

Each tool except the OpenXR loader's writes to its own folder under
`%LOCALAPPDATA%\EDUP`, one copy per machine that every checkout uses. The build
takes the first copy it finds, in this order: the SDK's environment variable,
the checkout's `third_party\`, `%LOCALAPPDATA%\EDUP`, `%LOCALAPPDATA%\EDVR`. The
last one is where the tools wrote before the rename to ED-UP. The build still
reads it, and nothing writes, moves or deletes it. `python tools\sdk_paths.py`
lists the copies on a machine.

`fetch_fsr4.py` stages the pinned FidelityFX SDK v2.4.0 subset into
`%LOCALAPPDATA%\EDUP\fsr4-sdk`. It includes the public C headers for upscaling and
DX12 frame generation, plus AMD's signed shared loader, FSR 4.1.2 upscaler and
FSR Frame Generation 4.0.2 DLLs. [AMD SDK release notes](https://github.com/GPUOpen-LibrariesAndSDKs/FidelityFX-SDK/releases/tag/v2.4.0)

If verification reports missing frame-generation files, rerun the fetcher for
that SDK location.
The fetcher resolves existing parent aliases, including macOS's `/var`, but
refuses a linked SDK destination, including a Windows junction. Fetch and
`--dry-run` apply the same destination checks. For a worktree that reads a
shared SDK through a link, run the fetcher at the SDK's owning location.
Read-only `--verify` can use the link.

`third_party\fsr4` or `EDUP_FSR4_SDK` can supply another copy.
`EDUP_FSR4_SDK=none` forces a build without it. A build with no SDK still
succeeds, and `fix.temporal_aa = fsr4` then refuses at run time.
`python tools\install_edup.py --fsr4` installs the loader, upscaler,
frame-generation DLL and licence for developer flights. It refuses an
incomplete runtime set. `--all` includes the set when built; a build without
the SDK still installs its other components. `--verify-only --fsr4` checks
all four files, as does plain `--verify-only` when the effective settings
select FSR 4 upscaling or flat FSR frame generation.

The full build stages the three DLLs and `AMD-FIDELITYFX-LICENSE.txt` in
`build\`. Packaging requires all four files for the manual-install ZIP and
the launcher's `ed-up-fsr4-<hash>.zip`. The launcher installs them under the
same ownership rules as XeSS. AMD's licence allows redistributing the
binaries unmodified, so they keep AMD's Authenticode signatures. [Pinned SDK licence](https://github.com/GPUOpen-LibrariesAndSDKs/FidelityFX-SDK/blob/7539ae8b6568ad29ed78a753404351daf3b5cca7/docs/license.md)

### Optional NVIDIA Streamline SDK

```
python tools\fetch_streamline.py
```

The fetcher verifies NVIDIA's Streamline 2.14.16 x64 release archive and stages
28 files. The subset includes headers, license notices, and six production
DLLs: `sl.interposer.dll`, `sl.common.dll`, `sl.dlss_g.dll`, `sl.pcl.dll`,
`sl.reflex.dll`, and `nvngx_dlssg.dll`. Each staged file has its own SHA-256
pin, and the DLLs must be x64 PE images. The default destination is
`%LOCALAPPDATA%\EDUP\streamline-sdk`. Use `--dest third_party\streamline`
for a checkout-local copy or `EDUP_STREAMLINE_SDK` to point the build at an
existing copy. `--verify DIR` checks a copy without downloading, and
`--dry-run` shows the pins without network access or filesystem writes.
[NVIDIA Streamline SDK 2.14.16](https://github.com/NVIDIA-RTX/Streamline/releases/tag/v2.14.16)

The build verifies the selected copy before setting `EDVR_HAVE_STREAMLINE=1`.
If automatic lookup finds no SDK or `EDUP_STREAMLINE_SDK=none` is set, the
build sets `EDVR_HAVE_STREAMLINE=0`. A selected SDK that fails verification
stops the build. Earlier four-DLL caches fail verification because they lack
`sl.reflex.dll` and `nvngx_dlssg.dll`. The fetcher leaves those caches intact.
Use a fresh `--dest` and point `EDUP_STREAMLINE_SDK` at it.

NVIDIA requires Streamline Reflex for DLSS-G and lists `nvngx_dlssg.dll`
alongside the DLSS-G plugin.
[NVIDIA's DLSS-G programming guide](https://github.com/NVIDIA-RTX/Streamline/blob/v2.14.16/docs/ProgrammingGuideDLSS_G.md#80-integrate-sl-reflex),
[NVIDIA's SDK build file](https://github.com/NVIDIA-RTX/Streamline/blob/v2.14.16/CMakeLists.txt#L85-L101)

For a developer runtime test, put the six verified DLLs from the SDK's
`bin\x64` folder in a `streamline` subdirectory beside ED-UP's graphics DLL.
The backend opens the signed interposer from that directory and uses
Streamline's manual DXGI factory proxy for the isolated DX12 presenter.
The flat renderer already provides frame-matched depth, motion, HUD-less
color and UI. DLSS-G still needs an engine timing source that can associate
the real simulation, render submission and Present with one frame and own
Reflex/PCL for that flat session. Until that source is available, choosing
DLSS-G leaves the original presentation path active.
[NVIDIA's manual hooking guide](https://github.com/NVIDIA-RTX/Streamline/blob/v2.14.16/docs/ProgrammingGuideManualHooking.md),
[NVIDIA's PCL guide](https://github.com/NVIDIA-RTX/Streamline/blob/v2.14.16/docs/ProgrammingGuidePCL.md)

NVIDIA's Streamline license permits distribution of covered material with its
copyright and permission notices. The archive also carries third-party
notices, an RTX SDK license and a Reflex SDK license. The RTX SDK license
limits distribution to object code incorporated into an application with
additional functionality and requires protective downstream terms. The
Reflex supplement limits the distributable portions to the items it lists.
The SDK stays in the developer or CI cache. Release bundling requires the
maintainer to confirm the applicable terms and notices for each DLL.
[Streamline license](https://github.com/NVIDIA-RTX/Streamline/blob/625db07d4bca5abc67d781c42af7e7fb0761f1b6/license.txt),
[third-party notices](https://github.com/NVIDIA-RTX/Streamline/blob/625db07d4bca5abc67d781c42af7e7fb0761f1b6/3rd-party-licenses.md),
[release archive with NVIDIA's SDK licenses](https://github.com/NVIDIA-RTX/Streamline/releases/tag/v2.14.16)

### Run the build

```
build.bat --wait-lock --jobs 4
```

That produces the native graphics/runtime pair, `build\openxr_loader.dll`, and
`build\smoke.exe`; the last of these checks the build without the game or a
headset:

```
build\smoke.exe build\d3d11.dll
```

A full build leaves your desktop alone, so you can keep typing in another
window while it runs. The runner holds every test exe to that and fails the
build if one shows a window or takes the keyboard focus; see
`docs\build-focus-steal-2026-09-29.md`.

For a native Windows build from Linux, use the **Native Windows build**
workflow (`.github/workflows/release.yml`). It also runs by itself on every pull
request once it is out of draft (a `codex/release-*` pull request is left to
its branch's push run) and on every `v*` tag, but not on pushes to
`development` or `main`, whose pull requests already ran it. It runs on Windows Server 2022 with
Visual Studio 2022, Python 3.12, and all five pinned dependencies. It invokes
the full `build.bat --wait-lock --jobs 4`, including every test rig (one of
them builds the launcher), then calls `package.bat`. The packages contain the
exact version stamp checked by `package_native.py`. Each successful run uploads
the full build receipt, launcher, native DLLs, the release ZIPs, and
`SHA256SUMS`. The Linux installer job builds the x86-64 Debian package and
Flatpak bundle from that validated launcher at the same package version.
It uploads these unsigned convenience downloads with `SHA256SUMS-linux` as
`edvr-linux-installers-<run-id>-<run-attempt>`.
Both installers start a writable launcher copy keyed by the bundled launcher
hash. The Debian package stores it under
`${XDG_DATA_HOME:-$HOME/.local/share}/ed-up-launcher/`. The Flatpak stores it
under `~/.var/app/io.github.characterecho_sean.EDUP/data/ed-up-launcher/`.
Because the Flatpak requests `--talk-name=org.freedesktop.Flatpak` to launch on
the host and reach Steam, Proton, Wine, and OpenXR, it is not sandboxed in
practice.
The launcher's signed updater replaces that copy, and the Linux wrapper starts
the replacement after the Wine or Proton process exits.
Build logs, phase timings, and failed flat pixel fixtures are
uploaded separately even when a gate fails. The workflow does not create a
GitHub release or use signing secrets.

A manual dispatch runs full Windows validation with the verified Streamline
SDK first and then with `EDUP_STREAMLINE_SDK=none`. Packaging uses the second
build. Other runs validate with Streamline disabled.

A push to a `codex/release-*` branch runs the entire build and package path. If
the commit already has a release tag, the runner uses its exact version;
otherwise it creates a temporary local tag, `v0.0.0-ci`, before building. This
makes the version stamped into the DLLs match the package
version. The temporary tag exists only on the runner; either branch result is a
proof artifact, not a release asset. The branch push trigger works before this
workflow reaches `main`. GitHub does not offer its manual **Run workflow**
control for a new workflow until the workflow file is on the default branch.

### Dedicated frame-generation mutation checks

Routine full builds retain `fg_host_test --self-test`, including the AMD
fake-API/software-WARP boundary cases when the SDK is enabled, and
`tools\fg_host_test\mutants.py --self-test` for mutation anchors and zero-write
dry-run behavior. They do not compile every mutation. Before this change,
the SDK-enabled mutation gate alone compiled seven translation units for each
of 12 mutations (84 uncached compilations) on every full build.

The mutation runner's `--run` is an explicit developer operation. From a VS
x64 tools prompt after a full build, it uses that build's isolated fixture:

```
python tools\fg_host_test\mutants.py --run --sdk third_party\fsr4 --fixture-dir build\obj\fghost
```

Use the selected SDK directory if it differs. Without an SDK, omit `--sdk`
to check the SDK-free cases. `--dry-run` lists the selected mutations without
writing or compiling; `--only resize-destroy,null-user,null-params,null-command-list`
selects the resize regression and callback boundaries. The resize mutation
restores the original combined destroy/create condition. These checks use
fake vendor calls and software WARP; they do not prove hardware support.
The **Native Windows build** manual dispatch also offers `fg_mutations`
(default false) to run both SDK-enabled and SDK-free mutations after its
standard validation builds. Pull-request and release builds leave it off.

### Linux: compile-only builds under Wine

For a test flight on a Steam Deck or another Linux machine that runs Elite
under Proton, `tools/linux_toolchain.py` compiles the production DLLs with
Microsoft's compiler under Wine. It runs `build.bat --compile-only`, which
skips every test and rig, and the launcher build, so the result is not validated and
not a release asset: a merge or a release still needs CI's full build. Use host
`python3`, from any shell:

```
python3 tools/linux_toolchain.py setup --dry-run
python3 tools/linux_toolchain.py setup --accept-license
python3 tools/linux_toolchain.py doctor
python3 tools/linux_toolchain.py build-dlls [--root <worktree>]
```

`setup` needs the system packages `wine msitools git`, which you install
yourself (it never runs sudo), and downloads VS 2022's Build Tools, a Windows
Python and the pinned SDKs. The Build Tools are under Microsoft's licence:
using them needs a valid Visual Studio licence, and they must never be shared,
published or committed. `--accept-license` says you have read and accept those
terms; without it `setup` stops before downloading. Everything lives in the
Git-ignored `.toolchains/windows/` of the main checkout (`EDUP_TOOLCHAIN_HOME`
moves it) and serves every worktree. A tree's output, a worktree's included, is
`build/compile-build` in that tree, with a `compile_only_receipt.json` that
`install_edup.py --compile-only` checks (`tools/compile_only.py`).

It differs from CI's build in a few ways: the MSVC (14.44.35207) and Windows
SDK (10.0.26100) are CI's own; shaders compile with the SDK's own
`d3dcompiler_47.dll`, not Wine's; the proxy's export list comes from Wine's
`d3d11.dll`, which lacks some exports Windows has (Elite imports
`D3D11CreateDevice` alone from it); the FSR 3 DX11 port builds with CMake and
Ninja (`fetch_ffx_dx11.py --generator ninja`), not the Visual Studio generator;
and no gates run. The docstring of `tools/linux_toolchain.py` has the details.

### The caches in CI

The workflow keeps two caches (`actions/cache`), and a third file set inside
the second. Measured 2026-10-22 on the same branch: a cold run took 16.5 min
(build step 12.9 min), the next run on a new commit 8.8 min (build step 6.7
min); the unchanged workflow on `main`, run alongside, took 22.3 min (build
step 17.9 min). Runner speed varies a good deal between runs (the same cold
build was 20 min a day earlier), so compare runs made together.

- **Pinned dependencies** (`third_party\ngx`, `ffx-dx11`, `xess`, `fsr4`,
  `openxr\loader`; 229 MB measured before `fsr4`, whose DLLs total about 83 MiB).
  Key: the runner image and the hash of the five `tools\fetch_*.py` files,
  which hold the pins. A hit skips the fetch and the
  FidelityFX build (2.7 min); the `--verify` step runs on a restored copy
  exactly as on a fetched one, and a failed fetch or verify never saves.
- **Compile cache** (about 100 MB compressed). Key: the runner image, the
  branch and the commit; a run restores the newest cache of its own branch,
  else of the default branch (GitHub shows a run only its own ref's caches and
  the default branch's, so one `gh workflow run release.yml --ref development`
  after a merge seeds every branch; no push runs it by itself). It is saved after the build even when a rig
  failed, so a rerun after a flake starts warm. Release tags (`v*`) neither
  restore nor save it: they compile from scratch. The build log's
  `compile_cache:` lines are in the `edvr-diagnostics` artifact; the run's job
  summary carries the totals (`python tools\compile_cache.py --summary LOG`).
- **Riding with it**: `build\rig_times.json`, so the longest rigs start first
  and timeouts are set from the last run, and the two generated shader headers,
  which carry their own key over the HLSL and the compiler DLL and regenerate
  when it differs (about 60 s saved).

Why a hit is safe. `compile_cache.py` already decides every compile on a hash
of the source, of every project header the compiler reported, of the flags, of
the compiler's identity and of INCLUDE, LIB and CL. Nothing about that changes:
a restored entry for an input that changed is a miss, and the tool's self-test
proves it. What the archive adds is a file whose size and time the tool cannot
trust, so `--pack` stores only entries whose outputs still match their
manifest, and `--unpack` installs an entry only when each output's sha256
equals the one recorded when cl wrote it, then sets the file's time back; an
entry that fails is left out and recompiles. The cache skips compiles only:
every rig still runs on every build. Proof builds carry one version stamp,
`0.0.0-ci`, because the stamp is in a header that `log.cpp`, `menu.cpp` and
several other headers and sources include, and a stamp that changed per run
missed all of them. Two things still recompile every run: the launcher (it is
built twice on purpose, to prove two builds under different versions give the
same bytes) and `object_classification_test` (an `ml64` object carries a
timestamp).

After the workflow is on `main`, a manual branch run is also possible:

```powershell
gh workflow run release.yml --ref main
```

These examples use PowerShell syntax compatible with Windows PowerShell 5.1. On
Linux, run them in `pwsh` with GitHub CLI installed. Inspect a proof run and
copy the exact artifact names from `ARTIFACTS` in `gh run view`. Use the highest
listed attempt for each artifact type. The Windows package and Linux installers
can have different attempt suffixes after a job retry.

```powershell
gh run list --workflow release.yml --branch codex/release-workflow --limit 5
$runId = 'RUN_ID'
gh run view $runId
gh run view $runId --log-failed
$windowsArtifact = 'WINDOWS_PACKAGE_ARTIFACT_NAME'  # edvr-packages-<run-id>-<attempt>
New-Item -ItemType Directory -Force -Path "edvr-artifacts/$runId" | Out-Null
gh run download $runId -n $windowsArtifact -D "edvr-artifacts/$runId"
if ($LASTEXITCODE -ne 0) { throw 'Package download failed' }
Push-Location "edvr-artifacts/$runId"
try {
    sha256sum -c SHA256SUMS
    if ($LASTEXITCODE -ne 0) { throw 'Package checksum verification failed' }
} finally { Pop-Location }
```

To inspect the Linux installers, download the `edvr-linux-installers-` artifact
listed for the same run and verify `SHA256SUMS-linux` as shown below. If a run
fails, download its `edvr-diagnostics-` artifact and read its build logs and
saved fixture before changing a gate. The complete Actions job log is also
available through `gh run view $runId --log`.

For a real release, choose the validated commit on `development` and push its
exact version tag from a clean checkout. `main` moves to that tag only after
the release is published (below), so the site and wiki, which deploy from
`main`, describe only released code. A pushed `v*` tag runs the same full
validation and packaging at that tag, and signs the binaries through SignPath
(see "To sign the binaries" below); the workflow refuses a tag whose name is
not a semantic version. Once the tagged run lists an
`edvr-packages-` artifact under `ARTIFACTS`, use the exact name from the highest
listed attempt.
The Windows job uploads it after validation and packaging. You can sign the
manifests and create the draft while the Linux installers are pending or if
their job fails.

```powershell
git fetch origin
if ($LASTEXITCODE -ne 0) { throw 'Cannot fetch' }
$commit = 'RELEASE_COMMIT'      # the validated commit on origin/development
git switch --detach $commit
if ($LASTEXITCODE -ne 0) { throw 'Cannot check out the release commit' }
if (git status --porcelain) { throw 'Checkout must be clean before tagging' }
$version = 'VERSION'            # for example '0.20.0'
git tag "v$version"
if ($LASTEXITCODE -ne 0) { throw 'Cannot create version tag' }
git push origin "v$version"
if ($LASTEXITCODE -ne 0) { throw 'Cannot push version tag' }
gh run list --workflow release.yml --limit 10
$runId = 'TAG_RUN_ID'
gh run view $runId
$windowsArtifact = 'WINDOWS_PACKAGE_ARTIFACT_NAME'  # edvr-packages-<run-id>-<attempt>
New-Item -ItemType Directory -Force -Path "edvr-artifacts/$runId" | Out-Null
gh run download $runId -n $windowsArtifact -D "edvr-artifacts/$runId"
if ($LASTEXITCODE -ne 0) { throw 'Package download failed' }
Push-Location "edvr-artifacts/$runId"
try {
    sha256sum -c SHA256SUMS
    if ($LASTEXITCODE -ne 0) { throw 'Package checksum verification failed' }
} finally { Pop-Location }
```

Write and review release notes before creating the draft. Generate the Thanks
section from the previous tag, then write each contributor's sentence by hand.
Only merged PR authors are named, plus anyone the maintainer approved by name
in `tools/release_credits_approved.json` for a commit in the release. Issue and
log reporters get the tool's general line. Review the final notes file.

Besides the two ZIPs, the package artifact carries the split assets the
launcher updates from: `ed-up-core-<version>.zip`, an `ed-up-dlss-<hash>.zip`
an `ed-up-xess-<hash>.zip` when the build has those runtimes, an
`ed-up-fsr4-<hash>.zip` (AMD's FSR 4 runtime, which every release has),
`ed-up-launcher.exe` when the build has one, and two manifests. `ed-up-manifest-v2.json`
is the schema-2 manifest launcher 0.2.0 and later read; it names them all with their
hashes. `ed-up-manifest.json` is a schema-1 bridge: launcher 0.1.0 (shipped in v0.22.0)
reads only that name and schema, so the bridge sets its `min_launcher` to the
launcher this build packages and carries that launcher block, which makes
0.1.0 replace itself and read the schema-2 manifest from then on. It also lists,
truthfully, each file that has a schema-1 item. It stays until a decision retires it
(`docs/design-manifest-schema2-2026-11-12.md`). `SHA256SUMS` lists every one of them. The
workflow never signs the manifests. Sign them in your own terminal, because
`sign_manifest.py` refuses to run anywhere else, and it reads the private key
from a hidden prompt or, with `--key-stdin`, from one line on stdin so your
password manager's command line can supply it. The key is never kept in a
repository or in a session. The signing tool only signs with a key whose public
half is listed in `src/installer/update_keys.h`. Check the folder before
attaching anything; the check exits 0 only when both signatures, both schemas,
the bridge's agreement with the schema-2 manifest, and the size and hash of
every asset and every file inside the zips all pass:

```powershell
python tools/sign_manifest.py sign "edvr-artifacts/$runId/ed-up-manifest-v3.json"
if ($LASTEXITCODE -ne 0) { throw 'Signing the schema-3 manifest failed' }
python tools/sign_manifest.py sign "edvr-artifacts/$runId/ed-up-manifest-v2.json"
if ($LASTEXITCODE -ne 0) { throw 'Signing the schema-2 manifest failed' }
python tools/sign_manifest.py sign "edvr-artifacts/$runId/ed-up-manifest.json"
if ($LASTEXITCODE -ne 0) { throw 'Signing the schema-1 bridge failed' }
python tools/sign_manifest.py verify "edvr-artifacts/$runId"
if ($LASTEXITCODE -ne 0) { throw 'The signed release folder did not verify' }
```

Create a draft with the verified ZIPs, split assets, signed manifests, and
`SHA256SUMS`. A release missing a manifest `.sig` is unavailable as a launcher
update.

```powershell
python tools/release_credits.py --from vPREVIOUS --to "v$version" --thanks --out thanks.md
if ($LASTEXITCODE -ne 0) { throw 'Review release credits before continuing' }
# Edit release-notes.md and include the reviewed ## Thanks section from thanks.md.
# When ed-up-edhm-*.zip is present, ed-up-edhm-source-*.tar.gz (verified in SHA256SUMS)
# is attached beside it as the GPLv3 Corresponding Source archive.
$folder = "edvr-artifacts/$runId"
$assets = @(
    "$folder/ed-up-$version.zip"
    "$folder/ed-up-launcher-linux-$version.zip"
    "$folder/ed-up-manifest-v3.json"
    "$folder/ed-up-manifest-v3.json.sig"
    "$folder/ed-up-manifest-v2.json"
    "$folder/ed-up-manifest-v2.json.sig"
    "$folder/ed-up-manifest.json"
    "$folder/ed-up-manifest.json.sig"
    "$folder/SHA256SUMS"
)
$assets += Get-ChildItem "$folder/ed-up-core-$version.zip", "$folder/ed-up-dlss-*.zip", "$folder/ed-up-xess-*.zip", "$folder/ed-up-fsr4-*.zip", "$folder/ed-up-edhm-*.zip", "$folder/ed-up-edhm-source-*.tar.gz", "$folder/ed-up-launcher.exe" -ErrorAction SilentlyContinue | ForEach-Object { $_.FullName }
gh release create "v$version" @assets --draft --verify-tag --title "ED Unofficial Patch $version" --notes-file release-notes.md
if ($LASTEXITCODE -ne 0) { throw 'Draft release creation failed' }
```

For a prerelease tag, add `--prerelease` to `gh release create` as well.

Review the draft, then publish it. After publishing, fast-forward `main` to the
tag. GitHub refuses the push unless it is a fast-forward, and only the
maintainer may update `main`. The push deploys the site and the wiki.

```powershell
gh release edit "v$version" --draft=false
if ($LASTEXITCODE -ne 0) { throw 'Publishing failed' }
git push origin "v$version^{commit}:refs/heads/main"
if ($LASTEXITCODE -ne 0) { throw 'main did not fast-forward to the release' }
```

When the same tagged run lists an `edvr-linux-installers-` artifact, use the exact
name from the highest listed attempt and add the verified installers to the
draft. The Linux ZIP, Debian package, and Flatpak bundle are unsigned convenience
downloads.
`SHA256SUMS` covers the ZIP and `SHA256SUMS-linux` covers the two installers.
The Flatpak bundle records its build time and is not byte-reproducible across
rebuilds, so `SHA256SUMS-linux` checks a downloaded release file rather than a
rebuild.

```powershell
$linuxArtifact = 'LINUX_INSTALLER_ARTIFACT_NAME'  # edvr-linux-installers-<run-id>-<attempt>
$linuxFolder = "edvr-artifacts/$runId/linux-installers"
gh run download $runId -n $linuxArtifact -D $linuxFolder
if ($LASTEXITCODE -ne 0) { throw 'Linux installer download failed' }
Push-Location $linuxFolder
try {
    sha256sum -c SHA256SUMS-linux
    if ($LASTEXITCODE -ne 0) { throw 'Linux installer checksum verification failed' }
    $installers = @("ed-up-launcher-linux-$version.deb",
                    "ed-up-launcher-linux-$version.flatpak", "SHA256SUMS-linux")
    gh release upload "v$version" @installers
    if ($LASTEXITCODE -ne 0) { throw 'Linux installer upload failed' }
} finally { Pop-Location }
```

On native Windows, a full `build.bat` followed by `package.bat <version>` writes
the release assets and `SHA256SUMS` to `dist\`. The portable Linux ZIP includes
the shell launcher. To add the optional file-manager entry point, build it
from the same commit on an x86-64 Linux host or in x86-64 WSL. From the repo root:

```sh
mkdir -p build
cc -std=c17 -O2 -Wall -Wextra -Werror -no-pie -fno-pie src/installer/linux_launcher.c -o build/ed-up-launcher-linux
```

Place that binary at `build\ed-up-launcher-linux` in the Windows checkout before
running `package.bat`. `build\full_build_receipt.json` does not cover that Linux
binary, so rebuild or remove any copy left from an earlier commit; the packager
logs its hash when present and reports when it is absent. Actions builds it fresh
from the same commit and supplies it when the Linux entry-point job succeeds.

`package.bat` prints the signing command when it finishes.
Run `python tools\sign_manifest.py sign
dist\ed-up-manifest-v3.json`, `... sign dist\ed-up-manifest-v2.json`, and
`... sign dist\ed-up-manifest.json`, then `python tools\sign_manifest.py verify dist`.
You can create the draft with the verified files from `dist\` and add the Linux
installers after building them from that release folder.
`package_native.py` writes the
split zips with fixed timestamps and file order, so packaging twice gives the
same bytes, and it removes older `ed-up-dlss-*.zip`, `ed-up-xess-*.zip` and `ed-up-fsr4-*.zip` from
`dist\` when a runtime's contents change.

### Build the Linux installers locally

After `package.bat` and manifest verification, build the `.deb` and `.flatpak`
on Linux from the same checkout's `dist/` directory. `--release-dir` checks the
release version, launcher asset name, size, and SHA-256 against
`ed-up-manifest-v3.json`. It verifies the manifest against the release keys
when `ed-up-manifest-v3.json.sig` is present, and prints a notice on stderr when
the signature file is absent. The packager writes both installers to `dist/` by
default and needs `dpkg-deb`, `flatpak`, and AppStream Compose (`appstream-compose`
on Debian and Ubuntu). From the checkout root, with
`version` set to the version passed to `package.bat`, run the following.

```sh
python3 tools/package_linux_launcher.py "$version" --release-dir dist
(
    cd dist
    sha256sum -- "ed-up-launcher-linux-$version.deb" \
        "ed-up-launcher-linux-$version.flatpak" > SHA256SUMS-linux
    sha256sum -c SHA256SUMS-linux
)
```

Attach both installers and `SHA256SUMS-linux` from `dist/`. For a local
preview, use the default `build/ed-up-launcher.exe` or pass `--launcher-exe`
explicitly. CI uses `--release-dir` to check the Windows launcher against the
unsigned manifest generated by the Windows job. The `--format` option selects
one format. `--dry-run` checks the input and prints the output paths without
writing them.

To sign the binaries (Authenticode, through Azure Artifact Signing), set
`EDUP_SIGN=1` for the full `build.bat`. It signs `d3d11.dll` and
`edvr_openxr_runtime.dll` before anything copies them, then
`ed-up-launcher.exe`, so `package.bat` zips and hashes the signed bytes. Once per machine, run `python
tools\artifact_signing.py fetch` (Microsoft's signing client, pinned by hash,
from NuGet), then `az login` as an account that holds `Artifact Signing
Certificate Profile Signer` on the `ed-up-release` profile. `python
tools\artifact_signing.py check` says what is missing and `... verify <files>`
re-checks a file. A build asked to sign that cannot, fails. Every signature is
timestamped and every signing makes new bytes, so a signed `ed-up-launcher.exe`
differs from release to release even when its code did not, and an installed
launcher replaces itself each time (see below).

The release workflow signs the same three binaries through SignPath (the
SignPath Foundation's free certificate for open-source projects; project
`edvr-unofficial-patch`). After the full build it uploads `d3d11.dll`,
`edvr_openxr_runtime.dll` and `ed-up-launcher.exe` as one artifact. SignPath
signs them as `.signpath/artifact-configuration.xml` says (its
`github-release` configuration; keep the two the same). Then `python
tools\artifact_signing.py adopt` checks each signature and its signer, and
copies the signed files over the build outputs and over
`edvr_openxr_graphics.dll` and `openvr_api.dll`. The workflow then runs the
launcher start check and the PE checks again, and `package.bat` packs the
signed bytes. The openxr_loader, DLSS, XeSS, AMD and EDHM binaries are never
sent to SignPath.

- A `v*` tag push signs with the `release-signing` policy once the repository
  variable `SIGNPATH_RELEASE_SIGNING` is `true`. Each request waits up to an
  hour for the maintainer's approval in SignPath. Leave the variable unset until
  SignPath has issued the release certificate: until then that policy is
  invalid, and a tag run asked to sign would fail.
- A manual run (`gh workflow run release.yml --ref development -f signing=test`)
  signs with the `test-signing` policy and SignPath's self-signed test
  certificate. Its packages are proof of the pipeline and must never be
  released: no machine trusts that certificate.
- Every other run (pull requests, release branches, other manual runs) does
  not sign.
- Signing needs the `SIGNPATH_API_TOKEN` secret, the API token of SignPath's
  "CI builds" user. It lives in the `signpath` environment, which only `main`,
  `development` and `v*` tags can use, so a workflow on another branch cannot
  read it. That also means test signing runs from `development` or `main`. A
  signing run enters the environment and a run asked to sign without the token
  fails.
- The SignPath GitHub App must be installed on the repository.
- The `release-signing` policy's origin check compares the run against the
  project's repository URL.

Releases sign through SignPath. The local `EDUP_SIGN` route above is the
fallback for when SignPath cannot sign: it signs as CharacterEcho LLC, not the
SignPath Foundation, so a release is signed by one route or the other, never
both.

Build every release by the same route. `ed-up-launcher.exe` is the same bytes
from two builds on one machine, but a CI build and a local build differ, and an
installed launcher replaces itself when the digest changes. Replacing an asset on
a published release also takes a few minutes to reach everyone: the API lists the
new digest at once while GitHub's download cache can still serve the old file. The
launcher skips its check while the two disagree and looks again on its next start.

The draft is the review point before publication. A failed build has no package
artifact and should never be used for a release.

The optional DLSS mode, and a release that carries NVIDIA's runtime, need
the DLSS SDK on the machine. Its licence keeps it out of this repository, and
it is not in the graphics driver either. This command

```
python tools\fetch_ngx.py
```

fetches one pinned commit of NVIDIA's public SDK repository into
`%LOCALAPPDATA%\EDUP\ngx-sdk` and checks the runtime's hash against the pin in
the script. `EDUP_NGX_SDK` points the build at a copy somewhere else.

Writing the release's settings files (`tools\gen_installer_rc.py
--release-files`, a step of the full build) needs the native pair and the
bundled loader; there is no legacy OpenVR-only package. `package.bat <version>
--no-dlss` packages a build made without the DLSS SDK. When the build contains
DLSS, the archives keep its matching DLL and NVIDIA license notice.
