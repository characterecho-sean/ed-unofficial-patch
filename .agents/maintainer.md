# Maintainer workflow (Sean's workstation, releases, and `analysis\`)

Applies **only** when acting as the maintainer on Sean's machine, merging to
`development` or `main`, cutting/signing releases, or working with the private `analysis\`
repository. External contributors in a fork use
[CONTRIBUTING.md](../CONTRIBUTING.md) and their own shell and Git workflow.

## Shell (Windows PowerShell 5.1)

- **Use the PowerShell tool**, not Bash.
- **PowerShell 5.1 syntax:** chain commands with `;` and `if ($?)` (5.1 has no `&&`, `||`, ternary, or `??`).
- **Capture native stderr separately instead of `2>&1`:** 5.1 wraps stderr
  lines in `ErrorRecord`s and sets `$?` false even on a clean exit.
- **Redirect file-writing tools to `*> $null` or a log file** and read the log
  (piping into `Select-Object -First N` kills the writer mid-write; an install
  died that way, #100).
- **Pass paths to native exes as arguments:** piping strings over stdin (`$files | git checkout --pathspec-from-file=-`) prepends a UTF-8 BOM to the first item so it matches nothing.
- **Write commit messages to a UTF-8 file without BOM and pass `git commit -F
  <file>`:** 5.1 does not escape embedded `"` on native command lines,
  splitting messages into stray pathspecs.
- **Decode UTF-8 explicitly when reading files back:** use
  `[Text.Encoding]::UTF8.GetString([IO.File]::ReadAllBytes(path))`.
  `Get-Content` on a BOM-less UTF-8 file uses the ANSI codepage and turns
  em-dashes into mojibake (once reached a public GitHub comment).

## Git (`development` and `main`)

- **Branches.** `development` is the default branch: every pull request targets
  it, and it holds work that is not released yet. `main` is the released state.
  Pages and the wiki deploy from it, and release tags are cut on it. Repository
  rulesets enforce this:
  - A pull request into `development` needs one approval from someone other
    than its author, the maintainer's as well for paths in
    `.github/CODEOWNERS`, and green `build`, `light-gates` and `self-tests`
    checks. It merges only by merge commit.
  - Only the maintainer can update `main` or create, move or delete `v*` tags.
  - Nobody can force-push or delete either branch.
- **Maintainer work: branch, commit, merge into `development`, push, clean
  up.** Name new work branches `<type>/<area>/<slug>` per
  [CONTRIBUTING.md](../CONTRIBUTING.md). The maintainer's admin bypass skips
  the pull request. The full local build is the validation, and no CI runs on
  the push. Once the push lands on `origin/development`, remove the worktree
  and delete the merged branch per [build-and-tools.md](build-and-tools.md).
- **Merge with `git merge --no-ff -F <file> <branch>`** (never fast-forward or
  squash a work branch). This keeps one commit per branch on `git log
  --first-parent`, enables `git bisect start --first-parent` (each step can
  cost a flight), allows `git revert -m 1 <merge>`, and keeps branch commit
  hashes reachable for flight logs and `docs\` citations. Write a descriptive
  merge subject naming what the branch did and any issue number, never an
  auto-generated branch-name subject. A contributor's pull request merges with
  GitHub's merge commit, whose subject is the pull request title, so make the
  title say what the branch did before merging.
- **If a push is rejected because `development` moved**, redo the merge
  cleanly: `git fetch origin`, `git reset --keep origin/development`, merge
  again, push. Avoid `git pull`, which hides the other merge from
  `--first-parent`, and `git pull --rebase=merges`, which rewrites branch
  commit hashes.
- **Releasing: tag a `development` commit, and move `main` only after the
  release is published** (steps under "Releases" below). `main` then
  fast-forwards to the tag: `git push origin vX.Y.Z^{commit}:refs/heads/main`,
  which GitHub refuses unless it is a fast-forward. `main` stays a past commit
  of `development`, with the same `--first-parent` history, and always equals
  the latest published release, which is what the site and wiki deploy from.
- **Hotfix while `development` holds unreleased work:** branch
  `codex/release-X.Y.Z` from the last release tag (the existing workflow-bound
  release exception; ordinary work branches use `<type>/<area>/<slug>`);
  release.yml builds every push to it. Fix there, release from it as below (tag
  on that branch, promote `main` to the tag), then merge the branch into
  `development` with `--no-ff`.
- **Checking a branch flight log from `development`:** the log records the
  branch commit, not the merge commit, so pass `--expect-build <branch
  commit>` instead of `HEAD`.
- **Confirm the push landed:** run `git push`, then `git log
  origin/development -1` and verify the expected commit is there before
  calling the task done.

## Releases, signing, and credits

### Release validation and packaging

Every release is built, signed and packaged by the `release.yml` run of its
`v*` tag, from any host. Only that route signs the binaries through SignPath,
and a local `package.bat` build differs from a CI build (a different launcher
digest), so a release never mixes the two. The commands are in
[docs/building.md](../docs/building.md), "For a real release".

1. **Choose the `development` commit** and validate it locally (native Windows:
   the full `build.bat --wait-lock`). Pushes to `development` run no CI, so
   this is where two merged pull requests that only conflict together show up.
2. **Tag the commit `vX.Y.Z` from a clean checkout and push the tag.** Only the
   maintainer can. The tag run builds from scratch and sends `d3d11.dll`,
   `edvr_openxr_runtime.dll` and `ed-up-launcher.exe` to SignPath's
   `release-signing` policy. It then waits up to an hour for the maintainer's
   approval in SignPath, checks each signature, and packages the signed bytes.
   It needs the repository variable `SIGNPATH_RELEASE_SIGNING` set to `true`.
3. **While it builds, write the release notes**, with the `## Thanks` section
   from `release_credits.py --from <previous-tag> --to vX.Y.Z` (policy below).
