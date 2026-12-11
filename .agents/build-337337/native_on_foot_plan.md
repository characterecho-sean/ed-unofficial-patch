# Native on foot on 337337: plan and state

Branch `fix/retarget/337337-native-on-foot`, stacked on `fix/retarget/337337-b1-row-shift` (6451d453). The family stays
held (its PE identity, `avatar_hooks_core.h` `avh::kExpectedTimestamp` / `kExpectedImageSize`, stays 334925, so it
stands down on 337337) until every layer below is proven; the identity moves last.

Scope: the HOLD set of `retarget.py` less the SRV radar: 226 files (116 src, 110 rigs), about 125,000 lines.

## Layer 1: addresses (183 distinct game-range literals in the family's code)
- 125 map cleanly (confirmed map, or the scan's RELOC-ONLY / IDENTICAL / XREF-EXACT): mechanical.
- 33 sit in functions whose code changed with the same length: placed by offset; read each site's diff
  (`diff_units.py`) before trusting it, the way the kinematic builder was re-derived.
- 19 data addresses placed only by bracket (XREF-BRACKET) and 3 AMBIGUOUS: re-derive by hand (xref_scan.py,
  dis_pairs.py).
- Every byte pin and prologue array in the family checked against the 337337 bytes (pins.py's method).

## Layer 2: b1 rows and shader hashes (mechanical, same transforms as the rest of ED-UP)
- b1 rows >= 222 are N-1 (`native_on_foot_f152.h` kRowsFirst 270, `native_on_foot.cpp` kOriginOffset 275*16, the
  reticle and head-containment shaders, ...).
- Shader hashes through `shader_map.txt` (the family's files were left out of the remap).

## Layer 3: game structures (the reverse-engineering)
Seen in the changed functions the family binds (`changed_units_diff.txt`, nof_changed_diff):
- the look update (0x1999190 -> 0x19D5390): `[rax+0x260]` -> `+0x278`; enum constants +1 (0x48..0x4F -> 0x49..0x50)
- the stage dispatcher (0x1CA8DD0 -> 0x1CE6650): frame `rbp+0x4B8..0x4C4` -> `+0x4C0..0x4CC`
- the avatar model component (0x3D9CA90, 0x3DA4A00, 0x3DA58A0, 0x3DA595C, 0x3DDCAC0): flag byte `+0x323` bit 4 ->
  `+0x32B` bit 2; `+0x320..0x322` -> `+0x328..0x32A`; `+0x370` -> `+0x378`; `+0x17A8` -> `+0x17B8`; `+0x19CA0`,
  `+0x19CC8`, `+0x19E30` -> +0x10; `+0x1178` -> `+0x1188`; frame `rbp+0x1814` -> `+0x1824`
Every field the family reads or writes on these objects needs its 337337 offset, proven in a 337337 function that
uses it; fields of objects the update did not change keep theirs (check one reader each).

## State (2026-12-09)
Tools: `nof_addresses.py` (layer 1 mechanical), `nof_pins.py` (every family code address and byte array, old vs new),
`field_shifts.py` / `fn_fields.py` (aligned field offsets per function), `data_by_refs.py` (data addresses through the
instructions that reference them), `fn_index.py` (per function and base register: old disp -> new disp, all 208,726
paired functions; built from `tools/build_diff.py map --all-functions`).

Done:
- Layer 1: 305 + 110 address lines (clean map; then every hand site whose instructions match at its placement,
  `nof_pins.py`: 130 of 135 code addresses SAME, the other 5 differ only by moved fields). Data: 24 addresses by exact
  reference or vtable/slot evidence. The bracket placement of the HUD margins and element scale was WRONG
  (0x5F42968..74 holds other values); the layout routine's own loads give 0x5F42AE0 / AE4 / AEC (0.027, 0.06, 1.0).
  Rig fakes 0x3000000 / 0x3000100 / 0x5F2867C are not addresses and stay.
- Layer 2: 57 hashes, b1 rows (helper: kRowsFirst 269, kOriginOffset 274*16, kWorldOffset 269*16, kB3ShadowOffset
  297*16, kV2RowsOffset 269*16; the B3 shadow block 297..325 is assumed past the cut, not measured).
- Pins: kHrcSubmitPrologue and kHumanoidArRenderPrologue (cookie displacement), kEyeProbePrologue and
  kBodyShiftPrologue (the AMC flag byte).
- AMC (AvatarModelComponent): <= +0x314 kept; +0x320..+0x3A0 +8; >= +0x498 +0x10 (to +0x19E30); stride 0x680, 54
  parts. Flag byte +0x323 bit 0x4 -> +0x32B bit 0x2 (bodyrec::kFlagShift); +0x321 / +0x322 bits unchanged.
- Stage pipeline object: +8 from below +0x128 (records 0x2B0 -> 0x2B8, clock 0x4C4 -> 0x4CC, net 0x4B8 -> 0x4C0).
- Kept, by the functions that read them: look processor comp (+0x4D8, +0x624, +0x780, +0x79C, +0x7A9, +0x808, +0x80C),
  HRC (+0x1D0, +0x291, +0x418..+0x4C0), camera controller (+0x3E0, +0x3E1), the census settings (+0x1180, +0x2CB8,
  +0x3694), and every function f111 / f114b / f116 / f154 / f212 cite (unchanged or branch-target-only changes).

- Writes (35 sites, mapped by a helper): every address chain has 337337 evidence. .data globals by their readers;
  code patches and hook entries by their pins (all 27 f87 table pins and every brace pin near a family address match
  337337; the reticle, weapon UI and three getter-call pins took new rel32 bytes, each decoding to the family's own
  target constant); f87 vtable slots and SetMode's slot hold the expected functions; objects: HRC, look update act,
  look processor comp, AMC, F111 ctl, F212 iface, pose evaluator (X +0x128..+0x212, +0x1F0; job +0x28), the model
  manager (+0x1B0, +0x230, +0x238), marker instance (+0x40..+0x60), clip modifier (+0xC, +0xD).
- The mechanical pass hit non-addresses that equal mapped game addresses (a decoder test's 0x17FFFF / 0x1FFFFF, rig
  fakes 0x100000, 0x1000000, 0x1A00000, 0xFFFFFF, 0x123456, 0x5255000): all reverted; every token it changed in src/
  and the rigs was reviewed.
- Identity: avh::kExpectedTimestamp / kExpectedImageSize = 337337 (0x6B18149D, 0x64DC000); the refusal and armed
  log texts say 337337.

Flown (on foot, VR, 2026-12-09 13:49 and 14:11 with log.on_foot_detail): everything installs and runs; the weapon UI
pin never decided a draw and the waypoint marker followed the head. Cause: hookedMap's MapMemo (vscreen.cpp, by address,
never invalidated; 1024 slots since 97ea2023, which also made nativeOnFootMarkerProbeMap reuse it) gave the re-created
marker composite instance stream (557,056..655,360 bytes, four re-creations) the size of an older buffer at the same
address (21,400 bytes): the stream copy held 2,675 entries, draws at ~15-18k were "outside", the whole-stream escalation
named none, and the marker fix decided only its read-back-matched draws (~100 of ~450 per eye per 10 s). Fix on this
branch: the tee reads the description from the resource for the buffers it watches. Not fixed here: the memo itself
(its other users: the scene camera block by size, glitchFrameWantsBuffer) -- its own branch.

Open: the flight of the fix.

## Order
1. Layer 1 mechanical + layer 2 (identity unchanged; rigs follow).
2. Layer 1 hand sites, pins.
3. Layer 3, object by object, with the family's rigs.
4. Identity to 337337; full build; an on-foot VR flight (`docs/build-337337.md` checklist).
