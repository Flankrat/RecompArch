#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Makes the TurboGrafx-16 programs of the console's tests, and what the recompiler makes of them.

    python tools/pce_test/make_tests.py <folder>

Writes pce_test_programs.inc (the cards as arrays, their recompiled code, the places the tests ask for) and the C files of the
first one's library, as tools/build_rom_code.py makes them for a player's game. All programs are written here.

The first ("show"): a pattern with a split picture and a sprite, a tone and noise, picture and timer interrupts, up to five pads,
the backup memory, code in three banks that are mapped at one address and switch themselves away, jumps through tables, code in
memory, and a page of results (RESULTS) that the test compares with numbers worked out by hand.
"""

import argparse
import os
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
sys.path.insert(0, str(Path(__file__).resolve().parent.parent))

from asm import Asm  # noqa: E402
from huc6280.emit_blocks import emit_code  # noqa: E402
from pce import recompile  # noqa: E402
from pce.card import Card  # noqa: E402

RESULTS = 0x2200
BANK = 0x2000


def start(a):
    """What every card does first."""
    a.label("reset")
    a("SEI"), a("CSH"), a("CLD")
    a("LDA", "#", 0xFF), a("TAM", "#", 0x01)
    a("LDA", "#", 0xF8), a("TAM", "#", 0x02)
    a("LDX", "#", 0xFF), a("TXS")
    a("STZ", "zp", 0), a("TII", "block", 0x2000, 0x2001, 0x1FFF)
    a("LDA", "#", 7), a("STA", "abs", 0x1402)


def vdc(a, reg, value):
    a("ST0", "#", reg), a("ST1", "#", value & 0xFF), a("ST2", "#", value >> 8)


def video(a, clock=0, width=0x1F, hds=2, hde=4):
    """A picture of (width + 1) * 8 points and 224 lines, 32 x 32 patterns."""
    for reg, v in ((5, 0), (6, 0), (7, 0), (8, 0), (9, 0), (0x0A, hds << 8 | 2), (0x0B, hde << 8 | width), (0x0C, 0x1702), (0x0D, 0xDF), (0x0E, 0x0C), (0x0F, 0x10),
                   (0x13, 0x7F00)):
        vdc(a, reg, v)
    a("LDA", "#", clock), a("STA", "abs", 0x0400)


def finish(a, vectors, fill=0xFF):
    code = a.bytes()
    assert len(code) <= 0x1FF6, len(code)
    return code + bytes([fill]) * (0x1FF6 - len(code)) + b"".join(a.labels[v].to_bytes(2, "little") for v in vectors)


def show():
    a = Asm(0xE000)
    start(a)
    # backup memory at 4000: open, count the starts
    a("LDA", "#", 0x80), a("STA", "abs", 0x1807)
    a("LDA", "#", 0xF7), a("TAM", "#", 0x04)
    a("INC", "abs", 0x4010)
    a("LDA", "abs", 0x4010), a("STA", "zp", 7)
    video(a)
    # colours: the first of the background shows pad 1's buttons (irq1), the others are fixed
    a("LDA", "#", 1), a("STA", "abs", 0x0402), a("STZ", "abs", 0x0403)
    a("LDA", "#", 3), a("TAM", "#", 0x40)  # bank 3, the data, at C000
    a("TIA", "block", 0xC000, 0x0404, 30)
    a("STZ", "abs", 0x0402), a("LDA", "#", 1), a("STA", "abs", 0x0403)
    a("TIA", "block", 0xC000, 0x0404, 32)
    # patterns at 1000 and 1010, a sprite at 5000, the map at 0
    vdc(a, 0, 0x1000), a("ST0", "#", 2), a("TIA", "block", 0xC020, 0x0002, 64)
    vdc(a, 0, 0x5000), a("ST0", "#", 2), a("TIA", "block", 0xC060, 0x0002, 128)
    vdc(a, 0, 0x0000), a("ST0", "#", 2)
    a("CLY"), a("LDX", "#", 4)
    a.label("map")
    a("TYA"), a("AND", "#", 1), a("STA", "abs", 0x0002)
    a("LDA", "#", 0x01), a("STA", "abs", 0x0003)
    a("INY"), a("BNE", "rel", "map"), a("DEX"), a("BNE", "rel", "map")
    # sound: channel 0 a square wave, 32 steps of 100 clocks each; channel 5 noise
    a("LDA", "#", 0xFF), a("STA", "abs", 0x0801)
    a("STZ", "abs", 0x0800)
    a("LDA", "#", 0x40), a("STA", "abs", 0x0804), a("STZ", "abs", 0x0804)  # to the wave's first step
    a("LDX", "#", 32)
    a.label("wave")
    a("CLA"), a("CPX", "#", 17), a("BCC", "rel", "low"), a("LDA", "#", 31)
    a.label("low")
    a("STA", "abs", 0x0806), a("DEX"), a("BNE", "rel", "wave")
    a("LDA", "#", 100), a("STA", "abs", 0x0802), a("STZ", "abs", 0x0803)
    a("LDA", "#", 0xFF), a("STA", "abs", 0x0805), a("LDA", "#", 0x9F), a("STA", "abs", 0x0804)
    a("LDA", "#", 5), a("STA", "abs", 0x0800), a("LDA", "#", 0x33), a("STA", "abs", 0x0805), a("LDA", "#", 0x94), a("STA", "abs", 0x0804)
    a("LDA", "#", 0x88), a("STA", "abs", 0x0807)
    # timer: every 7 x 1024 cycles
    a("LDA", "#", 6), a("STA", "abs", 0x0C00), a("LDA", "#", 1), a("STA", "abs", 0x0C01), a("STZ", "abs", 0x1402)
    a("TII", "block", "in_memory", 0x3000, "in_memory_size")
    a("JSR", "abs", "results")
    vdc(a, 6, 64 + 100)  # the line the split comes at
    vdc(a, 5, 0x00CC)
    a("CLI")
    a("LDA", "abs", 0x4018), a("CMP", "#", 2), a("BNE", "rel", "main"), a("JMP", "abs", "saver")
    a.label("main")
    a("LDA", "zp", 0)
    a.label("wait")
    a("CMP", "zp", 0), a("BEQ", "rel", "wait")
    for bank in (1, 2):
        a("LDA", "#", bank), a("TAM", "#", 0x10), a("JSR", "abs", 0x8000)
    a("LDA", "#", 1), a("TAM", "#", 0x10), a("JSR", "abs", 0x8040)
    a("LDA", "zp", 0), a("AND", "#", 3), a("ASL", "a"), a("TAX"), a("JSR", "abs", "through")
    a("LDA", "zp", 0), a("AND", "#", 1), a("TAX"), a("JSR", "abs", "pushed")
    a("JSR", "abs", 0x3000)
    a("LDA", "zp", 2), a("CMP", "abs", 0x4011), a("BEQ", "rel", "same"), a("STA", "abs", 0x4011)
    a.label("same")
    a("LDA", "zp", 3), a("CMP", "abs", 0x4012), a("BEQ", "rel", "same2"), a("STA", "abs", 0x4012)
    a.label("same2")
    a.label("busy")
    a("BIT", "abs", 0x4013)  # the family's test makes an INC of it: a game that saves in every picture
    a("LDA", "abs", 0x4010), a("STA", "abs", 0x4014)
    a("JMP", "abs", "main")
    # a 2 in the save's byte 18: a game that saves and then rests, as real ones do. 4100 to 47FF get one number, a page per picture,
    # then nothing changes for about a second, then the next number
    a.label("saver")
    a("INC", "zp", 0x32), a("STZ", "zp", 0x30), a("LDA", "#", 0x41), a("STA", "zp", 0x31)
    a.label("page")
    a("JSR", "abs", "picture"), a("LDA", "zp", 0x32), a("CLY")
    a.label("fill")
    a("STA", "(zp)y", 0x30), a("INY"), a("BNE", "rel", "fill")
    a("INC", "zp", 0x31), a("LDA", "zp", 0x31), a("CMP", "#", 0x48), a("BNE", "rel", "page")
    a("LDX", "#", 56)
    a.label("rest")
    a("JSR", "abs", "picture"), a("DEX"), a("BNE", "rel", "rest"), a("JMP", "abs", "saver")
    a.label("picture")
    a("LDA", "zp", 0)
    a.label("same_picture")
    a("CMP", "zp", 0), a("BEQ", "rel", "same_picture"), a("RTS")
    a.label("through")
    a("JMP", "(absx)", "table")
    a.label("table")
    for k in range(4):
        a.value("w", "case%d" % k)
    for k in range(4):
        a.label("case%d" % k)
        a("LDA", "zp", 0x20 + k), a("CLC"), a("ADC", "#", 3 * k + 1), a("STA", "zp", 0x20 + k), a("RTS")
    a.label("pushed")
    a("LDA", "absx", "high"), a("PHA"), a("LDA", "absx", "low_half"), a("PHA"), a("RTS")
    a.label("high")
    a.out += bytes(4)  # two addresses minus 1, their upper halves first: filled in below
    a.labels["low_half"] = a.labels["high"] + 2
    for k in range(2):
        a.label("push%d" % k)
        a("INC", "zp", 0x28 + k), a("RTS")
    a.label("in_memory")
    at = a.here
    a("INC", "zp", 0x2A), a("RTS")
    a.labels["in_memory_size"] = a.here - at

    # ---- interrupts
    a.label("irq1")
    a("PHA"), a("PHX"), a("PHY")
    a("LDA", "abs", 0x0000), a("STA", "zp", 8)
    a("BBR2", "zprel", 8, "no_line")
    vdc(a, 7, 4)
    a("INC", "zp", 9)
    a.label("no_line")
    a("BBR5", "zprel", 8, "no_picture")
    vdc(a, 7, 0)
    a("INC", "zp", 0)
    a("JSR", "abs", "pads")
    a("STZ", "abs", 0x0402), a("STZ", "abs", 0x0403), a("LDA", "zp", 2), a("STA", "abs", 0x0404), a("STZ", "abs", 0x0405)
    vdc(a, 0, 0x7F00)
    a("ST0", "#", 2)
    for v in (64 + 50, 32 + 40):  # the sprite: 32 points further to the right with the time
        a("LDA", "#", v)
        if v == 32 + 40:
            a("CLC"), a("ADC", "zp", 0)
        a("STA", "abs", 0x0002), a("ST2", "#", 0)
    a("ST1", "#", 0x80), a("ST2", "#", 0x02), a("ST1", "#", 0x80), a("ST2", "#", 0x00)
    a.label("no_picture")
    a("PLY"), a("PLX"), a("PLA"), a("RTI")
    a.label("pads")
    a("LDA", "#", 1), a("STA", "abs", 0x1000), a("LDA", "#", 3), a("STA", "abs", 0x1000)
    a("CLX")
    a.label("pad")
    a("LDA", "#", 1), a("STA", "abs", 0x1000), a("PHA"), a("PLA")
    a("LDA", "abs", 0x1000), a("ASL", "a"), a("ASL", "a"), a("ASL", "a"), a("ASL", "a"), a("STA", "zp", 0x0F)
    a("STZ", "abs", 0x1000), a("PHA"), a("PLA")
    a("LDA", "abs", 0x1000), a("AND", "#", 15), a("ORA", "zp", 0x0F), a("EOR", "#", 0xFF), a("STA", "zpx", 2)
    a("INX"), a("CPX", "#", 5), a("BNE", "rel", "pad"), a("RTS")
    a.label("timer")
    a("STA", "abs", 0x1403), a("INC", "zp", 1), a("BNE", "rel", "timer_end"), a("INC", "zp", 0x0A)
    a.label("timer_end")
    a("RTI")
    a.label("brk")
    a("STZ", "abs", 0x1402), a("INC", "zp", 0x0B), a("RTI")

    # ---- results: each a value and the flags behind it
    a.label("results")
    r = [0]

    def keep():
        """Stores A and the flags of the instruction before."""
        a("PHP"), a("STA", "abs", RESULTS + r[0]), a("PLA"), a("STA", "abs", RESULTS + r[0] + 1)
        r[0] += 2

    a("LDA", "#", 0x80), a("STA", "zp", 0x50), a("LDA", "#", 0xC0), a("STA", "zp", 0x51)  # a pointer to the data at C080
    a("CLV")
    a("SED"), a("CLC"), a("LDA", "#", 0x19), a("ADC", "#", 0x28), keep()                    # 47
    a("SEC"), a("LDA", "#", 0x42), a("SBC", "#", 0x13), keep()                              # 29
    a("CLC"), a("LDA", "#", 0x99), a("ADC", "#", 0x01), keep()                              # 00, carry
    a("CLD"), a("CLC"), a("LDA", "#", 0x70), a("ADC", "#", 0x20), keep()                    # 90, overflow
    a("LDA", "#", 0x35), a("STA", "zp", 0x40), a("LDX", "#", 0x40), a("LDA", "#", 0x77)
    a("CLC"), a("SET"), a("ADC", "#", 0x0B), a("LDA", "zp", 0x40), keep()                   # 40 on the zero page, A stays
    a("LDA", "#", 0x77), a("SET"), a("ORA", "#", 0x0F), keep()                              # 77 still
    a("LDA", "zp", 0x40), keep()                                                            # 4F
    a("LDA", "#", 0xC1), a("STA", "zp", 0x41), a("LDA", "#", 5), a("TST", "#zp", 0x3E, 0x41), keep()  # 05; N V Z
    a("LDA", "#", 0x0F), a("TSB", "zp", 0x41), a("LDA", "zp", 0x41), keep()                 # CF
    a("LDA", "#", 0x0F), a("TRB", "zp", 0x41), a("LDA", "zp", 0x41), keep()                 # C0
    a("RMB7", "zp", 0x41), a("SMB0", "zp", 0x41), a("LDA", "zp", 0x41), keep()              # 41
    a("LDA", "#", 1), a("LDX", "#", 2), a("LDY", "#", 3), a("SAX"), a("SAY"), a("SXY"), keep()  # A 3, X 2, Y 1
    a("TXA"), keep()                                                                        # 02
    a("TMA", "#", 0x04), keep()                                                             # F7
    a("LDA", "#", 0x5A), a("TAM", "#", 0x20), a("CLA"), a("TMA", "#", 0), keep()            # 5A: what was written last
    a("BRA", "rel", "over")
    a.label("sub")
    a("LDA", "#", 0x21), a("RTS")
    a.label("over")
    a("BSR", "rel", "sub"), keep()                                                          # 21
    a("LDA", "#", 0xEE), a("BRK", "#", 0x55), keep()                                        # EE: comes back behind BRK's second byte
    copies = {"TII": (0xC080, 0x2300), "TDD": (0xC087, 0x2317), "TIN": (0xC080, 0x2320), "TIA": (0xC080, 0x2330), "TAI": (0xC080, 0x2340)}
    for name, (source, target) in copies.items():
        a("LDA", "#", 0x5C), a("CMP", "#", 0x5C), a(name, "block", source, target, 8), keep()
    a("LDX", "#", 3), a("LDA", "(zpx)", 0x4D), keep()                                       # by the pointer at 50: 11
    a("LDY", "#", 2), a("LDA", "(zp)y", 0x50), keep()                                       # 33
    a("LDA", "(zp)", 0x50), keep()                                                          # 11
    a("RTS")

    for k in range(2):
        to = a.labels["push%d" % k] - 1
        at = a.labels["high"] - a.org + k
        a.out[at], a.out[at + 2] = to >> 8, to & 0xFF
    bank0 = finish(a, ("brk", "irq1", "timer", "brk", "reset"))

    def bank(n):
        b = Asm(0x8000)
        b("LDX", "#", 0)
        b.label("sum")
        b("LDA", "zp", 0x30 + n), b("CLC"), b("ADC", "absx", 0x8100), b("STA", "zp", 0x30 + n), b("INX"), b("CPX", "#", 16), b("BNE", "rel", "sum"), b("RTS")
        b.out += b"\xEA" * (0x40 - len(b.out))
        b("LDA", "#", 2), b("TAM", "#", 0x10)
        if n == 2:  # bank 1 goes on here: it has just mapped bank 2 over itself
            b("INC", "zp", 0x34), b("LDA", "#", 1), b("TAM", "#", 0x10)
        else:
            b("NOP"), b("NOP"), b("NOP"), b("NOP"), b("NOP"), b("NOP")
        b("INC", "zp", 0x35), b("RTS")
        b.out += b"\xFF" * (0x100 - len(b.out)) + bytes((7 * k + 13 * n) & 0xFF for k in range(16))
        return b.bytes() + bytes([0xFF]) * (BANK - len(b.out))

    data = bytes((k * 37 + 5) & 0xFF if k % 2 == 0 else k // 2 % 2 for k in range(32))     # colours: 9 bits each
    data += bytes(v for k in range(16) for v in ((0x81, 0x42) if k < 8 else (0x18, 0x00)))  # a pattern
    data += bytes(v for k in range(16) for v in ((0xFF, 0x0F) if k < 8 else (0x3C, 0xC3)))  # another
    data += bytes((0xF0, 0x0F) * 16)                                                        # the sprite's first plane
    assert len(data) == 0x80
    data += bytes((0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77, 0x88)) + bytes(range(0x18, 0x80)) + bytes(0x50)
    return bank0 + bank(1) + bank(2) + data + bytes(BANK - len(data)), a.labels


def small(body, clock=0):
    """A card that starts, does `body` and waits for ever. clock: the picture's points at its top; those from the split on: 10.
    A body with a label "timer" answers the timer there."""
    a = Asm(0xE000)
    start(a)
    a("LDA", "#", clock), a("STA", "zp", 0x11)
    body(a)
    a("STZ", "abs", 0x1402), a("CLI")
    a.label("for_ever")
    a("BRA", "rel", "for_ever")
    a.label("irq1")
    a("PHA"), a("LDA", "abs", 0x0000), a("STA", "zp", 8), a("PLA")
    a("BBR5", "zprel", 8, "line"), a("INC", "zp", 0)
    a("PHA"), a("LDA", "zp", 0x11), a("STA", "abs", 0x0400), a("PLA")
    a.label("line")
    a("BBR2", "zprel", 8, "none")
    a("PHA"), a("LDA", "zp", 0x10), a("STA", "abs", 0x0400), a("PLA")
    a.label("none")
    a("RTI")
    return finish(a, ("irq1", "irq1", "timer" if "timer" in a.labels else "irq1", "irq1", "reset"))


def width(clock, dots, second=None):
    def body(a):
        video(a, clock, dots)
        a("LDA", "#", clock if second is None else second), a("STA", "zp", 0x10)
        vdc(a, 6, 64 + 100)
        vdc(a, 5, 0x008C)
    return small(body, clock)


def early():
    """Reads the pad right after the start, long before the first picture ends: both lines up, then both down."""
    def body(a):
        for k, lines in enumerate((3, 0)):
            a("LDA", "#", lines), a("STA", "abs", 0x1000), a("PHA"), a("PLA"), a("LDA", "abs", 0x1000), a("STA", "abs", RESULTS + k)
        video(a), vdc(a, 5, 0x0008)
    return small(body)


def supergrafx():
    """Asks what only that console answers: the second picture chip's memory and 32 KB of memory."""
    def body(a):
        for chip, v in ((0x0000, 0x1234), (0x0010, 0x5678)):
            for reg, x in ((0, 0x0100), (2, v), (1, 0x0100)):
                a("LDA", "#", reg), a("STA", "abs", chip), a("LDA", "#", x & 0xFF), a("STA", "abs", chip + 2), a("LDA", "#", x >> 8), a("STA", "abs", chip + 3)
            a("LDA", "#", 2), a("STA", "abs", chip)
        for k, at in enumerate((0x0002, 0x0003, 0x0012, 0x0013, 0x0008)):
            a("LDA", "abs", at), a("STA", "abs", RESULTS + k)
        a("LDA", "#", 0xF9), a("TAM", "#", 0x04), a("LDA", "#", 0x77), a("STA", "abs", 0x4000 + RESULTS - 0x2000 + 8)
        video(a), vdc(a, 5, 0x0008)
    return small(body)


