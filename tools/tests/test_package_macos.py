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
        for rel in ('RecompArch', *pm.LIBRARIES, 'licenses/MoltenVK-LICENSE.txt', 'licenses/other.txt',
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
                         ['MoltenVK-LICENSE.txt', 'MoltenVK-parts.txt', 'other.txt'])
        with open(os.path.join(c, 'Info.plist'), 'rb') as f:
            info = plistlib.load(f)
        self.assertEqual(info['CFBundleShortVersionString'], '1.2.3')
        self.assertEqual(info['LSMinimumSystemVersion'], pm.oldest_macos())
        self.assertTrue(os.path.isfile(os.path.join(c, 'MacOS', info['CFBundleExecutable'])))
        self.assertTrue(os.path.isfile(os.path.join(c, 'Resources', info['CFBundleIconFile'])))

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
