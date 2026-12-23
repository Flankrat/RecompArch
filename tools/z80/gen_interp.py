#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Makes the Z80 interpreter from semantics.py: one C function per instruction and prefix.

    python tools/z80/gen_interp.py <out.inc>

A console includes the file once, after its bus header:
    #define Z80_IMPLEMENT
    #include "my_z80_bus.h"
    #include "z80/z80_ops.h"
    #include "z80_interp.inc"
and calls z80_run(cpu), which runs until cpu->cycles reaches cpu->limit.

The interpreter is the fallback for code the recompiler hasn't seen; the build makes this file, it
isn't kept in the repository.
"""

import argparse
import re
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent.parent))

from z80.isa import PREFIXES, describe  # noqa: E402
from z80.semantics import Ctx, emit, writes_flags  # noqa: E402


class InterpCtx(Ctx):
    def imm(self):
        v = self.temp("z80_rd(c, c->pc)", "n")
        self.out("c->pc++;")
        return v

    def next_pc(self):
        return "c->pc"

    def own_pc(self):
        return "(uint16_t)(c->pc - 2)"  # only the two-byte block instructions ask

    def memory_cb(self):
        ea = self.temp("(%s + (uint32_t)(int32_t)(int8_t)d) & 0xFFFF" % self.pair(2), "ea")
        self.wz(ea)
        self.plain_index()
        return ea

    def jump(self, to):
        self.out("c->pc = (uint16_t)%s;" % (to if isinstance(to, str) else "0x%Xu" % to))
        self.out("return;")

    def halt(self):
        self.out("c->halted = 1;")


def handler(insn):
    ctx = InterpCtx(insn)
    if not writes_flags(insn):
        ctx.out("c->q = 0;")
    emit(insn, ctx)
    text = "\n".join("    " + line for line in ctx.lines)
    return text if re.search(r"\bd\b", text.replace("c->d", "")) else "    (void)d;\n" + text


RUN = """
static void z80_execute(Z80* c)
{
    uint32_t op = z80_fetch(c, c->pc), d;
    c->pc++;
    switch (op)
    {
    case 0xCB:
        op = z80_fetch(c, c->pc);
        c->pc++;
        z80_CB[op](c, 0);
        return;
    case 0xED:
        op = z80_fetch(c, c->pc);
        c->pc++;
        z80_ED[op](c, 0);
        return;
    case 0xDD:
    case 0xFD:
    {
        /* Looked at without a bus access first: a prefix that means nothing is an instruction of its own */
        const uint32_t ix = op == 0xDD, next = Z80_PEEK(c, c->pc);
        if (next != 0xCB && !z80_uses_hl[next])
        {
            c->q = 0;
            c->after_ei = 1; /* no interrupt between it and the next byte */
            return;
        }
        op = z80_fetch(c, c->pc);
        c->pc++;
        if (op != 0xCB)
        {
            (ix ? z80_DD : z80_FD)[op](c, 0);
            return;
        }
        d = z80_rd(c, c->pc);
        c->pc++;
        op = z80_rd(c, c->pc);
        c->pc++;
        z80_idle(c, 2);
        (ix ? z80_DDCB : z80_FDCB)[op](c, d);
        return;
    }
    default:
        z80_main[op](c, 0);
        return;
    }
}

/* One instruction, or one interrupt being taken. */
static void z80_step(Z80* c)
{
    if (z80_interrupt(c))
        return;
    c->after_ei = c->after_ld_a_ir = 0;
    if (c->halted) /* it fetches the next byte again and again without using it */
    {
        z80_fetch_time(c, c->pc);
        return;
    }
    z80_execute(c);
}

/* Runs until c->cycles reaches c->limit (the last instruction may run a little past it). */
static void z80_run(Z80* c)
{
    while (c->cycles < c->limit)
        z80_step(c);
}
"""


def generate():
    from z80.isa import uses_hl
    out = ["/* Made by tools/z80/gen_interp.py. Don't edit: change tools/z80/semantics.py. */"]
    count, bodies = 0, {}
    for prefix in PREFIXES:
        names = []
        for op in range(256):
            insn = describe(prefix, op)
            if (prefix == "" and op in (0xCB, 0xDD, 0xED, 0xFD)) or (prefix in ("DD", "FD") and not uses_hl(op)):
                names.append("0")
                continue
            body = handler(insn)
            if body not in bodies:
                bodies[body] = "z80_op%d" % count
                out.append("/* %s%02X %s */\nstatic void z80_op%d(Z80* c, uint32_t d)\n{\n%s\n}" % (
                    prefix, op, insn.text, count, body))
                count += 1
            names.append(bodies[body])
        out.append("static void (*const z80_%s[256])(Z80*, uint32_t) = {\n%s};" % (
            prefix or "main", ",\n".join(", ".join(names[i:i + 8]) for i in range(0, 256, 8))))
    out.append("static const uint8_t z80_uses_hl[256] = {\n%s};" % ",\n".join(
        ",".join(str(int(uses_hl(op))) for op in range(i, i + 32)) for i in range(0, 256, 32)))
    out.append(RUN)
    return "\n".join(out), count


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("out", help="the file to write")
    a = ap.parse_args()
    text, n = generate()
    Path(a.out).write_text(text, encoding="utf-8", newline="\n")
    print("Z80 interpreter: %d functions, %d KB -> %s" % (n, len(text) // 1024, a.out))


if __name__ == "__main__":
    main()
