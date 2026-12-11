"""List RIP-relative code references into [lo, hi] in an exe's .text (capstone over every 16-byte window is too slow,
so scan for disp32 candidates arithmetically: any 4 bytes at p such that p+4+k+disp in range for instruction-end k in 0..6,
then confirm by decoding from p-8..p-1).

usage: python xref_scan.py <exe> <lo hex> <hi hex>
"""
import struct, sys
import capstone
sys.path.insert(0, __import__('os').path.dirname(__file__))
from dis_pairs import load

d, secs = load(sys.argv[1])
lo, hi = int(sys.argv[2], 16), int(sys.argv[3], 16)
md = capstone.Cs(capstone.CS_ARCH_X86, capstone.CS_MODE_64)
md.detail = True
VA = 0x140000000
for va, span, rp, rs, name in secs:
    if name != '.text':
        continue
    data = d[rp:rp + rs]
    seen = set()
    for p in range(0, len(data) - 4):
        disp = struct.unpack_from('<i', data, p)[0]
        base = va + p + 4
        if not (lo - 16 <= base + disp <= hi + 8):
            continue
        for back in range(1, 9):
            s = p - back
            if s < 0 or s in seen:
                continue
            ins = next(md.disasm(data[s:s + 16], VA + va + s), None)
            if ins is None or ins.disp_offset != back:
                continue
            for op in ins.operands:
                if op.type == capstone.x86.X86_OP_MEM and op.mem.base == capstone.x86.X86_REG_RIP:
                    t = ins.address + ins.size + op.mem.disp - VA
                    if lo <= t <= hi:
                        seen.add(s)
                        print('0x%X  %-8s %-40s -> 0x%X' % (va + s, ins.mnemonic, ins.op_str, t))
