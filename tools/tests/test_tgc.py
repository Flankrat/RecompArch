# SPDX-License-Identifier: GPL-2.0-or-later
"""Tests for tools/tgc.py (a disc's programs as DOLs: .dol, .tgc, .elf; telling copies apart)
on made-up programs.

  python -m unittest discover -s tools/tests      (from the repo root)
"""
import os
import struct
import sys
import tempfile
import unittest

sys.path.insert(0, os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
import tgc   # noqa: E402


def make_dol(text, data=(), entry=None, bss=(0, 0)):
    """A DOL from [(address, bytes)] text and data sections."""
    head = bytearray(0x100)
    body = bytearray()
    for slot, (addr, b) in [(i, s) for i, s in enumerate(text)] + [(7 + i, s) for i, s in enumerate(data)]:
        struct.pack_into('>I', head, slot * 4, 0x100 + len(body))
        struct.pack_into('>I', head, 0x48 + slot * 4, addr)
        struct.pack_into('>I', head, 0x90 + slot * 4, len(b))
        body += b
    struct.pack_into('>III', head, 0xD8, bss[0], bss[1], text[0][0] if entry is None else entry)
    return bytes(head + body)


def make_elf(segments, entry):
    """A big-endian 32-bit ELF with PT_LOAD segments [(vaddr, bytes, memsz, executable)]."""
    phoff, phentsize = 0x34, 0x20
    head = bytearray(phoff + phentsize * len(segments))
    head[:6] = b'\x7fELF\x01\x02'
    struct.pack_into('>II', head, 0x18, entry, phoff)
    struct.pack_into('>HH', head, 0x2A, phentsize, len(segments))
    body = bytearray()
    for i, (vaddr, b, memsz, x) in enumerate(segments):
        off = len(head) + len(body)
        struct.pack_into('>8I', head, phoff + i * phentsize, 1, off, vaddr, vaddr, len(b), memsz, 5 if x else 6, 32)
        body += b
    return bytes(head + body)


CODE = bytes(range(256)) * 16          # 4 KiB "code"
DATA = b'\x11' * 512


class ProgramTest(unittest.TestCase):
    def write(self, name, data):
        path = os.path.join(self.dir.name, name)
        with open(path, 'wb') as fp:
            fp.write(data)
        return path

    def setUp(self):
        self.dir = tempfile.TemporaryDirectory()

    def tearDown(self):
        self.dir.cleanup()

    def test_dol(self):
        dol = make_dol([(0x80003100, CODE)], [(0x80010000, DATA)])
        self.assertEqual(tgc.program_of(self.write('a.dol', dol)), dol)

    def test_tgc(self):
        # the DOL at the offset in the header's word 0x1C
        dol = make_dol([(0x80003100, CODE)])
        head = bytearray(0x8000)
        struct.pack_into('>I', head, 0, tgc.TGC_MAGIC)
        struct.pack_into('>II', head, 0x1C, 0x8000, len(dol))
        self.assertEqual(tgc.program_of(self.write('a.tgc', bytes(head) + dol + b'\0' * 64)), dol)

    def test_elf(self):
        elf = make_elf([(0x80003100, CODE, len(CODE), True), (0x80010000, DATA, len(DATA) + 0x100, False)], 0x80003100)
        dol = tgc.program_of(self.write('a.elf', elf))
        self.assertIsNotNone(dol)
        secs = tgc._sections(dol, False)
        self.assertEqual([(a, s) for a, _, s in secs], [(0x80003100, len(CODE)), (0x80010000, len(DATA))])
        self.assertEqual(struct.unpack_from('>II', dol, 0xD8), (0x80010000 + len(DATA), 0x100))   # .bss
        self.assertEqual(dol[secs[0][1]:secs[0][1] + len(CODE)], CODE)

    def test_not_programs(self):
        self.assertIsNone(tgc.program_of(self.write('text.dol', b'just some text, not a program' * 20)))
        # a DOL whose entry point isn't in its code, or whose code isn't in RAM
        self.assertIsNone(tgc.program_of(self.write('b.dol', make_dol([(0x80003100, CODE)], entry=0x80700000))))
        self.assertIsNone(tgc.program_of(self.write('c.dol', make_dol([(0x00003100, CODE)]))))

    def test_copies(self):
        dol = make_dol([(0x80003100, CODE)], [(0x80010000, DATA)])
        # a debug .elf of the same program: one segment for code, a word changed
        changed = bytearray(CODE)
        changed[100:104] = b'\xde\xad\xbe\xef'
        elf = tgc.program_of(self.write('d.elf', make_elf([(0x80003100, bytes(changed), len(CODE), True)], 0x80003100)))
        self.assertTrue(tgc.same_program(elf, dol))
        self.assertNotEqual(tgc.text_hash(elf), tgc.text_hash(dol))
        # another program at the same place
        other = make_dol([(0x80003100, bytes(reversed(CODE)))])
        self.assertFalse(tgc.same_program(other, dol))


if __name__ == '__main__':
    unittest.main()
