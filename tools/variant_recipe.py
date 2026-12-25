#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""What a supported game's recipe knows, carried over to the experimental recipe of another
revision of its disc (a "variant", runtime/install/local_games.h).

  python tools/variant_recipe.py <install> <experimental recipe folder>
  python tools/variant_recipe.py --help

tools/new_game.py --local runs this after making the variant's recipe (its install's
recomparch_release.txt names the variant: R8PEV1 on an R8PE01 disc). The supported recipe
(the one with the release R8PE01) was made for another revision of the same disc: much of its
code is the same, often at other addresses. This finds where, without the supported disc:

  1. the supported release's code layout, shipped in its recipe (layout_<game id>.txt, made
     from the supported disc by tools/layout_report.py --for-recipe: addresses, sizes and
     checksums of the functions its addresses are in and a few around them, no code), and the
     whole layout worked out from the player's disc. A recipe without addresses of its own has
     no layout: every build finds the SDK's functions by itself, so nothing needs carrying;
  2. tools/layout_compare.py pairs the functions of the two (same size and checksum);
  3. each address in the supported recipe's game_addrs (the column of that release in
     game_addrs.inc) moves with its function: a function or code address inside a paired
     function, a data address in a section that kept its place and size. The ones the
     experimental recipe's own search didn't find are added to its game_addrs.txt, marked
     where they came from; the search's own stay (it compared the code itself);
  4. the game's controls (motion profile, button names, controller) and GameBanana page go
     into its recipe.json.

