# SPDX-License-Identifier: GPL-3.0-or-later
"""tools/recomp.py: the programs of one disc share the functions that have the same code but for addresses, and nothing else. Made-up
programs; what a shared function says for each of them is what its own function said."""
import os
import re
import sys
import types
import unittest
from unittest import mock

sys.path.insert(0, os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
os.environ.setdefault('RECOMP_GAME', 'brawl')
import recomp                                   # noqa: E402
import region_map                               # noqa: E402
from dol import Section                         # noqa: E402
from regions import Executable                  # noqa: E402

BASE = 0x80004000


def function(data_at, extra=0, words=10):
    """A function's words: it loads from an address, adds registers (which ones, `extra` says) and returns."""
    return [0x3C600000 | (data_at + 0x8000 >> 16), 0x80630000 | data_at & 0xFFFF, *(0x7C840214 | (extra + k & 31) << 21 | (extra + k >> 5) << 11 for k in range(words - 3)), 0x4E800020]


class Program:
    def __init__(self, functions):
        self.funcs, words = [], []
        for f in functions:
            self.funcs.append((BASE + 4 * len(words), BASE + 4 * (len(words) + len(f))))
            words += f
        self.sections = [Section('text', 0, 0, BASE, b''.join(w.to_bytes(4, 'big') for w in words))]

    def words_at(self, a, count):
        s = self.sections[0]
        at = a - s.addr
        return None if at + 4 * count > s.size else tuple(int.from_bytes(s.data[at + 4 * k:at + 4 * k + 4], 'big') for k in range(count))


def release(program, position, ns, other=True):
    """What Generator asks of a Release."""
    region = object.__new__(Executable) if other else types.SimpleNamespace()
    region.ns, region.game_id = ns, ns
    return types.SimpleNamespace(region=region, index=position, dol=program, main_funcs=program.funcs, rso=None, mods=[], names={},
                                 funcs=[{'start': s, 'end': e} for s, e in program.funcs])


def groups(*programs):
    g = recomp.Generator([release(p, k, f'p{k}', other=k > 0) for k, p in enumerate(programs)])
    g.pair()
    return g


class SharedProgramsTest(unittest.TestCase):
    def test_same_but_for_addresses(self):
        a = Program([function(0x80100010), function(0x80100020, 5), function(0x80100030, 9)])
        b = Program([function(0x80200020, 5), function(0x80200010), function(0x80200030, 11)])
        found = dict(groups(a, b).groups)
        at = lambda p, k: p.funcs[k][0]
        self.assertEqual(found[f'fn_{at(a, 0):08X}'], {0: at(a, 0), 1: at(b, 1)})
        self.assertEqual(found[f'fn_{at(a, 1):08X}'], {0: at(a, 1), 1: at(b, 0)})
        self.assertEqual(found[f'fn_{at(a, 2):08X}'], {0: at(a, 2)})
        self.assertEqual(found[f'fn_p1_{at(b, 2):08X}'], {1: at(b, 2)})

    def test_programs_share_what_the_first_has_not(self):
        a = Program([function(0x80100010)])
        b, c, d = (Program([function(0x80100000 + k, 40), *([function(0x80100000, 60)] * (k == 8))]) for k in (4, 8, 12))
        g = groups(a, b, c, d)
        self.assertEqual(dict(g.groups)[f'fn_p1_{BASE:08X}'], {1: BASE, 2: BASE, 3: BASE})
        self.assertEqual([r.names.get(BASE) for r in g.rels], [f'fn_{BASE:08X}', *[f'fn_p1_{BASE:08X}'] * 3])
        members = [(k, a) for _, m in g.groups for k, a in m.items()]
        self.assertEqual(sorted(members), sorted((k, s) for k, r in enumerate(g.rels) for s, _ in r.main_funcs))    # (every function once)

    def test_several_of_a_kind(self):
        # as many on both sides: in order. Not as many: nobody can say which is which
        two = Program([function(0x80100010), function(0x80100020)])
        self.assertEqual(region_map.same_functions(*(region_map.kinds_of(p, p.funcs) for p in (two, two))), {s: s for s, _ in two.funcs})
        one = Program([function(0x80100010)])
        self.assertEqual(region_map.same_functions(*(region_map.kinds_of(p, p.funcs) for p in (two, one))), {})
        short = Program([[0x38600000, 0x4E800020]])
        self.assertEqual(region_map.kinds_of(short, short.funcs), {})

    def test_what_a_shared_function_says_for_each(self):
        a, b, c = (Program([function(at)]) for at in (0x80100010, 0x80203450, 0x8010FFF0))
        g = groups(a, b, c)
        members = sorted(g.groups[0][1].items())
        self.enterContext(mock.patch.object(recomp, 'REGIONS', range(4)))
        texts = [[f'ctx.r[3] = 0x{0x8010 + 0x100 * k:04X}0000u;', 'x = 1;', 'y();' if k < 2 else ''] for k in range(3)]
        bodies = [types.SimpleNamespace(entries=['', *t, ''], labels=frozenset()) for t in texts]
        _, entries = g.merge(members, bodies)
        deltas = [[offsets[r.index] for offsets in g.deltas] for r in g.rels]
        for k in range(3):
            said = re.sub(r'\((0x[0-9A-F]+)u \+ g_ppcDelta\[(\d+)\]\)', lambda m: f'0x{int(m[1], 16) + deltas[k][int(m[2])] & 0xFFFFFFFF:X}u', entries[1])
            self.assertEqual(said, texts[k][0])
        self.assertIn('g_ppcRelease == 0 || g_ppcRelease == 1', entries[3])

    def test_no_room_for_another_offset(self):
        a, b = Program([function(0x80100010)]), Program([function(0x80200010)])
        g = groups(a, b)
        self.enterContext(mock.patch.object(recomp, 'REGIONS', range(4)))
        g.deltas = {(k,): k for k in range(recomp.MOST_DELTAS)}
        self.assertIsNone(g.merge_literals([(0, BASE), (1, BASE)], ['f(0x80100010u)', 'f(0x80200010u)']))
        self.assertEqual(len(g.deltas), recomp.MOST_DELTAS)


if __name__ == '__main__':
    unittest.main()
