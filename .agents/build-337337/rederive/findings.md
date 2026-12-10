# Re-derivation findings, build 334925 -> 337337 (partial; stopped at coordinator request)

Method note: the REA MCP provider was unavailable (no Ghidra/IDA configured; procedure_assembly failed with provider_unavailable). All evidence below
comes from capstone disassembly of the two exes via scratch scripts (not in the repo), plus all_functions.csv / map_all.txt. RVAs are image-relative.

## Handover

FINISHED (proven unless stated): A evaluator/part test, outer builder + all fragments, builder frame layout (new kFrame* constants), job-3, job-4,
rig eval, rig veto unit, rig/interface struct offsets, vtable 0x55956B0, B (both Galaxy Map sites), C (both avatar sites), D data 0x5EA0C78 and 0x60211F8.

HALF DONE: D 0x5EA63E9. Old code refs: 0x1F5DD5B, 0x2A59A23, 0x42B706A (builder `cmp byte [rip+..],0` at 0x42B7068), 0x42B71C2.
 New builder has the same compare at 0x4341C4A, whose target is 0x5F6B984 (old equivalent computes to 0x5EA63E8, so -1 vs the source's 0x5EA63E9; new would be
 0x5F6B985, NOT the map's bracket 0x5F6B989: 4 bytes apart). Next step: scratch-script xref scan of 0x5F6B984..0x5F6B98A in the new exe and of 0x5EA63E8..0x5EA63EA in the old,
 and compare which code sites reference which byte (DAT_145ea63e9 is a byte global; check the readers at old 0x1F5DD5B, 0x2A59A23 and their new twins).
 Until done, treat 0x5F6B989 as UNVERIFIED.

NOT STARTED: TestBox 0x288C760 -> new (carrier_door_occlusion_core.h:43), scene-record evaluator 0x4311C00 -> ~0x439C820 CHANGED (TestSphere call new at 0x439CA0C,
 old 0x4311DEC; TestBox call 0x4311EDD), kinematic_eval_probe.cpp rig+0x20/+0x50 and collection +0x18/+0x20/+0x90 in the new layout (not confirmed),
 vehicle record offsets (rec+0x170/0x17C/0x190/0x270/0x280) and R+0x20/R+0x298 in new, token 0x5F05D38 (map says XREF-EXACT 0x5FCB3AC).

### Every offset / slot / stride / constant change found (file:line, old -> new)
- src/d3d11/kinematic_eval_hook.cpp:443 rig+0x348 -> rig+0x370 (collection); :436 comment/witness `mov rbx,[rdi+0x348]` -> `[rdi+0x370]` (bytes 48 8B 9F 70 03 00 00)
- src/d3d11/kinematic_eval_probe.cpp:392 owner+0x348 -> +0x370; :393 owner+0x380 -> +0x3A8; :423 rig+0x348 -> +0x370; :424 rig+0x380 -> +0x3A8
- src/d3d11/object_record_writer_probe.cpp:~385 `o.outer+0x348` -> +0x370 (same field)
- src/d3d11/vehicle_rig_core.h:29 kIfaceRig 0x2F0 -> 0x318; :30 kIfaceState 0x328 -> 0x350 (I = rig+0x58; consistent with rig +0x348->0x370, +0x380->0x3A8)
- Rig fields also moved but not read by us as far as grepped: +0x350 -> 0x378, +0x3D1/+0x3D2 -> +0x3F1/+0x3F2, +0x46C -> +0x48C.
- Job-4 vtable call [rax+0x2E0] -> [rax+0x2F0] (IKinematicRig vtable slot 92 -> 94); our code does not read it; only the pin bytes of 0x42E2170 differ (FF 90 E0 02 00 00 -> FF 90 F0 02 00 00).
- src/d3d11/kinematic_eval_hook.cpp:331-367 kPartFrame pins and :1069-1110 outer/primary pins: see tables.
- src/d3d11/cull_gate_probe.h:126-135 (offsets relative to part-test param_1 = items): kFrameCentre -0x20 -> -0x30; kFrameSphere -0x10 -> -0x20; kFrameMeshCell -0xC0 -> -0xD8;
  kFrameLodTable 0xD0 -> 0xE0; kFrameView -0x140 -> -0x160; kFramePose -0xD8 -> -0xF8; kFrameCtx -0xB8 -> -0xD0; kFrameEntry -0xC8 -> -0xE0; kFrameModel -0xB0 -> -0xC8; kFrameSub -0xE0 -> -0x100.
  The block now has 7 pointers (items[6] = builder param 4 = nibbles rec+0x210; probe reads block[0..5] only, still valid). Part-test verdict {u32 lod, u8 passed} now at builder rbp+0x80/0x84 (was 0xB0/0xB4).
- src/d3d11/object_record_writer_probe.cpp:~304-310 inline writer record `Rbp+0x1C0` -> `Rbp+0x1F0`; `Rbp-0x68` object unchanged.
- src/d3d11/galaxy_map_pointer.cpp:44 kSystemPointerReturn bytes 8..9: `48 8B 8E 10 04 00 00` ([rsi+0x410]) -> `48 8B 8E 18 04 00 00` ([rsi+0x418]); full new 12 bytes: 48 8B 7C 24 70 48 8B 8E 18 04 00 00.
  Galaxy stride 0x38 -> 0x40 (`add rbx,0x38` -> `add rbx,0x40` in the visualisation loop) and [rsi+0x1E0] -> [rsi+0x1E8] are not read by src (no constant to change). kPointerReturn pin (84 C0 0F 84) holds.
- src/d3d11/kinematic_eval_hook.cpp:1071 `call[]` {E8 E8 F8 FF FF} -> {E8 EC F8 FF FF}; object_record_writer_probe.cpp:31 {E8 E8 F8 FF FF} -> {E8 EC F8 FF FF}; :26 {E8 0A 21 3E FF} (0x42B7AF1) -> {E8 6B 52 3C FF} at 0x43426F0.
- src/d3d11/kinematic_eval_hook.cpp:1104-1109 outer body length 0xC96 (hash range [5,0xC96), proven length 0xC91) -> 0xCB6 ([5,0xCB6), 0xCB1); FNV-1a-64 new outer = 0xD6C5AA0A02207727;
  primary body hash new (range [5,0x2DA)) = 0xA7CA398998CA2882 (old 0x7C7152F32F46C674; differs only by relocated displacements). Old values reproduced by my script (0xD7B91C22824F5886, 0x7C71...), so the method is right.
- No change: evaluator output offsets view+0x540/0x550/0x560/0x570, ctx+0x1A940, ctx+0x40 view stride 0x6A0, pose+0x48/+0x50 entries (stride 0x58), entry+0x20/+0x28 sub-items (stride 0x20),
  entry+8 LOD table (0x80 bytes), model+0x40, model+0x20 bucket, bucket+0x2A4 counter, item stride 0x150, +0xAA0 mask store, collection +0x280/+0x298/+0x2E0/+0x300/+0x629, R+0x30/+0x270/+0x280.
- Behavioural change (not an offset): new evaluator 0x43417A0 also reads view+0x578 and items[6] (nibble array, rec+0x210) and raises the LOD to the per-view min-LOD nibble; the evaluator is 403 bytes (was 360).

## A. Kinematic evaluator / outer builder family
| old RVA | new RVA | confidence | evidence | source binding | holds? |
|---|---|---|---|---|---|
| 0x42B6BE0 part test | 0x43417A0 | proven | identical first 0x30 bytes incl. +0x540/+0x550/+0x560 reads, rcpps/rsqrtps LOD math, call to frustum 0x4F4F10->0x4F6030; sole caller is the builder sub-item loop in both | kinematic_eval_hook.cpp:329,332 | prologue pin (21 bytes) holds |
| 0x42B77B1 call / return 0x42B77B6 | call 0x43423A3 / return 0x43423A8 | proven | `call 0x43417a0` there; same surrounding `mov r8,rax; mov [rsp+30h],rax; lea rcx,[rbp+..]` | :330 kPartCallReturnRva | 17-byte pin no longer matches (now 20 bytes: 4C 8B C0 48 89 44 24 30 48 8D 8D 90 00 00 00 E8 F8 F3 FF FF) |
| 0x42B7040 outer builder | 0x4341C20 | proven | same `mov r11,rsp; push rbp; push rsi` head (5 stolen bytes identical), same six-arg ABI (stack arg at r11+0x30), same walk of [r12+0x48]/[r12+0x50] stride 0x58, bucket +0x2A4 inc | kinematic_eval_probe.h:36 kBucketBuildRva; hook :1077 | frame is NOT the same (see below); body hash must be re-pinned |
| 0x42B7045 | 0x4341C25 | proven | 0x4341C20+5 (5 stolen bytes) | :1078 | n/a |
| 0x42B7049 | 0x4341C2B | proven | `lea rbp,[r11-0x3F8]` -> `lea rbp,[r11-0x428]`, bytes 49 8D AB D8 FB FF FF (extra push r13) | :336 | pin bytes change |
| 0x42B7075 | 0x4341C5E | proven | `mov [rbp-0x48],rdx` -> `mov [rbp-0x40],rdx`: 48 89 55 C0 | :338 | pin bytes change |
| 0x42B707C | 0x4341C65 | proven | `mov [rbp-0x68],rcx` identical bytes 48 89 4D 98 | :340 | holds |
| 0x42B7098 | 0x4341C81 | proven | `mov [r11-0x28],rdi` -> `mov [r11-0x30],rdi` (49 89 7B D0), after the same imul by 0x6A0 | game_signatures.inc:795 | bytes change |
| 0x42B7463 (primary call) | 0x434204F | proven | `call 0x4341940` (primary); map's 0x4342050 is off by one | hook :1076,1093; writer probe :31 | rel bytes change E8 EC F8 FF FF |
| 0x42B7468 (primary return) | 0x4342054 | proven | call end | hook :1124 | n/a |
| 0x42B7488 | 0x4342076 | proven | `mov [rbp-0x58],rsi` -> `mov [rbp-0x50],rsi` (48 89 75 B0) | :342 | bytes change |
| 0x42B74D8 | 0x43420C6 | proven | `mov [rbp-0x40],rcx` -> `[rbp-0x38]` (48 89 4D C8) | :344 | bytes change |
| 0x42B74ED | 0x43420DA | proven | `mov [rbp-0x50],rax` -> `[rbp-0x48]` (48 89 45 B8) | :346 | bytes change |
| 0x42B75AB | 0x434218E | proven | `mov [rbp-0x70],rbx` identical 48 89 5D 90 | :348 | holds |
| 0x42B7603 | 0x43421E2 | proven | `lea rax,[rbp+0x50]` -> `[rbp+0x60]` (48 8D 45 60); map's 0x43421E6 is wrong | :354 | bytes change |
| 0x42B7614 | 0x43421F4 | proven | `mov [rbp+0x70],rax` -> `mov [rbp+0x90],rax` (48 89 85 90 00 00 00, 7 bytes) | :356 | bytes + length change |
| 0x42B773D | 0x4342322 | proven | `lea rax,[rbp+0x60]` -> `[rbp+0x70]` (48 8D 45 70) | :358 | bytes change |
| 0x42B7741 | 0x4342326 | proven | `mov [rbp+0x78],rax` -> `mov [rbp+0x98],rax` (48 89 85 98 00 00 00) | :360 | bytes + length change |
| 0x42B7787 | 0x4342376 | proven | `lea rdx,[rbp+0xB0]` -> `[rbp+0x80]` (48 8D 95 80 00 00 00) | :362 | bytes change |
| 0x42B77A5 | 0x4342394 | proven | see call row; 20 bytes | :364 | length/bytes change |
| 0x42B7AF1 / 0x42B7AF6 | 0x43426F0 / 0x43426F5 | proven | `call 0x3707960` (old 0x3699C00 RELOC-ONLY); record scratch rbp+0x1C0 -> rbp+0x1F0 | object_record_writer_probe.cpp:16,26,309 | rel bytes + Rbp+0x1C0 change |
| 0x42B7C0B | 0x4342808 | proven | `add rbx,0x20` identical | :350 | holds |
| 0x42B7C17 | 0x4342818 | proven | `mov [rbp-0x70],rbx` identical | :352 | holds |
| 0x42B7C77 | 0x434287D | proven | `mov rbx,[rsp+0x510]` -> `[rsp+0x540]` epilogue | game_signatures.inc:796 | bytes change |
| 0x42B7C7F | 0x4342885 | proven | `movaps xmm7,[rsp+0x4A0]` -> `[rsp+0x4D0]` | inc:797 | bytes change |
| 0x42B7CB9 | 0x43428B7 | proven | `mov rcx,[rbp+0x310]` -> `[rbp+0x340]` before xor rcx,rsp / __security_check | inc:798 | bytes change |
| 0x42B71F0 TestSphere call | 0x4341DD3 | proven | `call 0x28d2bb0`; TestSphere 0x288D1C0 -> 0x28D2BB0 with identical 18-byte head | carrier_door_occlusion_core.h:46,49 | rel bytes E8 D8 0D 59 FE |
| 0x42E2150 job-3 | 0x436C990 | proven (resolves the ambiguity) | same 13 bytes (`movss xmm1,[rdx+8]; mov rcx,[rdx]; jmp`), jmp target 0x43214C0 -> 0x43AC0C0 which is the mapped twin; job object ptr at 0x564D380 is followed by the "Kinematic::PrePhysicsAdvanceJob" name (old 0x5594F20) | kinematic_eval_hook.cpp:145 | holds (jmp rel differs) |
| 0x42E2170 job-4 | 0x436CAF0 | proven | same body; vcall [rax+0x2E0] -> [rax+0x2F0]; object ptr at 0x564D458 | :146 | pin bytes change at +0x26 only |
| 0x431DC40 rig eval | 0x43A8840 | proven | `cmp dword [rcx+0x380],4` -> `[rcx+0x3A8]` (83 B9 A8 03 00 00 04); rest of 173-line body identical except 0x348/0x350/0x3D1/0x3D2/0x46C -> 0x370/0x378/0x3F1/0x3F2/0x48C | kinematic_eval_probe.h:31 | offsets +0x28 |
| 0x431DD7D veto unit | 0x43A897D | proven | `mov rbx,[rdi+0x348]` -> `[rdi+0x370]`; unit same length 333 | hook :436 | holds except +0x370 |
| 0x431DE60/6D/72/7C/7F/81/88/94 | 0x43A8A60/6D/72/7C/7F/81/88/94 | proven (same-length unit, constant delta; diff shows only call targets changed) | `lea rcx,[rbx+0x300]`, `mov byte [rbx+0x629]`, `mov rcx,[rbx+0x2E0]` unchanged; callees 0x43509B0->0x43DB5D0, 0x42B8380->0x4342F80, 0x43245A0->0x43AF1A0 | hook :436; writer probe :17-20 | holds |

## B. Galaxy Map pointer
| old | new | conf | evidence | source | holds? |
|---|---|---|---|---|---|
| 0x3B91EE9 | 0x3C1AFE9 | proven | whole 515-byte function equal except stride `add rbx,0x38`->`0x40` and call targets; `call rbx; test al,al; je` identical | galaxy_map_pointer.cpp:36,43 | pin 84 C0 0F 84 holds |
| 0x3AF92A7 | 0x3B7E507 | proven | 69-byte function equal except `[rsi+0x1E0]`->`[rsi+0x1E8]`; return site `mov rdi,[rsp+0x70]` | :37,44 | 12-byte pin FAILS: `[rsi+0x410]` -> `[rsi+0x418]` |
| 0x28948F0 / 0x474A740 | 0x28DA290 / 0x47E8B20 | proven | prologue bytes identical to kProjectPrologue/kCursorPrologue | :34,38-39 | holds |

## C. Avatar povCamera
| old | new | conf | evidence | source | holds? |
|---|---|---|---|---|---|
| 0x19B3F40 | 0x19EC760 | proven | function body identical at constant delta 0x38820; 32-byte prologue bytes equal (incl. +0x1B0, 0x2A0) | native_on_foot.cpp:28725-28733, :28930 | holds |
| 0x19B3FD5 | 0x19EC7F5 | proven (the right one of the 2 candidates) | return of `call r8` at 0x19EC7F2 (r8=[rcx+0x30]) in the function above; `lea rdx` loads "def_c_povCamera_joint" (0x52ADB00, bytes equal) | avatar_hooks_core.h:288 | holds |
| 0x19B4059 | 0x19EC879 | proven | return of `call r8` at 0x19EC876, same constant delta | :288 | holds |
| 0x51FCAD0 | 0x52ADB00 | proven | string bytes equal | :288 | n/a |

## D. Data
| old | new | conf | evidence | source | holds? |
|---|---|---|---|---|---|
| 0x5EA0C78 | 0x5F66048 | proven | single code ref old 0x3DD8CBD vs new 0x3E621DD, both in the avatar fade function; +0x30 from the 0x60211F8 ref in both | avatar_hooks_core.h:22 | n/a |
| 0x60211F8 | 0x60E7EE8 | proven | refs old 0x3DD8CED vs new 0x3E6220D (same function, +0x30), plus other refs 0x11D27D->0x11E2DD (x4) | :24 | n/a |
| 0x5EA63E9 | 0x5F6B989 (map bracket) | unknown | see Handover: new builder compare targets 0x5F6B984, not ...989 | cull_gate_probe.h:119; object_probe.cpp:274 | not done |

## E. Vtable
| old | new | conf | evidence | source | holds? |
|---|---|---|---|---|---|
| 0x55956B0 | 0x564DB90 (not 0x564D570) | proven | 110 of 127 old slots map to the same slot (slot 92 -> 94 explains 0x2E0 -> 0x2F0); constructor 0x430DEC0 -> 0x4398AA0 stores it as the FINAL stage `mov [rsi+0x58],rax`; 0x564D570 is the intermediate base-class stage (old twin 0x55950A0); old refs 0x430E0D9/0x431090C -> new 0x4398CB9/0x439B50C | vehicle_rig.cpp:42,566 | slots shift after 50 |
