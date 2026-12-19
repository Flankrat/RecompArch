# SPDX-License-Identifier: GPL-3.0-or-later
"""The game this checkout builds, and where its per-game files are.

  RECOMP_GAME=<game> python tools/game_config.py    prints the game, its folder and releases

The game is picked by the RECOMP_GAME environment variable (the recipe folder name, e.g.
blackknight); there is no default. The exe itself contains every game with a recipe and
picks one at run time from the installed disc. A game's files live in its recipe folder,
recipes/<console>/<name>/ (tools/recipes.py finds them):
  recipe.json       names, console, core, releases, disc symbol file (read here and by CMake)
  game_addrs.txt    the game addresses (tools/game_addrs.py writes game_addrs.inc next to it)
  sdk_names.txt     SDK function names recorded from Dolphin's signature database
  hooks.json        recompiler probes and instruction patches (tools/recomp.py)
  files_<id>.inc    installed-file manifests (tools/gen_file_manifest.py)
"""
import json
import os
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from recipes import ROOT, all_games, display_path, recipe_dir   # noqa: E402  (recipe discovery, no side effects)


# There is no default game: the scripts that work on one game need RECOMP_GAME.
# (tools/build_generated.py without it runs itself once per game.)
if __name__ == '__main__' and len(sys.argv) > 1 and sys.argv[1] in ('-h', '--help'):
    print(__doc__)
    sys.exit(0)
GAME = os.environ.get('RECOMP_GAME', '')
if not GAME:
    sys.exit('set RECOMP_GAME to the game to work on (a recipe folder name): ' + ', '.join(all_games()))
GAME_DIR = recipe_dir(GAME)
if GAME_DIR is None:
    sys.exit(f'RECOMP_GAME={GAME}: no recipes/<console>/{GAME}/recipe.json (games: {", ".join(all_games())})')
_json_path = os.path.join(GAME_DIR, 'recipe.json')
with open(_json_path, encoding='utf-8') as fp:
    CONFIG = json.load(fp)


def game_file(*name):
    """Path of a file in the selected game's folder."""
    return os.path.join(GAME_DIR, *name)


def load_hooks():
    """(probes, patches) for tools/recomp.py from hooks.json; empty if the game has none.

    probes:  {game address name: (slot, register)}
    patches: {game address name: C++ statement}
    """
    path = game_file('hooks.json')
    if not os.path.exists(path):
        return {}, {}
    with open(path, encoding='utf-8') as fp:
        data = json.load(fp)
    probes = {name: tuple(v) for name, v in data.get('probes', {}).items()}
    return probes, data.get('patches', {})


def load_stack_jumps():
    """hooks.json "stack_jumps": game address names of "blr" instructions that start a task on
    a new stack (the stack pointer and LR were just loaded with the task's): tools/recomp.py
    calls the runtime's GameStackJump there instead of returning (runtime/kernel/threads.cpp).
    Empty if the game has none."""
    path = game_file('hooks.json')
    if not os.path.exists(path):
        return []
    with open(path, encoding='utf-8') as fp:
        return list(json.load(fp).get('stack_jumps', []))


if __name__ == '__main__':
    print(f'game: {GAME} ({CONFIG["title"]}, {CONFIG.get("console", "?")}, {CONFIG.get("core", "?")})')
    print(f'folder: {display_path(GAME_DIR)}')
    for r in CONFIG['releases']:
        print(f'  {r["game_id"]}  {r["name"]}')
