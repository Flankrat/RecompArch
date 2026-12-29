# SPDX-License-Identifier: GPL-3.0-or-later
"""Files that a PSP game writes by itself (families/psp/open_files.cpp): the old one stays until the new one is closed, whatever ends the
game before and however it saves; and the game sees the file where it should be. Needs a C++ compiler, no PPSSPP (test_psp_console.py has
the console)."""
import os
import shutil
import subprocess
import sys
import tempfile
import time
import unittest

from test_psp_saves import CXX, FAMILY, HERE

sys.path.insert(0, os.path.join(HERE, '..', 'psp'))
import fetch_ppsspp as fetch        # noqa: E402
import ppsspp_cuts as cuts          # noqa: E402


@unittest.skipUnless(CXX, 'no C++ compiler')
class OpenFiles(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.work = tempfile.mkdtemp(prefix='psp_open_')
        cls.addClassCleanup(shutil.rmtree, cls.work, ignore_errors=True)
        cls.program = os.path.join(cls.work, 'open_run.exe')
        subprocess.run([*CXX, '-std=c++20', '-O1', '-w', '-I' + FAMILY, '-I' + os.path.join(FAMILY, '..', '..', 'runtime'), os.path.join(HERE, 'psp', 'open_run.cpp'), '-o', cls.program]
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

    def run_it(self, *steps, code=0, held=''):
        r = subprocess.run([self.program, self.stick, *steps], capture_output=True, text=True, env={**os.environ, 'HELD': held}, timeout=300)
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

    # What a program does that saves again and again, in each way. When the steps are through, the save is NEW
    WAYS = {'written anew': ['open:1:a:wct', 'write:1:N', 'tick:1', 'write:1:EW', 'close:1'],
            'deleted, then written anew': ['remove:a', 'tick:2', 'open:1:a:wct', 'write:1:N', 'tick:1', 'write:1:EW', 'close:1'],
            'written beside, renamed': ['open:1:a.tmp:wct', 'write:1:N', 'tick:1', 'write:1:EW', 'close:1', 'remove:a', 'tick:2', 'rename:a.tmp:a'],
            'changed in place': ['open:1:a:w', 'write:1:N', 'tick:1', 'write:1:EW', 'close:1'],
            'changed in place, opened again and again': ['open:1:a:w', 'open:2:a:w', 'write:1:N', 'close:2', 'tick:1', 'write:1:EW', 'close:1'],
            'somebody reads it': ['open:3:a:', 'open:1:a:w', 'write:1:N', 'tick:1', 'write:1:EW', 'close:1', 'close:3'],
            'deleted, made only if there is none': ['remove:a', 'open:1:a:wcx', 'write:1:NEW', 'close:1']}

    def test_ended_at_every_step_of_every_way(self):
        for name, steps in self.WAYS.items():
            for n in range(len(steps) + 1):
                for how, code in (('die', 9), ('off', 0)):
                    with self.subTest(way=name, n=n, how=how):
                        self.setUp()
                        self.put('a', 'OLD')
                        self.run_it(*steps[:n], how, code=code)
                        found = self.on_disk()['a']
                        self.assertIn(found, ('OLD', 'NEW'))
                        if n == len(steps):
                            self.assertEqual(found, 'NEW')
                        self.run_it()               # (the next start clears up; a.tmp is the program's own)
                        self.assertEqual({k: v for k, v in self.on_disk().items() if k != 'a.tmp'}, {'a': found})

    def test_a_file_that_stays_open(self):
        # every five seconds from the last time, however often it is written to
        steps = ['write:1:one', *['tick:20', 'write:1:.'] * 14, 'tick:19']
        so_far = 'one' + 14 * '.'
        for old, begin in (('old', 'open:1:a:w'), (None, 'open:1:a:wct')):         # (changed in place, and new)
            for more, want in (([], old), (['tick:1'], so_far), (['tick:1', 'write:1:two', 'tick:299'], so_far), (['tick:1', 'write:1:two', 'tick:300'], so_far + 'two')):
                with self.subTest(old=old, more=more):
                    self.setUp()
                    if old:
                        self.put('a', old)
                    self.run_it(begin, *steps, *more, 'die', code=9)
                    self.assertEqual(self.on_disk().get('a'), want)
            # and once more when the player stops the game, right after a write
            self.setUp()
            if old:
                self.put('a', old)
            self.run_it(begin, *steps, 'tick:1', 'write:1:last', 'off')
            self.assertEqual(self.on_disk(), {'a': so_far + 'last'})
        # one that was only opened isn't changed by that
        self.put('a', 'old')
        self.run_it('open:1:a:wct', 'tick:2700', 'die', code=9)
        self.assertEqual(self.on_disk()['a'], 'old')
        # emptied, but longer in the PC's file until it is closed: only what counts for the program takes the place of its own older state
        self.run_it('open:1:b:wct', 'write:1:x', 'tick:300', 'read:b', 'write:1:y', 'close:1', 'open:1:b:wct', 'write:1:z', 'off')
        self.assertEqual(self.on_disk(), {'a': 'old', 'b': 'xy'})

    def test_begun_empty_over_an_older_one(self):
        # it may be half a save of a game that hangs: half a minute, never over a longer one, and not at Stop
        for begin in (['open:1:a:wct'], ['remove:a', 'open:1:a:wct']):
            for steps, want in ((['tick:1799', 'die'], 'old'), (['tick:1800', 'die'], 'newer'), (['tick:1800', 'write:1:X', 'off'], 'newerX'), (['tick:1000', 'off'], 'old'),
                                (['tick:1800', 'write:1:X', 'tick:300', 'die'], 'newerX')):
                with self.subTest(begin=begin, steps=steps):
                    self.setUp()
                    self.put('a', 'old')
                    self.run_it(*begin, 'write:1:newer', *steps, code=9 if steps[-1] == 'die' else 0)
                    self.assertEqual(self.on_disk()['a'], want)
            for steps, want in ((['tick:9000', 'die'], 'old, and longer'), (['tick:9000', 'off'], 'old, and longer'), (['tick:9000', 'close:1', 'off'], 'newer'), (['tick:40', 'ended'], 'newer'),
                                (['tick:9000', 'write:1: and longer still', 'tick:300', 'die'], 'newer and longer still')):
                with self.subTest(begin=begin, steps=steps):
                    self.setUp()
                    self.put('a', 'old, and longer')
                    self.run_it(*begin, 'write:1:newer', *steps, code=9 if steps[-1] == 'die' else 0)
                    self.assertEqual(self.on_disk()['a'], want)

    def test_time_runs_fast_at_stop(self):
        # (two seconds of Stop can be minutes for a small program)
        for steps in (['open:1:a:wct', 'write:1:new and longer', 'hurry:2000', 'tick:9000', 'write:1:x'], ['remove:a', 'hurry:2000', 'tick:9000'],
                      ['open:1:a:w', 'write:1:new', 'hurry:2000', 'tick:9000', 'write:1:x']):
            with self.subTest(steps=steps):
                self.setUp()
                self.put('a', 'old')
                self.run_it(*steps, 'off')
                self.assertEqual(self.on_disk(), {'a': 'old'})

    def test_deleted(self):
        self.put('a', 'old')
        self.put('B', 'x')
        self.assertEqual(self.run_it('remove:a', 'exists:a', 'exists:A', 'list', 'remove:a', 'open:1:a:', 'open:1:a:w', 'rename:a:c', 'rename:B:a', 'list'),
                         ['1', '0', '0', 'B=1', '0', 'no', 'no', '0', '1', 'a=1'])
        # for good after five seconds, or when the program ends by itself. Stopped or killed before, the old one is there again
        for steps, code, want in ((['tick:299', 'die'], 9, {'a': 'x'}), (['tick:299', 'off'], 0, {'a': 'x'}), (['tick:300', 'die'], 9, {}), (['ended'], 0, {})):
            with self.subTest(steps=steps):
                self.setUp()
                self.put('a', 'x')
                self.run_it('remove:a', *steps, code=code)
                self.assertEqual(self.on_disk(), want)
        # a new one that is only half written then doesn't take the old one along after five seconds
        self.setUp()
        self.put('a', 'old')
        self.run_it('remove:a', 'open:1:a:wct', 'write:1:n', 'short:1', 'close:1', 'tick:400', 'die', code=9)
        self.assertEqual(self.on_disk(), {'a': 'old'})

    def test_a_folder_gets_another_name(self):
        os.mkdir(os.path.join(self.stick, 'f'))
        self.put('f/a', 'x')
        self.put('f/b', 'y')
        self.assertEqual(self.run_it('remove:f/a', 'rename:f:g', 'exists:g/a', 'exists:g/b'), ['1', '1', '0', '1'])
        self.assertEqual(self.run_it('open:1:g/b:w', 'rename:g:f', 'close:1', 'rename:g:f'), ['1', '0', '1'])

    def test_the_program_sees_it_in_its_place(self):
        self.put('SAVE', 'old')
        self.put('b', '12345')
        self.assertEqual(self.run_it('open:1:SAVE:wct', 'write:1:newer', 'read:save', 'list', 'open:2:c:wc', 'write:2:x', 'list', 'remove:save', 'rename:b:c', 'close:1', 'list', 'remove:SAVE', 'list'),
                         ['1', 'newer', 'SAVE=5 b=5', '2', 'SAVE=5 b=5 c=1', '0', '0', 'SAVE=5 b=5 c=1', '1', 'b=5 c=1'])

    def test_who_reads_sees_what_is_written(self):
        self.put('a', 'abcdef')
        self.assertEqual(self.run_it('open:1:a:', 'open:2:a:w', 'write:2:XYZ', 'more:1', 'close:2', 'open:2:a:w', 'write:2:12', 'read:a', 'close:2', 'read:a'),
                         ['1', '2', 'XYZdef', '2', '12Zdef', '12Zdef'])

    def test_the_old_contents_come_along(self):
        # (PPSSPP cuts a file when it is closed: until then its program could read what was there)
        self.put('a', 'abcdef')
        self.assertEqual(self.run_it('open:1:a:wct', 'read:a', 'write:1:XY', 'read:a', 'close:1', 'read:a'), ['1', 'abcdef', 'XYcdef', 'XY'])

    def test_open_twice(self):
        self.put('a', 'old')
        self.run_it('open:1:a:wct', 'write:1:new', 'open:2:A:w', 'close:1', 'die', code=9)
        self.assertEqual(self.on_disk()['a'], 'old')
        self.assertEqual(self.run_it('open:1:a:wct', 'write:1:new', 'open:2:A:', 'close:1', 'close:2', 'list'), ['1', '2', 'a=3'])

    def test_what_cannot_be_opened(self):
        self.put('a', 'old')
        os.mkdir(os.path.join(self.stick, 'folder'))
        self.assertEqual(self.run_it('open:1:a:wcx', 'open:1:none:wt', 'open:1:nowhere/x:wct', 'open:1:none:', 'list'), ['no', 'no', 'no', 'no', 'a=3 folder=0'])
        # opened for changing, and left as it was
        self.run_it('open:1:a:w', 'close:1')
        self.assertEqual(self.on_disk(), {'a': 'old'})

    def test_all_open_files_count_when_the_program_is_asked_to_end(self):
        self.put('a', 'old')
        self.put('b', 'old')
        self.run_it('open:1:a:w', 'open:2:b:w', 'write:1:new', 'write:2:new', 'asked')
        self.assertEqual(self.on_disk(), {'a': 'new', 'b': 'new'})

    def test_ppsspp_closes_them_as_one_save(self):
        """The test above brings the bracket that PPSSPP's CloseAll gets from tools/psp/ppsspp_cuts.py: it is on that list, around
        all that is closed there. (On a made-up CloseAll: PPSSPP's own isn't here.)"""
        name, first = 'Core/FileSystems/DirectoryFileSystem.cpp', 'void DirectoryFileSystem::CloseAll() {'
        found = [c for c in cuts.CUTS if c[:2] == (name, first)]
        self.assertEqual(len(found), 1, 'the line in ppsspp_cuts.py that makes one save of what CloseAll closes')
        after = fetch.cut(f'int before;\n{first}\n\tclose_them();\n}}\n', *found[0][1:])
        self.assertRegex(after, r'^int before;\nvoid DirectoryFileSystem::CloseAll\(\) \{\n\tconst psp_files::Together \w+;.*\n\tclose_them\(\);\n\}\n$')

    def test_stopped(self):
        for steps, want in ((['write:1:new', 'off'], 'old'), (['write:1:new', 'tick:40', 'off'], 'new'), (['write:1:new', 'ended'], 'new'),
                            (['tick:40', 'off'], 'old'), (['write:1:new', 'close:1', 'off'], 'new')):
            for old in ('old', None):       # (there never was one: half a file isn't better than none)
                with self.subTest(steps=steps, old=old):
                    self.setUp()
                    if old:
                        self.put('a', old)
                    self.run_it('open:1:a:w' if old else 'open:1:a:wct', *steps)
                    self.assertEqual(self.on_disk().get('a'), want if want == 'new' else old)

    def test_a_full_disk_keeps_the_old_one(self):
        self.put('a', 'old')
        self.run_it('open:1:a:wct', 'write:1:n', 'short:1', 'close:1')
        self.assertEqual(self.on_disk(), {'a': 'old'})

    def test_whether_one_is_being_written(self):
        # the console isn't switched off meanwhile: psp_base_stop asks this
        for steps, want in ((['open:1:a:wct', 'writing', 'tick:29', 'writing', 'tick:1', 'writing', 'write:1:x', 'writing'], '1101'),     # (a log that is open all the time)
                            (['open:1:a:wct', 'write:1:x', 'close:1', 'writing', 'tick:5', 'writing', 'tick:1', 'writing'], '110'),        # (the next file may follow)
                            (['remove:b', 'writing', 'tick:29', 'writing', 'tick:1', 'writing'], '110'),                                   # (a new one may follow)
                            (['open:1:b:', 'writing', 'close:1', 'writing'], '00'), (['writing'], '0')):
            self.put('b', 'x')
            self.assertEqual(''.join(x for x in self.run_it(*steps) if x in ('0', '1'))[0 if steps[0] == 'writing' else 1:], want, steps)

    # ---- another program has the save open, so that nothing can take its place
    def test_kept_and_seen_and_put_in_place_later(self):
        self.put('a', 'old')
        out = self.run_it('held:a', 'open:1:a:wct', 'write:1:new', 'close:1', 'told', 'read:a', 'list', 'open:1:a:w', 'write:1:N', 'close:1', 'told', 'read:a', 'tick:300', 'read:a', 'held:', 'tick:300', 'list')
        self.assertEqual(out[0], '1')
        self.assertRegex(out[1], r"^warning A file couldn't be saved \(a\): .*next start")
        self.assertEqual(out[2:], ['new', 'a=3', '1', 'New', 'New', 'a=3'])
        self.assertEqual(self.on_disk(), {'a': 'New'})

    def test_kept_for_the_next_start(self):
        for end, code in (('off', 0), ('die', 9)):
            with self.subTest(end=end):
                self.put('a', 'old')
                self.run_it('held:a', 'open:1:a:wct', 'write:1:new', 'close:1', end, code=code)
                self.assertEqual(self.on_disk().pop('a'), 'old')
                out = self.run_it('told', 'read:a', held='a')               # (still held: the game uses the new one all the same)
                self.assertRegex(out[0], '^warning Another program')
                self.assertEqual(out[1:], ['new'])
                self.assertRegex(self.run_it('told')[0], '^info .*in its place now')
                self.assertEqual(self.on_disk(), {'a': 'new'})

    def test_waiting_at_stop_has_an_end(self):
        names = [f'f{n}' for n in range(8)]
        for name in names:
            self.put(name, 'old')
        steps = [s for n, name in enumerate(names) for s in (f'held:{name}', f'open:{n}:{name}:wct', f'write:{n}:new', f'close:{n}')]
        began = time.monotonic()
        self.run_it('hurry:300', *steps, 'off')
        self.assertLess(time.monotonic() - began, 1.5)          # (eight times 200 ms without it)
        self.run_it()
        self.assertEqual(self.on_disk(), {name: 'new' for name in names})

    def test_an_older_one_never_replaces_a_newer_one(self):
        # kept, then saved again without trouble; and kept, then changed by somebody else
        self.put('a', 'old')
        self.run_it('held:a', 'open:1:a:wct', 'write:1:two', 'close:1', 'held:', 'open:1:a:wct', 'write:1:three', 'close:1')
        self.assertEqual(self.on_disk(), {'a': 'three'})
        self.assertEqual(self.run_it('told', 'read:a'), ['three'])
        self.run_it('held:a', 'open:1:a:wct', 'write:1:four', 'close:1')
        self.put('a', 'by somebody else')
        out = self.run_it('told', 'read:a', 'list')
        self.assertRegex(out[0], "^warning .*wasn't used")
        self.assertEqual(out[1:], ['by somebody else', 'a=16'])
        # deleted: what was kept for it doesn't come back
        self.setUp()
        self.put('a', 'old')
        self.run_it('held:a', 'open:1:a:wct', 'write:1:two', 'close:1', 'remove:a', 'exists:a', 'tick:300', 'die', code=9)
        self.run_it()
        self.assertEqual(self.on_disk(), {})


if __name__ == '__main__':
    unittest.main()
