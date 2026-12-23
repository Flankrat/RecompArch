#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""random_program.py: a Nintendo DS program of random instructions, for both processors, ARM and Thumb.

Made for comparing code compiled ahead of time (tools/nds_recomp.py) with the interpreter: every kind of
instruction the compiled code handles itself, with all shifts, conditions and addressing modes, going round
for ever. After each round both processors store their registers and flags, so one wrong bit stays visible.
No ARM compiler is needed and no result is written down: the interpreter is the measure.

  python3 random_program.py --seed 1 --out mixed.nds
"""
import argparse
import os
import random
import struct
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
sys.path.insert(0, os.path.join(HERE, '..'))
from arm import isa  # noqa: E402
from make_programs import rom  # noqa: E402

ALWAYS = 14 << 28


def arm_word(r, v5):
    """A random instruction on r0-r7; r8 is the only base for memory and is set again behind it"""
    a, b, c, d = (r.randrange(8) for _ in range(4))
    cond = r.choice([14] * 6 + list(range(14))) << 28
    kind = r.randrange(12)
    if kind < 5:            # arithmetic: a fixed value, a shift by a fixed amount, a shift by a register
        op, s = r.randrange(16), r.randrange(2)
        if 8 <= op < 12:
            s, a = 1, 0
        w = cond | op << 21 | s << 20 | (0 if op in (13, 15) else b) << 16 | a << 12
        form = r.randrange(3)
        return w | (1 << 25 | r.randrange(4096) if form == 0 else r.randrange(256) << 4 & 0xFE0 | c if form == 1 else
                    d << 8 | r.randrange(4) << 5 | 0x10 | c)
    if kind == 5:           # multiplications
        op = r.choice((0, 1, 4, 5, 6, 7))
        hi, lo = r.sample(range(8), 2)
        m = r.choice([x for x in range(8) if x not in (hi, lo)])
        return cond | op << 21 | r.randrange(2) << 20 | hi << 16 | (0 if op == 0 else lo) << 12 | d << 8 | 0x90 | m
    if kind == 6 and v5:    # what ARMv5TE adds
        return r.choice((cond | 0x016F0F10 | a << 12 | b, cond | 0x01000050 | r.randrange(4) << 21 | b << 16 | a << 12 | c,
                         cond | 0x01000080 | a << 16 | b << 12 | c << 8 | r.randrange(4) << 5 | d,
                         cond | 0x01200080 | a << 16 | (b << 12) | c << 8 | r.randrange(2) << 6 | d,
                         cond | 0x012000A0 | a << 16 | c << 8 | r.randrange(2) << 6 | d,
                         cond | 0x01600080 | a << 16 | c << 8 | r.randrange(4) << 5 | d,
                         cond | 0x01400080 | a << 16 | (a ^ 1) << 12 | c << 8 | r.randrange(4) << 5 | d, 0xF5D8F000 | r.randrange(256)))
    p, u, w = r.randrange(2), r.randrange(2), r.randrange(2)
    if not p:
        w = 0
    if kind < 9:            # words and bytes
        head = cond | 1 << 26 | p << 24 | u << 23 | r.randrange(2) << 22 | w << 21 | r.randrange(2) << 20 | 8 << 16 | a << 12
        return head | r.randrange(256) if r.randrange(3) else head | 1 << 25 | r.choice((0x000, 0x080, 0x7A0, 0xF20, 0xE40)) | 9
    if kind == 9:           # halfwords, signed ones, pairs of words
        what = r.choice((0x1000B0, 0xB0, 0x1000D0, 0x1000F0) + ((0xD0, 0xF0) if v5 else ()))
        x = r.randrange(128)
        if what in (0xD0, 0xF0):
            a &= 6
            x &= ~3
        return cond | p << 24 | u << 23 | w << 21 | 8 << 16 | a << 12 | what | (1 << 22 | x << 4 & 0xF00 | x & 15 if r.randrange(3) else 9)
    if kind == 10:          # several registers
        return cond | 1 << 27 | p << 24 | u << 23 | r.randrange(2) << 21 | r.randrange(2) << 20 | 8 << 16 | r.randrange(1, 256)
    return cond | 0x0A000000 | r.randrange(3)       # over the next one to three


def thumb_half(r):
    a, b, c = (r.randrange(7) for _ in range(3))
    kind = r.randrange(11)
    if kind == 0:
        return r.randrange(3) << 11 | r.randrange(32) << 6 | b << 3 | a
    if kind == 1:
        return 0x1800 | r.randrange(4) << 9 | c << 6 | b << 3 | a
    if kind == 2:
        return 0x2000 | r.randrange(4) << 11 | a << 8 | r.randrange(256)
    if kind < 5:
        return 0x4000 | r.randrange(16) << 6 | b << 3 | a
    if kind == 5:
        return r.choice((0x4440, 0x4640)) | r.randrange(2) << 3 | a     # add, mov from r8 or r9
    if kind == 6:
        return 0x5000 | r.randrange(8) << 9 | 7 << 3 | a | 6 << 6      # (r6 holds a small number then)
    if kind == 7:
        return r.choice((0x6000, 0x6800, 0x7000, 0x7800, 0x8000, 0x8800)) | r.randrange(32) << 6 | 7 << 3 | a
    if kind == 8:
        return r.choice((0xC000, 0xC800)) | 7 << 8 | r.randrange(1, 128)
    if kind == 9:
        return r.choice((0xA000, 0xA800, 0x4800)) | a << 8 | r.randrange(8)
    return 0xD000 | r.randrange(14) << 8 | r.randrange(2)


def program(seed, cpu, count):
    """-> the program's bytes. Its memory is at 0x02300000 or 0x02310000: 1 KB to work in, the results 8 KB further on"""
    r, v5 = random.Random(f'{seed} {cpu}'), cpu == 9
    arch = isa.V5TE if v5 else isa.V4T
    code = [0xE59FD000, 0xEA000001, 0x02280000 if v5 else 0x0380FF00, 0]          # ldr sp, [pc]; b over the value
    set_r8 = [0xE3A08402, 0xE3888603] if v5 else [0xE3A08402, 0xE3888603, 0xE3888801]     # 0x02300000 (+ 0x10000)
    top = 0xE3A09010            # mov r9, #16: the offset held in a register
    code += [*set_r8, top, 0xE3A0BB02, 0xE08BB008, 0xE28BBA02]    # r11 = r8 + 0x800, then + 0x2000
    for k in range(8):
        code.append(0xE3A00000 | k << 12 | r.randrange(4096))
    again = len(code)
    while len(code) < count:
        w = arm_word(r, v5)
        i = isa.decode(w, False, arch)
        if i is None or not i.regular:
            continue
        # (loads from and stores to the middle of the memory, so that both signs of an offset stay inside)
        code.append(w)
        if i.op in ('LDR', 'STR', 'LDM', 'STM', 'LDRD', 'STRD'):
            code += [*set_r8, 0xE2888C02]
    # over to Thumb: r7 is the base there
    code += [*set_r8, 0xE1A07008, 0xE28F0001, 0xE12FFF10]        # mov r7, r8; add r0, pc, #1; bx r0 -> behind it
    halves = []
    while len(halves) < count:
        h = thumb_half(r)
        i = isa.decode(h, True, arch)
        if i is None or not i.regular:
            continue
        if h & 0xF000 == 0x5000:
            halves.append(0x2600 | r.randrange(64))
        halves.append(h)
        if i.op == 'B':     # (what it can skip must not be what keeps an address right)
            halves += [r.randrange(3) << 11 | r.randrange(512) << 3 & 0x7F8 | r.randrange(6) for _ in range(3)]
        if i.mem and i.rn == 7:
            halves += [0x4647]                                  # mov r7, r8
    halves += [0x46C0] * (2 + len(halves) % 2)                  # nop
    halves += [0x4678, 0x3004, 0x4700, 0x46C0]                  # mov r0, pc; add r0, #4; bx r0
    code += [halves[k] | halves[k + 1] << 16 for k in range(0, len(halves), 2)]
    # back in ARM state: everything to where it can be seen, and round again
    code += [0xE10FC000, 0xE8AB50FF, 0xE3CBBA01, top]            # mrs r12, cpsr; stm r11!, {r0-r7, r12, r14}; keep r11 in place
    code += [*set_r8, 0xE2888C02]
    code.append(ALWAYS | 0x0A000000 | (again - len(code) - 2) & 0xFFFFFF)
    return struct.pack(f'<{len(code)}I', *code)


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('--seed', type=int, default=1)
    ap.add_argument('--count', type=int, default=1500, help='instructions of each kind and processor')
    ap.add_argument('--out', required=True)
    args = ap.parse_args()
    data = rom('mixed', program(args.seed, 9, args.count), program(args.seed, 7, args.count))
    with open(args.out, 'wb') as f:
        f.write(data)


if __name__ == '__main__':
    main()
