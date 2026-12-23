# SPDX-License-Identifier: GPL-3.0-or-later
"""Turns SPC700 code that flow.py found into C++: recompiled code.

Every instruction is written by semantics.py, the same as the interpreter's, with its operands
filled in; tools/cpu8/blocks.py puts them into functions with labels and a table. Before each
instruction the code asks whether the time is up (SPC700_CHECK), notes where it is and returns;
the interpreter or another function takes over from exactly there.
"""

import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent.parent))

from cpu8 import blocks  # noqa: E402
from cpu8.text import signed8  # noqa: E402

from spc700.flow import find_code  # noqa: E402
from spc700.semantics import Ctx, emit  # noqa: E402


class BlockCtx(Ctx):
    def __init__(self, insn, addr, read_byte, labels):
        super().__init__(insn)
        self.addr, self.read_byte, self.labels = addr, read_byte, labels
        self.used = 1
        self.late = None

    def imm(self):
        at = self.addr + self.used & 0xFFFF
        self.used += 1
        self.out("spc700_rd_time(c, 0x%Xu);" % at)
        return self.read_byte(at)

    def imm_late(self):
        at = self.addr + self.used & 0xFFFF
        self.used += 1
        self.late = self.temp("spc700_rd(c, 0x%Xu)" % at, "late"), self.read_byte(at)
        return self.late[1]

    def behind(self):
        self.out("spc700_rd_time(c, 0x%Xu);" % (self.addr + self.used & 0xFFFF))

    def next_pc(self):
        return self.addr + self.insn.length & 0xFFFF

    def relative(self, d):
        return self.addr + self.insn.length + signed8(d) & 0xFFFF

    def jump(self, to):
        if isinstance(to, str) and to.startswith("0x") and to.endswith("u"):
            to = int(to[:-1], 0)
        if self.late:  # DBNZ d,r has changed its own r
            self.out("if (%s != 0x%Xu) {" % self.late)
            self.out("c->pc = (uint16_t)(0x%Xu + (uint32_t)(int32_t)(int8_t)%s);" % (self.next_pc(), self.late[0]))
            self.out("return;")
            self.out("}")
        if isinstance(to, int):
            if to in self.labels:
                self.out("goto L_%X;" % to)
                return
            to = "0x%Xu" % to
        self.out("c->pc = (uint16_t)%s;" % to)
        self.out("return;")

    def stop(self):
        self.out("c->stopped = 1;")
        self.out("SPC700_HERE(0x%Xu);" % self.next_pc())
        self.out("return;")


def emit_functions(read_byte, entries, prefix="spc700", max_insns=400):
    """For all code reachable from `entries`: the C++ text of each function, each one's rows for blocks.table(), and what was
    found (flow.Code)."""
    code = find_code(read_byte, entries)

    def lines_of(addr, labels):
        insn, _ = code.insns[addr]
        ctx = BlockCtx(insn, addr, read_byte, labels)
        ctx.out("spc700_rd_time(c, 0x%Xu);" % addr)
        emit(insn, ctx)
        return insn.text, ctx.lines

    made = list(blocks.functions(prefix, "Spc700", code.insns, code.leaders, read_byte, lines_of, max_insns))
    return [text for _, text, _ in made], [rows for _, _, rows in made], code


def emit_code(read_byte, entries, prefix="spc700", max_insns=400):
    """C++ text for all code reachable from `entries`, and what was found (flow.Code)."""
    text, rows, code = emit_functions(read_byte, entries, prefix, max_insns)
    return "\n".join(text + [""]) + blocks.table(prefix, "Spc700", [r for part in rows for r in part]), code
