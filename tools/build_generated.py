# SPDX-License-Identifier: GPL-3.0-or-later
"""Makes the generated C++ code of a game: every step from the installed disc to generated/<game>/.

  python tools/build_generated.py [options]
  RECOMP_GAME=<game> python tools/build_generated.py [options]

Without RECOMP_GAME set it runs itself once for every game that has a recipe and installed
data; with RECOMP_GAME set it builds that game only. The code goes to generated/<game>/, with
sources.txt listing the files to compile.

Options:
  --reanalyze            analyse main.dol again even when the saved analysis still matches
  --dsy <path>           name SDK functions from this signature database
  --require-all          fail unless every release of the game is installed (and, across
                         games, stop at the first game that fails)
  --gecko <ID>=<file>    (repeatable) and
  --mod <folder>         (repeatable) are passed on to tools/stage.py

For each installed release, in recipe order:
  - build the SD card image from the install's sd/ folder, if there is one
  - stage main.dol with the enabled patches and codes (tools/stage.py)
  - recompile the .rel/.rso modules for any load address (tools/rel_modules.py)
  - analyse main.dol into out/<id>/functions.json (tools/analyze.py) when its inputs changed:
    the staged main.dol, the function starts known from symbols, maps, module calls and
    what the interpreter ran; functions.dol.sha1 records those inputs
  - recompile the code module linked at one place (tools/modules.py), or work one out from
    a memory dump (tools/rso.py, tools/rel_dump.py)
Then for the whole game: SDK function names, the game addresses (tools/game_addrs.py, when
every release is there), the native layers, the runtime overrides, the return points, the
code itself (tools/recomp.py), the DSP microcode, a coverage report per release
(out/<id>/coverage.txt), the build stamp and the program icon.

SDK names: from a database given with --dsy or RECOMP_TOTALDB, else the recipe's
sdk_names.txt, else tools/data/totaldb.dsy (or out/totaldb.dsy); the reference release is
named by signature (tools/sigdb.py) and the other releases take its names through the region
map. Names only appear in comments and crash reports: the generated code behaves the same
whatever they are.
"""
import hashlib
import json
import os
import subprocess
import sys

TOOLS = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(TOOLS)
sys.path.insert(0, TOOLS)
from recipes import WORK, all_games, recipe_dir   # noqa: E402  (every game with a recipe, as CMake builds them)
import pool                                  # noqa: E402
import code_stamp                            # noqa: E402  (the override scan; the stamp of the inputs)
from code_stamp import scan_overrides       # noqa: E402
from dol import Dol                         # noqa: E402
if os.environ.get('RECOMP_GAME'):
    import dtk_symbols                           # noqa: E402  (a decompilation's symbols)
    import symbol_maps                           # noqa: E402  (.map files: recipe, disc, out/<id>/maps)
    # one game: the per-game modules need RECOMP_GAME to load
    from game_addrs import all_addr_names, load_inc, release_addrs   # noqa: E402
    from regions import REFERENCE, REGIONS, Executable   # noqa: E402
    from game_config import CONFIG, game_file        # noqa: E402
    from stage import stage, report as stage_report  # noqa: E402


def _short(path):
    """Path relative to the repo for printing; as it is when that is impossible (another drive on Windows)."""
    if not os.path.isabs(path):
        return path
    try:
        return os.path.relpath(path, ROOT)
    except ValueError:
        return path


def run(*args):
    print('>', ' '.join(_short(a) for a in args), flush=True)
    # the same Python as this script, from the repo root; a failure stops the build
    subprocess.check_call([sys.executable, *args], cwd=ROOT)


