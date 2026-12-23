# SPDX-License-Identifier: GPL-3.0-or-later
"""The Virtual Boy test programs (tools/vb_test): the small assembler writes what the decoder reads, and the
recompiler finds all code in them."""

import importlib.util
import sys
import unittest
from pathlib import Path

TOOLS = Path(__file__).resolve().parent.parent
FOLDERS = (TOOLS / "vb_test", TOOLS / "v810")
NAMES = ("asm", "programs", "make_programs", "isa", "flow", "semantics", "emit_blocks")


class VbPrograms(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        # other processors' tools have an isa.py and flow.py too: load ours, then put back what was there
        cls.path, cls.kept = list(sys.path), {n: sys.modules.pop(n) for n in NAMES if n in sys.modules}
        sys.path[:0] = [str(f) for f in FOLDERS]
        spec = importlib.util.spec_from_file_location("make_programs", FOLDERS[0] / "make_programs.py")
        cls.make = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(cls.make)
        cls.programs = cls.make.programs
        cls.isa, cls.asm = sys.modules["isa"], sys.modules["asm"]
        cls.flow = sys.modules["flow"]

    @classmethod
    def tearDownClass(cls):
        sys.path[:] = cls.path
        for n in NAMES:
            sys.modules.pop(n, None)
        sys.modules.update(cls.kept)

    def test_every_instruction_comes_back(self):
        rows = [(r[0], r[2] if len(r) > 2 else None) for r in self.isa.OPCODES.values() if r[0] not in ("EXT", "BSTR")]
        for name, kind in rows:
            if kind == "d26":
                continue
            a = self.asm.Asm(0)
            value = {None: None, "s5": -3, "u5": 21, "s16": -1234, "u16": 0xBEEF}[kind]
            # a two-register form and a constant form can share a name: the constant says which
            a.op(name, 7, 9, value)
            h = a.done()
            insn = self.isa.decode(h[0], h[1] if len(h) > 1 else 0)
            self.assertEqual((insn.name, insn.reg2), (name, 9))
            if value is None:
                self.assertEqual(insn.reg1, 7)
            else:
                self.assertEqual(insn.imm, value & 0xFFFFFFFF)
        for name in list(self.isa.EXTENDED.values()) + list(self.isa.BIT_STRINGS.values()):
            a = self.asm.Asm(0)
            a.op(name, 7, 9)
            self.assertEqual(self.isa.decode(*(a.done() + [0])[:2]).name, name)

    def test_addresses(self):
        for value in (0, 0x7FFF, 0x8000, 0x0501FFF0, 0xFFFFFFFF, 0x07008000):
            a = self.asm.Asm(0)
            a.li(5, value)
            hi, lo = self.isa.decode(*a.halves[:2]), self.isa.decode(*a.halves[2:4])
            self.assertEqual(((hi.imm << 16) + lo.imm) & 0xFFFFFFFF, value)
        a = self.asm.Asm(0x07008000)
        a.li(5, "there")
        a.op("JR", to="there")
        a.op("BNZ", to="there")
        a.label("there")
        a.word("there")
        h = a.done()
        hi, lo, jr, b = (self.isa.decode(*h[i:i + 2]) for i in (0, 2, 4, 6))
        self.assertEqual(((hi.imm << 16) + lo.imm) & 0xFFFFFFFF, 0x0700800E)
        self.assertEqual((0x07008008 + jr.imm, 0x0700800C + b.imm, h[7] | h[8] << 16), (0x0700800E,) * 3)

    def test_all_code_is_found(self):
        for name, (rom, entries) in self.programs.build().items():
            code = self.flow.find_code(self.make.reader(rom), entries)
            self.assertEqual((len(rom), code.computed), (0x10000, []), name)
            self.assertFalse([i for i, _ in code.insns.values() if i.name == "ILLEGAL"], name)
            # nothing between the first instruction and the data was left out: code lies without a gap
            main = sorted(a & 0xFFFF for a in code.insns if a & 0xFFFF < 0xFDE0)
            holes = [x for x, y in zip(main, main[1:]) if y - x > 4]
            self.assertLessEqual(len(holes), 1, name)  # "pad" has the table of a switch in its middle
        self.assertEqual(len(self.flow.find_code(self.make.reader(rom), entries).tables), 1)

    def test_cartridge_in_pieces(self):
        for name, (rom, _) in self.programs.build().items():
            again = bytearray(b"\xFF" * len(rom))
            for at, data in self.make.pieces(rom):
                again[at:at + len(data)] = data
            self.assertEqual(bytes(again), rom, name)


if __name__ == "__main__":
    unittest.main()
