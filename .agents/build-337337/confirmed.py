#!/usr/bin/env python3
"""The confirmed 334925 -> 337337 address set that retarget.py, pins.py and verify_data.py share.

Agent material for the 2026-12-09 retarget. Not a repo tool, not in the build gate.

An old (334925) RVA is CONFIRMED, and so rewritten, when it is not on the deny list and
  * map_all.json / map_extra_raw.json say code IDENTICAL or RELOC-ONLY, or data XREF-EXACT; or
  * sig_resolve.txt (tools/hook_signatures.py resolve of the 334925 table against the 337337 exe) answers it and
    sig_check.txt does not flag it WRONG or UNRESOLVED; or
  * it is one of the explicit resolver answers in RESOLVER_OVERRIDES (the light grid data globals, whose map
    bracket answers are wrong, and the pointer-search data cells the bracket map left open).
  * it is one of the hand re-derived pairs in REDERIVED (the kinematic builder family, the Galaxy Map pointer sites,
    the avatar povCamera sites, the avatar fade globals, the IKinematicRig vtable, the builder's visibility bytes).
Everything else (CHANGED, NOT-FOUND, AMBIGUOUS, VTABLE-SEARCH, XREF-BRACKET without a resolver answer) stays at its
334925 value.  The deny list wins over every other source.

    python .agents/build-337337/confirmed.py     writes confirmed_map.json and prints the counts
"""
import json
import re
from pathlib import Path

HERE = Path(__file__).resolve().parent

# Explicit resolver answers (task brief): the light grid globals, the data cells found by pointer search.
RESOLVER_OVERRIDES = {
    0x5E73F7E: 0x5F38F80, 0x5E73F80: 0x5F38FA8, 0x5E73F90: 0x5F38F7C, 0x5E73F94: 0x5F38F84,
    0x5E73F98: 0x5F38F88, 0x5F2A652: 0x5FEFD14,
    0x4E27438: 0x4ED58F0, 0x4E27440: 0x4ED58F8, 0x4E27600: 0x4ED5AB8,
    0x52EB4F8: 0x539DBC8, 0x52EC240: 0x539E910, 0x52EC248: 0x539E918,
    0x5552000: 0x5609C90, 0x559CF58: 0x56554A8,
    0x58B250: 0x58DAB0, 0x592344: 0x594B64, 0x59234E: 0x594B6E, 0x4311C00: 0x439C820,
    0xF83630: 0xFADEE0, 0x19B3F40: 0x19EC760,
}

# Re-derived by hand (rederive/findings.md, checked 2026-12-09 by disassembling each pair in both executables:
# same instruction, or the same instruction with only a frame or struct displacement moved). These win over the
# map, which called them CHANGED, NOT-FOUND or AMBIGUOUS, or placed them wrongly (0x42B7463, 0x42B7603).
REDERIVED = {
    0x42B6BE0: 0x43417A0, 0x42B77B1: 0x43423A3, 0x42B77B6: 0x43423A8,
    0x42B7040: 0x4341C20, 0x42B7045: 0x4341C25, 0x42B7049: 0x4341C2B, 0x42B7075: 0x4341C5E, 0x42B707C: 0x4341C65,
    0x42B7098: 0x4341C81, 0x42B7463: 0x434204F, 0x42B7468: 0x4342054, 0x42B7488: 0x4342076, 0x42B74D8: 0x43420C6,
    0x42B74ED: 0x43420DA, 0x42B75AB: 0x434218E, 0x42B7603: 0x43421E2, 0x42B7614: 0x43421F4, 0x42B773D: 0x4342322,
    0x42B7741: 0x4342326, 0x42B7787: 0x4342376, 0x42B77A5: 0x4342394, 0x42B7AF1: 0x43426F0, 0x42B7AF6: 0x43426F5,
    0x42B7C0B: 0x4342808, 0x42B7C17: 0x4342818, 0x42B7C77: 0x434287D, 0x42B7C7F: 0x4342885, 0x42B7CB9: 0x43428B7,
    0x42B71F0: 0x4341DD3,
    0x42E2150: 0x436C990, 0x42E2170: 0x436CAF0,
    # the rig eval FUN_14431DC40 -> 0x43A8840 keeps its length; every site below moves by the same 0x8AC00
    0x431DC40: 0x43A8840, 0x431DC77: 0x43A8877, 0x431DD7D: 0x43A897D, 0x431DE60: 0x43A8A60, 0x431DE6D: 0x43A8A6D,
    0x431DE72: 0x43A8A72, 0x431DE7C: 0x43A8A7C, 0x431DE7F: 0x43A8A7F, 0x431DE81: 0x43A8A81, 0x431DE88: 0x43A8A88,
    0x431DE94: 0x43A8A94, 0x431DEA0: 0x43A8AA0, 0x431DECA: 0x43A8ACA,
    0x3B91EE9: 0x3C1AFE9, 0x3AF92A7: 0x3B7E507,
    0x19B3FD5: 0x19EC7F5, 0x19B4059: 0x19EC879,
    0x5EA0C78: 0x5F66048, 0x60211F8: 0x60E7EE8, 0x55956B0: 0x564DB90,
    # the builder's two visibility bytes: cmp byte [rip+..],0 at 0x42B7068 / 0x4341C4A (reads ...E8 / ...984) and
    # cmp byte [rip+..],r13b|0 at 0x42B71BF / 0x4341DA2 (reads ...E9 / ...985)
    # (the map's bracket answer 0x5F6B989 for 0x5EA63E9 was 4 bytes off)
    0x5EA63E8: 0x5F6B984, 0x5EA63E9: 0x5F6B985,
}