def run_dump_tool(script, region):
    """Runs a tool on a memory dump the program saved by itself. One it can't make a module from (no
    code section, sections apart, the module isn't in it) only leaves that code to the interpreter,
    as before the dump. It used to stop the build, and so every later build of that game too.

    The module of an earlier dump stays, but only whole: a tool that stopped between its files (a full
    drive), now or in a build that was cancelled, leaves the new dump's code beside the old one's
    rso_info.json, whose hash the program would then take that code for. Without rso_info.json
    (which the tools write last) no module is built in, and the next build tries again."""
    files = [region.out('rso_' + n) for n in ('info.json', 'image.bin', 'functions.json')]
    info, image, _ = files

    def state():
        return [(os.stat(p).st_mtime_ns, os.stat(p).st_size) if os.path.exists(p) else None for p in files]

    def whole():
        from rso import fnv1a64
        try:
            with open(info, encoding='utf-8') as fp, open(image, 'rb') as code:
                return json.load(fp)['hash'] == fnv1a64(code.read())
        except (OSError, ValueError, KeyError):   # (no image, or an info file cut short)
            return False
    before = state()
    try:
        run(script, region.game_id)
        if state()[0] != before[0]:
            return   # a new module, complete
    except subprocess.CalledProcessError:
        print('the memory dump gave no module (why is above): that code stays interpreted, the build goes on', flush=True)
    if os.path.exists(info) and (state() != before or not whole()):
        os.remove(info)
        print("the earlier module's files don't belong together any more: left out of this build", flush=True)


def find_dsy():
    """A signature database to name the SDK functions with, asked for on purpose (--dsy,
    RECOMP_TOTALDB), else None: the recipe's sdk_names.txt names them (sdk_names_source)."""
    # a database named on the command line comes first, as given
    if '--dsy' in sys.argv:
        return sys.argv[sys.argv.index('--dsy') + 1]
    dsy = os.environ.get('RECOMP_TOTALDB')
    if dsy and os.path.exists(dsy):
        return dsy
    return None


def sdk_names_source():
    """Where the SDK names come from: a database asked for (find_dsy), else the recipe's
    sdk_names.txt (the names its match recorded: experimental games, tools/new_game.py), else
    the signature database the repo and the build kit carry (tools/data/totaldb.dsy: the
    built-in recipes have no sdk_names.txt, since a match against it gives the same names),
    else a downloaded out/totaldb.dsy. Never a database that merely lies in out/ before the
    recipe's file or the kit's copy: names go into the generated code (comments, the crash
    table), so a build used to come out different on a PC that had once downloaded one (LEGO
    Indiana Jones 2 and Pikmin had every function renamed between two builds of the same
    recipe), and the program's check of a build couldn't know. tools/data/totaldb.dsy is the
    same file wherever the scripts are, so it doesn't have that problem."""
    dsy = find_dsy()
    if dsy:
        return dsy
    names = game_file('sdk_names.txt')
    if os.path.exists(names):
        return names
    for dsy in (os.path.join(TOOLS, 'data', 'totaldb.dsy'), os.path.join(ROOT, 'out', 'totaldb.dsy')):
        if os.path.exists(dsy):
            return dsy
    return names


def translate_names(region):
    """Gives region's functions the SDK names the reference release's matching functions
    have, pairing functions through the region map (tools/region_map.py)."""
    import region_map
    # names from the reference release, keyed by where each function starts
    with open(REFERENCE.out('functions.json')) as fp:
        ref = {f['start']: f.get('sig') for f in json.load(fp)}
    m = region_map.load(region)
    # names for this release's paired functions
    names = {m.func_pairs[a]: n for a, n in ref.items() if n and a in m.func_pairs}
    path = region.out('functions.json')
    with open(path) as fp:
        funcs = json.load(fp)
    for f in funcs:
        if f['start'] in names:
            f['sig'] = names[f['start']]
    with open(path, 'w') as fp:
        json.dump(funcs, fp)
    print(f'{region.game_id}: {len(names)} SDK names taken over from {REFERENCE.game_id}')


