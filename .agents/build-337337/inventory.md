# Build 337337 retarget: inventory

Branch `chore/retarget/build-337337` (cut from `development` d6595e1a). PR #388
(AdrianDeWinter's hand-over, `chore/retarget/new-build` on the fork) was used for
information only and is not pushed to. Human-facing record: `docs/build-337337.md`.

## Pipeline (run in this order; all read `analysis\EliteDangerous64-334925.exe` and `-337337.exe`)

1. `confirmed.py`: the confirmed 334925 -> 337337 map. Sources: `map_all.json` and
   `map_extra_raw.json` (IDENTICAL/RELOC-ONLY code, XREF-EXACT data), `sig_resolve.txt`
   minus `sig_check.txt` flags, `RESOLVER_OVERRIDES`, `REDERIVED` (53 hand-placed pairs,
   each disassembled in both exes; `rederive/findings.md`). `scan_entries()` adds
   `map_scan.json` (literals neither map held; from `scan_literals.py`), CHANGED entries
   only when the paired unit has the same length. The deny list is empty.
2. `retarget.py --apply` (done; `retarget_applied.json`): 2350 replacements in 148 files.
   `HOLD` skips native on foot, the avatar hooks, the shop screens, scope zoom, the SRV radar
   and their rigs entirely (identity included), so they stand down on 337337.
   `SCAN_FILES` is the reviewed allow-list for scan entries.
3. Hand edits after it: kinematic part-test frame (`kPartFrame`, three pins changed
   length, `CodeBytes::b` 17 -> 20), outer body hash/length (0xCB6, 0xD6C5AA0A02207727),
   rig +0x348/+0x380 -> +0x370/+0x3A8, vehicle rig I+0x2F0/+0x328 -> +0x318/+0x350,
   `cull_gate_probe.h` frame offsets, record writer Rbp+0x1C0 -> +0x1F0, Galaxy Map
   return pin `[rsi+0x418]`, job thunks 0x42E2140/60/2710/27C0 -> 0x436C950/C9E0/CC20/CC10
   (found by their jmp targets), `tools/cpu_profile` sample address, the
   `hook_signatures.py` self-test fixture, `tools/build_diff.py` seed and
   `tools/build_diff_targets.json`.
4. `pins.py --mode post` (ported: whole-file line lookups, spec literals carried
   334473 -> 334925 through `.agents/build-334925/map_*.json`). Final: 130 KEEP, SITE-OK;
   3 SRC-MISMATCH are the held avatar prologues; 3 UNREPRODUCED are the length-changed
   part-test pins and 1 SUSPICIOUS the outer hash over the old length, all checked
   directly against the 337337 bytes. `pins_report.txt`.
5. `src/common/game_signatures.inc` from `sig_targets_337337.txt` (the 334925 table's 338
   targets, mapped). `hook_signatures.py audit` ok; `native_on_foot_menu_surface.h` added
   to `AUDIT_EXACT_ONLY` as held.

`changed_units_diff.txt` (`diff_units.py`): instruction-level diff of every same-length
CHANGED unit holding a source address; the struct moves above come from it. The moves it
shows in held code (avatar component +0x8/+0x10, a flag bit, SRV slot frame +0x10,
0x19D5390 +0x260 -> +0x278, 0x1CE6650 rbp+0x4C4 -> +0x4CC) are the starting point for the
on-foot and SRV re-derivation.

## Open

- Native on foot and the SRV radar: re-derive on 337337 (they stand down meanwhile).
- Object record writer probe: outer rig +0x20/+0x50/+0x180/+0x1B8/+0x1C0 not re-verified.
- `verify_data.py` not ported (vtable slot and name-table checks).
- `all_functions.csv` (16 MB) moved to `analysis\build_337337_all_functions.csv`, not committed.

## b1 row shift and game shader hash remap (branch fix/retarget/337337-b1-row-shift, stacked on the retarget)

The game's per-frame b1 lost one row in old 211..221 (issue #387; EDPE f3a4fd30 found the same layout): rows >= 222 are
N-1, the buffer is 335 rows / 5360 bytes. Done:
- src: every read of a game b1 row >= 222 (resolve shaders' EN/EB/SEN/SEB camera reads, screen motion's src/old/eye
  copies, C++ row/offset/size constants, scene-buffer size gates 5376 -> 5360, float 932 -> 928 and 1100 -> 1096, the
  90 slot-1 ForwardColumns recipes 270 -> 269, DXBC operand matchers, the transcriptions of game shaders). The frame
  stamp ED-UP writes into its own copies stays at row 276; engine_velocity.cpp's source-free cell now spans the camera
  rows to the stamp (kCellBytes) so the stamp still lands at 276.
- Hashes: shader_remap.cpp (forward: 334925 bytecode -> 337337 form and hash; --reverse for a 337337 dump) over every
  captured fixture -> shader_fixture_table.txt; shader_map.txt (48 pairs: 43 fixtures + 5 captured on #387) applied
  with shader_apply_map.py to src/ and tools/ (held files and lines naming 334925 left), and the 43 fixtures replaced
  by their 337337 forms. Proof: the transform reproduces #387's 29A981F1 and 72B92CF7, an independent transformer
  agreed on 8 shaders byte for byte, and all 43 round-trip.
- Rigs: fixtures moved to the 337337 layout; captured draw fixtures (orbit, orbital width) converted by moving rows
  >= 222 down (old 221 dropped; no rig reads it).
Open: hashes ED-UP names without a capture (a 337337 shader dump + shader_remap --reverse finishes them); native on foot
and the SRV radar stay held (they still read the 334925 rows and hashes, and stand down on identity).

### Dumps on 337337 (2026-12-09)
Two flat sessions with advanced.glare_shader_dump = 1 (main menu: 332 shaders; space, maps, supercruise, FSS, a carrier, on
foot: 768). shader_remap --reverse over the 768: 312 shifted, 456 unchanged, none ambiguous or unparsed (after two walker
fixes: UAV load/store and atomic opcodes 0xA3..0xBE are instructions, not declarations; a 4-component immediate64 is two
doubles, 4 dwords). Every remapped pair a dump contained agrees (80 of 80). 148 new pairs applied (shader_map.txt, "dump"),
the flat trace corpus converted with flat_temporal_test --trace-remap and re-stored with --trace-migrate, and the 8-digit
prefix matchers in tools moved (character_motion_check.py). About 220 source constants remain unconfirmed (see the doc).
