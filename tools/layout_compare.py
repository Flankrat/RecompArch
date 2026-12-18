#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Compares two code layouts (tools/layout_report.py): what moved where, and what changed,
between the supported version of a game and another one a player has.

  python tools/layout_compare.py OURS.txt THEIRS.txt [--addrs recipes/.../game_addrs.txt]
      [--game-id R8PE01] [--details]
  python tools/layout_compare.py --help

OURS: made from the supported disc (RECOMP_GAME=<game> python tools/layout_report.py <ID>
--out ours.txt); THEIRS: the layout.txt from a player's report (Sentry attachment, or the
report folder). When a file holds several releases, --game-id picks one (default: the first).

For main.dol and each module, functions are paired by size and checksum (the same function,
wherever it is now): first those whose size and checksum occur once on each side, then, in
the gaps between two pairs, those that line up in order. It prints:
  - the files: same or different (SHA-1), and the disc revision of each side;
  - how many functions are the same, moved, changed or only on one side;
  - the moves as runs: "ours 80004000-8012a3f0 -> theirs +0x20" (a run of functions that all
    moved by the same amount), which is what the recipe's addresses need;
  - --details: every function only on one side (changed, new or gone);
  - --addrs: the recipe's game_addrs.txt translated to the other version (func and code
    addresses inside a paired function move with it; data addresses follow the section they
    are in, which is only right if that section kept its layout: those are marked "check").

The reports hold no code (layout_report.py), so neither does anything printed here.
"""
import argparse
import bisect
import sys

FORMAT = 1


def parse(path, game_id=None):
    """{'disc': {...}, 'files': {path: {...}}, 'dol': {...}, 'dol_sections': [...],
    'functions': {file: [(start, size, sum)]}} for one release of a layout report."""
    return parse_lines(open(path, encoding='utf-8', errors='replace'), path, game_id)


def parse_lines(lines, where='the layout', game_id=None):
    """parse() of the report's lines (an iterable of strings)."""
    rel = {'disc': {}, 'files': {}, 'dol': {}, 'dol_sections': [], 'functions': {}, 'unpacked': {}}
    current, cur_file, chosen, fmt = None, None, None, None
    for line in lines:
        line = line.strip()
        if not line or line.startswith('#'):
            continue
        kind, *rest = line.split()
        kv = dict(p.split('=', 1) for p in rest if '=' in p)
        if kind == 'layout':
            fmt = int(kv.get('format', 0))
            continue
        if kind == 'disc':
            if chosen is not None:
                break   # the next release: only one is compared
            if game_id and kv['id'] != game_id:
                current = None
                continue
            chosen = kv['id']
            current = rel
            rel['disc'] = kv
            continue
        if current is None:
            continue
        if kind in ('file', 'unpacked'):
            rel['files' if kind == 'file' else 'unpacked'][kv['path']] = kv
        elif kind == 'dol':
            rel['dol'] = kv
        elif kind == 'dol_section':
            rel['dol_sections'].append(kv)
        elif kind == 'functions':
            cur_file = kv['of']
            rel['functions'][cur_file] = []
        elif kind == 'function' and cur_file:
            at = kv['at']
            start = int(at[1:], 16) if at.startswith('+') else int(at, 16)
            rel['functions'][cur_file].append((start, int(kv['size'], 16), kv['sum']))
    if fmt != FORMAT:
        raise ValueError(f'{where}: layout format {fmt}, this compares format {FORMAT}')
    if chosen is None:
        raise ValueError(f'{where}: no release{" " + game_id if game_id else ""} in it')
    return rel


def pair(ours, theirs):
    """Pairs of (our index, their index) for the same function on both sides."""
    def key(f):
        return (f[1], f[2])
    count_o, count_t = {}, {}
    for f in ours:
        count_o[key(f)] = count_o.get(key(f), 0) + 1
    for f in theirs:
        count_t[key(f)] = count_t.get(key(f), 0) + 1
    where_t = {key(f): j for j, f in enumerate(theirs) if count_t[key(f)] == 1}
    # 1. unique on both sides, kept only while they go up in order on both (a function that
    #    moved far out of order is left to step 2's checks rather than breaking every run)
    pairs = [(i, where_t[key(f)]) for i, f in enumerate(ours) if count_o[key(f)] == 1 and key(f) in where_t]
    pairs = longest_increasing(pairs)
    # 2. between two pairs: the functions in the same order on both sides with the same key
    #    (repeated small functions: stubs, getters)
    more = []
    bounds = [(-1, -1)] + pairs + [(len(ours), len(theirs))]
    for (i0, j0), (i1, j1) in zip(bounds, bounds[1:]):
        j = j0 + 1
        for i in range(i0 + 1, i1):
            k = j
            while k < j1 and key(theirs[k]) != key(ours[i]):
                k += 1
            if k < j1:
                more.append((i, k))
                j = k + 1
    return sorted(pairs + more)


def longest_increasing(pairs):
    """The longest chain of pairs whose second index goes up too (patience sorting)."""
    tails, tail_js, prev = [], [], [None] * len(pairs)
    for n, (_, j) in enumerate(pairs):
        p = bisect.bisect_left(tail_js, j)
        if p == len(tails):
            tails.append(n)
            tail_js.append(j)
        else:
            tails[p], tail_js[p] = n, j
        prev[n] = tails[p - 1] if p else None
    out, n = [], tails[-1] if tails else None
    while n is not None:
        out.append(pairs[n])
        n = prev[n]
    return out[::-1]


