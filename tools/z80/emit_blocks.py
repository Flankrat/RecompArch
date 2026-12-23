# SPDX-License-Identifier: GPL-3.0-or-later
"""Turns Z80 code that flow.py found into C++: recompiled code.

Every instruction is written by semantics.py, the same as the interpreter's, with its operands
filled in; tools/cpu8/blocks.py puts them into functions with labels and a table. Before each
instruction the code asks whether the time is up or an interrupt waits (Z80_CHECK), notes where it
is and returns; the interpreter or another function takes over from exactly there.
"""

import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent.parent))

from cpu8 import blocks  # noqa: E402

from z80.flow import find_code  # noqa: E402
from z80.semantics import Ctx, emit, writes_flags  # noqa: E402


class BlockCtx(Ctx):
    def __init__(self, insn, addr, read_byte, labels):
        super().__init__(insn)
        self.addr, self.read_byte, self.labels = addr, read_byte, labels
        self.used = insn.fetches

    def imm(self):
        at = self.addr + self.used & 0xFFFF
        self.used += 1
        self.out("z80_rd_time(c, 0x%Xu);" % at)
        return self.read_byte(at)

    def next_pc(self):
        return "0x%X" % (self.addr + self.used & 0xFFFF)

    def own_pc(self):
        return "0x%X" % self.addr

    def memory_cb(self):
        d = self.imm()
        self.imm()
        self.idle(2)
        ea = self.temp("(%s + %d) & 0xFFFF" % (self.pair(2), d - (0x100 if d & 0x80 else 0)), "ea")
        self.wz(ea)
        self.plain_index()
        return ea

    def jump(self, to):
        if isinstance(to, str) and to.startswith("0x"):
            to = int(to, 0)
        if isinstance(to, int):
            if to in self.labels:
                self.out("goto L_%X;" % to)
                return
            to = "0x%Xu" % to
        self.out("c->pc = (uint16_t)%s;" % to)
        self.out("return;")

    def halt(self):
        self.out("c->halted = 1;")
        self.out("Z80_HERE(0x%Xu);" % (self.addr + 1 & 0xFFFF))
        self.out("return;")


def _lines_of(read_byte, code):
    """What cpu8/blocks.py asks for: the C lines of the instruction at an address."""
    # EI, LD A,I, LD A,R and a DD or FD that means nothing leave a mark that lasts one instruction
    behind_special = set()
    for addr, (insn, length) in code.insns.items():
        if (insn.prefix, insn.op) in (("", 0xFB), ("ED", 0x57), ("ED", 0x5F)) or \
                (insn.prefix in ("DD", "FD") and length == 1):
            behind_special.add(addr + length)

    def lines_of(addr, labels):
        insn, _ = code.insns[addr]
        ctx = BlockCtx(insn, addr, read_byte, labels)
        if addr in labels or addr in behind_special:
            ctx.out("c->after_ei = c->after_ld_a_ir = 0;")
        for k in range(insn.fetches):
            ctx.out("z80_fetch_time(c, 0x%Xu);" % (addr + k & 0xFFFF))
        if not writes_flags(insn):
            ctx.out("c->q = 0;")
        emit(insn, ctx)
        return insn.text, ctx.lines
    return lines_of


def emit_functions(read_byte, code, prefix="z80", max_insns=400):
    """What find_code found, one function after another (cpu8/blocks.py functions)."""
    return blocks.functions(prefix, "Z80", code.insns, code.leaders, read_byte, _lines_of(read_byte, code), max_insns)


def emit_code(read_byte, entries, prefix="z80", max_insns=400):
    """C++ text for all code reachable from `entries`, and what was found (flow.Code)."""
    code = find_code(read_byte, entries)
    text, rows = blocks.write(prefix, "Z80", code.insns, code.leaders, read_byte, _lines_of(read_byte, code), max_insns)
    return text + blocks.table(prefix, "Z80", rows), code
