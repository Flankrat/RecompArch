# SPDX-License-Identifier: GPL-3.0-or-later
"""tools/package_texts.py: every library in CREDITS.md and every text in data/licenses/ has its place in the packages, the build
and the packaging scripts put the texts there, and a package that lacks one is noticed, on every system.

  python -m unittest discover -s tools/tests      (from the repo root)
"""
import contextlib
import glob
import io
import os
import re
import sys
import tempfile
import unittest

TOOLS = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
REPO = os.path.dirname(TOOLS)
sys.path.insert(0, TOOLS)
import check_packages as cp  # noqa: E402
import package_texts as pt  # noqa: E402

# the program, and a file for every pattern in TEXTS
PROGRAM = {'windows': 'RecompArch/RecompArch.exe', 'linux': 'RecompArch/RecompArch-Updater', 'android': 'AndroidManifest.xml',
           'macos': 'RecompArch.app/Contents/MacOS/RecompArch'}
TOP = {'windows': 'RecompArch/', 'linux': 'RecompArch/', 'android': 'assets/kit.zip!', 'macos': 'RecompArch.app/Contents/Resources/'}
LIBRARIES = ('dreamcast', 'ps2', 'ws', 'psp', 'vita', 'wiiu', 'n3ds', 'n64', 'kinect')


def read(*rel):
    with open(os.path.join(REPO, *rel), encoding='utf-8') as f:
        return f.read()


def package(platform):
    """The file names of a package with everything in it."""
    top, ending = TOP[platform], '.dll' if platform == 'windows' else '.so'
    names = [PROGRAM[platform], top + 'pose/onnxruntime' + ending, top + 'pose/pose_estimation_mediapipe_2023mar.onnx', top + 'python/x']
    names += ['lib/arm64-v8a/librecomparch_lift.so'] if platform == 'android' else [top + 'tools/blood/recomparch-lift' + ('.exe' if platform == 'windows' else '')]
    names += ['lib/arm64-v8a/libllvm.so'] if platform == 'android' else [top + 'tools/llvm/bin/clang' + ('.exe' if platform == 'windows' else '')]
    if platform in pt.WL:
        names += [f'{top}recomparch_{c}{ending}' for c in LIBRARIES] + [top + 'console_files/wiiu/a', top + 'console_files/n3ds/a', top + 'cores/x360/sdk/licenses/x/LICENSE',
                                                                              top + 'cores/xbox/a', top + 'python/capstone/a']
    if platform == 'windows':
        names += [top + n for n in ('tools/mingw/a', 'tools/cmake/a', 'tools/ninja/a')]
    texts = [f for f, platforms, *_ in pt.TEXTS if platform in platforms] + ['SOURCE.txt']
    return names + [f'{top}licenses/{f}' for f in texts]


