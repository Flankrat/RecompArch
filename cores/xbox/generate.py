# SPDX-License-Identifier: MIT (cores/xbox/LICENSE)
"""Recompiles an original Xbox game's default.xbe to C with xboxrecomp's Python pipeline.

  python cores/xbox/generate.py <game> [--toolkit <xboxrecomp clone>] [--xbe <default.xbe>]
  python cores/xbox/generate.py --help

<game> is the recipe folder name (recipes/xbox/<game>/, "core": "core_xbox"). The XBE is
the installed one, game/<release id>/default.xbe (the recipe's first release), unless --xbe
names another. The toolkit is --toolkit or the XBOXRECOMP_DIR environment variable.

Runs the pipeline's steps in order (xboxrecomp docs/GETTING_STARTED.md, steps 2 to 5):
xbe_parser (section layout), disasm (functions; the recipe's "extra_sections" are swept too:
the XDK libraries the game links, e.g. D3D and DSOUND), abi_analysis (calling conventions) and
recomp (--split 250). The C goes to out/xbox/<game>/gen/ in the repo,
which cores/xbox's CMake build picks up; it is the game's own code, so it stays out of the
repo (out/ is ignored). The toolkit's func_id step isn't run: it sorts functions into kinds
(library, engine, menu, ...), and all that changes in the C is two comment lines above a function
(its kind, and a guess at its calling convention). The pipeline's intermediate files (functions,
calling conventions, summaries) go to <out>/<game>/pipeline/ next to gen/: every step is told where
to read and write, so nothing lands in the toolkit's own tools/*/output/ folders, and no Python
bytecode is written into the toolkit either (a packaged build kit stays read-only; a developer's
checkout stays clean). Needs Python 3.10+ with capstone (pip install capstone).
"""
import argparse
import json
import os
import shutil
import subprocess
import sys
import time

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))


def find_recipe(game):
    """recipes/<console>/<game>/recipe.json, parsed, for a core_xbox game."""
    for console in os.listdir(os.path.join(ROOT, 'recipes')):
        p = os.path.join(ROOT, 'recipes', console, game, 'recipe.json')
        if os.path.exists(p):
            with open(p, encoding='utf-8') as f:
                r = json.load(f)
            if r.get('core') != 'core_xbox':
                sys.exit(f'{game} is not an original Xbox recipe (core {r.get("core")})')
            r['_dir'] = os.path.dirname(p)
            return r
    sys.exit(f'no recipe recipes/<console>/{game}/recipe.json')


def run(toolkit, args):
    """One pipeline step, from the toolkit folder (where its tools/ package is). The toolkit's
    folder goes on the module path explicitly rather than through `python -m` from it: the
    Python a player's build kit has (Windows' embeddable package) searches only the folders its
    ._pth file lists, never the current folder, so `-m tools.<step>` found no `tools` there."""
    print('>', ' '.join(args), flush=True)
    t = time.time()
    step = ('import runpy, sys; sys.path.insert(0, sys.argv.pop(1)); m = sys.argv.pop(1); '
            'runpy.run_module(m, run_name="__main__", alter_sys=True)')
    # (-B / PYTHONDONTWRITEBYTECODE: no __pycache__ folders written into the toolkit)
    r = subprocess.run([sys.executable, '-B', '-c', step, toolkit] + args, cwd=toolkit,
                       env={**os.environ, 'PYTHONDONTWRITEBYTECODE': '1'})
    if r.returncode != 0:
        sys.exit(f'step failed: {args[0]} (exit {r.returncode})')
    print(f'  ({time.time() - t:.0f} s)', flush=True)


def _target_address(entry):
    """The address of one database entry, read the way the toolkit's readers do
    (icall_feedback.load_db, disasm's _load_seed_functions): {"start": "0x..."} or a plain
    number. Anything else has none (None) and is left where it is, as those readers skip it."""
    if isinstance(entry, dict) and isinstance(entry.get('start'), str):
        return int(entry['start'], 16)
    if isinstance(entry, int) and not isinstance(entry, bool):
        return entry
    return None