def board():
    """A card with 2.5 MB: every bank begins with its number; the board's four choices show what is above 512 KB."""
    def body(a):
        for choice in range(4):
            a("LDA", "#", 0), a("TAM", "#", 0x40), a("STA", "abs", 0xDFF0 + choice)
            for k, bank in enumerate((0x01, 0x40, 0x7F)):
                a("LDA", "#", bank), a("TAM", "#", 0x40)
                for half in range(2):
                    a("LDA", "abs", 0xC000 + half), a("STA", "abs", RESULTS + choice * 8 + k * 2 + half)
        video(a), vdc(a, 5, 0x0008)
    first = small(body)
    return first + b"".join(b.to_bytes(2, "little") + bytes([0xFF]) * (BANK - 2) for b in range(1, 320))


def open_kept(a):
    """The backup memory at 4000, unlocked."""
    a("LDA", "#", 0x80), a("STA", "abs", 0x1807), a("LDA", "#", 0xF7), a("TAM", "#", 0x04)


def stuck(chip, copy=False):
    """Writes to a picture chip whose settings never give the processor a turn: the background is fetched in every line without
    a gap, and the table of sprites is copied in the few lines that are left. It marks the backup memory first and counts its writes there. chip: 0, or 0x10 for the SuperGrafx's second.
    copy: instead of single writes one long block copy, which begins at the chip and would end behind the mark."""
    def body(a):
        def put(reg, v):
            a("LDA", "#", reg), a("STA", "abs", chip), a("LDA", "#", v & 0xFF), a("STA", "abs", chip + 2), a("LDA", "#", v >> 8), a("STA", "abs", chip + 3)
        open_kept(a), a("LDA", "#", 0x5A), a("STA", "abs", 0x4020)
        if chip:
            video(a)
        for reg, v in ((5, 0), (6, 0), (7, 0), (8, 0), (9, 3), (0x0A, 0x0202), (0x0B, 0x041F), (0x0C, 0), (0x0D, 0x1FF), (0x0E, 0x0C), (0x0F, 0x10), (0x13, 0x7F00)):
            put(reg, v)
        a("STZ", "abs", 0x0400), put(5, 0x00C0)
        if copy:
            a.label("later")  # (the settings count from the next picture on: more than three pictures pass here)
            a("DEY"), a("BNE", "rel", "later"), a("DEX"), a("BNE", "rel", "later")
            a("ST0", "#", 2), a("TII", "block", "bytes", 2, 0x4040)
            a.label("bytes")  # never reached: a word, the choice of register 2 again, and more for it, which has to wait
            a.out += bytes((0x34, 0x12, 0x02, 0x00, 0x78, 0x56))
            return
        a.label("write")
        put(2, 0x1234), a("INC", "abs", 0x4021), a("BRA", "rel", "write")
    return small(body)


