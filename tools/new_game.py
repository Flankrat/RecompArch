# SPDX-License-Identifier: GPL-3.0-or-later
"""Makes the recipe for a GameCube or Wii game from its installed disc.

  python tools/new_game.py game/<game ID> [--name SHORT] [--title "TITLE"] [--app-name NAME]
                           [--dsy totaldb.dsy] [--no-download] [--recipe-dir DIR] [--force]
  python tools/new_game.py games/<folder>/game/<game ID> --local
  python tools/new_game.py --probe <game> [--seconds 20] [--exe <program>] [--data <install>]
                           [--no-regenerate] [--result <file>]
  python tools/new_game.py --modules <game> <program log> [--folder files/rel]
  python tools/new_game.py --help

First install the disc (out/recomparch_install <image> game/<game ID>, or the launcher). This
then writes recipes/<console>/<SHORT>/:

  recipe.json      title (the disc banner's, or --title), console, standalone program name
                   (--app-name; default: "RecompArch_" + the title in CamelCase), the release, the
                   disc's symbol table if it has one (files/*.sel)
  releases.inc     the release with the console settings of its region (from the game ID)
  files_<id>.inc   the install's file list (tools/gen_file_manifest.py)
  sdk_names.txt    the SDK functions Dolphin's signature database names (tools/sigdb.py)
  game_addrs.txt   the SDK functions and the variable the runtime needs, found by comparing
                   with the games that already have a recipe (tools/sdk_find.py); each line
                   says how it was found
  hooks.json, mod_regions.inc   empty / the release's region names

It analyses main.dol first (tools/analyze.py -> out/<id>/functions.json) and names the SDK
functions with Dolphin's signature database: --dsy, RECOMP_TOTALDB or out/totaldb.dsy, which is
downloaded from Dolphin's repository the first time (--no-download: skip the names; the
comparison then has less to go on). SHORT is the recipe folder name (default: from the
title); it names generated/<SHORT>/ and RECOMP_GAME.

What is left for a person, printed at the end: lines marked "(check)" (a position match
without the same code), "????????" (a required one not found: tools/game_addrs.py stops
until it is filled in) and commented "possible" ones. Then:
  RECOMP_GAME=<SHORT> python tools/build_generated.py, and build -DRECOMP_GAMES=<SHORT>.

--probe: after the first build, runs the program for 20 seconds (--seconds), hidden (no
window, no sound, no real controllers: the program's --hidden), with an empty save folder, pressing A now and then, and reads its log: code modules
the game links soon after it starts are added to the recipe (many at one place as with
--modules; one through the memory dump the program saves by itself), interpreted code and
crash reports are listed, and tools/build_generated.py is run when something changed (then
rebuild and probe again until nothing is missing). The program: out/<app_name> or
build/pkg-<game>/out/, or --exe.

--modules: a game that links many code modules at one place (one .rel per area, as
Thousand-Year Door): after one run of the program, its log has "linked module id N at
<base>, bss <size>, sections ..." lines (the .bss address is among the sections); this
writes a "modules" entry for every .rel of the install's folder (default files/rel), linked
there, into the recipe (tools/modules.py --rel-entries does the linking). A game with one
module needs nothing: the program saves a memory dump by itself and
tools/build_generated.py makes the entry (docs/adding-a-game.md).

--recipe-dir writes the files to another folder (to compare with a recipe written by hand).

--local: an experimental game on a player's PC (runtime/install/local_games.h), run by the
launcher's build (tools/build_game_code.py --new-game) for a disc the program has no recipe
for, installed in the hub's games/<folder>/game/<ID>/. The recipe goes to games/<folder>/recipe/
(tools/recipes.py finds it there), named "x" + the game ID's first four characters, program
name RecompArch_<folder>. Nothing is downloaded (the signature database is the build kit's,
tools/data/totaldb.dsy, if it has one); the player's other games built in the hub are the
references; what isn't found is left out instead of stopping the build; no releases.inc or
file list (the program makes the release from the disc). Another revision of a disc that has
a recipe (its install's recomparch_release.txt names a variant ID, R8PEV1) gets the recipe
"x" + that ID, and that recipe's addresses and controls where they fit (tools/variant_recipe.py).
"""
import json
import os
import re
import shutil
import struct
import subprocess
import sys
import urllib.request

TOOLS = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, TOOLS)
from recipes import APP_PREFIX, HUB_GAMES, ROOT, WORK, display_path, recipe_dirs   # noqa: E402

