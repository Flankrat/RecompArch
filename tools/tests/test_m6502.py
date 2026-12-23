# SPDX-License-Identifier: GPL-3.0-or-later
"""The 6502 front end (tools/m6502, tools/cpu8): decoding, finding code, writing it out.

What the instructions DO is checked by recomparch_m6502_test (tools/m6502_test), which needs a
compiler. All programs here are made up."""

import sys
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent.parent))

from cpu8 import blocks  # noqa: E402
from m6502 import emit_blocks, flow, gen_interp, isa  # noqa: E402


def program(base, data):
    return lambda addr: data[addr - base] if 0 <= addr - base < len(data) else None


def find(base, data, *entries):
    return flow.find_code(flow.Plain(program(base, data)), [(0, e) for e in entries or [base]])


def found(code):
    return sorted(a for _, a in code.insns)


class Decode(unittest.TestCase):
    def test_known_bytes(self):
        for data, text, length in (([0x00], "BRK", 1), ([0x20, 1, 2], "JSR abs", 3), ([0x6C, 1, 2], "JMP (abs)", 3),
                                   ([0x4C, 1, 2], "JMP abs", 3), ([0xA2, 1], "LDX #", 2), ([0xB6, 1], "LDX zpy", 2), ([0xBE, 1, 2], "LDX absy", 3),
                                   ([0x96, 1], "STX zpy", 2), ([0x0A], "ASL a", 1), ([0x8A], "TXA", 1), ([0x9A], "TXS", 1), ([0xEA], "NOP", 1),
                                   ([0x91, 1], "STA (zp)y", 2), ([0xA1, 1], "LDA (zpx)", 2), ([0x99, 1, 2], "STA absy", 3), ([0x2C, 1, 2], "BIT abs", 3),
                                   ([0xD0, 1], "BNE rel", 2), ([0x40], "RTI", 1), ([0x3C, 1, 2], "NOP absx", 3), ([0x97, 1], "SAX zpy", 2),
                                   ([0x9F, 1, 2], "SHA absy", 3), ([0x9E, 1, 2], "SHX absy", 3), ([0x9C, 1, 2], "SHY absx", 3), ([0xBB, 1, 2], "LAS absy", 3),
                                   ([0x80, 1], "NOP #", 2), ([0x89, 1], "NOP #", 2), ([0x1A], "NOP", 1), ([0x92], "JAM", 1)):
            insn = isa.decode(program(0, data), 0)
            self.assertEqual((insn.text, insn.length), (text, length))

    def test_the_manual_has_151_opcodes(self):
        self.assertEqual(sum(i.documented for i in isa.TABLE), 151)
        self.assertEqual(sum(i.name == "JAM" for i in isa.TABLE), 12)

    def test_a_cut_off_instruction_is_none(self):
        for data in ([], [0x20, 1], [0xD0], [0x4C]):
            self.assertIsNone(isa.decode(program(0, data), 0))


