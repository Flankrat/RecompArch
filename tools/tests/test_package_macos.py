# SPDX-License-Identifier: GPL-3.0-or-later
"""tools/package_macos.py: the app's folders, what it refuses, its icon and its version. Made-up files
stand in for the build's, so this runs on every system; signing and starting it needs a Mac
(.github/workflows/macos.yml)."""
import os
import plistlib
import shutil
import struct
import subprocess
import sys
import tempfile
import unittest

TOOLS = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, TOOLS)
import package_macos as pm   # noqa: E402


class PackageMacosTest(unittest.TestCase):
    def setUp(self):
        self.dir = tempfile.mkdtemp(prefix='recomp_package_macos_')
        self.addCleanup(shutil.rmtree, self.dir, ignore_errors=True)
        self.build = os.path.join(self.dir, 'out')
        self.app = os.path.join(self.dir, 'dist', 'RecompArch.app')
        for rel in ('RecompArch', *pm.LIBRARIES, *(f'licenses/{n}' for n in pm.NEEDED_LICENCES), 'licenses/other.txt',
                    'recomparch_key_test', 'games/Some Game/save.bin'):
            self.write(rel, rel)
        self.write('licenses/MoltenVK-parts.txt', f'MoltenVK {pm.moltenvk_version()} (made up)')

    def write(self, rel, text):
        path = os.path.join(self.build, *rel.split('/'))
        os.makedirs(os.path.dirname(path), exist_ok=True)
        with open(path, 'w', encoding='utf-8') as f:
            f.write(text)

    def package(self, version='v1.2.3'):
        return subprocess.run([sys.executable, os.path.join(TOOLS, 'package_macos.py'), '--layout-only', '--build-out', self.build,
                               '--out', os.path.dirname(self.app), '--version', version], capture_output=True, text=True)

    def test_layout(self):
        r = self.package()
        self.assertEqual(r.returncode, 0, r.stderr)
        c = os.path.join(self.app, 'Contents')
        self.assertEqual(sorted(os.listdir(c)), ['Frameworks', 'Info.plist', 'MacOS', 'PkgInfo', 'Resources'])
        self.assertEqual(os.listdir(os.path.join(c, 'MacOS')), ['RecompArch'])   # no test program, no player's games
        self.assertEqual(sorted(os.listdir(os.path.join(c, 'Frameworks'))), sorted(pm.LIBRARIES))
        res = os.listdir(os.path.join(c, 'Resources'))
        for name in ('LICENSE', 'CREDITS.md', 'README.md', 'RecompArch.icns', 'recomparch.png', 'licenses', 'shadercache'):
            self.assertIn(name, res)
        self.assertNotIn('games', res)
        self.assertEqual(sorted(os.listdir(os.path.join(c, 'Resources', 'licenses'))),
                         sorted([*pm.NEEDED_LICENCES, 'other.txt', 'SOURCE.txt']))
        with open(os.path.join(c, 'Info.plist'), 'rb') as f:
            info = plistlib.load(f)
        self.assertEqual(info['CFBundleShortVersionString'], '1.2.3')
        self.assertEqual(info['LSMinimumSystemVersion'], pm.oldest_macos())
        self.assertTrue(os.path.isfile(os.path.join(c, 'MacOS', info['CFBundleExecutable'])))
        self.assertTrue(os.path.isfile(os.path.join(c, 'Resources', info['CFBundleIconFile'])))

    def test_macos_can_say_why_it_asks(self):
        """macOS ends an app that opens the microphone without a text for the player."""
        self.assertEqual(self.package().returncode, 0)
        with open(os.path.join(self.app, 'Contents', 'Info.plist'), 'rb') as f:
            info = plistlib.load(f)
        for key, word in (('NSMicrophoneUsageDescription', 'microphone'), ('NSLocalNetworkUsageDescription', 'network')):
            self.assertIn(word, info[key])
            self.assertTrue(info[key].endswith('.'))
        # nothing else that macOS guards is opened on a Mac: whoever adds it adds its text too
        for folder, _, names in os.walk(os.path.join(pm.REPO, 'runtime')):
            for name in names:
                if name.endswith(('.cpp', '.c', '.h', '.mm', '.m')):
                    with open(os.path.join(folder, name), encoding='utf-8', errors='replace') as f:
                        text = f.read()
                    for call in ('SDL_OpenCamera', 'SDL_INIT_CAMERA', 'AVCaptureDevice', 'CBCentralManager', 'IOBluetoothDevice'):
                        self.assertNotIn(call, text, f'{name}: package_macos.py needs a text for the player (PERMISSIONS)')

    def test_a_second_run_leaves_nothing_of_the_first(self):
        self.assertEqual(self.package().returncode, 0)
        old = os.path.join(self.app, 'Contents', 'Resources', 'old.txt')
        with open(old, 'w'):
            pass
        self.assertEqual(self.package().returncode, 0)
        self.assertFalse(os.path.exists(old))

    def test_no_package_without_the_licences(self):
        for name in pm.NEEDED_LICENCES:
            with self.subTest(name):
                path = os.path.join(self.build, 'licenses', name)
                os.rename(path, path + '.away')
                r = self.package()
                os.rename(path + '.away', path)
                self.assertNotEqual(r.returncode, 0)
                self.assertIn(name, r.stderr)

    def test_the_parts_list_must_fit_the_library(self):
        self.write('licenses/MoltenVK-parts.txt', 'MoltenVK 1.0.0 (an older one)')
        r = self.package()
        self.assertNotEqual(r.returncode, 0)
        self.assertIn('MoltenVK-parts.txt', r.stderr)

    def test_the_real_parts_list_fits(self):
        self.assertIn(f'MoltenVK {pm.moltenvk_version()} ', pm.read('data/macos/licenses/MoltenVK-parts.txt'))

    def test_what_check_refuses(self):
        self.assertEqual(self.package().returncode, 0)
        pm.check(self.app)
        for rel in ('Resources/games', 'Resources/game_code', 'Resources/keys', 'Resources/tools/__pycache__', 'MacOS/games'):
            with self.subTest(rel):
                path = os.path.join(self.app, 'Contents', *rel.split('/'))
                os.makedirs(path)
                with self.assertRaises(SystemExit):
                    pm.check(self.app)
                os.rmdir(path)
        os.makedirs(os.path.join(self.app, 'Contents', 'Resources', 'python', 'lib', '__pycache__'))   # (the kit's own)
        pm.check(self.app)

    def test_only_licence_texts_are_taken(self):
        for rel in ('wii_common.key', 'game.iso', '.DS_Store', 'folder/a.txt'):
            self.write(f'licenses/{rel}', 'private')
        self.write('elsewhere/secret.txt', 'private')
        linked = self.link(os.path.join(self.build, 'elsewhere', 'secret.txt'), os.path.join(self.build, 'licenses', 'link.txt'))
        r = self.package()
        self.assertEqual(r.returncode, 0, r.stderr)
        self.assertEqual(sorted(os.listdir(os.path.join(self.app, 'Contents', 'Resources', 'licenses'))),
                         sorted([*pm.NEEDED_LICENCES, 'other.txt', 'SOURCE.txt']))
        self.assertEqual(r.stdout.count('left out'), 5 if linked else 4)

    def link(self, target, path):
        try:
            os.symlink(target, path)
        except OSError:           # (Windows, without extra rights)
            return False
        return True

    def test_a_library_that_is_a_link_to_something_else(self):
        library = os.path.join(self.build, pm.LIBRARIES[0])
        os.rename(library, library + '.real')
        if not self.link(pm.LIBRARIES[0] + '.real', library):
            self.skipTest('no links here without extra rights')
        self.assertEqual(self.package().returncode, 0)               # (in the same folder: usual for libraries)
        os.remove(library)
        self.write('elsewhere/secret.txt', 'private')
        self.link(os.path.join('elsewhere', 'secret.txt'), library)
        r = self.package()
        self.assertNotEqual(r.returncode, 0)
        self.assertIn('leads out', r.stderr)

    def test_an_app_that_is_a_link(self):
        os.makedirs(os.path.dirname(self.app))
        if not self.link(self.build, self.app):
            self.skipTest('no links here without extra rights')
        r = self.package()
        self.assertIn('is a link', r.stderr)
        self.assertNotIn('Traceback', r.stderr)
        self.assertTrue(os.path.isfile(os.path.join(self.build, 'RecompArch')))

    def test_what_is_the_players(self):
        self.assertEqual(self.package().returncode, 0)
        for rel in ('games/a.txt', 'Contents/games/a.txt', 'Contents/Resources/Games/a.txt', 'Contents/Resources/Keys/a.txt',
                    'Contents/Frameworks/games/a.txt', 'Contents/Resources/data/games/a.txt', 'Contents/Resources/wii_common.key',
                    'Contents/Resources/licenses/prod.keys', 'Contents/Resources/a/game.ISO', 'Contents/Resources/a.rvz',
                    'Contents/Resources/a.wbfs', 'Contents/Resources/save.gci', 'Contents/Resources/brawl.dylib',
                    'Contents/Frameworks/other.dylib', 'Contents/Resources/config.ini', 'Contents/Resources/controllers/Wiimote1.ini', 'Contents/Resources/update_state.json',
                    'Contents/Resources/.DS_Store', 'Contents/MacOS/libSDL3.0.dylib',
                    *(f'Contents/Resources/game{e}' for e in ('.nes', '.sfc', '.md', '.sms', '.gg', '.sg', '.ws', '.vb', '.pce', '.chd', '.cue', '.gdi', '.pkg', '.vpk', '.wud', '.3dsx', '.rap', '.z64', '.n64', '.v64', '.ndd'))):
            with self.subTest(rel):
                path = os.path.join(self.app, *rel.split('/'))
                made = os.path.dirname(path)
                while not os.path.isdir(os.path.dirname(made)):
                    made = os.path.dirname(made)
                new = not os.path.isdir(made)
                os.makedirs(os.path.dirname(path), exist_ok=True)
                with open(path, 'w'):
                    pass
                with self.assertRaises(SystemExit):
                    pm.check(self.app)
                shutil.rmtree(made) if new else os.remove(path)
                pm.check(self.app)
        # the kit's own
        for folder in ('python/lib', 'tools/llvm/lib'):
            path = os.path.join(self.app, 'Contents', 'Resources', *folder.split('/'))
            os.makedirs(path)
            for name in ('libkit.dylib', 'mypy.ini', 'LICENSE.md'):
                with open(os.path.join(path, name), 'w'):
                    pass
        pm.check(self.app)

    def test_what_the_kit_brings_is_allowed(self):
        """No file of the project that goes into the kit has a name check() refuses."""
        import stage_build_kit
        for rel in stage_build_kit.kit_files():
            *folders, name = rel.lower().split('/')
            self.assertFalse(pm.PLAYERS_FOLDERS & set(folders) or name in pm.PLAYERS_FILES or (name.endswith(pm.PLAYERS_ENDINGS) and rel.split('/')[-1] not in pm.TEXTS), rel)

    def test_a_link_out_of_the_app(self):
        self.assertEqual(self.package().returncode, 0)
        link = os.path.join(self.app, 'Contents', 'Resources', 'link')
        try:
            os.symlink(self.build, link)
        except OSError:
            self.skipTest('no links here without extra rights')
        with self.assertRaises(SystemExit):
            pm.check(self.app)
        os.remove(link)
        for target in (os.path.join(self.app, 'Contents', 'Resources', 'licenses'), 'not there'):   # (a whole path; nothing there)
            os.symlink(target, link)
            with self.assertRaises(SystemExit):
                pm.check(self.app)
            os.remove(link)
        os.symlink('licenses', link)   # (inside: the kit's Python has such ones)
        pm.check(self.app)

    def test_versions(self):
        for given, wanted in (('v0.1.55', '0.1.55'), ('v0.1.55-12-g1a2b3c4', '0.1.55'), ('0.2', '0.2'), ('dev', '0.0.0'),
                              ('8d85c220', '0.0.0'), ('1307322b', '0.0.0'), ('v1.2.3.4', '1.2.3')):
            self.assertEqual(pm.number(given), wanted, given)

    def test_icon(self):
        icons = os.path.join(pm.REPO, 'data', 'icons')
        data = pm.make_icns([os.path.join(icons, 'recomparch.png'), os.path.join(icons, 'recomparch_1024.png')])
        self.assertEqual(data[:4], b'icns')
        self.assertEqual(struct.unpack('>I', data[4:8])[0], len(data))
        at, kinds = 8, []
        while at < len(data):
            kinds.append(data[at:at + 4])
            self.assertEqual(data[at + 8:at + 16], b'\x89PNG\r\n\x1a\n')
            at += struct.unpack('>I', data[at + 4:at + 8])[0]
        self.assertEqual((at, kinds), (len(data), [b'ic09', b'ic10']))


if __name__ == '__main__':
    unittest.main()
