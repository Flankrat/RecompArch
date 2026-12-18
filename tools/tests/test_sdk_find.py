# SPDX-License-Identifier: GPL-2.0-or-later
"""Tests for tools/sdk_find.py's KPADReadCore rule (find_kpad_read) and the bl decoding it
uses (Game.calls), on made-up function lists shaped like the real KPAD libraries.

  python -m unittest discover -s tools/tests      (from the repo root)
"""
import os
import sys
import unittest

sys.path.insert(0, os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
import sdk_find   # noqa: E402

PROBE, SAMPLING = 0x806B56F0, 0x806B5780   # WPADProbe, WPADSetSamplingCallback


class FakeGame:
    """Just what find_kpad_read asks of a game: its functions in order and what each calls."""

    def __init__(self, funcs):
        # funcs: [(start, {called addresses})]
        self.funcs = [{'start': s, 'end': s + 0x10} for s, _ in funcs]
        self.index = {s: i for i, (s, _) in enumerate(funcs)}
        self._calls = dict(funcs)

    def calls(self, start):
        return self._calls[start]


class KpadReadTest(unittest.TestCase):
    def test_2009_kpad(self):
        # Kirby's Epic Yarn: KPADRead (a stub branching on), KPADReadEx (probes), KPADReset
        # (sets the sampling callback); an unrelated earlier prober (the game's own code)
        g = FakeGame([(0x8064E810, {PROBE}), (0x806FABE0, set()), (0x806FABF0, {PROBE}),
                      (0x806FB400, set()), (0x806FB410, {SAMPLING}), (0x806FB880, {SAMPLING}),
                      (0x806FBCF0, {PROBE})])
        self.assertEqual(sdk_find.find_kpad_read(g, PROBE, SAMPLING), 0x806FABF0)

    def test_2007_kpad(self):
        # Super Paper Mario: KPADRead itself probes and sets the callback
        g = FakeGame([(0x8023F204, {PROBE}), (0x802DE7B4, {PROBE, SAMPLING}), (0x802DF144, {PROBE})])
        self.assertEqual(sdk_find.find_kpad_read(g, PROBE, SAMPLING), 0x802DE7B4)

    def test_too_far(self):
        # a prober more than POSITION_REACH functions before is another library's
        funcs = [(0x80000000, {PROBE})] + [(0x80001000 + 0x10 * i, set()) for i in range(20)] \
            + [(0x80002000, {SAMPLING})]
        self.assertIsNone(sdk_find.find_kpad_read(FakeGame(funcs), PROBE, SAMPLING))

    def test_not_called(self):
        self.assertIsNone(sdk_find.find_kpad_read(FakeGame([(0x80000000, {PROBE})]), PROBE, SAMPLING))


class CallsTest(unittest.TestCase):
    def test_bl_targets(self):
        # bl +8, bl -4 (relative), bla 0x100 (absolute), b +8 (no link: not a call)
        words = [0x48000009, 0x4BFFFFFD, 0x48000103, 0x48000008]
        g = sdk_find.Game.__new__(sdk_find.Game)
        g.words = lambda start: words
        self.assertEqual(sdk_find.Game.calls(g, 0x80003100), {0x80003108, 0x80003100, 0x100})


if __name__ == '__main__':
    unittest.main()
