#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Makes the programs recomparch_v30mz_test compares recompiled code with the interpreter on.

    python tools/v30mz_test/make_tests.py <out.inc> [--seed N]

Every instruction the V30MZ has appears with every kind of operand, random numbers and now and then prefixes, in
programs that mean nothing. Nothing in them comes from a game.
"""

import argparse
import random
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent.parent))

from v30mz import emit_blocks, isa  # noqa: E402

START, PER_PROGRAM = 0x0100, 64
GROUPS = (0x80, 0x81, 0x82, 0x83, 0xC0, 0xC1, 0xD0, 0xD1, 0xD2, 0xD3, 0xF6, 0xF7, 0xFE, 0xFF)  # eight in one opcode


def kinds():
    """(opcode, field or None, way to address or None) for everything there is."""
    for op in range(256):
        if op in isa.PREFIXES:
            continue
        if not isa.has_modrm(op):
            yield from [(op, None, None)] * 2
            continue
        for field in range(8) if op in GROUPS or op in (0x8C, 0x8E) else (None,):
            for mode in range(4):
                yield op, field, mode


def instruction(rng, op, field, mode, segment, offset):
    """Its bytes, with random operands."""
    head = [rng.choice(sorted(isa.PREFIXES)) for _ in range(rng.choice((0, 0, 0, 1, 2)))]
    if 0x6C <= op <= 0x6F or op in (0xA4, 0xA5, 0xA6, 0xA7) or 0xAA <= op <= 0xAF:
        head += [[], [0xF2], [0xF3]][rng.randrange(3)]
    out = head + [op]
    modrm = 0
    if mode is not None:
        modrm = mode << 6 | (rng.randrange(8) if field is None else field) << 3 | rng.randrange(8)
        out += [modrm] + [rng.randrange(256) for _ in range(isa.address_size(modrm))]
    size = isa.constant_size(op, modrm)
    near = rng.randrange(-60, 60)
    if 0x70 <= op <= 0x7F or 0xE0 <= op <= 0xE3 or op == 0xEB:
        return out + [near & 0xFF]
    if op in (0xE8, 0xE9):
        return out + [near & 0xFF, near >> 8 & 0xFF]
    if op in (0x9A, 0xEA):
        to = max(START, offset + near)
        return out + [to & 0xFF, to >> 8, segment & 0xFF, segment >> 8]
    return out + [rng.randrange(256) for _ in range(size)]


def programs(seed):
    rng = random.Random(seed)
    picks = list(kinds())
    rng.shuffle(picks)
    for n in range(0, len(picks), PER_PROGRAM):
        # some in the fast memory, some in the 8-bit memory, the rest in the cartridge; one close to the end of all memory
        k = n // PER_PROGRAM
        segment = (0x0400, 0x1200, 0xFFD0)[k] if k < 3 else 0x2000 + 0x345 * k
        data, starts = [], []
        for op, field, mode in picks[n:n + PER_PROGRAM]:
            starts.append(START + len(data))
            data += instruction(rng, op, field, mode, segment, START + len(data))
        yield segment, data + [0xEB, 0xFE], starts  # for good: a jump to itself
    # mov cs, ax / jmp +0 / inc bx / jmp to itself: the first jump leads into the new segment, not on in this one
    yield 0x7000, [0x8E, 0xC8, 0xEB, 0x00, 0x43, 0xEB, 0xFE], [START, START + 2]


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("out")
    ap.add_argument("--seed", type=int, default=30)
    a = ap.parse_args()
    out, progs, total = ["/* Made by tools/v30mz_test/make_tests.py */"], [], 0
    for n, (segment, data, starts) in enumerate(programs(a.seed)):
        base = (segment << 4) + START

        def read_byte(addr, base=base, data=data):
            k = (addr - base) & 0xFFFFF
            return data[k] if k < len(data) else None

        # every other program: enter only at its start, so that code without labels is tried too
        entries = [(segment, s) for s in (starts if n % 2 == 0 else starts[:1])]
        text, code = emit_blocks.emit_code(read_byte, entries, "p%d" % n)
        out.append(text)
        out.append("static const uint8_t p%d_bytes[] = {%s};" % (n, ",".join(map(str, data))))
        out.append("static const uint16_t p%d_starts[] = {%s};" % (n, ",".join(map(str, starts))))
        progs.append("{0x%X, 0x%X, p%d_bytes, %d, p%d_starts, %d, p%d_blocks, (uint32_t)(sizeof(p%d_blocks) / sizeof(V30Block))}"
                     % (segment, START, n, len(data), n, len(starts), n, n))
        total += len(code.insns)
    out.append("static const TestProgram programs[] = {\n%s};" % ",\n".join(progs))
    Path(a.out).write_text("\n".join(out) + "\n", encoding="utf-8", newline="\n")
    print("V30MZ test programs: %d, %d instructions recompiled -> %s" % (len(progs), total, a.out))


if __name__ == "__main__":
    main()
