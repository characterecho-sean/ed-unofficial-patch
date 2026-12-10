"""The field offsets one paired function reads and writes on both builds, aligned.

For each old function RVA (paired through build_diff.py's --all-functions CSV), the two instruction streams are aligned
(numbers masked) and every aligned instruction whose memory displacement or immediate differs is printed, with its
offset in the function. --all prints every memory operand on a non-stack base, changed or not (the kept fields).

    python .agents/build-337337/fn_fields.py old.exe new.exe allfn.csv 0xOLDFN [...] [--all]
"""
import csv, difflib, sys
import capstone
from capstone import x86
from field_shifts import load, reader, shape

VA = 0x140000000


def main():
    od, osec = load(sys.argv[1]); nd, nsec = load(sys.argv[2])
    ord_, nrd = reader(od, osec), reader(nd, nsec)
    pairs = {int(r['old_start'], 16): r for r in csv.DictReader(open(sys.argv[3])) if r['old_start'] and r['new_start']}
    md = capstone.Cs(capstone.CS_ARCH_X86, capstone.CS_MODE_64); md.detail = True
    show_all = '--all' in sys.argv
    for fn in [int(a, 16) for a in sys.argv[4:] if a.startswith('0x')]:
        r = pairs.get(fn)
        if not r:
            print('0x%X: not paired' % fn)
            continue
        n0, ol, nl = int(r['new_start'], 16), int(r['old_len']), int(r['new_len'])
        A = list(md.disasm(ord_(fn, ol), VA + fn)); B = list(md.disasm(nrd(n0, nl), VA + n0))
        sm = difflib.SequenceMatcher(None, [shape(x) for x in A], [shape(x) for x in B], autojunk=False)
        matched = sum(b.size for b in sm.get_matching_blocks())
        print('== 0x%X -> 0x%X %s (old %d, new %d instructions, %d aligned)' % (fn, n0, r['status'], len(A), len(B), matched))
        for blk in sm.get_matching_blocks():
            for j in range(blk.size):
                x, y = A[blk.a + j], B[blk.b + j]
                dx = [(o.mem.disp, x.reg_name(o.mem.base)) for o in x.operands if o.type == x86.X86_OP_MEM and o.mem.base not in (0, x86.X86_REG_RIP)]
                dy = [(o.mem.disp, y.reg_name(o.mem.base)) for o in y.operands if o.type == x86.X86_OP_MEM and o.mem.base not in (0, x86.X86_REG_RIP)]
                ix = [o.imm for o in x.operands if o.type == x86.X86_OP_IMM]
                iy = [o.imm for o in y.operands if o.type == x86.X86_OP_IMM]
                jump = x.group(capstone.CS_GRP_JUMP) or x.group(capstone.CS_GRP_CALL)
                changed = dx != dy or (ix != iy and not jump)
                stack = all(b in ('rsp', 'rbp') for _, b in dx) if dx else True
                if changed or (show_all and dx and not stack):
                    print('  +0x%-5X %-44s %s %s' % (x.address - VA - fn, x.mnemonic + ' ' + x.op_str, '|' if changed else ' ',
                                                    (y.mnemonic + ' ' + y.op_str) if changed else ''))


if __name__ == '__main__':
    main()
