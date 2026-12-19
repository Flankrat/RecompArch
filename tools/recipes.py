# SPDX-License-Identifier: GPL-3.0-or-later
"""Finds the game recipes: recipes/<console>/<game>/recipe.json, and the experimental games'
recipes made on a player's PC, games/<folder>/recipe/recipe.json (local_recipe_dirs).

  python tools/recipes.py          lists every recipe (game, console, core, folder)
  python tools/recipes.py --help   shows this text

A recipe is one game's folder: its recipe.json (names, console, core, releases) and the
per-game files next to it (game_addrs.txt, sdk_names.txt, hooks.json, ...). The folder name
is the game's short name (e.g. blackknight). It is used for RECOMP_GAME / RECOMP_GAMES,
generated/<game>/ and the C++ namespaces, so it must be unique across all consoles.
One recipe covers every release (region) of its game; the releases' disc IDs are listed in
recipe.json.

This module has no side effects on import (unlike game_config.py, which needs RECOMP_GAME),
so any script can use it to list the games.
"""
import json
import os
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
RECIPES_DIR = os.path.join(ROOT, 'recipes')
# where a build's own files go: out/<ID>/ (each release's work: staging, analysis, modules)
# and generated/<game>/ (the C++). The checkout (or a program folder's build kit) itself, or
# a hub game's own build folder, games/<game>/build/ (RECOMP_WORK, set by
# tools/build_game_code.py --work), so each game's build files stay in its folder.
WORK = os.environ.get('RECOMP_WORK') or ROOT
# the hub's games/ folder (runtime/game_folder.h): next to the program (a program folder's
# build kit), or the one the launcher's build names (RECOMP_HUB_GAMES, set by
# tools/build_game_code.py --new-game: a development build runs the source checkout's scripts
# for a hub somewhere else)
HUB_GAMES = os.environ.get('RECOMP_HUB_GAMES') or os.path.join(ROOT, 'games')

APP_PREFIX = 'RecompArch_'   # a game's program name: RecompArch_<folder> (new_game.py app_name)


def hub_folder(app_name):
    """A game's folder in the hub, games/<folder>/ (runtime/game_folder.h), from its recipe's
    app_name: without the "RecompArch_" start (RecompArch_BlackKnight: BlackKnight), or, for a
    name of the older kind (a player's own recipe made before the Dec 2026 rename), without
    its "Recomp" end (BlackKnightRecomp: BlackKnight). The same as CMakeLists.txt, so a game
    keeps its folder through the rename."""
    if app_name.startswith(APP_PREFIX) and len(app_name) > len(APP_PREFIX):
        return app_name[len(APP_PREFIX):]
    return app_name[:-len('Recomp')] if app_name.endswith('Recomp') else app_name


def display_path(path):
    """A path for messages and comments: relative to the checkout (or build kit) when it is
    inside it, else as it is. (os.path.relpath raises on Windows for another drive, such as an
    experimental game's recipe in a hub on D: while the scripts are on C:.)"""
    try:
        rel = os.path.relpath(path, ROOT)
    except ValueError:
        return path
    return path if rel.startswith('..') else rel


# cores this checkout can build; recipes naming another core are reported, not built
SUPPORTED_CORES = ('core_gc_wii',)
# cores with a build of their own (their own CMake project and toolchain)
OTHER_CORES = {'core_x360': 'cores/x360', 'core_xbox': 'cores/xbox'}


def recipe_dirs():
    """{game: folder} for every recipes/<console>/<game>/ with a recipe.json.

    Exits with an error when two consoles have a game with the same folder name.
    """
    found = {}
    if not os.path.isdir(RECIPES_DIR):
        return found
    for console in sorted(os.listdir(RECIPES_DIR)):
        cdir = os.path.join(RECIPES_DIR, console)
        if not os.path.isdir(cdir):
            continue
        for game in sorted(os.listdir(cdir)):
            gdir = os.path.join(cdir, game)
            if not os.path.exists(os.path.join(gdir, 'recipe.json')):
                continue
            if game in found:
                sys.exit(f'two recipes are named {game}: {display_path(found[game])} and '
                         f'{display_path(gdir)} (game folder names must be unique)')
            found[game] = gdir
    for game, gdir in local_recipe_dirs().items():
        found.setdefault(game, gdir)   # (a recipe in the checkout wins over a local one)
    return found


def local_recipe_dirs():
    """{game: folder} for the experimental games' recipes made on the player's PC (tools/
    new_game.py --local): HUB_GAMES/<folder>/recipe/ with a recipe.json. The game is its
    "short" name ("x" + the game ID's first four characters, runtime/install/local_games.h).
    They aren't built into the program (CMake reads recipes/ only)."""
    found = {}
    if not os.path.isdir(HUB_GAMES):
        return found
    for folder in sorted(os.listdir(HUB_GAMES)):
        rdir = os.path.join(HUB_GAMES, folder, 'recipe')
        path = os.path.join(rdir, 'recipe.json')
        if os.path.exists(path):
            try:
                with open(path, encoding='utf-8') as fp:
                    short = json.load(fp).get('short')
            except (OSError, ValueError):
                continue   # half written, or broken: not a recipe
            if short:
                found[short] = rdir
    return found


def _in_checkout(d):
    return os.path.abspath(d).startswith(os.path.abspath(RECIPES_DIR) + os.sep)


def is_local(game):
    """Whether a game's recipe is an experimental one made on this PC (local_recipe_dirs)."""
    d = recipe_dir(game)
    return d is not None and not _in_checkout(d)


def all_games():
    """Every game with a recipe of a core this checkout's tools build (GameCube/Wii), sorted
    by name: the same list CMake builds into the exe. Recipes of other cores (Xbox 360:
    cores/x360) have their own build and are left out, and so are the experimental games'
    local recipes (local_recipe_dirs), which the program doesn't have built in."""
    out = []
    for game, d in sorted(recipe_dirs().items()):
        if not _in_checkout(d):
            continue
        with open(os.path.join(d, 'recipe.json'), encoding='utf-8') as fp:
            if json.load(fp).get('core') in SUPPORTED_CORES:
                out.append(game)
    return out


def recipe_dir(game):
    """Folder of one game's recipe, or None if there is none."""
    return recipe_dirs().get(game)


def load_recipe(game):
    """The parsed recipe.json of a game (exits if the game has no recipe)."""
    d = recipe_dir(game)
    if d is None:
        sys.exit(f'no recipe for {game} (games: {", ".join(all_games())})')
    with open(os.path.join(d, 'recipe.json'), encoding='utf-8') as fp:
        return json.load(fp)


if __name__ == '__main__':
    if '-h' in sys.argv or '--help' in sys.argv:
        print(__doc__)
        sys.exit(0)
    for game, d in recipe_dirs().items():
        r = load_recipe(game)
        core = r.get('core', '?')
        note = ('' if core in SUPPORTED_CORES else f'  (built by {OTHER_CORES[core]})' if core in OTHER_CORES
                else '  (core not supported by this checkout)')
        print(f'{game:14} {r.get("console", "?"):6} {core:12} {display_path(d)}{note}')
