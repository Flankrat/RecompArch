# SPDX-License-Identifier: GPL-3.0-or-later
"""Turns HuC6280 code that flow.py found into C: recompiled code.

Every instruction is written by semantics.py, the same as the interpreter's, with its operands filled in;
tools/cpu8/blocks.py puts them into functions with labels and a table. Before each instruction the code asks whether the
time is up, somebody asks for an interrupt or the program has mapped its bank away (HUC6280_CHECK), notes where it is and
returns; the interpreter or another function takes over from exactly there.

Code is written once per place AND address: the same bank mapped somewhere else has other jump targets and return
addresses, so it is other code.
"""

import re
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent.parent))

from cpu8 import blocks  # noqa: E402

from huc6280.flow import find_code, reader  # noqa: E402
from huc6280.semantics import Ctx, emit  # noqa: E402

_KNOWN = re.compile(r"huc6280_known\(c, 0x([0-9A-F]+)u, (\d+)\);$")


class BlockCtx(Ctx):
    def __init__(self, insn, addr, read_byte, labels):
        super().__init__(insn)
        self.addr, self.read_byte, self.labels, self.used = addr, read_byte, labels, 0

    def _known(self, at):
        """A read whose value was known when this was compiled; reads that follow each other become one call."""
        k = len(self.lines) - 1
        while k >= 0 and "c->t" in self.lines[k]:  # (the T flag's lines have nothing to do with reads)
            k -= 1
        m = _KNOWN.match(self.lines[k]) if k >= 0 else None
        if m and int(m[1], 16) + int(m[2]) == at:
            self.lines[k] = "huc6280_known(c, 0x%su, %d);" % (m[1], int(m[2]) + 1)
        else:
            self.out("huc6280_known(c, 0x%Xu, 1);" % at)

    def imm(self):
        at = self.addr + self.used
        self.used += 1
        self._known(at)
        return self.read_byte(at)

    def look(self):
        at = self.addr + self.used & 0xFFFF
        if self.read_byte(at) is None:  # in the next window: whatever is mapped there
            self.out("(void)huc6280_rd(c, 0x%Xu);" % at)
        else:
            self._known(at)

    def next_pc(self):
        return "0x%X" % (self.addr + self.used & 0xFFFF)

    def jump(self, to):
        if isinstance(to, int):
            if to in self.labels:
                self.out("goto L_%X;" % to)
                return
            to = "0x%Xu" % to
        self.stop(to)


def emit_functions(card, entries, prefix="huc6280", max_insns=400):
    """All code reachable from `entries` (see flow.find_code): ([(name, C text, its rows of the table)], flow.Code)."""
    code = find_code(card, entries)
    found, by_shift = [], {}
    for (shift, addr), v in code.insns.items():
        by_shift.setdefault(shift, {})[addr] = v
    for shift, insns in sorted(by_shift.items()):
        leaders = {a for s, a in code.leaders if s == shift}

        def lines_of(addr, labels, insns=insns, shift=shift):
            insn, _ = insns[addr]
            ctx = BlockCtx(insn, addr, reader(card, shift, addr), labels)
            ctx.imm()  # the opcode
            emit(insn, ctx)
            return insn.text, ctx.lines

        def read_byte(addr, shift=shift):
            return reader(card, shift, addr)(addr)

        found += blocks.functions("%s_%X" % (prefix, shift & 0xFFFFFFFF), "Huc6280", insns, leaders, read_byte, lines_of,
                                  max_insns, lambda a: a >> 13, shift)
    return found, code


def emit_code(card, entries, prefix="huc6280", max_insns=400):
    """The same as one text with its table, and flow.Code."""
    found, code = emit_functions(card, entries, prefix, max_insns)
    return "\n".join([text for _, text, _ in found] + [""]) + blocks.table(prefix, "Huc6280", [r for _, _, rows in found for r in rows]), code
