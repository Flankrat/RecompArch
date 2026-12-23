#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Makes the programs recomparch_z80_test compares recompiled code with the interpreter on.

    python tools/z80_test/make_tests.py <out.inc> [--seed N]

Every instruction the Z80 has appears once, with random operands, in programs that mean
nothing. Nothing in them comes from a game.
"""

import argparse
import random
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent.parent))

from z80 import emit_blocks, isa  # noqa: E402

BASE, PER_PROGRAM = 0x8000, 64


def instruction(rng, prefix, op):
    """Its bytes, with random operands."""
    insn = isa.describe(prefix, op)
    if prefix in ("DDCB", "FDCB"):
        return [int(prefix[:2], 16), 0xCB, rng.randrange(256), op]
    if prefix in ("DD", "FD") and insn.length == 1:
        return [int(prefix, 16)]  # what follows is the next instruction
    head = ([int(prefix, 16)] if prefix else []) + [op]
    tail = [rng.randrange(256) for _ in range(insn.length - len(head))]
    if insn.flow in ("jump", "branch") and op < 0x40:  # JR, DJNZ: near, in this program
        tail = [rng.randrange(-40, 40) & 0xFF]
    elif insn.flow in ("jump", "branch", "call", "call?") and prefix == "":
        tail = [rng.randrange(0xA0), BASE >> 8]
    return head + tail


def programs(seed):
    rng = random.Random(seed)
    picks = [(p, op) for p in isa.PREFIXES for op in range(256) if not (p == "" and op in (0xCB, 0xDD, 0xED, 0xFD))]
    rng.shuffle(picks)
    for n in range(0, len(picks), PER_PROGRAM):
        data, starts = [], []
        for prefix, op in picks[n:n + PER_PROGRAM]:
            starts.append(len(data))
            data += instruction(rng, prefix, op)
        yield data + [0x18, 0xFE], starts  # for good: jump to itself


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("out")
    ap.add_argument("--seed", type=int, default=80)
    a = ap.parse_args()
    out, progs, total = ["/* Made by tools/z80_test/make_tests.py */"], [], 0
    for n, (data, starts) in enumerate(programs(a.seed)):
        def read_byte(addr, data=data):
            return data[addr - BASE] if 0 <= addr - BASE < len(data) else None

        # every other program: enter only at its start, so that code without labels is tried too
        entries = [BASE + k for k in starts] if n % 2 == 0 else [BASE]
        text, code = emit_blocks.emit_code(read_byte, entries, "p%d" % n)
        out.append(text)
        out.append("static const uint8_t p%d_bytes[] = {%s};" % (n, ",".join(map(str, data))))
        out.append("static const uint16_t p%d_starts[] = {%s};" % (n, ",".join("0x%X" % (BASE + k) for k in starts)))
        progs.append("{p%d_bytes, %d, p%d_starts, %d, p%d_blocks, (uint32_t)(sizeof(p%d_blocks) / sizeof(Z80Block))}"
                     % (n, len(data), n, len(starts), n, n))
        total += len(code.insns)
    out.append("static const uint32_t program_base = 0x%X;" % BASE)
    out.append("static const TestProgram programs[] = {\n%s};" % ",\n".join(progs))
    Path(a.out).write_text("\n".join(out) + "\n", encoding="utf-8", newline="\n")
    print("Z80 test programs: %d, %d instructions recompiled -> %s" % (len(progs), total, a.out))


if __name__ == "__main__":
    main()
