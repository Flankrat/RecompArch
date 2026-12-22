# SPDX-License-Identifier: GPL-3.0-or-later
"""Tests of the small layout a recipe keeps (tools/layout_report.py --for-recipe): carrying addresses
over with it gives what the whole layout gives. Made-up layouts only."""
import os
import random
import sys
import unittest

sys.path.insert(0, os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
import layout_compare                 # noqa: E402
import layout_report                  # noqa: E402

BASE = 0x80004000


def lines(functions):
    end = functions[-1][0] + functions[-1][1]
    return ['disc id=GTST01 disc=0 revision=0', 'file path=sys/main.dol size=1 sha1=00',
            'dol entry=80004000 bss=80900000 bss_size=0',
            f'dol_section name=T0 offset=100 addr={BASE:08x} size={end - BASE:x}',
            f'dol_section name=D0 offset=100 addr={0x80800000:08x} size=1000',
            f'functions of=sys/main.dol count={len(functions)}'] + \
        [f'function at={a:08x} size={n:x} sum={s:08x}' for a, n, s in functions]


def lay_out(bodies):
    out, at = [], BASE
    for size, total in bodies:
        out.append((at, size, total))
        at += size
    return out


def carried(ours, theirs, addresses):
    o = layout_compare.parse_lines(layout_report.header_lines() + ours)
    t = layout_compare.parse_lines(layout_report.header_lines() + theirs)
    pairs = layout_compare.pair(o['functions']['sys/main.dol'], t['functions']['sys/main.dol'])
    return {name: (new, note) for name, _, _, new, note in layout_compare.translate(addresses, o, t, pairs)}


class ForRecipe(unittest.TestCase):
    def test_no_addresses_need_no_layout(self):
        self.assertEqual(layout_report.for_recipe(lines(lay_out([(16, 1), (32, 2)])), []), [])

    def test_the_small_layout_carries_what_the_whole_one_does(self):
        rng = random.Random(5)
        placed = 0
        for _ in range(60):
            # one function in three is a copy of a few small ones (stubs, getters)
            bodies = [(rng.choice((8, 16)), rng.randrange(4)) if rng.random() < 0.33
                      else (4 * rng.randrange(4, 60), rng.getrandbits(32)) for _ in range(1500)]
            ours = lay_out(bodies)
            other = []
            for body in bodies:
                r = rng.random()
                if r < 0.03:
                    continue                                        # gone
                other.append((body[0] + 4, rng.getrandbits(32)) if r < 0.08 else body)    # changed
                if r > 0.97:
                    other.append((4 * rng.randrange(4, 60), rng.getrandbits(32)))         # new
            theirs = lay_out(other)
            addresses = []
            for n, i in enumerate(rng.sample(range(len(ours)), 40)):
                a, size, _ = ours[i]
                addresses.append((f'F{n}', 'func', a) if n % 3 else (f'C{n}', 'code', a + size - 4))
            addresses.append(('D', 'data', 0x80800010))
            whole = lines(ours)
            small = layout_report.for_recipe(whole, addresses)
            self.assertLess(len(small), len(whole))
            full, part = carried(whole, lines(theirs), addresses), carried(small, lines(theirs), addresses)
            for name, (new, note) in full.items():
                if new is not None:
                    placed += 1
                    self.assertEqual(part[name], (new, note), name)
        self.assertGreater(placed, 2000)

    def test_only_one_section_of_functions_is_kept(self):
        ours = lay_out([(4 * n, n) for n in range(4, 400)])
        small = layout_report.for_recipe(lines(ours), [('F', 'func', ours[200][0])])
        self.assertEqual(sum(ln.startswith('function at=') for ln in small), 1 + 2 * layout_report.NEIGHBOURS)
        self.assertIn(f'function at={ours[200][0]:08x} size={ours[200][1]:x} sum={ours[200][2]:08x}', small)


if __name__ == '__main__':
    unittest.main()
