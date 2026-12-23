# SPDX-License-Identifier: GPL-3.0-or-later
"""The V810 front end (tools/v810): decoding, finding code, writing it out.

What the instructions DO is checked by recomparch_v810_test (tools/v810_test), which needs a
compiler. All programs here are made up."""

import sys
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent.parent / "v810"))
sys.path.insert(0, str(Path(__file__).resolve().parent.parent / "v810_test"))

import emit_blocks  # noqa: E402
import flow  # noqa: E402
import gen_interp  # noqa: E402
import isa  # noqa: E402
import make_tests  # noqa: E402

BASE = 0x07000000


def program(halves, base=BASE):
    def read_half(addr):
        k = addr - base
        return halves[k // 2] if 0 <= k < 2 * len(halves) and not k & 1 else None
    return read_half


def r(op, reg1, reg2):
    return op << 10 | reg2 << 5 | reg1


def movhi(value, reg1, reg2):
    return [r(0x2F, reg1, reg2), value & 0xFFFF]


def movea(value, reg1, reg2):
    return [r(0x28, reg1, reg2), value & 0xFFFF]


NOP, BR_SELF, JMP_R31 = 0x9A00, 0x8A00, r(0x06, 31, 0)


class Decode(unittest.TestCase):
    def test_known_words(self):
        for h, text in (((0x9A00,), "BF r0, r0 #0x0"), ((0x8BFE,), "BT r0, r0 #0xFFFFFFFE"),
                        ((0x401F | 5 << 5,), "MOV r31, r5 #0xFFFFFFFF"), ((0xBC20, 0x0700), "MOVHI r0, r1 #0x700"),
                        ((0xCC41, 0xFFFC), "LD.W r1, r2 #0xFFFFFFFC"), ((0xF841, 0x1000), "ADDF.S r1, r2"),
                        ((0x7C0B,), "MOVBSU r0, r0"), ((0x6C00,), "ILLEGAL r0, r0")):
            self.assertEqual(isa.decode(*h).text, text)

    def test_length(self):
        for h0 in range(0, 65536, 8):
            self.assertEqual(isa.decode(h0).size, 4 if h0 >= 0xA000 else 2)

    def test_far_branches(self):
        self.assertEqual(isa.decode(0xABFF, 0xFFFE).imm, 0xFFFFFFFE)  # JR 2 back
        self.assertEqual(isa.decode(0xA9FF, 0xFFFE).imm, 0x01FFFFFE)  # as far ahead as it goes


class Flow(unittest.TestCase):
    def test_start_up_jump_through_a_register(self):
        # as at the reset address: two constants make the target
        code = flow.find_code(program(movhi(0x0700, 0, 1) + movea(0x000C, 1, 1) + [r(6, 1, 0), NOP, NOP, BR_SELF]), [BASE])
        self.assertIn(BASE + 0xC, code.leaders)
        self.assertNotIn(BASE + 0xA, code.insns)
        self.assertEqual(code.computed, [])

    def test_constant_with_a_negative_lower_half(self):
        code = flow.find_code(program(movhi(0x0701, 0, 1) + movea(0x8000, 1, 1) + [r(6, 1, 0)] + [NOP] * 0x4000), [BASE])
        self.assertIn(0x07008000, code.leaders)

    def test_call_and_return(self):
        # jal +8 / br . / nop / jmp [r31]
        code = flow.find_code(program([0xAC00, 0x0008, BR_SELF, NOP, JMP_R31]), [BASE])
        self.assertEqual((sorted(code.insns), code.calls, code.returns), ([BASE, BASE + 4, BASE + 8], {BASE + 8}, [BASE + 8]))

    def test_call_through_a_register(self):
        # jal .+4 / add 4, r31 / jmp [r1], with r1 known
        halves = movhi(0x0700, 0, 1) + movea(0x0014, 1, 1) + [0xAC00, 0x0004, r(0x11, 4, 31), r(6, 1, 0), BR_SELF, NOP, JMP_R31]
        code = flow.find_code(program(halves), [BASE])
        self.assertIn(BASE + 0x14, code.calls)
        self.assertIn(BASE + 0x10, code.insns)  # where it comes back

    def test_switch(self):
        # movhi 0x700, r10, r10 / ld.w 0x0C[r10], r10 / jmp [r10] / table of 3 / the three cases / data
        table = BASE + 0xC
        cases = [table + 12, table + 14, table + 16]
        halves = movhi(0x0700, 10, 10) + [r(0x33, 10, 10), 0x000C, r(6, 10, 0), NOP]
        for c in cases:
            halves += [c & 0xFFFF, c >> 16]
        code = flow.find_code(program(halves + [BR_SELF] * 3), [BASE])
        self.assertEqual(code.tables, {table: cases})
        self.assertTrue(set(cases) <= set(code.insns))
        self.assertEqual(code.computed, [])

    def test_unknown_jump_is_reported(self):
        code = flow.find_code(program([r(0x33, 5, 6), 0, r(6, 6, 0)]), [BASE])
        self.assertEqual(code.computed, [BASE + 4])

    def test_goes_on_behind_halt_and_trap(self):
        for h in (0x6800, 0x6003):  # an interrupt ends HALT, a handler comes back from TRAP
            self.assertIn(BASE + 2, flow.find_code(program([h, BR_SELF]), [BASE]).leaders)

    def test_table_ends_where_its_code_begins(self):
        # the word behind the table would pass for one more case: it is the first case's own code
        table = BASE + 0xC
        case = table + 8
        halves = movhi(0x0700, 10, 10) + [r(0x33, 10, 10), 0x000C, r(6, 10, 0), NOP]
        halves += [case & 0xFFFF, case >> 16, (case + 4) & 0xFFFF, case >> 16, case & 0xFFFF, case >> 16, BR_SELF]
        self.assertEqual(flow.find_code(program(halves), [BASE]).tables, {table: [case, case + 4]})

    def test_r30_is_unknown_after_a_division(self):
        for op in (0x08, 0x09, 0x0A, 0x0B):  # MUL, DIV, MULU, DIVU leave a second result there
            halves = movhi(0x0700, 0, 30) + movea(0x0010, 30, 30) + [r(op, 2, 3), r(6, 30, 0), BR_SELF, BR_SELF, BR_SELF]
            code = flow.find_code(program(halves), [BASE])
            self.assertEqual(code.computed, [BASE + 0xA])

    def test_stops_at_the_end_of_the_program(self):
        code = flow.find_code(program([NOP, 0xA000]), [BASE])  # the second half of MOVEA doesn't exist
        self.assertEqual(sorted(code.insns), [BASE])


class Emit(unittest.TestCase):
    def emit(self, *halves):
        return emit_blocks.emit_code(program(list(halves)), [BASE], "t")[0]

    def test_jump_inside_is_a_goto_and_outside_leaves(self):
        self.assertIn("goto L_7000000;", self.emit(BR_SELF))
        self.assertIn("c->pc = 0x7000100u;", self.emit(0xA800, 0x0100))

    def test_register_0_stays_0(self):
        text = self.emit(r(1, 3, 0), r(0, 0, 4), JMP_R31)  # add r3, r0 / mov r0, r4
        self.assertIn("(void)(v810_add(c, 0u, c->r[3]));", text)
        self.assertIn("c->r[4] = 0u;", text)
        self.assertNotIn("c->r[0]", text)

    def test_long_code_is_split(self):
        # the pieces meet at a place something jumps to, and each names only its own bytes
        halves = ([NOP] * 9 + [0x95EE]) * 4 + [BR_SELF]  # four loops of ten, each closed by a BNZ
        text, code = emit_blocks.emit_code(program(halves), [BASE], "t", max_insns=10)
        self.assertEqual(text.count("static void t_"), 5)
        self.assertEqual(len(code.insns), 41)
        self.assertIn("    c->pc = 0x7000014u;\n}", text)

    def test_every_entry_names_its_bytes(self):
        self.assertRegex(self.emit(NOP, BR_SELF), r"\{0x7000000u, t_07000000, 0x7000000u, 4, 0x[0-9A-F]{8}u\}")

    def test_every_form_can_be_written_both_ways(self):
        forms = make_tests.every_form()
        self.assertEqual(len(forms), 92)
        for h in forms.values():
            ctx = gen_interp.InterpCtx(isa.decode(*h))
            gen_interp.emit(ctx.insn, ctx)
            self.assertTrue(ctx.lines)
            self.assertIn("V810_CHECK", self.emit(*h, NOP, NOP))


if __name__ == "__main__":
    unittest.main()
