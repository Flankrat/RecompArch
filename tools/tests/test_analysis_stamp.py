# SPDX-License-Identifier: GPL-3.0-or-later
"""Tests for when tools/build_generated.py analyses main.dol again (functions.dol.sha1:
analysis_stamp / analysis_current) and that an interpreted address inside a function
(recomp_discovered.txt, given to tools/analyze.py as a start) becomes a function start.

4x4 Evolution 2 (Dec 14 2026): its switch cases 801222A0..801222E8 (a jump table in r17 the
analysis can't resolve) were noted every session, the build gave them to the analysis, but
tools/new_game.py --local had written functions.json again without them and the stamp still
matched, so they stayed interpreted.

  python -m unittest discover -s tools/tests      (from the repo root)
"""
import json
import os
import shutil
import struct
import sys
import tempfile
import unittest

sys.path.insert(0, os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
os.environ.setdefault('RECOMP_GAME', 'brawl')   # game_config needs a game to import
import build_generated   # noqa: E402
from analyze import find_functions   # noqa: E402
from dol import Section   # noqa: E402
from rso import Image   # noqa: E402


class StampTest(unittest.TestCase):
    def setUp(self):
        self.dir = tempfile.mkdtemp()
        self.addCleanup(shutil.rmtree, self.dir)
        self.fj = os.path.join(self.dir, 'functions.json')
        self.stamp = os.path.join(self.dir, 'functions.dol.sha1')

    def write_funcs(self, funcs):
        with open(self.fj, 'w') as fp:
            json.dump(funcs, fp)

    def build_stamp(self, want):
        # what the build writes after its analysis
        with open(self.stamp, 'w') as fp:
            fp.write(build_generated.analysis_stamp(self.fj, want) + '\n')

    def test_current_after_analysis(self):
        self.write_funcs([{'start': 0x80004000, 'end': 0x80004018}, {'start': 0x80004018, 'end': 0x80004020}])
        self.build_stamp('sha starts analysis4')
        self.assertTrue(build_generated.analysis_current(self.stamp, self.fj, 'sha starts analysis4'))
        # other inputs (a new discovered address, another staged main.dol): again
        self.assertFalse(build_generated.analysis_current(self.stamp, self.fj, 'sha other analysis4'))

    def test_names_dont_count(self):
        # tools/sigdb.py and translate_names write names into the same file: not a new analysis
        self.write_funcs([{'start': 0x80004000, 'end': 0x80004018}])
        self.build_stamp('w')
        self.write_funcs([{'start': 0x80004000, 'end': 0x80004018, 'name': 'OSInit', 'sig': 'x'}])
        self.assertTrue(build_generated.analysis_current(self.stamp, self.fj, 'w'))

    def test_rewritten_by_another_tool(self):
        # tools/new_game.py --local wrote functions.json again without the build's starts
        # (the cases merged back into their function): the build must analyse again
        self.write_funcs([{'start': 0x80004000, 'end': 0x80004018}, {'start': 0x80004018, 'end': 0x80004028}])
        self.build_stamp('w')
        self.write_funcs([{'start': 0x80004000, 'end': 0x80004028}])
        self.assertFalse(build_generated.analysis_current(self.stamp, self.fj, 'w'))

    def test_missing_or_old_stamp(self):
        self.write_funcs([{'start': 0x80004000, 'end': 0x80004018}])
        self.assertFalse(build_generated.analysis_current(self.stamp, self.fj, 'w'))
        # a stamp from before the bounds were recorded: analysed once more
        with open(self.stamp, 'w') as fp:
            fp.write('w\n')
        self.assertFalse(build_generated.analysis_current(self.stamp, self.fj, 'w'))


# A function with a switch through a jump table in r17 (set up elsewhere, so the analysis can't
# read it), as 4x4 Evolution 2's 80122240: the cases at 80004018 and 80004020 are reached only
# through the bctr.
SWITCH = [
    0x28030002,   # 80004000 cmplwi r3,2
    0x41810020,   # 80004004 bgt 80004024
    0x5463103A,   # 80004008 slwi r3,r3,2
    0x7C71182E,   # 8000400C lwzx r3,r17,r3
    0x7C6903A6,   # 80004010 mtctr r3
    0x4E800420,   # 80004014 bctr
    0x38800001,   # 80004018 li r4,1   (case)
    0x48000008,   # 8000401C b 80004024
    0x38800002,   # 80004020 li r4,2   (case)
    0x4E800020,   # 80004024 blr
]


class DiscoveredInsideFunctionTest(unittest.TestCase):
    def analyse(self, seeds):
        img = Image(Section('text', 0, 0, 0x80004000, struct.pack(f'>{len(SWITCH)}I', *SWITCH)), [])
        _, funcs = find_functions(img, seeds)
        return {f.start: f.end for f in funcs}

    def test_unseeded_cases_stay_inside(self):
        self.assertEqual(self.analyse([0x80004000]), {0x80004000: 0x80004028})

    def test_seeded_cases_are_starts(self):
        # the interpreted case addresses (recomp_discovered.txt) given as starts: each case is
        # a function the code table has (the bctr's target is found compiled), and the common
        # tail the cases branch to is split too, so every path stays recompiled
        got = self.analyse([0x80004000, 0x80004018, 0x80004020])
        self.assertEqual(got, {0x80004000: 0x80004018, 0x80004018: 0x80004020,
                               0x80004020: 0x80004024, 0x80004024: 0x80004028})


if __name__ == '__main__':
    unittest.main()
