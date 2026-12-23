#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Makes the 65816 interpreter from semantics.py: a C function per opcode and mode (isa.py), the same
one where a mode makes no difference.

    python tools/w65816/gen_interp.py <out.inc>

A console includes the file once, after its bus header:
    #define W65816_IMPLEMENT
    #include "my_65816_bus.h"
    #include "w65816/w65816_ops.h"
    #include "w65816_interp.inc"
and calls w65816_run(cpu), which runs until cpu->cycles reaches cpu->limit.

The interpreter is the fallback for code the recompiler hasn't seen; the build makes this file, it
isn't kept in the repository.
"""

import argparse
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent.parent))

from w65816.isa import INSNS, MODES  # noqa: E402
from w65816.semantics import Ctx, emit  # noqa: E402

AT = "(uint32_t)c->pb << 16 | c->pc"


class InterpCtx(Ctx):
    used = 1  # bytes of the instruction c->pc is past

    def imm(self):
        v = self.value("w65816_rd(c, %s)" % AT, "n")
        self.out("c->pc++;")
        self.used += 1
        return v

    imm_late = imm

    def _pc(self, k):
        """The address k bytes behind the instruction's first one."""
        k -= self.used
        return "c->pc" if k == 0 else "((c->pc %s %d) & 0xFFFFu)" % ("+" if k > 0 else "-", abs(k))

    def next_pc(self):
        return self._pc(self.insn.length)

    def last_pc(self):
        return self._pc(self.insn.length - 1)

    def own_pc(self):
        return self._pc(0)

    def relative(self, d, bits):
        return self.temp("(%s + (uint32_t)(int32_t)(int%d_t)%s) & 0xFFFFu" % (self.next_pc(), bits, d), "to")

    def jump(self, to, bank=None):
        if bank is not None:
            self.out("c->pb = (uint8_t)%s;" % bank)
        self.out("c->pc = (uint16_t)%s;" % to)
        self.out("return;")

    def skip(self):
        self.out("c->pc++;")

    def sleep(self, how):
        self.out("c->%s = 1;" % how)


RUN = """
/* One instruction, one interrupt being taken, or one cycle of sleep. */
static void w65816_step(W65816* c)
{
    uint32_t op;
    if (((c->waiting | c->stopped) && w65816_asleep(c)) || w65816_interrupt(c))
        return;
    op = w65816_rd(c, (uint32_t)c->pb << 16 | c->pc);
    c->pc++;
    w65816_op[c->e ? 4 : W65816_MODE(c)][op](c);
}

/* Runs until c->cycles reaches c->limit (the last instruction may run a little past it). */
static void w65816_run(W65816* c)
{
    while (c->cycles < c->limit)
        w65816_step(c);
}
"""


def handler(insn):
    ctx = InterpCtx(insn)
    emit(insn, ctx)
    return "\n".join("    " + line for line in ctx.lines)


def generate():
    out = ["/* Made by tools/w65816/gen_interp.py. Don't edit: change tools/w65816/semantics.py. */"]
    names, tables = {}, []
    for mode in MODES:
        table = []
        for insn in INSNS[mode]:
            body = handler(insn)
            if body not in names:
                names[body] = "w65816_op%02X_%d" % (insn.op, mode)
                out.append("/* %s */\nstatic void %s(W65816* c)\n{\n%s\n}" % (insn.text, names[body], body))
            table.append(names[body])
        tables.append("{\n%s}" % ",\n".join(", ".join(table[i:i + 8]) for i in range(0, 256, 8)))
    out.append("static void (*const w65816_op[%d][256])(W65816*) = {\n%s};" % (len(MODES), ",\n".join(tables)))
    out.append(RUN)
    return "\n".join(out), len(names)


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("out", help="the file to write")
    a = ap.parse_args()
    text, n = generate()
    Path(a.out).write_text(text, encoding="utf-8", newline="\n")
    print("65816 interpreter: %d functions, %d KB -> %s" % (n, len(text) // 1024, a.out))


if __name__ == "__main__":
    main()
