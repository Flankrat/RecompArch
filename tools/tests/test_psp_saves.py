# SPDX-License-Identifier: GPL-3.0-or-later
"""PSP saves are written whole or not at all (families/psp/save_files.cpp). The program is ended, and the disk
made to fail, at every single step of writing a save of three files; after the next start the stick must hold
the old save or the new one, all three files of it. Needs a C++ compiler, no PPSSPP."""
import os
import shutil
import subprocess
import sys
import tempfile
import unittest

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
from test_psp_vfpu import CXX       # noqa: E402

FAMILY = os.path.join(os.path.dirname(os.path.dirname(HERE)), 'families', 'psp')
SIZES = {'PARAM.SFO': 5000, 'DATA.BIN': 60001, 'ICON0.PNG': 5000}


@unittest.skipUnless(CXX, 'no C++ compiler')
class Saves(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.work = tempfile.mkdtemp(prefix='psp_saves_')
        cls.program = os.path.join(cls.work, 'save_run.exe' if os.name == 'nt' else 'save_run')
        subprocess.run([*CXX, '-std=c++20', '-O1', '-I' + FAMILY, os.path.join(HERE, 'psp', 'save_run.cpp'), '-o', cls.program]
                       + ([] if os.name == 'nt' else ['-pthread']), check=True)

    @classmethod
    def tearDownClass(cls):
        shutil.rmtree(cls.work, ignore_errors=True)

    def setUp(self):
        self.stick = tempfile.mkdtemp(dir=self.work)
        self.save = os.path.join(self.stick, 'PSP', 'SAVEDATA', 'TEST00001SLOT')
        self.waiting = os.path.join(self.stick, 'PSP', 'SYSTEM', 'RECOMPARCH_SAVING')

    def run_it(self, *args, code=0):
        r = subprocess.run([self.program, self.stick, *map(str, args)], capture_output=True, text=True)
        self.assertEqual(r.returncode, code, r.stderr)
        return r.stdout.split()

    def value(self):
        """The one number all bytes of all three files are; None without a save."""
        if not os.path.isdir(self.save):
            return None
        found = set()
        self.assertEqual(sorted(os.listdir(self.save)), sorted(SIZES))
        for name, size in SIZES.items():
            with open(os.path.join(self.save, name), 'rb') as f:
                data = f.read()
            self.assertEqual(len(data), size, name)
            found |= set(data)
        self.assertEqual(len(found), 1, 'a mix of two saves')
        return found.pop()

    def test_over_an_old_one(self):
        for number in (7, 8):
            self.assertEqual(self.run_it('write', number)[0], 'saved')
            self.assertEqual(self.value(), number)
        self.assertFalse(os.path.exists(self.waiting))

    def every_step(self, how, first):
        steps = int(self.run_it('write', 1)[1])
        self.assertGreater(steps, 10)
        seen = set()
        for n in range(1, steps + 1):
            shutil.rmtree(os.path.join(self.stick, 'PSP'))
            if first:
                self.run_it('write', 1)
            said = self.run_it('write', 2, how, n, code=9 if how == 'die' else 0)
            with self.subTest(how=how, step=n, first=first):
                if how == 'fail' and said[0] == 'saved':
                    self.assertEqual(self.value(), 2)
                self.assertEqual(self.run_it('start'), ['ready'])
                self.assertIn(self.value(), (1, 2) if first else (None, 2))
                self.assertFalse(os.path.exists(self.waiting))
                self.assertEqual(self.run_it('write', 3)[0], 'saved')       # and it goes on
                self.assertEqual(self.value(), 3)
            self.run_it('start')
            seen.add(n)
        self.assertEqual(len(seen), steps)

    def test_ended_at_every_step(self):
        self.every_step('die', True)

    def test_ended_at_every_step_of_the_first_save(self):
        self.every_step('die', False)

    def test_disk_fails_at_every_step(self):
        self.every_step('fail', True)

    def test_full_disk_keeps_the_old_save(self):
        """While the new files are written nothing of the old save changes, and the game is told."""
        self.run_it('write', 1)
        for n in range(1, 9):       # (three files and the list, in two pieces each)
            self.assertEqual(self.run_it('write', 2, 'fail', n)[0], 'refused')
            self.assertEqual(self.value(), 1)
            self.assertFalse(os.path.exists(self.waiting))

    def leave(self, text, files=()):
        os.makedirs(self.waiting)
        with open(os.path.join(self.waiting, 'list'), 'wb') as f:
            f.write(text)
        for name, data in files:
            with open(os.path.join(self.waiting, name), 'wb') as f:
                f.write(data)

    def test_a_list_that_is_not_ours(self):
        """The list is a file like any other: it can't put anything outside the saves, and damaged ones go."""
        self.run_it('write', 1)
        fnv = 0xCBF29CE484222325
        for byte in b'evil':
            fnv = ((fnv ^ byte) * 0x100000001B3) & 0xFFFFFFFFFFFFFFFF
        for name in ('../evil', 'PSP/SAVEDATA/../../evil', '/evil', 'C:/evil', 'PSP/GAME/X/evil', 'PSP/SAVEDATA/A/B/evil', 'PSP/SAVEDATA/A\\..\\evil', 'PSP/SAVEDATA/A/'):
            self.leave(f'RecompArch PSP save 1\n4 {fnv:016x} {name}\nend\n'.encode(), [('0', b'evil')])
            self.assertEqual(self.run_it('start'), ['ready'])
            self.assertEqual([f for _p, _d, names in os.walk(self.work) for f in names if 'evil' in f], [], name)
            self.assertEqual(self.value(), 1)
        for text in (b'', b'end\n', b'RecompArch PSP save 1\n', b'RecompArch PSP save 1\nend\n', b'RecompArch PSP save 1\n4 zz a\nend\n', bytes(range(256)) * 400):
            self.leave(text, [('0', b'evil')])
            self.assertEqual(self.run_it('start'), ['ready'])
            self.assertFalse(os.path.exists(self.waiting))
            self.assertEqual(self.value(), 1)

    def test_a_waiting_file_that_changed(self):
        self.run_it('write', 1)
        self.leave(b'RecompArch PSP save 1\n4 0000000000000001 PSP/SAVEDATA/TEST00001SLOT/DATA.BIN\nend\n', [('0', b'evil')])
        self.assertEqual(self.run_it('start'), ['ready'])
        self.assertEqual(self.value(), 1)

    def test_the_stick_itself(self):
        """New, there already, named from the current folder; a file in its place, no name."""
        def make(name):
            return subprocess.run([self.program, name, 'make'], capture_output=True, text=True, cwd=self.stick).stdout.strip()
        for _ in range(2):
            self.assertTrue(os.path.samefile(make('new'), os.path.join(self.stick, 'new')))
            self.assertEqual(os.listdir(os.path.join(self.stick, 'new', 'PSP')), ['SAVEDATA'])
        with open(os.path.join(self.stick, 'file'), 'w') as f:
            f.write('x')
        self.assertEqual(make('file'), 'no')
        self.assertEqual(make(os.path.join('file', 'inside')), 'no')
        self.assertEqual(make(''), 'no')

    @unittest.skipIf(os.name == 'nt', 'Windows takes small and capital letters for the same')
    def test_small_letters(self):
        os.makedirs(os.path.join(self.stick, 'PSP', 'SAVEDATA', 'test00001slot'))
        old = os.path.join(self.stick, 'PSP', 'SAVEDATA', 'test00001slot', 'data.bin')
        with open(old, 'wb') as f:
            f.write(b'old')
        self.assertEqual(self.run_it('write', 5)[0], 'saved')
        self.assertEqual(os.path.getsize(old), SIZES['DATA.BIN'])


if __name__ == '__main__':
    unittest.main()
