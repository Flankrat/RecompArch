#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Makes ONE library of a Wii U program, on the player's PC: its recompiled code and its memory at the start.
The hub's build step for the Wii U (tools/build_rom_code.py calls build()), and usable by hand:

  python tools/cafe_library.py <program> --out <library> [--work <folder>] [--llvm <folder>] [--jobs N]
  RecompArch.exe --family recomparch_wiiu.dll <program> --family-code <library>

<program> is what a player has:
  - a .rpx file (homebrew; the hub keeps it as rom.bin)
  - the folder of a decrypted program: code/ (the .rpx, its .rpl libraries, app.xml, cos.xml), content/, meta/
  - its code folder
The library holds nothing of content/: the program reads that from where it lies (runtime/cafe/cafe_family.cpp).
Encrypted programs and other files are refused with a sentence for the player.

(tools/build_cafe_game.py, for tests, makes a folder with the memory in a file of its own instead.)
"""
import argparse
import hashlib
import os
import subprocess
import sys
import time
import xml.etree.ElementTree as ElementTree

TOOLS = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, TOOLS)
import cafe_recomp                                      # noqa: E402
import rpx                                              # noqa: E402

# every file of ours the library depends on (the stamp, and what a build kit has to hold)
FILES = (*(f'tools/{name}.py' for name in ('cafe_library', 'cafe_recomp', 'blood_find', 'blood_lift', 'blood_run', 'rpx', 'recomp', 'build_game_dll', 'code_stamp', 'analyze', 'dol',
                                           'fetch_toolchain', 'game_addrs', 'game_config', 'pool', 'ppc', 'ppc_isa', 'recipes', 'region_map',
                                           'regions', 'rso', 'tgc')),
         *(f'runtime/cpu/{name}' for name in ('ppc_espresso.h', 'ppc_context.h', 'interp/FloatRules.h', 'cpu_fma3.h', 'game_dll_support.cpp',
                                              'game_dll_stack_probe.h')),
         'recipes/gc/melee/recipe.json')      # (tools/recomp.py wants some game's settings; none of them reach a Wii U program)

IMAGE = '''// Made by tools/cafe_library.py from the player's program; not to be shared
// cafe_image.bin of {digest}
#include <stdint.h>
#ifdef __APPLE__
// (Mach-O: other section names, a _ before every name of C, and the end has to stay behind the picture)
__asm__(".section __TEXT,__const\\n.balign 16\\n.globl _g_cafeImage\\n_g_cafeImage:\\n.incbin \\"{path}\\"\\n"
        ".globl _g_cafeImageEnd\\n.alt_entry _g_cafeImageEnd\\n_g_cafeImageEnd:\\n.byte 0\\n.text\\n");
#else
__asm__(
#ifdef _WIN32
    ".section .rdata,\\"dr\\"\\n"
#else
    ".section .rodata,\\"a\\",@progbits\\n"
#endif
    ".balign 16\\n.globl g_cafeImage\\ng_cafeImage:\\n.incbin \\"{path}\\"\\n.globl g_cafeImageEnd\\ng_cafeImageEnd:\\n.byte 0\\n.text\\n");
#endif
#ifdef _WIN32
#define HIDDEN
#define EXPORT extern "C" __declspec(dllexport)
#else
#define HIDDEN __attribute__((visibility("hidden")))
#define EXPORT extern "C" __attribute__((visibility("default")))
#endif
extern "C" HIDDEN const uint8_t g_cafeImage[], g_cafeImageEnd[];
EXPORT const uint8_t* CafeGame_Image(uint64_t* size) {{ *size = (uint64_t)(g_cafeImageEnd - g_cafeImage); return g_cafeImage; }}
EXPORT const char recomp_rom_stamp[] = "{stamp}";
'''


def instead(path):
    """What a file or folder that is no decrypted program is, for the player; None: not known."""
    if os.path.isdir(path):
        names = {name.lower() for name in os.listdir(path)}
        if 'title.tmd' in names or any(name.endswith('.app') for name in names):
            return 'This Wii U program is still encrypted (title.tmd and .app files). It has to be decrypted first.'
        return None
    with open(path, 'rb') as f:
        start = f.read(4)
    if path.lower().endswith(('.wud', '.wux')) or start == b'WUX0':
        return 'This is an image of a Wii U disc, which is encrypted. It has to be decrypted first.'
    if start == b'WUHB':
        return "This is a .wuhb bundle, which can't be played yet. Take the program's .rpx file instead."
    if start == b'ZARC' or path.lower().endswith('.wua'):
        return "This is a .wua archive, which can't be read yet. Unpack it to a folder with code and content first."
    return None


def code_folder(path):
    """The code folder of a program's folder (or the folder itself, when the .rpx lies right in it)."""
    for name in os.listdir(path):
        if name.lower() == 'code' and os.path.isdir(os.path.join(path, name)):
            return os.path.join(path, name)
    return path


