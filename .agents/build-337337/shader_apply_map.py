"""Replace each 334925 game shader hash with its 337337 hash across src/ and tools/ (text files), case preserved.

usage: python apply_map.py <map.txt> [--apply]     map lines: OLD NEW source
"""
import re, subprocess, sys
from collections import Counter

HOLD = re.compile(r'^(src/d3d11/(native_on_foot|srv_turret|avatar_|shop_screen|scope_zoom|srv_radar_anchor)|'
                  r'tools/(native_on_foot_hooks_test|native_frame_test|srv_turret_hud_test|on_foot_split_test)/)')
BINARY = re.compile(r'\.(dxbc|bin|dll|exe|png|jpg|jpeg|zip|pdb|obj|lib|cso|ico|webm|pyc)$', re.I)

pairs = {}
for line in open(sys.argv[1]):
    old, new, _src = line.split()
    pairs[old.upper()] = new.upper()
pat = re.compile(r'(?<![0-9A-Fa-f])(' + '|'.join(pairs) + r')(?![0-9A-Fa-f])', re.I)

files = subprocess.run(['git', 'ls-files', 'src', 'tools'], capture_output=True, text=True).stdout.split()
files += [f for f in subprocess.run(['git', 'ls-files', '--others', '--exclude-standard', 'src', 'tools'],
                                    capture_output=True, text=True).stdout.split()]
per_hash, per_file = Counter(), Counter()
for f in sorted(set(files)):
    if HOLD.match(f) or BINARY.search(f):
        continue
    try:
        raw = open(f, 'rb').read()
        text = raw.decode('utf-8')
    except (UnicodeDecodeError, FileNotFoundError):
        continue

    def sub(m):
        s = m.group(1)
        new = pairs[s.upper()]
        per_hash[s.upper()] += 1
        per_file[f] += 1
        return new.lower() if s == s.lower() and not s.isdigit() else new
    out = '\n'.join(l if '334925' in l else pat.sub(sub, l) for l in text.split('\n'))
    if out != text and '--apply' in sys.argv:
        open(f, 'wb').write(out.encode('utf-8'))
print('replacements', sum(per_hash.values()), 'in', len(per_file), 'files;', len(per_hash), 'of', len(pairs), 'hashes seen')
for h in pairs:
    if h not in per_hash:
        print('not in src/tools:', h)
