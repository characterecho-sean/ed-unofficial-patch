"""Scan src/ and tools/ for hex literals in the game image range that confirmed.py has not seen.

usage: python scan_literals.py <repo>  -> writes <repo>/.agents/build-337337/scan_unseen.txt (rvas) and prints a per-file report
"""
import os, re, subprocess, sys, json, collections
repo = sys.argv[1]
sys.path.insert(0, os.path.join(repo, '.agents', 'build-337337'))
import confirmed
conf, seen, why, left = confirmed.build()
VA = 0x140000000
HI = 0x640C000
HEX = re.compile(r'(?<![0-9A-Za-z_])0[xX]([0-9A-Fa-f]{5,9})[uUlL]*(?![0-9A-Za-z_])')
IDENT = re.compile(r'(?<=_)(14[0-9A-Fa-f]{7})(?![0-9A-Za-z])')
files = subprocess.run(['git', 'ls-files', 'src', 'tools'], cwd=repo, capture_output=True, text=True).stdout.split()
skip = {'src/common/game_signatures.inc'}
hits = collections.defaultdict(list)
for f in files:
    if f in skip or re.search(r'\.(dxbc|bin|dll|exe|png|jpg|zip|ico|cso|pyc)$', f, re.I):
        continue
    try:
        text = open(os.path.join(repo, f), 'rb').read().decode('utf-8', 'replace')
    except Exception:
        continue
    for ln, line in enumerate(text.split('\n'), 1):
        for m in HEX.finditer(line):
            v = int(m.group(1), 16)
            if v >= VA:
                v -= VA
            if 0x100000 <= v < HI:
                hits[v].append((f, ln, line.strip()[:140]))
        for m in IDENT.finditer(line):
            v = int(m.group(1), 16) - VA
            if 0x100000 <= v < HI:
                hits[v].append((f, ln, line.strip()[:140]))
unseen = {v: h for v, h in hits.items() if v not in seen}
out = os.path.join(repo, '.agents', 'build-337337', 'scan_unseen.txt')
with open(out, 'w', encoding='utf-8') as fh:
    fh.write('# hex literals in src/ and tools/ in the image range that confirmed.py has not seen (334925 RVAs)\n')
    for v in sorted(unseen):
        files_ = sorted({h[0] for h in unseen[v]})
        fh.write('0x%X  # %d refs: %s\n' % (v, len(unseen[v]), ', '.join(files_)[:200]))
byfile = collections.Counter()
for v, h in unseen.items():
    for f in {x[0] for x in h}:
        byfile[f] += 1
print('distinct literals in range:', len(hits), ' seen:', len(hits) - len(unseen), ' unseen:', len(unseen))
for f, n in byfile.most_common(60):
    print('%4d %s' % (n, f))
