# SPDX-License-Identifier: GPL-2.0-or-later
"""Tests for tools/gen_soak.py: the action table (each action's share over a long seeded run,
each kind's line format and durations, the gaps between actions, stick ranges, move and slash
lengths), determinism and the copied opening.

  python -m unittest discover -s tools/tests      (from the repo root)
"""
import contextlib
import io
import os
import re
import shutil
import sys
import tempfile
import unittest
from collections import Counter
from unittest import mock

sys.path.insert(0, os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
import gen_soak   # noqa: E402

# share in percent of each kind of action the output can tell apart (the two "confirm" rows of
# the table, 11 % and 8 %, write the same line: 19 % together)
SHARES = {'move': 32, 'slash': 23, 'confirm': 19, 'yes': 6, 'dpad': 10, 'back': 4, 'guard': 4, 'title': 2}
DIRECTIONS = ('RIGHT', 'LEFT', 'UP', 'DOWN')
LINE = re.compile(r'^(\d+\.\d) (\d+\.\d+) (\S+)$')
STICK = re.compile(r'^LX=(-?\d\.\d\d)\+LY=(\d\.\d\d)$')


def near(x, y):
    return abs(x - y) < 1e-6


def parse(lines):
    """The actions of the random part: [(kind, start, time the action itself adds, details)].
    Fails on a line that fits no action of the table."""
    rows = []
    for ln in lines:
        m = LINE.match(ln)
        assert m, ln
        rows.append((float(m.group(1)), m.group(2), m.group(3)))
    acts, i = [], 0
    while i < len(rows):
        t, dur, inp = rows[i]
        if STICK.match(inp):
            lx, ly = map(float, STICK.match(inp).groups())
            assert re.fullmatch(r'\d\.\d', dur), dur
            acts.append(('move', t, 0.0, (float(dur), lx, ly)))
            i += 1
        elif (dur, inp) == ('0.15', 'X'):
            acts.append(('slash', t, 0.0, None))
            i += 1
        elif (dur, inp) == ('0.2', 'A'):
            acts.append(('confirm', t, 0.0, None))
            i += 1
        elif (dur, inp) == ('0.2', 'UP'):
            # UP, then A 0.2 s half a second later
            t2, dur2, inp2 = rows[i + 1]
            assert (dur2, inp2) == ('0.2', 'A') and near(t2, round(t + 0.5, 1)), rows[i:i + 2]
            acts.append(('yes', t, 0.6, None))
            i += 2
        elif dur == '0.15' and inp in DIRECTIONS:
            n = 0
            while i + n < len(rows) and rows[i + n][1:] == ('0.15', inp) and near(rows[i + n][0], round(t + 0.4 * n, 1)):
                n += 1
            t2, dur2, inp2 = rows[i + n]
            assert 1 <= n <= 3, rows[i:i + n + 1]
            assert (dur2, inp2) == ('0.2', 'A') and near(t2, round(t + 0.4 * n + 0.3, 1)), rows[i:i + n + 1]
            acts.append(('dpad', t, 0.4 * n + 0.4, (inp, n)))
            i += n + 1
        elif (dur, inp) == ('0.2', 'B'):
            acts.append(('back', t, 0.0, None))
            i += 1
        elif (dur, inp) == ('0.5', 'RB'):
            acts.append(('guard', t, 0.0, None))
            i += 1
        elif (dur, inp) == ('0.3', 'A+B'):
            acts.append(('title', t, 0.0, None))
            i += 1
        else:
            raise AssertionError(f'no action writes {rows[i]}')
    return acts


class ActionTableTest(unittest.TestCase):
    SECONDS, SEED, START = 20000, 3, 118

    @classmethod
    def setUpClass(cls):
        head, cls.lines, cls.events = gen_soak.generate(cls.SECONDS, cls.SEED, [], cls.START)
        assert head == []
        cls.acts = parse(cls.lines)

    def test_every_line_is_an_action(self):
        self.assertEqual(len(self.acts), self.events)
        self.assertGreater(self.events, 10000)

    def test_shares(self):
        counts = Counter(k for k, *_ in self.acts)
        for kind, share in SHARES.items():
            got = 100.0 * counts[kind] / len(self.acts)
            self.assertLess(abs(got - share), 1.5, f'{kind}: {got:.2f} % (table: {share} %)')

    def test_start_and_end(self):
        self.assertTrue(near(self.acts[0][1], self.START))
        self.assertLess(self.acts[-1][1], self.SECONDS - 10)
        # (the next one would have started at or after seconds - 10)
        kind, t, extra, _ = self.acts[-1]
        self.assertGreaterEqual(round(t + extra + 1.2, 1), self.SECONDS - 10 - 1e-6)

    def test_gaps(self):
        # after each action (and its extra time) the next one starts 0.3-1.2 s later, in tenths
        gaps = Counter()
        for (_, t, extra, _), (_, t2, _, _) in zip(self.acts, self.acts[1:]):
            gaps[round(t2 - t - extra, 1)] += 1
        self.assertEqual(sorted(gaps), [round(0.3 + 0.1 * k, 1) for k in range(10)])

    def test_times_never_decrease(self):
        starts = [float(ln.split()[0]) for ln in self.lines]
        self.assertEqual(starts, sorted(starts))

    def test_move(self):
        moves = [d for k, _, _, d in self.acts if k == 'move']
        durs = [d for d, _, _ in moves]
        lxs = [x for _, x, _ in moves]
        lys = [y for _, _, y in moves]
        self.assertEqual((min(durs), max(durs)), (1.0, 4.0))
        self.assertGreaterEqual(min(lxs), -0.8)
        self.assertLessEqual(max(lxs), 0.8)
        self.assertLess(min(lxs), -0.75)
        self.assertGreater(max(lxs), 0.75)
        self.assertGreaterEqual(min(lys), 0.3)
        self.assertLessEqual(max(lys), 1.0)
        self.assertLess(min(lys), 0.35)
        self.assertGreater(max(lys), 0.95)

    def test_dpad(self):
        bursts = [d for k, _, _, d in self.acts if k == 'dpad']
        self.assertEqual({inp for inp, _ in bursts}, set(DIRECTIONS))
        self.assertEqual({n for _, n in bursts}, {1, 2, 3})

    def test_line_formats(self):
        # one exact line per kind of action
        self.assertEqual(gen_soak.make_action(None, 'slash', 12.3), (['12.3 0.15 X'], 0.0))
        self.assertEqual(gen_soak.make_action(None, 'confirm', 12.3), (['12.3 0.2 A'], 0.0))
        self.assertEqual(gen_soak.make_action(None, 'back', 12.3), (['12.3 0.2 B'], 0.0))
        self.assertEqual(gen_soak.make_action(None, 'guard', 12.3), (['12.3 0.5 RB'], 0.0))
        self.assertEqual(gen_soak.make_action(None, 'title', 12.3), (['12.3 0.3 A+B'], 0.0))
        lines, extra = gen_soak.make_action(None, 'yes', 12.3)
        self.assertEqual((lines, round(extra, 6)), (['12.3 0.2 UP', '12.8 0.2 A'], 0.6))
        rng = mock.Mock(choice=lambda seq: 'LEFT', randint=lambda a, b: 3)
        lines, extra = gen_soak.make_action(rng, 'dpad', 12.3)
        self.assertEqual(lines, ['12.3 0.15 LEFT', '12.7 0.15 LEFT', '13.1 0.15 LEFT', '13.8 0.2 A'])
        self.assertTrue(near(extra, 1.6))
        rng = mock.Mock(uniform=mock.Mock(side_effect=[2.34, -0.123, 0.987]))
        self.assertEqual(gen_soak.make_action(rng, 'move', 12.3), (['12.3 2.3 LX=-0.12+LY=0.99'], 0.0))


class ScriptTest(unittest.TestCase):
    def setUp(self):
        self.dir = tempfile.mkdtemp()
        self.addCleanup(shutil.rmtree, self.dir)
        self.head = os.path.join(self.dir, 'head.txt')
        with open(self.head, 'w', encoding='utf-8') as fp:
            fp.write('0.5 0.2 START\n\n  \n10.0 1.5 LX=0.00+LY=1.00\n20.0 0.2 A\n25.0 0.2 B\n')

    def run_main(self, out, *args):
        with mock.patch.object(sys, 'argv', ['gen_soak.py', out] + list(args)), \
                contextlib.redirect_stdout(io.StringIO()):
            gen_soak.main()
        with open(out, encoding='utf-8', newline='') as fp:
            return fp.read()

    def test_opening_and_determinism(self):
        a = self.run_main(os.path.join(self.dir, 'a.txt'), '--seconds', '300', '--seed', '9',
                          '--head', self.head, '--head-until', '25')
        b = self.run_main(os.path.join(self.dir, 'b.txt'), '--seconds', '300', '--seed', '9',
                          '--head', self.head, '--head-until', '25')
        c = self.run_main(os.path.join(self.dir, 'c.txt'), '--seconds', '300', '--seed', '10',
                          '--head', self.head, '--head-until', '25')
        self.assertEqual(a, b)
        self.assertNotEqual(a, c)
        self.assertTrue(a.endswith('\n') and '\r' not in a)
        lines = a.split('\n')[:-1]
        # the head's lines before 25 s, unchanged and in order; the 25.0 line is not below 25
        self.assertEqual(lines[:3], ['0.5 0.2 START', '10.0 1.5 LX=0.00+LY=1.00', '20.0 0.2 A'])
        self.assertTrue(lines[3].startswith('25.0 '))
        acts = parse(lines[3:])
        self.assertLess(acts[-1][1], 290)

    def test_no_head_file(self):
        text = self.run_main(os.path.join(self.dir, 'a.txt'), '--seconds', '100',
                             '--head', os.path.join(self.dir, 'missing.txt'), '--head-until', '50')
        self.assertTrue(text.startswith('50.0 '))

    def test_default_head_until(self):
        # without --head-until the opening is cut at 118 s, inside the first stage's play
        with open(self.head, 'a', encoding='utf-8') as fp:
            fp.write('117.0 0.2 X\n118.0 0.2 HOME\n')
        lines = self.run_main(os.path.join(self.dir, 'a.txt'), '--seconds', '200',
                              '--head', self.head).split('\n')[:-1]
        self.assertEqual(lines[4], '117.0 0.2 X')
        self.assertTrue(lines[5].startswith('118.0 '))
        self.assertNotIn('118.0 0.2 HOME', lines)


if __name__ == '__main__':
    unittest.main()
