"""Print the instruction at each old (334925) and new (337337) RVA side by side.

usage: python dis_pairs.py <old exe> <new exe> <pairs file: 'old new' per line, # comments> [n_insns]
"""
import struct, sys
import capstone

def load(path):
    d = open(path, 'rb').read()
    nt = struct.unpack_from('<I', d, 0x3C)[0]
    nsec = struct.unpack_from('<H', d, nt + 6)[0]
    optsz = struct.unpack_from('<H', d, nt + 20)[0]
    sec = nt + 24 + optsz
    secs = []
    for i in range(nsec):
        o = sec + 40 * i
        vs, va, rs, rp = struct.unpack_from('<IIII', d, o + 8)
        secs.append((va, max(vs, rs), rp, rs, d[o:o + 8].rstrip(b'\0').decode()))
    return d, secs

def read(img, rva, n):
    d, secs = img
    for va, span, rp, rs, name in secs:
        if va <= rva < va + span:
            off = rva - va
            return d[rp + off: rp + min(off + n, rs)], name
    return b'', None

def _main():
  md = capstone.Cs(capstone.CS_ARCH_X86, capstone.CS_MODE_64)
  old, new = load(sys.argv[1]), load(sys.argv[2])
  n = int(sys.argv[4]) if len(sys.argv) > 4 else 1
  for line in open(sys.argv[3]):
      line = line.split('#')[0].strip()
      if not line:
          continue
      o, nw = (int(x, 16) for x in line.split()[:2])
      for tag, img, rva in (('old', old, o), ('new', new, nw)):
          b, sec = read(img, rva, 64)
          if sec != '.text':
              print('%s 0x%X [%s] %s' % (tag, rva, sec, b[:16].hex(' ')))
              continue
          ins = list(md.disasm(b, 0x140000000 + rva))[:n]
          print('%s 0x%X  %s' % (tag, rva, ' ; '.join('%s %s [%s]' % (i.mnemonic, i.op_str, i.bytes.hex(' ')) for i in ins)))
      print()

if __name__ == '__main__':
    _main()
