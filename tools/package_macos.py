#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Makes the macOS app: <out>/RecompArch.app from a finished build (docs/macos.md), and with --zip
<out>/RecompArch-<version>-macos-arm64.zip of it. No game code, game data or key is in it.

  python3 tools/package_macos.py [--build-out out] [--out dist/publish-macos] [--version v0.1.55] [--zip]
  python3 tools/package_macos.py --layout-only ...    without the build kit and without signing (any system:
                                                      for tools/tests/test_package_macos.py)

What goes where (runtime/platform/macos/app_bundle.h is the program's side of it):
  Contents/Info.plist, PkgInfo   what macOS reads about the app
  Contents/MacOS/                the program, alone: macOS takes every file here for a program
  Contents/Frameworks/           SDL3 and MoltenVK
  Contents/Resources/            what lies beside the program on the other systems: the kit that builds the
                                 games' code (tools/stage_build_kit.py), shader key lists, licences, icon
The player's games, saves and settings go to ~/Library/Application Support/RecompArch.

The app is signed "ad hoc": checksums over every file, no name. Apple silicon runs nothing without that,
but it isn't Apple's approval: macOS still warns about a downloaded copy. Signing needs a Mac.
"""
import argparse
import os
import plistlib
import re
import shutil
import struct
import subprocess
import sys

TOOLS = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, TOOLS)
import check_packages  # noqa: E402
import package_texts  # noqa: E402
REPO = os.path.dirname(TOOLS)
APP = 'RecompArch'
IDENTIFIER = 'io.github.flankrat.RecompArch'
LIBRARIES = ('libSDL3.0.dylib', 'libMoltenVK.dylib')
# licences the build must have collected (out/licenses): of the libraries beside the program, and of
# vkd3d-shader, which is linked into it (LGPL)
NEEDED_LICENCES = ('MoltenVK-LICENSE.txt', 'MoltenVK-parts.txt', 'SDL3-LICENSE.txt', 'vkd3d-shader-LICENSE.txt',
                   'vkd3d-shader-COPYING.txt')
KIT_LICENCES = ('LLVM-LICENSE.txt', 'Python-LICENSE.txt')

# What check() refuses wherever it lies, in small letters (a Mac's disk takes Games and games for the same):
# folders and files the program makes beside itself or in the player's folder, and what looks like a game,
# a save or a key
PLAYERS_FOLDERS = {'games', 'game', 'game_code', 'generated', 'keys', 'saves', 'console_test'}
PLAYERS_FILES = {'config.ini', 'update_state.json', '.ds_store'}
PLAYERS_ENDINGS = ('.key', '.keys', '.iso', '.gcm', '.rvz', '.wbfs', '.wia', '.gcz', '.ciso', '.nkit', '.wad', '.gci', '.sav', '.srm',
                   '.dol', '.rel', '.rpx', '.rpl', '.xex', '.xbe', '.nds', '.3ds', '.cia', '.gb', '.gbc', '.gba', '.nes', '.sfc',
                   '.smc', '.md', '.ws', '.wsc', '.vb', '.pce', '.chd', '.cue', '.gdi', '.cdi', '.pbp', '.cso', '.pkg', '.vpk', '.wud',
                   '.sms', '.gg', '.sg', '.wux', '.cci', '.cxi', '.3dsx', '.tik', '.rap', '.rif', '.dkey',
                   '.z64', '.n64', '.v64', '.ndd')
# (.md is a Genesis game's ending, and a text's: ours are named, and Python brings some)
TEXTS = ('README.md', 'CREDITS.md')
# where libraries may lie: ours, and the kit's own
KIT_PROGRAMS = ('Contents/Resources/python/', 'Contents/Resources/tools/llvm/')


def fail(why):
    sys.exit(f'package_macos: {why}')


def read(rel):
    with open(os.path.join(REPO, *rel.split('/')), encoding='utf-8') as f:
        return f.read()


def oldest_macos():
    """The oldest macOS the program is built for (CMakeLists.txt)."""
    return re.search(r'set\(CMAKE_OSX_DEPLOYMENT_TARGET "([\d.]+)"', read('CMakeLists.txt')).group(1)


def moltenvk_version():
    return re.search(r'MoltenVK/releases/download/v([\d.]+)/', read('CMakeLists.txt')).group(1)


def number(version):
    """The version as macOS wants it, one to three numbers: v0.1.55-3-gabc -> 0.1.55."""
    m = re.match(r'v?(\d+(?:\.\d+){0,2})(?![\da-f])', version)
    return m.group(1) if m else '0.0.0'


# What macOS shows the player when it asks for a permission, in the app's name. Without the first one it ends a program that opens the
# microphone (runtime/audio/mic_in.cpp). The second: motion controls over the network (runtime/input/dsu_client.cpp), asked for since macOS 15.
# (Not needed: the camera, which this program doesn't open on a Mac, and Bluetooth, which SDL uses itself on iOS only. An app signed with
# the "hardened runtime", as Apple's approval asks for, would need the entitlement com.apple.security.device.audio-input as well)
PERMISSIONS = {
    'NSMicrophoneUsageDescription': 'Games that use a microphone hear you through it: the GameCube Microphone, Wii Speak and the Logitech '
                                    'USB Microphone. RecompArch only listens if you turned one of them on in its settings.',
    'NSLocalNetworkUsageDescription': 'Motion controls can come from a phone or another computer in your network (DSU), if you set that up '
                                      'in the settings.',
}


def info_plist(version):
    return {
        'CFBundleDevelopmentRegion': 'en',
        'CFBundleDisplayName': APP,
        'CFBundleExecutable': APP,
        'CFBundleIconFile': f'{APP}.icns',
        'CFBundleIdentifier': IDENTIFIER,
        'CFBundleInfoDictionaryVersion': '6.0',
        'CFBundleName': APP,
        'CFBundlePackageType': 'APPL',
        'CFBundleShortVersionString': number(version),
        'CFBundleVersion': number(version),
        'LSApplicationCategoryType': 'public.app-category.games',
        'LSArchitecturePriority': ['arm64'],
        'LSMinimumSystemVersion': oldest_macos(),
        'NSHighResolutionCapable': True,
        'NSHumanReadableCopyright': 'GPL-3.0-or-later. Credits: Contents/Resources/CREDITS.md',
        **PERMISSIONS,
    }


def make_icns(pictures):
    """An .icns file of .png pictures (macOS reads PNG in it as it is): 512 and 1024 pixels."""
    kinds = {512: b'ic09', 1024: b'ic10'}
    parts = b''
    for path in pictures:
        with open(path, 'rb') as f:
            data = f.read()
        width, height = struct.unpack('>II', data[16:24])
        if data[:8] != b'\x89PNG\r\n\x1a\n' or width != height or width not in kinds:
            fail(f'{path}: not a square .png of 512 or 1024 pixels')
        parts += kinds[width] + struct.pack('>I', len(data) + 8) + data
    return b'icns' + struct.pack('>I', len(parts) + 8) + parts


def copy(src, folder):
    if not os.path.isfile(src):
        fail(f'{src} is missing: build first (docs/macos.md)')
    # (a link is followed, libraries have such ones, but not to somewhere else: that file is nobody's build)
    if os.path.dirname(os.path.realpath(src)) != os.path.realpath(os.path.dirname(src)):
        fail(f'{src} is a link that leads out of its folder')
    os.makedirs(folder, exist_ok=True)
    shutil.copy2(src, folder)


def stage(build_out, app, version, kit):
    contents = os.path.join(app, 'Contents')
    resources = os.path.join(contents, 'Resources')
    if os.path.islink(app):
        fail(f'{app} is a link: remove it first')
    if os.path.isdir(app):
        shutil.rmtree(app)
    copy(os.path.join(build_out, APP), os.path.join(contents, 'MacOS'))
    os.chmod(os.path.join(contents, 'MacOS', APP), 0o755)
    for lib in LIBRARIES:
        copy(os.path.join(build_out, lib), os.path.join(contents, 'Frameworks'))
    for rel in ('LICENSE', 'CREDITS.md', 'data/icons/recomparch.png'):
        copy(os.path.join(REPO, *rel.split('/')), resources)
    package_texts.stamp(resources)   # README.md, with the address of this build's source

    licences = os.path.join(build_out, 'licenses')
    for name in NEEDED_LICENCES:
        if not os.path.isfile(os.path.join(licences, name)) or os.path.islink(os.path.join(licences, name)):
            fail(f'{licences} has no {name}: no package without the licences of what is in it')
    for name in sorted(os.listdir(licences)):
        path = os.path.join(licences, name)
        if not name.endswith('.txt') or os.path.islink(path) or not os.path.isfile(path):
            print(f'left out, not a licence text: {path}')
            continue
        copy(os.path.join(licences, name), os.path.join(resources, 'licenses'))
    with open(os.path.join(licences, 'MoltenVK-parts.txt'), encoding='utf-8') as f:
        if f'MoltenVK {moltenvk_version()} ' not in f.read():
            fail(f'MoltenVK-parts.txt is not about MoltenVK {moltenvk_version()}, which this build uses: '
                 'look at its ExternalRevisions folder and bring data/macos/licenses up to date')

    keys = os.path.join(REPO, 'data', 'shadercache')
    for name in sorted(os.listdir(keys)):
        if name.endswith('_keys.bin'):
            copy(os.path.join(keys, name), os.path.join(resources, 'shadercache'))
    icons = os.path.join(REPO, 'data', 'icons')
    with open(os.path.join(resources, f'{APP}.icns'), 'wb') as f:
        f.write(make_icns([os.path.join(icons, 'recomparch.png'), os.path.join(icons, 'recomparch_1024.png')]))
    with open(os.path.join(contents, 'Info.plist'), 'wb') as f:
        plistlib.dump(info_plist(version), f)
    with open(os.path.join(contents, 'PkgInfo'), 'wb') as f:
        f.write(b'APPL????')

    if kit:
        subprocess.run([sys.executable, os.path.join(TOOLS, 'stage_build_kit.py'), '--dest', resources, '--app', APP,
                        '--platform', 'macos'], check=True)
        for name in KIT_LICENCES:
            if not os.path.isfile(os.path.join(resources, 'licenses', name)):
                fail(f'the build kit has brought no {name}')


def check(app):
    """Nothing in the app that must never be in a package or that macOS would refuse."""
    wrong = [f'{name}: only Contents belongs in an app' for name in os.listdir(app) if name != 'Contents']
    inside = os.path.realpath(app) + os.sep
    for root, dirs, files in os.walk(app):
        for name in dirs + files:
            path = os.path.join(root, name)
            rel = os.path.relpath(path, app).replace(os.sep, '/')
            low = name.lower()
            if os.path.islink(path):
                # (one with a whole path in it leads out on every other computer)
                if os.path.isabs(os.readlink(path)) or not os.path.realpath(path).startswith(inside):
                    wrong.append(f'{rel}: a link that leads out of the app')
                elif not os.path.exists(path):
                    wrong.append(f'{rel}: a link to nothing')
            text = low.endswith('.md') and (name in TEXTS or rel.startswith(KIT_PROGRAMS))
            if (name in dirs and low in PLAYERS_FOLDERS) or low in PLAYERS_FILES or (low.endswith(PLAYERS_ENDINGS) and not text):
                wrong.append(f'{rel}: games, their code, saves, settings and keys are the player\'s')
            if low.endswith('.ini') and not rel.startswith(KIT_PROGRAMS):     # (Python has a few of its own)
                wrong.append(f'{rel}: settings are the player\'s')
            if low.endswith('.dylib') and not rel.startswith(KIT_PROGRAMS) and rel not in [f'Contents/Frameworks/{lib}' for lib in LIBRARIES]:
                wrong.append(f'{rel}: a library that is not the program\'s')
            # (the kit's Python brings a few of its own; any other was made by running a script here)
            if name == '__pycache__' and not rel.startswith('Contents/Resources/python/'):
                wrong.append(f'{rel}: left by a run of Python')
    for name in os.listdir(os.path.join(app, 'Contents', 'MacOS')):
        if name != APP:
            wrong.append(f'Contents/MacOS/{name}: only the program belongs there')
    if wrong:
        fail('\n  '.join(['the app is not fit to be packed:', *wrong]))


def is_macho(path):
    with open(path, 'rb') as f:
        return f.read(4) in (b'\xcf\xfa\xed\xfe', b'\xca\xfe\xba\xbe')


def sign(app):
    """Inside out: the kit's programs and libraries, the app's libraries, then the app over all of it."""
    contents = os.path.join(app, 'Contents')
    todo = []
    for top in ('Resources', 'Frameworks'):
        for root, _, files in os.walk(os.path.join(contents, top)):
            todo += [p for p in (os.path.join(root, f) for f in files) if not os.path.islink(p) and is_macho(p)]
    for path in [*sorted(todo), app]:
        subprocess.run(['codesign', '--force', '--sign', '-', path], check=True)
    verify(app)
    print(f'signed ad hoc: {len(todo)} programs and libraries, and the app')


def verify(app):
    subprocess.run(['codesign', '--verify', '--deep', '--strict', '--verbose=2', app], check=True)


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('--build-out', default=os.path.join(REPO, 'out'), help='where the build left the program')
    ap.add_argument('--out', default=os.path.join(REPO, 'dist', 'publish-macos'))
    ap.add_argument('--version', help='default: $RECOMP_VERSION, else git describe')
    ap.add_argument('--zip', action='store_true', help='also pack it (needs a Mac: ditto keeps links and modes)')
    ap.add_argument('--layout-only', action='store_true', help='no build kit, no signature')
    ap.add_argument('--verify', metavar='APP', help="only check a finished app's signature: is every file as it was signed?")
    a = ap.parse_args()
    if a.verify:
        return verify(a.verify)
    if not a.layout_only and sys.platform != 'darwin':
        fail('signing needs a Mac (--layout-only makes the folder without it)')
    version = a.version or os.environ.get('RECOMP_VERSION') or subprocess.run(
        ['git', 'describe', '--tags', '--always'], cwd=REPO, capture_output=True, text=True).stdout.strip() or 'dev'
    app = os.path.join(os.path.abspath(a.out), f'{APP}.app')
    stage(os.path.abspath(a.build_out), app, version, kit=not a.layout_only)
    check(app)
    if not a.layout_only:
        wrong = check_packages.folders_and_texts(app)
        if wrong:
            fail('\n  '.join(['the app is not fit to be packed:', *wrong]))
        sign(app)
    print(app)
    if a.zip:
        archive = os.path.join(os.path.abspath(a.out), f'{APP}-{version}-macos-arm64.zip')
        if os.path.exists(archive):
            os.remove(archive)
        subprocess.run(['ditto', '-c', '-k', '--keepParent', app, archive], check=True)
        print(f'{archive}: {os.path.getsize(archive) >> 20} MB')


if __name__ == '__main__':
    main()
