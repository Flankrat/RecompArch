# SPDX-License-Identifier: GPL-3.0-or-later
"""Files that a PSP game writes by itself (families/psp/open_files.cpp): the old one stays until the new one is closed, whatever ends the
game before; and the game sees the file where it should be. Needs a C++ compiler, no PPSSPP (test_psp_console.py has the console)."""
import os
import shutil
import subprocess
import tempfile
import unittest

from test_psp_saves import CXX, FAMILY, HERE


@unittest.skipUnless(CXX, 'no C++ compiler')
class OpenFiles(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.work = tempfile.mkdtemp(prefix='psp_open_')
        cls.addClassCleanup(shutil.rmtree, cls.work, ignore_errors=True)
        cls.program = os.path.join(cls.work, 'open_run.exe')
        subprocess.run([*CXX, '-std=c++20', '-O1', '-w', '-I' + FAMILY, os.path.join(HERE, 'psp', 'open_run.cpp'), '-o', cls.program]
                       + ([] if os.name == 'nt' else ['-pthread']), check=True)

    def setUp(self):
        self.stick = tempfile.mkdtemp(dir=self.work)

    def put(self, name, text):
        with open(os.path.join(self.stick, name), 'w') as f:
            f.write(text)

    def on_disk(self):
        out = {}
        for name in os.listdir(self.stick):
            if os.path.isfile(os.path.join(self.stick, name)):
                with open(os.path.join(self.stick, name)) as f:
                    out[name] = f.read()
        return out

    def run_it(self, *steps, code=0):
        r = subprocess.run([self.program, self.stick, *steps], capture_output=True, text=True)
        self.assertEqual(r.returncode, code, r.stderr)
        return [line.strip() for line in r.stdout.splitlines()]

    def test_the_new_one_counts_when_it_is_closed(self):
        self.put('a', 'old and long')
        self.run_it('open:1:a:wct', 'write:1:new', 'close:1')
        self.assertEqual(self.on_disk(), {'a': 'new'})

    def test_killed_at_every_step(self):
        steps = ['open:1:a:wct', 'write:1:ne', 'write:1:w', 'tick:100', 'close:1']
        for n in range(len(steps) + 1):
            for old in ('old', None):
                with self.subTest(n=n, old=old):
                    self.setUp()
                    if old:
                        self.put('a', old)
                    self.run_it(*steps[:n], 'die', code=9)
                    found = self.on_disk()
                    self.assertEqual(found.get('a'), 'new' if n == len(steps) else old)
                    self.run_it()               # (the next start clears up)
                    self.assertEqual(self.on_disk(), {'a': found['a']} if 'a' in found else {})

    def test_the_program_sees_it_in_its_place(self):
        self.put('SAVE', 'old')
        self.put('b', '12345')
        self.assertEqual(self.run_it('open:1:SAVE:wct', 'write:1:newer', 'read:save', 'list', 'open:2:c:wc', 'write:2:x', 'list', 'busy:save', 'busy:b', 'close:1', 'busy:save', 'list'),
                         ['1', 'newer', 'SAVE=5 b=5', '2', 'SAVE=5 b=5 c=1', '1', '0', '0', 'SAVE=5 b=5 c=1'])

    def test_the_old_contents_come_along(self):
        # (PPSSPP cuts a file when it is closed: until then its program could read what was there)
        self.put('a', 'abcdef')
        self.assertEqual(self.run_it('open:1:a:wct', 'read:a', 'write:1:XY', 'read:a', 'close:1', 'read:a'), ['1', 'abcdef', 'XYcdef', 'XY'])

    def test_open_twice(self):
        self.put('a', 'old')
        self.run_it('open:1:a:wct', 'write:1:new', 'open:2:A:w', 'close:1', 'die', code=9)
        self.assertEqual(self.on_disk()['a'], 'old')
        self.assertEqual(self.run_it('open:1:a:wct', 'write:1:new', 'open:2:A:', 'close:1', 'close:2', 'list'), ['1', '2', 'a=3'])

    def test_only_new_contents_lie_beside(self):
        self.put('a', 'old')
        os.mkdir(os.path.join(self.stick, 'folder'))
        # changed in place, only read, there already, not there, a folder, a folder that isn't there, somebody reads it
        self.assertEqual(self.run_it('open:1:a:w', 'write:1:O', 'open:3:a:wct', 'die', code=9), ['1', '3'])
        self.assertEqual(self.on_disk(), {'a': 'Old'})
        self.assertEqual(self.run_it('open:1:a:wcx', 'open:1:none:wt', 'open:1:nowhere/x:wct'), ['no', 'no', 'no'])
        self.assertEqual(self.on_disk(), {'a': 'Old'})

    def test_stopped(self):
        for steps, want in ((['write:1:new', 'stop'], 'old'), (['write:1:new', 'tick:40', 'stop'], 'new'), (['write:1:new', 'ended'], 'new'),
                            (['tick:40', 'stop'], 'old'), (['write:1:new', 'close:1', 'stop'], 'new')):
            with self.subTest(steps=steps):
                self.put('a', 'old')
                self.run_it('open:1:a:wct', *steps, *([] if 'close:1' in steps else ['close:1']))
                self.assertEqual(self.on_disk(), {'a': want})

    def test_a_full_disk_keeps_the_old_one(self):
        self.put('a', 'old')
        self.run_it('open:1:a:wct', 'write:1:n', 'short:1', 'close:1')
        self.assertEqual(self.on_disk(), {'a': 'old'})

    def test_whether_one_is_being_written(self):
        # the console isn't switched off meanwhile: psp_base_stop asks this
        for steps, want in ((['open:1:a:wct', 'writing', 'tick:29', 'writing', 'tick:1', 'writing', 'write:1:x', 'writing'], '1101'),     # (a log that is open all the time)
                            (['open:1:a:wct', 'write:1:x', 'close:1', 'writing', 'tick:5', 'writing', 'tick:1', 'writing'], '110'),        # (the next file may follow)
                            (['open:1:b:', 'writing', 'close:1', 'writing'], '00'), (['writing'], '0')):
            self.put('b', 'x')
            self.assertEqual(''.join(x for x in self.run_it(*(s if s != 'writing' else 'writing' for s in steps)) if x in ('0', '1'))[1 if steps[0].startswith('open') else 0:], want, steps)

    def test_one_that_could_not_take_its_place(self):
        self.put('a', 'old')
        self.put('a.recomparch-whole', 'new')
        self.assertEqual(self.run_it('list'), ['a=3'])
        self.assertEqual(self.on_disk(), {'a': 'new'})


if __name__ == '__main__':
    unittest.main()
