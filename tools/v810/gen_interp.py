#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Makes the V810 interpreter from semantics.py: one C function per kind of instruction and the
tables that find it.

    python tools/v810/gen_interp.py <out.inc>

A console includes the file once, after its bus header:
    #include "my_v810_bus.h"
    #include "v810/v810_ops.h"
    #include "v810_interp.inc"
and calls v810_run(cpu), which runs until cpu->cycles reaches cpu->limit.

The interpreter is the fallback for code the recompiler hasn't seen; the build makes this file, it
isn't kept in the repository.
"""

import argparse
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))

import isa  # noqa: E402
from semantics import Ctx, emit  # noqa: E402

IMM = {
    "s5": "((uint32_t)((int32_t)(op << 27) >> 27))", "u5": "(op & 31)", "s16": "((uint32_t)(int32_t)(int16_t)w)",
    "u16": "w", "d9": "((uint32_t)((int32_t)(op << 23) >> 23) & ~1u)",
    "d26": "((uint32_t)((int32_t)(op << 22) >> 6) | (w & 0xFFFEu))",
}


class InterpCtx(Ctx):
    def reg1(self):
        return "c->r[op & 31]"

    def reg2(self):
        return "c->r[op >> 5 & 31]"

    def set_reg2(self, expr):
        self.out("c->r[op >> 5 & 31] = %s;" % expr)
        self.out("c->r[0] = 0;")

    def imm(self):
        return IMM[self.insn.kind]

    def here(self):
        return "c->pc"

    def after(self):
        return "(c->pc + %d)" % self.insn.size

    def target(self):
        return "c->pc + " + self.imm()

    def next(self):
        self.out("c->pc += %d;" % self.insn.size)

    def jump(self, to):
        self.out("c->pc = %s;" % to)
        self.leave()

    def leave(self):
        self.out("return;")


def generate():
    out = ["/* Made by tools/v810/gen_interp.py. Don't edit: change tools/v810/semantics.py. */"]
    names = {}

    def handler(h0, h1=0):
        insn = isa.decode(h0, h1)
        if insn.form not in names:
            ctx = InterpCtx(insn)
            emit(insn, ctx)
            names[insn.form] = "v810_i%d" % len(names)
            out.append("/* %s */\nstatic void %s(V810* c, uint32_t op, uint32_t w)\n{\n    (void)op, (void)w;\n%s\n}" % (
                insn.text.split(" r")[0], names[insn.form], "\n".join("    " + s for s in ctx.lines)))
        return names[insn.form]

    def table(name, entries):
        out.append("static void (*const %s[%d])(V810*, uint32_t, uint32_t) = {%s};" % (
            name, len(entries), ", ".join(entries)))

    main = [handler(k << 9) for k in range(128)]  # by the upper seven bits: Bcond uses one more
    bits = [handler(0x1F << 10 | k) for k in range(32)]
    extended = [handler(0x3E << 10, k << 10) for k in range(64)]
    table("v810_main", main)
    table("v810_bit_strings", bits)
    table("v810_extended", extended)
    out.append("""
/* One instruction, or one exception from outside being taken. */
static void v810_step(V810* c)
{
    uint32_t op, w = 0;
    if (!c->fatal && v810_irq_ready(c))
    {
        v810_fetch_time(c, c->pc, 0); /* the instruction it comes in front of was being fetched (Beetle) */
        (void)v810_interrupt(c);
        return;
    }
    if ((c->halted && V810_HALT_STOPS(c)) || c->fatal)
    {
        if (c->cycles < c->limit) /* nothing happens until something else does */
            c->cycles = c->limit;
        return;
    }
    if ((c->psw & V810_AE) && c->pc == c->adtre)
    {
        v810_raise(c, 0xFFC0, 0xFFFFFFC0u, c->pc);
        return;
    }
    op = V810_FETCH(c, c->pc);
    if (op >> 10 >= 0x28)
        w = V810_FETCH(c, c->pc + 2);
    v810_fetch_insn(c, c->pc, op >> 10 >= 0x28 ? 4 : 2);
    if (op >> 10 == 0x1F)
        v810_bit_strings[op & 31](c, op, w);
    else if (op >> 10 == 0x3E)
        v810_extended[w >> 10](c, op, w);
    else
        v810_main[op >> 9](c, op, w);
}

/* Runs until c->cycles reaches c->limit (the last instruction may run a little past it). */
static void v810_run(V810* c)
{
    while (c->cycles < c->limit)
        v810_step(c);
}
""")
    return "\n".join(out), len(names)


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("out", help="the file to write")
    a = ap.parse_args()
    text, n = generate()
    Path(a.out).write_text(text, encoding="utf-8", newline="\n")
    print("V810 interpreter: %d functions, %d KB -> %s" % (n, len(text) // 1024, a.out))


if __name__ == "__main__":
    main()