def add_recipe_targets(db, seed):
    """Adds the recipe's call targets that the game's own database (an earlier build's) doesn't have
    yet, so that a target found later reaches a game that was already built. What the game's own
    runs recorded stays as it is. The database grows over every run and build and can't be made
    again, so the whole new list is built first and then written to a .tmp file that replaces the
    old one in one step: a build stopped (or failing) here leaves the old database whole."""
    with open(db, encoding='utf-8') as f:
        own = json.load(f)
    with open(seed, encoding='utf-8') as f:
        recipe = json.load(f)
    if not isinstance(own, list) or not isinstance(recipe, list):
        sys.exit(f'{db} or {seed} is not a list of call targets: left as it is')
    have = {a for a in map(_target_address, own) if a is not None}
    new = []
    for e in recipe:
        a = _target_address(e)
        if a is not None and a not in have:
            new.append(e)
            have.add(a)  # the same address twice in the recipe goes in once
    if new:
        # entries with an address in address order; any without one (kept as they were) at the end
        merged = sorted(own + new, key=lambda e: (_target_address(e) is None, _target_address(e) or 0))
        text = json.dumps(merged, indent=1) + '\n'
        tmp = db + '.tmp'
        with open(tmp, 'w', encoding='utf-8') as f:
            f.write(text)
        os.replace(tmp, db)
    return len(new)


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('game')
    ap.add_argument('--toolkit', default=os.environ.get('XBOXRECOMP_DIR'), help='xboxrecomp clone')
    ap.add_argument('--xbe', help='default.xbe to use instead of the installed one')
    ap.add_argument('--out-root', help='the folder <game>/gen/ goes into instead of out/xbox/ in the repo '
                                       "(a player's hub: the game's own build folder, tools/build_xbox_code.py)")
    a = ap.parse_args()
    if not a.toolkit or not os.path.exists(os.path.join(a.toolkit, 'tools', 'recomp')):
        sys.exit('the xboxrecomp toolkit is needed: --toolkit <clone> or XBOXRECOMP_DIR')
    recipe = find_recipe(a.game)
    xbe = a.xbe or os.path.join(ROOT, 'game', recipe['releases'][0]['id'], 'default.xbe')
    if not os.path.exists(xbe):
        sys.exit(f'{xbe} is missing: install the game first (RecompArch launcher or out/recomparch_install)')

    # work folder: a copy of the XBE with the parser's analysis next to it (disasm finds it there)
    out = os.path.join(os.path.abspath(a.out_root) if a.out_root else os.path.join(ROOT, 'out', 'xbox'), a.game)
    gen = os.path.join(out, 'gen')
    os.makedirs(out, exist_ok=True)
    work_xbe = os.path.join(out, 'default.xbe')
    shutil.copyfile(xbe, work_xbe)
    analysis = os.path.join(out, f'{a.game}_analysis.json')

    # Indirect-call feedback (xboxrecomp tools/recomp/icall_feedback.py): the program records
    # where the game's indirect calls went (host/main.c writes icall_targets.dump and
    # icall_sites.dump into the game's folder). A target no function was found at is a call
    # into code the static sweep missed (Sonic Riders: a function in XPP after a data table);
    # merged into this game's own databases, the targets seed the function detection and the
    # sites let the recompiler call their few targets directly. Cumulative: every run of the
    # program and every build adds to them, so a game reaches more of its code each time.
    # The recipe carries the databases the developers' runs gathered (recipes/xbox/<game>/
    # icall_targets.json and icall_sites.json): a player's first build starts from them, so the
    # game runs from its first start rather than only after a run of its own fed them (Sonic
    # Riders built without them stopped after 14 s on calls into code the sweep missed).
    # A game built before gets the recipe's call targets it doesn't have yet added to its own
    # database on every build (add_recipe_targets), so targets added to the recipe later (Sonic
    # Riders' title steps and Green Cave) reach it too; its own entries stay as they are.
    targets_db = os.path.join(out, 'icall_targets.json')
    sites_db = os.path.join(out, 'icall_sites.json')
    for db in (targets_db, sites_db):
        seed = os.path.join(recipe['_dir'], os.path.basename(db))
        if not os.path.exists(db) and os.path.exists(seed):
            shutil.copyfile(seed, db)
        elif db == targets_db and os.path.exists(seed):
            add_recipe_targets(db, seed)
    # The pipeline's own files (each step's output folder; the toolkit's defaults would be
    # <toolkit>/tools/<step>/output/, which a packaged kit must not be written to, and which
    # would also mix two games' files in one place).
    pipe = os.path.join(out, 'pipeline')
    d_disasm, d_abi, d_recomp = (os.path.join(pipe, n) for n in ('disasm', 'abi_analysis', 'recomp'))
    for d in (d_disasm, d_abi, d_recomp):
        os.makedirs(d, exist_ok=True)
    # (abi_analysis and recomp want func_id's list: an empty one)
    kinds = os.path.join(pipe, 'identified_functions.json')
    with open(kinds, 'w', encoding='utf-8') as f:
        f.write('[]')
    functions = os.path.join(d_disasm, 'functions.json')
    dump = os.path.join(os.path.dirname(xbe), 'icall_targets.dump')
    if os.path.exists(dump):
        # (--functions: the function list of this game's own earlier run, not the toolkit's)
        run(a.toolkit, ['tools.recomp.icall_feedback', '--db', targets_db, '--functions', functions,
                        'merge', dump, '--sites-db', sites_db])

    run(a.toolkit, ['tools.xbe_parser', work_xbe, '--json', analysis])
    disasm = ['tools.disasm', work_xbe, '--text-only', '-o', d_disasm]
    if recipe.get('extra_sections'):
        disasm += ['--extra-sections', ','.join(recipe['extra_sections'])]
    if os.path.exists(targets_db):
        disasm += ['--seed-functions', targets_db]
    run(a.toolkit, disasm)
    run(a.toolkit, ['tools.abi_analysis', work_xbe, '--disasm-dir', d_disasm, '--identified', kinds,
                    '--output-dir', d_abi])
    # gen/ is written over in place, not emptied first: the recompiler writes a file only when
    # its content changed (xboxrecomp tools/recomp/translator.py write_if_changed) and removes
    # the chunks an earlier, longer split left (its "stale chunk" step), so a chunk that comes
    # out the same keeps its old time and the build (Ninja) doesn't compile it again. A rebuild
    # then compiles only what changed, and a stopped build goes on where it was, as a
    # GameCube/Wii build does (tools/build_generated.py write_if_changed). Emptying gen/ first,
    # as this did before, made every build compile every chunk again. (An edited
    # recomp_types.h is still kept: the pipeline never overwrites it.)
    os.makedirs(gen, exist_ok=True)
    recomp = ['tools.recomp', work_xbe, '--all', '--split', '250', '--gen-dir', gen, '-o', d_recomp,
              '--disasm-dir', d_disasm, '--identified', kinds, '--abi-dir', d_abi]
    if os.path.exists(sites_db):
        recomp += ['--icall-sites', sites_db]
    if os.name != 'nt':
        # Linux: the runtime itself decides which of the title's threads runs (one at a time, by
        # priority: RECOMP_GUEST_LOCK=priority, host/boot.c), so a running one has to look, at
        # every loop, whether a more important one is waiting. On Windows the system stops it.
        recomp += ['--back-edge-yield']
    run(a.toolkit, recomp)
    print(f'recompiled code in {gen}; now build cores/xbox')


if __name__ == '__main__':
    main()
