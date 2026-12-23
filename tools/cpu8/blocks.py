# SPDX-License-Identifier: GPL-3.0-or-later
"""The frame around recompiled code of the processors whose programs are bytes (Z80, SPC700; next
the 6502 and its relatives; the 65816 has a frame of its own): one C++ function per group of instructions that lie together,
a label per place something arrives at, and a table by which the program finds the functions.

A processor's own emitter gives the instructions and the text of each; what the text means is
not this file's business. A function may only be entered while memory holds the bytes it was made
from (their CRC-32 is in the table). While it runs, the bus notices writes to such bytes and
switched banks and sets cpu->code_changed; <CPU>_CHECK then makes it leave.
"""

import zlib


def groups(insns, leaders, max_insns=400):
    """insns: address -> (anything, length). Yields lists of addresses that follow each other, in
    pieces no compiler minds: cut where something arrives if such a place comes in time, else anywhere."""
    group, end = [], None
    for addr in sorted(insns):
        if group and (addr != end or (len(group) >= max_insns and addr in leaders) or
                      len(group) >= 2 * max_insns):
            yield group
            group = []
        group.append(addr)
        end = addr + insns[addr][1]
    if group:
        yield group


def write(prefix, cpu, insns, leaders, read_byte, lines_of, max_insns=400):
    """The C++ text. cpu: "Z80" (the state's type; the macros <CPU>_CHECK(addr) and
    <CPU>_HERE(addr) are its names in capitals). lines_of(addr, labels) -> (comment, C lines)."""
    out, table = [], []
    big = cpu.upper()
    for group in groups(insns, leaders, max_insns):
        first, end = group[0], group[-1] + insns[group[-1]][1]
        crc = zlib.crc32(bytes(read_byte(a) for a in range(first, end)))
        labels = {a for a in group if a in leaders or a == first}
        name = "%s_%04X" % (prefix, first)
        out.append("static void %s(%s* c)\n{\n    switch (c->pc)\n    {" % (name, cpu))
        for a in sorted(labels):
            out.append("    case 0x%Xu: goto L_%X;" % (a, a))
            table.append((a, name, first, end - first, crc))
        out.append("    default: return;\n    }")
        for addr in group:
            comment, lines = lines_of(addr, labels)
            if addr in labels:
                out.append("L_%X:;" % addr)
            out.append("    { /* %04X %s */\n        %s_CHECK(0x%Xu);" % (addr, comment, big, addr))
            out.extend("        " + line for line in lines)
            out.append("    }")
        out.append("    %s_HERE(0x%Xu);\n}\n" % (big, end & 0xFFFF))
    out.append("static const %sBlock %s_blocks[] = {" % (cpu, prefix))
    for a, name, first, size, crc in sorted(table):
        out.append("    {0x%Xu, %s, 0x%Xu, %d, 0x%08Xu}," % (a, name, first, size, crc))
    out.append("};")
    return "\n".join(out) + "\n"
