# SPDX-License-Identifier: GPL-3.0-or-later
"""Turns V30MZ code that flow.py found into C: recompiled code.

Every instruction is written by semantics.py, the same as the interpreter's, with its bytes, registers and offsets
filled in. Before each one the code asks whether the time is up or an interrupt waits (V30_CHECK), notes where it is
and returns; the interpreter or another function takes over from exactly there. The time it takes to fetch the
program's bytes is counted as they are used, as in the interpreter.

The result is one function per group of instructions that lie together, and a table (address, offset, function, first
byte, how many, CRC-32 of them) by which the program finds it. A function may only be entered while memory holds the
bytes it was made from. While it runs, the bus notices writes to such bytes and switched banks and sets
cpu->code_changed; V30_CHECK then makes it leave.
"""

import re
import sys
import zlib
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent.parent))

from v30mz.flow import find_code  # noqa: E402
from v30mz.isa import address_size  # noqa: E402
from v30mz.semantics import AX, BP, BX, CX, DI, SI, SS, DS, Ctx, emit  # noqa: E402,F401


def _hex(v):
    return "0x%Xu" % v


class BlockCtx(Ctx):
    def __init__(self, insn, offset, labels):
        super().__init__()
        self.insn, self.offset, self.labels = insn, offset, labels
        self.used = insn.prefixes + 1  # bytes read so far
        self.repeats = bool(insn.rep and insn.string)
        self.out("v30_took(c, %d);" % self.used)
        if self.repeats:  # what the interpreter needs to know when it has to go on in the middle
            self.out("c->rep = %d;" % insn.rep)
            self.out("c->over = %d;" % self._over())
            self.out("c->prefixes = %d;" % insn.prefixes)
            self.out("R_%X:" % offset)

    def _over(self):
        return 0 if self.insn.over is None else 1 + self.insn.over

    def _constant(self, name, size):
        v = int.from_bytes(self.insn.data[self.used:self.used + size], "little")
        self.used += size
        self.out("v30_took(c, %d);" % size)
        if name:
            self.out("const uint32_t %s = %s;" % (name, _hex(v)))
            self.out("(void)%s;" % name)
        return v

    def byte(self, name):
        self._constant(name, 1)

    def word(self, name):
        self._constant(name, 2)

    def modrm(self):
        m = self._constant("m", 1)
        mode, rm = m >> 6, m & 7
        base, usual = "0", DS
        if mode != 3 and rm in (2, 3) or (rm == 6 and mode in (1, 2)):
            usual = SS
        if mode != 3 and not (mode == 0 and rm == 6):
            if rm < 4:
                self.idle(1)
                base = "(uint32_t)%s + %s" % (BP if rm & 2 else BX, DI if rm & 1 else SI)
            else:
                base = (SI, DI, BP, BX)[rm - 4]
        # the registers are read before the clocks of the constant pass; none of them changes meanwhile
        size = address_size(m)
        if size:
            v = self._constant(None, size)
            base = "%s + %s" % (base, _hex(v if size == 2 or v < 128 else v | 0xFF00))
        self.out("uint32_t seg = %s, off = (%s) & 0xFFFFu;" % (self.segment(usual), base))
        self.out("(void)seg, (void)off;")

    def odd_address(self):
        if self.insn.modrm >> 6 == 3:
            self.out("v30_odd_address(c, m, %d, &seg, &off);" % self._over())

    def fields(self):
        return (self.insn.field,)

    def segment(self, usual):
        return "c->s[%d]" % (usual if self.insn.over is None else self.insn.over)

    def rep(self):
        return str(self.insn.rep)

    def ip(self):
        return _hex(self.offset + self.used & 0xFFFF)

    def set_ip(self):
        self.out("c->ip = %s;" % self.ip())

    def jump(self, to, distance=None):
        if distance:
            v = self.insn.near
            to = _hex(self.offset + self.insn.size + v & 0xFFFF)
        self.out("c->ip = (uint16_t)(%s);" % to)
        self.out("v30_flush(c);")
        if distance and int(to[:-1], 16) in self.labels:
            self.out("goto L_%X;" % int(to[:-1], 16))
        else:
            self.leave()

    def leave(self):
        self.out("return;")

    def next(self):
        if self.insn.moves_cs:
            self.set_ip()
            self.leave()

    def again(self):
        if self.repeats:
            self.out("if (V30_STOP(c)) {")
            self.out("    c->ip = %s;" % _hex(self.offset + self.insn.prefixes))
            self.out("    return;")
            self.out("}")
            self.out("v30_took(c, 1);")
            self.out("goto R_%X;" % self.offset)

    def end(self):
        if self.repeats:
            self.out("c->rep = c->over = c->prefixes = 0;")


_LEAVES = re.compile(r"^(return|goto \w+);$")


def _groups(insns, leaders, max_insns):
    """insns: address -> (anything, length). Yields lists of addresses that follow each other, in pieces no compiler
    minds. A long one is cut only where execution arrives anyway (tools/cpu8/blocks.py cuts anywhere)."""
    group, end = [], None
    for addr in sorted(insns):
        if group and (addr != end or (len(group) >= max_insns and addr in leaders)):
            yield group
            group = []
        group.append(addr)
        end = addr + insns[addr][1]
    if group:
        yield group


def functions(prefix, code, max_insns=400):
    """Each function of a flow.Code: (name, C text, table rows). A row: address, offset, name, first byte's address, how many
    bytes, their CRC-32."""
    for segment in sorted({s for s, _ in code.insns}):
        insns = {o: (i, i.size) for (s, o), i in code.insns.items() if s == segment}
        leaders = {o for s, o in code.leaders if s == segment}
        for group in _groups(insns, leaders, max_insns):
            out, table = [], []
            first, end = group[0], group[-1] + insns[group[-1]][1]
            crc = zlib.crc32(b"".join(insns[o][0].data for o in group))
            labels = {o for o in group if o in leaders or o == first}
            name = "%s_%04X_%04X" % (prefix, segment, first)
            out.append("static void %s(V30* c)\n{\n    switch (c->ip)\n    {" % name)
            for o in sorted(labels):
                out.append("    case %s: goto L_%X;" % (_hex(o), o))
                table.append(((segment << 4) + o & 0xFFFFF, o, name, (segment << 4) + first & 0xFFFFF, end - first, crc))
            out.append("    default: return;\n    }")
            for o in group:
                insn = insns[o][0]
                ctx = BlockCtx(insn, o, labels)
                emit(insn.op, ctx)
                ctx.end()
                if o in labels:
                    out.append("L_%X:;" % o)
                out.append("    { /* %04X %s */\n        V30_CHECK(%s);" % (o, insn.text, _hex(o)))
                out.extend("        " + line for line in ctx.lines)
                out.append("    }")
            if not _LEAVES.match(ctx.lines[-1]):  # the next instruction is somewhere else (or not found)
                out.append("    c->ip = %s;" % _hex(end & 0xFFFF))
            out.append("}\n")
            yield name, "\n".join(out), table


def emit_code(read_byte, entries, prefix="v30", max_insns=400):
    """C text for all code reachable from `entries`, and what was found (flow.Code)."""
    code = find_code(read_byte, entries)
    out, table = [], []
    for _, text, rows in functions(prefix, code, max_insns):
        out.append(text)
        table += rows
    out.append("static const V30Block %s_blocks[] = {" % prefix)
    for a, o, name, first, size, crc in sorted(table):
        out.append("    {%s, %s, %s, %s, %d, 0x%08Xu}," % (_hex(a), _hex(o), name, _hex(first), size, crc))
    out.append("};")
    return "\n".join(out) + "\n", code