DSY_URL = 'https://raw.githubusercontent.com/dolphin-emu/dolphin/master/Data/Sys/totaldb.dsy'
WII_MAGIC, GC_MAGIC = 0x5D1C9EA3, 0xC2339F3D
# region letter of the game ID -> (name, console settings: area, model, code, video, game,
# country), as in the hand-written recipes; a GameCube game doesn't read them
REGIONS = {
    'E': ('USA', ('USA', 'RVL-001(USA)', 'LU', 'NTSC', 'US', 0x31)),
    'J': ('Japan', ('JPN', 'RVL-001(JPN)', 'LJ', 'NTSC', 'JP', 0x01)),
    'K': ('Korea', ('KOR', 'RVL-001(KOR)', 'LKM', 'NTSC', 'KR', 0x88)),
}
EUROPE = ('Europe', ('EUR', 'RVL-001(EUR)', 'LEH', 'PAL', 'EU', 0x6E))   # P D F S I X Y ...
# names a mod's mod.ini may use instead of a game ID, per region
MOD_REGION_NAMES = {'USA': ('USA', 'US', 'NTSC-U'), 'Europe': ('EUROPE', 'EUR', 'EU', 'PAL'),
                    'Japan': ('JAPAN', 'JPN', 'JP', 'NTSC-J'), 'Korea': ('KOREA', 'KOR', 'KR')}


def run(*args, env=None):
    print('>', ' '.join(display_path(a) if os.path.isabs(a) else a for a in args), flush=True)
    subprocess.check_call([sys.executable, *args], cwd=ROOT, env=env)


# ---------------------------------------------------------------- the disc
def read_disc(data):
    """(game ID, console, title) from an install's sys/boot.bin and the banner."""
    boot = open(os.path.join(data, 'sys', 'boot.bin'), 'rb').read(0x400)
    gid = boot[:6].decode('ascii')
    wii, gc = struct.unpack_from('>II', boot, 0x18)
    console = 'wii' if wii == WII_MAGIC else 'gc' if gc == GC_MAGIC else None
    if console is None:
        sys.exit(f'{data}: sys/boot.bin is not a GameCube or Wii disc header')
    title = boot[0x20:0x400].split(b'\0')[0].decode('shift_jis' if gid[3] == 'J' else 'latin1', 'replace').strip()
    bnr = os.path.join(data, 'files', 'opening.bnr')
    if os.path.exists(bnr):
        b = open(bnr, 'rb').read()
        try:
            if b[:4] in (b'BNR1', b'BNR2'):
                # GameCube banner: long name at 0x1860 (64 bytes); BNR2 holds one per language
                name = b[0x1860:0x18A0].split(b'\0')[0].decode('shift_jis' if gid[3] == 'J' else 'latin1').strip()
                title = name or title
            elif b[0x40:0x44] == b'IMET':
                # Wii banner: names in 10 languages, 84 bytes of UTF-16 each; English is the second
                lang = 0 if gid[3] == 'J' else 1
                name = b[0x5C + lang * 84:0x5C + (lang + 1) * 84].decode('utf-16-be').split('\0')[0].strip()
                title = name or title
        except UnicodeDecodeError:
            pass
    # one line of plain text: it goes into the recipe's files, some of which are read line by line
    title = ' '.join(''.join(c if c.isprintable() else ' ' for c in title).split())
    return gid, console, title


def short_name(title):
    """Recipe folder name from the title: lower-case letters and digits, at most 24."""
    s = re.sub(r'[^a-z0-9]', '', title.lower())
    return s[:24] or 'game'


def app_name(title):
    """Program name from the title: "RecompArch_" + its letters and digits in CamelCase (the
    games' programs carry RecompArch's name since Dec 2026, e.g. RecompArch_BlackKnight; the
    part after "RecompArch_" is the game's folder in the hub, recipes.hub_folder)."""
    words = re.findall(r'[A-Za-z0-9]+', title)
    return APP_PREFIX + ''.join(w[:1].upper() + w[1:].lower() if w.isupper() and len(w) > 2 else w[:1].upper() + w[1:] for w in words)


def region_of(gid):
    return REGIONS.get(gid[3], EUROPE)


