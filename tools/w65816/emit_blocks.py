# SPDX-License-Identifier: GPL-3.0-or-later
"""Turns 65816 code that flow.py found into C++: recompiled code.

Every instruction is written by semantics.py, the same as the interpreter's, with its operands filled in.
Before each one the code asks whether the time is up, an interrupt is to be taken or its own program has
changed (W65816_CHECK), notes where it is and returns; the interpreter or another function takes over there.

The frame differs from tools/cpu8/blocks.py because a place here is an address and a mode: a function holds the
instructions that lie together, in whatever mode, and where one leaves for another mode the next one follows.
"""

import sys
import zlib
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent.parent))

from cpu8.text import signed8  # noqa: E402

from w65816.flow import find_code  # noqa: E402
from w65816.semantics import Ctx, emit  # noqa: E402

GAP = 32   # so many bytes that aren't code (or weren't found) may lie inside a function


class BlockCtx(Ctx):
    def __init__(self, insn, addr, read_byte, labels):
        super().__init__(insn)
        self.addr, self.read_byte, self.labels = addr, read_byte, labels
        self.used = 1
        self.late = None

    def _at(self):
        at = self.addr & 0xFF0000 | self.addr + self.used & 0xFFFF
        self.used += 1
        return at

    def imm(self):
        at = self._at()
        v = self.read_byte(at)
        self.cycle("w65816_rd_time(c, 0x%Xu, 0x%Xu);" % (at, v))
        return v

    def imm_late(self):
        at = self._at()
        v = self.value("w65816_rd(c, 0x%Xu)" % at, "late")
        self.late = v, self.read_byte(at)
        return v

    def next_pc(self):
        return "0x%X" % (self.addr + self.insn.length & 0xFFFF)

    def last_pc(self):
        return "0x%X" % (self.addr + self.insn.length - 1 & 0xFFFF)

    def own_pc(self):
        return self.addr & 0xFFFF

    def relative(self, d, bits):
        return self.addr + self.insn.length + (signed8(d) if bits == 8 else d) & 0xFFFF

    def jump(self, to, bank=None):
        if bank is not None:
            self.out("c->pb = (uint8_t)%s;" % bank)
        if not isinstance(to, int):
            self.out("c->pc = (uint16_t)%s;" % to)
            self.out("return;")
            return
        if isinstance(bank, str):   # JSL's last byte comes after a push, which may have hit it
            bank = self.late[1]
            self.out("if (%s != 0x%Xu) { W65816_HERE(0x%Xu); return; }" % (self.late[0], bank, to))
        key = self.insn.mode << 24 | (self.addr >> 16 if bank is None else bank) << 16 | to
        if key in self.labels:
            self.out("goto L_%X;" % key)
        else:
            self.out("W65816_HERE(0x%Xu);" % to)
            self.out("return;")

    def sleep(self, how):
        self.out("c->%s = 1;" % how)
        self.out("W65816_HERE(%su);" % self.next_pc())
        self.out("return;")


def groups(insns, read_byte, max_insns):
    """Lists of keys that make one function, by address, and the address behind the last byte."""
    group, end = [], 0
    for key in sorted(insns, key=lambda k: (k & 0xFFFFFF, k)):
        at = key & 0xFFFFFF
        if group and (at >> 16 != group[0] >> 16 & 0xFF or at > end + GAP or len(group) >= max_insns or
                      any(read_byte(a) is None for a in range(end, at))):
            yield group, end
            group, end = [], 0
        group.append(key)
        end = max(end, at + insns[key][1])
    if group:
        yield group, end


def functions(prefix, code, read_byte, max_insns=400):
    """One function after another, by address: yields (name, C++ text, its rows: (key, name, first byte, size, CRC-32))."""
    parts = list(groups(code.insns, read_byte, max_insns))
    labels = code.leaders | {g[0] for g, _ in parts}
    for group, _ in parts:                      # whatever isn't simply the next line needs a label
        labels |= {code.next[k] for k, after in zip(group, group[1:] + [None]) if k in code.next and code.next[k] != after}
    for group, end in parts:
        out, table = [], []
        first = group[0] & 0xFFFFFF
        crc = zlib.crc32(bytes(read_byte(a) for a in range(first, end)))
        here = labels.intersection(group)
        name = "%s_%07X" % (prefix, group[0])
        out.append("static void %s(W65816* c)\n{\n    switch (W65816_KEY(c))\n    {" % name)
        for key in sorted(here):
            out.append("    case 0x%Xu: goto L_%X;" % (key, key))
            table.append((key, name, first, end - first, crc))
        out.append("    default: return;\n    }")
        for key, after in zip(group, group[1:] + [None]):
            insn, addr = code.insns[key][0], key & 0xFFFFFF
            ctx = BlockCtx(insn, addr, read_byte, here)
            emit(insn, ctx)
            if key in here:
                out.append("L_%X:;" % key)
            out.append("    { /* %06X %s, mode %d */\n        W65816_CHECK(0x%Xu);" % (addr, insn.text, insn.mode, addr & 0xFFFF))
            out.append("        w65816_rd_time(c, 0x%Xu, 0x%Xu);" % (addr, insn.op))
            out.extend("        " + line for line in ctx.lines)
            succ = code.next.get(key)
            if succ is not None:
                if insn.name in ("PLP", "XCE"):
                    out.append("        W65816_EXPECT(%du, 0x%Xu);" % (succ >> 24, succ & 0xFFFF))
                if succ != after:
                    out.append("        goto L_%X;" % succ if succ in here else "        W65816_HERE(0x%Xu);\n        return;" % (succ & 0xFFFF))
            out.append("    }")
        out.append("}\n")
        yield name, "\n".join(out), table


def write(prefix, code, read_byte, max_insns=400):
    """The C++ text for a flow.Code: its functions and the table of them."""
    made = list(functions(prefix, code, read_byte, max_insns))
    out, table = [text for _, text, _ in made], [row for _, _, rows in made for row in rows]
    out.append("static const W65816Block %s_blocks[] = {" % prefix)
    for key, name, first, size, crc in sorted(table):
        out.append("    {0x%Xu, %s, 0x%Xu, %d, 0x%08Xu}," % (key, name, first, size, crc))
    out.append("};")
    return "\n".join(out) + "\n"


def emit_code(read_byte, entries, prefix="w65816", max_insns=400):
    """C++ text for all code reachable from `entries` (keys), and what was found (flow.Code)."""
    code = find_code(read_byte, entries)
    return write(prefix, code, read_byte, max_insns), code
