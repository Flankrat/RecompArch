#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Makes the HuC6280 interpreter from semantics.py: one C function per opcode.

    python tools/huc6280/gen_interp.py <out.inc>

A console includes the file once, after its bus header:
    #include "my_huc6280_bus.h"
    #include "huc6280/huc6280_ops.h"
    #include "huc6280_interp.inc"
and calls huc6280_step(cpu) for one instruction, then huc6280_interrupt(cpu) if cpu->interrupt is set.

The interpreter is the fallback for code the recompiler hasn't seen; the build makes this file, it
isn't kept in the repository.
"""

import argparse
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent.parent))

from huc6280.isa import TABLE  # noqa: E402
from huc6280.semantics import Ctx, emit  # noqa: E402


class InterpCtx(Ctx):
    def imm(self):
        v = self.rd("c->pc", "n")
        self.out("c->pc++;")
        return v

    def look(self):
        self.out("(void)huc6280_rd(c, c->pc);")

    def next_pc(self):
        return "c->pc"

    def jump(self, to):
        self.stop(to)


def handler(insn):
    ctx = InterpCtx(insn)
    emit(insn, ctx)
    return "\n".join("    " + line for line in ctx.lines)


RUN = """
/* One instruction */
static void huc6280_step(Huc6280* c)
{
    const uint32_t op = huc6280_rd(c, c->pc);
    c->pc++;
    huc6280_ops[op](c);
}
"""


def generate():
    out = ["/* Made by tools/huc6280/gen_interp.py. Don't edit: change tools/huc6280/semantics.py. */"]
    for insn in TABLE:
        out.append("/* %s */\nstatic void huc6280_op%02X(Huc6280* c)\n{\n%s\n}" % (insn.text, insn.op, handler(insn)))
    out.append("static void (*const huc6280_ops[256])(Huc6280*) = {\n%s};" % ",\n".join(
        ", ".join("huc6280_op%02X" % op for op in range(i, i + 8)) for i in range(0, 256, 8)))
    out.append(RUN)
    return "\n".join(out)


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("out", help="the file to write")
    a = ap.parse_args()
    text = generate()
    Path(a.out).write_text(text, encoding="utf-8", newline="\n")
    print("HuC6280 interpreter: 256 functions, %d KB -> %s" % (len(text) // 1024, a.out))


if __name__ == "__main__":
    main()
