"""Native on foot, layer 1 check: every game code address in the family, and every byte array it pins there.

For each code address literal in the family (now 337337 values, after nof_addresses.py) the 334925 address is the
literal itself if unmapped, else the map's inverse. Then:
  * window: 48 bytes from the old and the new address are disassembled; instructions are compared with relative
    branch targets and RIP-relative displacements masked. SAME / DIFF (first differing instruction printed).
  * pins: every brace-initialised byte array of >= 4 bytes in the family's source that occurs in the old exe within
    [old-0x40, old+0x400) of some family address is looked up at the same offset from the new address: KEEP (equal),
    REL (differs only inside rel32/disp32 fields), MOVED (found elsewhere in the new unit: offset printed), LOST.

    python .agents/build-337337/nof_pins.py <old.exe> <new.exe>
"""
import json, re, subprocess, sys
from pathlib import Path
import capstone

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))
import confirmed  # noqa: E402
from nof_addresses import FAMILY  # noqa: E402  (module prints a dry run on import; harmless)

VA = 0x140000000


def load(path):
    d = open(path, 'rb').read()
    pe = int.from_bytes(d[0x3C:0x40], 'little')
    n = int.from_bytes(d[pe + 6:pe + 8], 'little')
    opt = int.from_bytes(d[pe + 20:pe + 22], 'little')
    secs = []
    for i in range(n):
        o = pe + 24 + opt + 40 * i
        name = d[o:o + 8].rstrip(b'\0').decode()
        vs, va, rs, rp = (int.from_bytes(d[o + k:o + k + 4], 'little') for k in (8, 12, 16, 20))
        secs.append((va, max(vs, rs), rp, rs, name))
    return d, secs


def reader(d, secs):
    def rd(rva, n):
        for va, span, rp, rs, name in secs:
            if va <= rva < va + rs:
                return d[rp + rva - va: rp + rva - va + n]
        return b''
    return rd


old_d, old_s = load(sys.argv[1]); new_d, new_s = load(sys.argv[2])
ord_, nrd = reader(old_d, old_s), reader(new_d, new_s)
text_old = next(s for s in old_s if s[4] == '.text'); text_new = next(s for s in new_s if s[4] == '.text')

conf, *_ = confirmed.build()
fwd = dict(conf)
for e in json.load(open(HERE / 'map_scan.json')):
    o = int(e['rva'], 16)
    n = e.get('new_rva') or e.get('placed_rva')
    if n and o not in fwd:
        fwd[o] = int(n, 16)
inv = {}
for o, n in fwd.items():
    inv.setdefault(n, o)

md = capstone.Cs(capstone.CS_ARCH_X86, capstone.CS_MODE_64); md.detail = True


def norm(code, base):
    out = []
    for ins in md.disasm(code, VA + base):
        s = ins.mnemonic + ' ' + ins.op_str
        if ins.group(capstone.CS_GRP_JUMP) or ins.group(capstone.CS_GRP_CALL):
            s = re.sub(r'0x[0-9a-f]+$', 'REL', s)
        s = re.sub(r'\[rip [+-] 0x[0-9a-f]+\]', '[rip+REL]', s)
        out.append(s)
    return out


def relmask(code, base):
    """Indexes of bytes inside rel/disp32 fields."""
    m = set()
    for ins in md.disasm(code, VA + base):
        o = ins.address - VA - base
        if ins.disp_offset and ins.disp_size == 4:
            m.update(range(o + ins.disp_offset, o + ins.disp_offset + 4))
        if (ins.group(capstone.CS_GRP_JUMP) or ins.group(capstone.CS_GRP_CALL)) and ins.imm_size == 4:
            m.update(range(o + ins.imm_offset, o + ins.imm_offset + 4))
    return m


files = [f for f in subprocess.run(['git', 'ls-files'], capture_output=True, text=True).stdout.split()
         if FAMILY.match(f) and f.startswith('src/') and re.search(r'\.(h|cpp)$', f)]
HEX = re.compile(r'(?<![0-9A-Za-z_])0[xX]([0-9A-Fa-f]{5,8})[uUlL]*(?![0-9A-Za-z_])')
ARR = re.compile(r'\{((?:\s*0[xX][0-9A-Fa-f]{1,2}u?\s*,){3,}\s*0[xX][0-9A-Fa-f]{1,2}u?\s*,?\s*)\}')
addrs, arrays = {}, []
for f in files:
    t = open(f, encoding='utf-8', errors='replace').read()
    code = re.sub(r'//[^\n]*', '', t)
    for m in HEX.finditer(code):
        v = int(m.group(1), 16)
        if text_new[0] <= v < text_new[0] + text_new[3]:
            addrs.setdefault(v, set()).add(f)
    for m in ARR.finditer(code):
        bs = bytes(int(x, 16) for x in re.findall(r'0[xX]([0-9A-Fa-f]{1,2})', m.group(1)))
        line = t[:m.start()].count('\n') + 1 if m.group(0) in t else code[:m.start()].count('\n') + 1
        arrays.append((f, line, bs))

print('family code addresses: %d, byte arrays: %d' % (len(addrs), len(arrays)))
rows = []
pairs = {}
for lit in sorted(addrs):
    if lit in inv:
        pairs[lit] = (inv[lit], lit, 'moved')
    elif lit in fwd:
        pairs[lit] = (lit, fwd[lit], 'HAND')
    else:
        pairs[lit] = (lit, lit, 'unmapped')
for lit in sorted(addrs):
    old, new, how = pairs[lit]
    a, b = norm(ord_(old, 48), old), norm(nrd(new, 48), new)
    k = min(len(a), len(b))
    diff = next((i for i in range(k) if a[i] != b[i]), None)
    rows.append((old, new, how, lit, 'SAME' if diff is None else 'DIFF', '' if diff is None else '%s | %s' % (a[diff], b[diff])))
pins = []
for f, line, bs in arrays:
    hit = None
    for lit in sorted(addrs):
        old, new, how = pairs[lit]
        win = ord_(old - 0x40, 0x440)
        i = win.find(bs)
        if i >= 0:
            hit = (old, new, i - 0x40, how)
            break
    if not hit:
        continue
    old, new, off, how = hit
    nb = nrd(new + off, len(bs))
    if nb == bs:
        st = 'KEEP'
    else:
        ctx = nrd(new + off - 16, len(bs) + 32)
        m = relmask(ctx, new + off - 16)
        st = 'REL' if all(nb[i] == bs[i] or (i + 16) in m for i in range(len(bs))) else None
        if st is None:
            w = nrd(new - 0x200, 0x1000)
            j = w.find(bs)
            st = 'MOVED %+d' % (j - 0x200 - off) if j >= 0 else 'LOST'
    pins.append((f, line, len(bs), old, new, off, st + ('' if how == 'moved' else ' ' + how)))
for r in rows:
    if r[4] != 'SAME' or r[2] != 'moved':
        print('ADDR %-4s %-8s 0x%X -> 0x%X  %s  [%s]' % (r[4], r[2], r[0], r[1], r[5][:100], ' '.join(sorted(addrs[r[3]]))[:70]))
print('addresses: %d SAME, %d DIFF' % (sum(r[4] == 'SAME' for r in rows), sum(r[4] != 'SAME' for r in rows)))
from collections import Counter
print('pins:', dict(Counter(p[6].split()[0] for p in pins)))
for p in pins:
    if p[6] != 'KEEP':
        print('PIN %-8s %s:%d n=%d at 0x%X%+d -> 0x%X  new: %s' % (p[6], p[0], p[1], p[2], p[3], p[5], p[4], nrd(p[4] + p[5], p[2]).hex(' ')))
