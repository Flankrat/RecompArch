# SPDX-License-Identifier: GPL-3.0-or-later
"""The R3000A's rules one by one, on short hand-written programs with the result written down here,
not computed: load delay, delay slots, exceptions, partly aligned loads, division. Each runs in the
interpreter and in recompiled code. (The random test only says that the two agree; this says that
what they agree on is right.)

  python -m unittest discover -s tools/tests -p test_mips_rules.py
"""
import os
import re
import struct
import subprocess
import sys
import tempfile
import unittest

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path[:0] = [HERE, os.path.dirname(HERE)]
from test_mips_lockstep import CXX, build        # noqa: E402
from mips import emit, flow, isa                 # noqa: E402

BASE, DATA, STOP = 0x80010000, 0x80100000, 0x0000000D
NOP = 0
A0, V0, V1, T0, T1, RA = 4, 2, 3, 8, 9, 31      # a0 holds DATA when a program starts


def i(op, rs, rt, imm):
    return op << 26 | rs << 21 | rt << 16 | imm & 0xFFFF


def r(funct, rs, rt, rd, sa=0):
    return rs << 21 | rt << 16 | rd << 11 | sa << 6 | funct


def lw(rt, off, rs=A0): return i(0x23, rs, rt, off)
def li(rt, v): return i(0x09, 0, rt, v)
def move(rd, rs): return r(0x21, rs, 0, rd)
def set32(rt, v): return [i(0x0F, 0, rt, v >> 16), i(0x0D, rt, rt, v)]


def mixed_by_command(word):
    """What the test console's coprocessor (mips_bus.h, test_cop2) makes of a command when its registers are 0."""
    x = word
    for _ in range(32):
        x = x * 1664525 & 0xFFFFFFFF
    return x