def banks():
    """Notes what each of the card's 128 banks shows at 1FF0 (bank 0: FF; the test fills the others with their number)."""
    def body(a):
        a("CLX")
        a.label("bank")
        a("TXA"), a("TAM", "#", 0x40), a("LDA", "abs", 0xDFF0), a("STA", "absx", RESULTS), a("INX"), a("BPL", "rel", "bank")
        video(a), vdc(a, 5, 0x0008)
    return small(body)


def chooser():
    """A 2.5 MB card whose code chooses another bank for itself while it runs: its first bank and the four that the board can show
    as bank 40. They hold the same routine, but each counts in places of its own: code that went on in the wrong one would leave
    other numbers behind."""
    def body(a):
        video(a), vdc(a, 5, 0x0008), a("LDA", "#", 0x40), a("TAM", "#", 0x10), a("CLI")
        a.label("again")
        a("JSR", "abs", 0x8000), a("BRA", "rel", "again")

    def one(k):
        b = Asm(0x8000)
        b("INC", "zp", 0x40 + k), b("LDA", "zp", 0x3F), b("INC", "a"), b("STA", "zp", 0x3F), b("AND", "#", 3), b("TAX")
        b("STA", "absx", 0xFFF0)  # the board listens in bank 0, which is always at E000: from here on it is another of the four
        b.label("other")
        for n in range(3):
            b("INC", "zp", 0x50 + 4 * n + k), b("INC", "absx", 0x2300 + 16 * n)
        b("LDX", "#", k), b("STA", "absx", 0xFFF0)
        b.label("back")
        b("INC", "zp", 0x60 + k), b("RTS")
        entered.update((b.org, b.labels["other"], b.labels["back"]))
        return b.bytes() + bytes([0xEA]) * (BANK - len(b.out))
    entered = set()  # the addresses a bank is entered at
    return small(body), [one(k) for k in range(4)], sorted(entered)


