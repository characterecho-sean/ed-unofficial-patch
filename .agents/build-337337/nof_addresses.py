"""Native on foot, layer 1 (mechanical): move the family's cleanly mapped game addresses 334925 -> 337337.

Clean = confirmed.py's map, or the scan map's code IDENTICAL / RELOC-ONLY and data XREF-EXACT. Sites in changed
functions, bracket-placed data and ambiguous ones are left for hand derivation and listed. The family's identity
(avatar_hooks_core.h) is not touched here: it stays 334925 until every layer is proven (native_on_foot_plan.md).

    python .agents/build-337337/nof_addresses.py [--apply]
"""
import json, re, subprocess, sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))
import confirmed  # noqa: E402

FAMILY = re.compile(r'^(src/d3d11/(native_on_foot|avatar_hooks_core|avatar_skeleton_core|shop_screen_core|scope_zoom_|'
                    r'reticle_depth|head_containment)|tools/(native_on_foot_hooks_test|native_frame_test|on_foot_split_test)/)')
if '--family' in sys.argv and sys.argv[sys.argv.index('--family') + 1] == 'srv':   # the SRV radar anchor and turret (held like native on foot)
    FAMILY = re.compile(r'^(src/d3d11/(srv_radar_anchor|srv_turret)|tools/(srv_turret_hud_test|srv_turret_entry_fade_test)/)')
MIN = 0x100000
VA = 0x140000000
DENY = {0x6ADA8048, 0x640C000}   # the identity pair stays 334925 here

conf, seen, why, left = confirmed.build()
clean = dict(conf)
hand = {}
for e in json.load(open(HERE / 'map_scan.json')):
    old = int(e['rva'], 16)
    if old in clean:
        continue
    ok = (e['kind'] == 'code' and e['status'] in ('IDENTICAL', 'RELOC-ONLY')) or (e['kind'] == 'data' and e['status'] == 'XREF-EXACT')
    if ok and e.get('new_rva'):
        clean[old] = int(e['new_rva'], 16)
    else:
        hand[old] = e['status']
clean = {o: n for o, n in clean.items() if o >= MIN and o not in DENY and o != n}

RVA_TOK = re.compile(r'(?<![0-9A-Za-z_])0[xX]([0-9A-Fa-f]{5,8})([uUlL]*)(?![0-9A-Za-z_])')
VA_TOK = re.compile(r'(?<![0-9A-Za-z])(0[xX])?(14[0-9A-Fa-f]{7})(?![0-9A-Fa-f])')


def fmt(tok, v, width):
    s = '%0*X' % (width, v)
    return s.lower() if tok == tok.lower() and any(c.isalpha() for c in tok) else s


files = [f for f in subprocess.run(['git', 'ls-files'], capture_output=True, text=True).stdout.split()
         if FAMILY.match(f) and re.search(r'\.(h|cpp|inl|py|hlsl|txt)$', f)]
apply = '--apply' in sys.argv
total, per_file, hand_seen = 0, {}, {}
for f in files:
    text = open(f, encoding='utf-8', errors='replace').read()
    n = 0

    def rva(m):
        global n
        v = int(m.group(1), 16)
        if v in clean:
            n_ = clean[v]
            return m.group(0)[:2] + fmt(m.group(1), n_, len(m.group(1))) + m.group(2)
        if v in hand:
            hand_seen.setdefault(v, set()).add(f)
        return m.group(0)

    def va(m):
        v = int(m.group(2), 16) - VA
        if v in clean:
            return (m.group(1) or '') + fmt(m.group(2), clean[v] + VA, 9)
        return m.group(0)

    new = RVA_TOK.sub(rva, text)
    new = VA_TOK.sub(va, new)
    changed = sum(1 for a, b in zip(text.split('\n'), new.split('\n')) if a != b)
    if changed:
        per_file[f] = changed
        total += changed
        if apply:
            open(f, 'w', encoding='utf-8', newline='').write(new)
print('%d lines changed in %d files (%s)' % (total, len(per_file), 'applied' if apply else 'dry run'))
for f, c in sorted(per_file.items(), key=lambda t: -t[1])[:12]:
    print('  %4d %s' % (c, f))
print('hand-derivation sites seen in the family (%d):' % len(hand_seen))
for v in sorted(hand_seen):
    print('  0x%X %s  %s' % (v, hand[v], ' '.join(sorted(hand_seen[v]))[:120]))
