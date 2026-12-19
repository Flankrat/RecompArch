# SPDX-License-Identifier: GPL-3.0-or-later
"""Tests for tools/dtk_symbols.py: reading a decomp-toolkit symbols.txt (made-up lines).

  python -m unittest discover -s tools/tests      (from the repo root)
"""
import os
import sys
import tempfile
import unittest

sys.path.insert(0, os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
import dtk_symbols   # noqa: E402

SAMPLE = """\
strcpy = .text:0x803FA280; // type:function size:0xC0
fn_80281EE4 = .text:0x80281EE4; // type:function size:0x68
lbl_80406000 = .data:0x80406000; // type:object size:0x10
__ct__Q23ftA = .text:0x00000070; // type:function size:0x18C8 scope:global
fn_91_1938 = .text:0x00001938; // type:function
"""


class DtkSymbolsTest(unittest.TestCase):
    def setUp(self):
        fd, self.path = tempfile.mkstemp(suffix='.txt')
        with os.fdopen(fd, 'w') as fp:
            fp.write(SAMPLE)

    def tearDown(self):
        os.remove(self.path)

    def test_functions_only_with_placeholders_unnamed(self):
        got = dtk_symbols.read_dtk(self.path)
        self.assertEqual(got, [('.text', 0x803FA280, 0xC0, 'strcpy'),
                               ('.text', 0x80281EE4, 0x68, '-'),           # placeholder: start, no name
                               ('.text', 0x70, 0x18C8, '__ct__Q23ftA'),
                               ('.text', 0x1938, 0, '-')])                 # no size given

    def test_apply_names(self):
        funcs = [{'start': 0x803FA280, 'end': 0x803FA340}, {'start': 0x80281EE4, 'end': 0x80281F4C}]
        self.assertEqual(dtk_symbols.apply_names(funcs, {0x803FA280: 'strcpy'}), 1)
        self.assertEqual(funcs[0]['name'], 'strcpy')
        self.assertNotIn('name', funcs[1])


if __name__ == '__main__':
    unittest.main()