def lengths():
    """Copies of length 0, which are 65,536 bytes, from E000 once round to DFFF: this card's first bank again, whose last two bytes
    are where it starts (00 E0)."""
    def body(a):
        a("TIN", "block", 0xE000, 0x3000, 0), a("LDA", "abs", 0x3000), a("STA", "abs", RESULTS)
        a("TIA", "block", 0xE000, 0x3000, 0)
        for k in range(2):
            a("LDA", "abs", 0x3000 + k), a("STA", "abs", RESULTS + 1 + k)
        video(a), vdc(a, 5, 0x0008)
    return small(body)


def drive():
    """In the place of a System Card: talks to the CD drive as one does. Reads the disc's sector 5 (every byte 5 + its place in the
    sector) and leaves the sum, the status and the message; loads sector 6 into the sound chip's memory by its own way and reads two
    bytes back; starts the music of track 2 and takes a sample of each side; asks for the number of tracks."""
    def body(a):
        def cmd(*data):
            a("STA", "abs", 0x1800)
            for v in data:
                a("LDA", "#", v), a("JSR", "abs", "send")

        def keep(at):
            a("STA", "abs", RESULTS + at)
        a("BRA", "rel", "go")
        a.label("send")                                                 # one byte of a command, when the drive asks for it
        a("PHA")
        a.label("asks")
        a("LDA", "abs", 0x1800), a("AND", "#", 0x40), a("BEQ", "rel", "asks")
        a("PLA"), a("STA", "abs", 0x1801), a("LDA", "#", 0x80), a("STA", "abs", 0x1802)
        a.label("took")
        a("LDA", "abs", 0x1800), a("AND", "#", 0x40), a("BNE", "rel", "took"), a("STZ", "abs", 0x1802), a("RTS")
        a.label("wait")                                                 # until it wants something again: A says what
        a("LDA", "abs", 0x1800), a("AND", "#", 0x40), a("BEQ", "rel", "wait"), a("LDA", "abs", 0x1800), a("AND", "#", 0xF8), a("RTS")
        a.label("end")                                                  # the status, then the message, to 2205 on
        a("JSR", "abs", "wait"), a("CMP", "#", 0xD8), a("BNE", "rel", "end")
        for at in (5, 6):
            a("JSR", "abs", "wait"), a("LDA", "abs", 0x1801), keep(at)
            a("LDA", "#", 0x80), a("STA", "abs", 0x1802)
            a.label("gone%d" % at)
            a("LDA", "abs", 0x1800), a("AND", "#", 0x40), a("BNE", "rel", "gone%d" % at), a("STZ", "abs", 0x1802)
        a("RTS")
        a.label("go")
        video(a), vdc(a, 5, 0x0008)
        cmd(8, 0, 0, 5, 1, 0)
        a("STZ", "zp", 0x30), a("STZ", "zp", 0x31), a("STZ", "zp", 0x32)
        a.label("more")
        a("JSR", "abs", "wait"), a("CMP", "#", 0xC8), a("BNE", "rel", "read")
        a("LDA", "abs", 0x1808), a("CLC"), a("ADC", "zp", 0x30), a("STA", "zp", 0x30), a("BCC", "rel", "count"), a("INC", "zp", 0x31)
        a.label("count")
        a("INC", "zp", 0x32), a("BNE", "rel", "more"), a("INC", "zp", 0x33), a("BRA", "rel", "more")
        a.label("read")
        a("LDA", "zp", 0x30), keep(0), a("LDA", "zp", 0x31), keep(1), a("LDA", "zp", 0x32), keep(2), a("LDA", "zp", 0x33), keep(3)
        a("JSR", "abs", "end")
        a("LDA", "#", 0x80), a("STA", "abs", 0x180D), a("STZ", "abs", 0x180D)                       # the sound chip: reset
        a("STZ", "abs", 0x1808), a("STZ", "abs", 0x1809), a("LDA", "#", 3), a("STA", "abs", 0x180D), a("STZ", "abs", 0x180D)  # write from 0
        cmd(8, 0, 0, 6, 1, 0)
        a("JSR", "abs", "wait"), a("LDA", "#", 2), a("STA", "abs", 0x180B), a("JSR", "abs", "end"), a("STZ", "abs", 0x180B)
        a("LDA", "#", 0x10), a("STA", "abs", 0x1808), a("LDA", "#", 0x08), a("STA", "abs", 0x180D), a("STZ", "abs", 0x180D)
        for at in (8, 9, 10, 11):
            a("LDA", "abs", 0x180A), keep(at)
            a.label("busy%d" % at)
            a("LDA", "abs", 0x180C), a("BMI", "rel", "busy%d" % at)
        cmd(0xD8, 1, 2, 0, 0, 0, 0, 0, 0, 0x80)
        a("JSR", "abs", "end")
        cmd(0xD9, 3, 3, 0, 0, 0, 0, 0, 0, 0x80)
        a("JSR", "abs", "end")
        a("LDX", "#", 0), a("LDY", "#", 0)
        a.label("later")
        a("DEX"), a("BNE", "rel", "later"), a("DEY"), a("BNE", "rel", "later")
        for at in (12, 14):
            a("STA", "abs", 0x1805), a("LDA", "abs", 0x1805), keep(at), a("LDA", "abs", 0x1806), keep(at + 1)
            a("LDX", "#", 0)
            a.label("side%d" % at)
            a("DEX"), a("BNE", "rel", "side%d" % at)
        cmd(0xDE, 0, 0, 0, 0, 0, 0, 0, 0, 0)
        for at in (16, 17):
            a("JSR", "abs", "wait"), a("LDA", "abs", 0x1808), keep(at)
        a("LDA", "#", 0x5A), keep(18)
    return small(body)


