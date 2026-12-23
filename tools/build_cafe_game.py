#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Makes a Wii U game ready to play: a folder the Wii U library (runtime/cafe/cafe_family.cpp) runs.

  python tools/build_cafe_game.py <game.rpx | its code folder> --out <folder> [--content <the game's content folder>]
      [--llvm <folder with clang and lld>] [--jobs N]
  RecompArch.exe --family recomparch_wiiu.dll <folder>/cafe_image.bin

Written to the folder: cafe_image.bin, cafe_code.dll (Linux: .so), content (a copy), and build, which holds
the C++ and the objects, so that a second build only does what changed. The compiler is the one GameCube and
Wii games are built with (tools/build_game_dll.py); no C library is needed.
"""
import argparse
import hashlib
import os
import shutil
import subprocess
import sys

TOOLS = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, TOOLS)
import cafe_recomp                                      # noqa: E402
import rpx                                              # noqa: E402

LIBRARY = 'cafe_code.dll' if os.name == 'nt' else 'cafe_code.so'


def link(game):
    if os.path.isdir(game):
        return rpx.link_folder(game)
    with open(game, 'rb') as f:
        return rpx.link([rpx.Module(f.read(), os.path.basename(game))])


def main(arguments=None):
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument('game', help='the .rpx file, or the folder with it and its .rpl files')
    parser.add_argument('--out', required=True, help='the folder to make')
    parser.add_argument('--content', help="the game's content folder")
    parser.add_argument('--llvm', help='folder with clang and lld')
    parser.add_argument('--jobs', type=int, help='compiles at the same time')
    options = parser.parse_args(arguments)
    generated = os.path.join(options.out, 'build', 'generated')
    os.makedirs(generated, exist_ok=True)
    try:
        linked = link(options.game)
        files, image = cafe_recomp.generate(cafe_recomp.CafeProgram(linked)), cafe_recomp.image(linked)
    except (rpx.RpxError, OSError) as error:
        sys.exit(f'build_cafe_game: {error}')
    for problem in linked.problems:
        print(f'note: {problem}')
    sources = [name for name in files if name.endswith('.cpp')]
    # (the largest first, so that the slowest start first)
    files['sources.txt'] = ''.join(f'{name}\n' for name in sorted(sources, key=lambda n: -len(files[n])))
    files['stamp.txt'] = hashlib.sha1(''.join(files[n] for n in sorted(files)).encode()).hexdigest()[:16] + '\n'
    for stale in set(os.listdir(generated)) - set(files):
        os.remove(os.path.join(generated, stale))
    for name, text in files.items():
        cafe_recomp.recomp.write_if_changed(os.path.join(generated, name), text)
    command = [sys.executable, os.path.join(TOOLS, 'build_game_dll.py'), '--game', 'wiiu', '--generated', generated,
               '--objs', os.path.join(options.out, 'build', 'objects'), '--out', os.path.join(options.out, LIBRARY)]
    for name in ('llvm', 'jobs'):
        if getattr(options, name):
            command += [f'--{name}', str(getattr(options, name))]
    if subprocess.run(command).returncode:
        sys.exit('build_cafe_game: the code could not be compiled')
    with open(os.path.join(options.out, 'cafe_image.bin'), 'wb') as out:
        out.write(image)
    if options.content:
        shutil.copytree(options.content, os.path.join(options.out, 'content'), dirs_exist_ok=True)
    print(f'ready: {os.path.join(options.out, "cafe_image.bin")}')


if __name__ == '__main__':
    main()
