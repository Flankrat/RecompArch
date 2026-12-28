#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Makes a Wii U game ready to play: a folder the Wii U library (runtime/cafe/cafe_family.cpp) runs.

  python tools/build_cafe_game.py <game.rpx | its code folder | a decrypted game's folder> --out <folder>
      [--content <the game's content folder>] [--llvm <folder with clang and lld>] [--jobs N]
  An encrypted game (.wud, .wux, a title folder with title.tmd): add --installer <recomparch_wiiu_install>
      [--key-file <the player's Wii U key file>] [--title <title ID, for a disc with several games>]; it is installed into <out>/game first, then built.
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


def subfolder(folder, name):
    """folder/name in any case, or None"""
    for entry in os.listdir(folder):
        if entry.lower() == name and os.path.isdir(os.path.join(folder, entry)):
            return os.path.join(folder, entry)
    return None


def unpack(options):
    """The code folder (or .rpx) and the content folder to build from. A decrypted game's folder (with code/) gives
    its code/ and content/; an encrypted game goes through the installer first (runtime/install/wiiu_plain.h), which
    reads the key file itself: this script never sees a key."""
    game = options.game
    title = os.path.isdir(game) and not subfolder(game, 'code') and any(
        name.lower() in ('title.tmd', 'tmd') for name in os.listdir(game))
    image = os.path.isfile(game) and not game.lower().endswith(('.rpx', '.rpl'))
    if options.installer and (title or image):
        target = os.path.join(options.out, 'game')
        if not os.path.isdir(target):
            command = [options.installer, game, target]
            for option, value in (('--key-file', options.key_file), ('--title', options.title)):
                command += [option, value] if value else []
            done = subprocess.run(command, capture_output=True, text=True)
            if done.returncode:
                sys.exit(f'build_cafe_game: {done.stdout.strip()}')
        game = target
    if os.path.isdir(game) and subfolder(game, 'code'):
        return subfolder(game, 'code'), subfolder(game, 'content')
    return game, None


def main(arguments=None):
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument('game', help='the .rpx file, or the folder with it and its .rpl files')
    parser.add_argument('--out', required=True, help='the folder to make')
    parser.add_argument('--content', help="the game's content folder")
    parser.add_argument('--llvm', help='folder with clang and lld')
    parser.add_argument('--jobs', type=int, help='compiles at the same time')
    parser.add_argument('--installer', help='recomparch_wiiu_install, for a game that is still encrypted (a .wud, '
                        '.wux or a title folder with title.tmd): it is installed into <out>/game first')
    parser.add_argument('--key-file', help="the player's Wii U key file, passed on to the installer (its path only)")
    parser.add_argument('--title', help='which game of a disc image with several, for the installer (it lists them)')
    options = parser.parse_args(arguments)
    options.game, content = unpack(options)
    options.content = options.content or content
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
