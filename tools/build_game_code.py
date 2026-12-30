#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Builds a game's code on the player's PC: what the launcher's "Build the game's code" runs
(runtime/cpu/game_build.cpp) with the Python shipped next to the program.

  1. tools/build_generated.py (RECOMP_GAME=<game>): the C++ from the installed disc(s) in
     game/<id>/, into generated/<game>/
  2. tools/build_game_dll.py: compiles it into the library the program loads (--out)

Progress goes to --progress as one line, replaced as it changes:
  "<step> <steps> <done> <total> <what it is doing>"     (done/total 0 0: no count yet)
and the outcome to --status: "ok <message>" or "failed <message>" (written last; the
launcher reads it once the process has ended). Everything the steps print goes to this
program's output (the launcher sends it to a log). Exit code 0 when it worked. When reading the
game's code fails, the layout of the installed disc's code (tools/layout_report.py) is written
next to the library as <game>-layout.txt, for the report the hub offers to send; --layout-only
writes only that (the hub's "Send the details of my version" for a disc that isn't supported).

Usage:
  python tools/build_game_code.py --game <recipe folder> --out <library path>
      [--progress <file>] [--status <file>] [--mod <mod folder>]... [--jobs N] [--work <folder>]
      [--new-game <install> [--probe-exe <program>]] [--native] [--force-plain]
  python tools/build_game_code.py --game <recipe folder> --out <library path> --layout-only
      [--progress <file>] [--status <file>] [--work <folder>]

--work: where the build's own files go (out/, generated/, objs/); the hub passes each game's
games/<game>/build/ so they stay in the game's folder. Default: next to the scripts.

--new-game: an experimental game (a disc without a recipe, runtime/install/local_games.h),
installed in games/<folder>/game/<ID>/. Its recipe is made first, as an extra first step, by
tools/new_game.py --local into games/<folder>/recipe/, unless it is there already and was made
by the current SDK search (its "finder_version", tools/sdk_find.py VERSION; an older one is
made again, keeping what the probe added); --game is then its recipe name ("x" + the game ID's
first four characters).

