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

    def opened(self):
        return subprocess.run([self.program, self.stick, 'start'], capture_output=True, text=True).stdout.strip()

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
        for name in ('../evil', 'PSP/SAVEDATA/../../evil', '/evil', 'C:/evil', 'PSP/SAVEDATA/../evil', 'PSP/SAVEDATA/evil/..', 'PSP/SAVEDATA/A/evil?', 'PSP/SAVEDATA/A/evil\udc82\udca0', 'PSP/SAVEDATA/A/evil\udced\udca0\udc80', 'PSP/GAME/X/evil', 'PSP/SAVEDATA/A/B/evil', 'PSP/SAVEDATA/A\\..\\evil', 'PSP/SAVEDATA/A/'):
            self.leave(f'RecompArch PSP save 1\n4 {fnv:016x} {name}\nend\n'.encode(errors='surrogateescape'), [('0', b'evil')])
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

    def test_not_saved_is_not_saved(self):
        """The list or the first file can't be put in its place: the game hears "failed", and that stays so."""
        self.run_it('write', 1)
        for n in (9, 10):
            self.assertEqual(self.run_it('write', 2, 'fail', n)[0], 'refused')
            self.assertEqual(self.run_it('start'), ['ready'])
            self.assertEqual(self.value(), 1, n)

    def test_the_next_save_after_one_that_waits(self):
        """The second of three files couldn't be put in its place. The next save, to another folder, first ends that one."""
        self.run_it('write', 1)
        self.assertEqual(self.run_it('write', 2, 'again', 11)[0], 'refused')
        self.assertEqual(self.value(), 2)
        self.save = self.save.replace('SLOT', 'MORE')
        self.assertEqual(self.value(), 9)

    def test_somebody_takes_the_waiting_files_away(self):
        """Then this save has failed, or it was there already: never "saved" with a mix."""
        steps = int(self.run_it('write', 1)[1])
        refused = 0
        for n in range(1, steps + 1):
            shutil.rmtree(os.path.join(self.stick, 'PSP'))
            self.run_it('write', 1)
            if self.run_it('write', 2, 'lose', n)[0] == 'saved':
                self.assertEqual(self.value(), 2, n)
            else:
                refused += 1
        self.assertGreater(refused, 8)

    def test_one_program_at_a_time(self):
        """A second one is told so and touches nothing; when the first is gone, however it ended, the stick is free."""
        self.run_it('write', 1)
        for end in (lambda p: p.communicate(), lambda p: (p.kill(), p.communicate())):
            first = subprocess.Popen([self.program, self.stick, 'hold'], stdin=subprocess.PIPE, stdout=subprocess.PIPE, text=True)
            try:
                self.assertEqual(first.stdout.readline(), 'ready\n')
                os.makedirs(self.waiting)
                with open(os.path.join(self.waiting, '0'), 'wb') as f:      # (the first is writing a save)
                    f.write(b'half')
                self.assertEqual(self.opened(), 'in use')
                self.assertEqual(os.listdir(self.waiting), ['0'])
                self.assertEqual(self.run_it('write', 2)[0], 'refused')
                self.assertEqual(os.listdir(self.waiting), ['0'])
                self.assertEqual(self.value(), 1)
            finally:
                end(first)
            self.assertEqual(self.opened(), 'ready')
            self.assertFalse(os.path.exists(self.waiting))
        self.assertEqual(self.run_it('reopen'), ['ready', 'ready'])

    def test_names(self):
        """What some PC can't write is refused on every one, before anything is written, and the next start works."""
        self.assertEqual(self.run_it('name', 'A.BIN', '%E3%82%BB.BIN', '%F0%9F%98%80'), ['saved'])
        self.assertEqual(sorted(os.listdir(self.save)), ['A.BIN', '\u30bb.BIN', '\U0001f600'])
        for bad in ('%82%A0.BIN', 'A%FF', '%C0%AF', '%E0%80%AF', '%ED%A0%80', '%F4%90%80%80', '%E3%82', 'A?', 'A*', 'A<B', 'A>', 'A|B', '%22A%22', '..',
                    'NUL', 'con', 'AUX.BIN', 'Com1', 'LPT9.TXT', 'NUL%20.BIN', 'COM%C2%B9', 'N' * 260):
            self.assertEqual(self.run_it('name', 'B.BIN', bad), ['refused'], bad)
            self.assertFalse(os.path.exists(self.waiting), bad)
            self.assertEqual(self.run_it('start'), ['ready'])
            self.assertEqual(len(os.listdir(self.save)), 3, bad)
        for good in ('CONSOLE.BIN', 'NULL', 'COM10', 'AUXDATA'):      # (only the exact device names are kept by Windows)
            self.assertEqual(self.run_it('name', good), ['saved'], good)

    def first_byte(self, name):
        path = os.path.join(self.save, name)
        if os.path.isdir(path):
            return 'folder'
        with open(path, 'rb') as f:
            return f.read(1)[0]

    def make_a_folder_of(self, name):
        path = os.path.join(self.save, name)
        os.remove(path)
        os.makedirs(os.path.join(path, 'inside'))

    def test_a_file_that_cannot_be_replaced(self):
        """A folder where DATA.BIN belongs: refused before the list counts, so nothing of the old save changes and the
        next start is free (before: PARAM.SFO new, the rest old, and every start said "waiting")."""
        self.run_it('write', 1)
        self.make_a_folder_of('DATA.BIN')
        self.assertEqual(self.run_it('write', 2)[0], 'refused')
        self.assertEqual([self.first_byte(n) for n in SIZES], [1, 'folder', 1])
        self.assertFalse(os.path.exists(self.waiting))
        self.assertEqual(self.run_it('start'), ['ready'])
        self.assertEqual(self.run_it('name', 'X.BIN'), ['saved'])      # (and later saves work)

    def test_a_read_only_file(self):
        """A save copied from a disc or a backup can be read-only (Windows): the PSP knows no such mark, it is replaced."""
        import stat
        self.run_it('write', 1)
        os.chmod(os.path.join(self.save, 'DATA.BIN'), stat.S_IREAD)
        self.assertEqual(self.run_it('write', 2)[0], 'saved')
        self.assertEqual(self.value(), 2)
        self.assertFalse(os.path.exists(self.waiting))

    @unittest.skipIf(os.name == 'nt' or not hasattr(os, 'geteuid') or os.geteuid() == 0, 'needs a folder that this user can\'t write to')
    def test_a_save_folder_that_cannot_be_written(self):
        self.run_it('write', 1)
        os.chmod(self.save, 0o555)
        try:
            self.assertEqual(self.run_it('write', 2)[0], 'refused')
            self.assertEqual(self.run_it('start'), ['ready'])
        finally:
            os.chmod(self.save, 0o755)
        self.assertEqual(self.value(), 1)

    def test_a_save_that_can_never_be_finished(self):
        """Left by a crash (or an older build) after PARAM.SFO was replaced, and DATA.BIN became a folder since: the first
        start says "waiting", the second puts the waiting files aside, whole, and the stick is free again for good."""
        self.run_it('write', 1)
        self.run_it('write', 2, 'die', 11, code=9)          # (step 11: DATA.BIN, the second file, is put in its place)
        self.make_a_folder_of('DATA.BIN')
        self.assertEqual(self.run_it('start'), ['waiting'])
        self.assertEqual(self.run_it('start'), ['aside'])
        self.assertFalse(os.path.exists(self.waiting))
        aside = os.path.join(self.stick, 'PSP', 'SYSTEM', 'RECOMPARCH_UNFINISHED', '1')
        self.assertEqual(sorted(os.listdir(aside)), ['1', '2', 'list', 'tried'])
        self.assertEqual(os.path.getsize(os.path.join(aside, '1')), SIZES['DATA.BIN'])
        self.assertEqual([self.first_byte(n) for n in SIZES], [2, 'folder', 1])
        self.assertEqual(self.run_it('start'), ['ready'])
        self.assertEqual(self.run_it('name', 'X.BIN'), ['saved'])

    def test_how_many_files(self):
        self.assertEqual(self.run_it('many', 65), ['refused'])
        self.assertFalse(os.path.exists(self.save))
        self.assertEqual(self.run_it('many', 64), ['saved'])
        self.assertEqual(len(os.listdir(self.save)), 64)

    def test_a_file_the_game_writes_itself(self):
        """The console isn't switched off while one is being written: psp_base_stop asks this."""
        for letters, answers in (('...', '000'), ('ow.wc', '11111'), ('oc' + '.' * 8, '11' + '1' * 5 + '000'),        # (a moment more: the next may follow)
                                 ('o' + '.' * 32, '1' + '1' * 29 + '000'),       # (a log that is open all the time)
                                 ('oOc' + '.' * 10 + 'C', '1' * 14), ('w.c', '000')):    # (one of two; a file that was only read)
            self.assertEqual(self.run_it('writes', letters), [answers], letters)

    def test_a_list_of_files_that_is_too_short(self):
        """PARAM.SFO's list goes into a buffer of a fixed size: never past its end, and nothing old behind it."""
        for have in (0, 1, 10, 99, 100, 101, 300):
            took = min(have, 100)
            self.assertEqual(self.run_it('padded', have), ['1' * took + '0' * (100 - took) + '7777'])
        sys.path.insert(0, os.path.join(os.path.dirname(HERE), 'psp'))
        import ppsspp_cuts
        self.assertTrue([1 for name, first, last, instead in ppsspp_cuts.CUTS if name == 'Core/Dialog/SavedataParam.cpp' and 'memset(updatedList' in last
                         and 'copy_padded(updatedList, FILE_LIST_TOTAL_SIZE, tmpDataOrig, tmpDataSize)' in instead])

    @unittest.skipIf(os.name == 'nt' or not hasattr(os, 'geteuid') or os.geteuid() == 0, 'needs a folder that this user can\'t write to')
    def test_a_stick_that_cannot_be_written(self):
        inside = os.path.join(self.stick, 'PSP')
        os.makedirs(os.path.join(inside, 'SAVEDATA'))
        os.chmod(inside, 0o555)
        try:
            self.assertEqual(self.run_it('make'), ['no'])
        finally:
            os.chmod(inside, 0o755)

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
