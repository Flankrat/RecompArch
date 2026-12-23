#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Makes the programs recomparch_v810_test compares recompiled code with the interpreter on.

    python tools/v810_test/make_tests.py <out.inc> [--seed N]

Every kind of instruction the V810 has appears several times, with random registers and constants,
in programs that mean nothing. Nothing in them comes from a game.
"""

import argparse
import random
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent.parent / "v810"))

import emit_blocks  # noqa: E402
import isa  # noqa: E402

BASE, STRIDE, PER_PROGRAM, ROUNDS = 0x07200000, 0x2000, 60, 12


def every_form():
    """One (first, second halfword) per kind of instruction; registers and constants are free."""
    seen = {}
    for op in range(64):
        if op == 0x1F:
            tries = [(op << 10 | k, 0) for k in range(32)]
        elif op == 0x3E:
            tries = [(op << 10, k << 10) for k in range(64)]
        elif op >> 3 == 4:
            tries = [(op << 10 | k << 9, 0) for k in range(2)]
        else:
            tries = [(op << 10, 0)]
        for h in tries:
            seen.setdefault(isa.decode(*h).form, h)
    return seen


def fill(rng, form, h):
    """Random operands. Branches stay near, in this program."""
    name, h0, h1 = form[0], h[0], h[1]
    if name == "Bcond":
        return [h0 | rng.randrange(-60, 60) * 2 & 0x1FE]
    if name in ("JR", "JAL"):
        d = rng.randrange(-60, 60) * 2
        return [h0 | d >> 16 & 0x3FF, d & 0xFFFE]
    if h0 >> 10 != 0x1F:
        h0 |= rng.randrange(1024)
    if not isa.is_long(h0):
        return [h0]
    if name.startswith(("ST.", "OUT.")) and rng.random() < 0.5:
        return [h0, rng.randrange(-60, 60) & 0xFFFF]  # with a register in the program: writes over what comes next
    return [h0, h1 | rng.randrange(1024) if h0 >> 10 == 0x3E else rng.randrange(0x10000)]


def programs(seed):
    rng = random.Random(seed)
    picks = [(form, h) for form, h in every_form().items() for _ in range(ROUNDS)]
    rng.shuffle(picks)
    for n in range(0, len(picks), PER_PROGRAM):
        halves, starts = [], []
        for form, h in picks[n:n + PER_PROGRAM]:
            starts.append(len(halves))
            halves += fill(rng, form, h)
        halves += [0x8A00]  # for good: BR to itself
        yield halves, starts
    # the last one: st.h r2, 6[r1] / mov 1, r5 / mov 1, r5 / br . With r1 at its start, the first instruction writes
    # over the third; the test looks what is in r5 then
    yield [0xD441, 0x0006, 0x40A1, 0x40A1, 0x8A00], [0, 2, 3]


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("out")
    ap.add_argument("--seed", type=int, default=810)
    a = ap.parse_args()
    out, progs, total = ["/* Made by tools/v810_test/make_tests.py */"], [], 0
    for n, (halves, starts) in enumerate(programs(a.seed)):
        base = BASE + n * STRIDE

        def read_half(addr, base=base, halves=halves):
            k = (addr - base) // 2
            return halves[k] if 0 <= k < len(halves) and not addr & 1 else None

        # every other program: enter only at its start, so that code without labels is tried too
        entries = [base + 2 * k for k in starts] if n % 2 == 0 else [base]
        text, code = emit_blocks.emit_code(read_half, entries, "p%d" % n)
        out.append(text)
        out.append("static const uint16_t p%d_halves[] = {%s};" % (n, ",".join("0x%X" % h for h in halves)))
        out.append("static const uint32_t p%d_starts[] = {%s};" % (
            n, ",".join("0x%X" % (base + 2 * k) for k in starts)))
        progs.append("{0x%X, p%d_halves, %d, p%d_starts, %d, p%d_blocks, (uint32_t)(sizeof(p%d_blocks) / sizeof(V810Block))}"
                     % (base, n, len(halves), n, len(starts), n, n))
        total += len(code.insns)
    out.append("static const TestProgram programs[] = {\n%s};" % ",\n".join(progs))
    Path(a.out).write_text("\n".join(out) + "\n", encoding="utf-8", newline="\n")
    print("V810 test programs: %d, %d instructions recompiled -> %s" % (len(progs), total, a.out))


if __name__ == "__main__":
    main()