--probe-exe (with --new-game; the launcher passes itself): after the game's first build, a step
tries it for about 20 seconds with that program, minimized and muted with an empty save folder
(tools/new_game.py --probe). Code the game loads while running that isn't built yet leaves a
memory dump (the hub's module_dump/<ID>/); then it reads and compiles again, with that code.
Once done (out/<ID>/probe/result.txt), later builds skip it.

--native: the experimental fully native build. Reading the game's code also measures how
complete it is (tools/coverage.py, out/<ID>/coverage.txt, written by every build), and here
the build stops if any of main.dol's code is left out: a code word no function holds, or an
address the interpreter ran while the game was played (recomp_discovered.txt, which every
build turns into functions) that still isn't recompiled. The program runs such a game in its
fully native mode (runtime/config.h, the game's "Fully native (experimental)" setting); a build into a hub game's
folder with that setting on (fully_native in its config.ini) does this without --native.

After any build, a memory dump the program saved while the game was played (module_dump/<ID>/
pending.txt) that the build turned into a module is marked included (included.txt), and one it
couldn't use is marked unused (unused.txt), which the outcome says once. With --work,
the pieces of code the game loads itself are compiled for the new library (carry_loaded_code),
and so is the disc's apploader of a game with several programs on its disc (disc_loader_code,
tools/disc_loader.py).

--check: whether this program's scripts change the game's code, without compiling it (the hub
runs it for each game an update made "outdated", before offering to build them): the recipe is
made again if it needs to be and the C++ made, then tools/build_game_dll.py --plan says which
files a build would compile. None, with the library there built from these files: the code is
the same, so <library>.verified notes that this library stands for the new sources (its stamp,
then the stamp they give: runtime/cpu/game_dll.cpp GameDll_Verified) and the status is
"ok unchanged <message>"; else "ok changed <files to compile> <message>". --if-changed: the
same, but a changed game is then compiled as usual (only the files that changed).

The library is built for the processor of the PC that builds it (tools/build_game_dll.py: the
"fma3" variant where it has FMA3, else "plain"), and its stamp says which, so --check also calls
a library of the other variant "changed". --force-plain (passed on to build_game_dll.py; also
RECOMP_GAME_DLL_PLAIN=1) builds plain whatever the processor: anything that ships game code
built here to other PCs must use it, since an fma3 library won't load on a processor without
FMA3 (the program then asks for a new build). RECOMP_TEST_NO_FMA3=1, for tests only, makes this
PC's processor count as one without FMA3, here and in the program.
"""
import argparse
import os
import subprocess
import sys
import time

TOOLS = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(TOOLS)


def replace_text(path, text):
    """Writes text to path all at once (a reader never sees half a line). A reader holding the
    file open on Windows can make the replace fail for a moment: then try again shortly."""
    if not path:
        return
    tmp = path + '.tmp'
    with open(tmp, 'w', encoding='utf-8', newline='\n') as f:
        f.write(text)
    for _ in range(50):
        try:
            os.replace(tmp, path)
            return
        except PermissionError:
            time.sleep(0.02)


def recipe_outdated(path):
    """Whether an experimental game's recipe.json (path) must be made (again): missing, or made
    by an older SDK search than tools/sdk_find.py's (so a player's game gets the search's
    fixes on its next build, e.g. VERSION 2's KPADReadCore). A recipe without the mark that
    isn't experimental (one a person made) is never redone."""
    if not os.path.exists(path):
        return True
    import json
    sys.path.insert(0, TOOLS)
    import sdk_find
    try:
        cfg = json.load(open(path, encoding='utf-8'))
    except ValueError:
        return True   # half-written (recipe.json is written last): make it again
    return bool(cfg.get('experimental')) and cfg.get('finder_version', 1) < sdk_find.VERSION


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('--game', required=True)
    ap.add_argument('--out', required=True, help='the library to write (.dll / .so / .dylib)')
    ap.add_argument('--progress')
    ap.add_argument('--status')
    ap.add_argument('--mod', action='append', default=[], help='a code mod folder (tools/build_generated.py --mod)')
    ap.add_argument('--jobs', type=int)
    ap.add_argument('--work', help="the build's own files (out/, generated/, objs/): a hub game's folder, "
                                   'games/<game>/build (default: next to the scripts)')
    ap.add_argument('--new-game', metavar='INSTALL',
                    help="an experimental game's install, games/<folder>/game/<ID>: makes its recipe first "
                         '(tools/new_game.py --local) if it has none yet')
    ap.add_argument('--layout-only', action='store_true',
                    help="only note the layout of the installed disc's code (tools/layout_report.py) into "
                         "<game>-layout.txt next to --out, for a report about a version that isn't supported")
    ap.add_argument('--check', action='store_true',
                    help="only find out whether the game's code changed (no compiling): see the top")
    ap.add_argument('--if-changed', action='store_true',
                    help="build only if the game's code changed; else note the library as up to date")
    ap.add_argument('--probe-exe', metavar='PROGRAM',
                    help="with --new-game: the program to try the game with once it is built (its first build "
                         "only), to find the code it loads while running")
    ap.add_argument('--native', action='store_true',
                    help='the experimental fully native build: stop if any of the game\'s code is left out '
                         '(tools/coverage.py)')
    ap.add_argument('--force-plain', action='store_true',
                    help="build the plain variant even on a processor with FMA3 (tools/build_game_dll.py "
                         "--force-plain): for testing, and for game code shipped to other PCs (see the top)")
    a = ap.parse_args()
    # an Xbox / Xbox 360 game: its console family's library, from its core's CMake project and
    # the toolkits the release ships (tools/build_xbox_code.py; batch 10 of the Xbox cores plan)
    sys.path.insert(0, TOOLS)
    import build_xbox_code
    if build_xbox_code.is_external(a.game):
        if a.layout_only:
            replace_text(a.status, "failed Noting a version's layout is for GameCube and Wii games\n")
            return 1
        return build_xbox_code.main(sys.argv[1:])
    t0 = time.time()
    # a layout report from an earlier failed build is about that build only
    if os.path.exists(layout_path(a)):
        os.remove(layout_path(a))
    # the steps below find the work folder through RECOMP_WORK (tools/recipes.py WORK)
    env = dict(os.environ)
    if a.work:
        os.makedirs(a.work, exist_ok=True)
        env['RECOMP_WORK'] = os.path.abspath(a.work)
    native = bool(a.native or fully_native_setting(a.work))
    if native:
        env['RECOMP_NATIVE'] = '1'   # (tools/build_generated.py: coverage must be complete)
    make_recipe = False
    if a.work and not a.new_game and 'RECOMP_HUB_GAMES' not in env:
        # a built-in game built into a hub's game folder (--work <hub>/games/<game>/build, as the
        # launcher passes it): its install is in that hub, games/<game>/game/<ID>/, so look for
        # it there and not next to these scripts (a hub on another drive than the scripts, as
        # the all-games test hub: stage.py found the checkout's install on C: and failed on D:)
        games = os.path.dirname(os.path.dirname(os.path.abspath(a.work)))
        if os.path.basename(os.path.abspath(a.work)) == 'build' and os.path.basename(games) == 'games':
            env['RECOMP_HUB_GAMES'] = games
    # an experimental game: the hub it is in (its games/ folder, RECOMP_HUB_GAMES), where its
    # recipe goes and the player's other built games are found (tools/recipes.py HUB_GAMES)
    if a.new_game:
        install = os.path.abspath(a.new_game)
        env['RECOMP_HUB_GAMES'] = os.path.dirname(os.path.dirname(os.path.dirname(install)))
        make_recipe = recipe_outdated(os.path.join(os.path.dirname(os.path.dirname(install)), 'recipe',
                                                   'recipe.json'))
    # the probe (an experimental game's first build): a short run of the game with the program
    # (--probe-exe), once; its result file says it was done (out/<ID>/probe/, tools/new_game.py)
    work_root = os.path.abspath(a.work) if a.work else ROOT
    probe_result = os.path.join(work_root, 'out', os.path.basename(install), 'probe', 'result.txt') if a.new_game else None
    do_probe = bool(a.new_game and a.probe_exe and not os.path.exists(probe_result)) and not a.check

    # the steps, in order; the progress shows "step n of steps" (more when the probe finds code)
    b = Build(a, env)
    if a.layout_only:
        b.steps = b.step = 1
        b.layout({**env, 'RECOMP_GAME': a.game})
        if not os.path.exists(layout_path(a)):
            b.fail('noting the layout of the game\'s code failed (see the log)')
            return 1
        replace_text(a.status, "ok Noted the details of this version of the game\n")
        return 0
    # (recipe, reading the code, comparing it with the current build, compiling, probe)
    b.steps = ((1 if make_recipe else 0) + 1 + (1 if a.check or a.if_changed else 0) + (0 if a.check else 1)
               + (1 if do_probe else 0))
    if make_recipe and not b.make_recipe(install):
        return 1
    if not b.generate():
        return 1
    if a.check or a.if_changed:
        plan = b.plan()
        if plan is None:
            return 1
        if unchanged(plan):
            write_verified(a.out, plan)
            read_until(a.out + '.verified', b.read_from)
            if not a.check:   # (a check only compares: the library stays as it was built)
                mark_native(a.out, native)
                # (the disc's apploader pieces of a library built before there were any: the
                # ones already there aren't compiled again)
                b.disc_loader_code()
            # (what the game left was read for this comparison too)
            said = ''.join('. ' + s for s in ([] if a.check else mark_dumps_used(env, work_root, b.read_from)))
            replace_text(a.status, "ok unchanged The game's code is the same as in its current build: nothing to "
                                   f"compile{said}\n")
            print(f'build_game_code: the code is the same ({plan["files"]} files): {a.out} stands for these sources '
                  f'({time.time() - t0:.0f} s)', flush=True)
            return 0
        n = len(plan['compile'])
        if a.check:
            replace_text(a.status, f"ok changed {n} {n} of the game's {plan['files']} code files changed\n")
            print(f'build_game_code: {n} of {plan["files"]} files would be compiled ({time.time() - t0:.0f} s)', flush=True)
            return 0
    if not b.compile():
        return 1
    if do_probe:
        changed = b.probe(install, probe_result)
        if changed is None:
            return 1
        if changed:
            # what it found goes into the code: read and compile again (quick: only what changed)
            b.steps += 2
            if not b.generate() or not b.compile():
                return 1
    read_until(a.out, b.read_from)
    said = ''.join('. ' + s for s in mark_dumps_used(env, work_root, b.read_from))
    mark_native(a.out, native)
    b.carry_loaded_code()
    b.disc_loader_code()

    replace_text(a.status, f"ok Built the game's code in {time.time() - t0:.0f} s{said}\n")
    print(f'build_game_code: done in {time.time() - t0:.0f} s', flush=True)
    return 0


def fully_native_setting(work):
    """The game's "Fully native (experimental)" setting (runtime/config.h fullyNative,
    "fully_native = true" in [System] of games/<game>/config.ini, next to the build folder the
    hub passes as --work): the launcher's builds then check coverage as --native does."""
    if not work:
        return False
    ini = os.path.join(os.path.dirname(os.path.abspath(work)), 'config.ini')
    if not os.path.exists(ini):
        return False
    for line in open(ini, errors='replace'):
        k, _, v = line.partition('=')
        if k.strip() == 'fully_native':
            return v.split(';')[0].strip().lower() in ('true', '1', 'yes', 'on')
    return False


def mark_native(out, native):
    """<library>.native: this library was built fully native (its coverage complete: a
    --native build stops otherwise). The program's Build all offers a game whose Fully
    native setting is on and whose library lacks it (runtime/cpu/build_queue.cpp); a build
    without --native removes it, since that library may leave code out."""
    path = out + '.native'
    if native:
        replace_text(path, 'built fully native\n')
    elif os.path.exists(path):
        os.remove(path)


def unchanged(plan):
    """Whether a build would make the library that is there (tools/build_game_dll.py
    --plan): nothing to compile, the same flags, and a library built from these objects, of
    the variant a build would make, with the same options (tools/code_stamp.py same_variant;
    the flags signature tells that too, but the stamps say it whatever the flags)."""
    if plan['compile'] or plan['flags_changed'] or not plan['library_stamp']:
        return False
    sys.path.insert(0, TOOLS)
    import code_stamp
    return code_stamp.same_variant(plan['library_stamp'], plan['stamp'])


def variant_args(a):
    """build_game_dll.py's options for the variant (the plan and the build pass the same)."""
    return ['--force-plain'] if a.force_plain else []


def write_verified(out, plan):
    """<library>.verified: the library with this stamp stands for sources with that one
    (runtime/cpu/game_dll.cpp GameDll_Verified reads it; tools/build_game_dll.py removes it
    when it links a new library)."""
    replace_text(out + '.verified', f'{plan["library_stamp"]}\n{plan["stamp"]}\n')


def read_until(path, read_from):
    """Gives the library, or its .verified note, the time its game's code began to be read. "Build
    all" asks for a build when the game saved something after that time (runtime/cpu/build_queue.cpp
    BuildNeededForSettings: sound programs, code it ran), and what it saves while a build runs may
    come too late for the reading; by the time of the build's end it counted as looked at."""
    try:
        os.utime(path, (read_from, read_from))
    except OSError as e:   # (the build is done and good: at worst such a game isn't listed)
        print(f'build_game_code: the time of {os.path.basename(path)} stays: {e}', flush=True)


def layout_path(a):
    """<library folder>/<game>-layout.txt: next to <game>-build.log (runtime/cpu/game_build.cpp)."""
    return os.path.join(os.path.dirname(os.path.abspath(a.out)), f'{a.game}-layout.txt')


def loaded_piece_key(key):
    """A loaded-code piece's name (runtime/cpu/hot_code.cpp Key: "<program>_L<16 hex code hash>_<8 hex
    address>") as (program, code hash, address), else None (a piece of main.dol's or a module's code).
    The program is the one that was in main.dol's place: the release ("GQCE52") or another program
    of its disc ("GQCE52~prologue"), whose name may hold '_' too, so the name is read from the right."""
    head, _, addr = key.rpartition('_')
    program, _, code_hash = head.rpartition('_L')
    if not program or len(code_hash) != 16 or len(addr) != 8:
        return None
    try:
        int(code_hash, 16)
        return program, code_hash, int(addr, 16)
    except ValueError:
        return None


class Build:
    """The build's steps, each reporting its progress (--progress) and, if it fails, the
    status (--status): every method returns False (or None) when it failed."""

    def __init__(self, a, env):
        self.a, self.env = a, env
        self.step, self.steps = 0, 0
        self.read_from = time.time()   # when the last reading of the game's code began (generate)

    def progress(self, done, total, text):
        replace_text(self.a.progress, f'{self.step} {self.steps} {done} {total} {text}\n')

    def fail(self, message):
        print(f'build_game_code: {message}', flush=True)
        replace_text(self.a.status, f'failed {message}\n')
        return False

    def run(self, args, what, env=None):
        """Runs a script (its output goes to this one's, the launcher's log); False if it failed."""
        print('== ' + ' '.join(os.path.basename(x) if i == 1 else x for i, x in enumerate(args)), flush=True)
        if subprocess.run(args, cwd=ROOT, env=env or self.env).returncode:
            return self.fail(f'{what} failed (see the log)')
        return True

    def make_recipe(self, install):
        """An experimental game's recipe, from its installed disc (kept: a rebuild reuses it)."""
        self.step += 1
        self.progress(0, 0, "Working out the game's recipe")
        return self.run([sys.executable, os.path.join(TOOLS, 'new_game.py'), install, '--local'],
                        "working out the game's recipe")

    def generate(self):
        """The C++ from the disc (no count to show: it reads and analyses the game first)."""
        self.step += 1
        self.read_from = time.time()
        self.progress(0, 0, "Reading the game's code")
        args = [sys.executable, os.path.join(TOOLS, 'build_generated.py')]
        for m in self.a.mod:
            args += ['--mod', m]
        env = {**self.env, 'RECOMP_GAME': self.a.game}
        if self.run(args, "reading the game's code", env):
            return True
        self.layout(env)
        return False

    def layout(self, env):
        """After reading the game's code failed (most often: another version of the disc, whose
        code isn't where the recipe says): the layout of the installed disc's code, next to the
        build log as <game>-layout.txt (tools/layout_report.py: addresses, sizes and checksums,
        no code). The hub puts it into the report it offers to send, so the version can be
        added without the player having to send the game's files. Its own failure is only
        logged: the build has failed either way and the status says why."""
        self.progress(0, 0, 'Noting the details of this version of the game for the report')
        args = [sys.executable, os.path.join(TOOLS, 'layout_report.py'), '--all', '--out', layout_path(self.a)]
        print('== ' + ' '.join(os.path.basename(x) if i == 1 else x for i, x in enumerate(args)), flush=True)
        if subprocess.run(args, cwd=ROOT, env=env).returncode:
            print('build_game_code: the layout report failed (the build log says why above)', flush=True)

    def compile(self):
        """Compiles the C++ into the library (--out), passing its progress on."""
        self.step += 1
        self.progress(0, 0, "Compiling the game's code")
        a = self.a
        print(f'== tools/build_game_dll.py --game {a.game} --out {a.out}', flush=True)
        args = [sys.executable, os.path.join(TOOLS, 'build_game_dll.py'), '--game', a.game, '--out', a.out]
        if a.jobs:
            args += ['--jobs', str(a.jobs)]
        if a.work:
            args += ['--objs', os.path.join(os.path.abspath(a.work), 'objs')]   # (default: next to the library)
        args += variant_args(a)
        p = subprocess.Popen(args, cwd=ROOT, env=self.env, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True,
                             encoding='utf-8', errors='replace')
        for line in p.stdout:
            parts = line.split()
            if len(parts) == 3 and parts[0] == 'progress':
                self.progress(int(parts[1]), int(parts[2]), "Compiling the game's code")
            else:
                print(line, end='', flush=True)
        if p.wait():
            return self.fail("compiling the game's code failed (see the log)")
        return True

    def hot_folder(self):
        """(the hub game's piece folder, the new library's folder in it, the pieces' extension),
        or None without --work or a built library: the pieces belong to the library they were
        made for (hot/<the hash of its stamp>/: they share its variables and generated headers;
        runtime/cpu/hot_code.cpp PieceDir, game_build.cpp GameBuild_HotDir)."""
        a = self.a
        if not a.work:
            return None
        work = os.path.abspath(a.work)
        sys.path.insert(0, TOOLS)
        import build_game_dll
        stamp = build_game_dll.built_stamp(os.path.join(work, 'objs'))
        if not stamp:
            return None
        # (FNV-1a 64 of the stamp, as hot_code.cpp PieceDir names the folder: with its starting
        # value, 1469598103934665603, which is FNV's 14695981039346656037 without the last digit;
        # the names only have to agree)
        h = 1469598103934665603
        for c in stamp.encode():
            h = ((h ^ c) * 0x100000001B3) & 0xFFFFFFFFFFFFFFFF
        hot = os.path.join(work, 'hot')
        return hot, os.path.join(hot, f'{h:016x}'), build_game_dll.lib_ext(build_game_dll.host_target())

    def compile_pieces(self, todo, what, window=True):
        """Compiles loaded-code pieces with tools/hot_entry.py --image, several at a time: todo is
        [(key, image, release, module, address, image base, piece)]. window: the image is copied
        next to the piece as <piece>.img first (as the program keeps it, so the next build can
        make it again: carry_loaded_code). Returns the pieces that compiled."""
        import concurrent.futures
        import shutil
        work = os.path.abspath(self.a.work)
        self.step += 1
        self.steps += 1
        self.progress(0, len(todo), what)

        def one(job):
            key, img, release, module, at, base, piece = job
            if window:
                shutil.copyfile(img, piece + '.img')
                img = piece + '.img'
            args = [sys.executable, os.path.join(TOOLS, 'hot_entry.py'), '--game', self.a.game, '--release', release,
                    '--addr', f'{at:08X}', '--out', piece, '--module', module, '--image', img,
                    '--image-base', f'{base:08X}', '--work', work]
            r = subprocess.run(args, cwd=ROOT, env=self.env, capture_output=True, text=True, encoding='utf-8',
                               errors='replace')
            with open(piece + '.log', 'w', encoding='utf-8') as f:   # (as the program keeps it)
                f.write(r.stdout + r.stderr)
            return piece if r.returncode == 0 else None
        built = []
        jobs = self.a.jobs or max(1, (os.cpu_count() or 2) // 2)
        with concurrent.futures.ThreadPoolExecutor(max_workers=jobs) as pool:
            for result in pool.map(one, todo):
                if result:
                    built.append(result)
                self.progress(len(built), len(todo), what)
        return built

    def carry_loaded_code(self):
        """The code a game loads its own way (Rogue Leader's and Rebel Strike's, an emulator's),
        which the program compiles into pieces while the game plays (runtime/cpu/hot_code.cpp
        HotCode_FindLoaded, tools/hot_entry.py --image), compiled now for the new library.
        Pieces belong to the library they were made for (hot_folder), so a new build used to
        start with none: its first sessions ran that code in the interpreter again while the
        pieces compiled, one at a time, a few seconds each (Rebel Strike: 14 million
        instructions interpreted in the first 40 s after a build). The window of memory each
        piece was made from is kept next to it (<piece>.img), so the build makes them all again
        for its own library, several at a time. Only with --work (a hub game's folder, where the
        program keeps them); a piece that doesn't compile is left to the program."""
        folder = self.hot_folder()
        if not folder or not os.path.isdir(folder[0]):
            return
        hot, dest, ext = folder
        # each loaded-code piece's newest window, from the folders of the earlier libraries
        newest = {}
        for d in os.listdir(hot):
            path_d = os.path.join(hot, d)
            if path_d == dest or not os.path.isdir(path_d):
                continue
            for n in os.listdir(path_d):
                # (only loaded code has a window: loaded_piece_key)
                if not n.endswith('.dll.img') or not loaded_piece_key(n[:-len('.dll.img')]):
                    continue
                path = os.path.join(path_d, n)
                key = n[:-len('.dll.img')]
                if key not in newest or os.path.getmtime(path) > os.path.getmtime(newest[key]):
                    newest[key] = path
        todo = []
        for key, img in sorted(newest.items()):
            release, code_hash, at = loaded_piece_key(key)
            piece = os.path.join(dest, key + ext)
            if os.path.exists(piece):
                continue
            # (where the window starts: hot_code.cpp HotCode_FindLoaded, 32 KB before the address
            # within its RAM, MEM1 or MEM2)
            lo = 0x90000000 if at >= 0x90000000 else 0x80000000
            todo.append((key, img, release, 'L' + code_hash, at, max(lo, at - 0x8000), piece))
        if not todo:
            return
        os.makedirs(dest, exist_ok=True)
        print(f'build_game_code: compiling {len(todo)} pieces of the code the game loads itself for the new library',
              flush=True)
        ok = len(self.compile_pieces(todo, 'Compiling the code the game loads itself'))
        print(f'build_game_code: {ok} of {len(todo)} pieces of the code the game loads itself compiled '
              f'({len(todo) - ok} left to the program)', flush=True)

    def disc_loader_code(self):
        """The code the disc runs between its programs (its apploader, the apploader's trailer
        DOL and the stub it copies below the trailer: tools/disc_loader.py), compiled into pieces
        before the game is first played, for a game with several programs on its disc (Call of
        Duty 2: Big Red One's levels, Metroid Prime Trilogy's games). The program used to
        interpret it the first time each of the disc's programs started another (Call of Duty 2:
        48 million instructions at its first level load) while it compiled it into pieces, and the
        stub every time. The pieces are named "disc_L<picture>_<address>" (the runtime knows them
        by the address whichever program runs the apploader: hot_code.cpp FindDiscPiece), and
        used only while the code in memory is what they were compiled from. The calls a piece
        makes through the lookup to more of the apploader's code get pieces too, until none is
        missing. Only with --work, like carry_loaded_code; a piece that doesn't compile is left
        to the program, as before, and isn't tried again for the same library (its .log)."""
        folder = self.hot_folder()
        if not folder:
            return
        hot, dest, ext = folder
        import json
        sys.path.insert(0, TOOLS)
        import disc_loader
        r = subprocess.run([sys.executable, os.path.join(TOOLS, 'disc_loader.py'), '--list', '--image-dir',
                            os.path.join(hot, 'disc'), '--work', os.path.abspath(self.a.work)], cwd=ROOT,
                           env={**self.env, 'RECOMP_GAME': self.a.game}, capture_output=True, text=True,
                           encoding='utf-8', errors='replace')
        if r.returncode:
            print(f'build_game_code: finding the disc\'s apploader code failed (left to the program):\n{r.stderr}',
                  flush=True)
            return
        jobs = json.loads(r.stdout)
        if not jobs:
            return
        os.makedirs(dest, exist_ok=True)
        known = {j['key'] for j in jobs}
        made = total = 0
        while jobs:
            todo = [(j['key'], j['image'], j['release'], j['key'].split('_')[1], j['addr'], j['image_base'],
                     os.path.join(dest, j['key'] + ext)) for j in jobs]
            # (not one built already, or tried: its log is there)
            todo = [t for t in todo if not os.path.exists(t[6]) and not os.path.exists(t[6] + '.log')]
            total += len(todo)
            if todo:
                print(f'build_game_code: compiling {len(todo)} pieces of the disc\'s apploader', flush=True)
            built = self.compile_pieces(todo, "Compiling the disc's apploader", window=False) if todo else []
            made += len(built)
            # what those pieces call through the lookup in the apploader's memory: pieces too
            nxt = []
            for j in jobs:
                piece = os.path.join(dest, j['key'] + ext)
                if not os.path.exists(piece + '.cpp'):
                    continue
                with open(piece + '.cpp', encoding='utf-8') as f:
                    for k in disc_loader.called_jobs(j, f.read()):
                        if k['key'] not in known:
                            known.add(k['key'])
                            nxt.append(k)
            jobs = nxt
        if total:
            print(f'build_game_code: {made} of {total} pieces of the disc\'s apploader compiled '
                  f'({total - made} left to the program)', flush=True)

    def plan(self):
        """Which files a build would compile (tools/build_game_dll.py --plan), or None if
        that failed."""
        self.step += 1
        self.progress(0, 0, "Comparing the game's code with its current build")
        a = self.a
        path = a.out + '.plan.json'
        args = [sys.executable, os.path.join(TOOLS, 'build_game_dll.py'), '--game', a.game, '--out', a.out,
                '--plan', path]
        if a.work:
            args += ['--objs', os.path.join(os.path.abspath(a.work), 'objs')]
        args += variant_args(a)   # (the stamp it reports is the variant a build would make)
        if not self.run(args, "comparing the game's code"):
            return None
        import json
        with open(path, encoding='utf-8') as f:
            return json.load(f)

    def probe(self, install, result):
        """Runs the game for a few seconds with the program, unseen and muted (tools/new_game.py
        --probe), to find the code it loads while running. True: it found some (build again),
        False: nothing new, None: the probe itself failed. A crash of the game here is no
        failure: it leaves a crash report the launcher offers to send."""
        self.step += 1
        self.progress(0, 0, 'Trying the game for a few seconds')
        if not self.run([sys.executable, os.path.join(TOOLS, 'new_game.py'), '--probe', self.a.game,
                         '--exe', self.a.probe_exe, '--data', install, '--no-regenerate', '--result', result],
                        'trying the game'):
            return None
        with open(result, encoding='utf-8') as f:
            return f.readline().strip() == 'changed'


def mark_dumps_used(env, work_root, read_from):
    """The memory dumps the program saved of code a game loads while running (the hub's
    module_dump/<ID>/, runtime/cpu/cpu.cpp), after a build read them. One that this build turned
    into a module (out/<ID>/rso_info.json newer than the dump): its pending.txt becomes
    included.txt, so the launcher stops asking for a build and the probe doesn't count it again.
    One that it read without getting a module from it (tools/rel_dump.py, tools/rso.py: no module
    linked, or none the recipe names): its text goes to unused.txt, since another build would find
    the same; the program doesn't save it again for the same code (runtime/cpu/build_notes.h).
    Before, the launcher asked for a build after every build of such a game. Dumps of releases
    this build didn't read, or saved since the reading began (read_from: Build.generate), stay
    pending. A note that can't be moved stays too: the library is built all the same. Returns a
    sentence for each unused one."""
    hub_games = env.get('RECOMP_HUB_GAMES') or (os.path.dirname(os.path.dirname(work_root))
                                                  if work_root != ROOT else os.path.join(ROOT, 'games'))
    dumps = os.path.join(os.path.dirname(hub_games), 'module_dump')
    if not os.path.isdir(dumps):
        return []
    said = []
    for gid in sorted(os.listdir(dumps)):
        pending = os.path.join(dumps, gid, 'pending.txt')
        info = os.path.join(work_root, 'out', gid, 'rso_info.json')
        # (tools/build_generated.py writes it for every release it reads, after the dumps)
        read = os.path.join(work_root, 'out', gid, 'overrides.txt')
        if not os.path.exists(pending):
            continue
        try:
            made = [os.path.getmtime(os.path.join(dumps, gid, n)) for n in ('mem1_dump.bin', 'mem2_dump.bin')
                    if os.path.exists(os.path.join(dumps, gid, n))]
            if made and os.path.exists(info) and os.path.getmtime(info) >= max(made):
                os.replace(pending, os.path.join(dumps, gid, 'included.txt'))
                print(f'build_game_code: the code {gid} loads while running is in this build now', flush=True)
            elif (os.path.exists(read) and os.path.getmtime(read) >= read_from
                  and max([*made, os.path.getmtime(pending)]) < read_from):
                why = (f"Some code {gid} loads while it runs can't be built in: the memory saved for it holds no "
                       'module the build knows, so that code stays in the slower interpreter')
                print(f'build_game_code: {why}', flush=True)
                said.append(why)
                with open(pending, encoding='utf-8', errors='replace') as f:
                    text = f.read()
                with open(os.path.join(dumps, gid, 'unused.txt'), 'a', encoding='utf-8', newline='\n') as f:
                    f.write(f'{why}.\nThe note saved with it:\n{text.rstrip()}\n\n')
                os.remove(pending)
        except OSError as e:
            print(f"build_game_code: the note of {gid}'s memory dump couldn't be moved, so the hub asks again: {e}",
                  flush=True)
    return said


if __name__ == '__main__':
    sys.exit(main())
