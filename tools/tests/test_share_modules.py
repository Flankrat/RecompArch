# SPDX-License-Identifier: GPL-3.0-or-later
"""Tests for tools/recomp.py Generator.share_modules: module functions identical in several
releases get one body, a caller is shared only when what it calls is the same function in
every member, and the other releases' calls are renamed to the shared name.

  python -m unittest discover -s tools/tests      (from the repo root)
"""
import os
import sys
import unittest

sys.path.insert(0, os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
os.environ.setdefault('RECOMP_GAME', 'brawl')   # game_config needs a game to import
import recomp   # noqa: E402


class Mod:
    def __init__(self, name):
        self.name = name


class Rel:
    def __init__(self, mods):
        self.mods = [Mod(m) for m in mods]
        self.overrides, self.hooks, self.names = {}, {}, {}


def body(*lines):
    return recomp.Body('', frozenset(), list(lines))


class ShareModulesTest(unittest.TestCase):
    def setUp(self):
        # three releases with module "m": leaf at 1000, caller at 2000, other at 3000
        self.gen = recomp.Generator([Rel(['m']), Rel(['m']), Rel(['m'])])
        names = {}
        for k, ns in enumerate(('r0', 'r1', 'r2')):
            for a in (0x1000, 0x2000, 0x3000):
                name = f'fn_{ns}_rm_m_{a:08X}'
                names[(k, a)] = name
                self.gen.groups.append((name, {k: (0, a)}))
        self.names = names
        n = lambda k, a: names[(k, a)]
        self.bodies = [
            {(0, 0x1000): body('\tctx.r[3] = 1;'),            # leaf: same in r0 and r1
             (0, 0x2000): body(f'\t{n(0, 0x1000)}(ctx, base);'),
             (0, 0x3000): body('\tfn_r0_80001000(ctx, base);')},    # a release-only main function
            {(0, 0x1000): body('\tctx.r[3] = 1;'),
             (0, 0x2000): body(f'\t{n(1, 0x1000)}(ctx, base);'),
             (0, 0x3000): body('\tfn_r1_80001000(ctx, base);')},
            {(0, 0x1000): body('\tctx.r[3] = 2;'),            # leaf differs in r2
             (0, 0x2000): body(f'\t{n(2, 0x1000)}(ctx, base);'),
             (0, 0x3000): body('\tfn_r2_80001000(ctx, base);')},
        ]

    def test_a_call_that_says_which_program(self):
        # r0's and r1's leaf call one function by the same name. As long as it is an ordinary one, they are the same
        for shared, copies in ((False, 2), (True, 0)):
            self.setUp()
            for k in range(2):
                self.bodies[k][(0, 0x1000)] = body('\tfn_80001000(ctx, base);')
            self.gen.of_programs = {'fn_80001000'} if shared else set()
            self.assertEqual(self.gen.share_modules(self.bodies), copies)

    def test_share(self):
        saved = self.gen.share_modules(self.bodies)
        groups = dict(self.gen.groups)
        n = self.names
        # leaf and caller shared by r0 and r1 (r2's leaf differs, so its caller can't share)
        self.assertEqual(groups[n[(0, 0x1000)]], {0: (0, 0x1000), 1: (0, 0x1000)})
        self.assertEqual(groups[n[(0, 0x2000)]], {0: (0, 0x2000), 1: (0, 0x2000)})
        self.assertEqual(groups[n[(2, 0x1000)]], {2: (0, 0x1000)})
        self.assertEqual(groups[n[(2, 0x2000)]], {2: (0, 0x2000)})
        # calls to release-only functions: nothing shared
        for k in range(3):
            self.assertEqual(groups[n[(k, 0x3000)]], {k: (0, 0x3000)})
        self.assertEqual(saved, 2)
        self.assertNotIn(n[(1, 0x1000)], groups)
        # r1's calls now use the shared name; r2's are unchanged
        self.assertEqual(self.bodies[1][(0, 0x2000)].entries, [f'\t{n[(0, 0x1000)]}(ctx, base);'])
        self.assertEqual(self.bodies[2][(0, 0x2000)].entries, [f'\t{n[(2, 0x1000)]}(ctx, base);'])
        self.assertEqual(self.gen.rels[1].names[(0, 0x2000)], n[(0, 0x2000)])


if __name__ == '__main__':
    unittest.main()
