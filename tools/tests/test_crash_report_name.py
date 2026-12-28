# SPDX-License-Identifier: GPL-3.0-or-later
"""runtime/main.cpp tells the crash reports which game is played before any console opens it: a crash while a game
is opened said "Game: (none yet: launcher)" otherwise. (What the line says: tools/crash_report_test.)

  python -m unittest discover -s tools/tests -p test_crash_report_name.py      (from the repo root)
"""
import os
import unittest

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))


class CrashReportName(unittest.TestCase):
    def test_named_before_it_is_opened(self):
        with open(os.path.join(ROOT, 'runtime', 'main.cpp'), encoding='utf-8') as f:
            text = f.read()
        text = text[text.index('main(int argc'):]   # (what stands before are functions it calls later)
        named = text.find('CrashReport_SetGameName(*release)')
        self.assertGreater(named, text.find('Release_Find(gameId)'))
        for opens in ('FamilyHost_LoadLibrary(', 'Family_Pick(', 'Family_Launch('):
            self.assertLess(named, text.index(opens), opens)


if __name__ == '__main__':
    unittest.main()
