# SPDX-License-Identifier: GPL-3.0-or-later
"""Turns 68000 code that flow.py found into C++: recompiled code.

Every instruction is written by semantics.py, the same as the interpreter's, with the register
numbers and program words filled in. Around them this file adds a label per place something jumps
to, and before each instruction the question "is the time up, or does an interrupt wait?"
(M68K_CHECK). There, and wherever the code goes on somewhere this function doesn't have, it writes
down where it stopped (pc and the two words read ahead) and returns; the interpreter or another
function takes over from exactly that point.

The result is one function per group of instructions that lie together, and a table
(address, function, how many bytes, CRC-32 of them) by which the program finds it.

CODE THAT CHANGES. A function may only be entered while memory holds the bytes it was made from:
the CRC-32 is for that check. What happens while it runs is the bus's to notice: when a write
hits a place compiled code came from, or a bank is switched, it calls m68k_code_changed(). The
function then leaves before the next instruction, with the two words the real processor would have
read ahead by then (the old one if it was read before the change, the new one if after), and
the program checks the CRCs again. See M68K_CHECK in runtime/m68k/m68k_blocks.h.
"""

import re
import zlib

from m68k.flow import find_code
from m68k.semantics import Ctx, emit

_NUMBER = re.compile(r"^0x[0-9A-F]+u(?: \+ 0x[0-9A-F]+u)*$")


def _const(expr):
    """The value of C text that is only numbers, else None."""
    if not _NUMBER.match(expr):
        return None
    return sum(int(t.strip()[2:-1], 16) for t in expr.split("+")) & 0xFFFFFFFF


class BlockCtx(Ctx):
    def __init__(self, insn, addr, words, labels, last):
        super().__init__(insn)
        self.last = last    # the function ends behind this instruction
        self.addr, self.words, self.labels = addr, words, labels
        self.finished = False
        self.wrote = False  # has this instruction written to memory yet?

    def field(self, f):
        return str(f.value)

    def known(self, f):
        return f.value

    def out(self, text):
        super().out(text)
        if "m68k_wr" in text or "M68K_TAS" in text or "m68k_exception" in text:
            self.wrote = True

    def temp(self, expr, name="t"):
        v = _const(expr)
        return "0x%Xu" % v if v is not None else super().temp(expr, name)

    def word(self, k):
        return self.words[k - 1]

    def next_opcode(self):
        return "0x%Xu" % self.word(self.used + 1)

    def at(self, k):
        return "0x%Xu" % ((self.addr + k) & 0xFFFFFFFF)

    def fetch_time(self, addr):
        """A program word is read; behind a write, one that may just have been changed."""
        self.out("m68k_fetch_time%s(c, %s);" % ("_after_write" if self.wrote else "", addr))

    def fetch(self, k):
        self.fetch_time(self.at(2 * k))

    def refetch(self):
        self.fetch(self.used + 1)

    def finish(self):
        self.finished = True
        if not self.last:
            self.fetch(self.used + 2)
            return
        # The word two ahead belongs to code this function doesn't have. It is read for good, now: this
        # instruction may still change it in memory, but the processor has it already.
        self.out("m68k_fetch_behind(c, %s);" % self.at(2 * self.used + 4))

    def note_opcode(self):
        self.out("c->ird = %s;" % (self.next_opcode() if self.finished else self.opcode()))

    def jump(self, to, fpc=2, undo=None, push=None):
        self.check_target(to, fpc, undo)
        v = _const(to)
        if v is not None and v in self.labels:
            self.fetch_time("0x%Xu" % v)
            if push is not None:
                self.push_long(push, 2)
            self.fetch_time("0x%Xu" % ((v + 2) & 0xFFFFFFFF))
            self.out("goto L_%X;" % v)
            return
        if push is None:
            self.out("m68k_jump(c, %s);" % to)
        else:
            self.out("c->pc = %s;" % to)
            self.out("c->ird = (uint16_t)m68k_fetch(c, %s);" % to)
            self.push_long(push, 2)
            self.out("c->irc = (uint16_t)m68k_fetch(c, %s + 2);" % to)
        self.leave()

    def wasted_fetch(self, to):
        self.check_target(to, 2)
        self.fetch_time(to)

    def stop(self):
        self.out("m68k_set_sr(c, 0x%Xu);" % self.word(1))
        self.out("c->stopped = 1;")
        self.idle(4)
        self.out("M68K_HERE(0x%Xu, 0x%Xu, 0x%Xu);" % (self.addr, self.insn.op, self.word(1)))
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
        end = addr + 2 * len(code.insns[addr][1])
    if group:
        yield group


def emit_functions(read_word, code, prefix="m68k", max_insns=400):
    """What find_code found, one function after another: yields (name, C text, its lines for the table:
    [(address, name, first byte, size, CRC-32)])."""
    for group in _groups(code, max_insns):
        out, table = [], []
        first = group[0]
        last_insn, last_words = code.insns[group[-1]]
        size = group[-1] + 2 * len(last_words) + 2 - first  # with the word read ahead
        data = b"".join(read_word(first + k).to_bytes(2, "big") for k in range(0, size, 2))
        labels = [a for a in group if a in code.leaders or a == first]
        name = "%s_%06X" % (prefix, first)
        out.append("static void %s(M68k* c)\n{\n    switch (c->pc)\n    {" % name)
        for a in labels:
            out.append("    case 0x%Xu: goto L_%X;" % (a, a))
            table.append((a, name, first, size, zlib.crc32(data)))
        out.append("    default: return;\n    }")
        for n, addr in enumerate(group):
            insn, words = code.insns[addr]
            ctx = BlockCtx(insn, addr, words, set(labels), n == len(group) - 1)
            emit(insn, ctx)
            if addr in labels:
                out.append("L_%X:;" % addr)
            out.append("    { /* %06X %s */" % (addr, insn.text))
            out.append("        M68K_CHECK(0x%Xu, 0x%Xu, 0x%Xu);" % (addr, insn.op, words[0]))
            out.extend("        " + line for line in ctx.lines)
            out.append("    }")
        # falling off the end: the next instruction is somewhere else (or not found)
        end = group[-1] + 2 * len(last_words)
        out.append("    m68k_end_of_code(c, 0x%Xu, 0x%Xu);\n}\n" % (end, last_words[-1]))
        yield name, "\n".join(out), table


def emit_code(read_word, entries, prefix="m68k", max_insns=400):
    """C++ text for all code reachable from `entries`, and what was found (flow.Code)."""
    code = find_code(read_word, entries)
    out, table = [], []
    for _, text, rows in emit_functions(read_word, code, prefix, max_insns):
        out.append(text)
        table += rows
    out.append("static const M68kBlock %s_blocks[] = {" % prefix)
    for a, name, first, size, crc in sorted(table):
        out.append("    {0x%Xu, %s, 0x%Xu, %d, 0x%08Xu}," % (a, name, first, size, crc))
    out.append("};")
    return "\n".join(out) + "\n", code
