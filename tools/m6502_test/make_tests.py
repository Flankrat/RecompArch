#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Makes the programs recomparch_m6502_test compares recompiled code with the interpreter on.

    python tools/m6502_test/make_tests.py <out.inc> [--seeds N...]

Every opcode appears once per seed, with random operands, in programs that mean nothing.
Nothing in them comes from a game.
"""

import argparse
import random
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent.parent))

from m6502 import emit_blocks, isa  # noqa: E402

BASE, PER_PROGRAM = 0x8000, 32


def instruction(rng, op):
    """Its bytes, with random operands."""
    insn = isa.TABLE[op]
    tail = [rng.randrange(256) for _ in range(insn.length - 1)]
    if insn.mode == "rel":  # near, in this program
        tail = [rng.randrange(-30, 30) & 0xFF]
    elif insn.flow in ("jump", "call") or (len(tail) == 2 and rng.randrange(6) == 0):  # the others may write to it
        tail = [rng.randrange(0x50), BASE >> 8]
    return [op] + tail


def programs(rng):
    """(base, bytes, starts)"""
    picks = list(range(256))
    rng.shuffle(picks)
    picks.sort(key=lambda op: isa.TABLE[op].name == "JAM")  # those stop everything: the last program
    for n in range(0, len(picks), PER_PROGRAM):
        data, starts = [], []
        for op in picks[n:n + PER_PROGRAM]:
            starts.append(len(data))
            data += instruction(rng, op)
        yield BASE, data + [0x4C, 0x00, BASE >> 8], starts
    # a long one: more than one function, cut where nothing arrives
    calm = [op for op in picks if isa.TABLE[op].flow == "next"]
    data = [b for _ in range(500) for b in instruction(rng, rng.choice(calm))]
    yield BASE, data + [0x4C, 0x00, BASE >> 8], [0]


STACK = 0x1F0, [0x20, 0x34, 0x12, 0xEA, 0x4C, 0xF0, 0x01], [0]  # a JSR whose pushes can hit itself
# JMP (xxFF) reads the address's second byte from the start of the same page
POINTERS = [(BASE, [0x6C, 0xFF, page], [0]) for page in (0x02, BASE >> 8, 0xFF)]


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("out")
    ap.add_argument("--seeds", type=int, nargs="+", default=[1, 2, 3, 4])
    a = ap.parse_args()
    out, progs, total = ["/* Made by tools/m6502_test/make_tests.py */"], [], 0
    made = [p for seed in a.seeds for p in programs(random.Random(seed))] + [STACK] + POINTERS
    for n, (base, data, starts) in enumerate(made):
        def read_byte(addr, data=data, base=base):
            return data[addr - base] if 0 <= addr - base < len(data) else None

        # every other program: enter only at its start, so that code without labels is tried too
        entries = [base + k for k in starts] if n % 2 == 0 else [base]
        text, code = emit_blocks.emit_code(read_byte, entries, "p%d" % n)
        out.append(text)
        out.append("static const uint8_t p%d_bytes[] = {%s};" % (n, ",".join(map(str, data))))
        out.append("static const uint16_t p%d_starts[] = {%s};" % (n, ",".join("0x%X" % (base + k) for k in starts)))
        progs.append("{0x%X, p%d_bytes, %d, p%d_starts, %d, p%d_blocks, (uint32_t)(sizeof(p%d_blocks) / sizeof(M6502Block))}"
                     % (base, n, len(data), n, len(starts), n, n))
        total += len(code.insns)
    out.append("static const TestProgram programs[] = {\n%s};" % ",\n".join(progs))
    Path(a.out).write_text("\n".join(out) + "\n", encoding="utf-8", newline="\n")
    print("6502 test programs: %d, %d instructions recompiled -> %s" % (len(progs), total, a.out))


if __name__ == "__main__":
    main()
