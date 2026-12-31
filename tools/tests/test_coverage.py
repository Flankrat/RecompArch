# SPDX-License-Identifier: GPL-3.0-or-later
"""tools/coverage.py on a made-up release (no game data): what is counted, and that a whole release counted together
(analyse_release) gives what its program and modules give one by one, with and without the Blood program.

  python -m unittest discover -s tools/tests -p test_coverage.py
"""
import json
import os
import struct
import sys
import tempfile
import unittest
from unittest import mock

sys.path.insert(0, os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
import blood_coverage           # noqa: E402
import blood_run                # noqa: E402
import coverage                 # noqa: E402
from dol import Dol             # noqa: E402

TEXT, MODULE = 0x80003100, 0x90000000
BLR = 0x4E800020
CODE = [0x9421FFE0, 0x3C60CC01, 0x98038000, coverage.BCTRL, coverage.BCTR, 0x38210020, coverage.BCTR,   # a frame; the command port; jumps
        0,                                                                                               # padding
        coverage.BCTR, 0x00000001, coverage.BCTR, BLR,                                                   # no frame; no instruction; a switch
        0x12345678]                                                                                      # in no function
FUNCTIONS = [(0, 7, ()), (8, 12, (10,))]        # (in words)


def raw(words):
    return struct.pack(f'>{len(words)}I', *words)


def functions(base):
    return [{'start': base + 4 * s, 'end': base + 4 * e, 'jt': {str(base + 4 * a): [] for a in jt}} for s, e, jt in FUNCTIONS]


class CoverageTest(unittest.TestCase):
    def setUp(self):
        folder = tempfile.TemporaryDirectory()
        self.addCleanup(folder.cleanup)
        self.folder = folder.name
        body = raw(CODE) + b'\1\2'      # (half a word at its end)
        offs, addrs, sizes = [0x100] + [0] * 17, [TEXT] + [0] * 17, [len(body)] + [0] * 17
        self.dol = Dol((struct.pack('>54I3I', *offs, *addrs, *sizes, 0, 0, TEXT)).ljust(0x100, b'\0') + body)
        with open(os.path.join(self.folder, 'functions.json'), 'w', encoding='utf-8') as f:
            json.dump(functions(TEXT), f)
        self.funcs = coverage.load_functions(os.path.join(self.folder, 'functions.json'))
        self.module('relmods/one', '', MODULE, masked=[MODULE + 48])
        self.module('relmods/two', '', MODULE + 0x1000)
        self.module('', 'rso_', MODULE + 0x2000)
        self.module('modules/a', '', MODULE + 0x2000)

    def module(self, name, prefix, base, masked=()):
        folder = os.path.join(self.folder, *name.split('/')) if name else self.folder
        os.makedirs(folder, exist_ok=True)
        for part, content in (('info.json', json.dumps({'text': base, 'masked': list(masked)}).encode()), ('image.bin', raw(CODE)),
                              ('functions.json', json.dumps(functions(base)).encode())):
            with open(os.path.join(folder, prefix + part), 'wb') as f:
                f.write(content)

    def test_what_is_counted(self):
        r = coverage.analyse(self.dol, self.funcs, {TEXT, TEXT + 4, 0x90000000}, {TEXT + 8})
        self.assertEqual(r['sections'], [{'name': 'text0', 'addr': TEXT, 'words': 13, 'in_functions': 11, 'padding': 1, 'unaccounted': 1}])
        self.assertEqual((r['unaccounted'], r['not_code'], r['switch_tables'], r['tail_calls'], r['bctrl_calls']), ([TEXT + 48], 1, 1, 2, 1))
        self.assertEqual((r['dynamic_jumps'], r['pipe_stores'], r['pipe_functions']), ([(TEXT + 16, TEXT)], 1, [TEXT]))
        self.assertEqual((r['functions'], r['discovered'], r['discovered_missing'], r['return_points']), (2, 2, [TEXT + 4], [TEXT + 8]))
        self.assertFalse(coverage.strict_ok(r))

    def test_a_modules_data_is_not_unaccounted(self):
        one, two = (coverage.analyse_module(os.path.join(self.folder, 'relmods', n), {MODULE + 4}) for n in ('one', 'two'))
        self.assertEqual((one['unaccounted'], one['sections'][0]['padding'], one['discovered_missing']), ([], 2, [MODULE + 4]))
        self.assertEqual(two['unaccounted'], [MODULE + 0x1000 + 48])

    def one_by_one(self, raw_addresses):
        mods = {n: coverage.analyse_module(os.path.join(self.folder, 'relmods', n), e) for n, e in (('one', (MODULE,)), ('two', ()))}
        return coverage.analyse(self.dol, self.funcs, {TEXT + 4}, {TEXT + 8}), mods, coverage.fixed_modules(self.folder, raw_addresses)

    def together(self, raw_addresses):
        modules = {n: (os.path.join(self.folder, 'relmods', n), e) for n, e in (('one', (MODULE,)), ('two', ()))}
        return coverage.analyse_release(self.dol, self.funcs, {TEXT + 4}, {TEXT + 8}, modules, self.folder, raw_addresses)

    def test_a_release_counted_together(self):
        found = {MODULE + 0x2000, MODULE + 0x2004, TEXT}
        with mock.patch.dict(os.environ, RECOMP_BLOOD='0'):
            want = self.one_by_one(found)
            self.assertEqual(self.together(found), want)
        self.assertEqual(list(want[2]), ['module', 'a'])
        self.assertEqual(want[2]['module']['discovered_missing'], [MODULE + 0x2004])
        with mock.patch.dict(os.environ, RECOMP_BLOOD='1'):       # (with the Blood program, when there is one: in one run)
            with mock.patch.object(blood_coverage, 'scan', wraps=blood_coverage.scan) as scan:
                self.assertEqual(self.together(found), want)
            scan.assert_called_once()

    def test_a_result_that_is_none(self):
        with mock.patch.dict(os.environ, RECOMP_BLOOD='0'):
            want = self.together(set())
        for result in (b'', b'RLW1', b'RLW1' + bytes(8), b'RLW1' + b'\7\0\0\0' * 60, b'else' + bytes(400), None):
            with mock.patch.object(blood_run, 'program', return_value='made up'), mock.patch.object(blood_run, 'start', return_value=result), \
                    mock.patch('sys.stderr'):
                self.assertEqual(self.together(set()), want, result)

    def test_check_mode_notices_a_difference(self):
        with mock.patch.dict(os.environ, RECOMP_BLOOD='0'):
            wrong = [coverage._scan(*coverage._main_code(self.dol, self.funcs))]
        wrong[0]['tail_calls'] += 1
        with mock.patch.dict(os.environ, RECOMP_BLOOD='check'), mock.patch.object(blood_coverage, 'scan', return_value=wrong):
            with self.assertRaises(SystemExit):
                coverage.analyse(self.dol, self.funcs, set())


if __name__ == '__main__':
    unittest.main()
