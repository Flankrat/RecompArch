#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Makes the 6502 interpreter from semantics.py: one C function per opcode.

    python tools/m6502/gen_interp.py <out.inc>

A console includes the file once, after its bus header:
    #define M6502_IMPLEMENT
    #include "my_6502_bus.h"
    #include "m6502/m6502_ops.h"
    #include "m6502_interp.inc"
and calls m6502_run(cpu), which runs until cpu->cycles reaches cpu->limit.

The interpreter is the fallback for code the recompiler hasn't seen; the build makes this file, it
isn't kept in the repository.
"""

import argparse
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent.parent))

from m6502.isa import TABLE  # noqa: E402
from m6502.semantics import Ctx, emit  # noqa: E402


class InterpCtx(Ctx):
    def imm(self, last=False):
        v = self.rd("c->pc", "n", last)
        self.out("c->pc++;")
        return v

    def next_pc(self):
        return "c->pc"

    def jump(self, to):
        self.stop(to)

    def call_target(self, lo):
        self.jump("(%s | %s << 8)" % (lo, self.rd("c->pc", "hi", last=True)))


def handler(insn):
    ctx = InterpCtx(insn)
    emit(insn, ctx)
    return "\n".join("    " + line for line in ctx.lines)


RUN = """
/* One instruction, or the way into an interrupt handler. */
static void m6502_step(M6502* c)
{
    if (c->interrupt)
    {
        (void)m6502_rd(c, c->pc); /* the opcode it doesn't get to run */
        (void)m6502_rd(c, c->pc);
        m6502_enter(c, c->pc, 0x20);
        return;
    }
    if (c->jammed)
    {
        (void)m6502_rd(c, 0xFFFF);
        return;
    }
    {
        const uint32_t op = m6502_rd(c, c->pc);
        c->pc++;
        m6502_ops[op](c);
    }
}

/* Runs until c->cycles reaches c->limit (the last instruction may run a little past it). */
static void m6502_run(M6502* c)
{
    while (c->cycles < c->limit)
        m6502_step(c);
}
"""


def generate():
    out = ["/* Made by tools/m6502/gen_interp.py. Don't edit: change tools/m6502/semantics.py. */"]
    for insn in TABLE:
        out.append("/* %s */\nstatic void m6502_op%02X(M6502* c)\n{\n%s\n}" % (insn.text, insn.op, handler(insn)))
    out.append("static void (*const m6502_ops[256])(M6502*) = {\n%s};" % ",\n".join(
        ", ".join("m6502_op%02X" % op for op in range(i, i + 8)) for i in range(0, 256, 8)))
    out.append(RUN)
    return "\n".join(out)


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("out", help="the file to write")
    a = ap.parse_args()
    text = generate()
    Path(a.out).write_text(text, encoding="utf-8", newline="\n")
    print("6502 interpreter: 256 functions, %d KB -> %s" % (len(text) // 1024, a.out))


if __name__ == "__main__":
    main()
