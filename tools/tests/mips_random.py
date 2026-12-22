# SPDX-License-Identifier: GPL-3.0-or-later
"""Random MIPS I programs for the lockstep test (test_mips_lockstep.py): instructions the R3000A
has, with registers and addresses chosen so that delay slots, load delays, traps, partly aligned
loads and stores into code all happen often."""
import random
import struct

HANDLER = [0x401A7000, 0x00000000, 0x275A0004, 0x03400008, 0x42000010]
# mfc0 k0, EPC / nop / addiu k0, k0, 4 / jr k0 / rfe : skips what raised the exception

LOADS = (0x20, 0x21, 0x22, 0x23, 0x24, 0x25, 0x26)
STORES = (0x28, 0x29, 0x2A, 0x2B, 0x2E)


def instruction(r, regs, last_load):
    """One instruction that isn't a jump."""
    def reg():
        # the register just loaded, often: that is where a load delay shows
        return last_load if last_load is not None and r.random() < 0.35 else r.choice(regs)
    kind = r.random()
    if kind < 0.30:
        funct = r.choice((0, 2, 3, 4, 6, 7, 0x20, 0x21, 0x22, 0x23, 0x24, 0x25, 0x26, 0x27, 0x2A, 0x2B))
        return reg() << 21 | reg() << 16 | reg() << 11 | r.randrange(32) << 6 | funct
    if kind < 0.45:
        op = r.randrange(8, 16)
        return op << 26 | reg() << 21 | reg() << 16 | r.choice((0, 1, 4, 0x7FFF, 0x8000, 0xFFFF, r.randrange(65536)))
    if kind < 0.70:
        offset = r.choice((0, 4, 8, 16, 0xFFFC, r.randrange(64), 1, 2, 3))
        return r.choice(LOADS) << 26 | reg() << 21 | reg() << 16 | offset
    if kind < 0.82:
        return r.choice(STORES) << 26 | reg() << 21 | reg() << 16 | r.choice((0, 4, 8, r.randrange(64)))
    if kind < 0.90:
        return reg() << 21 | reg() << 16 | reg() << 11 | r.choice((0x10, 0x11, 0x12, 0x13, 0x18, 0x19, 0x1A, 0x1B))
    if kind < 0.97:
        return r.choice((
            0x48000000 | reg() << 16 | reg() << 11, 0x48400000 | reg() << 16 | reg() << 11,   # mfc2 cfc2
            0x48800000 | reg() << 16 | reg() << 11, 0x48C00000 | reg() << 16 | reg() << 11,   # mtc2 ctc2
            0x4A000000 | r.randrange(1 << 25),                                                # a command
            0xC8000000 | reg() << 21 | reg() << 16 | 4 * r.randrange(8),                      # lwc2
            0xE8000000 | reg() << 21 | reg() << 16 | 4 * r.randrange(8),                      # swc2
            0x40000000 | reg() << 16 | r.choice((8, 12, 13, 14)) << 11))                      # mfc0
    return r.choice((0x0000000C, 0x0000000D, 0x42000010, 0x40800000 | reg() << 16 | 13 << 11,
                     0x44000000 | r.randrange(1 << 25), 0x00000001 | reg() << 21))
    # syscall, break, rfe, mtc0 Cause, coprocessor 1 (none there), a reserved instruction


def program(seed, functions=60, size=48, base=0x80010000):
    """(2 MB image, [start addresses])"""
    r = random.Random(seed)
    starts = [base + n * size * 4 for n in range(functions)]
    words = []
    for _ in range(functions):
        regs = [0] + r.sample(range(1, 26), 6) + [r.choice((29, 31))]
        n, last_load, body = 0, None, []
        while n < size:
            if n >= size - 2:
                body += [0x03E00008, instruction(r, regs, last_load)]
                break
            if r.random() < 0.16:
                kind, s, t = r.random(), r.choice(regs), r.choice(regs)
                rel = (r.randrange(size) - n - 1) & 0xFFFF
                if kind < 0.6:
                    w = r.choice((4, 5, 6, 7)) << 26 | s << 21 | t << 16 | rel
                elif kind < 0.75:
                    w = 1 << 26 | s << 21 | r.randrange(32) << 16 | rel
                elif kind < 0.9:
                    w = r.choice((2, 3)) << 26 | r.choice(starts) >> 2 & 0x3FFFFFF
                elif kind < 0.95:
                    w = 31 << 21 | r.choice(regs) << 11 | 9     # jalr
                else:
                    w = 31 << 21 | 8                            # jr ra
                body.append(w)
                slot = instruction(r, regs, last_load)
                if r.random() < 0.02:
                    slot = 4 << 26 | r.randrange(8)             # a branch in a delay slot
                body.append(slot)
                n, last_load = n + 2, None
                continue
            w = instruction(r, regs, last_load)
            op = w >> 26
            last_load = w >> 16 & 31 if op in LOADS or op in (0x10, 0x12) and not w >> 25 & 1 else None
            body.append(w)
            n += 1
        words += body[:size]
    image = bytearray(r.randbytes(0x200000))
    struct.pack_into(f'<{len(HANDLER)}I', image, 0x80, *HANDLER)
    struct.pack_into(f'<{len(words)}I', image, base & 0x1FFFFF, *words)
    return bytes(image), starts
