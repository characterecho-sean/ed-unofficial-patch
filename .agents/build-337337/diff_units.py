"""For CHANGED entries of a build_diff map JSON whose paired unit has the same length,
disassemble old and new units in lockstep and print instruction pairs that differ
other than in rel32 / RIP-relative displacement fields.

usage: python diff_units.py <old exe> <new exe> <map.json> [--rvas a,b,c] > report.txt
"""
import json, struct, sys, collections
import capstone
sys.path.insert(0, __import__('os').path.dirname(__file__))
from dis_pairs import load, read  # noqa

md = capstone.Cs(capstone.CS_ARCH_X86, capstone.CS_MODE_64)
md.detail = True
VA = 0x140000000

def masked(ins):
    b = bytearray(ins.bytes)
    is_branch = ins.mnemonic in ('call', 'jmp') or (ins.mnemonic.startswith('j'))
    if is_branch and ins.operands and ins.operands[0].type == capstone.x86.X86_OP_IMM:
        if ins.imm_size == 4:
            for i in range(ins.imm_offset, ins.imm_offset + 4):
                b[i] = 0
        elif ins.imm_size == 1:
            b[ins.imm_offset] = 0
        return bytes(b), True
    for op in ins.operands:
        if op.type == capstone.x86.X86_OP_MEM and op.mem.base == capstone.x86.X86_REG_RIP:
            off = ins.disp_offset
            for i in range(off, off + 4):
                b[i] = 0
    return bytes(b), False

def run(old, new, os_, ns, length, sites):
    ob, _ = read(old, os_, length)
    nb, _ = read(new, ns, length)
    oi = list(md.disasm(ob, VA + os_))
    ni = list(md.disasm(nb, VA + ns))
    out = []
    j = 0
    # align by offset: walk both lists, pairing instructions at the same unit offset
    nmap = {i.address - VA - ns: i for i in ni}
    for i in oi:
        off = i.address - VA - os_
        n = nmap.get(off)
        tag = ' <== SITE' if any(os_ + off <= s < os_ + off + i.size for s in sites) else ''
        if n is None:
            out.append('  +0x%X  old: %s %s  | new: (no instruction at this offset: stream desynced)%s' % (off, i.mnemonic, i.op_str, tag))
            continue
        mo, bo = masked(i)
        mn, bn = masked(n)
        if mo != mn:
            out.append('  +0x%X  old: %-45s | new: %s%s' % (off, (i.mnemonic + ' ' + i.op_str)[:45], n.mnemonic + ' ' + n.op_str, tag))
        elif tag:
            out.append('  +0x%X  same: %s %s%s' % (off, i.mnemonic, i.op_str, tag))
    return out

def main():
    old, new = load(sys.argv[1]), load(sys.argv[2])
    entries = json.load(open(sys.argv[3]))
    only = None
    if '--rvas' in sys.argv:
        only = {int(x, 16) for x in sys.argv[sys.argv.index('--rvas') + 1].split(',')}
    units = collections.defaultdict(list)
    other = []
    for e in entries:
        if e['status'] != 'CHANGED' or e['kind'] != 'code':
            continue
        r = int(e['rva'], 16)
        if only and r not in only:
            continue
        ou, c = e.get('old_unit'), e.get('candidate')
        if not ou or not c:
            other.append((r, 'no pair', e.get('detail')))
            continue
        os_, ol = int(ou['start'], 16), ou['length']
        ns, nl = int(c['start'], 16), c['length']
        if ol != nl:
            other.append((r, 'len %d -> %d at 0x%X' % (ol, nl, ns), e.get('detail')))
            continue
        units[(os_, ns, ol)].append(r)
    for (os_, ns, ol), sites in sorted(units.items()):
        print('== unit 0x%X -> 0x%X len %d (delta 0x%X); sites %s -> %s' % (
            os_, ns, ol, ns - os_, ', '.join('0x%X' % s for s in sorted(sites)), ', '.join('0x%X' % (s - os_ + ns) for s in sorted(sites))))
        for ln in run(old, new, os_, ns, ol, sites):
            print(ln)
    print('== not same-length (need a hand look)')
    for r, why, d in sorted(other):
        print('  0x%X %s | %s' % (r, why, (d or '')[:120]))

main()