# name: (program, memory words at DATA, {register: value}, {cop0 register: value})
RULES = {
    'the instruction after a load sees the old value':
        ([li(V0, 5), lw(V0, 0), move(V1, V0), move(T0, V0), STOP], [77], {V0: 77, V1: 5, T0: 77}, {}),
    'a write after a load wins':
        ([lw(V0, 0), li(V0, 5), move(V1, V0), STOP], [77], {V0: 5, V1: 5}, {}),
    'of two loads to one register the first never lands':
        ([li(V0, 5), lw(V0, 0), lw(V0, 4), move(V1, V0), move(T0, V0), STOP], [77, 88], {V1: 5, T0: 88, V0: 88}, {}),
    'a load as the address of the next load':
        ([move(V0, A0), lw(V0, 0), lw(V1, 4, V0), NOP, STOP], [DATA + 0x100, 88], {V0: DATA + 0x100, V1: 88}, {}),
    'a store after a load stores the old value':
        ([li(V0, 5), lw(V0, 0), i(0x2B, A0, V0, 4), lw(V1, 4), NOP, STOP], [77, 0], {V0: 77, V1: 5}, {}),
    'lwl and lwr take each other\'s value without waiting':
        ([li(V0, 0), i(0x22, A0, V0, 4), i(0x26, A0, V0, 1), NOP, STOP], [0x44332211, 0x88776655], {V0: 0x55443322}, {}),
    'lwr alone keeps the top':
        ([i(0x0F, 0, V0, 0xAABB), i(0x0D, V0, V0, 0xCCDD), i(0x26, A0, V0, 3), NOP, STOP], [0x44332211],
         {V0: 0xAABBCC44}, {}),
    'the delay slot runs before the jump':
        ([i(4, 0, 0, 2), li(V0, 1), li(V1, 9), STOP], [], {V0: 1, V1: 0}, {}),
    'the condition is looked at before the delay slot':
        ([li(V0, 0), i(5, V0, 0, 2), li(V0, 1), li(V1, 9), STOP], [], {V0: 1, V1: 9}, {}),
    'a load in the delay slot is late at the target':
        ([li(V0, 5), i(4, 0, 0, 2), lw(V0, 0), STOP, move(V1, V0), move(T0, V0), STOP], [77], {V1: 5, T0: 77}, {}),
    'also in the slot of a jump to a register':
        ([*set32(T0, BASE + 20), li(V0, 5), r(8, T0, 0, 0), lw(V0, 0), move(V1, V0), move(T1, V0), STOP], [77], {V1: 5, T1: 77, V0: 77}, {}),
    'jalr jumps to the old register when it links into it':
        ([i(0x0F, 0, T0, BASE >> 16), i(0x0D, T0, T0, 0x18), r(9, T0, 0, T0), NOP, li(V1, 9), STOP, li(V0, 1), STOP],
         [], {T0: BASE + 0x10, V0: 1, V1: 0}, {}),
    'bltzal links even when it does not jump':
        ([li(V0, 1), i(1, V0, 0x10, 3), NOP, STOP], [], {RA: BASE + 0xC}, {}),
    'overflow leaves the register alone':
        ([li(V1, 3), i(0x0F, 0, V0, 0x7FFF), i(0x0D, V0, V0, 0xFFFF), i(8, V0, V1, 1)], [], {V1: 3},
         {13: 12 << 2, 14: BASE + 12}),
    'the smallest number minus 1 overflows':
        ([i(0x0F, 0, V0, 0x8000), li(V1, 1), r(0x22, V0, V1, T0)], [], {T0: 0}, {13: 12 << 2, 14: BASE + 8}),
    'an exception in a delay slot names the branch':
        ([NOP, i(4, 0, 0, 2), lw(V0, 2), NOP, NOP], [], {V0: 0}, {8: DATA + 2, 13: 4 << 2 | 1 << 31, 14: BASE + 4}),
    'also when the branch is not taken':
        ([NOP, i(5, 0, 0, 2), i(0x29, A0, V0, 1), NOP, NOP], [], {}, {8: DATA + 1, 13: 5 << 2 | 1 << 31, 14: BASE + 4}),
    'a load before an exception still lands':
        ([lw(V0, 0), 0x0000000C], [77], {V0: 77}, {13: 8 << 2, 14: BASE + 4}),
    'a reserved instruction':
        ([0x70000000], [], {}, {13: 10 << 2, 14: BASE}),
    'a coprocessor that is not there':
        ([0x44000000], [], {}, {13: 11 << 2 | 1 << 28, 14: BASE}),
    'status is pushed by an exception':
        ([li(V0, 3), 0x40826000, NOP, 0x0000000C], [], {}, {12: 0xC, 13: 8 << 2}),
    'and popped by rfe':
        ([li(V0, 0x3C), 0x40826000, NOP, 0x42000010, NOP, 0x0000000C], [], {}, {12: 0x3F & (0x3F << 2)}),
    'only the software interrupts of Cause can be written':
        ([li(V0, -1), 0x40826800, NOP, 0x40036800, NOP, STOP], [], {V1: 0x300}, {}),
    'an interrupt the program raises itself comes at once':
        ([li(V0, 0x101), 0x40826000, li(V1, 0x100), 0x40836800, li(T0, 1), li(T1, 1), STOP], [], {T0: 0, T1: 0},
         {12: 0x104, 13: 0x100, 14: BASE + 16}),
    'also when the instruction that raises it sits in a delay slot':
        ([li(V0, 0x101), 0x40826000, li(V1, 0x100), i(4, 0, 0, 2), 0x40836800, STOP, li(T0, 1), li(T1, 1), STOP], [], {T0: 0, T1: 0},
         {12: 0x104, 13: 0x100, 14: BASE + 24}),
    'dividing by zero':
        ([li(V0, 7), r(0x1A, V0, 0, 0), r(0x10, 0, 0, T0), r(0x12, 0, 0, T1), STOP], [], {T0: 7, T1: 0xFFFFFFFF}, {}),
    'dividing a negative number by zero':
        ([li(V0, -7), r(0x1A, V0, 0, 0), r(0x10, 0, 0, T0), r(0x12, 0, 0, T1), STOP], [], {T0: 0xFFFFFFF9, T1: 1}, {}),
    'the one quotient that does not fit':
        ([i(0x0F, 0, V0, 0x8000), li(V1, -1), r(0x1A, V0, V1, 0), r(0x10, 0, 0, T0), r(0x12, 0, 0, T1), STOP], [],
         {T0: 0, T1: 0x80000000}, {}),
    'register 0 stays 0':
        ([li(0, 5), lw(0, 0), r(0x21, A0, 0, 0), move(V0, 0), STOP], [77], {V0: 0}, {}),
    'an interrupt that is masked waits':
        ([li(V0, 1), 0x40826000, li(V1, 0x100), 0x40836800, li(T0, 1), li(T1, 1), STOP], [], {T0: 1, T1: 1},
         {13: 0x100 | 9 << 2, 14: BASE + 24}),
    'a geometry command at an interrupt runs all the same':
        ([*set32(V0, 0x40000101), 0x40826000, li(V1, 0x100), 0x40836800, 0x4A000000, li(T0, 1), STOP], [],
         {T0: 0, 'g0': mixed_by_command(0x4A000000)}, {13: 0x100, 14: BASE + 20}),
    'exceptions go to the start-up vector while Status says so':
        ([*set32(V0, 1 << 22), 0x40826000, NOP, 0x0000000C], [], {'pc': 0xBFC}, {13: 8 << 2}),
    'and else to the usual one':
        ([0x0000000C], [], {'pc': 0x800}, {}),
    'rfe leaves the oldest pair':
        ([*set32(V0, 0x1000003C), 0x40826000, NOP, 0x42000010, NOP, 0x40036000, NOP, STOP], [], {V1: 0x1000003F}, {}),
    'a store into code that comes later in the program is seen':
        # (the store's block ends before the instruction it changes)
        ([*set32(T0, BASE + 32), *set32(T1, li(V0, 2)), i(0x2B, T0, T1, 0), i(4, 0, 0, 2), NOP, STOP, li(V0, 1), STOP], [], {V0: 2}, {}),
    'a load on its way when the function jumped to has been changed':
        # the function's first instruction becomes `move v1, v0`: it must see v0 before the load
        ([*set32(T0, BASE + 40), *set32(T1, move(V1, V0)), i(0x2B, T0, T1, 0), li(V0, 5), 3 << 26 | (BASE + 40) >> 2 & 0x3FFFFFF,
          lw(V0, 0), STOP, STOP, li(V1, 7), STOP], [77], {V1: 5, V0: 77}, {}),
    # two pieces of code that differ only behind a gap no code reaches
    'two overlays with the same beginning, the first':
        ([i(4, 0, 0, 2), NOP, 0xFFFFFFFF, li(V0, 1), STOP], [], {V0: 1}, {}),
    'two overlays with the same beginning, the second':
        ([i(4, 0, 0, 2), NOP, 0xFFFFFFFF, li(V0, 2), STOP], [], {V0: 2}, {}),
    'the last branch wins when one sits in another\'s delay slot':
        # the first jumps to +0x10, whose one instruction runs, then the second's target
        ([i(4, 0, 0, 3), i(4, 0, 0, 5), li(T0, 9), STOP, li(V0, 1), li(T1, 9), STOP, li(V1, 2), STOP], [],
         {V0: 1, V1: 2, T0: 0, T1: 0}, {}),
}


