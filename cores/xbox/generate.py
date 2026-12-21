# SPDX-License-Identifier: MIT (cores/xbox/LICENSE)
"""Recompiles an original Xbox game's default.xbe to C with xboxrecomp's Python pipeline.

  python cores/xbox/generate.py <game> [--toolkit <xboxrecomp clone>] [--xbe <default.xbe>]
  python cores/xbox/generate.py --help

<game> is the recipe folder name (recipes/xbox/<game>/, "core": "core_xbox"). The XBE is
the installed one, game/<release id>/default.xbe (the recipe's first release), unless --xbe
names another. The toolkit is --toolkit or the XBOXRECOMP_DIR environment variable.

Runs the pipeline's steps in order (xboxrecomp docs/GETTING_STARTED.md, steps 2 to 5):
xbe_parser (section layout), disasm (functions; the recipe's "extra_sections" are swept too:
the XDK libraries the game links, e.g. D3D and DSOUND), func_id, abi_analysis (calling
conventions) and recomp (--split 250). The C goes to out/xbox/<game>/gen/ in the repo,
which cores/xbox's CMake build picks up; it is the game's own code, so it stays out of the
repo (out/ is ignored). The pipeline keeps its own intermediate files in the toolkit's
tools/*/output/ folders. Needs Python 3.10+ with capstone (pip install capstone).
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
    r = subprocess.run([sys.executable, '-c', step, toolkit] + args, cwd=toolkit)
    if r.returncode != 0:
        sys.exit(f'step failed: {args[0]} (exit {r.returncode})')
    print(f'  ({time.time() - t:.0f} s)', flush=True)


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
    targets_db = os.path.join(out, 'icall_targets.json')
    sites_db = os.path.join(out, 'icall_sites.json')
    for db in (targets_db, sites_db):
        seed = os.path.join(recipe['_dir'], os.path.basename(db))
        if not os.path.exists(db) and os.path.exists(seed):
            shutil.copyfile(seed, db)
    dump = os.path.join(os.path.dirname(xbe), 'icall_targets.dump')
    if os.path.exists(dump):
        run(a.toolkit, ['tools.recomp.icall_feedback', '--db', targets_db, 'merge', dump, '--sites-db', sites_db])

    run(a.toolkit, ['tools.xbe_parser', work_xbe, '--json', analysis])
    disasm = ['tools.disasm', work_xbe, '--text-only']
    if recipe.get('extra_sections'):
        disasm += ['--extra-sections', ','.join(recipe['extra_sections'])]
    if os.path.exists(targets_db):
        disasm += ['--seed-functions', targets_db]
    run(a.toolkit, disasm)
    run(a.toolkit, ['tools.func_id', work_xbe])
    run(a.toolkit, ['tools.abi_analysis', work_xbe])
    # a fresh gen/: chunks of an earlier run must not linger (the build globs every .c),
    # but an edited recomp_types.h is kept (the pipeline never overwrites it)
    if os.path.isdir(gen):
        for f in os.listdir(gen):
            if f.endswith('.c'):
                os.remove(os.path.join(gen, f))
    os.makedirs(gen, exist_ok=True)
    recomp = ['tools.recomp', work_xbe, '--all', '--split', '250', '--gen-dir', gen]
    if os.path.exists(sites_db):
        recomp += ['--icall-sites', sites_db]
    run(a.toolkit, recomp)
    print(f'recompiled code in {gen}; now build cores/xbox')


if __name__ == '__main__':
    main()
