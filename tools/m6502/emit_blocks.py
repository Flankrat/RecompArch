# SPDX-License-Identifier: GPL-3.0-or-later
"""Turns 6502 code that flow.py found into C++: recompiled code.

Every instruction is written by semantics.py, the same as the interpreter's, with its operands
filled in; tools/cpu8/blocks.py puts them into functions with labels and a table. Before each
instruction the code asks whether the time is up, an interrupt follows or the bus has noticed a
change to the program (M6502_CHECK), notes where it is and returns; the interpreter or another
function takes over from exactly there.

Code from a cartridge with banks is written once per place AND address: the same bank mapped
somewhere else has other jump targets and return addresses, so it is other code.
"""

import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent.parent))

from cpu8 import blocks  # noqa: E402

from m6502.flow import Plain, find_code  # noqa: E402
from m6502.semantics import Ctx, emit  # noqa: E402


class BlockCtx(Ctx):
    def __init__(self, insn, addr, read_byte, labels):
        super().__init__(insn)
        self.addr, self.read_byte, self.labels, self.used = addr, read_byte, labels, 0

    def imm(self, last=False):
        at = self.addr + self.used & 0xFFFF
        self.used += 1
        v = self.read_byte(at)
        self.out("m6502_known%s(c, 0x%Xu, 0x%Xu);" % ("_opcode" if self.used == 1 else "", at, v))
        if last:
            self.poll()
        return v

    def next_pc(self):
        return "0x%X" % (self.addr + self.used & 0xFFFF)

    def jump(self, to):
        if isinstance(to, str) and to.startswith("0x"):
            to = int(to, 0)
        if isinstance(to, int):
            if to in self.labels:
                self.out("goto L_%X;" % to)
                return
            to = "0x%Xu" % to
        self.stop(to)

    def call_target(self, lo):
        # Its two pushes may have hit this very instruction, if it lies in the stack
        self.out("if (c->code_changed) {")
        self.jump("(0x%Xu | %s << 8)" % (lo, self.rd(self.next_pc(), "hi", last=True)))
        self.out("}")
        self.jump(self.imm(last=True) << 8 | lo)


def emit_functions(space, entries, prefix="m6502", max_insns=400, bank=None):
    """All code reachable from `entries`: ([(name, C text, its rows of the table)], flow.Code). space: see
    flow.py; or a function address -> byte or None for memory without banks, and `entries` are then
    just addresses. bank(shift, addr): see blocks.groups."""
    if callable(space):
        space, entries = Plain(space), [(0, e) for e in entries]
    code = find_code(space, entries)
    found = []
    for shift in sorted({s for s, _ in code.insns}):
        insns = {a: v for (s, a), v in code.insns.items() if s == shift}
        leaders = {a for s, a in code.leaders if s == shift}

        def lines_of(addr, labels, insns=insns, shift=shift):
            insn, _ = insns[addr]
            ctx = BlockCtx(insn, addr, space.reader(shift, addr), labels)
            ctx.imm()  # the opcode
            emit(insn, ctx)
            return insn.text, ctx.lines

        def read_byte(addr, shift=shift):
            return space.reader(shift, addr)(addr)

        found += blocks.functions("%s_%X" % (prefix, shift & 0xFFFFFFFF), "M6502", insns, leaders, read_byte, lines_of,
                                  max_insns, bank and (lambda a, shift=shift: bank(shift, a)), shift)
    return found, code


def emit_code(space, entries, prefix="m6502", max_insns=400, bank=None):
    """The same as one text with its table, and flow.Code."""
    found, code = emit_functions(space, entries, prefix, max_insns, bank)
    return "\n".join([text for _, text, _ in found] + [""]) + blocks.table(prefix, "M6502", [r for _, _, rows in found for r in rows]), code
