#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Writes the test game of recomparch_nes_machine_test: a whole .nes file (MMC3 board, battery) and its recompiled code.

    python tools/nes_test/make_machine.py <out.inc>
    python tools/nes_test/make_machine.py --family <out.inc>    the game of recomparch_nes_family_test

The program is ours, a few hundred bytes. It shows a page of one tile with a sprite on it, changes the background's colour
in the middle of the picture (the board's line counter), plays a tone, reads both pads, calls the same address in two banks
and counts how often it was started in the memory the battery keeps. machine_test.cpp says what has to come out.
"""

import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent.parent))

from m6502 import isa  # noqa: E402
from nes import recompile  # noqa: E402

OPCODES = {(i.name, i.mode): i.op for i in reversed(isa.TABLE)}  # reversed: the manual's opcode comes last and stays


class Program:
    def __init__(self, base):
        self.base, self.code, self.labels, self.holes = base, bytearray(), {}, []

    def label(self, name):
        self.labels[name] = self.base + len(self.code)

    def __call__(self, name, mode="", value=0):
        """One instruction; value: a number or a label's name."""
        size = isa.MODES[mode]
        self.code.append(OPCODES[name, mode])
        if isinstance(value, str):
            self.holes.append((len(self.code), size, value))
            value = 0
        self.code += value.to_bytes(size, "little")

    def store(self, *pairs):
        for addr, value in pairs:
            self("LDA", "#", value)
            self("STA", "abs", addr)

    def done(self):
        for at, size, name in self.holes:
            to = self.labels[name]
            if size == 1:
                to -= self.base + at + 1
                assert -128 <= to <= 127, name
            self.code[at:at + size] = (to & (0xFF if size == 1 else 0xFFFF)).to_bytes(size, "little")
        return bytes(self.code)


def main_bank():
    p = Program(0xE000)
    p.label("reset")
    p("SEI")
    p("CLD")
    p("LDX", "#", 0xFF)
    p("TXS")
    p.store((0x4017, 0x40), (0x2000, 0), (0x2001, 0), (0xA001, 0x80), (0xE000, 0))  # A001: the battery's memory on
    p("INC", "abs", 0x6000)
    for name in ("first", "second"):
        p.label(name)
        p("BIT", "abs", 0x2002)
        p("BPL", "rel", name)
    # colours: background 0F, tile 30 (white), sprite 16 (red)
    p.store((0x2006, 0x3F), (0x2006, 0x00), (0x2007, 0x0F), (0x2007, 0x30), (0x2007, 0x30), (0x2007, 0x30))
    p.store((0x2006, 0x3F), (0x2006, 0x11), (0x2007, 0x16), (0x2007, 0x16), (0x2007, 0x16))
    # tile 0 is empty, tile 1 full
    p.store((0x2006, 0x00), (0x2006, 0x00))
    p("LDA", "#", 0)
    p("LDX", "#", 16)
    p.label("empty")
    p("STA", "abs", 0x2007)
    p("DEX")
    p("BNE", "rel", "empty")
    for half, place in (("full", 0x00), ("sprites", 0x10)):  # behind it, and as the sprites' tile 1
        p.store((0x2006, place), (0x2006, 0x10))
        p("LDA", "#", 0xFF)
        p("LDX", "#", 16)
        p.label(half)
        p("STA", "abs", 0x2007)
        p("DEX")
        p("BNE", "rel", half)
    # the page: empty but for the tile at column 2, line 3 (2062)
    p.store((0x2006, 0x20), (0x2006, 0x00))
    p("LDA", "#", 0)
    p("LDY", "#", 4)
    p("TAX")
    p.label("page")
    p("STA", "abs", 0x2007)
    p("INX")
    p("BNE", "rel", "page")
    p("DEY")
    p("BNE", "rel", "page")
    p.store((0x2006, 0x20), (0x2006, 0x62), (0x2007, 1))
    # sprites: all below the picture but the first
    p("LDA", "#", 0xFF)
    p.label("hide")
    p("STA", "absx", 0x0200)
    p("INX")
    p("BNE", "rel", "hide")
    p.store((0x0200, 149), (0x0201, 1), (0x0202, 0), (0x0203, 128))
    # a tone: 1789773 / 16 / (253 + 1) = 440 a second, half of the time high, loudest
    p.store((0x4015, 1), (0x4000, 0xBF), (0x4001, 0), (0x4002, 253), (0x4003, 0))
    p.store((0x2006, 0), (0x2006, 0), (0x2005, 0), (0x2005, 0), (0x2000, 0x88), (0x2001, 0x1E))  # sprites' tiles at 1000
    p("CLI")
    p.label("loop")
    for bank in (0, 1):  # the same address, two banks
        p.store((0x8000, 6), (0x8001, bank))
        p("JSR", "abs", 0x8000)
        p("STA", "zp", 0x20 + bank)
    p("INC", "zp", 0x12)
    p("JMP", "abs", "loop")

    p.label("nmi")
    p("PHA")
    p("TXA")
    p("PHA")
    p.store((0x4014, 2))
    p.store((0x2006, 0x3F), (0x2006, 0x00), (0x2007, 0x0F), (0x2006, 0), (0x2006, 0), (0x2005, 0), (0x2005, 0))
    p.store((0xC000, 99), (0xC001, 0), (0xE000, 0), (0xE001, 0), (0x4016, 1), (0x4016, 0))
    p("LDX", "#", 8)
    p.label("pads")
    for pad in (0, 1):
        p("LDA", "abs", 0x4016 + pad)
        p("LSR", "a")
        p("ROR", "zp", 0x14 + pad)
    p("DEX")
    p("BNE", "rel", "pads")
    p("INC", "zp", 0x10)
    p("PLA")
    p("TAX")
    p("PLA")
    p("RTI")

    # line 99: the background turns blue (02). For that, drawing stops for a moment; with the address at 0 the page begins anew
    p.label("irq")
    p("PHA")
    p.store((0xE000, 0), (0x2001, 0), (0x2006, 0x3F), (0x2006, 0), (0x2007, 0x02), (0x2006, 0), (0x2006, 0), (0x2001, 0x1E))
    p("INC", "zp", 0x11)
    p("PLA")
    p("RTI")
    code = p.done()
    assert len(code) <= 0x1FFA
    vectors = b"".join(p.labels[n].to_bytes(2, "little") for n in ("nmi", "reset", "irq"))
    return code.ljust(0x1FFA, b"\xFF") + vectors


def other_bank(value):
    p = Program(0x8000)
    p("LDA", "#", value)
    p("CLC")
    p("ADC", "#", 1)
    p("RTS")
    return p.done().ljust(0x2000, b"\xFF")


def family_game():
    """Counts its starts at 6000, keeps what both pads hold at 6001 and 6002 and shows the first one's buttons as the
    picture's colour; a steady tone. Returns the file and where its BIT 6003 lies, which a test turns into INC."""
    p = Program(0xE000)
    p.label("reset")
    p("SEI")
    p("CLD")
    p("LDX", "#", 0xFF)
    p("TXS")
    p.store((0x4017, 0x40), (0x2000, 0), (0x2001, 0), (0xA001, 0x80), (0xE000, 0))
    p("INC", "abs", 0x6000)
    p.store((0x4015, 1), (0x4000, 0xBF), (0x4001, 0), (0x4002, 253), (0x4003, 0))
    p.label("loop")
    p.store((0x4016, 1), (0x4016, 0))
    p("LDX", "#", 8)
    p.label("pads")
    for pad in (0, 1):
        p("LDA", "abs", 0x4016 + pad)
        p("LSR", "a")
        p("ROR", "zp", 0x14 + pad)
    p("DEX")
    p("BNE", "rel", "pads")
    for pad in (0, 1):
        p("LDA", "zp", 0x14 + pad)
        p("STA", "abs", 0x6001 + pad)
    busy = len(p.code)
    p("BIT", "abs", 0x6003)
    p.label("wait")
    p("BIT", "abs", 0x2002)
    p("BPL", "rel", "wait")
    p.store((0x2006, 0x3F), (0x2006, 0x00))
    p("LDA", "zp", 0x14)
    p("STA", "abs", 0x2007)
    p.store((0x2006, 0x3F), (0x2006, 0x00))  # with the picture off, the colour the address points at is shown
    p("JMP", "abs", "loop")
    code = p.done().ljust(0x1FFA, b"\xFF") + p.labels["reset"].to_bytes(2, "little") * 3
    head = b"NES\x1A" + bytes([2, 0, 0x42, 0]) + bytes(8)
    return head + bytes(0x6000) + code, busy


def game():
    banks = [other_bank(0x40), other_bank(0x80), other_bank(0), main_bank()]
    head = b"NES\x1A" + bytes([2, 0, 0x42, 0]) + bytes(8)  # 32 KB of program, memory for tiles, board 4, battery
    return head + b"".join(banks)


class Timed(Program):
    """A program that counts the processor's cycles."""

    def __init__(self):
        super().__init__(0xE000)
        self.names = 0

    def wait(self, cycles):
        """Exactly so many cycles (2, 4 or more); X is lost."""
        while cycles >= 14:
            turns = min(255, (cycles - 4) // 5)
            self.names += 1
            self("LDX", "#", turns)
            self.label("wait%d" % self.names)
            self("DEX")
            self("BNE", "rel", "wait%d" % self.names)
            assert self.labels["wait%d" % self.names] >> 8 == (self.base + len(self.code)) >> 8, "a branch over a page takes a cycle more"
            cycles -= 5 * turns + 1
        if cycles & 1:
            self("BIT", "zp", 0)
            cycles -= 3
        for _ in range(cycles // 2):
            self("NOP")

    def wait_more(self, addr):
        """A fixed time and as many cycles more as the lowest five bits at addr say; A is lost."""
        self("LDA", "zp", addr)
        for bit in range(5):  # a set bit: on through the instructions; a clear one: past them, in 3 cycles
            name = "bit%d" % bit
            self("LSR", "a")
            self("BCC", "rel", name)
            self("BIT", "zp", 0) if bit else None
            for _ in range(((1 << bit) - 2) // 2 if bit else 1):
                self("NOP")
            self.label(name)
            assert (self.base + len(self.code)) >> 8 == (self.base + len(self.code) - 32) >> 8, "a branch over a page"


def timing_game(kind):
    """Programs that do one thing at another cycle in every picture, for what the picture chip does between two dots:
    "address": $2006 is written while the background is drawn; "data": $2007 is read then; "sprites": drawing is off over the
    end of one line and the whole next one. Only what a console does then brings the full tile onto the screen."""
    p = Timed()
    p.label("reset")
    p("SEI")
    p("CLD")
    p("LDX", "#", 0xFF)
    p("TXS")
    p.store((0x4017, 0x40), (0x2000, 0), (0x2001, 0))
    for name in ("first", "second"):
        p.label(name)
        p("BIT", "abs", 0x2002)
        p("BPL", "rel", name)
    p.store((0x2006, 0x3F), (0x2006, 0x01))
    p("LDA", "#", 0x30)
    p("LDX", "#", 0x1F)
    p.label("colours")
    p("STA", "abs", 0x2007)
    p("DEX")
    p("BNE", "rel", "colours")
    p.store((0x2006, 0x3F), (0x2006, 0x00), (0x2007, 0x0F))
    # both pages: tile 0 everywhere; their last 64 bytes, the colours, all set
    p.store((0x2006, 0x20), (0x2006, 0x00))
    p("LDY", "#", 16)
    p("LDX", "#", 0)
    p.label("page")
    p("LDA", "#", 0)
    p("CPX", "#", 0xC0)
    p("BCC", "rel", "tile")
    p("TYA")
    p("AND", "#", 3)
    p("CMP", "#", 1)  # (the fourth quarter of a page)
    p("BNE", "rel", "zero")
    p("LDA", "#", 0xFF)
    p("BNE", "rel", "tile")
    p.label("zero")
    p("LDA", "#", 0)
    p.label("tile")
    p("STA", "abs", 0x2007)
    p("INX")
    p("BNE", "rel", "page")
    p("DEY")
    p("BNE", "rel", "page")
    if kind == "address":  # the full tile in line 27 of the last page
        p.store((0x2006, 0x2F), (0x2006, 0x60))
        p("LDA", "#", 1)
        p("LDX", "#", 32)
        p.label("mark")
        p("STA", "abs", 0x2007)
        p("DEX")
        p("BNE", "rel", "mark")
    p("LDX", "#", 0)  # 64 sprites at line 60h: tile 0, colours 0, column 80h
    p.label("sprites")
    for value in (0x60, 0, 0, 0x80):
        p("LDA", "#", value)
        p("STA", "absx", 0x0200)
        p("INX")
    p("BNE", "rel", "sprites")
    p.store((0x2000, 0x80))
    p.label("loop")
    p("JMP", "abs", "loop")
    p.code += bytes(-len(p.code) % 256)
    p.label("nmi")
    p.store((0x4014, 2), (0x2006, 0), (0x2006, 0), (0x2005, 0), (0x2005, 0), (0x2001, 0x1E if kind == "sprites" else 0x0A))
    lines = {"address": 26, "data": 26, "sprites": 0x62}[kind]
    p.wait((21 + lines) * 341 // 3 - 620 + (73 if kind == "sprites" else 0))
    p("INC", "zp", 0x10)
    p.wait_more(0x10)
    if kind == "address":
        p.store((0x2006, 0x2F), (0x2006, 0))
    elif kind == "data":
        p("LDA", "abs", 0x2007)
    else:
        p.store((0x2001, 0))
        p.wait(232 - 6)
        p.store((0x2001, 0x1E))
    p.wait(130)
    p.store((0x2006, 0), (0x2006, 0), (0x2001, 0))  # (address 0 first: with drawing off, a colour it points at would be shown)
    p("RTI")
    code = p.done()
    vectors = b"".join(p.labels[n].to_bytes(2, "little") for n in ("nmi", "reset", "reset"))
    tiles = bytearray(0x2000)
    if kind == "data":
        tiles[0xFF] = 0xFF  # what the address of tile 0's lines becomes with FF as its low half
    else:
        full = 1 if kind == "address" else 0x60
        tiles[full * 16:full * 16 + 16] = b"\xFF" * 16
    head = b"NES\x1A" + bytes([1, 1, 1, 0]) + bytes(8)
    return head + bytes(0x2000) + code.ljust(0x1FFA, b"\xFF") + vectors + bytes(tiles)


def sample_game():
    """One sample byte over and over at the fastest rate (54 cycles a bit); the slowest rate (428) is written at another cycle
    in every turn, then the fastest again. machine_test.cpp looks at when the bytes are fetched."""
    p = Timed()
    p.label("reset")
    p("SEI")
    p.store((0x4017, 0x40), (0x2000, 0), (0x2001, 0), (0x4010, 0x4F), (0x4012, 0), (0x4013, 0), (0x4015, 0x10))
    p.label("loop")
    p("INC", "zp", 0x10)
    p.wait(1003)
    p.wait_more(0x10)
    p.store((0x4010, 0x40))
    p.wait(5003)
    p.store((0x4010, 0x4F))
    p("JMP", "abs", "loop")
    head = b"NES\x1A" + bytes([1, 1, 0, 0]) + bytes(8)
    return head + bytes(0x2000) + p.done().ljust(0x1FFA, b"\xFF") + p.labels["reset"].to_bytes(2, "little") * 3 + bytes(0x2000)


def rows_of(data):
    return ",\n".join("    " + ",".join(map(str, data[i:i + 32])) for i in range(0, len(data), 32))


def main():
    if sys.argv[1] == "--family":
        data, busy = family_game()
        Path(sys.argv[2]).write_text("static const unsigned char family_game[%d] = {\n%s};\nstatic const int family_game_busy = %d;\n" % (len(data), rows_of(data), busy),
                                     encoding="utf-8", newline="\n")
        return
    data = game()
    # which bank lies at 8000 can't be seen in the call: the console's list of missed places says it
    text, code, _ = recompile.recompile(data, "0 32768\n8192 32768\n")
    rows = ",\n".join("    " + ",".join(map(str, data[i:i + 32])) for i in range(0, len(data), 32))
    timed = [timing_game(kind) for kind in ("address", "data", "sprites")] + [sample_game()]
    more = "static const unsigned char timing_games[%d][%d] = {\n%s};\n" % (len(timed), len(timed[0]), ",\n".join("{" + rows_of(d) + "}" for d in timed))
    Path(sys.argv[1]).write_text("static const unsigned char test_game[%d] = {\n%s};\n%s#ifdef NES_CODE\n%s#endif\n" % (len(data), rows_of(data), more, text),
                                 encoding="utf-8", newline="\n")
    print("NES machine test: %d bytes, %d instructions recompiled" % (len(data), len(code.insns)))


if __name__ == "__main__":
    main()