# ---------------------------------------------------------------- analysis
def find_dsy(args):
    if '--dsy' in args:
        return args[args.index('--dsy') + 1]
    env = os.environ.get('RECOMP_TOTALDB')
    if env and os.path.exists(env):
        return env
    # the build kit's copy (shipped next to the scripts, tools/data/), then a downloaded one
    for path in (os.path.join(TOOLS, 'data', 'totaldb.dsy'), os.path.join(ROOT, 'out', 'totaldb.dsy')):
        if os.path.exists(path):
            return path
    path = os.path.join(ROOT, 'out', 'totaldb.dsy')
    # (a player's build never downloads anything: --local implies --no-download)
    if '--no-download' in args or '--local' in args:
        print('no signature database (tools/data/totaldb.dsy): going on without SDK names from it')
        return None
    print(f'downloading Dolphin\'s signature database ({DSY_URL}) to out/totaldb.dsy')
    try:
        os.makedirs(os.path.dirname(path), exist_ok=True)
        urllib.request.urlretrieve(DSY_URL, path)
        return path
    except OSError as e:
        print(f'  could not download it ({e}); going on without SDK names')
        return None


def analysis_dir(gid, local=False, recipe_dir=None, work=None):
    """Where this tool's analysis of main.dol goes (functions.json): a trial run's (--recipe-dir)
    in that recipe folder's analysis/; an experimental game's (--local, first) next to its build's own
    files but in a folder of its own, games/<folder>/build/out/<ID>/new_game/. Not the build's
    out/<ID>/functions.json: the build analyses with function starts of its own (the addresses
    the program ran interpreted, analysis_starts.json), and this analysis, made without them,
    replaced it whenever the recipe was made again (4x4 Evolution 2's switch cases stayed
    interpreted, Dec 14 2026; tools/build_generated.py analysis_current now notices that too).
    None: out/<ID>/ of the repo (a recipe made for the repo, the build's analysis then)."""
    if local:
        return os.path.join(work or WORK, 'out', gid, 'new_game')
    if recipe_dir:
        return os.path.join(recipe_dir, 'analysis')
    return None


def analyse(data, gid, sel, dsy, out=None):
    """out/<id>/functions.json with the signature names (or in out, for a trial run with
    --recipe-dir: the build's own analysis of a game with a recipe is left alone)."""
    out = out or os.path.join(ROOT, 'out', gid)
    os.makedirs(out, exist_ok=True)
    funcs = os.path.join(out, 'functions.json')
    dol = os.path.join(data, 'sys', 'main.dol')
    run(os.path.join(TOOLS, 'analyze.py'), dol, sel or '-', funcs)
    if dsy:
        run(os.path.join(TOOLS, 'sigdb.py'), dol, funcs, dsy)
    return dol, funcs


# ---------------------------------------------------------------- recipe files
def write(path, text):
    with open(path, 'w', encoding='utf-8', newline='\n') as fp:
        fp.write(text)
    print('wrote', display_path(path))


def recipe_json(title, console, app, gid, sel, local_short=None):
    """recipe.json; local_short: an experimental game's recipe made on a player's PC (--local),
    which carries its name ("short", how tools/recipes.py knows it) and is marked experimental."""
    rname = region_of(gid)[0]
    cfg = {
        '_comment': f'{title} ({"Wii" if console == "wii" else "GameCube"}). Made by tools/new_game.py from the {rname} disc ({gid}). See docs/adding-a-game.md.',
        'title': title,
        'console': console,
        'core': 'core_gc_wii',
        'app_name': app,
        'app_title': f'{title} - Recompiled',
        'release_names': rname,
        'gamebanana_id': 0,
        'motion_profile': '',
        'symbol_file': sel,
        'home_menu_rso': None,
        'releases': [{'game_id': gid, 'name': rname, 'ns': gid.lower()}],
    }
    if local_short:
        cfg['_comment'] = (f'{title} ({"Wii" if console == "wii" else "GameCube"}), {gid}: an experimental game\'s '
                           f'recipe, made on this PC by tools/new_game.py --local when its code was built. Nobody '
                           f'has checked it; see docs/adding-a-game.md to make it a real one.')
        cfg['short'] = local_short
        cfg['experimental'] = True
        # the search that made it (tools/build_game_code.py makes it again after a newer one)
        import sdk_find
        cfg['finder_version'] = sdk_find.VERSION
    return json.dumps(cfg, indent=4, ensure_ascii=False) + '\n'