def native_layers_for(r):
    """r's SDK library functions named by their code (tools/sdk_libs.py: out/<id>/sdk_libs.txt),
    which of its SDK libraries could be made native (tools/native_layers.py: named, nothing else
    touching their hardware, with what playing reached from native_report.txt:
    out/<id>/native_layers.txt), and the named functions of the ready layers
    (out/<id>/native_names.json), which game_addrs.release_addrs gives the runtime's overrides:
    a native layer's functions replace the game's wherever that layer is ready, by itself."""
    import collections
    import native_layers
    import sdk_libs
    libs = sdk_libs.find(r.dol(), r.out('functions.json'))
    sdk_libs.write_names(libs, r.out('sdk_libs.txt'))
    per = collections.Counter(n.lstrip('_')[:2] for n in libs.values())
    print(f'{r.game_id}: SDK library functions named: {len(libs)} (GX {per["GX"]}, AX {per["AX"]}, '
          f'DSP {per["DS"]}, DVD {per["DV"]}, CARD {per["CA"]}, OS {per["OS"]})')
    layers, other = native_layers.analyse(r.dol(), r.out('functions.json'), libs,
                                          os.path.join(r.data_dir(), 'native_report.txt'))
    with open(r.out('native_layers.txt'), 'w') as fp:
        fp.write(native_layers.report_text(layers, other))
    ready = [l['name'] for l in layers if l['ready']]
    print(f'{r.game_id}: native layers ready: ' + (', '.join(ready) or 'none') +
          f' ({_short(r.out("native_layers.txt"))})')
    # (only functions big enough to be told apart by their code, and of libraries the
    # console has: these names replace the game's functions with the runtime's)
    sizes = {f['start']: (f['end'] - f['start']) // 4 for f in json.load(open(r.out('functions.json')))}
    names = native_layers.ready_names(libs, ready, sizes, CONFIG.get('console', 'gc'),
                                      native_layers.func_blocks(r.dol(), r.out('functions.json')))
    # RECOMP_NATIVE_SKIP=name,name (test aid): leave these out, so the game's own code runs for
    # them (to find which native function a problem comes from)
    for n in filter(None, os.environ.get('RECOMP_NATIVE_SKIP', '').split(',')):
        if names.pop(n.strip(), None) is not None:
            print(f'{r.game_id}: native function left out (RECOMP_NATIVE_SKIP): {n.strip()}')
    with open(r.out('native_names.json'), 'w') as fp:
        json.dump({n: a for n, a in sorted(names.items())}, fp, indent=0)


def native_layers_of(game_id):
    """native_layers_for the program with this ID (a worker's part: pool.each)."""
    native_layers_for(next(r for r in REGIONS if r.game_id == game_id))


def discovered_main(r, dol_bytes):
    """main.dol addresses the program ran in its interpreter (runtime/cpu/discovered.cpp):
    the release's recipe "main_entries", recomp_discovered.txt in the install, or
    recomp_discovered_<id>.txt next to the development program when it ran from a disc
    image. Lines "<address> <kind> lr=<address>"; only addresses inside main.dol's code
    count (a code list's or a module's code can't be recompiled ahead)."""
    text = dtk_symbols.dol_text_sections(dol_bytes)
    # the recipe's copy of such addresses (release "main_entries"), so a fresh checkout
    # splits the same functions as a build that had the file
    found = {a for a in r.main_entries if not a & 3 and any(s <= a < s + n for s, n in text)}
    for path in (os.path.join(r.data_dir(), 'recomp_discovered.txt'),
                 os.path.join(ROOT, 'out', f'recomp_discovered_{r.game_id}.txt')):
        if not os.path.exists(path):
            continue
        for line in open(path, errors='replace'):
            parts = line.split()
            # ("patch" lines: instructions the game changed, not functions; tools/patch_sites.py)
            if len(parts) < 2 or line.startswith('#') or parts[1] == 'patch':
                continue
            try:
                a = int(parts[0], 16)
                lr = next((int(p[3:], 16) for p in parts[2:] if p.startswith('lr=')), 0)
            except ValueError:
                continue
            if not a & 3 and any(s <= a < s + n for s, n in text) and not return_point(dol_bytes, a, lr):
                found.add(a)
    return found


def dol_word(dol_bytes, a):
    """main.dol's word at address a in its code sections (None outside them)."""
    for i in range(7):   # the code sections: file offsets, addresses, sizes
        off, addr, size = (int.from_bytes(dol_bytes[o + 4 * i:o + 4 * i + 4], 'big') for o in (0x00, 0x48, 0x90))
        if size and addr <= a and a + 4 <= addr + size:
            return int.from_bytes(dol_bytes[off + a - addr:off + a - addr + 4], 'big')
    return None


def bl_target(dol_bytes, at):
    """The target of the bl at main.dol's address at (None if it isn't a bl)."""
    w = dol_word(dol_bytes, at)
    if w is None or w >> 26 != 18 or w & 3 != 1:   # bl (not b / ba / bla)
        return None
    off = w & 0x03FFFFFC
    return (at + off - (0x04000000 if off & 0x02000000 else 0)) & 0xFFFFFFFF


def return_points(r, dol_bytes):
    """The return points of main.dol the program ran in its interpreter, reached by longjmp-like
    jumps (recomp_discovered.txt lines the build doesn't make function starts: return_point):
    tools/recomp.py compiles a continuation for each (out/<id>/return_points.json)."""
    text = dtk_symbols.dol_text_sections(dol_bytes)
    out = set()
    for path in (os.path.join(r.data_dir(), 'recomp_discovered.txt'),
                 os.path.join(ROOT, 'out', f'recomp_discovered_{r.game_id}.txt')):
        if not os.path.exists(path):
            continue
        for line in open(path, errors='replace'):
            parts = line.split()
            if len(parts) < 2 or line.startswith('#') or parts[1] not in ('main', 'return'):
                continue
            try:
                a = int(parts[0], 16)
                lr = next((int(p[3:], 16) for p in parts[2:] if p.startswith('lr=')), 0)
            except ValueError:
                continue
            if not a & 3 and any(s <= a < s + n for s, n in text) and \
                    (parts[1] == 'return' or return_point(dol_bytes, a, lr)):
                out.add(a)
    return out


def return_point(dol_bytes, a, lr):
    """main.dol's address a, reached with lr, is a place a call returns to rather than a
    function start: right after a bl, and lr comes after a bl to somewhere else. The
    interpreter reaches such a place when a longjmp-like jump restores a saved lr (Star Wars:
    The Clone Wars' context switch lands on 800064D0, inside the function that saved it), or
    when an exception returns there. Recompiled as a function, its blr would return to the
    jump instead of to the saved lr, so the program keeps interpreting it (older programs
    noted such addresses; runtime/cpu/discovered.cpp no longer does). Code called through
    a pointer (blrl/bctrl) is a function start even right after a bl: Digimon Rumble Arena
    2's constructors, called from a table."""
    if bl_target(dol_bytes, a - 4) is None:
        return False
    caller = bl_target(dol_bytes, lr - 4)
    return caller is not None and caller != a


def bounds_sha(path):
    """SHA-1 of the function bounds (start, end) in the functions.json at path: what the stamp
    functions.dol.sha1 records of the analysis it made. Names and signatures don't count
    (tools/sigdb.py and translate_names write them into the same file later)."""
    with open(path) as fp:
        funcs = json.load(fp)
    return hashlib.sha1(json.dumps(sorted((f['start'], f['end']) for f in funcs)).encode()).hexdigest()


def analysis_stamp(functions_path, want):
    """The text of functions.dol.sha1 for the analysis just written to functions_path: what it
    was made from (want: the staged main.dol, the function starts given, the analysis
    version) and the function bounds it found (bounds_sha)."""
    return f'{want} bounds{bounds_sha(functions_path)}'


def analysis_current(stamp_path, functions_path, want):
    """Whether functions_path is the analysis the stamp at stamp_path records and that is still
    what this build wants. The bounds are checked too: another tool that writes functions.json
    again makes the build analyse again. tools/new_game.py --local (an experimental game's
    recipe made again, e.g. after a tools/sdk_find.py VERSION bump) analyses the install's
    main.dol into the same file without the build's function starts: 4x4 Evolution 2's switch
    cases 801222A0..801222E8 (recomp_discovered.txt) stayed inside their function and were
    interpreted every session, although each build said they were recompiled now (also Animal
    Crossing, Mario Kart Wii, NFS Most Wanted, Rogue Squadron III, Dec 14 2026)."""
    if not (os.path.exists(stamp_path) and os.path.exists(functions_path)):
        return False
    with open(stamp_path) as fp:
        stamp = fp.read().strip()
    return stamp == analysis_stamp(functions_path, want)


def write_if_changed(path, text):
    """Writes text to path unless it is already there (an unchanged file isn't compiled again)."""
    if os.path.exists(path) and open(path, encoding='utf-8').read() == text:
        return
    os.makedirs(os.path.dirname(path), exist_ok=True)
    with open(path, 'w', encoding='utf-8', newline='\n') as fp:
        fp.write(text)


# The recompiled microcode's run function in pieces of about this many words (tools/dsp_recomp.py
# run_blocks): with the DSP's registers kept in host registers (aot/dll_shim), one function for a
# whole microcode took clang minutes to optimize (174 s instead of 37 s for Sunshine's); in
# pieces it builds as fast as before and runs as fast (4.06 ns an instruction at 256 words)
DSP_CHUNK = 256
# and that many pieces in a file: a whole microcode in one was the slowest file of many a game (20 of The Thousand-Year Door's
# 20 seconds with everything else done beside it)
DSP_PIECES = 3


def dsp_microcode(present, gen):
    """The game's DSP microcode, recompiled (the fully native mode, docs/fully-native.md): each
    dsp_ucode/<CRC-32>_<IRAM address>.bin the program saved in a release's install
    (runtime/audio/dsp_ucode_store.h) becomes generated/<game>/dsp/ucode_<CRC-32>.cpp
    (tools/dsp_recomp.py), as does each microcode found in a release's main.dol
    (ucode_m<address>_0000.cpp, dsp_recomp.find_microcode; when another release has a different one at that address, that one's
    name ends in its CRC-32), and dsp/dsp_programs.cpp lists them for the program
    (RecompGame_DspPrograms, runtime/cpu/game_dll.cpp). They are added to sources.txt;
    tools/build_game_dll.py builds the dsp/ folder against runtime/audio/dsp_lle/aot/dll_shim."""
    import dsp_recomp
    import struct
    import zlib
    found = {}
    for r in present:
        d = os.path.join(r.data_dir(), 'dsp_ucode')
        if os.path.isdir(d):
            for n in sorted(os.listdir(d)):
                if n.endswith('.bin') and '_' in n:
                    found.setdefault(n, os.path.join(d, n))
    out = os.path.join(gen, 'dsp')
    names, files = [], []

    def write_microcode(file, words, base, name):
        texts, _ = dsp_recomp.generate(words, base, name, chunk=DSP_CHUNK, apart=DSP_PIECES)
        for k, text in enumerate(texts):
            files.append(f'{file}_{k}.cpp' if k else f'{file}.cpp')
            write_if_changed(os.path.join(out, files[-1]), text)
        names.append(name)

    # and the microcode found in main.dol without running the game (dsp_recomp.find_microcode),
    # so a game's first run has it too: each made from up to a whole instruction RAM, of which
    # the program uses the part the game uploads (aot/dsp_aot.cpp IramLoaded)
    at = {}     # address -> the microcodes found there: two releases can have the same one, or another one, at one address
    for r in present:
        if isinstance(r, Executable):
            continue
        for addr, words in dsp_recomp.find_microcode(Dol(r.dol())):
            words, others = list(words), at.setdefault(addr, [])
            if words in others:
                continue
            tail = f'm{addr:08x}_0000' + (f'_{zlib.crc32(struct.pack(f">{len(words)}H", *words)):08x}' if others else '')
            others.append(words)
            write_microcode(f'ucode_{tail}', words, 0, f'Ucode_{tail}')
    for n, path in sorted(found.items()):
        crc_hex, base_hex = n[:-4].split('_', 1)
        data = open(path, 'rb').read()
        words = [struct.unpack_from('>H', data, i * 2)[0] for i in range(len(data) // 2)]
        name = f'Ucode_{crc_hex}_{base_hex}'
        write_microcode(f'ucode_{crc_hex}_{base_hex}', words, int(base_hex, 16), name)
    lines = ['// Generated by tools/build_generated.py: the recompiled DSP microcode of this game (fully native',
             '// mode), listed for the program (runtime/cpu/game_dll.cpp, audio/dsp_lle/dsp_lle.h).',
             '#include "aot/dsp_aot_view.h"',
             '',
             'namespace DSP::Aot',
             '{']
    lines += [f'extern const FreeProgram {n}_Program;' for n in names]
    lines += [f'extern const FreeProgram2 {n}_Program2;' for n in names]
    lines += ['}', '',
              'static const void* const kPrograms[] = {' + ''.join(f'&DSP::Aot::{n}_Program, ' for n in names) + 'nullptr};',
              '// (with their runs of steps, which end after a mailbox access: aot/dsp_aot_view.h FreeProgram2)',
              'static const void* const kPrograms2[] = {' + ''.join(f'&DSP::Aot::{n}_Program2, ' for n in names) + 'nullptr};',
              '',
              '#ifdef _WIN32',
              'extern "C" __declspec(dllexport) const void* const* RecompGame_DspPrograms3()',
              '#else',
              'extern "C" __attribute__((visibility("default"))) const void* const* RecompGame_DspPrograms3()',
              '#endif',
              '{',
              '    return kPrograms2;',
              '}',
              '',
              '#ifdef _WIN32',
              'extern "C" __declspec(dllexport) const void* const* RecompGame_DspPrograms()',
              '#else',
              'extern "C" __attribute__((visibility("default"))) const void* const* RecompGame_DspPrograms()',
              '#endif',
              '{',
              '    return kPrograms;',
              '}', '']
    write_if_changed(os.path.join(out, 'dsp_programs.cpp'), '\n'.join(lines))
    # into the library: added to the sources recomp.py listed
    src_list = os.path.join(gen, 'sources.txt')
    listed = open(src_list).read().split() if os.path.exists(src_list) else []
    want = [x for x in listed if not x.startswith('dsp/')] + [f'dsp/{f}' for f in files] + ['dsp/dsp_programs.cpp']
    # (files of microcode no longer found stay in the folder unlisted: nothing compiles them)
    with open(src_list, 'w') as fp:
        fp.write(''.join(f'{x}\n' for x in want))
    if names:
        print(f'DSP microcode: {len(names)} recompiled ({", ".join(names)})')


def main():
    """Builds the generated code of the one game RECOMP_GAME names."""
    game = os.environ['RECOMP_GAME']
    args = sys.argv[1:]
    reanalyze = '--reanalyze' in args
    gen = os.path.join(WORK, 'generated', game)

    def tool(name):
        # a sibling script's path, for run()
        return os.path.join(TOOLS, name)

    # 1. which releases are installed
    present, missing = [], []
    for r in REGIONS:
        (present if r.data_dir() else missing).append(r)
    for r in missing:
        print(f"{r.game_id}: skipped, no installed data (looked in the hub's game folder, "
              f"game/{r.game_id} and game/extracted/DATA)")
    if not present:
        sys.exit(f'{game}: no release of this game is installed; install a disc first')
    if missing and '--require-all' in args:
        sys.exit('--require-all: releases not installed: ' + ', '.join(r.game_id for r in missing))

    # 2. each installed release on its own
    analysed = set()   # game IDs analysed in this run
    for r in present:
        os.makedirs(r.out(), exist_ok=True)
        sub = isinstance(r, Executable)

        # SD card image from the install's sd/ folder
        sd = os.path.join(r.data_dir(), 'sd')
        if os.path.isdir(sd) and not sub:
            import sd_image
            sd_image.ensure(sd, os.path.join(r.data_dir(), 'sd.raw'),
                            log=lambda m, r=r: print(f'{r.game_id}: {m}'))

        # staged main.dol, then the modules recompiled for any load address
        staged = stage(r, args)
        stage_report(r, staged)
        run(tool('rel_modules.py'), r.game_id)
        index = r.out('relmods', 'index.json')
        relocatable = False
        if os.path.exists(index):
            with open(index) as fp:
                relocatable = bool(json.load(fp))

        # function starts: symbols (the recipe's, then .map files filling gaps), the calls
        # modules make into main.dol, and what the interpreter ran
        with open(r.dol(), 'rb') as fp:
            dol_bytes = fp.read()
        syms = dtk_symbols.main_symbols(dol_bytes)
        for a, v in symbol_maps.main_symbols(r, dtk_symbols.recipe_folder(), dol_bytes).items():
            if a not in syms or (syms[a][1] is None and v[1]):
                syms[a] = v
        starts = set(syms)
        calls = r.out('relmods', 'dol_calls.json')
        if os.path.exists(calls):
            with open(calls) as fp:
                starts |= set(json.load(fp))
        if not sub:
            found = discovered_main(r, dol_bytes)
            new = found - starts
            if new:
                print(f'{r.game_id}: {len(new)} function starts from what the interpreter ran')
            starts |= found
        starts_path = r.out('analysis_starts.json')
        if starts:
            with open(starts_path, 'w') as fp:
                json.dump(sorted(starts), fp)

        # the analysis key: what the analysis is made from (stored in functions.dol.sha1)
        calls_part = ''
        if starts:
            calls_part = hashlib.sha1(json.dumps(sorted(starts)).encode('utf-8')).hexdigest()
        if syms:
            pairs = sorted((a, v[1]) for a, v in syms.items())
            calls_part += ' ' + hashlib.sha1(json.dumps(pairs).encode('utf-8')).hexdigest()
        want = staged['staged_sha1']
        if calls_part:
            want += ' ' + calls_part
        if any(s.embedded for s in Dol(dol_bytes).sections):
            want += ' embedded-programs'
        import analyze
        import modules
        if analyze.VERSION > 1:
            want += f' analysis{analyze.VERSION}'

        # analyse again when forced or when the saved analysis doesn't match the key
        fj = r.out('functions.json')
        if reanalyze or not analysis_current(r.out('functions.dol.sha1'), fj, want):
            sel = r.sel()
            sel = sel if sel and os.path.exists(sel) else '-'
            run(tool('analyze.py'), r.dol(), sel, fj, *([starts_path] if starts else []))
            if syms:
                with open(fj) as fp:
                    funcs = json.load(fp)
                n = dtk_symbols.apply_names(funcs, {a: v[1] for a, v in syms.items() if v[1]})
                with open(fj, 'w') as fp:
                    json.dump(funcs, fp)
                print(f'{r.game_id}: {n} functions named from symbols')
            with open(r.out('functions.dol.sha1'), 'w') as fp:
                fp.write(analysis_stamp(fj, want) + '\n')
            analysed.add(r.game_id)

        # code modules linked at one place
        info = r.out('rso_info.json')
        spec = r.module()
        mods = r.modules()
        if mods and not all(modules.up_to_date(r, m) for m in mods):
            run(tool('modules.py'), r.game_id)
        if spec:
            if not modules.is_current(info, spec['code_hash']):
                run(tool('modules.py'), r.game_id)
        elif not relocatable and not sub:
            # no entry yet: work one out from a memory dump newer than the last result
            for name, script in (('mem2_dump.bin', 'rso.py'), ('mem1_dump.bin', 'rel_dump.py')):
                dump = r.dump(name)
                if dump and (not os.path.exists(info) or os.path.getmtime(info) < os.path.getmtime(dump)):
                    run_dump_tool(tool(script), r)
            if not os.path.exists(info) and any(x.module() for x in REGIONS):
                print(f'warning: {r.game_id} has no "module" entry in recipe.json, so the code it links '
                      'while running will be interpreted (slow); see docs/adding-a-game.md, "Code modules"')

    # 3. SDK names: the reference release by signature, the others through the region map
    if REFERENCE.game_id in analysed:
        run(tool('sigdb.py'), REFERENCE.dol(), REFERENCE.out('functions.json'), sdk_names_source())
    if REFERENCE in present:
        for r in present:
            if r is REFERENCE or isinstance(r, Executable):
                continue
            if r.game_id in analysed or REFERENCE.game_id in analysed:
                translate_names(r)

    # 4. the game address table, when every release is there
    if not missing:
        run(tool('game_addrs.py'))

    # 5. native layers
    pool.each(native_layers_of, [r.game_id for r in present if os.path.exists(r.out('functions.json'))])

    # 6. runtime overrides and return points
    overrides = scan_overrides()
    listed = set(all_addr_names())
    unlisted = [n for n in overrides if n not in listed]
    if unlisted:
        sys.exit('PPC_OVERRIDE names that no game_addrs.txt lists: ' + ', '.join(unlisted))
    known = {n for n, kind, _ in load_inc() if kind == 'func'}
    for r in present:
        known |= {n for n, kind, a in release_addrs(r, native=True) if kind == 'func' and a}
    kept = [n for n in overrides if n in known]
    print(f'runtime overrides: {len(kept)}')
    for r in present:
        with open(r.out('overrides.txt'), 'w') as fp:
            fp.write('\n'.join(kept))
    for r in present:
        if isinstance(r, Executable):
            continue
        with open(r.dol(), 'rb') as fp:
            dol_bytes = fp.read()
        rps = sorted(return_points(r, dol_bytes))
        with open(r.out('return_points.json'), 'w') as fp:
            json.dump(rps, fp)
        if rps:
            print(f'{r.game_id}: {len(rps)} return points get a continuation')

    # 7. the code
    run(tool('recomp.py'), *(r.game_id for r in present))
    dsp_microcode(present, gen)
    print('this build holds the code of:')
    for r in present:
        print(f'  {r.game_id} {r.name}')

    # 8. coverage per release
    import coverage
    import patch_sites
    import rel_modules
    incomplete = []
    for r in present:
        if isinstance(r, Executable):
            continue
        with open(r.dol(), 'rb') as fp:
            dol_bytes = fp.read()
        fj = r.out('functions.json')
        ran = discovered_main(r, dol_bytes)
        raw = coverage.read_discovered(os.path.join(r.data_dir(), 'recomp_discovered.txt'))
        # modules recompiled for any load address, and the ones that couldn't be linked
        relmods = r.out('relmods')
        entries = patch_sites.module_entries(r)
        done = coverage.relmods_list(relmods)
        modules = {n: (os.path.join(relmods, n), entries.get(n, ()))
                   for n in done if os.path.exists(os.path.join(relmods, n, 'info.json'))}
        # (the last: modules the game links at one fixed address every time)
        cov, mods, fixed = coverage.analyse_release(Dol(r.dol()), coverage.load_functions(fj), ran, raw - ran - return_points(r, dol_bytes),
                                                    modules, os.path.dirname(fj), raw)
        files = rel_modules.wanted_files(r)
        not_linked = [f for f, n in zip(files, rel_modules.module_names(files)) if n not in mods]
        path = r.out('coverage.txt')
        with open(path, 'w') as fp:
            fp.write(coverage.report(cov)
                     + '\n'.join(coverage.modules_report(mods, not_linked)) + '\n'
                     + '\n'.join(coverage.modules_report(fixed, title='Code modules (linked at a fixed address)')) + '\n')
        print(f'{r.game_id}: {len(cov["unaccounted"])} unaccounted words, '
              f'{len(cov["discovered_missing"])} of {cov["discovered"]} interpreted addresses not recompiled, '
              f'{len(cov["dynamic_jumps"])} dynamic jumps ({_short(path)})')
        if mods or not_linked:
            print(f'{r.game_id}: modules: {len(mods)} recompiled, {len(not_linked)} not linked, '
                  f'{sum(len(m["unaccounted"]) for m in mods.values())} unaccounted words')
        if fixed:
            print(f'{r.game_id}: fixed-address modules: {len(fixed)}, '
                  f'{sum(len(m["unaccounted"]) for m in fixed.values())} unaccounted words, '
                  f'{sum(len(m["discovered_missing"]) for m in fixed.values())} interpreted entries not recompiled')
        if not (coverage.strict_ok(cov) and coverage.modules_ok(mods, not_linked) and coverage.modules_ok(fixed)):
            incomplete.append(r.game_id)
    if incomplete and os.environ.get('RECOMP_NATIVE') == '1':
        sys.exit('fully native build, but code is left out of ' + ', '.join(incomplete)
                 + ' (see out/<id>/coverage.txt)')

    # 9. build stamp
    code_stamp.write_gen(game, gen)

    # 10. the program icon, from the reference release when it is installed
    import game_icon
    source = REFERENCE if REFERENCE in present else present[0]
    try:
        w, h = game_icon.write_icon(source.data_dir(), os.path.join(gen, 'icon'), CONFIG.get('icon'))
        print(f'icon: {w}x{h} from {source.game_id}')
    except (game_icon.IconError, KeyError, ValueError, OSError) as e:
        print(f'no icon: {e}')


if __name__ == '__main__':
    if '-h' in sys.argv or '--help' in sys.argv:
        print(__doc__)
    elif os.environ.get('RECOMP_GAME'):
        main()
    else:
        # every game with installed data: one run each
        for g in all_games():
            print(f'=== {g}', flush=True)
            r = subprocess.call([sys.executable, __file__, *sys.argv[1:]], cwd=ROOT,
                                env={**os.environ, 'RECOMP_GAME': g})
            if r and '--require-all' in sys.argv:
                sys.exit(r)
