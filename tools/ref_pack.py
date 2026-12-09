#!/usr/bin/env python3
"""Writes the reference pack, tools/data/sdk_refs.json: what tools/sdk_find.py needs of every
SDK master (recipes/sdk_masters/*.txt, one game per SDK build with its SDK addresses) to find
the SDK functions in a new game, without the games themselves.

  python tools/ref_pack.py            analyses each master's release (installed in
                                      game/<ID>/) and writes the pack
  python tools/ref_pack.py --check    also checks that the pack finds, for each game, what
                                      the games themselves find (each game left out of its
                                      own references, as for a new game)
  python tools/ref_pack.py --help     shows this text

An experimental game's recipe is made on a player's PC (tools/new_game.py --local) by
comparing it with the games that already have a recipe. Before the pack those had to be
installed and built on that PC; a player with none of them got almost no SDK addresses and a
game that crashed at once. The pack holds, per game, only: the place in the function list,
size and signature name of the functions around each SDK function the recipe names, a hash
of their instructions with what differs between games masked out (sdk_find.code_hash: the
same idea as Dolphin's signature database), the functions that read the exception table, r13,
and the recipe's SDK addresses. No code of any game is in it.

Each reference release is analysed afresh (tools/analyze.py + tools/sigdb.py with
tools/data/totaldb.dsy, the disc's symbol table if its recipe names one), into
out/refpack/<ID>/, as tools/new_game.py analyses a new game: both sides match the same way.
Run it again after a master is added or changed.
"""
import json
import os
import subprocess
import sys

TOOLS = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, TOOLS)
from recipes import ROOT, all_games, load_recipe   # noqa: E402
import sdk_find   # noqa: E402

DSY = os.path.join(TOOLS, 'data', 'totaldb.dsy')


def analyse(gid, sel):
    """(main.dol, functions.json) of an installed reference release, analysed into
    out/refpack/<ID>/ (again only when main.dol is newer); None if it isn't installed."""
    data = os.path.join(ROOT, 'game', gid)
    dol = os.path.join(data, 'sys', 'main.dol')
    if not os.path.exists(dol):
        return None
    out = os.path.join(ROOT, 'out', 'refpack', gid)
    os.makedirs(out, exist_ok=True)
    funcs = os.path.join(out, 'functions.json')
    if not os.path.exists(funcs) or os.path.getmtime(funcs) < os.path.getmtime(dol):
        sel_path = os.path.join(data, *sel.split('/')) if sel else '-'
        subprocess.check_call([sys.executable, os.path.join(TOOLS, 'analyze.py'), dol, sel_path, funcs], cwd=ROOT)
        subprocess.check_call([sys.executable, os.path.join(TOOLS, 'sigdb.py'), dol, funcs, DSY], cwd=ROOT)
    return dol, funcs


def check(games, pack):
    """For each game: its SDK addresses found with the pack only (itself left out) against
    the same found with the games read from their main.dol. Prints the differences; True
    when there are none."""
    ok = True
    sdk_find.load_pack = lambda: pack   # (the pack just made, not the file's)
    for game, (dol, funcs, cfg) in games.items():
        tgt = sdk_find.Game(game, dol, funcs)
        console = cfg.get('console', 'wii')
        by_pack = sdk_find.find_all(tgt, sdk_find.load_references([game], pack=True, local=False), console)
        local = [(g, sdk_find.Game(g, d, f), c['master']['addrs'])
                 for g, (d, f, c) in games.items() if g != game]
        by_games = sdk_find.find_all(tgt, local, console)
        diff = [(a, b) for a, b in zip(by_pack, by_games) if a[:3] != b[:3] or a[4] != b[4]]
        if len(by_pack) != len(by_games):
            diff.append((f'{len(by_pack)} names', f'{len(by_games)} names'))
        print(f'{game}: {"same as the games" if not diff else f"{len(diff)} differences"}')
        for a, b in diff:
            print(f'    pack:  {a}\n    games: {b}')
        ok &= not diff
    return ok


def main():
    if '-h' in sys.argv or '--help' in sys.argv:
        print(__doc__)
        return 0
    # one entry per SDK master (recipes/sdk_masters/*.txt), from the release its "@from" names
    games = {}
    for m in sdk_find.load_masters():
        game, gid = m['label'], m['game_id']
        cfg = load_recipe(game) if game in all_games() else {}
        found = analyse(gid, cfg.get('symbol_file'))
        if not found:
            print(f'{game}: {gid} is not installed in game/{gid}/: left out of the pack')
            continue
        games[game] = (*found, {'console': m['console'], 'master': m})
    entries = {}
    for game, (dol, funcs, cfg) in games.items():
        ref = sdk_find.Game(game, dol, funcs)
        m = cfg['master']
        entries[game] = sdk_find.pack_entry(ref, m['addrs'])
        entries[game]['game_id'] = m['game_id']
        entries[game]['build'] = m['build']
        print(f'{game}: {len(entries[game]["funcs"])} functions kept of {ref.count} ({m["build"]})')
    pack = {'_comment': 'Reference pack for tools/sdk_find.py, made by tools/ref_pack.py from the SDK masters '
                        '(recipes/sdk_masters: function places, sizes, signature names and hashes of normalized '
                        'code; no game code).',
            'games': entries}
    with open(sdk_find.PACK, 'w', encoding='utf-8', newline='\n') as f:
        json.dump(pack, f, indent=1, sort_keys=True)
        f.write('\n')
    print(f'wrote {os.path.relpath(sdk_find.PACK, ROOT)} ({len(entries)} games)')
    if '--check' in sys.argv:
        return 0 if check(games, entries) else 1
    return 0


if __name__ == '__main__':
    sys.exit(main())
