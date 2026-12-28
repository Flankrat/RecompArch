# SPDX-License-Identifier: GPL-3.0-or-later
"""The Super FX (GSU) recompiler's front (tools/gsu/emit_blocks.py) on hand-made programs the random test never makes.

What the emitted code DOES is checked against MesenCE's Gsu by recomparch_snes_machine_test (GsuLockstep), which needs a
compiler. All programs here are made up."""

import random
import sys
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent.parent))

from gsu import emit_blocks  # noqa: E402


def emit(code, base=0xA000):
    """C text for a program at `base` entered there; bytes past its end read as NOP (01)."""
    return emit_blocks.emit(lambda a: code[a - base] if 0 <= a - base < len(code) else 0x01, [base])


class BehindABranch(unittest.TestCase):
    def test_ibt_behind_a_branch_goes_to_the_interpreter(self):
        # BRA +1 ; IBT R1,#5 (two bytes, behind the branch) ; NOP ; STOP
        out = emit([0x05, 0x02, 0xA1, 0x05, 0x01, 0x00, 0x01])
        # the function leaves before the branch (R15 = A001, the branch byte held), nothing of the IBT is compiled
        self.assertIn("g->r[15] = (uint16_t)(0xA001); g->buf = (uint8_t)(0x05); return;", out)
        self.assertNotIn("IBT", out)

    def test_iwt_behind_a_loop_goes_to_the_interpreter(self):
        # IWT R12,#2 ; IWT R13,#A006 ; top: INC R1 ; LOOP ; IWT R2,#1234 (behind LOOP) ; STOP
        out = emit([0xFC, 2, 0, 0xFD, 0x06, 0xA0, 0xD1, 0x3C, 0xF2, 0x34, 0x12, 0x00, 0x01])
        self.assertIn("g->r[15] = (uint16_t)(0xA008); g->buf = (uint8_t)(0x3C); return;", out)
        self.assertNotIn("IWT R2", out)
        self.assertIn("gsu_00A006", out)         # the loop's top (IWT R13) still gets its own function

    def test_loads_and_stores_behind_a_branch_too(self):
        # ALT1 ; BRA +1 ; LMS R1,(n) (A1 with ALT1) / ALT2 ; BEQ ; SM (F2 with ALT2): any A0-AF/F0-FF byte there
        for code in ([0x3D, 0x05, 0x02, 0xA1, 0x10, 0x00, 0x01], [0x3E, 0x09, 0x03, 0xF2, 0x00, 0x01, 0x00, 0x01]):
            out = emit(code)
            self.assertIn("g->r[15] = (uint16_t)(0xA002)", out)

    def test_one_byte_instructions_behind_a_branch_are_still_compiled(self):
        # WITH R3 ; BRA +1 ; ADD R4 (with R3 pending) ; NOP ; STOP
        out = emit([0x23, 0x05, 0x01, 0x54, 0x01, 0x00, 0x01])
        self.assertIn("BRA +1", out)
        self.assertIn("GSU_AFTER(g, t + 1, gsu_peek(g, t));", out)

    def test_any_bytes_survive(self):
        # the next stage feeds it whole programs, data included: no byte sequence may stop the generator
        rng = random.Random(205)
        for _ in range(300):
            code = [rng.randrange(256) for _ in range(rng.randrange(1, 64))]
            out = emit(code)
            self.assertIn("_blocks[] = {", out)


if __name__ == "__main__":
    unittest.main()
