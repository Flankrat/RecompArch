#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Makes the V30MZ interpreter from semantics.py: one C function per opcode and the table that finds it.

    python tools/v30mz/gen_interp.py <out.inc>

A console includes the file once, after its bus header:
    #include "my_v30mz_bus.h"
    #include "v30mz/v30mz_ops.h"
    #include "v30mz_interp.inc"
and calls v30_run(cpu), which runs until cpu->cycles reaches cpu->limit. The interpreter is the fallback for code the
recompiler hasn't seen; the build makes this file, it isn't kept in the repository.

The order of one step (sleep, interrupt, prefixes, instruction, trap) follows Core/WS/WsCpu.cpp of MesenCE
(https://github.com/nesdev-org/MesenCE, commit b21adf2), Copyright (C) 2014-2026 Sour, 2026 contributors, GPL-3.0-or-later.
"""

import argparse
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent.parent))

from v30mz.isa import PREFIXES  # noqa: E402
from v30mz.semantics import Ctx, emit  # noqa: E402


class InterpCtx(Ctx):
    def byte(self, name):
        self.out("uint32_t %s = v30_code8(c);" % name)

    def word(self, name):
        self.out("uint32_t %s = v30_code16(c);" % name)

    def modrm(self):
        self.byte("m")
        self.out("uint32_t seg, off;")
        self.out("v30_address(c, m, &seg, &off);")

    def odd_address(self):
        self.out("v30_odd_address(c, m, c->over, &seg, &off);")

    def fields(self):
        return tuple(range(8))

    def segment(self, usual):
        return "v30_segment(c, %d)" % usual

    def rep(self):
        return "c->rep"

    def ip(self):
        return "c->ip"

    def set_ip(self):
        pass

    def jump(self, to, distance=None):
        self.out("c->ip = (uint16_t)(%s);" % to)
        self.out("v30_flush(c);")
        self.leave()

    def leave(self):
        self.out("return;")

    def next(self):
        pass

    def again(self):
        self.out("c->ip--;")


def generate():
    out, names = ["/* Made by tools/v30mz/gen_interp.py. Don't edit: change tools/v30mz/semantics.py. */"], []
    for op in range(256):
        if op in PREFIXES:
            names.append("0")
            continue
        ctx = InterpCtx()
        emit(op, ctx)
        names.append("v30_i%02X" % op)
        out.append("static void v30_i%02X(V30* c)\n{\n%s\n}" % (op, "\n".join("    " + s for s in ctx.lines)))
    out.append("static void (*const v30_table[256])(V30*) = {%s};" % ", ".join(names))
    out.append("""
/* One instruction (one round of a repeated one), with the interrupt that may come before it. */
static void v30_step(V30* c)
{
    uint32_t op;
    if (c->halted && !c->irq)
    {
        /* nothing happens until something else does; bytes are fetched ahead as long as there is room */
        while (c->q_size < 16 && c->cycles < c->limit)
            v30_tick(c);
        if (c->cycles < c->limit)
        {
            c->q_wait = (uint8_t)(c->q_wait + (c->limit - c->cycles));
            c->cycles = c->limit;
        }
        return;
    }
    if (c->irq)
    {
        c->halted = 0;
        if (c->intf && c->quiet_irq != c->cycles)
        {
            const uint32_t vector = V30_VECTOR(c);
            c->ip = (uint16_t)(c->ip - c->prefixes); /* a repeated instruction starts again from its prefixes */
            v30_interrupt(c, vector);
        }
    }
    for (op = v30_code8(c); !v30_table[op]; op = v30_code8(c))
    {
        if (!++c->prefixes) /* 65536 of them: the whole segment holds nothing else. The console would hang; the program mustn't */
        {
            c->rep = c->over = 0;
            return;
        }
        switch (op)
        {
        case 0x26: c->over = 1 + V30_ES; break;
        case 0x2E: c->over = 1 + V30_CS; break;
        case 0x36: c->over = 1 + V30_SS; break;
        case 0x3E: c->over = 1 + V30_DS; break;
        case 0xF2: c->rep = 1; break;
        case 0xF3: c->rep = 2; break;
        default: break; /* LOCK */
        }
    }
    v30_table[op](c);
    if (!c->repeating)
        c->rep = c->over = c->prefixes = 0;
    if (c->tf && c->quiet_trap != c->cycles)
        v30_interrupt(c, 1);
}

/* Runs until c->cycles reaches c->limit (the last instruction may run a little past it). */
static void v30_run(V30* c)
{
    while (c->cycles < c->limit)
        v30_step(c);
}
""")
    return "\n".join(out)


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("out", help="the file to write")
    a = ap.parse_args()
    text = generate()
    Path(a.out).write_text(text, encoding="utf-8", newline="\n")
    print("V30MZ interpreter: %d opcodes, %d KB -> %s" % (256 - len(PREFIXES), len(text) // 1024, a.out))


if __name__ == "__main__":
    main()