class PackageTextsTest(unittest.TestCase):
    def test_a_missing_text_is_noticed_on_every_system(self):
        for platform in pt.ALL:
            names = package(platform)
            self.assertEqual(pt.platform_of(names), platform)
            self.assertEqual(pt.missing(names), [], platform)
            texts = [n for n in names if n.startswith(TOP[platform] + 'licenses/')]
            self.assertGreater(len(texts), 30)
            for text in texts:
                self.assertEqual(pt.missing([n for n in names if n != text]), [text[len(TOP[platform]):]], platform)
            # (a package without the folder lacks all of them; as check_packages.py names files, below the package's own name)
            self.assertEqual(len(pt.missing([n for n in names if n not in texts])), len(texts), platform)
            self.assertEqual(pt.missing(['p.zip!' + n for n in names]), [], platform)
            if platform in pt.WL:   # (the program's own folder, not packed)
                self.assertEqual(pt.missing([n[len('RecompArch/'):] for n in names]), [], platform)

    def test_a_text_is_asked_for_only_with_its_part(self):
        names = [n for n in package('linux') if 'recomparch_ps2' not in n and not n.endswith('/play.txt')]
        self.assertEqual(pt.missing(names), [])
        self.assertEqual(pt.missing([*names, 'RecompArch/librecomparch_ps2.so']), ['licenses/play.txt'])
        self.assertEqual(pt.missing(['some/folder/a.txt']), [])   # (no package of the program)

    def test_a_library_within_another_needs_its_text_too(self):
        names, lib = package('android'), 'lib/arm64-v8a/libcrypto_python.so'
        found = [(name, lib) for name in pt.inside(b'\0OpenSSL 3.5.9 29 Sep 2026\0deflate 1.3.2 Copyright 1995-2026')]
        self.assertEqual([n for n, _ in found], ['OpenSSL', 'zlib'])
        self.assertEqual(pt.missing(names, found=found), [])
        less = [n for n in names if not n.endswith('/python-parts.txt')]
        # (Python's own licence doesn't have OpenSSL's, but on Windows)
        self.assertEqual(pt.missing(less, found=found), ['licenses/python-parts.txt', f'the licence of OpenSSL, which is in {lib}'])
        self.assertEqual(pt.missing(package('windows'), found=[('OpenSSL', 'python/libcrypto-3.dll')]), [])
        self.assertIn('nothing may bring Berkeley DB', pt.missing(names, found=[('Berkeley DB', 'a.so')])[0])
        # words that only name a library are not the library
        self.assertEqual(pt.inside(b'libusb_device libxml2 OpenSSL 3.0.0 and newer libavcodec.so. lz4 SDL'), [])

    def test_every_library_of_the_credits(self):
        covered = [c for _, _, credits, *_ in pt.TEXTS for c in credits]
        rows, header = [], ''
        for line in read('CREDITS.md').splitlines():
            if not line.startswith('|'):
                header = ''
            elif not header:
                header = line
            elif re.search(r'\| Licence \|$', header) and not line.startswith('|---'):
                rows.append(line.split(' | ')[0][2:])
        self.assertGreater(len(rows), 45)
        for row in rows:
            words = re.sub(r'\]\([^)]*\)', '', row).replace('[', '')
            self.assertTrue(any(c in words for c in [*covered, *pt.NO_TEXT]), f'CREDITS.md names "{words[:80]}": no licence text for it in tools/package_texts.py')
        # and the other way round
        whole = read('CREDITS.md')
        if 'MoltenVK' not in whole:   # (comes with the Mac build)
            covered = [c for c in covered if c != 'MoltenVK']
        for name in covered:
            self.assertIn(name, whole, 'tools/package_texts.py names something that CREDITS.md does not')

    def test_every_text_of_the_repository(self):
        listed = {f for f, *_ in pt.TEXTS}
        build = ''.join(read(os.path.relpath(f, REPO)) for f in [os.path.join(REPO, 'CMakeLists.txt'), *glob.glob(os.path.join(REPO, 'cmake', '*.cmake')),
                                                                 *glob.glob(os.path.join(TOOLS, '*.sh')), os.path.join(TOOLS, 'fetch_toolchain.py'),
                                                                 os.path.join(REPO, 'families', 'psp', 'CMakeLists.txt')])
        for name in os.listdir(os.path.join(REPO, 'data', 'licenses')):
            self.assertIn(name, listed, f'data/licenses/{name}: which packages does it belong in? (tools/package_texts.py)')
            self.assertTrue(f'data/licenses/{name}' in build, f'nothing copies data/licenses/{name} into a package')
        # those whose name is made elsewhere: by the build kit, or from a variable
        made = {'PPSSPP.txt', 'PPSSPP-libraries.txt', 'melee-options-LICENSE.txt', '3ds-azahar-LICENSE.txt', 'androidx-material-kotlin-LICENSE.txt'}
        build += read('tools', 'build_lifter.py') + read('tools', 'stage_build_kit.py') + read('cmake', 'psp.cmake')
        for file, platforms, *_ in pt.TEXTS:
            if platforms != pt.M and file not in made and not re.match(r'(rexglue|cmake|mingw-w64)/|xboxrecomp-|RecompArch-cores-', file):
                self.assertTrue(file in build, f'nothing in the build puts {file} into a package')

    def test_the_scripts_write_where_the_source_is(self):
        address = pt.PROJECT + '/tree/' + '0' * 40
        text = pt.readme(address)
        self.assertEqual(text.split('\n')[:4], ['# RecompArch', '', f'The source code of exactly this build: <{address}>', ''])
        self.assertEqual(text.split('\n', 3)[3], read('README.md').split('\n', 1)[1])
        for part in (address, 'vkd3d-', '/libusb/archive/', '/recomparch-azahar/tree/'):
            self.assertIn(part, pt.source_text(address))
        for name in ('package.ps1', 'package_linux_hub.sh', 'package_android.sh'):
            self.assertRegex(read('tools', name), r'package_texts\.py"\)? --stamp', name)
        with tempfile.TemporaryDirectory() as tmp, contextlib.redirect_stdout(io.StringIO()):
            try:
                pt.stamp(tmp)
            except (OSError, pt.subprocess.CalledProcessError):
                self.skipTest('no git here')
            with open(os.path.join(tmp, 'README.md'), encoding='utf-8') as f:
                self.assertRegex(f.read(), rf'<{re.escape(pt.PROJECT)}/tree/[0-9a-f]{{40}}>')
            self.assertTrue(os.path.getsize(os.path.join(tmp, 'licenses', 'SOURCE.txt')))

    def test_a_package_as_a_folder(self):
        with tempfile.TemporaryDirectory() as tmp:
            for name in package('macos'):
                path = os.path.join(tmp, *name.split('/'))
                os.makedirs(os.path.dirname(path), exist_ok=True)
                with open(path, 'wb') as f:
                    f.write(b'text')
            self.assertEqual(cp.folders_and_texts(os.path.join(tmp, 'RecompArch.app')), [])
            resources = os.path.join(tmp, 'RecompArch.app', 'Contents', 'Resources')
            os.remove(os.path.join(resources, 'licenses', 'python-parts.txt'))
            with open(os.path.join(resources, 'python', 'x'), 'wb') as f:
                f.write(b'\xcf\xfa\xed\xfe OpenSSL 3.5.9 29 Sep 2026\0/Users/jane/a')
            found = cp.folders_and_texts(os.path.join(tmp, 'RecompArch.app'))
            with open(os.path.join(resources, 'licenses', 'python-parts.txt'), 'wb') as f:
                f.write(b' \n')   # (a text with nothing in it is none)
            self.assertEqual(cp.folders_and_texts(os.path.join(tmp, 'RecompArch.app')), found)
            self.assertEqual(found[0], 'FOLDER: Contents/Resources/python/x names the folder of the user jane')
            self.assertEqual(found[1:], ['TEXT: licenses/python-parts.txt is missing',
                                         'TEXT: the licence of OpenSSL, which is in Contents/Resources/python/x is missing'])

    def test_packages_are_built_without_the_builders_folders(self):
        self.assertNotIn('CMAKE_SOURCE_DIR', read('cmake', 'app_info.h.in'))   # (a program would hold it)
        for name in ('package_all.ps1', 'package_linux_hub.sh', 'package_android.sh'):
            self.assertIn('-DRECOMP_SHORT_PATHS=ON', read('tools', name), name)
        for data, users in ((rb'C:\Users\Jane\a.cpp', ['Jane']), (b'x="/home/jane-doe/a"', ['jane-doe']), (b'-L/Users/j.d/lib', ['j.d']), (b'/mnt/c/Users/jane/a', ['jane']), (b'/c/Users/jane/a', ['jane']),
                            (b'-isystem/home/jane/a', ['jane']), ('/mnt/c/Users/jane/a'.encode('utf-16-le'), ['jane']),
                            (r'D:\\Users\\Jane\\a'.encode('utf-16-le'), []), (r'D:\Users\Jane\a'.encode('utf-16-le'), ['Jane']), ('/home/jane/a'.encode('utf-16-le'), ['jane']),
                            (b'/dev_hdd0/home/00000001/savedata', []), (b'/home/000000012/a', ['000000012']),   # (a PlayStation 3's first user)
                            (b'C:/Users/runneradmin/a /home/runner/a https://example.org/home/page /home/<name>/ %USERPROFILE%', [])):
            self.assertEqual(cp.user_folders(data), users, data)


if __name__ == '__main__':
    unittest.main()