def main_program(folder):
    """The .rpx a code folder starts with: the one cos.xml names, else the only one."""
    programs = sorted(f for f in os.listdir(folder) if f.lower().endswith('.rpx'))
    if len(programs) > 1:
        try:
            words = (ElementTree.parse(os.path.join(folder, 'cos.xml')).findtext('argstr') or '').split()
        except (OSError, ElementTree.ParseError):
            words = []
        named = [f for f in programs if words and f.lower() == os.path.basename(words[0]).lower()]
        programs = named or programs
    if len(programs) != 1:
        raise rpx.RpxError('There is no program (.rpx file) in this folder.' if not programs else
                           'There are several programs (.rpx files) in this folder, and nothing says which one starts it.')
    return os.path.join(folder, programs[0])


def load(path):
    """Reads and links what the player has."""
    refused = instead(path)
    if refused:
        raise rpx.RpxError(refused)
    if os.path.isdir(path):
        path = main_program(code_folder(path))
        return rpx.link_folder(path)
    with open(path, 'rb') as f:
        # (the hub's rom.bin has lost its name; the program is given one as its first argument)
        module = rpx.Module(f.read(), os.path.basename(path) if path.lower().endswith(('.rpx', '.rpl')) else 'program.rpx')
    if not module.is_program:
        raise rpx.RpxError("This is a library (.rpl) of a Wii U program, not the program itself (.rpx).")
    # (a .rpx taken out of its code folder brings its libraries along; one that stands alone has none)
    folder = os.path.dirname(os.path.abspath(path))
    alone = not path.lower().endswith('.rpx') or os.path.basename(folder).lower() != 'code'
    return rpx.link([module]) if alone else rpx.link_folder(path)


def write_sources(linked, folder, stamp):
    """The C++ of the library into the folder; the files' names."""
    files, image = cafe_recomp.generate(cafe_recomp.CafeProgram(linked)), cafe_recomp.image(linked)
    image_file = os.path.join(folder, 'cafe_image.bin')
    try:
        with open(image_file, 'rb') as f:
            same = f.read() == image
    except OSError:
        same = False
    if not same:
        with open(image_file, 'wb') as f:
            f.write(image)
    # (its sum stands in the source, so that a changed image is compiled in again)
    path = os.path.abspath(image_file).replace('\\', '/').replace('"', '\\\\\\"')
    files['cafe_image.cpp'] = IMAGE.format(digest=hashlib.sha1(image).hexdigest(), path=path, stamp=stamp)
    sources = [name for name in files if name.endswith('.cpp')]
    # (the largest first, so that the slowest start first)
    files['sources.txt'] = ''.join(f'{name}\n' for name in sorted(sources, key=lambda n: -len(files[n])))
    files['stamp.txt'] = hashlib.sha1(''.join(files[n] for n in sorted(files)).encode()).hexdigest()[:16] + '\n'
    for stale in set(os.listdir(folder)) - set(files) - {'cafe_image.bin'}:
        os.remove(os.path.join(folder, stale))
    for name, text in files.items():
        cafe_recomp.recomp.write_if_changed(os.path.join(folder, name), text)
    return sources


def build(program, out, work, stamp='', llvm=None, jobs=None, target=None, progress=None):
    """Makes the library `out`. None, or why it could not be made (a sentence). stamp: what recomp_rom_stamp holds;
    progress(step, done, total, text): as tools/build_rom_code.py has it."""
    progress = progress or (lambda *_: None)
    generated = os.path.join(work, 'generated')
    os.makedirs(generated, exist_ok=True)
    progress(1, 0, 0, "Reading the game's code")
    try:
        linked = load(program)
        sources = write_sources(linked, generated, stamp)
    except (rpx.RpxError, OSError) as error:
        return str(error)
    for problem in linked.problems:
        print(f'note: {problem}', flush=True)
    print(f'{len(linked.modules)} modules; {len(sources)} files', flush=True)
    command = [sys.executable, os.path.join(TOOLS, 'build_game_dll.py'), '--game', 'wiiu', '--generated', generated,
               '--objs', os.path.join(work, 'objs'), '--out', os.path.abspath(out)]
    for name, value in (('llvm', llvm), ('jobs', jobs), ('target', target)):
        if value:
            command += [f'--{name}', str(value)]
    progress(2, 0, len(sources), "Compiling the game's code")
    with subprocess.Popen(command, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, encoding='utf-8', errors='replace') as builder:
        for line in builder.stdout:
            words = line.split()
            if len(words) == 3 and words[0] == 'progress' and words[1].isdigit() and words[2].isdigit():
                progress(2, int(words[1]), int(words[2]), "Compiling the game's code")
            else:
                print(line, end='', flush=True)
    return "the game's code could not be compiled (see the log)" if builder.returncode else None


def main(arguments=None):
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument('program', help='the .rpx file, the folder of a decrypted program, or its code folder')
    parser.add_argument('--out', required=True, help='the library to write (.dll / .so)')
    parser.add_argument('--work', help="the build's own files (default: <out>.build)")
    parser.add_argument('--stamp', default='', help='what recomp_rom_stamp holds')
    parser.add_argument('--llvm', help='folder with clang and lld')
    parser.add_argument('--jobs', type=int, help='compiles at the same time')
    options = parser.parse_args(arguments)
    began = time.time()
    problem = build(options.program, options.out, os.path.abspath(options.work or options.out + '.build'), options.stamp, options.llvm, options.jobs)
    if problem:
        sys.exit(f'cafe_library: {problem}')
    print(f'ready: {options.out} in {time.time() - began:.1f} s')


if __name__ == '__main__':
    main()
