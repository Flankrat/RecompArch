"""Regenerate the recompiled C++ sources of every game and release whose inputs are here.

  python tools/build_generated.py [--reanalyze] [--dsy PATH] [--require-all] [--gecko <game ID>=<file> ...]
      every game with a recipe with installed data (one run per game)
  RECOMP_GAME=<game> python tools/build_generated.py [...]
      that game only

Per game, the code goes to generated/<game>/, with sources.txt (the files to compile, heaviest
first). tools/build_game_dll.py compiles them into the game's code library, which the program
loads (CMake does that for every game with generated code; the launcher, through
tools/build_game_code.py, on a player's PC).

The releases and where their inputs go are listed in recipes/<console>/<game>/recipe.json (RECOMP_GAME,
tools/game_config.py; tools/regions.py) (game/<id>/ or
game/extracted/DATA, out/<id>/mem2_dump.bin). For each one: staging (tools/stage.py: a copy of the installed
main.dol with the enabled Gecko codes baked in, out/<id>/staging/main.dol; the install is
never changed; --gecko <game ID>=<file> adds a code file), function analysis (cached in
out/<id>/functions.json, redone when the staged main.dol changes), the HOME menu module (tools/rso.py, when there is a MEM2 dump), a linked .rel module (tools/rel_dump.py, when there is a MEM1 dump), the recipe's
modules that take turns at one place (tools/modules.py, those not linked yet),
the override scan of runtime/ (PPC_OVERRIDE), then code generation of all of them in one
run into generated/ (tools/recomp.py: the functions the releases share are generated once;
files are only rewritten when their content changes). With every release here it also
refreshes recipes/<console>/<game>/game_addrs.inc (tools/game_addrs.py). Last, the program's icon from the
game's own banner goes to generated/<game>/icon/ (tools/game_icon.py; the recipe's "icon" picks the pictures
when the automatic choice is wrong). Code mods (--mod <folder>, tools/stage.py) are built in too: their
main.dol changes, C++ hooks and modded code modules. The game's code library contains the code of the
releases generated here; --require-all stops unless that is all of them (releases).

SDK function names only matter for tools/xref.py, reports and tools/sdk_find.py (which
compares a new game with the analysed ones); the generated code is the same without them. They come from recipes/<console>/<game>/sdk_names.txt (recorded from a match
against Dolphin's signature database), or, to rematch, from a totaldb.dsy given with
--dsy or the RECOMP_TOTALDB environment variable; out/totaldb.dsy (tools/new_game.py downloads it)
is only used for a recipe without an sdk_names.txt, so whether a copy happens to lie there never
changes a build. The other releases get the USA names of the matching functions. Dolphin is not
needed.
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
    subprocess.check_call([sys.executable, *args], cwd=ROOT)


def find_dsy():
    """A signature database to name the SDK functions with, asked for on purpose (--dsy,
    RECOMP_TOTALDB), else None: the recipe's sdk_names.txt names them (sdk_names_source)."""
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
    """SDK names for another release: the reference release's names of the same functions."""
    import region_map
    ref = {f['start']: f.get('sig') for f in json.load(open(REFERENCE.out('functions.json')))}
    m = region_map.load(region)
    names = {m.func_pairs[a]: n for a, n in ref.items() if n and a in m.func_pairs}
    path = region.out('functions.json')
    funcs = json.load(open(path))
    for f in funcs:
        if f['start'] in names:
            f['sig'] = names[f['start']]
    json.dump(funcs, open(path, 'w'))
    print(f'{region.game_id}: {len(names)} SDK names from {REFERENCE.game_id}')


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
# run_chunked): with the DSP's registers kept in host registers (aot/dll_shim), one function for a
# whole microcode took clang minutes to optimize (174 s instead of 37 s for Sunshine's); in
# pieces it builds as fast as before and runs as fast (4.06 ns an instruction at 256 words)
DSP_CHUNK = 256


