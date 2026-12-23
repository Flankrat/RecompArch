# SPDX-License-Identifier: GPL-3.0-or-later
"""The frame around recompiled code of the processors whose programs are bytes (Z80, 6502, SPC700;
the 65816 has a frame of its own): one C++ function per group of instructions that lie together,
a label per place something arrives at, and a table by which the program finds the functions.

A processor's own emitter gives the instructions and the text of each; what the text means is
not this file's business. A function may only be entered while memory holds the bytes it was made
from (their CRC-32 is in the table). While it runs, the bus notices writes to such bytes and
switched banks and sets cpu->code_changed; <CPU>_CHECK then makes it leave.
"""

import zlib


def groups(insns, max_insns=400, bank=None):
    """insns: address -> (anything, length). Yields lists of addresses that follow each other, in
    pieces no compiler minds. bank(addr): a number that changes where another bank of the cartridge
    begins; a piece never reaches over such a border, since the two may not be mapped together."""
    group, end = [], None
    for addr in sorted(insns):
        if group and (addr != end or len(group) >= max_insns or (bank and bank(addr) != bank(group[0]))):
            yield group
            group = []
        group.append(addr)
        end = addr + insns[addr][1]
    if group:
        yield group


def functions(prefix, cpu, insns, leaders, read_byte, lines_of, max_insns=400, bank=None, shift=None):
    """One function after another: yields (name, C++ text, its rows for table()).
    cpu: "Z80" (the state's type; the macros <CPU>_CHECK(addr) and <CPU>_HERE(addr) are its names in
    capitals). An address is in `leaders` if execution arrives there; a function can also be entered
    at its first one. lines_of(addr, labels) -> (comment, C lines). bank: see groups(). shift: for
    code from a cartridge with banks, its place there minus its address.
    A row: (address, name, first byte, size, CRC-32), with a shift (address, place, name, ...)."""
    big = cpu.upper()
    for group in groups(insns, max_insns, bank):
        out, rows = [], []
        first, end = group[0], group[-1] + insns[group[-1]][1]
        crc = zlib.crc32(bytes(read_byte(a) for a in range(first, end)))
        labels = {a for a in group if a in leaders or a == first}
        name = "%s_%04X" % (prefix, first)
        out.append("static void %s(%s* c)\n{\n    switch (c->pc)\n    {" % (name, cpu))
        for a in sorted(labels):
            out.append("    case 0x%Xu: goto L_%X;" % (a, a))
            rows.append(((a,) if shift is None else (a, a + shift)) + (name, first, end - first, crc))
        out.append("    default: return;\n    }")
        for addr in group:
            comment, lines = lines_of(addr, labels)
            if addr in labels:
                out.append("L_%X:;" % addr)
            out.append("    { /* %04X %s */\n        %s_CHECK(0x%Xu);" % (addr, comment, big, addr))
            out.extend("        " + line for line in lines)
            out.append("    }")
        out.append("    %s_HERE(0x%Xu);\n}\n" % (big, end & 0xFFFF))
        yield name, "\n".join(out), rows


def write(*args, **more):
    """The C++ text of all functions, and their rows for table() (parameters: see functions)."""
    made = list(functions(*args, **more))
    return "\n".join([text for _, text, _ in made] + [""]), [row for _, _, rows in made for row in rows]


def table(prefix, cpu, rows):
    """The table of a program's functions, from the rows of each of its parts."""
    out = ["static const %sBlock %s_blocks[] = {" % (cpu, prefix)]
    for *where, name, first, size, crc in sorted(rows):
        out.append("    {%s, %s, 0x%Xu, %d, 0x%08Xu}," % (", ".join("0x%Xu" % w for w in where), name, first, size, crc))
    return "\n".join(out + ["};"]) + "\n"