def lock():
    """The backup memory's lock: writes a number and reads it back, open and locked in both ways."""
    def body(a):
        n = [RESULTS]

        def keep():
            a("STA", "abs", n[0])
            n[0] += 1

        def try_it(v):
            a("LDA", "#", v), a("STA", "abs", 0x4100), a("LDA", "abs", 0x4100), keep()
        a("LDA", "#", 0xF7), a("TAM", "#", 0x04)
        try_it(0x11)                                                                    # open when switched on
        a("LDA", "abs", 0x1803), try_it(0x33)                                           # reading 1803 locks it
        a("LDA", "#", 0x80), a("STA", "abs", 0x1807), a("LDA", "abs", 0x4100), keep()   # opened again: 11 is still there
        try_it(0x44)
        a("STZ", "abs", 0x1807), try_it(0x55)                                           # and locked by 1807
        a("LDA", "#", 0x80), a("STA", "abs", 0x1807), a("LDA", "abs", 0x4100), keep()
        a("LDA", "#", 0x37), a("STA", "abs", 0x47FF), a("LDA", "abs", 0x47FF), keep(), a("LDA", "abs", 0x4800), keep()  # its end
        video(a), vdc(a, 5, 0x0008)
    return small(body)


def answered():
    """Answers the timer all the time, whether it asks or not: now and then in the very cycle in which it begins to ask. Its interrupt
    must not come then. The routine counts how often it was called while the timer asked (20) and while it didn't (21)."""
    def body(a):
        a("LDA", "#", 0), a("STA", "abs", 0x0C00), a("LDA", "#", 1), a("STA", "abs", 0x0C01), a("STZ", "abs", 0x1402)
        video(a), vdc(a, 5, 0), a("CLI")
        a.label("answer")
        a("STA", "abs", 0x1403), a("INX"), a("BRA", "rel", "answer")
        a.label("timer")
        a("PHA"), a("LDA", "abs", 0x1403), a("AND", "#", 4), a("BEQ", "rel", "nobody"), a("INC", "zp", 0x20), a("BRA", "rel", "timer_end")
        a.label("nobody")
        a("INC", "zp", 0x21)
        a.label("timer_end")
        a("STA", "abs", 0x1403), a("PLA"), a("RTI")
    return small(body)


