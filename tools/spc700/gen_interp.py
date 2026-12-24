#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Makes the SPC700 interpreter from semantics.py: one C function per opcode.

    python tools/spc700/gen_interp.py <out.inc>

A console includes the file once, after its bus header:
    #include "my_spc700_bus.h"
    #include "spc700/spc700_ops.h"
    #include "spc700_interp.inc"
and calls spc700_run(cpu), which runs until cpu->cycles reaches cpu->limit.

The interpreter is the fallback for code the recompiler hasn't seen; the build makes this file, it
isn't kept in the repository.
"""

import argparse
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent.parent))

from spc700.isa import INSNS  # noqa: E402
from spc700.semantics import Ctx, emit  # noqa: E402


class InterpCtx(Ctx):
    def imm(self):
        v = self.temp("spc700_rd(c, c->pc)", "n")
        self.out("c->pc++;")
        return v

    def behind(self):
        self.out("spc700_rd_time(c, c->pc);")

    def next_pc(self):
        return "c->pc"

    def relative(self, d):
        return "(c->pc + (uint32_t)(int32_t)(int8_t)%s)" % d

    def jump(self, to):
        self.out("c->pc = (uint16_t)%s;" % (to if isinstance(to, str) else "0x%Xu" % to))
        self.out("return;")

    def stop(self):
        self.out("c->stopped = 1;")


RUN = """
/* One instruction; after SLEEP or STOP two cycles of standing still. */
static void spc700_step(Spc700* c)
{
    uint32_t op;
    if (c->stopped)
    {
        spc700_rd_time(c, c->pc);
        spc700_idle(c, 1);
        return;
    }
    op = spc700_rd(c, c->pc);
    c->pc++;
    spc700_op[op](c);
}

/* Runs until c->cycles reaches c->limit (the last instruction may run a little past it). */
static void spc700_run(Spc700* c)
{
    while (c->cycles < c->limit)
        spc700_step(c);
}
"""


def handler(insn):
    ctx = InterpCtx(insn)
    emit(insn, ctx)
    return "\n".join("    " + line for line in ctx.lines)


def generate():
    out = ["/* Made by tools/spc700/gen_interp.py. Don't edit: change tools/spc700/semantics.py. */"]
    for insn in INSNS:
        out.append("/* %s */\nstatic void spc700_op%02X(Spc700* c)\n{\n%s\n}" % (insn.text.replace("*", ""), insn.op, handler(insn)))
    out.append("static void (*const spc700_op[256])(Spc700*) = {\n%s};" % ",\n".join(
        ", ".join("spc700_op%02X" % op for op in range(i, i + 8)) for i in range(0, 256, 8)))
    out.append(RUN)
    return "\n".join(out)


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("out", help="the file to write")
    a = ap.parse_args()
    text = generate()
    Path(a.out).write_text(text, encoding="utf-8", newline="\n")
    print("SPC700 interpreter: %d KB -> %s" % (len(text) // 1024, a.out))


if __name__ == "__main__":
    main()