def runs(ours, theirs, pairs):
    """Runs of consecutive pairs that moved by the same amount: (our start, our end, delta)."""
    out = []
    for i, j in pairs:
        start, size = ours[i][0], ours[i][1]
        d = theirs[j][0] - start
        if out and out[-1][2] == d:
            out[-1][1] = start + size
        else:
            out.append([start, start + size, d])
    return out


def fmt_addr(a, relative):
    return f'+{a:x}' if relative else f'{a:08x}'


def compare_file(name, ours, theirs, relative, details):
    pairs = pair(ours, theirs)
    paired_o, paired_t = {i for i, _ in pairs}, {j for _, j in pairs}
    moved = sum(1 for i, j in pairs if theirs[j][0] != ours[i][0])
    print(f'\n{name}: ours {len(ours)} functions, theirs {len(theirs)}')
    print(f'  paired {len(pairs)} ({len(pairs) - moved} at the same place, {moved} moved); '
          f'{len(ours) - len(paired_o)} of ours and {len(theirs) - len(paired_t)} of theirs unpaired '
          f'(changed, new or gone)')
    print('  moves (ours -> theirs):')
    for s, e, d in runs(ours, theirs, pairs):
        sign = '+' if d >= 0 else '-'
        print(f'    {fmt_addr(s, relative)}-{fmt_addr(e, relative)}  {sign}0x{abs(d):x}')
    if details:
        print('  only ours (changed or gone):')
        for i, f in enumerate(ours):
            if i not in paired_o:
                print(f'    {fmt_addr(f[0], relative)} size {f[1]:x}')
        print('  only theirs (changed or new):')
        for j, f in enumerate(theirs):
            if j not in paired_t:
                print(f'    {fmt_addr(f[0], relative)} size {f[1]:x}')
    return pairs


def translate(entries, ours_rel, theirs_rel, dol_pairs):
    """entries [(name, kind, address)] of our version (main.dol addresses) at their version's
    addresses: [(name, kind, address, new or None, note)]; note "" when sure (func/code inside
    a function that was paired; data in a section that kept its address and size)."""
    ours, theirs = ours_rel['functions'].get('sys/main.dol', []), theirs_rel['functions'].get('sys/main.dol', [])
    starts = [f[0] for f in ours]
    by_ours = dict(dol_pairs)
    secs_o = {s['name']: s for s in ours_rel['dol_sections']}
    secs_t = {s['name']: s for s in theirs_rel['dol_sections']}
    out = []
    for name, kind, addr in entries:
        new, note = None, ''
        if kind in ('func', 'code'):
            i = bisect.bisect_right(starts, addr) - 1
            if i >= 0 and addr < ours[i][0] + ours[i][1]:
                if i in by_ours:
                    new = theirs[by_ours[i]][0] + (addr - ours[i][0])
                else:
                    note = 'its function changed: find it by hand'
            else:
                note = 'not inside a function the analysis found'
        else:
            for sname, s in secs_o.items():
                lo = int(s['addr'], 16)
                if lo <= addr < lo + int(s['size'], 16) and sname in secs_t:
                    t = secs_t[sname]
                    new = int(t['addr'], 16) + (addr - lo)
                    if t['size'] != s['size'] or t['addr'] != s['addr']:
                        note = 'check (same offset in its section, which ' + \
                               ('changed size' if t['size'] != s['size'] else 'moved') + ')'
            if new is None and not note:
                note = 'in no section (.bss or memory the game allocates): find it by hand'
        out.append((name, kind, addr, new, note))
    return out


def read_addrs(path):
    """game_addrs.txt's entries: [(name, kind, address)] (the recipe's reference release)."""
    out = []
    for line in open(path, encoding='utf-8'):
        parts = line.split('#', 1)[0].split()
        if len(parts) >= 3 and not parts[2].startswith('?'):
            out.append((parts[0], parts[1], int(parts[2], 16)))
    return out


def translate_addrs(path, ours_rel, theirs_rel, dol_pairs):
    """Prints game_addrs.txt with the other version's address (main.dol addresses only)."""
    print(f'\n{path} for the other version:')
    for name, kind, addr, new, note in translate(read_addrs(path), ours_rel, theirs_rel, dol_pairs):
        print(f'  {name:32} {kind:5} {addr:08x} -> ' + (f'{new:08x}' if new is not None else '?       ') +
              (f'   ({note})' if note else ''))


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('ours', help='layout of the supported version')
    ap.add_argument('theirs', help="layout from the player's report")
    ap.add_argument('--game-id', help='the release to compare when a file holds several')
    ap.add_argument('--addrs', help="the recipe's game_addrs.txt, to translate")
    ap.add_argument('--details', action='store_true', help='list every unpaired function')
    a = ap.parse_args()
    try:
        o, t = parse(a.ours, a.game_id), parse(a.theirs, a.game_id)
    except ValueError as e:
        sys.exit(str(e))
    print(f'ours:   {o["disc"].get("id")} revision {o["disc"].get("revision")}')
    print(f'theirs: {t["disc"].get("id")} revision {t["disc"].get("revision")}')
    for path in sorted(set(o['files']) | set(t['files'])):
        fo, ft = o['files'].get(path), t['files'].get(path)
        state = 'only ours' if not ft else 'only theirs' if not fo else \
            'same' if fo['sha1'] == ft['sha1'] else f'different (size {fo["size"]} -> {ft["size"]})'
        print(f'  {path}: {state}')
    dol_pairs = []
    for name in sorted(set(o['functions']) & set(t['functions'])):
        pairs = compare_file(name, o['functions'][name], t['functions'][name], name != 'sys/main.dol', a.details)
        if name == 'sys/main.dol':
            dol_pairs = pairs
    if a.addrs:
        translate_addrs(a.addrs, o, t, dol_pairs)
    return 0


if __name__ == '__main__':
    sys.exit(main())