# Not touched, whatever the map says: addresses nothing confirmed.  (lo, hi) inclusive ranges and single values.
DENY_RANGES = []
DENY_SINGLE = set()

# The scan of src/ for game-range literals that neither map file carried (map_scan.json, tools/build_diff.py map over
# scan_unseen.txt). Accepted: code IDENTICAL / RELOC-ONLY, data XREF-EXACT, and code CHANGED whose paired unit has the
# same length (every instruction at the same offset; the site's own bytes compared in diff_units output), placed at its
# offset in that unit. retarget.py applies these only in its SCAN_FILES.
def scan_entries():
    out = {}
    for e in _entries('map_scan.json'):
        old = int(e['rva'], 16)
        if e.get('new_rva') and _status_ok(e):
            out[old] = (int(e['new_rva'], 16), 'scan %s' % e['status'])
        elif e['status'] == 'CHANGED' and e['kind'] == 'code' and e.get('candidate') and e.get('old_unit') \
                and e['candidate']['length'] == e['old_unit']['length'] and e.get('placed_rva'):
            out[old] = (int(e['placed_rva'], 16), 'scan CHANGED same-length unit')
    for old, new in REDERIVED.items():
        out.pop(old, None)
    return out


def denied(rva):
    return rva in DENY_SINGLE or any(lo <= rva <= hi for lo, hi in DENY_RANGES)


def _status_ok(e):
    return (e['kind'] == 'code' and e['status'] in ('IDENTICAL', 'RELOC-ONLY')) or \
           (e['kind'] == 'data' and e['status'] == 'XREF-EXACT')


def _entries(name):
    p = HERE / name
    return json.loads(p.read_text()) if p.exists() else []


def _resolver():
    ans = {}
    for ln in (HERE / 'sig_resolve.txt').read_text().splitlines():
        m = re.match(r'^0x([0-9A-F]+)\s+(?:code|data)\s+0x([0-9A-F]+)\s+\(', ln)
        if m:
            ans[int(m.group(1), 16)] = int(m.group(2), 16)
    return ans


def _flagged():
    bad = set()
    for ln in (HERE / 'sig_check.txt').read_text().splitlines():
        m = re.match(r'^(?:WRONG|UNRESOLVED) 0x([0-9A-F]+)', ln)
        if m:
            bad.add(int(m.group(1), 16))
    return bad


def build():
    """(confirmed old->new for old != new, every old key seen, why[old] source text, left[old] reason)."""
    conf, why, left, seen = {}, {}, {}, set()
    for src in ('map_all.json', 'map_extra_raw.json'):
        for e in _entries(src):
            old = int(e['rva'], 16)
            seen.add(old)
            new = int(e['new_rva'], 16) if e.get('new_rva') else None
            if new is not None and _status_ok(e):
                conf.setdefault(old, new)
                why.setdefault(old, '%s %s' % (src.split('.')[0], e['status']))
            else:
                left.setdefault(old, '%s %s' % (src.split('.')[0], e['status']))
    res, flagged = _resolver(), _flagged()
    for old, new in res.items():
        seen.add(old)
        if old not in conf and old not in flagged:
            conf[old] = new
            why[old] = 'resolver'
            left.pop(old, None)
    for old, new in RESOLVER_OVERRIDES.items():
        seen.add(old)
        conf[old] = new
        why[old] = 'resolver (explicit)'
        left.pop(old, None)
    for old, new in REDERIVED.items():
        seen.add(old)
        conf[old] = new
        why[old] = 'rederived'
        left.pop(old, None)
    for old in list(conf):
        if denied(old):
            left[old] = 'deny list (map/resolver said 0x%X)' % conf.pop(old)
            why.pop(old, None)
    for old in seen:
        if denied(old) and old not in left:
            left[old] = 'deny list'
    conf = {o: n for o, n in conf.items() if o != n}
    return conf, seen, why, left


if __name__ == '__main__':
    conf, seen, why, left = build()
    out = [{'old': '0x%X' % o, 'new': '0x%X' % n, 'by': why[o]} for o, n in sorted(conf.items())]
    (HERE / 'confirmed_map.json').write_text(json.dumps(out, indent=1))
    print('confirmed (moved):', len(conf), ' left:', len(left), ' seen:', len(seen))
    import collections
    print(collections.Counter(why.values()))
    print('min confirmed key: 0x%X' % min(conf))