def releases_inc(title, short, gid):
    rname, (area, model, code, video, game, country) = region_of(gid)
    return f'''// The releases of {title} (included in namespace game_{short} by the CMake-generated
// game_registry.cpp; TitleId, Info and the types come from there and releases.h). The order is
// the column order of game_addrs.inc: the reference release first. Made by tools/new_game.py.

// every installed file of each release (tools/gen_file_manifest.py)
namespace
{{
constexpr KnownFile kFiles{gid}[] = {{
#include "files_{gid.lower()}.inc"
}};
}}   // namespace

//  game ID, name, title ID, then the system settings of a console of that region
//  (area, model, code, video, game, country; a GameCube game doesn't read them), the file
//  manifest and the game
const GameRelease Releases[] = {{
    {{ "{gid}", "{rname}", TitleId("{gid[:4]}"), "{area}", "{model}", "{code}", "{video}", "{game}", 0x{country:02X},
      kFiles{gid}, std::size(kFiles{gid}), &Info }},
}};
'''


def mod_regions_inc(gid):
    rname = region_of(gid)[0]
    pairs = ', '.join(f'{{ "{n}", "{gid}" }}' for n in MOD_REGION_NAMES.get(rname, (rname.upper(),)))
    return (f'// Region names a mod\'s mod.ini may give instead of a game ID (runtime/mods/mods.cpp,\n'
            f'// ReleaseMatches): {{ name, game ID }}. Names are matched upper-case.\n{pairs},\n')


def hooks_json(title):
    return json.dumps({'_comment': f'Recompiler probes and patches for {title} (tools/recomp.py); none until the addresses are known.',
                       'probes': {}, 'patches': {}}, indent=4) + '\n'


def sdk_names_txt(gid, funcs):
    rows = sorted((f['start'], f['sig'].split()[0]) for f in json.load(open(funcs)) if f.get('sig'))
    head = (f'# SDK function names for main.dol of {gid}, found by matching against Dolphin\'s signature\n'
            f'# database (tools/sigdb.py, run by tools/new_game.py). Format: address name\n')
    return head + ''.join(f'{a:08X} {n}\n' for a, n in rows)


def game_addrs_txt(title, gid, rows, refs):
    import sdk_find
    lines = sdk_find.format_rows(rows)
    checks = sum('(check)' in l and not l.startswith('#') for l in lines)
    missing = sum('????????' in l for l in lines)
    head = [
        f'# {title}: game addresses for the runtime (tools/game_addrs.py writes game_addrs.inc).',
        f'# Written down for the reference release, {gid}.',
        '# Format: name  func|data|code  address  [how it was found]',
        '#',
        f'# Found by tools/new_game.py (tools/sdk_find.py) by comparing with {", ".join(refs)}:',
        '# "signature" = named by Dolphin\'s signature database, "same code" = the same instructions',
        '# as in that game, "position" = the same place among neighbours both games have.',
        f'# Still to look at: {checks} marked "(check)", {missing} not found (????????).' if checks or missing
        else '# Nothing left to check.',
        '# Game-specific addresses (frame-rate constant, probes for TAS scripts) are added by hand.',
        '',
    ]
    return '\n'.join(head + lines) + '\n', checks, missing