What it did goes to variant.txt in the recipe folder (crash reports carry it). Addresses that
couldn't be placed (their function changed) are listed there and left out: the runtime does
without them as for any experimental game.
"""
import json
import os
import re
import sys

if __name__ == '__main__' and ('-h' in sys.argv or '--help' in sys.argv):
    print(__doc__)
    sys.exit(0)
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import layout_compare                                   # noqa: E402
import layout_report                                    # noqa: E402
from recipes import recipe_dirs                         # noqa: E402

# recipe.json fields of the supported game that are the variant's too (the same game)
SAME_GAME = ('motion_profile', 'input_actions', 'controller', 'gamebanana_id', 'title', 'app_title')


def marker(data):
    """(variant ID, the disc's own game ID, revision), or None for an install that isn't a variant."""
    path = os.path.join(data, 'recomparch_release.txt')
    if not os.path.exists(path):
        return None
    vid = open(path, encoding='utf-8', errors='replace').readline().strip()
    boot = open(os.path.join(data, 'sys', 'boot.bin'), 'rb').read(8)
    gid = boot[:6].decode('ascii', 'replace')
    if len(vid) != 6 or vid[:4] != gid[:4] or vid[4] != 'V':
        return None
    return vid, gid, boot[7]


def base_recipe(gid):
    """(folder, recipe.json, release entry) of the supported recipe with release gid, or None."""
    for _, d in recipe_dirs().items():
        try:
            cfg = json.load(open(os.path.join(d, 'recipe.json'), encoding='utf-8'))
        except (OSError, ValueError):
            continue
        if cfg.get('experimental'):
            continue
        for r in cfg.get('releases', []):
            if r.get('game_id') == gid:
                return d, cfg, r
    return None


def base_addresses(rdir, cfg, gid):
    """[(name, kind, address)] of release gid: its column of game_addrs.inc (every release),
    else game_addrs.txt when it is the reference release (the first)."""
    inc = os.path.join(rdir, 'game_addrs.inc')
    if os.path.exists(inc):
        text = open(inc, encoding='utf-8').read()
        head = re.search(r'//\s*name,\s*kind,\s*([^\n]+)', text)
        ids = [x.strip() for x in head.group(1).split(',')] if head else []
        if gid in ids:
            col = ids.index(gid)
            out = []
            for m in re.finditer(r'GAME_ADDR\((\w+),\s*(\w+)((?:,\s*0x[0-9A-Fa-f]+)+)\)', text):
                vals = [int(x, 16) for x in m.group(3).replace(',', ' ').split()]
                if col < len(vals) and vals[col]:
                    out.append((m.group(1), m.group(2).lower(), vals[col]))
            return out
    if cfg['releases'][0].get('game_id') == gid:
        return layout_compare.read_addrs(os.path.join(rdir, 'game_addrs.txt'))
    return []


def found_names(text):
    """The names game_addrs.txt already gives an address (not commented out, not ????????)."""
    names = set()
    for line in text.splitlines():
        parts = line.split('#', 1)[0].split()
        if len(parts) >= 3 and not parts[2].startswith('?'):
            names.add(parts[0])
    return names


def carry_over(data, rdir):
    """Does it for the install data and its experimental recipe folder rdir; returns the
    recipe.json fields to add (empty when the install isn't a variant)."""
    m = marker(data)
    if not m:
        return {}
    vid, gid, revision = m
    base = base_recipe(gid)
    report = [f'# {vid}: revision {revision} of {gid}, another version of a disc with a recipe '
              f'(tools/variant_recipe.py)']
    if not base:
        report.append(f'no recipe has {gid}: nothing to carry over')
        write_report(rdir, report)
        return {}
    bdir, bcfg, brel = base
    report.append(f'supported recipe: {os.path.basename(bdir)} ({bcfg.get("title")}, {gid} {brel.get("name")})')
    extra = {k: bcfg[k] for k in SAME_GAME if bcfg.get(k)}
    if extra.get('title'):
        extra['title'] = f'{extra["title"]} (revision {revision})'
    report.append('from its recipe.json: ' + (', '.join(sorted(extra)) or 'nothing'))

    # the two layouts: the supported disc's (shipped) and the player's
    ref = os.path.join(bdir, f'layout_{gid.lower()}.txt')
    if not layout_report.own_addresses(bdir, gid):
        report.append('its recipe has no addresses of its own: nothing to carry over (every build finds the '
                      'SDK functions by itself)')
        write_report(rdir, report)
        return extra
    if not os.path.exists(ref):
        report.append(f'no layout of {gid} in its recipe ({os.path.basename(ref)}): no addresses carried over')
        write_report(rdir, report)
        return extra
    specs = ([brel['module']] if brel.get('module') else []) + list(brel.get('modules', []))
    theirs_lines = layout_report.header_lines() + layout_report.disc_layout(data, f'{vid} (this disc)', specs)
    with open(os.path.join(rdir, 'layout.txt'), 'w', encoding='utf-8', newline='\n') as fp:
        fp.write('\n'.join(theirs_lines) + '\n')
    ours = layout_compare.parse(ref, gid)
    theirs = layout_compare.parse_lines(theirs_lines, 'this disc')
    a, b = ours['functions'].get('sys/main.dol', []), theirs['functions'].get('sys/main.dol', [])
    pairs = layout_compare.pair(a, b)
    moved = sum(1 for i, j in pairs if a[i][0] != b[j][0])
    report.append(f'main.dol: {len(pairs)} of the {len(a)} functions its layout lists found again ({moved} moved); '
                  f'this disc has {len(b)}')
    for f in sorted(set(ours['files']) | set(theirs['files'])):
        fo, ft = ours['files'].get(f), theirs['files'].get(f)
        report.append(f'{f}: ' + ('same' if fo and ft and fo['sha1'] == ft['sha1'] else 'different' if fo and ft
                                  else 'only in the supported disc' if fo else 'only on this disc'))

    # its addresses where they are on this disc, added where the search found none
    path = os.path.join(rdir, 'game_addrs.txt')
    text = open(path, encoding='utf-8').read() if os.path.exists(path) else ''
    have = found_names(text)
    added, kept, lost = [], [], []
    for name, kind, addr, new, note in layout_compare.translate(base_addresses(bdir, bcfg, gid), ours, theirs, pairs):
        if name in have:
            kept.append(name)
        elif new is None or note:
            lost.append(f'{name} {kind} {addr:08X}: {note or "not found"}')
        else:
            added.append(f'{name:24} {kind} {new:08X}   from {gid} {addr:08X} (the same code here: '
                         f'tools/variant_recipe.py)')
    if added:
        # (a commented-out "????????" line of the same name gives way)
        names = {ln.split()[0] for ln in added}
        lines = [ln for ln in text.splitlines()
                 if not (ln.startswith('#') and '????????' in ln and ln[1:].split()[:1] and ln[1:].split()[0] in names)]
        text = '\n'.join(lines).rstrip('\n') + '\n\n# ---------------------------------------------------------------- ' \
            f'from the supported recipe ({gid})\n' + '\n'.join(added) + '\n'
        with open(path, 'w', encoding='utf-8', newline='\n') as fp:
            fp.write(text)
    report.append(f'game addresses: {len(added)} carried over, {len(kept)} found by the search already, '
                  f'{len(lost)} not placed')
    report += ['  added: ' + ln for ln in added] + ['  not placed: ' + ln for ln in lost]
    write_report(rdir, report)
    print(f'variant_recipe: {vid}: {len(added)} addresses carried over from {gid}, {len(lost)} not placed '
          f'({len(pairs)} of {len(a)} functions found again)')
    return extra


def write_report(rdir, lines):
    with open(os.path.join(rdir, 'variant.txt'), 'w', encoding='utf-8', newline='\n') as fp:
        fp.write('\n'.join(lines) + '\n')


def main():
    if len(sys.argv) != 3:
        sys.exit(__doc__)
    extra = carry_over(os.path.abspath(sys.argv[1]), os.path.abspath(sys.argv[2]))
    print(json.dumps(extra, indent=2, ensure_ascii=False))
    return 0


if __name__ == '__main__':
    sys.exit(main())
