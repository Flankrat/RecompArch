# SPDX-License-Identifier: GPL-3.0-or-later
"""Tests for tools/mod_release.py (what the launcher's "Set up Project+" runs): Brawl's
Project+ release made from a made-up USA install and a made-up Project+ zip.

  python -m unittest discover -s tools/tests      (from the repo root)
"""
import os
import shutil
import sys
import tempfile
import unittest
import zipfile

sys.path.insert(0, os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
os.environ.setdefault('RECOMP_GAME', 'brawl')   # game_config needs a game to import
import mod_release   # noqa: E402


class ModReleaseTest(unittest.TestCase):
    def setUp(self):
        self.dir = tempfile.mkdtemp()
        self.addCleanup(shutil.rmtree, self.dir)
        # a made-up installed USA disc (only what the setup looks at)
        self.base = os.path.join(self.dir, 'game', 'RSBE01')
        self.write(os.path.join(self.base, 'sys', 'main.dol'), b'dol')
        self.write(os.path.join(self.base, 'files', 'a.pac'), b'pac')
        self.into = os.path.join(self.dir, 'game')

    def write(self, path, data):
        os.makedirs(os.path.dirname(path), exist_ok=True)
        with open(path, 'wb') as f:
            f.write(data)

    def make_zip(self, name, files):
        """A zip with these files (path: bytes), like Project+'s download (a top folder)."""
        path = os.path.join(self.dir, name)
        with zipfile.ZipFile(path, 'w') as z:
            for p, d in files.items():
                z.writestr(p, d)
        return path

    def read(self, *parts):
        with open(os.path.join(self.into, 'RSBEPP', *parts), 'rb') as f:
            return f.read()

    def test_sets_up_release(self):
        src = self.make_zip('pplus.zip', {
            'Project+ v3.1/Project+/RSBE01.GCT': b'codes',
            'Project+ v3.1/Project+/pf/x.pac': b'x',
            'Project+ v3.1/apps/launcher/boot.dol': b'app',
            'Project+ v3.1/readme.txt': b'hi',
        })
        seen = []
        msg = mod_release.set_up('RSBEPP', src, self.base, self.into, lambda d, t: seen.append((d, t)))
        self.assertIn('Project+', msg)
        # the disc's files, the SD card (the folder holding Project+/RSBE01.GCT is its root)
        self.assertEqual(self.read('sys', 'main.dol'), b'dol')
        self.assertEqual(self.read('sd', 'Project+', 'RSBE01.GCT'), b'codes')
        self.assertEqual(self.read('sd', 'apps', 'launcher', 'boot.dol'), b'app')
        self.assertEqual(self.read('recomparch_release.txt').strip(), b'RSBEPP')
        self.assertEqual(seen[-1], (4, 4))

    def test_wrong_zip_keeps_earlier_setup(self):
        good = self.make_zip('good.zip', {'Project+/RSBE01.GCT': b'v1'})
        mod_release.set_up('RSBEPP', good, self.base, self.into)
        wrong = self.make_zip('wrong.zip', {'something/else.txt': b'?'})
        with self.assertRaises(mod_release.SetupError):
            mod_release.set_up('RSBEPP', wrong, self.base, self.into)
        self.assertEqual(self.read('sd', 'Project+', 'RSBE01.GCT'), b'v1')
        self.assertFalse(os.path.exists(os.path.join(self.into, 'RSBEPP', 'sd.old')))

    def test_names_stay_on_the_card(self):
        good = self.make_zip('good.zip', {'Project+/RSBE01.GCT': b'v1'})
        mod_release.set_up('RSBEPP', good, self.base, self.into)
        for name in ('../up.txt', 'a/../../../up.txt', 'c:/up.txt', 'a/b:c'):
            with self.subTest(name):
                bad = self.make_zip('bad.zip', {'Project+/RSBE01.GCT': b'v2', name: b'x'})
                with self.assertRaises(mod_release.SetupError):
                    mod_release.set_up('RSBEPP', bad, self.base, self.into)
                self.assertEqual(self.read('sd', 'Project+', 'RSBE01.GCT'), b'v1')

    def test_total_size(self):
        src = self.make_zip('big.zip', {'Project+/RSBE01.GCT': b'v1', 'a': b'x' * 50})
        old, mod_release.MAX_SD_BYTES = mod_release.MAX_SD_BYTES, 40
        try:
            with self.assertRaises(mod_release.SetupError):
                mod_release.set_up('RSBEPP', src, self.base, self.into)
        finally:
            mod_release.MAX_SD_BYTES = old

    def test_update_keeps_previous_files(self):
        mod_release.set_up('RSBEPP', self.make_zip('v1.zip', {'Project+/RSBE01.GCT': b'v1'}), self.base, self.into)
        mod_release.set_up('RSBEPP', self.make_zip('v2.zip', {'Project+/RSBE01.GCT': b'v2'}), self.base, self.into)
        self.assertEqual(self.read('sd', 'Project+', 'RSBE01.GCT'), b'v2')
        self.assertEqual(self.read('sd.old', 'Project+', 'RSBE01.GCT'), b'v1')

    def test_no_base_install(self):
        shutil.rmtree(self.base)
        with self.assertRaises(mod_release.SetupError):
            mod_release.set_up('RSBEPP', self.make_zip('p.zip', {'Project+/RSBE01.GCT': b''}), self.base, self.into)

    def test_not_a_zip(self):
        path = os.path.join(self.dir, 'p.txt')
        self.write(path, b'text')
        with self.assertRaises(mod_release.SetupError):
            mod_release.set_up('RSBEPP', path, self.base, self.into)

    def test_status_file(self):
        status = os.path.join(self.dir, 'status')
        src = self.make_zip('p.zip', {'nothing.txt': b''})
        self.assertEqual(mod_release.main(['RSBEPP', src, '--base', self.base, '--into', self.into,
                                           '--status', status]), 1)
        with open(status) as f:
            self.assertTrue(f.read().startswith('failed '))


if __name__ == '__main__':
    unittest.main()