def make_recipe(args):
    data = os.path.abspath(args[0])
    if not os.path.exists(os.path.join(data, 'sys', 'main.dol')):
        sys.exit(f'{args[0]}: no sys/main.dol (install the disc first: out/recomparch_install <image> game/<game ID>)')
    gid, console, title = read_disc(data)
    title = args[args.index('--title') + 1] if '--title' in args else title
    short = args[args.index('--name') + 1] if '--name' in args else short_name(title)
    app = args[args.index('--app-name') + 1] if '--app-name' in args else app_name(title)
    # --local: an experimental game in the hub (runtime/install/local_games.h), made on the
    # player's PC by the launcher's build (tools/build_game_code.py --new-game). It is installed
    # in games/<folder>/game/<ID>/; its recipe goes next to that, games/<folder>/recipe/, named
    # like the program names it ("x" + the game ID's first four characters), and its program
    # name is the folder's, so the tools find the install there (tools/regions.py)
    local = '--local' in args
    variant = None
    if local:
        folder_dir = os.path.dirname(os.path.dirname(data))
        short = 'x' + gid[:4].lower()
        app = APP_PREFIX + os.path.basename(folder_dir)
        # another revision of a disc that has a recipe (runtime/install/local_games.h): its
        # release is the variant ID its install's recomparch_release.txt names (R8PEV1), and
        # its recipe has the whole ID in its name ("xr8pev1": another revision may be there too)
        import variant_recipe
        variant = variant_recipe.marker(data)
        if variant:
            gid, short = variant[0], 'x' + variant[0].lower()
            print(f'{gid}: revision {variant[2]} of {variant[1]}, a disc with a recipe: made like an experimental '
                  f'game\'s, with what that recipe knows carried over')
    print(f'{gid}: {title} ({"Wii" if console == "wii" else "GameCube"}), recipe "{short}", program {app}')

    # one recipe per game: a release of a game that has one is added to it instead
    for game, d in recipe_dirs().items():
        cfg = json.load(open(os.path.join(d, 'recipe.json'), encoding='utf-8'))
        if any(r.get('game_id') == gid for r in cfg.get('releases', [])) and '--recipe-dir' not in args \
                and not (local and game == short):
            sys.exit(f'{gid} is already in the recipe {game} ({display_path(d)})')
        if game == short and '--recipe-dir' not in args and '--force' not in args and not local:
            sys.exit(f'a recipe named {short} exists ({display_path(d)}): give another --name')
    rdir = os.path.join(folder_dir, 'recipe') if local \
        else os.path.abspath(args[args.index('--recipe-dir') + 1]) if '--recipe-dir' in args \
        else os.path.join(ROOT, 'recipes', console, short)
    os.makedirs(rdir, exist_ok=True)

    # the disc's symbol table, if it has one (Black Knight: files/BLACKKNIGHT.sel)
    sels = [f for f in os.listdir(os.path.join(data, 'files')) if f.lower().endswith('.sel')] \
        if os.path.isdir(os.path.join(data, 'files')) else []
    sel = f'files/{sels[0]}' if len(sels) == 1 else None

    dol, funcs = analyse(data, gid, os.path.join(data, *sel.split('/')) if sel else None, find_dsy(args),
                         analysis_dir(gid, local, rdir if '--recipe-dir' in args else None))

    import sdk_find
    refs = sdk_find.load_references([short])
    # (leave out a master made from this same disc; the game ID comes from the master list, not
    # from a recipe: masters made from hub games, such as xd43e, have no recipe on a player's PC,
    # and looking theirs up made every experimental game's recipe fail in v0.1.36)
    master_ids = {m['label']: m['game_id'] for m in sdk_find.load_masters()}
    refs = [r for r in refs if master_ids.get(r[0]) != gid]
    if not refs:
        print('WARNING: no other game with a recipe is analysed here (out/<id>/functions.json): '
              'nothing to compare with, only signature names are used')
    rows = sdk_find.find_all(sdk_find.Game(gid, dol, funcs), refs, console)

    write(os.path.join(rdir, 'hooks.json'), hooks_json(title))
    write(os.path.join(rdir, 'sdk_names.txt'), sdk_names_txt(gid, funcs))
    text, checks, missing = game_addrs_txt(title, gid, rows, [g for g, _, _ in refs])
    if local:
        # nobody fills in what wasn't found: left out (tools/game_addrs.py stops at ????????),
        # the runtime does without them as it can (an experimental game may then not run)
        text = ''.join('# ' + ln if '????????' in ln and not ln.startswith('#') else ln
                       for ln in text.splitlines(keepends=True))
    write(os.path.join(rdir, 'game_addrs.txt'), text)
    # another revision of a disc with a recipe: that recipe's addresses where the code is the
    # same, its controls (tools/variant_recipe.py)
    extra = {}
    if variant:
        import variant_recipe
        extra = variant_recipe.carry_over(data, rdir)
    # (an experimental game's release and file list are made by the program itself, from the
    # disc: runtime/install/local_games.cpp)
    if not local:
        write(os.path.join(rdir, 'releases.inc'), releases_inc(title, short, gid))
        write(os.path.join(rdir, 'mod_regions.inc'), mod_regions_inc(gid))
    # recipe.json last: tools/recipes.py finds a local recipe by it, so it only appears complete
    rjson = recipe_json(title, console, app, gid, sel, short if local else None)
    if extra:
        rjson = json.dumps({**json.loads(rjson), **extra}, indent=4, ensure_ascii=False) + '\n'
    old_json = os.path.join(rdir, 'recipe.json')
    if local and os.path.exists(old_json):
        # made again after a newer search (tools/build_game_code.py): what was added to the
        # old one since (the probe's "modules", --modules) stays
        new, old = json.loads(rjson), json.load(open(old_json, encoding='utf-8'))
        new.update({k: v for k, v in old.items() if k not in new})
        rjson = json.dumps(new, indent=4, ensure_ascii=False) + '\n'
    write(old_json, rjson)
    # the file list: tools/gen_file_manifest.py writes into the selected game's recipe folder
    if '--recipe-dir' not in args and not local:
        run(os.path.join(TOOLS, 'gen_file_manifest.py'), data, env={**os.environ, 'RECOMP_GAME': short})

    print()
    print(f'{len([r for r in rows if r[2] is not None and r[4]])} addresses found, {checks} to check, {missing} not found.')
    for line in text.splitlines():
        if not line.startswith('#') and ('(check)' in line or '????????' in line):
            print('  ' + line[:110])
    print(f'Next: RECOMP_GAME={short} python tools/build_generated.py, then build with -DRECOMP_GAMES={short},')
    print(f'then python tools/new_game.py --probe {short} (a short unseen run that finds the code modules')
    print('the game loads at run time; docs/adding-a-game.md, "Code modules").')