def dsp_microcode(present, gen):
    """The game's DSP microcode, recompiled (the fully native mode, docs/fully-native.md): each
    dsp_ucode/<CRC-32>_<IRAM address>.bin the program saved in a release's install
    (runtime/audio/dsp_ucode_store.h) becomes generated/<game>/dsp/ucode_<CRC-32>.cpp
    (tools/dsp_recomp.py --freestanding), as does each microcode found in a release's main.dol
    (ucode_m<address>_0000.cpp, dsp_recomp.find_microcode), and dsp/dsp_programs.cpp lists them for the program
    (RecompGame_DspPrograms, runtime/cpu/game_dll.cpp). They are added to sources.txt;
    tools/build_game_dll.py builds the dsp/ folder against runtime/audio/dsp_lle/aot/dll_shim."""
    import dsp_recomp
    import struct
    found = {}
    for r in present:
        d = os.path.join(r.data_dir(), 'dsp_ucode')
        if os.path.isdir(d):
            for n in sorted(os.listdir(d)):
                if n.endswith('.bin') and '_' in n:
                    found.setdefault(n, os.path.join(d, n))
    out = os.path.join(gen, 'dsp')
    names = []
    # and the microcode found in main.dol without running the game (dsp_recomp.find_microcode),
    # so a game's first run has it too: each made from up to a whole instruction RAM, of which
    # the program uses the part the game uploads (aot/dsp_aot.cpp IramLoaded)
    for r in present:
        if isinstance(r, Executable):
            continue
        for addr, words in dsp_recomp.find_microcode(Dol(r.dol())):
            name = f'Ucode_m{addr:08x}_0000'
            text, _ = dsp_recomp.generate(words, 0, name, freestanding=True, chunk=DSP_CHUNK)
            write_if_changed(os.path.join(out, f'ucode_m{addr:08x}_0000.cpp'), text)
            names.append(name)
    for n, path in sorted(found.items()):
        crc_hex, base_hex = n[:-4].split('_', 1)
        data = open(path, 'rb').read()
        words = [struct.unpack_from('>H', data, i * 2)[0] for i in range(len(data) // 2)]
        name = f'Ucode_{crc_hex}_{base_hex}'
        text, _ = dsp_recomp.generate(words, int(base_hex, 16), name, freestanding=True, chunk=DSP_CHUNK)
        write_if_changed(os.path.join(out, f'ucode_{crc_hex}_{base_hex}.cpp'), text)
        names.append(name)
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
              '// (with their runs of steps: aot/dsp_aot_view.h FreeProgram2)',
              'static const void* const kPrograms2[] = {' + ''.join(f'&DSP::Aot::{n}_Program2, ' for n in names) + 'nullptr};',
              '',
              '#ifdef _WIN32',
              'extern "C" __declspec(dllexport) const void* const* RecompGame_DspPrograms2()',
              '#else',
              'extern "C" __attribute__((visibility("default"))) const void* const* RecompGame_DspPrograms2()',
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
    want = [x for x in listed if not x.startswith('dsp/')] + [f'dsp/ucode_{n[len("Ucode_"):]}.cpp' for n in names] + ['dsp/dsp_programs.cpp']
    # (files of microcode no longer found stay in the folder unlisted: nothing compiles them)
    with open(src_list, 'w') as fp:
        fp.write(''.join(f'{x}\n' for x in want))
    if names:
        print(f'DSP microcode: {len(names)} recompiled ({", ".join(names)})')


def modules_up_to_date(r, m):
    """One of the release's "modules" is in out/<id>/modules/<name>/ with the recipe's hash."""
    path = r.out('modules', m['name'], 'info.json')
    if not os.path.exists(path):
        return False
    cur = json.load(open(path))
    return cur.get('source') == 'recipe' and f'{cur.get("hash", 0):016x}' == m['code_hash'].lower()


def main():
    present = [r for r in REGIONS if r.data_dir()]
    missing = [r for r in REGIONS if r not in present]
    for r in missing:
        print(f'{r.game_id} ({r.name}): no game data in games/<game>/game/{r.game_id}, game/{r.game_id} '
                  'or game/extracted/DATA, skipped')
    if not present:
        sys.exit(f'{os.environ["RECOMP_GAME"]}: no game data: install a disc first (see README)')
    if missing and '--require-all' in sys.argv:
        sys.exit('--require-all: ' + ', '.join(r.game_id for r in missing) + ' missing')

    reanalyze = '--reanalyze' in sys.argv
    analyzed = []
    for r in present:
        os.makedirs(r.out(), exist_ok=True)
        # another program on a release's disc (recipe "executables", tools/regions.py
        # Executable): its DOL (out of its .tgc) is staged and analysed like main.dol, with the
        # modules on its .tgc's own disc; the release's SD card and interpreter notes are the
        # release's own
        sub = isinstance(r, Executable)
        # a release with SD card files (Project+, sd/): the card image the program reads
        # (tools/sd_image.py; remade only when sd/ changed)
        sd = os.path.join(r.data_dir(), 'sd')
        if os.path.isdir(sd) and not sub:
            import sd_image
            sd_image.ensure(sd, os.path.join(r.data_dir(), 'sd.raw'), log=lambda s: print(f'{r.game_id}: {s}'))
        # the recompiler works on a staged copy of main.dol (patches applied); the install
        # itself is never changed (tools/stage.py)
        staged = stage(r, sys.argv[1:])
        stage_report(r, staged)
        # every .rel module of the install no "module"/"modules" entry names, recompiled for
        # any load address (the game puts them wherever its memory allows):
        # tools/rel_modules.py, which skips the ones already done. With them there is no
        # memory dump to take. First, because the main.dol addresses they call are function
        # starts for the analysis below (relmods/dol_calls.json). Another program's own
        # modules too: those on its .tgc's own disc (the Wind Waker demo's on Zelda:
        # Collector's Edition), which used to be interpreted.
        run(os.path.join(TOOLS, 'rel_modules.py'), r.game_id)
        relocatable = os.path.exists(r.out('relmods', 'index.json')) and json.load(open(r.out('relmods', 'index.json')))
        # More function starts for the analysis: the main.dol addresses the modules call
        # (relmods/dol_calls.json), and a decompilation's symbols (recipe "symbols",
        # tools/dtk_symbols.py), which also name the functions
        dol_bytes = open(r.dol(), 'rb').read()
        syms = dtk_symbols.main_symbols(dol_bytes)
        # symbol maps (recipe, disc, out/<id>/maps/; tools/symbol_maps.py): where the
        # decompilation's symbols have no name or no entry
        for a, v in symbol_maps.main_symbols(r, dtk_symbols.recipe_folder(), dol_bytes).items():
            if a not in syms or (syms[a][1] is None and v[1]):
                syms[a] = v
        dol_calls = r.out('relmods', 'dol_calls.json')
        starts = set(json.load(open(dol_calls))) if os.path.exists(dol_calls) else set()
        starts |= set(syms)
        # and main.dol code the program ran in its interpreter (it notes each one in the
        # install's recomp_discovered.txt and tells the player to rebuild)
        found = discovered_main(r, dol_bytes) if not sub else set()
        if found - starts:
            print(f'{r.game_id}: {len(found - starts)} functions the program ran in its interpreter '
                  '(recipe main_entries, recomp_discovered.txt) are recompiled now')
        starts |= found
        starts_path = r.out('analysis_starts.json')
        if starts:
            with open(starts_path, 'w') as fp:
                json.dump(sorted(starts), fp)
        calls_sha = hashlib.sha1(json.dumps(sorted(starts)).encode()).hexdigest() if starts else ''
        if syms:
            # the names too (from any of the sources above)
            calls_sha += ' ' + hashlib.sha1(json.dumps(sorted((a, n) for a, (_, n) in syms.items())).encode()).hexdigest()
        # functions.json is redone when the staged main.dol (or those addresses) differs from
        # the one it was made from (an analysis from before staging existed was made from the
        # install)
        want = staged['staged_sha1'] + (f' {calls_sha}' if calls_sha else '')
        # a main.dol that holds a program the game runs from its virtual memory (tools/dol.py
        # embedded_dol, Rogue Squadron II and III): analysed again by a build from before
        # that program's code was found
        if any(sec.embedded for sec in Dol(dol_bytes).sections):
            want += ' embedded-programs'
        # and by a build from before an analysis change that moves function bounds
        # (tools/analyze.py VERSION; 2: the get-PC idiom, find_getpc)
        import analyze
        if analyze.VERSION > 1:
            want += f' analysis{analyze.VERSION}'
        stamp_path = r.out('functions.dol.sha1')
        if reanalyze or not analysis_current(stamp_path, r.out('functions.json'), want):
            # the disc's symbol table names functions; '-' when the game has none
            sel = r.sel() if r.sel() and os.path.exists(r.sel()) else '-'
            run(os.path.join(TOOLS, 'analyze.py'), r.dol(), sel, r.out('functions.json'),
                *([starts_path] if starts else []))
            if syms:
                funcs = json.load(open(r.out('functions.json')))
                n = dtk_symbols.apply_names(funcs, {a: nm for a, (_, nm) in syms.items() if nm})
                json.dump(funcs, open(r.out('functions.json'), 'w'))
                print(f'{r.game_id}: {n} functions named from symbols (decompilation, symbol maps)')
            with open(stamp_path, 'w') as fp:
                fp.write(analysis_stamp(r.out('functions.json'), want) + '\n')
            analyzed.append(r)
        # a run-time linked module (one slot). Listed in the recipe: linked from the install
        # every build (tools/modules.py; stops the build if it doesn't match the recipe's
        # hash). Otherwise from a memory dump, if there is one: Black Knight's HOME menu .rso
        # (MEM2, tools/rso.py) or a .rel module (MEM1, tools/rel_dump.py)
        info = r.out('rso_info.json')
        spec = r.module()
        # several modules that take turns at one place (recipe "modules"): tools/modules.py
        # links and analyses the ones that aren't in out/<id>/modules/ yet with their hash
        if r.modules() and not all(modules_up_to_date(r, m) for m in r.modules()):
            run(os.path.join(TOOLS, 'modules.py'), r.game_id)
        if spec:
            cur = json.load(open(info)) if os.path.exists(info) else {}
            if cur.get('source') != 'recipe' or f'{cur.get("hash", 0):016x}' != spec['code_hash'].lower():
                run(os.path.join(TOOLS, 'modules.py'), r.game_id)
        elif not relocatable and not sub:
            # the dump: taken by hand into out/<id>/, or saved by the program itself into
            # out/module_dump/<id>/ when it ran such code (Region.dump). The tools also save
            # the release's module entry (out/<id>/module.json), so later builds link the
            # module from the disc like a recipe entry.
            for dump_name, tool in (('mem2_dump.bin', 'rso.py'), ('mem1_dump.bin', 'rel_dump.py')):
                dump = r.dump(dump_name)
                if dump and (not os.path.exists(info) or os.path.getmtime(info) < os.path.getmtime(dump)):
                    run(os.path.join(TOOLS, tool), r.game_id)
            # another release of this game has a module: this one surely does too, and
            # without its recipe entry it runs in the interpreter (slow)
            if not os.path.exists(info) and any(o.module() for o in REGIONS):
                print(f'WARNING: {r.game_id} ({r.name}) has no "module" in recipe.json: its run-time '
                      'linked code will be interpreted (slow). See docs/adding-a-game.md, "Code modules".')
    if REFERENCE in analyzed:
        # SDK names: rematch with a given totaldb.dsy, else the recorded names
        run(os.path.join(TOOLS, 'sigdb.py'), REFERENCE.dol(), REFERENCE.out('functions.json'),
            sdk_names_source())
    if REFERENCE in present:
        for r in present:
            # (another program shares little code with the reference: tools/game_addrs.py finds
            # its SDK functions by themselves)
            if r is not REFERENCE and not isinstance(r, Executable) and (r in analyzed or REFERENCE in analyzed):
                translate_names(r)
    if not missing:
        run(os.path.join(TOOLS, 'game_addrs.py'))
    # the native layers ready for each release (out/<id>/native_layers.txt, native_names.json:
    # before the overrides below, which take the ready layers' functions). Another program on
    # the disc (Executable: the Collector's Edition games) too: it has its own copy of the SDK,
    # which the 12 or so names tools/sdk_find.py gives it left running against the hardware
    # (the multi pack's Ocarina, 518 library functions named this way, every layer ready)
    for r in present:
        if os.path.exists(r.out('functions.json')):
            native_layers_for(r)

    # the runtime overrides functions of every game; this game's code only forwards the ones
    # it has (Zero Gravity has no Wii Remote sword code, Black Knight no GameCube pad)
    ovr_all = scan_overrides()
    names_everywhere = set(all_addr_names())
    unknown = [n for n in ovr_all if n not in names_everywhere]
    if unknown:
        sys.exit('PPC_OVERRIDE of names that no recipes/<console>/<game>/game_addrs.txt lists: ' + ', '.join(unknown))
    # (with what each release's own SDK search fills in, game_addrs.release_addrs)
    known = {name for name, kind, _ in load_inc() if kind == 'func'}
    for r in present:
        known |= {name for name, kind, a in release_addrs(r, native=True) if kind == 'func' and a}
    ovr = [n for n in ovr_all if n in known]
    print(f'{len(ovr)} runtime overrides')
    for r in present:
        with open(r.out('overrides.txt'), 'w') as fp:
            fp.write('\n'.join(ovr))
        # the return points to compile continuations for (return_points)
        if not isinstance(r, Executable):
            rps = sorted(return_points(r, open(r.dol(), 'rb').read()))
            with open(r.out('return_points.json'), 'w') as fp:
                json.dump(rps, fp)
            if rps:
                print(f'{r.game_id}: {len(rps)} return points reached by longjmp-like jumps: continuations')
    # all releases in one run: the code of the functions they share is generated once
    run(os.path.join(TOOLS, 'recomp.py'), *(r.game_id for r in present))
    # the DSP microcode the game uploaded while it was played (runtime/audio/dsp_ucode_store.h:
    # <install>/dsp_ucode/*.bin), recompiled into the game's library (fully native mode)
    dsp_microcode(present, os.path.join(WORK, 'generated', os.environ['RECOMP_GAME']))
    print('releases in this build: ' + ', '.join(f'{r.game_id} ({r.name})' for r in present))
    # how complete the recompiled code is (tools/coverage.py): out/<id>/coverage.txt. The
    # experimental fully native build (RECOMP_NATIVE=1, tools/build_game_code.py --native)
    # stops here when code is left out: words of main.dol's code no function holds, or an
    # address the interpreter ran while playing (recomp_discovered.txt) that still isn't a
    # function start
    import coverage
    incomplete = []
    for r in present:
        if isinstance(r, Executable):
            continue
        # what the interpreter ran (as the analysis was given it, discovered_main), and the
        # rest of the file's main.dol addresses: return points a longjmp-like jump reached,
        # which stay interpreted (not function starts: see discovered_main)
        dol_bytes = open(r.dol(), 'rb').read()
        ran = discovered_main(r, dol_bytes)
        raw = coverage.read_discovered(os.path.join(r.data_dir(), 'recomp_discovered.txt'))
        # (the return points with a continuation compiled are covered: return_points)
        cov = coverage.analyse(Dol(r.dol()), coverage.load_functions(r.out('functions.json')), ran,
                               return_points=raw - ran - return_points(r, dol_bytes))
        # the code modules recompiled for any load address (tools/rel_modules.py), counted the
        # same way; a module that didn't link runs in the interpreter, which the fully native
        # build doesn't allow either
        import patch_sites
        import rel_modules
        relmods = r.out('relmods')
        entries = patch_sites.module_entries(r)
        done = coverage.relmods_list(relmods)
        mods = {n: coverage.analyse_module(os.path.join(relmods, n), entries.get(n, ()))
                for n in done if os.path.exists(os.path.join(relmods, n, 'info.json'))}
        files = rel_modules.wanted_files(r)
        not_linked = [p for p, n in zip(files, rel_modules.module_names(files)) if n not in mods]
        # and the modules that always load at one place (tools/modules.py), with what the
        # interpreter ran inside them
        fixed = coverage.fixed_modules(os.path.dirname(r.out('functions.json')), raw)
        with open(r.out('coverage.txt'), 'w') as fp:
            fp.write(coverage.report(cov))
            fp.write('\n'.join(coverage.modules_report(mods, not_linked)) + '\n')
            fp.write('\n'.join(coverage.modules_report(fixed, title='Code modules loaded at one place')) + '\n')
        print(f'{r.game_id}: coverage: {len(cov["unaccounted"])} code words outside functions, '
              f'{len(cov["discovered_missing"])} of {cov["discovered"]} interpreted addresses not recompiled, '
              f'{len(cov["dynamic_jumps"])} dynamic jumps ({_short(r.out("coverage.txt"))})')
        if mods or not_linked:
            print(f'{r.game_id}: modules: {len(mods)} recompiled, {len(not_linked)} not linked, '
                  f'{sum(len(m["unaccounted"]) for m in mods.values())} code words outside functions')
        if fixed:
            print(f'{r.game_id}: modules at one place: {len(fixed)}, '
                  f'{sum(len(m["unaccounted"]) for m in fixed.values())} code words outside functions, '
                  f'{sum(len(m["discovered_missing"]) for m in fixed.values())} interpreted addresses not recompiled')
        if not (coverage.strict_ok(cov) and coverage.modules_ok(mods, not_linked) and coverage.modules_ok(fixed)):
            incomplete.append(r.game_id)
    if incomplete and os.environ.get('RECOMP_NATIVE') == '1':
        sys.exit('fully native build: code left out in ' + ', '.join(incomplete) + ' (see coverage.txt)')
    # what this code was made from (tools/code_stamp.py): the library carries it, and the
    # launcher offers a new build when the program was made from other scripts or recipes
    code_stamp.write_gen(os.environ['RECOMP_GAME'], os.path.join(WORK, 'generated', os.environ['RECOMP_GAME']))

    # the game's icon from the game itself (tools/game_icon.py): the first release's banner,
    # into generated/<game>/icon/ (not committed: it is the game's picture; build_game_dll.py
    # puts it next to the library). A game without one keeps the default icon.
    import game_icon
    out = os.path.join(WORK, 'generated', os.environ['RECOMP_GAME'], 'icon')
    src = REFERENCE if REFERENCE in present else present[0]
    try:
        w, h = game_icon.write_icon(src.data_dir(), out, CONFIG.get('icon'))
        print(f'icon: from {src.game_id}\'s {w}x{h} picture ({_short(out)})')
    except (game_icon.IconError, KeyError, ValueError, OSError) as e:
        print(f'icon: none ({e})')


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
