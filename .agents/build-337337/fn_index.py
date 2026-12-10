"""Index of field offsets per function and base register, 334925 -> 337337, for object-level offset checks.

build: every paired function of build_diff.py's --all-functions CSV is disassembled (old build); changed functions are
aligned against the new build (numbers masked). For each function and base register (not rsp/rip) the index records
old displacement -> new displacement (equal for unchanged functions; None where the instruction did not align).

query: for a group of offsets believed to be one object's (old values), the functions whose single base register uses
at least --min of them are listed with each offset's new value; a summary per offset follows (kept / moved to / none).

    python .agents/build-337337/fn_index.py build old.exe new.exe allfn.csv index.pkl
    python .agents/build-337337/fn_index.py query index.pkl 0x58,0x1180,0x18 [--min 2] [--top 15]
"""
import csv, collections, difflib, pickle, sys
import capstone
from capstone import x86
from field_shifts import load, reader, shape

VA = 0x140000000
LO, HI = 0x8, 0x40000


def mem_ops(ins):
    for o in ins.operands:
        if o.type == x86.X86_OP_MEM and o.mem.base not in (0, x86.X86_REG_RIP, x86.X86_REG_RSP):
            if LO <= o.mem.disp < HI:
                yield ins.reg_name(o.mem.base), o.mem.disp


def build(old, new, pairs_csv, out):
    od, osec = load(old); nd, nsec = load(new)
    ord_, nrd = reader(od, osec), reader(nd, nsec)
    md = capstone.Cs(capstone.CS_ARCH_X86, capstone.CS_MODE_64); md.detail = True
    index = {}
    n = 0
    for r in csv.DictReader(open(pairs_csv)):
        if not r['old_start'] or not r['new_start'] or r['status'] not in ('IDENTICAL', 'RELOC-ONLY', 'CHANGED'):
            continue
        o0, n0, ol, nl = int(r['old_start'], 16), int(r['new_start'], 16), int(r['old_len']), int(r['new_len'])
        A = list(md.disasm(ord_(o0, ol), VA + o0))
        regs = collections.defaultdict(dict)
        if r['status'] == 'CHANGED':
            B = list(md.disasm(nrd(n0, nl), VA + n0))
            al = {}
            for blk in difflib.SequenceMatcher(None, [shape(x) for x in A], [shape(x) for x in B], autojunk=False).get_matching_blocks():
                for j in range(blk.size):
                    al[blk.a + j] = B[blk.b + j]
            for i, x in enumerate(A):
                y = al.get(i)
                ny = list(mem_ops(y)) if y is not None else []
                for k, (reg, d) in enumerate(mem_ops(x)):
                    nd_ = ny[k][1] if k < len(ny) and ny[k][0] == reg else None
                    prev = regs[reg].get(d, 'unset')
                    regs[reg][d] = nd_ if prev in ('unset', None) else prev
        else:
            for x in A:
                for reg, d in mem_ops(x):
                    regs[reg][d] = d
        if regs:
            index[o0] = (n0, r['status'], dict(regs))
        n += 1
        if n % 20000 == 0:
            print('%d functions' % n, file=sys.stderr)
    pickle.dump(index, open(out, 'wb'))
    print('indexed %d functions' % len(index))


def query(idx_path, group, min_hits, top):
    index = pickle.load(open(idx_path, 'rb'))
    G = set(group)
    hits = []
    for fn, (nf, st, regs) in index.items():
        for reg, m in regs.items():
            c = G & m.keys()
            if len(c) >= min_hits:
                hits.append((len(c), fn, nf, st, reg, {d: m[d] for d in c}))
    hits.sort(key=lambda h: (-h[0], h[3] == 'CHANGED'))
    summary = collections.defaultdict(collections.Counter)
    for h in hits:
        for d, nd_ in h[5].items():
            summary[d]['kept' if nd_ == d else ('?' if nd_ is None else '0x%X' % nd_)] += 1
    print('%d function/register hits with >= %d of the %d offsets' % (len(hits), min_hits, len(G)))
    for d in group:
        print('  0x%-6X %s' % (d, ' '.join('%s:%d' % kv for kv in summary[d].most_common(4)) or 'no evidence'))
    changed = [h for h in hits if h[3] == 'CHANGED']
    for h in (changed[:top] + [h for h in hits if h[3] != 'CHANGED'][:max(0, top - len(changed[:top]))]):
        print('  %d  0x%X -> 0x%X %-10s %s: %s' % (h[0], h[1], h[2], h[3], h[4],
              ' '.join('0x%X%s' % (d, '' if nd_ == d else '->' + ('?' if nd_ is None else '0x%X' % nd_)) for d, nd_ in sorted(h[5].items()))))


if __name__ == '__main__':
    if sys.argv[1] == 'build':
        build(*sys.argv[2:6])
    else:
        a = sys.argv
        mn = int(a[a.index('--min') + 1]) if '--min' in a else 2
        tp = int(a[a.index('--top') + 1]) if '--top' in a else 15
        query(a[2], [int(x, 16) for x in a[3].split(',')], mn, tp)