# ---------------------------------------------------------------- modules from the log
def read_log(path):
    """A program log as text (the program writes UTF-8; one saved again by PowerShell 5 is UTF-16)."""
    raw = open(path, 'rb').read()
    return raw.decode('utf-16') if raw[:2] in (b'\xff\xfe', b'\xfe\xff') else raw.decode('utf-8', 'replace')


def module_places(text):
    """{(base, bss address): {module ids}} from the log's "linked module" lines.

    runtime/cpu/cpu.cpp writes "linked module id N at <header>, bss <size>, sections
    i:<addr>+<size>[x] ...": the module is loaded at its header; once linked, the .bss
    section's entry holds the address of the .bss (the non-code section of the .bss's size)."""
    places = {}
    for ln in text.splitlines():
        m = re.search(r'linked module id (\d+) at ([0-9a-fA-F]+), bss ([0-9a-fA-F]+), sections(.*)', ln)
        if not m:
            continue
        base, bss_size = int(m.group(2), 16), int(m.group(3), 16)
        bss = [int(a, 16) for a, size, x in re.findall(r'\d+:([0-9a-fA-F]+)\+([0-9a-fA-F]+)(x?)', m.group(4))
               if not x and int(size, 16) == bss_size and bss_size]
        if bss:
            places.setdefault((base, bss[-1]), set()).add(int(m.group(1)))
    return places


def write_modules(game, places, folder):
    """Writes "modules" entries for every .rel of folder at the place most modules were linked."""
    d = recipe_dirs()[game]
    if len(places) > 1:
        print('the game links modules at more than one place: ' +
              ', '.join(f'{b:08X}/{s:08X} (ids {sorted(i)})' for (b, s), i in places.items()))
    (base, bss), ids = max(places.items(), key=lambda kv: len(kv[1]))
    path = os.path.join(d, 'recipe.json')
    cfg = json.load(open(path, encoding='utf-8'))
    rel = cfg['releases'][0]
    out = subprocess.check_output([sys.executable, os.path.join(TOOLS, 'modules.py'), '--rel-entries', rel['game_id'],
                                   f'{base:08X}', f'{bss:08X}', folder], cwd=ROOT, env={**os.environ, 'RECOMP_GAME': game},
                                  text=True)
    entries = json.loads('[' + out + ']')
    rel.pop('module', None)
    rel['modules'] = entries
    write(path, json.dumps(cfg, indent=4, ensure_ascii=False) + '\n')
    print(f'{len(entries)} modules at {base:08X} (.bss {bss:08X}); the log saw ids {sorted(ids)}.')


def modules_from_log(args):
    """--modules: recipe "modules" for every .rel of a folder, at the place the log says."""
    game, log = args[0], args[1]
    folder = args[args.index('--folder') + 1] if '--folder' in args else 'files/rel'
    if game not in recipe_dirs():
        sys.exit(f'no recipe {game}')
    places = module_places(read_log(log))
    if not places:
        sys.exit(f'{log}: no "linked module id ... at ..., bss ..." lines (run the game until it loads a module)')
    write_modules(game, places, folder)
    print(f'Next: RECOMP_GAME={game} python tools/build_generated.py')


