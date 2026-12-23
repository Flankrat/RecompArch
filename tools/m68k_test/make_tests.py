#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Makes the programs recomparch_m68k_test compares recompiled code with the interpreter on.

    python tools/m68k_test/make_tests.py <out.inc> [--seeds N ...]

Every kind of instruction the 68000 has appears twice, once with random registers and once with register
7 wherever it can be (a7 is the stack pointer and has rules of its own), with random constants and
addresses, in programs that mean nothing. Nothing in them comes from a game.
Each seed gives another set. Only the first is compiled with optimisation; that takes long.
"""

import argparse
import random
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent.parent))

from m68k import emit_blocks, isa  # noqa: E402

BASE, STRIDE, PER_PROGRAM = 0x200000, 0x2000, 64


def extension(rng, insn):
    """Random extension words, mostly even addresses so that programs get somewhere."""
    n = isa.extension_words(insn)
    words = [rng.randrange(0x10000) & (0xFFFF if rng.random() < 0.1 else 0xFFFE) for _ in range(n)]
    if words and insn.name in ("BRA", "BSR", "Bcc", "DBcc"):  # near, in this program
        words[0] = rng.randrange(-40, 40) * 2 & 0xFFFF
    return words


def programs(seed, first):
    """first: the number of programs made before these."""
    rng = random.Random(seed)
    forms = {}
    for op in range(65536):
        insn = isa.decode(op)
        if insn and insn.name not in ("LINE_A", "LINE_F"):
            forms.setdefault(insn.form, []).append(op)
    picks = [rng.choice(ops) for ops in forms.values()]
    for ops in forms.values():  # as many 7s as it can have
        sevens = [(op >> 9 & 7 == 7) + (op & 7 == 7) for op in ops]
        picks.append(rng.choice([op for op, n in zip(ops, sevens) if n == max(sevens)]))
    rng.shuffle(picks)
    # programs that change instructions ahead of themselves; near ones have been read already
    extra = []
    for nops in range(5):
        for store in ([0x33FC, 0x7205], [0x23FC, 0x7205, 0x7405]):  # move.w, move.l: moveq #5 into what follows
            at = BASE + (first + len(extra)) * STRIDE + 2 * (len(store) + 2 + nops)
            extra.append(store + [at >> 16, at & 0xFFFF] + [0x4E71] * nops
                         + [0x7201, 0x7401, 0x60FE, 0x4E71, 0x4E71])  # moveq #1,d1; moveq #1,d2; bra to itself
    for words in extra:
        yield words, [0]
    for n in range(0, len(picks), PER_PROGRAM):
        words, starts = [], []
        for op in picks[n:n + PER_PROGRAM]:
            starts.append(len(words))
            words += [op] + extension(rng, isa.decode(op))
        words += [0x60FE, 0x4E71, 0x4E71]  # for good: bra to itself
        yield words, starts


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("out")
    ap.add_argument("--seeds", type=int, nargs="+", default=[68000, 1, 2, 3, 102, 304])
    a = ap.parse_args()
    out, progs, total = ["/* Made by tools/m68k_test/make_tests.py */"], [], 0
    sets = []
    for seed in a.seeds:
        sets += [(k, words, starts) for k, (words, starts) in enumerate(programs(seed, len(sets)))]
    for n, (k, words, starts) in enumerate(sets):
        base = BASE + n * STRIDE
        if k == 0 and n == len(sets) // len(a.seeds):
            out.append("#pragma clang optimize off")

        def read_word(addr, base=base, words=words):
            k = (addr - base) // 2
            return words[k] if 0 <= k < len(words) and not addr & 1 else None

        # every other program: enter only at its start, so that code without labels is tried too
        entries = [base + 2 * k for k in starts] if n % 2 == 0 else [base]
        text, code = emit_blocks.emit_code(read_word, entries, "p%d" % n)
        out.append(text)
        out.append("static const uint16_t p%d_words[] = {%s};" % (n, ",".join("0x%X" % w for w in words)))
        out.append("static const uint32_t p%d_starts[] = {%s};" % (n, ",".join("0x%X" % (base + 2 * k) for k in starts)))
        progs.append("{0x%X, p%d_words, %d, p%d_starts, %d, p%d_blocks, (uint32_t)(sizeof(p%d_blocks) / sizeof(M68kBlock))}"
                     % (base, n, len(words), n, len(starts), n, n))
        total += len(code.insns)
    out.append("#pragma clang optimize on")
    out.append("static const TestProgram programs[] = {\n%s};" % ",\n".join(progs))
    Path(a.out).write_text("\n".join(out) + "\n", encoding="utf-8", newline="\n")
    print("68000 test programs: %d, %d instructions recompiled -> %s" % (len(progs), total, a.out))


if __name__ == "__main__":
    main()
