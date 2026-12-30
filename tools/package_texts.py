#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""The texts a package must bring: the licence of everything that is in it, and where its source code is.

  python tools/package_texts.py --stamp FOLDER [--licences-only]
        writes FOLDER/README.md (the repository's, with a line that names the source of exactly this build) and
        FOLDER/licenses/SOURCE.txt (the same, and where the source of the LGPL libraries is). --licences-only: no
        README.md (the Android app has none)

TEXTS below says which text stands for what, and in which packages. tools/check_packages.py looks for them in every
finished package; tools/tests/test_package_texts.py compares the list with CREDITS.md, data/licenses/ and the build. A new
library, or code with a notice of its own, gets a row in CREDITS.md and one here.
"""
import argparse
import os
import re
import subprocess

REPO = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
PROJECT = 'https://github.com/Flankrat/RecompArch'

ALL = ('windows', 'linux', 'macos', 'android')
PC = ('windows', 'linux', 'macos')
WL = ('windows', 'linux')
W, L, M, A = (('windows',), ('linux',), ('macos',), ('android',))
# (file in the package's licenses folder, the packages it belongs in, what of CREDITS.md it covers, and, where it is needed only
# together with a certain file, a pattern for that file's name)
TEXTS = [
    ('nod-LICENSE-MIT.txt', ALL, ('nod',)),
    ('nod-crates.txt', ALL, ("nod's Rust crate dependencies",)),
    ('nlohmann-json-LICENSE.MIT.txt', ALL, ('nlohmann/json',)),
    ('libarchive-COPYING.txt', ALL, ('libarchive',)),
    ('zlib-LICENSE.txt', ALL, ('zlib',)),
    ('liblzma-COPYING.0BSD.txt', ALL, ('liblzma',)),
    ('Monocypher-LICENCE.txt', ALL, ('Monocypher',)),
    ('rcheevos-LICENSE.txt', ALL, ('rcheevos',)),
    ('libchdr-LICENSES.txt', ALL, ('libchdr', 'inside libchdr')),
    ('glslang-LICENSE.txt', ALL, ('glslang',)),
    ('SPIRV-Cross-LICENSE-MIT.txt', ALL, ('SPIRV-Cross',)),
    ('xdelta3-COPYING.txt', ALL, ('xdelta3',)),
    ('mGBA-LICENSE.txt', ALL, ('mGBA',)),
    ('sentry-native-LICENSE.txt', ALL, ('sentry-native',)),
    ('sentry-mpack-LICENSE.txt', ALL, ('mpack',)),
    ('libunwind-COPYING.txt', L, ('libunwind',)),
    ('libunwindstack-LICENSE.txt', A, ('libunwindstack-ndk',)),
    ('vkd3d-shader-LICENSE.txt', ALL, ('vkd3d-shader',)),
    ('vkd3d-shader-COPYING.txt', ALL, ('vkd3d-shader',)),
    ('dxvk-LICENSE.txt', L, ('dxvk-native',)),
    ('MoltenVK-LICENSE.txt', M, ('MoltenVK',)),
    ('MoltenVK-parts.txt', M, ('MoltenVK',)),
    ('SDL3-LICENSE.txt', PC, ('SDL3',)),
    ('imgui-LICENSE.txt', PC, ('Dear ImGui',)),
    ('libusb-COPYING.txt', PC, ('libusb',)),
    ('libfreenect-APACHE20.txt', WL, ('libfreenect',), r'recomparch_kinect\.'),
    ('libfreenect2-APACHE20.txt', WL, ('libfreenect2',), r'recomparch_kinect\.'),
    ('stb-LICENSE.txt', WL, ('stb_image',), r'recomparch_kinect\.'),
    ('onnxruntime-LICENSE.txt', ALL, ('ONNX Runtime',), r'onnxruntime\.'),
    ('onnxruntime-ThirdPartyNotices.txt', ALL, ('ONNX Runtime',), r'onnxruntime\.'),
    ('mediapipe-pose-models-LICENSE.txt', ALL, ('MediaPipe',), r'_mediapipe_\w+\.onnx$'),
    ('rom-font-DejaVu-LICENSE.txt', ALL, ('DejaVu Sans',)),
    ('dreamcast-font-LICENSE.txt', ALL, ('Noto Sans CJK',)),
    ('melee-options-LICENSE.txt', ALL, ('Slippi',)),
    ('small-parts.txt', ALL, ('Aurora', 'MAME', "Speex's")),
    ('ps3-libsce.txt', ALL, ('libsce',)),
    ('vita-decrypt.txt', ALL, ('Vita3K',)),
    ('psp-decrypt.txt', ALL, ('PPSSPP', 'JPCSP')),
    # the consoles in the program itself
    ('SameBoy-LICENSE.txt', PC, ('SameBoy',)),
    ('BlastEm-COPYING.txt', PC, ('BlastEm',)),
    ('Beetle-VB.txt', PC, ('Beetle VB',)),
    ('blip_buf-LICENSE.txt', PC, ('blip_buf',)),
    ('Beetle-PSX-COPYING.txt', PC, ('Beetle PSX',)),
    ('libretro-common-LICENSE.txt', PC, ('Beetle PSX',)),
    ('melonDS-LICENSE.txt', PC, ('melonDS',)),
    ('FreeBIOS-LICENSE.txt', PC, ('FreeBIOS',)),
    ('MesenCE-LICENSE.txt', PC, ('MesenCE',)),
    ('MesenCE-SOURCE.txt', PC, ('MesenCE',)),
    ('magic_enum-LICENSE.txt', PC, ('magic_enum',)),
    # and those in a library of their own (cmake/library_consoles.cmake)
    ('MAME-aica-LICENSE.txt', WL, ('MAME',), r'recomparch_dreamcast\.'),
    ('play.txt', WL, ('Play!',), r'recomparch_ps2\.'),
    ('MesenCE-WonderSwan.txt', WL, ('MesenCE',), r'recomparch_ws\.'),
    ('PPSSPP.txt', WL, ('PPSSPP',), r'recomparch_psp\.'),
    ('PPSSPP-libraries.txt', WL, ('PPSSPP',), r'recomparch_psp\.'),
    ('PPSSPP-SOURCE.txt', WL, ('PPSSPP',), r'recomparch_psp\.'),
    ('vita2d-MIT.txt', WL, ('vita2d',), r'recomparch_vita\.'),
    ('SDL-zlib.txt', WL, ('SDL',), r'recomparch_vita\.'),
    ('UVLoader-Apache-2.0.txt', WL, ('UVLoader',), r'recomparch_vita\.'),
    ('Cemu-LICENSE.txt', WL, ('Cemu',), r'recomparch_wiiu\.'),
    ('MPLUSRounded1c-OFL.txt', WL, ('M+',), r'console_files/wiiu/'),
    ('3ds-azahar-LICENSE.txt', WL, ('Azahar',), r'recomparch_n3ds\.'),
    ('unifont-COPYING.txt', WL, ('Unifont',), r'console_files/n3ds/'),
    ('unifont-OFL-1.1.txt', WL, ('Unifont',), r'console_files/n3ds/'),
    ('ares-N64.txt', WL, ('ares',), r'recomparch_n64\.'),
    ('ares-N64-Apache-2.0.txt', WL, ('Vulkan-Headers',), r'recomparch_n64\.'),
    # the kit that builds a game's code
    ('LLVM-LICENSE.txt', ALL, ('LLVM',), r'(?:^|/)(?:clang(?:\.exe)?|libllvm\.so)$'),
    ('clang-LICENSE.txt', ALL, ('LLVM',), r'(?:^|/)(?:clang(?:\.exe)?|libllvm\.so)$'),
    ('lld-LICENSE.txt', ALL, ('LLVM',), r'(?:^|/)(?:clang(?:\.exe)?|libllvm\.so)$'),
    ('Python-LICENSE.txt', ALL, ('CPython',), r'(?:^|/)python/'),
    ('python-parts.txt', ('linux', 'macos', 'android'), ('CPython',), r'(?:^|/)python/'),
    ('rexglue/LICENSE', WL, ('ReXGlue SDK',), r'cores/x360/sdk/'),
    ('rexglue/SOURCE.txt', WL, ('ReXGlue SDK',), r'cores/x360/sdk/'),
    ('RecompArch-cores-x360-LICENSE.txt', WL, ('ReXGlue SDK',), r'cores/x360/'),
    ('xboxrecomp-LICENSE.txt', W, ('xboxrecomp',), r'cores/xbox/'),
    ('xboxrecomp-LGPL-2.1.txt', W, ('xboxrecomp',), r'cores/xbox/'),
    ('RecompArch-cores-xbox-LICENSE.txt', W, ('xboxrecomp',), r'cores/xbox/'),
    ('nxdk-MIT-LICENSE.txt', W, ('nxdk',), r'cores/xbox/'),
    ('capstone-LICENSE.txt', W, ('capstone',), r'(?:^|/)capstone/'),
    ('mingw-w64/COPYING', W, ('MinGW-w64',), r'tools/mingw/'),
    ('llvm-mingw-LICENSE.txt', W, ("LLVM's",), r'tools/mingw/'),
    ('DirectX-Headers-LICENSE.txt', W, ('DirectX-Headers',), r'tools/mingw/'),
    ('Vulkan-Headers-LICENSE.txt', W, ('Vulkan-Headers',), r'cores/xbox/'),
    ('cmake/LICENSE.rst', W, ('CMake',), r'tools/cmake/'),
    ('ninja-LICENSE.txt', W, ('Ninja',), r'tools/ninja/'),
    # the app's own libraries
    ('androidx-material-kotlin-LICENSE.txt', A, ('AndroidX', 'Material Components', 'Kotlin standard library')),
]
# Rows of CREDITS.md's lists of libraries that need no text of their own in a package, and why
NO_TEXT = {
    'MD5': "rcheevos' file, under zlib-like terms that ask nothing of a program",
    'SHA-1': 'public domain',
    'PSL1GHT': 'its notice is in tools/ps3/import_names.txt, the only file with something of it',
    'envytools': 'numbers only, no code',
    'Mesa': 'facts only, no code',
    'Android NDK': "with the Xbox 360's build kit, which the app doesn't have yet (tools/package_android.sh -x)",
}


def platform_of(names):
    """Which package these files are, or None when the program isn't among them."""
    for name in names:
        if re.search(r'(?:^|[/!])AndroidManifest\.xml$', name):
            return 'android'
        if re.search(r'Contents/MacOS/RecompArch$', name):
            return 'macos'
        if re.search(r'(?:^|[/!])RecompArch\.exe$', name):
            return 'windows'
        if re.search(r'(?:^|[/!])RecompArch-Updater$', name):
            return 'linux'
    return None


def missing(names, platform=None):
    """What a package with these files lacks (names as check_packages.py has them: / and ! between folders and archives)."""
    platform = platform or platform_of(names)
    if not platform:
        return []
    # (the package's own licenses folder is the one highest up: a toolkit in it has one too)
    tops = [n[:n.index('/licenses/') + 10] for n in (n.replace('!', '/') for n in names) if '/licenses/' in n]
    top = min(tops, key=lambda t: t.count('/')) if tops else None
    have = {n.replace('!', '/')[len(top):] for n in names if n.replace('!', '/').startswith(top)} if top else set()
    lack = []
    for file, platforms, _, *needs in TEXTS:
        if platform in platforms and file not in have and (not needs or any(re.search(needs[0], n.replace('!', '/')) for n in names)):
            lack.append(f'licenses/{file}')
    if 'SOURCE.txt' not in have:
        lack.append('licenses/SOURCE.txt')
    return lack


def git(*args):
    return subprocess.run(['git', '-C', REPO, *args], capture_output=True, text=True, check=True).stdout.strip()


def source_address():
    """The address of the source this checkout is, and what to add when it isn't quite that."""
    changed = git('status', '--porcelain', '--untracked-files=no')
    return f'{PROJECT}/tree/{git("rev-parse", "HEAD")}', ' (built with changes that are not there)' if changed else ''


def read(rel):
    with open(os.path.join(REPO, *rel.split('/')), encoding='utf-8') as f:
        return f.read()


def readme(address, note=''):
    """README.md with the line below its title."""
    title, rest = read('README.md').split('\n', 1)
    return f'{title}\n\nThe source code of exactly this build: <{address}>{note}\n{rest}'


def source_text(address, note=''):
    vkd3d = re.search(r'https://dl\.winehq\.org/vkd3d/source/vkd3d-[\d.]+\.tar\.xz', read('CMakeLists.txt')).group()
    libusb = re.search(r'https://github\.com/libusb/libusb/archive/[0-9a-f]{40}\.tar\.gz', read('cmake/libusb.cmake')).group()
    azahar = re.search(r'set\(N3DS_AZAHAR_COMMIT ([0-9a-f]{40})\)', read('cmake/n3ds.cmake')).group(1)
    return f"""RecompArch is free software under the GNU General Public License, version 3 or later. The source code of exactly this
build, with the scripts that build it:

  {address}{note}

Those scripts fetch the libraries the program is built with, each at a fixed version and with its checksum. These are under the
GNU Lesser General Public License. Their source is at the addresses below; to use a changed one, put it in the place of that
address and build the program again.

  vkd3d-shader (Android, Linux, macOS: part of the program; Windows: libvkd3d-shader-1.dll, tools/build_vkd3d_windows.sh)
    {vkd3d}
  libusb (Linux, macOS, Windows: part of the program; for the Kinect also a library beside it, libusb-1.0.dll or
  libusb-1.0.so, which can be replaced as it is)
    {libusb}
  blip_buf and other files that carry the LGPL's name in their first lines: in RecompArch's own source
  SoundTouch, in the Nintendo 3DS's library (Linux, Windows)
    https://github.com/Flankrat/recomparch-azahar/tree/{azahar} (externals)
  FFmpeg and libmspack, in the Xbox 360's build kit, and FFmpeg, in the PSP's library (Linux, Windows):
    rexglue/SOURCE.txt and PPSSPP-SOURCE.txt in this folder
"""


def stamp(folder, licences_only=False):
    address, note = source_address()
    os.makedirs(os.path.join(folder, 'licenses'), exist_ok=True)
    texts = {'licenses/SOURCE.txt': source_text(address, note)}
    if not licences_only:
        texts['README.md'] = readme(address, note)
    for rel, text in texts.items():
        with open(os.path.join(folder, *rel.split('/')), 'w', encoding='utf-8', newline='\n') as f:
            f.write(text)
    print(f'source of this build: {address}{note}')


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('--stamp', metavar='FOLDER', required=True)
    ap.add_argument('--licences-only', action='store_true')
    a = ap.parse_args()
    stamp(a.stamp, a.licences_only)


if __name__ == '__main__':
    main()