@unittest.skipUnless(CXX, 'no C compiler')
class Rules(unittest.TestCase):
    def test_rules(self):
        with tempfile.TemporaryDirectory() as tmp:
            pieces, files = [], {}
            for n, (words, *_) in enumerate(RULES.values()):
                data = struct.pack(f'<{len(words)}I', *words)
                prog = flow.Program(isa.R3000A, [flow.Piece(BASE, data)], [BASE]).find(scan=False)
                if prog.functions:
                    files.update(emit.write(prog, f'r{n}'))
                    pieces.append(f'X(r{n})')
            out = os.path.join(tmp, 'rules.exe')
            build(files, ['rules.c'], out, tmp, ['-DPIECES=' + ' '.join(pieces)])
            compiled = 0
            for name, (words, memory, registers, cop0) in RULES.items():
                for how in ('interpreter', 'compiled'):
                    with self.subTest(rule=name, how=how):
                        args = [out, how, ','.join(f'{w:x}' for w in words), ','.join(f'{w:x}' for w in memory) or '0']
                        text = subprocess.run(args, capture_output=True, text=True, check=True).stdout
                        got = {k: int(v, 16) for k, v in re.findall(r'(\w+)=(\w+)', text)}
                        for n, want in registers.items():
                            self.assertEqual(f"{got[n if isinstance(n, str) else f'r{n}']:08x}", f'{want:08x}', f'r{n}')
                        for n, want in cop0.items():
                            self.assertEqual(f"{got[f'c{n}']:08x}", f'{want:08x}', f'cop0 r{n}')
                        if how == 'compiled':
                            compiled += got['ran'] - got['interpreted']
            self.assertGreater(compiled, 60)   # (the compiled runs really ran compiled code)


if __name__ == '__main__':
    unittest.main()