def memory():
    """What a card with 32 KB of its own has at banks 40 to 5F: written in 40 and 41, read there and in 44, where 40 comes again."""
    def body(a):
        def at(window, bank):
            a("LDA", "#", bank), a("TAM", "#", window)
        for k in (0, 1):
            at(0x04, 0x40 + k), a("LDA", "#", 0x71 + k), a("STA", "abs", 0x4100)
        for k, bank in enumerate((0x40, 0x41, 0x44, 0x60)):
            at(0x04, bank), a("LDA", "abs", 0x4100), a("STA", "abs", RESULTS + k)
        video(a), vdc(a, 5, 0x0008)
    return small(body)


def which():
    """Notes in the backup memory which console it runs on: 41 a SuperGrafx, 01 a TurboGrafx-16."""
    def body(a):
        open_kept(a), a("LDA", "abs", 0x1000), a("AND", "#", 0x40), a("ORA", "#", 1), a("STA", "abs", 0x4010), video(a), vdc(a, 5, 0x0008)
    return small(body)


def array(name, data):
    rows = [", ".join("%d" % v for v in data[i:i + 32]) for i in range(0, len(data), 32)]
    return "static const uint8_t %s[%d] = {\n%s};\n" % (name, len(data), ",\n".join(rows))


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("folder", type=Path)
    a = ap.parse_args()
    card, labels = show()
    text, code, _ = recompile.recompile(card)
    big = board()
    first, choices, entered = chooser()
    many = bytearray(first + bytes([0xEA]) * (319 * BANK))
    for k, bank in enumerate(choices):
        many[(0x40 + 0x40 * k) * BANK:(0x41 + 0x40 * k) * BANK] = bank
    many = Card(many)
    away, _ = emit_code(many, many.entries() + [((0x40 + 0x40 * k) * BANK - 0x8000, at, {}) for k in range(4) for at in entered], "away")
    hangs = stuck(0)
    waits, _ = emit_code(Card(hangs), Card(hangs).entries(), "stuck")
    out = ["/* Made by tools/pce_test/make_tests.py. */\n", array("show_card", card)]
    out += [array(n, d) for n, d in (("wide_card", width(0, 0x1F)), ("middle_card", width(1, 0x2A)), ("narrow_card", width(2, 0x3F)),
                                     ("mixed_card", width(0, 0x1F, 2)), ("super_card", supergrafx()), ("early_card", early()), ("board_first", big[:BANK]),
                                     ("stuck_card", hangs), ("stuck2_card", stuck(0x10)), ("stuck_copy_card", stuck(0, copy=True)), ("banks_card", banks()), ("away_first", first), ("away_banks", b"".join(choices)),
                                     ("lengths_card", lengths()), ("lock_card", lock()), ("answered_card", answered()), ("memory_card", memory()),
                                     ("which_card", which()), ("drive_card", drive()))]
    out.append("enum { show_results = 0x%X, show_busy = 0x%X, show_code = %d, board_banks = %d };\n" % (
        RESULTS, labels["busy"] - 0xE000, len(code.insns), len(big) // BANK))
    out.append("#ifdef PCE_CODE\n%s%s%s#endif\n" % (text, away, waits))
    os.makedirs(a.folder, exist_ok=True)
    recompile.write_if_changed(a.folder / "pce_test_programs.inc", "".join(out))
    files, found = recompile.library(card, "game", str(a.folder))
    print("TurboGrafx-16 test programs: %s -> %s" % (found, a.folder))
    want = ["game_000.c", "game_001.c", "game_002.c", "game_index.c"]
    if [os.path.basename(f) for f in files] != want:
        sys.exit("the library has other files than cmake/pce.cmake names: %s" % files)


if __name__ == "__main__":
    main()
