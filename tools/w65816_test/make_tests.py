#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Makes the programs recomparch_w65816_test compares recompiled code with the interpreter on.

    python tools/w65816_test/make_tests.py <out.inc> [--seed N]

Every opcode appears twice in every mode, with random operands, in programs that mean nothing. Every fourth
program lies in the first two pages, where the stack and the direct page often are, so it changes itself.
Nothing in them comes from a game.
"""

import argparse
import random
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent.parent))

from w65816 import emit_blocks, isa  # noqa: E402

PER_PROGRAM = 32


def instruction(rng, op, mode, base):
    """Its bytes, with random operands; jumps stay near or in this program, some data accesses too."""
    insn = isa.INSNS[mode][op]
    tail = [rng.randrange(256) for _ in range(insn.length - 1)]
    near = base + rng.randrange(100)
    if insn.operand in ("a", "al") and (insn.flow in ("jump", "call") or rng.random() < 0.25):
        tail = [near >> 8 * k & 255 for k in range(len(tail))]
    elif insn.operand == "r":
        tail = [rng.randrange(-40, 40) & 255]
    elif insn.operand == "rl" and insn.flow == "jump":
        d = rng.randrange(-60, 60)
        tail = [d & 255, d >> 8 & 255]
    elif insn.operand == "bb" and rng.random() < 0.5:
        tail = [base >> 16] * 2
    return [op] + tail


def programs(seed):
    rng = random.Random(seed)
    n = 0
    for all_starts, mode in [(s, m) for s in (True, False) for m in isa.MODES]:
        picks = list(range(256))
        rng.shuffle(picks)
        for k in range(0, len(picks), PER_PROGRAM):
            base = 0x20 + rng.choice((0, 0x100)) if n % 4 == 3 else rng.choice((0x008000, 0x7E2000, 0xC0FF00))
            data, starts = [], []
            for op in picks[k:k + PER_PROGRAM]:
                starts.append(mode << 24 | base + len(data))
                data += instruction(rng, op, mode, base)
            yield base, data + [0x80, 0xFE], starts, all_starts  # for good: BRA to itself
            n += 1
    # LDA #$8007; TCS; JSL $7E800A; BRA; NOP; NOP; BRA. The stack lies on JSL's last byte, which is read after the
    # program's bank was pushed there: it goes to 00800A
    yield 0x8000, [0xA9, 0x07, 0x80, 0x1B, 0x22, 0x0A, 0x80, 0x7E, 0x80, 0xFE, 0xEA, 0xEA, 0x80, 0xFE], [0x8000, 0x800A], True
    # LDX #0; LDA #$8009; TCS; JSR ($7E0E,X); BRA; NOP; NOP; the table; NOP; NOP; BRA. Here too the stack lies on the last byte,
    # which is read after the way back was pushed: the table is the one at 800E, not 7E0E, and it goes to 008012
    yield 0x8000, [0xA2, 0, 0, 0xA9, 0x09, 0x80, 0x1B, 0xFC, 0x0E, 0x7E, 0x80, 0xFE, 0xEA, 0xEA, 0x12, 0x80, 0xEA, 0xEA, 0x80, 0xFE], [0x8000, 0x8012], True


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("out")
    ap.add_argument("--seed", type=int, default=816)
    a = ap.parse_args()
    out, progs, total = ["/* Made by tools/w65816_test/make_tests.py */"], [], 0
    for n, (base, data, starts, all_starts) in enumerate(programs(a.seed)):
        def read_byte(addr, base=base, data=data):
            return data[addr - base] if 0 <= addr - base < len(data) else None

        # the second half: found from its start only, so that code without labels is tried too
        text, code = emit_blocks.emit_code(read_byte, starts if all_starts else starts[:1], "p%d" % n)
        out.append(text)
        out.append("static const uint8_t p%d_bytes[] = {%s};" % (n, ",".join(map(str, data))))
        out.append("static const uint32_t p%d_starts[] = {%s};" % (n, ",".join("0x%X" % s for s in starts)))
        progs.append("{p%d_bytes, %d, 0x%X, p%d_starts, %d, p%d_blocks, (uint32_t)(sizeof(p%d_blocks) / sizeof(W65816Block))}"
                     % (n, len(data), base, n, len(starts), n, n))
        total += len(code.insns)
    out.append("static const TestProgram<W65816Block> programs[] = {\n%s};" % ",\n".join(progs))
    Path(a.out).write_text("\n".join(out) + "\n", encoding="utf-8", newline="\n")
    print("65816 test programs: %d, %d instructions recompiled -> %s" % (len(progs), total, a.out))


if __name__ == "__main__":
    main()