class Flow(unittest.TestCase):
    def test_follows_jumps_and_calls(self):
        # 100 jsr 109 / 103 bne 100 / 105 jmp 10A / 108 brk / 109 rts / 10A jmp (0)
        code = find(0x100, [0x20, 0x09, 0x01, 0xD0, 0xFB, 0x4C, 0x0A, 0x01, 0x00, 0x60, 0x6C, 0x00, 0x00])
        self.assertEqual(found(code), [0x100, 0x103, 0x105, 0x109, 0x10A])
        self.assertEqual(code.calls, {(0, 0x109)})
        self.assertEqual(code.computed, [(0, 0x10A)])

    def test_branches_reach_128_back_and_127_ahead(self):
        for d, to in ((0x80, 0x1F82), (0x7F, 0x2081), (0xFE, 0x2000)):
            read = program(0x2000, [0xF0, d])
            self.assertEqual(flow.known_target(read, 0x2000, isa.decode(read, 0x2000)), to)

    def test_nothing_goes_on_behind_what_stops(self):
        for stop in (0x00, 0x02, 0x40, 0x60):
            self.assertEqual(found(find(0x200, [0xEA, stop, 0xEA, 0xEA])), [0x200, 0x201])

    def test_an_address_pushed_then_rts(self):
        # lda 0x8011,x  pha  lda 0x800E,x  pha  rts / three lows, three highs of 8020-1, 8021-1, 8022-1
        data = [0xBD, 0x11, 0x80, 0x48, 0xBD, 0x0E, 0x80, 0x48, 0x60] + [0] * 5 + [0x1F, 0x20, 0x21, 0x80, 0x80, 0x80]
        data += [0] * (0x20 - len(data)) + [0x60, 0x60, 0x60]
        code = find(0x8000, data)
        self.assertEqual(found(code), [0x8000, 0x8003, 0x8004, 0x8007, 0x8008, 0x8020, 0x8021, 0x8022])
        self.assertEqual(code.tables, {(0, 0x8008): 3})

    def test_a_table_of_whole_addresses_then_an_indirect_jump(self):
        # lda 0x8010,y  sta 0  lda 0x8011,y  sta 1  jmp (0) / 8020 8022, then something that is no address
        data = [0xB9, 0x10, 0x80, 0x85, 0x00, 0xB9, 0x11, 0x80, 0x85, 0x01, 0x6C, 0x00, 0x00, 0, 0, 0]
        data += [0x20, 0x80, 0x22, 0x80, 0xFF, 0xFF] + [0] * 10 + [0x60, 0x00, 0x60]
        code = find(0x8000, data)
        self.assertEqual(found(code)[-2:], [0x8020, 0x8022])
        self.assertEqual((code.tables, code.computed), ({(0, 0x800A): 2}, []))

    def test_an_indirect_jump_through_fixed_numbers(self):
        # lda #20  sta 2  lda #80  sta 3  jmp (2)
        data = [0xA9, 0x20, 0x85, 0x02, 0xA9, 0x80, 0x85, 0x03, 0x6C, 0x02, 0x00] + [0] * 21 + [0x60]
        self.assertEqual(found(find(0x8000, data))[-1], 0x8020)

    def test_forgets_what_a_call_or_a_calculation_changes(self):
        # as above, but A is changed before it is stored: asl a
        data = [0xA9, 0x20, 0x0A, 0x85, 0x02, 0xA9, 0x80, 0x85, 0x03, 0x6C, 0x02, 0x00] + [0] * 20 + [0x60]
        self.assertEqual(find(0x8000, data).computed, [(0, 0x8009)])
        # lda #20  sta 2  inc 2  lda #80  sta 3  jmp (2)
        data = [0xA9, 0x20, 0x85, 0x02, 0xE6, 0x02, 0xA9, 0x80, 0x85, 0x03, 0x6C, 0x02, 0x00] + [0] * 19 + [0x60]
        self.assertEqual(find(0x8000, data).computed, [(0, 0x800A)])


class Emit(unittest.TestCase):
    def test_jump_inside_is_a_goto(self):
        text, _ = emit_blocks.emit_code(program(0x100, [0xEA, 0xD0, 0xFD, 0x60]), [0x100], "t")
        self.assertIn("goto L_100;", text)
        self.assertRegex(text, r"\{0x100u, 0x100u, t_0_0100, 0x100u, 4, 0x[0-9A-F]{8}u\}")

    def test_everything_can_be_written_both_ways(self):
        for insn in isa.TABLE:
            self.assertTrue(gen_interp.handler(insn))
            emit_blocks.emit_code(program(0x4000, [insn.op, 1, 2, 0x60]), [0x4000], "t")

    def test_long_code_is_cut_where_nothing_arrives(self):
        text, _ = emit_blocks.emit_code(program(0x4000, [0xEA] * 1000 + [0x60]), [0x4000], "t")
        self.assertEqual(text.count("static void t_"), 2)
        insns = {a: (None, 1) for a in range(900)}
        self.assertEqual([len(g) for g in blocks.groups(insns, ())], [800, 100])
        self.assertEqual([len(g) for g in blocks.groups(insns, {10, 450})], [450, 450])  # better where something arrives
        self.assertEqual([len(g) for g in blocks.groups(insns, (), 400, lambda a: a >> 8)], [256, 256, 256, 132])


if __name__ == "__main__":
    unittest.main()
