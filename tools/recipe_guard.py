#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Checks that each built-in recipe's game_addrs.txt writes down only what is its own.

  python tools/recipe_guard.py [GAME ...] [--hub <program folder>]
  python tools/recipe_guard.py --help

A game's SDK addresses (the Nintendo SDK functions the runtime replaces, and OSExceptionTable)
are found by every build itself: tools/game_addrs.py finder_fill runs tools/sdk_find.py on the
release's own main.dol against the SDK masters (recipes/sdk_masters/*.txt, one game per SDK
build). So a recipe writes an SDK address down only when that search can't be trusted with it,
and the SDK addresses of a master's own game live in its master, once per SDK build.

For each built-in GameCube/Wii recipe (or the GAMEs named) and each of its releases whose
files are here (main.dol and the analysis' functions.json), this finds what the build's search
fills in, as the build does (game_addrs.finder_fill, with the recipe's other lines), and reports:

  LEAVE OUT  a recipe line the search gives the same address for in every release of the
             recipe (all of them here): the search makes it anyway, so it goes (error)
  WRONG      an SDK name the recipe leaves out whose filled address isn't the expected one:
             the address in the game's own master, mapped to its other releases like a
             game_addrs.txt line (tools/region_map.py: a counterpart with the same code) (error)
  LOST       such a name the search doesn't fill in a release (error)
  MASTER     a name the recipe and its game's master both list, with different addresses (error)
  differs    a recipe line the search gives another address for: the recipe wins (kept)
  kept       a recipe line with a release whose files aren't here: it can't be checked, kept

Exit status 1 on an error. Each game runs in a process of its own (RECOMP_GAME selects it).
--hub: a program folder laid out like the hub (games/<Folder>/game/<ID>, games/<Folder>/build),
e.g. build/dev-hub/out (tools: the toolbox's build/dev_hub.ps1); without it the checkout's
game/<ID>/ and out/<ID>/.
"""
import os
import subprocess
import sys

TOOLS = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, TOOLS)


def is_sdk(name, kind):
    """The names the build's own SDK search looks for (sdk_find.sdk_names)."""
    from sdk_find import SDK_PREFIXES
    return (kind == 'func' and name.startswith(SDK_PREFIXES)) or name == 'OSExceptionTable'


def check_one():
    """The checks for the game RECOMP_GAME selects; returns the number of errors."""
    import game_addrs
    import region_map
    import sdk_find
    from game_config import GAME
    from regions import REFERENCE, REGIONS, Executable

    rows = game_addrs.read_list()                        # the recipe's lines (reference release)
    inc = game_addrs.load_inc()                          # every release's column
    cols = {name: c for name, _, c in inc}
    kinds = {name: kind for name, kind, _ in inc}
    listed = [name for name, kind, _, _ in rows if is_sdk(name, kind)]
    # (the disc's other programs find their SDK functions by themselves: exec_column)
    releases = [r for r in REGIONS if not isinstance(r, Executable)]
    present = [r for r in releases if r.data_dir() and os.path.exists(r.dol()) and os.path.exists(r.out('functions.json'))]
    missing = [r.game_id for r in releases if r not in present]
    master = next((m for m in sdk_find.load_masters() if m['label'] == GAME), None)
    errors = 0
    print(f'{GAME}: releases here {", ".join(r.game_id for r in present) or "none"}'
          + (f'; not here {", ".join(missing)}' if missing else '')
          + (f'; master {os.path.basename(master["path"])}' if master else '; no master'))
    # (no files needed: the recipe and its game's master must agree where both list a name)
    if master:
        for name, (kind, addr) in master['addrs'].items():
            if name in cols and cols[name].get(REFERENCE.game_id, 0) not in (0, addr):
                print(f'  MASTER     {name}: recipe {cols[name][REFERENCE.game_id]:08X}, master {addr:08X}')
                errors += 1
    if not present:
        return errors

    def column(r, without=None):
        """Release r's column as the build sees it (listed names, one left out if asked)."""
        return {n: c.get(r.game_id, 0) for n, c in cols.items() if n != without}

    # the recipe's SDK lines: does the search give the same address in every release?
    for name in listed:
        same = []
        for r in present:
            f = game_addrs.finder_fill(r, column(r, without=name)).get(name)
            want = cols[name].get(r.game_id, 0)
            same.append(f == want)
            if f and f != want:
                print(f'  differs    {name}: {r.game_id} search {f:08X}, recipe {want:08X} (the recipe wins)')
        if all(same) and not missing:
            print(f'  LEAVE OUT  {name}: the search finds {cols[name][REFERENCE.game_id]:08X} itself'
                  + (f' (and the same in {", ".join(r.game_id for r in present[1:])})' if len(present) > 1 else ''))
            errors += 1
        elif all(same):
            print(f'  kept       {name}: same in the releases here, but {", ".join(missing)} can\'t be checked')

    # the SDK names the recipe leaves to the search: the game's own master says what they are
    if master:
        left = [(n, k, a) for n, (k, a) in master['addrs'].items() if n not in cols]
        for r in present:
            if r is REFERENCE:
                want = {n: a for n, _, a in left}
            else:   # (mapped as game_addrs.py maps a recipe line to another release)
                want, err = game_addrs.map_region(region_map.load(r), [(n, k, a, '') for n, k, a in left])
                for e in err:
                    print(f'  WRONG      {r.game_id} {e}')
                    errors += 1
            fill = game_addrs.finder_fill(r, column(r))
            for name, _, _ in left:
                if want.get(name) is None:
                    continue
                if name not in fill:
                    print(f'  LOST       {name}: {r.game_id} not filled in by the search (expected {want[name]:08X})')
                    errors += 1
                elif fill[name] != want[name]:
                    print(f'  WRONG      {name}: {r.game_id} search {fill[name]:08X}, expected {want[name]:08X}')
                    errors += 1
        print(f'  {len(left)} SDK names left to the search, {len(listed)} written down')
    return errors


def main():
    args = sys.argv[1:]
    if '-h' in args or '--help' in args:
        print(__doc__)
        return 0
    if args[:1] == ['--one']:   # (the child process: RECOMP_GAME is set)
        return 1 if check_one() else 0
    hub = None
    if '--hub' in args:
        i = args.index('--hub')
        hub = os.path.abspath(args[i + 1])
        del args[i:i + 2]
    import json
    from recipes import is_local, recipe_dirs
    games = []
    for game, d in sorted(recipe_dirs().items()):
        cfg = json.load(open(os.path.join(d, 'recipe.json'), encoding='utf-8'))
        if is_local(game) or cfg.get('core') != 'core_gc_wii' or (args and game not in args):
            continue
        games.append((game, cfg))
    failed = []
    for game, cfg in games:
        env = dict(os.environ, RECOMP_GAME=game)
        if hub:   # (the hub's layout: games/<app_name without "Recomp">/)
            app = cfg.get('app_name', '')
            folder = os.path.join(hub, 'games', app[:-len('Recomp')] if app.endswith('Recomp') else app)
            env.update(RECOMP_HUB_GAMES=os.path.join(hub, 'games'), RECOMP_WORK=os.path.join(folder, 'build'))
        if subprocess.call([sys.executable, os.path.abspath(__file__), '--one'], env=env) != 0:
            failed.append(game)
    print(f'recipe guard: {"errors in " + ", ".join(failed) if failed else "all recipes write down only their own"}')
    return 1 if failed else 0


if __name__ == '__main__':
    sys.exit(main())
