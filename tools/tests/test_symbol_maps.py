# SPDX-License-Identifier: GPL-2.0-or-later
"""Tests for tools/symbol_maps.py: reading .map files and checking they fit a main.dol
(made-up maps and a made-up main.dol, no game data).

  python -m unittest discover -s tools/tests      (from the repo root)
"""
import os
import struct
import sys
import tempfile
import unittest

sys.path.insert(0, os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
import symbol_maps   # noqa: E402

BLR, NOP, ADD = 0x4E800020, 0x60000000, 0x7C632214
TEXT = 0x80004000


def make_dol(words):
    """A main.dol with one code section of these words at 0x80004000."""
    hdr = bytearray(0x100)
    struct.pack_into('>I', hdr, 0x00, 0x100)                 # text 0 file offset
    struct.pack_into('>I', hdr, 0x48, TEXT)                  # its address
    struct.pack_into('>I', hdr, 0x90, 4 * len(words))        # its size
    return bytes(hdr) + b''.join(struct.pack('>I', w) for w in words)


# three functions of 4 words, each ending in blr
DOL = make_dol([ADD, ADD, ADD, BLR] * 3)

CW_MAP = """\
.init section layout
  Starting        Virtual
  address  Size   address
  -----------------------
.text section layout
  00000000 000010 80004000  4 first_function \tmain.o
  00000010 000010 80004010  4 second_function \tmain.o
  00000020 000010 80004020  4 zz_80004020_ \tmain.o
  UNUSED   000020 ........ unused_function main.o
.data section layout
  00000000 000010 80100000  8 some_table \tmain.o
"""

DOLPHIN_MAP = """\
.text section layout
80004000 00000010 80004000 0 first_function
80004010 00000010 80004010 0 second_function
"""


class SymbolMapsTest(unittest.TestCase):
    def write(self, text):
        fd, path = tempfile.mkstemp(suffix='.map')
        with os.fdopen(fd, 'w') as fp:
            fp.write(text)
        self.addCleanup(os.remove, path)
        return path

    def test_codewarrior_map(self):
        syms = symbol_maps.read_map(self.write(CW_MAP))
        # code only (the .data line is left out), a placeholder name gives a start, no name
        self.assertEqual(syms, {0x80004000: (0x10, 'first_function'), 0x80004010: (0x10, 'second_function'),
                                0x80004020: (0x10, None)})

    def test_ras_markers_are_not_functions(self):
        # (a CodeWarrior map lists an asm function's entry labels after it, size 0: the OS's
        # __RAS_ markers are not starts, other entry labels, called by the game, are)
        text = CW_MAP.replace(
            "  00000010 000010 80004010  4 second_function \tmain.o\n",
            "  00000010 000010 80004010  4 second_function \tmain.o\n"
            "  00000010 000000 80004010 __RAS_second_begin (entry of second_function) \tmain.o\n"
            "  00000018 000000 80004018 __RAS_second_end (entry of second_function) \tmain.o\n"
            "  0000001c 000000 8000401c _savegpr_29 (entry of second_function) \tmain.o\n")
        syms = symbol_maps.read_map(self.write(text))
        self.assertNotIn(0x80004018, syms)
        self.assertEqual(syms[0x80004010], (0x10, 'second_function'))
        self.assertEqual(syms[0x8000401c], (0, '_savegpr_29'))

    def test_dolphin_map(self):
        syms = symbol_maps.read_map(self.write(DOLPHIN_MAP))
        self.assertEqual(syms[0x80004010], (0x10, 'second_function'))

    def test_fits_this_main_dol(self):
        ok, why = symbol_maps.fits(symbol_maps.read_map(self.write(CW_MAP)), DOL)
        self.assertTrue(ok, why)

    def test_map_of_another_version_is_refused(self):
        # every start 8 bytes off: in the code, but after an add instead of a blr
        shifted = {a + 8: v for a, v in symbol_maps.read_map(self.write(CW_MAP)).items()}
        ok, why = symbol_maps.fits(shifted, DOL)
        self.assertFalse(ok)
        self.assertIn('function starts', why)

    def test_map_outside_the_code_is_refused(self):
        ok, why = symbol_maps.fits({0x80200000: (4, 'x'), 0x80200010: (4, 'y')}, DOL)
        self.assertFalse(ok)


if __name__ == '__main__':
    unittest.main()
