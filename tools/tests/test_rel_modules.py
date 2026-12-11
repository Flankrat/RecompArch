"""Tests of tools/rel_modules.py on the made-up .rel of test_rel_link.py (no game data): the
stand-in link, which instructions read their value from memory, and that the checked hash is
the same wherever the game links the module.

  python -m unittest discover -s tools/tests -v
"""
import os
import struct
import sys
import unittest

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), '..'))
import rel_link  # noqa: E402
import rel_modules  # noqa: E402
from test_rel_link import make_rel  # noqa: E402

TEXT = rel_modules.CANON_BASE + 0x100   # the made-up module's code at the stand-in address


class RelModulesTest(unittest.TestCase):
    def setUp(self):
        self.m, self.dyn, self.masked, self.problems = rel_modules.link_canonical(make_rel())
        self.begin, _, self.img = self.m.code_range()

    def word(self, off):
        return struct.unpack_from('>I', self.img, off)[0]

    def test_stand_in_address(self):
        self.assertEqual(self.begin, TEXT)

    def test_main_dol_values_are_fixed(self):
        # main.dol never moves: its relocations get their real values; an absolute one stays
        # in the hash, a branch (relative: its word depends on where the module is) doesn't,
        # but its target is known, so it isn't read from memory either
        self.assertEqual(self.word(8), 0x48000001 | ((0x80001000 - (TEXT + 8)) & 0x03FFFFFC))
        self.assertEqual(self.word(0x0C), 0x80002000)
        self.assertIn(TEXT + 8, self.masked)
        self.assertNotIn(TEXT + 8, self.dyn)
        self.assertNotIn(TEXT + 0x0C, self.masked)

    def test_own_address_halves_read_from_memory(self):
        self.assertEqual(self.dyn.get(TEXT), 'imm')       # lis  (HA of its .bss)
        self.assertEqual(self.dyn.get(TEXT + 4), 'imm')   # addi (LO)
        self.assertIn(TEXT, self.masked)

    def test_own_branch_is_the_same_anywhere(self):
        # a branch within the module is relative: nothing to fill in
        self.assertNotIn(TEXT + 0x10, self.dyn)
        self.assertNotIn(TEXT + 0x10, self.masked)

    def test_word_in_code_is_reported(self):
        # a 32-bit address in the code itself (+0x14) can't be read as an instruction value
        self.assertIn(TEXT + 0x14, self.masked)
        self.assertTrue(self.problems)

    def test_hash_is_the_same_at_any_address(self):
        want = rel_modules.masked_hash(self.img, self.begin, self.masked)
        for base, bss in ((0x80800000, 0x80900000), (0x8123A940, 0x81300000), (0x90012300, 0x90100000)):
            linked = rel_link.link(make_rel(), base, bss)
            begin, _, img = linked.code_range()
            moved = [a - self.begin + begin for a in self.masked]
            self.assertEqual(rel_modules.masked_hash(img, begin, moved), want, f'at {base:08x}')

    def test_branch_into_another_module(self):
        rel = bytearray(make_rel())
        struct.pack_into('>I', rel, 0x58, 7)   # the first import list now targets module 7
        m, dyn, masked, _ = rel_modules.link_canonical(bytes(rel))
        begin, _, img = m.code_range()
        self.assertEqual(dyn.get(begin + 0x10), 'rel24')   # bl into module 7: target from memory
        self.assertEqual(dyn.get(begin), 'imm')
        # the stand-in target is main.dol's start, so the analysis finds no function there
        w = struct.unpack_from('>I', img, 0x10)[0]
        li = ((w & 0x03FFFFFC) ^ 0x02000000) - 0x02000000
        self.assertEqual((begin + 0x10 + li) & 0xFFFFFFFF, rel_modules.PLACEHOLDER_CALL)


    def test_compressed_module_files(self):
        # Animal Crossing's foresta.rel.szs (Yaz0) and New Super Mario Bros. Wii's .rel.LZ are
        # modules too, named without their compression suffix
        for n in ('foresta.rel.szs', 'd_a_obj.rel.LZ', 'sora.rel'):
            self.assertTrue(rel_modules.is_rel_name(n), n)
        self.assertFalse(rel_modules.is_rel_name('foresta.szs'))
        self.assertEqual(rel_modules.cname('files/foresta.rel.szs'), 'foresta')
        self.assertEqual(rel_modules.long_name('files/foresta.rel.szs'), 'files_foresta')
        self.assertEqual(rel_modules.cname('rels/d_a_obj.rel.LZ'), 'd_a_obj')

    def test_yaz0_module_is_read_decompressed(self):
        # a Yaz0 file of only literal bytes (each group: a header byte 0xFF, then 8 bytes)
        import tempfile
        raw = make_rel()
        raw += b'\0' * (-len(raw) % 8)
        body = b''.join(b'\xff' + raw[i:i + 8] for i in range(0, len(raw), 8))
        yaz = b'Yaz0' + struct.pack('>I', len(raw)) + b'\0' * 8 + body
        with tempfile.TemporaryDirectory() as d:
            with open(os.path.join(d, 'foresta.rel.szs'), 'wb') as f:
                f.write(yaz)
            self.assertEqual(rel_modules.read_file(d, 'foresta.rel.szs'), raw)


if __name__ == '__main__':
    unittest.main()
