#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Makes the 68000 interpreter from semantics.py: one C function per kind of instruction and a
table from the 65,536 opcode words to them.

    python tools/m68k/gen_interp.py <out.inc>

A console includes the file once, after its bus header:
    #define M68K_IMPLEMENT
    #include "my_m68k_bus.h"
    #include "m68k/m68k_ops.h"
    #include "m68k_interp.inc"
and calls m68k_run(cpu), which runs until cpu->cycles reaches cpu->limit.

The interpreter is the fallback for code the recompiler hasn't seen; the build makes this file, it
isn't kept in the repository.
"""

import argparse
import re
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent.parent))

from m68k.isa import Insn, decode  # noqa: E402
from m68k.semantics import Ctx, emit  # noqa: E402


class InterpCtx(Ctx):
    def __init__(self, insn):
        super().__init__(insn)
        self.words = {}

    def field(self, f):
        return "((op >> %d) & %d)" % (f.shift, (1 << f.bits) - 1) if f.shift else "(op & %d)" % ((1 << f.bits) - 1)

    def known(self, f):
        return None

    def opcode(self):
        return "op"

    def next_opcode(self):
        return "c->ird"

    def at(self, k):
        return "(pc + %d)" % k if k else "pc"

    def word(self, k):
        if k not in self.words:
            self.words[k] = "w%d" % k
            self.out("uint32_t w%d = c->irc;" % k)
        return self.words[k]

    def fetch(self, k):
        self.out("c->irc = (uint16_t)m68k_fetch(c, pc + %d);" % (2 * k))

    def refetch(self):
        self.fetch(self.used + 1)

    def finish(self):
        self.out("c->ird = c->irc;")
        self.fetch(self.used + 2)
        self.out("c->pc = pc + %d;" % (2 + 2 * self.used))

    def jump(self, to, fpc=2, undo=None, push=None):
        self.check_target(to, fpc, undo)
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
        self.out("(void)m68k_fetch(c, %s);" % to)

    def stop(self):
        self.out("m68k_set_sr(c, c->irc);")
        self.out("c->stopped = 1;")
        self.idle(4)

    def leave(self):
        self.out("return;")


def handler(insn):
    ctx = InterpCtx(insn)
    emit(insn, ctx)
    text = "\n".join("    " + line for line in ctx.lines)
    head = []
    if "pc" in text.replace("c->pc", ""):
        head.append("    uint32_t pc = c->pc;")
    if not re.search(r"\bop\b", text):
        head.append("    (void)op;")
    return "\n".join(head + [text])


def generate():
    out = ["/* Made by tools/m68k/gen_interp.py. Don't edit: change tools/m68k/semantics.py. */"]
    numbers, table, bodies = {}, [], {}
    for op in range(65536):
        insn = decode(op) or Insn(op, "ILLEGAL")
        n = numbers.get(insn.form)
        if n is None:
            body = handler(insn)
            n = bodies.get(body)
            if n is None:
                n = bodies[body] = len(bodies)
                out.append("/* %04X %s */\nstatic void m68k_op%d(M68k* c, uint32_t op)\n{\n%s\n}" % (op, insn.text, n, body))
            numbers[insn.form] = n
        table.append(n)
    out.append("static void (*const m68k_handlers[%d])(M68k*, uint32_t) = {" % len(bodies))
    out.append(", ".join("m68k_op%d" % i for i in range(len(bodies))) + "};")
    out.append("static const uint16_t m68k_handler_of[65536] = {")
    for i in range(0, 65536, 32):
        out.append(",".join(map(str, table[i:i + 32])) + ",")
    out.append("};")
    out.append("""
/* One instruction, or one interrupt being taken. */
static void m68k_step(M68k* c)
{
    if (!c->halted && m68k_interrupt(c))
        return;
    if (c->stopped || c->halted)
    {
        if (c->cycles < c->limit) /* nothing happens until something else does */
            c->cycles = c->limit;
        return;
    }
    if (c->t)
    {
        c->no_trace = 0;
        m68k_handlers[m68k_handler_of[c->ird]](c, c->ird);
        if (!c->no_trace && !c->halted)
            m68k_trace(c);
        return;
    }
    m68k_handlers[m68k_handler_of[c->ird]](c, c->ird);
}

/* Runs until c->cycles reaches c->limit (the last instruction may run a little past it). */
static void m68k_run(M68k* c)
{
    while (c->cycles < c->limit)
        m68k_step(c);
}
""")
    return "\n".join(out), len(bodies)


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("out", help="the file to write")
    a = ap.parse_args()
    text, n = generate()
    Path(a.out).write_text(text, encoding="utf-8", newline="\n")
    print("68000 interpreter: %d functions, %d KB -> %s" % (n, len(text) // 1024, a.out))


if __name__ == "__main__":
    main()
