"""Resolve 334925 data addresses on 337337 through the code that references them.

Every RIP-relative instruction in old .text whose target is one of the given addresses is located in its function
(build_diff.py map --all-functions CSV). Unchanged functions (IDENTICAL / RELOC-ONLY) carry the instruction at the same
offset; changed ones are aligned instruction by instruction (masked numbers). The paired new instruction must have the
same mnemonic; its target is the answer. All references must agree.

    python .agents/build-337337/data_by_refs.py old.exe new.exe allfn.csv 0xADDR [0xADDR ...]
"""
import bisect, csv, difflib, re, struct, sys
import capstone
from capstone import x86
from field_shifts import load, reader, shape

VA = 0x140000000


def main():
    od, osec = load(sys.argv[1]); nd, nsec = load(sys.argv[2])
    ord_, nrd = reader(od, osec), reader(nd, nsec)
    rows = [r for r in csv.DictReader(open(sys.argv[3])) if r['new_start'] and r['old_start']]
    rows.sort(key=lambda r: int(r['old_start'], 16))
    starts = [int(r['old_start'], 16) for r in rows]
    targets = [int(a, 16) for a in sys.argv[4:]]
    md = capstone.Cs(capstone.CS_ARCH_X86, capstone.CS_MODE_64); md.detail = True
    tva, trs, trp = osec[0]
    text = od[trp:trp + trs]
    want = set(targets)
    refs = {t: [] for t in targets}
    for p in range(len(text) - 4):
        disp = struct.unpack_from('<i', text, p)[0]
        for k in (4, 5, 6, 8):          # disp then 0, 1, 2 or 4 bytes of immediate
            if tva + p + k + disp in want:
                for back in range(1, 8):
                    s = p - back
                    ins = next(md.disasm(text[s:s + 16], VA + tva + s), None)
                    if ins is None or ins.disp_offset != back or ins.size != back + k:
                        continue
                    if any(o.type == x86.X86_OP_MEM and o.mem.base == x86.X86_REG_RIP for o in ins.operands):
                        refs[tva + p + k + disp].append(ins)
                        break
    for t in targets:
        answers = []
        for ins in refs[t]:
            a = ins.address - VA
            i = bisect.bisect_right(starts, a) - 1
            if i < 0:
                continue
            r = rows[i]
            o0, ol, n0, nl = int(r['old_start'], 16), int(r['old_len']), int(r['new_start'], 16), int(r['new_len'])
            if not (o0 <= a < o0 + ol):
                continue
            if r['status'] in ('IDENTICAL', 'RELOC-ONLY'):
                na = n0 + (a - o0)
                y = next(md.disasm(nrd(na, 16), VA + na), None)
            else:
                A = list(md.disasm(ord_(o0, ol), VA + o0)); B = list(md.disasm(nrd(n0, nl), VA + n0))
                y = None
                for blk in difflib.SequenceMatcher(None, [shape(x) for x in A], [shape(x) for x in B], autojunk=False).get_matching_blocks():
                    for j in range(blk.size):
                        if A[blk.a + j].address == ins.address:
                            y = B[blk.b + j]
            if y is None or y.mnemonic != ins.mnemonic:
                continue
            for o in y.operands:
                if o.type == x86.X86_OP_MEM and o.mem.base == x86.X86_REG_RIP:
                    answers.append(y.address + y.size + o.mem.disp - VA)
        u = sorted(set(answers))
        st = 'RESOLVED' if len(u) == 1 else 'CONFLICT' if u else 'NO-REF'
        print('0x%X %s %s refs=%d agreed=%d' % (t, st, ' '.join('0x%X' % x for x in u), len(refs[t]), len(answers)))


if __name__ == '__main__':
    main()
