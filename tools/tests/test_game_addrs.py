# SPDX-License-Identifier: GPL-2.0-or-later
"""Tests for tools/game_addrs.py with made-up releases (no game data): map_region's report of a
code row whose mapped instruction differs, and main()'s rule that a routine found by its code
(tools/code_patterns.py) at an address a listed name already has gets 0 in that release.

  python -m unittest discover -s tools/tests      (from the repo root)
"""
import contextlib
import io
import os
import shutil
import sys
import tempfile
import unittest
from unittest import mock

sys.path.insert(0, os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
os.environ.setdefault('RECOMP_GAME', 'brawl')   # game_config needs a game to import
import game_addrs   # noqa: E402

MFLR = 0x7C0802A6
BLR = 0x4E800020


class FakeDol:
    def __init__(self, words):
        self.words = words   # {address: word}

    def read32(self, addr):
        return self.words.get(addr)


class FakeMap:
    """What map_region uses of a RegionMap: map_code/map_func/map_data, exact, a and b."""

    def __init__(self, a_words, b_words, code=None, funcs=None, exact=(), data=None):
        self.a, self.b = FakeDol(a_words), FakeDol(b_words)
        self.code, self.funcs, self.exact, self.data = code or {}, funcs or {}, set(exact), data or {}

    def map_code(self, addr):
        return self.code.get(addr)

    def map_func(self, addr):
        return self.funcs.get(addr)

    def map_data(self, addr):
        return self.data.get(addr)


class MapRegionTest(unittest.TestCase):
    def test_code_row_with_another_instruction_is_reported(self):
        m = FakeMap({0x80010000: MFLR}, {0x80020000: BLR}, code={0x80010000: 0x80020000})
        out, errors = game_addrs.map_region(m, [('HookSite', 'code', 0x80010000, '')])
        self.assertEqual(out, {'HookSite': 0x80020000})
        self.assertEqual(len(errors), 1)
        self.assertTrue(errors[0].startswith('HookSite:'), errors[0])
        self.assertIn('80010000', errors[0])

    def test_code_row_with_the_same_masked_instruction_passes(self):
        # addi r3, r4, imm: the immediate is masked, so another low half is the same instruction
        m = FakeMap({0x80010000: 0x38641234}, {0x80020000: 0x38645678}, code={0x80010000: 0x80020000})
        out, errors = game_addrs.map_region(m, [('HookSite', 'code', 0x80010000, '')])
        self.assertEqual((out, errors), ({'HookSite': 0x80020000}, []))

    def test_code_row_without_counterpart(self):
        m = FakeMap({0x80010000: MFLR}, {})
        out, errors = game_addrs.map_region(m, [('HookSite', 'code', 0x80010000, '')])
        self.assertEqual(out, {'HookSite': None})
        self.assertTrue(errors[0].startswith('HookSite:'))

    def test_function_and_data_rows(self):
        m = FakeMap({}, {}, funcs={0x80010000: 0x80020000, 0x80011000: 0x80021000}, exact={0x80010000},
                    data={0x80400000: 0x80400040})
        rows = [('Same', 'func', 0x80010000, ''), ('Changed', 'func', 0x80011000, ''),
                ('Gone', 'func', 0x80012000, ''), ('Table', 'data', 0x80400000, ''),
                ('Nowhere', 'data', 0x80500000, '')]
        out, errors = game_addrs.map_region(m, rows)
        self.assertEqual(out, {'Same': 0x80020000, 'Changed': 0x80021000, 'Gone': None,
                               'Table': 0x80400040, 'Nowhere': None})
        self.assertEqual([e.split(':')[0] for e in errors], ['Changed', 'Gone', 'Nowhere'])
        self.assertIn('80011000', errors[0])
        self.assertIn('80021000', errors[0])


class FakeRelease:
    def __init__(self, game_id, here):
        self.game_id = game_id
        self.here = here

    def data_dir(self):
        return '/somewhere' if self.here else None

    def out(self, *name):
        return os.path.join('/nowhere', self.game_id, *name)


class PatternRowTest(unittest.TestCase):
    """main() step 3: a routine found by its code at an address a listed name already has in
    that release gets 0 there."""

    def setUp(self):
        self.dir = tempfile.mkdtemp()
        self.addCleanup(shutil.rmtree, self.dir)
        self.out = os.path.join(self.dir, 'game_addrs.inc')

    def run_main(self, rows, prev, found):
        ref, other = FakeRelease('RXXE01', True), FakeRelease('RXXP01', False)   # other: inputs not here
        with mock.patch.multiple(game_addrs, OUT=self.out, REGIONS=[ref, other], REFERENCE=ref,
                                 read_list=lambda: list(rows), read_previous=lambda: prev,
                                 pattern_column=lambda r: found[r.game_id]), \
                mock.patch.object(sys, 'argv', ['game_addrs.py']), \
                contextlib.redirect_stdout(io.StringIO()):
            game_addrs.main()
            return {name: cols for name, _, cols in game_addrs.load_inc()}

    def test_found_at_a_listed_address_is_zero(self):
        rows = [('OSReport', 'func', 0x80001000, ''), ('Frame', 'data', 0x80400000, '')]
        prev = {'OSReport': [0x80001000, 0x80005000], 'Frame': [0x80400000, 0x80400040]}
        found = {'RXXE01': {'OSReport': 0x80001000, 'Copy': 0x80001000, 'Fill': 0x80002000},
                 'RXXP01': {'Copy': 0x80005000, 'Fill': 0x80006000}}
        inc = self.run_main(rows, prev, found)
        self.assertEqual(inc['OSReport'], {'RXXE01': 0x80001000, 'RXXP01': 0x80005000})
        # Copy is where OSReport is, in both releases: 0 in each
        self.assertEqual(inc['Copy'], {'RXXE01': 0, 'RXXP01': 0})
        self.assertEqual(inc['Fill'], {'RXXE01': 0x80002000, 'RXXP01': 0x80006000})

    def test_only_the_release_where_it_collides(self):
        rows = [('OSReport', 'func', 0x80001000, '')]
        prev = {'OSReport': [0x80001000, 0x80005000]}
        found = {'RXXE01': {'Copy': 0x80003000}, 'RXXP01': {'Copy': 0x80005000}}
        inc = self.run_main(rows, prev, found)
        self.assertEqual(inc['Copy'], {'RXXE01': 0x80003000, 'RXXP01': 0})

    def test_previous_value_at_a_listed_address_is_zero(self):
        # a release whose DOL isn't here (pattern_column None) keeps the previous value, which
        # is 0 too when a listed name has it
        rows = [('OSReport', 'func', 0x80001000, '')]
        prev = {'OSReport': [0x80001000, 0x80005000], 'Copy': [0x80003000, 0x80005000],
                'Fill': [0x80004000, 0x80007000]}
        found = {'RXXE01': {'Copy': 0x80003000, 'Fill': 0x80004000}, 'RXXP01': None}
        inc = self.run_main(rows, prev, found)
        self.assertEqual(inc['Copy'], {'RXXE01': 0x80003000, 'RXXP01': 0})
        self.assertEqual(inc['Fill'], {'RXXE01': 0x80004000, 'RXXP01': 0x80007000})


class IncFileBytesTest(unittest.TestCase):
    """The exact text main() writes to game_addrs.inc, and that an unchanged file is left alone."""

    def setUp(self):
        self.dir = tempfile.mkdtemp()
        self.addCleanup(shutil.rmtree, self.dir)
        self.out = os.path.join(self.dir, 'game_addrs.inc')

    def run_main(self, rows, prev, found):
        ref, other = FakeRelease('RXXE01', True), FakeRelease('RXXP01', False)
        with mock.patch.multiple(game_addrs, OUT=self.out, REGIONS=[ref, other], REFERENCE=ref,
                                 REL_DIR='recipes/test/game',
                                 read_list=lambda: list(rows), read_previous=lambda: prev,
                                 pattern_column=lambda r: found[r.game_id]), \
                mock.patch.object(sys, 'argv', ['game_addrs.py']), \
                contextlib.redirect_stdout(io.StringIO()) as printed:
            game_addrs.main()
        return printed.getvalue()

    def read_bytes(self):
        with open(self.out, 'rb') as fp:
            return fp.read()

    ROWS = [('OSReport', 'func', 0x80001000, 'prints a line'), ('Frame', 'data', 0x80400000, ''),
            ('Hook', 'code', 0x80002000, 'where the hook goes')]
    PREV = {'OSReport': [0x80001000, 0x80005000], 'Frame': [0x80400000, 0x80400040],
            'Hook': [0x80002000, 0x80006000]}
    FOUND = {'RXXE01': {'Fill': 0x80003000}, 'RXXP01': None}

    WANT = (b'// Made by tools/game_addrs.py from recipes/test/game/game_addrs.txt; do not edit by hand.\n'
            b'// One GAME_ADDR line per game address, one address column per release:\n'
            b'//\n'
            b'//        name,     kind, RXXE01,     RXXP01\n'
            b'GAME_ADDR(OSReport, FUNC, 0x80001000, 0x80005000)   // prints a line\n'
            b'GAME_ADDR(Frame,    DATA, 0x80400000, 0x80400040)\n'
            b'GAME_ADDR(Hook,     CODE, 0x80002000, 0x80006000)   // where the hook goes\n'
            b'GAME_ADDR(Fill,     FUNC, 0x80003000, 0x00000000)'
            b'   // found by its code with tools/code_patterns.py\n')

    def test_file_text_is_exactly_this(self):
        printed = self.run_main(self.ROWS, self.PREV, self.FOUND)
        self.assertEqual(self.read_bytes(), self.WANT)
        self.assertIn('found by their code: Fill', printed)
        self.assertIn('wrote ', printed)

    def test_unchanged_text_is_not_written_again(self):
        self.run_main(self.ROWS, self.PREV, self.FOUND)
        os.utime(self.out, (1000000000, 1000000000))
        printed = self.run_main(self.ROWS, self.PREV, self.FOUND)
        self.assertEqual(os.stat(self.out).st_mtime, 1000000000)
        self.assertIn('is up to date', printed)
        self.assertNotIn('wrote ', printed)
        self.assertEqual(self.read_bytes(), self.WANT)

    def test_changed_text_is_written(self):
        self.run_main(self.ROWS, self.PREV, self.FOUND)
        os.utime(self.out, (1000000000, 1000000000))
        rows = [('OSReport', 'func', 0x80001004, 'prints a line')] + self.ROWS[1:]
        printed = self.run_main(rows, self.PREV, self.FOUND)
        self.assertIn('wrote ', printed)
        self.assertIn(b'GAME_ADDR(OSReport, FUNC, 0x80001004, 0x80005000)', self.read_bytes())


if __name__ == '__main__':
    unittest.main()
