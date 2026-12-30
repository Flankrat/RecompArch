#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""The stamp of what a game's code library is made from, so the program can tell a library
built from older inputs and the launcher can offer to build it again (runtime/cpu/game_dll.cpp
GameDll_Outdated).

A stamp is "gen:<hash> lib:<hash>", and in a library also " cpu:<variant>.<hash>" after them
(VARIANTS):
  gen  what tools/build_generated.py makes the C++ from, besides the disc: the scripts it
       uses (itself and every tools/*.py it imports or runs, followed through their own
       imports: generator_scripts), the data files they read (GEN_DATA), the game's recipe
       folder (but not the files only the launcher reads: NOT_THE_GENERATORS) and the names the
       runtime overrides (PPC_OVERRIDE; the names, not the code: the program calls its own
       code). It writes this part to generated/<game>/stamp.txt after
       generating. Scripts the generator never uses (the updater's, packaging, Sentry) don't
       count, so changing them doesn't ask every player to build every game again.
  lib  what tools/build_game_dll.py compiles that C++ against (runtime/cpu/ppc_context.h, the
       floating-point rules it includes, runtime/cpu/interp/FloatRules.h, game_dll_support.cpp
       and its __chkstk, game_dll_stack_probe.h). It adds this part and compiles the whole stamp into the
       library (PPCGameModule::codeStamp).
  cpu  how the library computes fused multiply-adds (fma3, plain or arm64), which
       build_game_dll.py picks for the PC that builds it, and a hash of the compile options
       that variant stands for. Only the library's stamp has it.
The program's own build makes the same stamp for every game (--cpp, run by CMake), so a
program and a library made from the same sources agree. The published program's build kit
holds the same files (tools/stage_build_kit.py), so a player's build matches too. Files are
read with CRLF as LF: a checkout's line endings don't matter.

  python tools/code_stamp.py [--game <recipe name>]   prints the stamps
  python tools/code_stamp.py --cpp <file>             writes the program's table, only when
                                                       it changed (so nothing recompiles)
"""
import argparse
import ast
import glob
import hashlib
import os
import re
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
LIB_FILES = ('runtime/cpu/ppc_context.h', 'runtime/cpu/interp/FloatRules.h', 'runtime/cpu/game_dll_support.cpp',
             'runtime/cpu/game_dll_stack_probe.h')
# Files besides the scripts that the generator reads and that change the code it makes:
#   tools/data/dolphin_patches.json   Dolphin's default-on game patches, put into main.dol
#                                     (tools/stage.py; Kirby's MetaFortress bypass)
#   tools/data/sdk_refs.json          the reference pack the build's own SDK search answers from
#                                     (tools/sdk_find.py, game_addrs.py)
#   runtime/dolphin_game_flags.inc    Dolphin's per-game settings, some of which change the code
#                                     (tools/recomp.py dolphin_needs: LowDCBZHack, FPRF ...)
#   tools/data/totaldb.dsy            Dolphin's signature database: the SDK names (comments, the
#                                     crash table) of a recipe without sdk_names.txt
# Before, only tools/*.py counted: a new Dolphin patch alone left every library "up to date".
# (tools/tests/test_code_stamp.py checks the scripts that read them still name these paths.)
GEN_DATA = ('tools/data/dolphin_patches.json', 'tools/data/sdk_refs.json', 'runtime/dolphin_game_flags.inc',
            'tools/data/totaldb.dsy')   # (the SDK names of a recipe without sdk_names.txt: build_generated.sdk_names_source)
GENERATOR = 'build_generated'   # the script that makes the C++ (tools/build_generated.py)
NONE = 'none'   # the gen part of code generated before stamps (or never)


# A recipe's files the generator never opens: the launcher's (releases, the disc's file list, mods'
# region names; compiled into the program) and the layout tools/variant_recipe.py reads for another
# disc's recipe. A change to one of them leaves the generated code as it was, so it doesn't count.
NOT_THE_GENERATORS = re.compile(r'(files_\w+|releases|mod_regions)\.inc|layout_\w+\.txt')

KIT_LIST = 'kit_files.txt'   # a build kit's own file list (tools/stage_build_kit.py)
# The names scan_overrides finds, one per line: a kit has this list in place of the runtime's
# sources, which the player's PC compiles nothing of (tools/stage_build_kit.py writes it)
KIT_OVERRIDES = 'runtime/override_names.txt'


def kit_files(root=ROOT):
    """The project files of a build kit next to a program ('/' separated), or None in a
    source checkout. A newer kit staged over an older one (an update) can leave files it no
    longer has; only the listed ones count, so leftovers change neither the stamp nor the
    overrides the code is generated with."""
    try:
        with open(os.path.join(root, KIT_LIST), encoding='utf-8') as f:
            return {ln.strip() for ln in f if ln.strip()}
    except OSError:
        return None


def _listed(root, rel, kit):
    return kit is None or rel in kit


def scan_overrides(root=ROOT):
    """The names the runtime overrides (PPC_OVERRIDE(name) in runtime/), sorted."""
    found = set()
    macro_name = 'PPC_OVERRIDE'
    optional_space = r'\s*'
    name_group = r'(\w+)'
    pat = re.compile(macro_name + r'\(' + optional_space + name_group + optional_space + r'\)')
    kit = kit_files(root)
    if kit and KIT_OVERRIDES in kit:
        with open(os.path.join(root, *KIT_OVERRIDES.split('/')), encoding='utf-8') as fp:
            return sorted(ln.strip() for ln in fp if ln.strip())
    for d, _, files in os.walk(os.path.join(root, 'runtime')):
        for f in files:
            rel = os.path.relpath(os.path.join(d, f), root).replace(os.sep, '/')
            if f.endswith(('.cpp', '.h')) and f != 'game_addrs.h' and _listed(root, rel, kit):
                with open(os.path.join(d, f), encoding='utf-8', errors='ignore') as fp:
                    found.update(pat.findall(fp.read()))
    return sorted(found)


def games(root=ROOT):
    """Every recipe: {name: its folder}."""
    return {os.path.basename(os.path.dirname(j)): os.path.dirname(j)
            for j in sorted(glob.glob(os.path.join(root, 'recipes', '*', '*', 'recipe.json')))}


def _hash(root, rels, extra=b''):
    """sha1 over each file's path and contents (CRLF as LF), then extra; 16 hex digits."""
    h = hashlib.sha1()
    for rel in rels:
        with open(os.path.join(root, *rel.split('/')), 'rb') as f:
            data = f.read().replace(b'\r\n', b'\n')
        h.update(rel.encode() + b'\0' + data + b'\0')
    h.update(extra)
    return h.hexdigest()[:16]


def _local_recipe(game):
    """An experimental game's recipe folder made on this PC (tools/recipes.py
    local_recipe_dirs), or None. The program has no stamp for such a game; its library still
    gets one, from that folder, so a rebuild after its recipe changed is a new library."""
    sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
    from recipes import local_recipe_dirs
    return local_recipe_dirs().get(game)


def _script_deps(path, names):
    """The tools/ scripts one script uses: the ones it imports (import x, from x import ...,
    also inside functions) and the ones it runs by file name ('x.py' anywhere in it, as
    run(os.path.join(TOOLS, 'game_addrs.py')) does). names: the scripts there are."""
    with open(path, encoding='utf-8') as f:
        src = f.read()
    found = set()
    for node in ast.walk(ast.parse(src)):
        if isinstance(node, ast.Import):
            found.update(a.name.split('.')[0] for a in node.names)
        elif isinstance(node, ast.ImportFrom) and node.module and not node.level:
            found.add(node.module.split('.')[0])
    found.update(re.findall(r'''['"](\w+)\.py['"]''', src))
    return found & names


def generator_scripts(root=ROOT):
    """The tools/*.py the generator uses ('/' separated, sorted): tools/build_generated.py
    and everything it imports or runs, and what those use in turn. A tree without the
    generator (an older kit, a test) counts every script, as before."""
    kit = kit_files(root)
    tdir = os.path.join(root, 'tools')
    names = {f[:-3] for f in os.listdir(tdir) if f.endswith('.py') and _listed(root, 'tools/' + f, kit)}
    if GENERATOR not in names:
        return sorted('tools/' + n + '.py' for n in names)
    seen, todo = set(), [GENERATOR]
    while todo:
        n = todo.pop()
        if n in seen:
            continue
        seen.add(n)
        todo.extend(_script_deps(os.path.join(tdir, n + '.py'), names) - seen)
    return sorted('tools/' + n + '.py' for n in seen)


def _tools(root):
    """The generator's own files: its scripts and the data files they read that exist."""
    kit = kit_files(root)
    data = [r for r in GEN_DATA if os.path.exists(os.path.join(root, *r.split('/'))) and _listed(root, r, kit)]
    return generator_scripts(root) + data


def tools_part(root=ROOT):
    """The build scripts and the overridden names alone (no recipe): what an experimental
    game's library is made from besides its own recipe, which the program can't know. Its
    gen part starts with this (gen_part), so the program tells a library made by older
    scripts (the "*" row of its table, runtime/cpu/game_dll.cpp GameDll_StampOutdated)."""
    return _hash(root, _tools(root), '\n'.join(scan_overrides(root)).encode())


def gen_part(game, root=ROOT):
    """The generator's inputs for one game (see the top). An experimental game's (a recipe
    made on this PC): "<tools_part>.<hash of that and its recipe>"."""
    rd = games(root).get(game)
    local = None if rd else _local_recipe(game)
    if not rd and not local:
        raise KeyError(f'no recipe named {game}')
    kit = kit_files(root)
    tools = _tools(root)
    overrides = '\n'.join(scan_overrides(root)).encode()
    if local:
        # (its files hashed by their place in the recipe folder, which is outside root)
        tp = _hash(root, tools, overrides)
        h = hashlib.sha1(tp.encode())
        for d, _, files in sorted(os.walk(local)):
            for f in sorted(files):
                with open(os.path.join(d, f), 'rb') as fp:
                    rel = os.path.relpath(os.path.join(d, f), local).replace(os.sep, '/')
                    h.update(rel.encode() + b'\0' + fp.read().replace(b'\r\n', b'\n') + b'\0')
        return f'{tp}.{h.hexdigest()[:16]}'

    recipe = []
    for d, _, files in os.walk(rd):
        for f in files:
            rel = os.path.relpath(os.path.join(d, f), root).replace(os.sep, '/')
            if _listed(root, rel, kit) and not NOT_THE_GENERATORS.fullmatch(f):
                recipe.append(rel)
    return _hash(root, tools + sorted(recipe), overrides)


def lib_part(root=ROOT):
    """What the library is compiled against."""
    return _hash(root, LIB_FILES)


def combine(gen, lib):
    return f'gen:{gen} lib:{lib}'


# A library's variant: which of ppc_context.h's ways to fuse a multiply and an add it was
# compiled with, and the compile options that pick it (tools/build_game_dll.py takes them from
# here). It is the stamp's last part, "cpu:<variant>.<8 hex digits of its options>"
# (with_variant):
#   fma3   x86-64, the processor's FMA3 instruction: built on a PC whose processor has it; the
#          program won't load it on one without (runtime/cpu/cpu_fma3.h, game_dll.cpp).
#          -ffp-contract=off keeps every other multiply and add rounded on its own
#   plain  x86-64, no FMA3: runs on any x86-64 processor (also any library from before the
#          variant was stamped)
#   arm64  the Android target, whose fused instruction always exists (no choice to make)
# The program's own table (--cpp) has no variant part: which one a library gets depends on the
# PC that builds it, and either one is up to date (game_dll.cpp checks that the library's
# stamp holds the table's, which a variant part after it doesn't change).
VARIANTS = {
    'fma3': ['-mfma', '-ffp-contract=off', '-DPPC_GAME_DLL_FMA3'],
    'plain': [],
    'arm64': [],
}
VARIANT_TAG = ' cpu:'
UNSTAMPED_VARIANT = 'plain'   # a stamp without the part


def variant_flags_hash(variant):
    """8 hex digits of sha1 over the variant's compile options (one per line; none: empty)."""
    return hashlib.sha1('\n'.join(VARIANTS[variant]).encode()).hexdigest()[:8]


def variant_part(variant):
    """The stamp's variant part without its tag: "<variant>.<hash of its options>", so a change
    to the options a variant stands for changes the stamp too."""
    if variant not in VARIANTS:
        raise ValueError(f'unknown code variant {variant!r}')
    return f'{variant}.{variant_flags_hash(variant)}'


def with_variant(stamp, variant):
    """A stamp with its variant part added (VARIANTS): "... cpu:<variant>.<8 hex>"."""
    return stamp + VARIANT_TAG + variant_part(variant)


def _variant_word(stamp):
    at = stamp.rfind(VARIANT_TAG)
    word = stamp[at + len(VARIANT_TAG):].split() if at >= 0 else []
    return word[0] if word else None


def variant_of(stamp):
    """The variant a stamp names, without its options' hash (plain when it names none)."""
    word = _variant_word(stamp)
    return word.split('.')[0] if word else UNSTAMPED_VARIANT


def same_variant(a, b):
    """Whether two stamps name the same variant built with the same options. A stamp without
    the part is a plain library from before variants, whose options were plain's (none)."""
    return (_variant_word(a) or variant_part(UNSTAMPED_VARIANT)) == (_variant_word(b) or variant_part(UNSTAMPED_VARIANT))


def stamp(game, root=ROOT):
    """The stamp a library of this game built from these sources has."""
    return combine(gen_part(game, root), lib_part(root))


def read_gen(gen_dir):
    """The gen part tools/build_generated.py recorded in a generated/<game>/ folder."""
    try:
        with open(os.path.join(gen_dir, 'stamp.txt'), encoding='utf-8') as f:
            return f.read().strip() or NONE
    except OSError:
        return NONE


def write_gen(game, gen_dir, root=ROOT):
    with open(os.path.join(gen_dir, 'stamp.txt'), 'w', encoding='utf-8') as f:
        f.write(gen_part(game, root) + '\n')


def cpp_table(root=ROOT):
    """The program's table: every recipe's stamp (runtime/cpu/game_dll.cpp reads it)."""
    lib = lib_part(root)
    rows = ''.join(f'    {{ "{g}", "{combine(gen_part(g, root), lib)}" }},\n' for g in games(root))
    # "*": an experimental game's library has gen "<this>.<its recipe's hash>" (gen_part)
    rows += f'    {{ "*", "{combine(tools_part(root), lib)}" }},\n'
    return ('// Generated by tools/code_stamp.py: the stamp a game code library built from the same\n'
            '// sources as this program has (runtime/cpu/game_dll.cpp GameDll_Outdated).\n'
            'struct CodeStamp { const char* game; const char* stamp; };\n'
            'extern const CodeStamp g_codeStamps[] = {\n' + rows + '    { nullptr, nullptr },\n};\n')


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('--game', help='only this recipe')
    ap.add_argument('--cpp', help="write the program's table to this file")
    a = ap.parse_args()
    if a.cpp:
        text = cpp_table()
        try:
            with open(a.cpp, encoding='utf-8') as f:
                if f.read() == text:
                    return
        except OSError:
            pass
        with open(a.cpp, 'w', encoding='utf-8') as f:
            f.write(text)
        return
    for g in ([a.game] if a.game else games()):
        print(f'{g}: {stamp(g)}')


if __name__ == '__main__':
    main()