# ---------------------------------------------------------------- the probe run
PROBE_TAS = '''# tools/new_game.py --probe: boot, then press A now and then (past "press start" screens)
wait {wait}
mash A {mash} 1.5
quit 0
'''


def find_program(game, args):
    """The built standalone program of a game: --exe, else out/<app_name> or build/pkg-<game>/out/."""
    if '--exe' in args:
        return os.path.abspath(args[args.index('--exe') + 1])
    cfg = json.load(open(os.path.join(recipe_dirs()[game], 'recipe.json'), encoding='utf-8'))
    exe = cfg['app_name'] + ('.exe' if os.name == 'nt' else '')
    for p in (os.path.join(ROOT, 'out', exe), os.path.join(ROOT, 'build', f'pkg-{game}', 'out', exe)):
        if os.path.exists(p):
            return p
    sys.exit(f'{exe} not found in out/ or build/pkg-{game}/out/ (build it first, or give --exe)')


def probe(args):
    """--probe: runs the freshly built program for a few seconds, unseen and muted, with an empty
    save folder, and turns what its log shows into recipe changes:
      - modules the game links at one place from a folder of .rel files: their entries
        (as --modules);
      - one module: the program has saved a memory dump by itself (module_dump/), which the
        next tools/build_generated.py turns into the module's entry (copied to out/module_dump/
        when the program isn't in out/);
      - code it had to interpret, and a crash report if it went down.
    Then runs tools/build_generated.py when something changed; the program needs a rebuild.

    The hub's build of an experimental game (tools/build_game_code.py --probe-exe) runs it as
    a step of its own, with --exe (the hub), --data (the install in games/<folder>/game/<ID>),
    --no-regenerate (it builds again itself) and --result <file> ("changed" or "same" on its
    first line). The run's log goes to its own file (the program's --log), so the launcher's
    log, open meanwhile, is left alone."""
    game = args[0]
    if game not in recipe_dirs():
        sys.exit(f'no recipe {game}')
    seconds = int(args[args.index('--seconds') + 1]) if '--seconds' in args else 20
    folder = args[args.index('--folder') + 1] if '--folder' in args else 'files/rel'
    exe = find_program(game, args)
    cfg = json.load(open(os.path.join(recipe_dirs()[game], 'recipe.json'), encoding='utf-8'))
    gid = cfg['releases'][0]['game_id']
    data = os.path.abspath(args[args.index('--data') + 1]) if '--data' in args else os.path.join(ROOT, 'game', gid)
    work = os.path.join(WORK, 'out', gid, 'probe')
    nand = os.path.join(work, 'nand')
    os.makedirs(nand, exist_ok=True)
    tas = os.path.join(work, 'probe.tas')
    wait = min(5, seconds // 2)
    with open(tas, 'w', newline='\n') as fp:
        fp.write(PROBE_TAS.format(wait=wait, mash=max(1, seconds - wait)))
    exe_dir = os.path.dirname(exe)
    log = os.path.join(work, 'probe.log')
    if os.path.exists(log):
        os.remove(log)   # (this run's own log, made again)
    reports_dir = os.path.join(exe_dir, 'crash_reports')
    before = set(os.listdir(reports_dir)) if os.path.isdir(reports_dir) else set()
    # --hidden: no window shown, no sound, only the script's input (no real controllers or Wii
    # Remotes taken from the player), settings never written: a player who builds a game from
    # the launcher shouldn't see, hear or play this run (runtime/config.h g_hiddenRun)
    cmd = [exe, '--hidden', '--nobox', '--skip-launcher', '--mute', '--scale', '1', '--nand', nand, '--data', data,
           '--tas', tas, '--log', log]
    print(f'running {exe} for {seconds} s (hidden, muted, its own empty save folder)', flush=True)
    kw = {}
    if os.name == 'nt':
        si = subprocess.STARTUPINFO()
        si.dwFlags |= subprocess.STARTF_USESHOWWINDOW
        si.wShowWindow = 7   # SW_SHOWMINNOACTIVE: no window in the way, no focus taken
        kw['startupinfo'] = si
    # the program also prints its log to the console: the log file is read instead
    p = subprocess.Popen(cmd, cwd=exe_dir, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, **kw)
    try:
        code = p.wait(timeout=seconds + 60)
    except subprocess.TimeoutExpired:
        p.kill()
        p.wait()
        code = None
        print('  it did not quit in time (stopped)')
        # stopped by us, not a crash: its "still running" marker would read as one at the next
        # start (runtime/crash_report.h, "unclean")
        marker = os.path.join(reports_dir, f'{os.path.splitext(os.path.basename(exe))[0]}.{p.pid}.running')
        if os.path.exists(marker):
            os.remove(marker)
    text = read_log(log) if os.path.exists(log) else ''
    changed = False

    # crash reports written by this run
    new_reports = sorted(set(os.listdir(reports_dir)) - before) if os.path.isdir(reports_dir) else []
    for r in new_reports:
        print(f'  CRASH REPORT: {os.path.join(reports_dir, r)}')
    if code not in (0, None):
        print(f'  the program ended with code {code}')

    # many modules at one place
    places = module_places(text)
    rels = [n for n in os.listdir(os.path.join(data, *folder.split('/')))] if os.path.isdir(os.path.join(data, *folder.split('/'))) else []
    rels = [n for n in rels if n.lower().endswith('.rel')]
    have = {m.get('name') for r in cfg['releases'] for m in r.get('modules', [])}
    if places and len(rels) > 1 and not have:
        write_modules(game, places, folder)
        changed = True
    elif places:
        print('  linked modules seen: ' + ', '.join(f'{b:08X} (ids {sorted(i)})' for (b, _), i in places.items()))

    # one module: the program saved a memory dump for tools/build_generated.py (not when the
    # modules were just written from the log: the dump is of one of them)
    # (pending.txt: one not used by a build yet, tools/build_game_code.py marks it used)
    dump_dir = os.path.join(exe_dir, 'module_dump', gid)
    if os.path.exists(os.path.join(dump_dir, 'pending.txt')) and not changed:
        # tools/regions.py Region.dump looks in out/module_dump/ and the hub's module_dump/
        target = os.path.join(ROOT, 'out', 'module_dump', gid)
        found = [os.path.normcase(os.path.abspath(d)) for d in
                 (target, os.path.join(os.path.dirname(HUB_GAMES), 'module_dump', gid))]
        if os.path.normcase(os.path.abspath(dump_dir)) not in found:
            os.makedirs(target, exist_ok=True)
            for n in os.listdir(dump_dir):
                shutil.copy2(os.path.join(dump_dir, n), target)
        print('  the program saved a memory dump of the module it links (module_dump/): build_generated.py makes its entry')
        changed = True

    interp = [ln for ln in text.splitlines() if 'interpreting' in ln]
    if interp:
        print(f'  {len(interp)} log lines about interpreted code, e.g. {interp[0].strip()[:120]}')
    frames = re.findall(r'GX: (\d+) frames', text)
    if frames:
        print(f'  {frames[-1]} frames shown')
    else:
        # nothing drawn with the graphics chip (the "GX: N frames" lines count only those), but
        # the screen may still change: a movie or picture the game writes straight into the
        # frame buffer (Batman: Dark Tomorrow's and Rise of Sin Tzu's intro movies, about 30
        # fps). The status lines (kernel/crash.cpp, every 3 s) count every frame shown.
        fps = [float(f) for f in re.findall(r'status: ([\d.]+) fps', text)]
        shown = round(sum(fps) * 3)
        print(f'  {shown} frames shown' + (' (written to the screen directly, e.g. a movie)' if shown else ' (did it start?)'))
    if '--result' in args:
        with open(args[args.index('--result') + 1], 'w', encoding='utf-8') as fp:
            fp.write(('changed' if changed else 'same') + '\n')
    if changed and '--no-regenerate' in args:
        print('  found code it loads while running: building again with it')
    elif changed:
        run(os.path.join(TOOLS, 'build_generated.py'), env={**os.environ, 'RECOMP_GAME': game})
        print(f'Rebuild the program (-DRECOMP_GAMES={game}), then probe again: python tools/new_game.py --probe {game}')
    elif not new_reports:
        print('Nothing missing found in this run.')


def main():
    args = sys.argv[1:]
    if not args or args[0] in ('-h', '--help'):
        print(__doc__)
    elif args[0] == '--modules':
        if len(args) < 3:
            sys.exit('usage: tools/new_game.py --modules <game> <program log> [--folder files/rel]')
        modules_from_log(args[1:])
    elif args[0] == '--probe':
        if len(args) < 2:
            sys.exit('usage: tools/new_game.py --probe <game> [--seconds 20] [--exe <program>]')
        probe(args[1:])
    else:
        make_recipe(args)


if __name__ == '__main__':
    main()
