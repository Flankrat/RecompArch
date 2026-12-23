#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Writes the test game of recomparch_nes_machine_test: a whole .nes file (MMC3 board, battery) and its recompiled code.

    python tools/nes_test/make_machine.py <out.inc>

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


def game():
    banks = [other_bank(0x40), other_bank(0x80), other_bank(0), main_bank()]
    head = b"NES\x1A" + bytes([2, 0, 0x42, 0]) + bytes(8)  # 32 KB of program, memory for tiles, board 4, battery
    return head + b"".join(banks)


def main():
    data = game()
    # which bank lies at 8000 can't be seen in the call: the console's list of missed places says it
    text, code, _ = recompile.recompile(data, "0 32768\n8192 32768\n")
    rows = ",\n".join("    " + ",".join(map(str, data[i:i + 32])) for i in range(0, len(data), 32))
    Path(sys.argv[1]).write_text("static const unsigned char test_game[%d] = {\n%s};\n#ifdef NES_CODE\n%s#endif\n" % (len(data), rows, text),
                                 encoding="utf-8", newline="\n")
    print("NES machine test: %d bytes, %d instructions recompiled" % (len(data), len(code.insns)))


if __name__ == "__main__":
    main()