4. **Download the `edvr-packages-` artifact and check it against `SHA256SUMS`.**
   The maintainer signs the three manifests in their own terminal
   (`sign_manifest.py`), then `verify` checks the folder.
5. **Create a draft release** with the assets, the `.sig` files and the notes,
   and review it. Publishing is a separate, explicit step.
6. **After publishing, fast-forward `main` to the tag** (Git section above).
   That push deploys the site and the wiki.

If the tag run fails, nothing has been published: fix the problem on
`development`, then delete and push the tag again, or use the next version.

### Signing and credits tools

| Operation | Use | Never |
|---|---|---|
| Credit contributors in release notes | `python tools\release_credits.py --from <previous-tag> --thanks` | writing credits from memory or ad-hoc `gh` queries |
| Sign a release manifest (maintainer's own terminal only: `generate` and `sign` refuse without one; private keys never enter an agent session) | `python tools\sign_manifest.py sign <manifest>`, then `python tools\sign_manifest.py verify <folder>` | signing in CI or letting any other tool see the private key |
| Sign shipped binaries (Authenticode): the `v*` tag's `release.yml` run, through SignPath's `release-signing` policy, approved by the maintainer in SignPath | `.signpath/artifact-configuration.xml` (keep it the same as SignPath's `github-release` configuration); `python tools\artifact_signing.py adopt` takes in the signed files | `signtool` by hand, or storing any certificate or key file in the repo |
| Fallback only, when SignPath cannot sign (Azure Artifact Signing, signer CharacterEcho LLC; maintainer's own terminal after `az login`: set `EDUP_SIGN=1`, then run the full `build.bat`, and release that build's `package.bat` output) | `python tools\artifact_signing.py check`, `fetch`, `sign`, `verify` | mixing it with SignPath-signed files in one release |

### `## Thanks` policy

Every release's notes carry a `## Thanks` section generated from
`release_credits.py --thanks` and finished by hand:

- Name only authors of PRs merged in the release, plus anyone the maintainer
  approved by name in `tools\release_credits_approved.json` for a commit in the
  release.
- Add entries to `tools\release_credits_approved.json` only on the maintainer's
  word; a person writes each sentence.
- Reporters who opened issues or sent logs get the tool's single general line
  and are not named.
- Keep people known only by an anonymised label ("user 2", "the reporter")
  unnamed unless the maintainer consents.

## Private `analysis\` repository

`analysis\` in the **main checkout** is a separate private git repository
(`characterecho-sean/elite-analysis`), git-ignored here. It holds
decompiler/disassembly notes, address maps, Ghidra scripts, and (kept local and
never committed) archived game executables (builds 332841, 334473, 334925, ...)
plus the Ghidra projects. **Read `analysis\AGENTS.md` before working in it**;
it defines its own rules and skills (`elite-rva`, `retarget-build`,
`ghidra-headless`, `record-finding`).

- **Reaching `analysis\` from a worktree:** worktrees have no `analysis\`
  folder. Reference the main checkout's absolute path
  (`C:\Users\seanm\projects\edvr-unofficial-patch\analysis`; `git rev-parse
  --git-common-dir` gives `<main>\.git`) and pass its executables to
  `tools\build_diff.py` and per-arc `pins.py` by path. Never junction or
  symlink `analysis\` into a worktree — deleting the worktree would wipe ~4 GB
  of Ghidra projects through the link.
- **Separate git history:** commit inside it with `git -C analysis ...` to its
  own `main`, staging files by path. Nothing in `analysis\` ships in an ED-UP
  archive.
- **Public citations:** source comments and docs here cite
  `analysis\decomp\...` as a maintainer pointer only. Because those files are
  private, state the fact directly in the public doc as well, and never paste
  decompiled code into this repository or its issues.
- **Single-writer handover from worktrees:** sessions in worktrees may read
  `analysis\` freely and hand writes over to the main-checkout `elite-analysis
  intake` session (do not bypass the write guard with shell writes, a second
  clone, or a junction):
  1. Create
     `C:\Users\seanm\AppData\Local\EDVR\analysis-inbox\<yyyymmdd-hhmmss>-<topic>\`
     (outside every repository so it survives worktree removal).
  2. Place notes/scripts inside it with a `MANIFEST.md` (build, from, summary,
     and destination under `analysis\` per file; see `analysis\AGENTS.md`,
     "Intake").
  3. Notify the `elite-analysis intake` session (`ListAgents` or
     `mcp__ccd_session_mgmt__list_sessions`) if running; otherwise report that
     an inbox item is waiting.
  4. Cite `analysis\decomp\<name>` in public docs only after it is filed.
