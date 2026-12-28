# SPDX-License-Identifier: GPL-3.0-or-later
"""Turns V810 code that flow.py found into C: recompiled code.

Every instruction is written by semantics.py, the same as the interpreter's, with register numbers
and constants filled in. Around them this file adds a label per place something jumps to, and
before each instruction the question "is the time up, or does an interrupt wait?" (V810_CHECK).
There, and wherever the code goes on somewhere this function doesn't have, it writes down the
address and returns; the interpreter or another function takes over from exactly that point.

The result is one function per group of instructions that lie together, and a table (address,
function, first byte, how many bytes, CRC-32 of them) by which the program finds it. A function
is only entered while memory still holds the bytes it was made from. While it runs, the bus notices writes to such
bytes and sets cpu->code_changed; V810_CHECK then makes it leave before the next instruction.
"""

import re
import zlib

if __package__:  # part of tools/ (tools/vb/recompile.py); else this folder is on the path
    from .flow import find_code
    from .semantics import Ctx, emit
else:
    from flow import find_code
    from semantics import Ctx, emit

_NUMBER = re.compile(r"^0x[0-9A-F]+u$")


def _hex(v):
    return "0x%Xu" % (v & 0xFFFFFFFF)


class BlockCtx(Ctx):
    def __init__(self, insn, addr, labels):
        super().__init__(insn)
        self.addr, self.labels = addr, labels

    def _reg(self, n):
        return "c->r[%d]" % n if n else "0u"

    def reg1(self):
        return self._reg(self.insn.reg1)

    def reg2(self):
        return self._reg(self.insn.reg2)

    def set_reg2(self, expr):
        # register 0 stays 0, but what `expr` does besides (flags, r30) still happens
        self.out("c->r[%d] = %s;" % (self.insn.reg2, expr) if self.insn.reg2 else "(void)(%s);" % expr)

    def imm(self):
        return _hex(self.insn.imm)

    def here(self):
        return _hex(self.addr)

    def after(self):
        return _hex(self.addr + self.insn.size)

    def target(self):
        return _hex(self.addr + self.insn.imm)

    def next(self):
        pass

    def jump(self, to):
        if _NUMBER.match(to) and int(to[2:-1], 16) in self.labels:
            self.out("goto L_%s;" % to[2:-1])
        else:
            self.out("c->pc = %s;" % to)
            self.leave()

    def leave(self):
        self.out("return;")


def _groups(code, max_insns):
    """Instructions that lie together, in pieces no compiler minds."""
    group, end = [], None
    for addr in sorted(code.insns):
        if group and (addr != end or (len(group) >= max_insns and addr in code.leaders)):
            yield group
            group = []
        group.append(addr)
        end = addr + code.insns[addr][0].size
    if group:
        yield group


def functions(prefix, code, max_insns=400):
    """The found code (flow.Code) function by function, by address: (name, C text, its rows of the table)."""
    for group in _groups(code, max_insns):
        out, table = [], []
        first, end = group[0], group[-1] + code.insns[group[-1]][0].size
        data = b"".join(h.to_bytes(2, "little") for a in group for h in code.insns[a][1])
        entry = [a for a in group if a in code.leaders or a == first]
        # a bit string jumps to itself between two rounds
        labels = set(entry) | {a for a in group if code.insns[a][0].name.endswith(("BSU", "BSD"))}
        name = "%s_%08X" % (prefix, first)
        out.append("static void %s(V810* c)\n{\n    switch (c->pc)\n    {" % name)
        for a in entry:
            out.append("    case 0x%Xu: goto L_%X;" % (a, a))
            table.append((a, name, first, end - first, zlib.crc32(data)))
        out.append("    default: return;\n    }")
        for addr in group:
            insn = code.insns[addr][0]
            ctx = BlockCtx(insn, addr, labels)
            emit(insn, ctx)
            if addr in labels:
                out.append("L_%X:;" % addr)
            out.append("    { /* %08X %s */" % (addr, insn.text))
            out.append("        V810_CHECK(0x%Xu);" % addr)
            out.append("        v810_fetch_insn(c, 0x%Xu, %d);" % (addr, insn.size))
            out.extend("        " + line for line in ctx.lines)
            out.append("    }")
        # falling off the end: the next instruction is somewhere else (or not found)
        out.append("    c->pc = %s;\n}\n" % _hex(end))
        yield name, "\n".join(out), table


def emit_code(read_half, entries, prefix="v810", max_insns=400):
    """C text for all code reachable from `entries`, and what was found (flow.Code)."""
    code = find_code(read_half, entries)
    out, table = [], []
    for _, text, rows in functions(prefix, code, max_insns):
        out.append(text)
        table += rows
    out.append("static const V810Block %s_blocks[] = {" % prefix)
    for a, name, first, size, crc in sorted(table):
        out.append("    {0x%Xu, %s, 0x%Xu, %d, 0x%08Xu}," % (a, name, first, size, crc))
    out.append("};")
    return "\n".join(out) + "\n", code
