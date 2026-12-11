"""Field-offset shifts between 334925 and 337337, read from the changed functions of a code range.

For every scan-map unit whose code changed with the same length (status CHANGED, old and new unit lengths equal) and
whose old start lies in [lo, hi), the two instruction streams are decoded in step. Wherever an instruction keeps its
mnemonic, size and base register but its memory displacement differs, the pair (old disp -> new disp) is counted,
with the base register and the unit. Stack-frame (rsp/rbp) and rip-relative operands are reported separately.
Displacements that stay the same are counted too, so a field the update did not move shows as kept.

    python .agents/build-337337/field_shifts.py old.exe new.exe lo hi [--keep MIN]
"""
import collections, difflib, json, re, sys
from pathlib import Path
import capstone
from capstone import x86

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))


def load(path):
    d = open(path, 'rb').read()
    pe = int.from_bytes(d[0x3C:0x40], 'little')
    n = int.from_bytes(d[pe + 6:pe + 8], 'little')
    opt = int.from_bytes(d[pe + 20:pe + 22], 'little')
    secs = []
    for i in range(n):
        o = pe + 24 + opt + 40 * i
        vs, va, rs, rp = (int.from_bytes(d[o + k:o + k + 4], 'little') for k in (8, 12, 16, 20))
        secs.append((va, rs, rp))
    return d, secs


def reader(d, secs):
    def rd(rva, n):
        for va, rs, rp in secs:
            if va <= rva < va + rs:
                return d[rp + rva - va: rp + rva - va + n]
        return b''
    return rd

VA = 0x140000000


def shape(i):
    """An instruction with its numbers masked: mnemonic and operand shape only."""
    return i.mnemonic + ' ' + re.sub(r'0x[0-9a-f]+|\d+', 'N', i.op_str)


def main():
    od, osec = load(sys.argv[1]); nd, nsec = load(sys.argv[2])
    ord_, nrd = reader(od, osec), reader(nd, nsec)
    lo, hi = int(sys.argv[3], 16), int(sys.argv[4], 16)
    keep_min = int(sys.argv[sys.argv.index('--keep') + 1], 16) if '--keep' in sys.argv else 0x100
    md = capstone.Cs(capstone.CS_ARCH_X86, capstone.CS_MODE_64); md.detail = True
    moved = collections.defaultdict(lambda: collections.Counter())
    kept = collections.Counter()
    frame = collections.Counter()
    bits = collections.Counter()
    keptwhere = {}
    units = 0
    seen_units = set()
    entries = json.load(open(HERE / 'map_scan.json'))
    if '--pairs' in sys.argv:
        import csv
        entries = [dict(status=r['status'], kind='code', old_unit=dict(start=r['old_start'], length=int(r['old_len'])),
                        candidate=dict(start=r['new_start'], length=int(r['new_len'])))
                   for r in csv.DictReader(open(sys.argv[sys.argv.index('--pairs') + 1])) if r['status'] == 'CHANGED' and r['new_start']]
    for e in entries:
        if e['status'] != 'CHANGED' or not e.get('old_unit') or not e.get('candidate') or e['kind'] != 'code':
            continue
        ou, cu = e['old_unit'], e['candidate']
        if ou['length'] != cu['length'] and '--any-length' not in sys.argv:
            continue
        o0, n0 = int(ou['start'], 16), int(cu['start'], 16)
        if not (lo <= o0 < hi) or o0 in seen_units:
            continue
        seen_units.add(o0)
        units += 1
        a = list(md.disasm(ord_(o0, ou['length']), VA + o0)); b = list(md.disasm(nrd(n0, cu['length']), VA + n0))
        sa = [shape(i) for i in a]; sb = [shape(i) for i in b]
        pairs_ = []
        for blk in difflib.SequenceMatcher(None, sa, sb, autojunk=False).get_matching_blocks():
            pairs_.extend(zip(a[blk.a:blk.a + blk.size], b[blk.b:blk.b + blk.size]))
        for x, y in pairs_:
            for p, q in zip(x.operands, y.operands):
                if p.type != x86.X86_OP_MEM or q.type != x86.X86_OP_MEM:
                    continue
                if p.mem.base != q.mem.base or p.mem.base in (0, x86.X86_REG_RIP):
                    continue
                reg = x.reg_name(p.mem.base)
                if reg in ('rsp', 'rbp'):
                    if p.mem.disp != q.mem.disp:
                        frame[(o0, reg, p.mem.disp, q.mem.disp)] += 1
                    continue
                if p.mem.disp != q.mem.disp:
                    moved[(p.mem.disp, q.mem.disp)][(o0, reg)] += 1
                    ia = [o.imm for o in x.operands if o.type == x86.X86_OP_IMM]
                    ib = [o.imm for o in y.operands if o.type == x86.X86_OP_IMM]
                    if ia or ib:
                        bits[(p.mem.disp, q.mem.disp, x.mnemonic, tuple(ia), tuple(ib))] += 1
                elif p.mem.disp >= keep_min:
                    kept[p.mem.disp] += 1
                    keptwhere.setdefault(p.mem.disp, []).append('0x%X %s %s' % (x.address - VA, x.mnemonic, x.op_str))
    print('units read: %d' % units)
    if '--json' in sys.argv:
        json.dump({'moved': {'0x%X' % o: {'0x%X' % n: dict(uses=sum(w.values()), units=sorted({'0x%X' % u for u, r in w}))}
                             for (o2, n), w in moved.items() for o in [o2] if o2 == o}, 'kept': {'0x%X' % d: c for d, c in kept.items()}},
                  open(sys.argv[sys.argv.index('--json') + 1], 'w'))
    print('moved fields (old -> new: uses, units):')
    for (o, n), where in sorted(moved.items()):
        print('  0x%X -> 0x%X (%+d)  uses %d in %d units: %s' % (o, n, n - o, sum(where.values()), len({u for u, r in where}),
              ' '.join(sorted({'0x%X' % u for u, r in where}))[:90]))
    print('kept displacements >= 0x%X (disp: uses):' % keep_min)
    print('  ' + ' '.join('0x%X:%d' % (d, c) for d, c in sorted(kept.items())))
    if '--where' in sys.argv:
        for d in sys.argv[sys.argv.index('--where') + 1].split(','):
            for w in keptwhere.get(int(d, 16), []):
                print('  kept 0x%s at %s' % (d, w))
    print('immediates on moved fields (old disp/imm -> new):')
    for (o, n, mn, ia, ib), c in sorted(bits.items()):
        print('  %s [+0x%X] %s -> [+0x%X] %s x%d' % (mn, o, ','.join('0x%X' % (v & 0xFF) for v in ia), n, ','.join('0x%X' % (v & 0xFF) for v in ib), c))
    if frame:
        print('frame slots moved: %d (first 12)' % len(frame))
        for (u, r, o, n), c in list(frame.items())[:12]:
            print('  unit 0x%X %s+0x%X -> +0x%X x%d' % (u, r, o, n, c))


if __name__ == '__main__':
    main()
