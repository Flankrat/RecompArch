# SPDX-License-Identifier: GPL-3.0-or-later
"""Tests for tools/code_shape.py: a function recognised by its length, its varying words and a hash,
on made-up code. tools/hw_test (TestCodeShape) checks runtime/cpu/code_shape.cpp with the same code
and the same hash, so the two stay one format.

  python -m unittest discover -s tools/tests      (from the repo root)
"""
import os
import sys
import unittest

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), '..'))
from code_shape import CALL, CodeShape, code_hash, runs   # noqa: E402
from dol import Dol   # noqa: E402
from test_dol_embedded import make_dol   # noqa: E402

VARY = '3-4b 6h 8s 10d 12n 14x 16-18u'
HASH = '71f99647103a746f2afaff6b7a86f06a'
AT = 0x80004000


def made_up():
    """24 words from a random number generator, with calls at 3 and 4."""
    x, out = 0x1234567, []
    for _ in range(24):
        x = (x * 1103515245 + 12345) & 0xFFFFFFFF
        out.append(x)
    out[3], out[4] = CALL | 0x1230, CALL | 0x03FFF000
    return out


class CodeShapeTest(unittest.TestCase):
    shape = CodeShape(24, VARY, HASH)

    def matches(self, words):
        return self.shape.at(lambda at, n: words[:n] if at == AT and n <= len(words) else None, AT)

    def changed(self, i, bits):
        ws = made_up()
        ws[i] ^= bits
        return self.matches(ws)

    def test_match(self):
        self.assertEqual(code_hash(made_up(), VARY), HASH)
        self.assertTrue(self.matches(made_up()))
        self.assertTrue(self.matches(made_up() + [0x60000000]))   # (what follows doesn't count)
        self.assertEqual(CodeShape.of(made_up(), VARY).digest, HASH)

    def test_each_kind(self):
        # (word, bits that may change, bits that may not)
        for i, free, fixed in ((3, 0x03FFFFFC, 0x00000001), (4, 0x03FFFFFC, 0x00000002), (6, 0x0000FFFF, 0x00010000),
                               (8, 0x001FFFFF, 0x00200000), (10, 0x03E0FFFF, 0x00010000), (12, 0x0000000F, 0x00000010),
                               (14, 0xFFFFFFFF, 0)):
            self.assertTrue(self.changed(i, free), i)
            if fixed:
                self.assertFalse(self.changed(i, fixed), i)

    def test_one_changed_word(self):
        for i in (0, 1, 2, 5, 7, 9, 11, 13, 15, 16, 17, 18, 19, 23):
            for bit in (0, 15, 31):
                self.assertFalse(self.changed(i, 1 << bit), (i, bit))

    def test_any_order(self):
        for a, b in ((16, 17), (17, 18), (16, 18)):
            ws = made_up()
            ws[a], ws[b] = ws[b], ws[a]
            self.assertTrue(self.matches(ws))
        ws = made_up()
        ws[18], ws[19] = ws[19], ws[18]   # (19 isn't one of them)
        self.assertFalse(self.matches(ws))

    def test_cut_short(self):
        # the function's last words aren't there: another function, or the end of memory
        for n in (0, 1, 4, 5, 23):
            self.assertFalse(self.matches(made_up()[:n]), n)

    def test_end_of_a_section(self):
        # read from a program (Dol.words_at): up to the section's last word, and not past it, also
        # when another section follows
        ws = made_up()
        code = b''.join(w.to_bytes(4, 'big') for w in ws)
        dol = Dol(make_dol([(0, 0x80003100, code), (1, 0x80010000, code[:-4]), (7, 0x80100000, code)], entry=0x80003100))
        self.assertTrue(self.shape.at(dol.words_at, 0x80003100))
        self.assertFalse(self.shape.at(dol.words_at, 0x80010000))
        self.assertEqual(dol.words_at(0x80003100 + 4 * 20, 4), tuple(ws[20:]))
        for at, n in ((0x80003104, 24), (0x80003100, 25), (0x80003100 + 4 * 23, 2), (0x80003100 + 4 * 24, 1), (0x800030FC, 1)):
            self.assertIsNone(dol.words_at(at, n), (hex(at), n))

    def test_call_kinds(self):
        # "b" is a bl only, "c" also a bla
        words = [CALL | 0x100 | 2]
        self.assertFalse(CodeShape(1, '0b', code_hash([CALL], '0b')).at(lambda at, n: words, 0))
        self.assertTrue(CodeShape(1, '0c', code_hash([CALL], '0c')).at(lambda at, n: words, 0))

    def test_lists(self):
        self.assertEqual(runs('1h 3-5b'), [(1, 1, 'h'), (3, 5, 'b')])
        self.assertEqual(runs(''), [])
        for bad in ('1', '1q', '5-3h', '3h 3h', '4h 2h', 'h'):
            with self.assertRaises(ValueError):
                runs(bad)
        with self.assertRaises(ValueError):
            code_hash([1, 2], '2h')


if __name__ == '__main__':
    unittest.main()
