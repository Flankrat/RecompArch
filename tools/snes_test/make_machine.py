#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Makes the programs recomparch_snes_machine_test runs on a whole SNES, and their recompiled code.

    python tools/snes_test/make_machine.py <out.inc>

Cartridges and their sound programs, our own, written here instruction by instruction; no game file and
nothing from a console:
  picture  draws, copies, saves, sends a sound program and makes a tone
  silent   the same without a word to the sound side
  twice    sends one sound program after the other
  lost     its sound program jumps to where nothing is
  talk     lets the two processors talk without a pause and depends on every cycle of both. It uses what makes recompiling
           hard: changing register widths, jumps through tables, code in RAM, transfers that stop the processor, and a
           sound program that writes over itself
  superfx  a Super FX cartridge: the chip runs a small program of ours while the 65816 waits in RAM (see superfx())
  fxrom    a Super FX cartridge whose 65816 runs on in the program the chip has taken (see fxrom()); fxromdma and
           fxromhdma the same with the chip started by a memory transfer
  sa1      an SA-1 cartridge: the SA-1 (a second 65816) runs a small program of ours from the cartridge (see sa1())
  sa1irq, sa1dma, sa1speed, sa1move, sa1size15, sa1size30   more of them: interrupts both ways, the SA-1's own transfers
           and write protection, what its accesses cost, program parts switched under running code, programs of 1.5 and 3 MB
  sdd1, spc7110, spc7110clock, obc1   cartridges with these chips: what they unpack or calculate, and program parts that move
And three without sound, run interpreted only: edge_dma, edge_hdma, edge_start move an interrupt one dot a picture past
the cycle a memory transfer starts in (see edge()).
"""

import argparse
import random
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent.parent))

from gsu import emit_blocks as gsu  # noqa: E402
from snes import recompile  # noqa: E402

GSU_PROGRAMS = 40    # gsu0 .. gsu39: superfx() with gsu_random(seed) as the chip's program, and its recompiled Super FX code
GSU_PIECES = 40      # pieces (instructions with their prefixes, branches, loops) in each: longer programs grow the C fast


class Program:
    """Bytes at an address. Words: numbers, "=name" (here), "name" (its address, 2 bytes), "~name" (distance, 1 byte)."""

    def __init__(self, start, size, fill):
        self.start, self.bytes, self.at, self.names, self.later = start, bytearray([fill] * size), start, {}, []

    def to(self, address):
        self.at = address
        return self

    def put(self, *words):
        for w in words:
            if isinstance(w, int):
                self.bytes[self.at - self.start] = w
                self.at += 1
            elif w[0] == "=":
                self.names[w[1:]] = self.at
            else:
                self.later.append((self.at, w))
                self.at += 1 if w[0] == "~" else 2
        return self

    def set(self, reg, *values):                    # LDA #v, STA reg
        for v in values:
            self.put(0xA9, v, 0x8D, reg & 255, reg >> 8)

    def done(self):
        for at, w in self.later:
            i = at - self.start
            if w[0] == "~":
                self.bytes[i] = self.names[w[1:]] - at - 1 & 255
                assert -129 < self.names[w[1:]] - at - 1 < 128
            else:
                self.bytes[i:i + 2] = self.names[w].to_bytes(2, "little")
        return bytes(self.bytes)


def begin():
    """The beginning of each cartridge: 16-bit X and Y, 8-bit A, a stack, a red letter on blue, a byte in the save."""
    r = Program(0x8000, 0x8000, 0xDB)                        # what is left over stops the processor (STP)
    r.put(0x78, 0x18, 0xFB, 0xC2, 0x10, 0xE2, 0x20)         # SEI, CLC, XCE, REP #10, SEP #20
    r.put(0xA2, 0xFF, 0x1F, 0x9A)                           # LDX #1FFF, TXS
    r.set(0x2100, 0x80)                                     # picture off
    r.set(0x2121, 0)
    r.set(0x2122, 0x00, 0x7C, 0x1F, 0x00)                   # colour 0 blue, 1 red
    r.set(0x2115, 0x80)                                     # VRAM: next word after the upper byte
    r.set(0x2116, 0x08), r.set(0x2117, 0x10)                # word 1008: picture 1 of the set at 1000
    r.set(0x4300, 0x01), r.set(0x4301, 0x18)                # transfer 0: pairs to 2118, 2119
    r.set(0x4302, 0x00), r.set(0x4303, 0x90), r.set(0x4304, 0x00)   # from 00:9000
    r.set(0x4305, 16), r.set(0x4306, 0)
    r.set(0x420B, 1)
    r.set(0x2116, 98), r.set(0x2117, 0)                     # column 2, row 3 of the map at 0
    r.set(0x2118, 1), r.set(0x2119, 0)
    r.set(0x2105, 0), r.set(0x2107, 0), r.set(0x210B, 1), r.set(0x212C, 1)
    r.put(0xA9, 0x5A, 0x8F, 0x34, 0x12, 0x70)               # LDA #5A, STA 70:1234
    return r


def end(r, title, irq=None, kind=0x02, chip_ram=None, wiring=0x20):
    """The interrupt (count, wait until the pads are read, keep them), the letter, the header with its sums; `irq`: where the
    native IRQ goes (else to an STP); `kind`: the header's ROM/RAM/chip byte; `chip_ram`: the chip's RAM size at FFBD;
    `wiring`: the map byte (20 LoROM, 23 SA-1)."""
    if chip_ram is not None:
        r.to(0xFFBD).put(chip_ram)
    r.to(0x8800).put(0x48, 0xE6, 0x10, "=on", 0xAD, 0x12, 0x42, 0x4A, 0x90, "~on", "=off", 0xAD, 0x12, 0x42, 0x4A, 0xB0, "~off")
    r.put(0xAD, 0x18, 0x42, 0x85, 0x12, 0xAD, 0x19, 0x42, 0x85, 0x13, 0x68, 0x40)       # LDA 4218, STA 12, ..., PLA, RTI
    r.to(0x9000).put(*[0xFF, 0x00] * 8)
    r.to(0xFFC0).put(*title.ljust(21).encode())
    r.put(wiring, kind, 0x05, 0x03, 0x01, 0x00, 0x00, 0xFF, 0xFF, 0x00, 0x00)           # map, RAM and battery, 32 KB, 8 KB, sums
    r.to(0xFFE4).put(*[0xE0, 0xFF] * 14)                    # the interrupts nobody uses: to an STP
    r.to(0xFFE0).put(0xDB, 0xDB, 0xDB, 0xDB)
    r.to(0x8880).put(0xE6, 0x2E, 0x40)                      # the interrupt in the old mode: INC 2E, RTI
    r.to(0xFFEA).put(0x00, 0x88)
    if irq:
        r.to(0xFFEE).put(irq & 255, irq >> 8)
    r.to(0xFFFA).put(0x80, 0x88)
    r.to(0xFFFC).put(0x00, 0x80)
    total = sum(r.done()) & 0xFFFF
    r.to(0xFFDC).put(~total & 255, ~total >> 8 & 255, total & 255, total >> 8)
    return r.done()


def upload(r, name, address, data):
    """Sends a sound program from `address` in the cartridge to 0200 and starts it, as the sound chip's start-up conversation
    wants it: wait for AA and BB; place, kind and CC; each byte with its number; a last number at least 2 higher."""
    here = r.at
    r.to(address).put(*data).to(here)
    r.put(0xA2, 0xAA, 0xBB, "=%s0" % name, 0xEC, 0x40, 0x21, 0xD0, "~%s0" % name)       # LDX #BBAA, CPX 2140, BNE
    r.put(0xA2, 0x00, 0x02, 0x8E, 0x42, 0x21)                                          # LDX #0200, STX 2142
    r.set(0x2141, 1), r.set(0x2140, 0xCC)
    r.put("=%s1" % name, 0xCD, 0x40, 0x21, 0xD0, "~%s1" % name, 0xA2, 0x00, 0x00)       # CMP 2140, BNE, LDX #0
    r.put("=%s2" % name, 0xBD, address & 255, address >> 8, 0x8D, 0x41, 0x21, 0x8A, 0x8D, 0x40, 0x21)   # byte to 2141, number to 2140
    r.put("=%s3" % name, 0xCD, 0x40, 0x21, 0xD0, "~%s3" % name, 0xE8, 0xE0, len(data) & 255, len(data) >> 8, 0xD0, "~%s2" % name)
    r.put(0xA2, 0x00, 0x02, 0x8E, 0x42, 0x21, 0x9C, 0x41, 0x21)                        # start at 0200, STZ 2141
    r.set(0x2140, (len(data) + 1 & 255) or 1)
    r.put("=%s4" % name, 0xCD, 0x40, 0x21, 0xD0, "~%s4" % name)


def picture(sounds):
    r = begin()
    for k, data in enumerate(sounds):
        if k:                                               # let the one before play, then send it back to its beginning
            r.put(0xA0, 0x00, 0x10, "=play%d" % k, *[0xEA] * 20, 0x88, 0xD0, "~play%d" % k)     # LDY #1000, NOP ..., DEY, BNE
            r.set(0x2140, 0xF0)
        upload(r, "send%d" % k, 0xA000 + 0x400 * k, data)
    r.put("=blank", 0xAD, 0x12, 0x42, 0x30, "~blank")       # LDA 4212, BMI: not between two pictures, the pads are read there
    r.set(0x2100, 0x0F), r.set(0x4200, 0x81)                # picture on; interrupt and pads once a picture
    r.put("=loop", 0xCB)                                    # WAI
    if sounds:
        r.put(0xA5, 0x10, 0x8D, 0x40, 0x21, 0xAD, 0x41, 0x21, 0x85, 0x14)   # LDA 10, STA 2140, LDA 2141, STA 14
    r.put(0xE6, 0x16, 0x80, "~loop")                        # INC 16, BRA loop
    return end(r, "RECOMPARCH TEST")


def talk():
    r = begin()
    r.put(0xC2, 0x30, 0xA2, "ram", 0xA0, 0x00, 0x20, 0xA9, 0x0F, 0x00, 0x8B, 0x54, 0x7E, 0x00, 0xAB, 0xE2, 0x20)  # MVN: "ram" to 7E:2000
    r.set(0x2100, 0x0F), r.set(0x4200, 0x81)
    r.put("=loop", 0xE6, 0x20, 0xA5, 0x20, 0x8D, 0x40, 0x21, 0x8D, 0x42, 0x21)          # INC 20, LDA 20, STA 2140, STA 2142
    r.put(0x20, "work")                                     # JSR work
    r.put("=wait", 0xAD, 0x41, 0x21, 0xC5, 0x20, 0xD0, "~wait")                         # until the sound side answers the number
    r.put(0x18, 0x6D, 0x43, 0x21, 0x65, 0x22, 0x85, 0x22)   # CLC, ADC 2143, ADC 22, STA 22: its free-running counter
    r.put(0x4D, 0x42, 0x21, 0xA6, 0x24, 0x9F, 0x00, 0x30, 0x7E, 0xE8, 0xE0, 0x00, 0x40)  # EOR 2142, LDX 24, STA 7E3000,X, INX, CPX #4000
    r.put(0xD0, "~more", 0xA2, 0x00, 0x00, "=more", 0x86, 0x24, 0x80, "~loop")           # and all of them kept
    r.put("=work", 0x08, 0xC2, 0x30, 0xA5, 0x20, 0x29, 0x07, 0x00, 0x0A, 0xAA)           # PHP, REP #30, LDA 20, AND #7, ASL, TAX
    r.put(0xBC, "waits", "=down", 0x88, 0xD0, "~down")      # LDY waits,X, DEY, BNE
    r.put(0xFC, "table", 0x28, 0x60)                        # JSR (table,X), PLP, RTS
    r.put("=waits", *[b for n in (1, 2, 5, 3, 9, 1, 40, 7) for b in (n, 0)])
    r.put("=table", "times", "copy", "far", "move", "times", "far", "narrow", "copy")
    r.put("=times", 0xE2, 0x20, 0xA5, 0x22, 0x8D, 0x02, 0x42, 0xA5, 0x20, 0x8D, 0x03, 0x42)  # the console's multiplier
    r.put(0xEA, 0xEA, 0xAE, 0x16, 0x42, 0x86, 0x26, 0x60)   # NOP, NOP, LDX 4216 (in time or not), STX 26, RTS
    r.put("=copy", 0xE2, 0x20)                              # a transfer from the cartridge to 7E:2100
    r.set(0x4310, 0x00), r.set(0x4311, 0x80), r.set(0x4312, 0x00), r.set(0x4313, 0x80), r.set(0x4314, 0x00)
    r.set(0x4315, 0x25), r.set(0x4316, 0x00), r.set(0x2181, 0x00), r.set(0x2182, 0x21), r.set(0x2183, 0x00), r.set(0x420B, 2)
    r.put(0x60)
    r.put("=far", 0x22, 0x00, 0x20, 0x7E, 0x60)             # JSL 7E:2000, RTS
    r.put("=ram", 0xE2, 0x30, 0xA5, 0x20, 0x0A, 0x69, 0x05, 0x85, 0x28, 0xC2, 0x30, 0x6B)  # SEP #30, ..., STA 28, REP #30, RTL
    r.put("=move", 0x8B, 0xA2, 0x00, 0x80, 0xA0, 0x80, 0x21, 0xA9, 0x06, 0x00, 0x54, 0x7E, 0x00, 0xAB, 0x60)       # PHB, MVN of 7, PLB, RTS
    r.put("=narrow", 0xF8, 0xA5, 0x2A, 0x69, 0x99, 0x01, 0x85, 0x2A, 0xD8)               # decimal: ADC #0199
    r.put(0x3B, 0x85, 0x2C, 0x38, 0xFB, 0xA9, 0x11, 0x48, 0x68, 0x18, 0xFB)             # a few steps in the old processor's mode,
    r.put(0xC2, 0x30, 0xA5, 0x2C, 0x1B, 0x60)                                           # and the stack pointer it cut, put back
    return end(r, "RECOMPARCH TALK")


def edge(kind):
    """64 pictures, one a step: an interrupt (line 100, or line 0) comes one dot later each time, past the cycle a memory
    transfer starts in. What was seen goes to 7E:1000 + 4 x step. A transfer hides the interrupt lines only in the cycle it
    starts in (runtime/retro_mesen/snes_machine.cpp, SnesCpu::Sync), so an interrupt is taken one cycle or instruction later
    there and nowhere else.
      dma    the processor runs: asks for a transfer (MDMAEN) and goes on; the IRQ handler keeps the dot it began at and
             where it came from (its return address)
      hdma   the processor sleeps (WAI with I set) while the line's HDMA starts; it keeps the dot it woke at and the line
      start  the same at the start of a picture with no HDMA channel on: that asks for a transfer that never comes, and
             hides nothing"""
    r = begin()
    r.set(0x4300, 0x00), r.set(0x4301, 0x80)                # transfer 0: to the RAM port (2180), from 00:9000
    r.set(0x2181, 0x00), r.set(0x2182, 0x40), r.set(0x2183, 0x00)   # to 7E:4000
    if kind == "hdma":                                      # HDMA 1: every line a byte to 2132 (the colour added)
        r.set(0x4310, 0x00), r.set(0x4311, 0x32), r.set(0x4312, 0x00), r.set(0x4313, 0x91), r.set(0x4314, 0x00), r.set(0x420C, 2)
    r.set(0x4209, 0 if kind == "start" else 100), r.set(0x420A, 0), r.set(0x4208, 0)
    r.set(0x4200, 0x30)                                     # IRQ at a line and dot; no NMI, no pads
    r.put(0x64, 0x30, 0xA2, 0x00, 0x00)                     # STZ 30 (the step), LDX #0
    r.put("=loop")
    base = {"dma": 120, "hdma": 250, "start": 0}[kind]
    if kind == "dma":
        r.set(0x4207, 20)                                   # wake at dot 20 of line 100; from there all is the same each time
        r.put(0xAD, 0x11, 0x42, 0xCB, 0xAD, 0x11, 0x42)     # LDA 4211 (line down), WAI, LDA 4211
    r.put(0xA5, 0x30, 0x18, 0x69, base, 0x8D, 0x07, 0x42)   # LDA 30, CLC, ADC #base, STA 4207: the dot of the interrupt
    r.put(0xA9, 0x00, 0x69, 0x00, 0x8D, 0x08, 0x42)         # LDA #0, ADC #0, STA 4208: its ninth bit
    if kind == "dma":
        r.set(0x4305, 4)                                    # 4 bytes
        r.put(0x58, *[0xEA] * 21)                           # CLI, NOP ... (to dot 150 or so)
        r.set(0x420B, 1)                                    # the transfer
        r.put(*[0xEA] * 48, 0x78)                           # NOP ... (each at its own place), SEI
    else:
        r.put(0xAD, 0x11, 0x42, 0xCB)                       # LDA 4211, WAI (I is set: it wakes and goes on)
        r.put(0xAD, 0x37, 0x21, 0xAD, 0x3F, 0x21)           # LDA 2137 (keep the counters), LDA 213F
        r.put(0xAD, 0x3C, 0x21, 0x9D, 0x00, 0x10, 0xAD, 0x3C, 0x21, 0x29, 0x01, 0x9D, 0x01, 0x10)   # the dot to 1000,X
        r.put(0xAD, 0x3D, 0x21, 0x9D, 0x02, 0x10, 0xAD, 0x3D, 0x21, 0x29, 0x01, 0x9D, 0x03, 0x10)   # the line to 1002,X
    r.put(0xE6, 0x30, 0xE8, 0xE8, 0xE8, 0xE8, 0xE0, 0x00, 0x01, 0xF0, 0x03, 0x4C, "loop")      # INC 30, 4 x INX, CPX #0100, BEQ, JMP loop
    r.put("=stop", 0x80, 0xFE)                              # BRA here
    # The IRQ keeps A: it can come between LDA #1 and STA 420B, and with A changed (4211's 80 + open bus 42 = C2) that STA
    # would start transfers 1, 6 and 7 with their 64 KB counts, which stops the processor for frames (as a console would).
    r.to(0x8900).put(0x2C, 0x37, 0x21, 0x48, 0xAD, 0x3F, 0x21)  # the IRQ: BIT 2137 (keep the counters, A untouched), PHA
    r.put(0xAD, 0x3C, 0x21, 0x9D, 0x00, 0x10, 0xAD, 0x3C, 0x21, 0x29, 0x01, 0x9D, 0x01, 0x10)       # the dot
    r.put(0xA3, 0x03, 0x9D, 0x02, 0x10, 0xA3, 0x04, 0x9D, 0x03, 0x10)                               # where it came from (A is at 1,S)
    r.put(0xAD, 0x11, 0x42, 0x68, 0x40)                     # LDA 4211, PLA, RTI
    r.to(0x9100).put(0xFF, *range(127), 0xFF, *range(127), 0)       # HDMA: 127 lines a byte each, twice
    return end(r, "RECOMPARCH EDGE", irq=0x8900)


def gsu_random(seed):
    """A random Super FX program of the kinds tools/gsu/emit_blocks.py recompiles (stage B's first slice), at A000, ending in
    STOP: register arithmetic with every prefix (WITH/FROM/TO, ALT1-3, MOVE, MOVES, #n forms), IBT/IWT, shifts, forward
    branches with an instruction behind them (half of them with a prefix pending, which that instruction runs with), short
    LOOPs, IWT values often at the edges (FFFF 8000 7FFF 0000 00FF). R12/R13 belong to the loops, R14/R15 are never written
    (a write starts a ROM read or a jump, not in the slice). Our own; tests GsuLockstep in machine_test.cpp."""
    rng = random.Random(seed)
    alu = [0x50, 0x60, 0x70, 0xC0]                          # ADD SUB AND OR (+ register or #n in the low nibble)
    simple = [0x03, 0x04, 0x4D, 0x4F, 0x70, 0x95, 0x96, 0x97, 0x9E, 0xC0]

    def reg(top=12):
        return rng.randrange(top)

    def chunk():
        """One self-contained instruction with its prefixes: no prefix pending after it."""
        k = rng.randrange(10)
        pre = []
        if k < 4:                                           # ALU with optional FROM/TO or WITH and ALT1/2/3
            if rng.random() < 0.5:
                pre.append(0x20 | reg())
            else:
                if rng.random() < 0.5:
                    pre.append(0xB0 | reg(16))
                if rng.random() < 0.5:
                    pre.append(0x10 | reg())
            alt = rng.choice((None, 0x3D, 0x3E, 0x3F))
            if alt:
                pre.append(alt)
            low = rng.randrange(1, 16) if alu[k] in (0x70, 0xC0) else rng.randrange(16)
            return pre + [alu[k] | low]
        if k == 4:
            return [rng.choice((0xD0, 0xE0)) | reg()]       # INC / DEC
        if k == 5:
            return [0xA0 | reg(), rng.randrange(256)]       # IBT
        if k == 6:                                          # IWT, often with edge values (DIV2 of -1, overflow)
            w = rng.choice((0xFFFF, 0x8000, 0x7FFF, 0x0000, 0x00FF, rng.randrange(65536), rng.randrange(65536), rng.randrange(65536)))
            return [0xF0 | reg(), w & 255, w >> 8]
        if k == 7:                                          # MOVE Rb,Ra (WITH a, TO b) / MOVES Ra,Rb (WITH a, FROM b)
            return [0x20 | reg(16), 0x10 | reg()] if rng.random() < 0.5 else [0x20 | reg(), 0xB0 | reg(16)]
        op = rng.choice(simple)
        if rng.random() < 0.5:
            pre.append(0xB0 | reg(16))
        if rng.random() < 0.5:
            pre.append(0x10 | reg())
        if op == 0x96 and rng.random() < 0.5:
            pre.append(0x3D)                                # DIV2
        return pre + [op]

    def slot():                                             # behind a branch: one byte, no prefix
        return [rng.choice((0x01, 0xD0 | reg(), 0xE0 | reg(), 0x50 | reg(16), 0x4F, 0x03))]

    code = []
    for n in range(12):
        code += [0xF0 | n, rng.randrange(256), rng.randrange(256)]          # IWT Rn: something to work on
    for _ in range(GSU_PIECES):
        k = rng.randrange(8)
        if k < 6:
            code += chunk()
        elif k == 6:                                        # a forward branch over a few chunks
            over = sum((chunk() for _ in range(rng.randrange(1, 4))), [])
            behind = slot()
            # half the time a prefix is pending before the branch: the instruction behind it runs with it
            pending = [rng.choice((0x20 | reg(), 0x3D, 0x3E, 0x3F, 0x10 | reg(), 0xB0 | reg(16)))] if rng.random() < 0.5 else []
            code += pending + [rng.randrange(5, 16), 1 + len(over)] + behind + over
        else:                                               # LOOP: IWT R12,#n; IWT R13,#top; top: body; LOOP; slot
            body = sum((chunk() for _ in range(rng.randrange(1, 4))), [])
            top = 0xA000 + len(code) + 6
            code += [0xFC, rng.randrange(1, 6), 0, 0xFD, top & 255, top >> 8] + body + [0x3C] + slot()
    return bytes(code + [0x00, 0x01])                        # STOP (and a NOP the chip reads ahead)


def superfx(chip=None, title="RECOMPARCH SUPER FX"):
    """A Super FX cartridge (header kind 15: ROM, Super FX, RAM, battery; 32 KB of the chip's RAM). The Super FX adds 1 to 100
    in a loop and stores the sum (5050 = 13BA) as a word at 0100 of its RAM, then stops. While it runs the cartridge's
    program belongs to it (the 65816 reads 0s and 1s there), so the 65816 starts it and waits from the console's RAM
    (7E:0200) until the chip's GO bit is clear, then keeps what it finds: 7E:0040-41 the sum read at 70:0100, 7E:0042 the
    chip's flags (3031; bit 7: it asked for an interrupt), 7E:0043 the first byte of the chip's program read at 40:A000 (the
    program's whole view in banks 40-5F; A0), 7E:0046-47 how many turns the 65816 waited (the chip's speed against its own).
    (10-13 are the interrupt's.)
    The chip's instructions are written here from the Super FX's published description; no game's code."""
    r = begin()
    here = r.at
    if chip is not None:                                    # another program for the chip (gsu_random)
        r.to(0xA000).put(*chip)
    else:
        r.to(0xA000).put(0xA0, 0x00, 0xA1, 0x00)            # the chip's program: IBT R0,#0; IBT R1,#0
        r.put(0xFC, 100, 0x00, 0xFD, "gloop")               # IWT R12,#100; IWT R13,#gloop
        r.put("=gloop", 0xD1, 0x51, 0x3C, 0x01)             # INC R1; ADD R1 (R0 += R1); LOOP (R12-1, on to R13 if not 0); NOP after it
        r.put(0xF2, 0x00, 0x01, 0x32, 0x00, 0x01)           # IWT R2,#0100; STW (R2); STOP; NOP
    r.to(here)
    # in RAM: LDA #A0, STA 301F (R15's upper byte: that starts the chip), then INX, LDA 3030, AND #20, BNE back, RTL: X counts
    # the turns the 65816 waited, which pins the chip's speed against the 65816's (a chip run too seldom still finishes)
    for k, b in enumerate((0xA9, 0xA0, 0x8D, 0x1F, 0x30, 0xE8, 0xAD, 0x30, 0x30, 0x29, 0x20, 0xD0, 0xF8, 0x6B)):
        r.set(0x0200 + k, b)
    r.set(0x3037, 0x00), r.set(0x3039, 0x00), r.set(0x3034, 0x00)                      # interrupt on, standard clock, bank 00
    r.set(0x303A, 0x18)                                     # the chip may use the program and its RAM
    r.set(0x301E, 0x00)                                     # R15's lower byte
    r.put(0xA2, 0x00, 0x00, 0x22, 0x00, 0x02, 0x7E)         # LDX #0, JSL 7E:0200
    r.put(0x86, 0x46)                                       # STX 46: the turns waited
    r.put(0xAD, 0x31, 0x30, 0x85, 0x42)                     # LDA 3031 (its flags; clears the interrupt), STA 42
    r.put(0xAF, 0x00, 0x01, 0x70, 0x85, 0x40, 0xAF, 0x01, 0x01, 0x70, 0x85, 0x41)       # LDA 70:0100, STA 40, LDA 70:0101, STA 41
    r.put(0xAF, 0x00, 0xA0, 0x40, 0x85, 0x43)               # LDA 40:A000, STA 43
    r.put("=blank", 0xAD, 0x12, 0x42, 0x30, "~blank")       # as picture(): then pictures and pads, a WAI loop
    r.set(0x2100, 0x0F), r.set(0x4200, 0x81)
    r.put("=loop", 0xCB, 0xE6, 0x16, 0x80, "~loop")
    return end(r, title, kind=0x15, chip_ram=5)


def fxrom(start="write", number=0, keep=False):
    """Super FX cartridge 2: the 65816 starts the chip from the cartridge's program and runs on there. Once the chip runs with
    RON set the 65816 fetches 0s and 1s from the program (an odd address gives 01, an even one 00, 04, 08 or 0C), so the bytes
    after STA 301F are a sled that means the same either way: pairs 01 20, ORA (20,X) at odd addresses; the held program
    makes it ORA (00/04/08/0C,X). Those pointers (X = 0) lead to 11 at 0300, the real one at 20 to 22 at 0302, so A says
    which bytes the 65816 ran: after the chip's STOP (it gives the program back) the sled runs out into STA 44, and 7E:0044
    is A0 | 11 | 22 = B3 when the held part was fetched as the chip shows it, A0 | 22 = A2 when compiled code ran the real
    bytes. The chip runs superfx()'s summing program (5050 at 70:0100). Written here; no game's code.
    `start`: who writes A0 to 301F. "write": the 65816. "dma": a transfer from the B bus (2134, the picture chip's product, A0)
    to the A bus. It starts in the second cycle after 420B is written, so between the two bytes of the next instruction: INC 46
    in the program, INC 04 (a pointer: 0301 holds 11 too) as the chip shows it. So 7E:0046 stays 0 only if that byte was fetched
    when its cycle came. "hdma": the same by HDMA in the first line of a picture: about 12 lines, 360 ORAs, after 420C is written
    (from_b_bus leaves 37, and 25 pass in a loop before). `number`: which of the eight transfers.
    `keep`: 7E:0044 is written to the chip's RAM as well (70:0200), so that a save shows it."""
    r = begin()
    here = r.at
    r.to(0xA000).put(0xA0, 0x00, 0xA1, 0x00, 0xFC, 100, 0x00, 0xFD, 0x0A, 0xA0)   # as superfx(): IBT R0/R1 #0; IWT R12 #100, R13 #A00A
    r.put(0xD1, 0x51, 0x3C, 0x01, 0xF2, 0x00, 0x01, 0x32, 0x00, 0x01)              # A00A: INC R1; ADD R1; LOOP; NOP; IWT R2; STW; STOP; NOP
    r.to(here)
    for at in (0x00, 0x04, 0x08, 0x0C):                     # the held program's pointers: 0300
        r.set(at, 0x00), r.set(at + 1, 0x03)
    r.set(0x20, 0x02), r.set(0x21, 0x03)                    # the real one: 0302
    r.set(0x0300, 0x11), r.set(0x0302, 0x22), r.set(0x0301, 0x11), r.set(0x46, 0x00)
    r.set(0x3037, 0x00), r.set(0x3039, 0x00), r.set(0x3034, 0x00), r.set(0x303A, 0x18), r.set(0x301E, 0x00)
    if start != "write":
        from_b_bus(r, 0xA0, 0x301F, number, hdma=start == "hdma")
    if start == "hdma":
        r.put(0xA0, 950 & 255, 950 >> 8, "=late", 0x88, 0xD0, "~late")         # LDY #950, DEY, BNE: 36 ticks a turn
    r.put(0xA2, 0x00, 0x00, 0x4C, 0x00, 0xB0)               # LDX #0, JMP B000
    if start == "write":
        r.to(0xB000).put(0xA9, 0xA0, 0x8D, 0x1F, 0x30)      # LDA #A0, STA 301F: the chip starts; the next fetch is at B005, odd
    else:                                                   # LDA #its bit, STA 420B or 420C (A begins with that bit then)
        r.to(0xB000).put(0xA9, 1 << number, 0x8D, 0x0C if start == "hdma" else 0x0B, 0x42)
    if start == "dma":
        r.put(0xE6, 0x46)                                   # INC 46
    for _ in range(0x600 if start == "write" else 0x200):
        r.put(0x01, 0x20)                                   # ORA (20,X)
    r.put(0x85, 0x44)                                       # STA 44
    r.set(0x420C, 0)
    r.put(0xAD, 0x31, 0x30, 0x85, 0x42)                     # LDA 3031 (clears the chip's interrupt), STA 42
    r.put(0xAF, 0x00, 0x01, 0x70, 0x85, 0x40, 0xAF, 0x01, 0x01, 0x70, 0x85, 0x41)       # the sum, as superfx()
    if keep:
        r.put(0xA5, 0x44, 0x8F, 0x00, 0x02, 0x70)           # LDA 44, STA 70:0200
    r.put("=blank", 0xAD, 0x12, 0x42, 0x30, "~blank")
    r.set(0x2100, 0x0F), r.set(0x4200, 0x81)
    r.put("=loop", 0xCB, 0xE6, 0x16, 0x80, "~loop")
    return end(r, "RECOMPARCH FX ROM", kind=0x15, chip_ram=5)


def from_b_bus(r, value, to, number=0, hdma=False):
    """Sets up transfer `number` (0 to 7) so that it writes `value` to `to` in bank 00, from the B bus to the A bus: from 2134, the lower byte of
    the picture chip's product `value` x 1. DMA: writing its bit to 420B starts it. HDMA: to 420C, and it comes in the first line of
    the next picture (its table: one line, that address, the end); this then waits for the beginning of the pause between two
    pictures, so that there are about 37 lines until then."""
    r.set(0x211B, value, 0), r.set(0x211C, 1)
    regs = 0x4300 + 16 * number
    r.set(regs, 0xC0 if hdma else 0x80), r.set(regs + 1, 0x34)
    if hdma:
        for k, b in enumerate((0x01, to & 255, to >> 8, 0x00, 0x00, 0x00)):
            r.set(0x0380 + k, b)
        r.set(regs + 2, 0x80), r.set(regs + 3, 0x03), r.set(regs + 4, 0x7E), r.set(regs + 7, 0x00)
        r.put("=shown", 0xAD, 0x12, 0x42, 0x30, "~shown", "=pause", 0xAD, 0x12, 0x42, 0x10, "~pause")    # LDA 4212, BMI; LDA 4212, BPL
    else:
        r.set(regs + 2, to & 255), r.set(regs + 3, to >> 8), r.set(regs + 4, 0x00), r.set(regs + 5, 1), r.set(regs + 6, 0)


def sa1_start(r, **vectors):
    """The 65816 tells the SA-1 its addresses (reset, nmi, irq: 2203-2208) and lets it out of its reset."""
    for name, v in vectors.items():
        at = {"reset": 0x2203, "nmi": 0x2205, "irq": 0x2207}[name]
        r.set(at, v & 255), r.set(at + 1, v >> 8)
    r.set(0x2200, 0x00)


def sa1_end(r, title):
    """Pictures and pads as picture(), a WAI loop, and the header of an SA-1 cartridge with 8 KB of BW-RAM."""
    r.put("=blank", 0xAD, 0x12, 0x42, 0x30, "~blank")
    r.set(0x2100, 0x0F), r.set(0x4200, 0x81)
    r.put("=loop", 0xCB, 0xE6, 0x16, 0x80, "~loop")
    return end(r, title, kind=0x35, wiring=0x23)


def sa1irq():
    """Interrupts between the two processors. The 65816 asks the SA-1 for an IRQ with message 3 (2200 = 83), then for an NMI with
    message 5 (15). The SA-1's addresses for both come from 2205-2208, not from the program, where they'd lead to an STP. Its IRQ
    (A200) keeps its status 2301 at 3012, counts in 3014 and asks the 65816 for an IRQ with message 7 and both of the 65816's own
    addresses taken from the SA-1's registers (2209 = D7); its NMI (A100) keeps 2301 at 3013 and counts in 3016; its main program
    counts at 3010 how often it was woken from WAI. The 65816 keeps 3010-3016 at 7E:0050-56, and then lets the interrupt come: A300
    (from 220E-220F) keeps 2300 at 5A, clears it and counts in 5C; A400 (from 220C-220D) counts the picture's NMIs in 5E."""
    r = begin()
    here = r.at
    r.to(0xA000).put(0x18, 0xFB)                            # CLC, XCE
    r.set(0x222A, 0xFF), r.set(0x220A, 0x90)                # I-RAM writable; IRQ and NMI let through
    r.set(0x220C, 0x00), r.set(0x220D, 0xA4), r.set(0x220E, 0x00), r.set(0x220F, 0xA3)
    r.put(0x58, "=sw", 0xCB, 0xE6, 0x10, 0x80, "~sw")       # CLI; WAI, INC 10, BRA
    r.to(0xA100).put(0xAD, 0x01, 0x23, 0x85, 0x13)          # NMI: LDA 2301, STA 13
    r.set(0x220B, 0x10), r.put(0xE6, 0x16, 0x40)            # cleared; INC 16, RTI
    r.to(0xA200).put(0xAD, 0x01, 0x23, 0x85, 0x12)          # IRQ: LDA 2301, STA 12
    r.set(0x220B, 0x80), r.set(0x2209, 0xD7), r.put(0xE6, 0x14, 0x40)
    r.to(0xA300).put(0x48, 0xAD, 0x00, 0x23, 0x85, 0x5A)    # the 65816's IRQ: PHA, LDA 2300, STA 5A
    r.set(0x2202, 0x80), r.put(0xE6, 0x5C, 0x68, 0x40)
    r.to(0xA400).put(0xE6, 0x5E, 0x4C, 0x00, 0x88)          # its NMI: INC 5E, then as every cartridge here (8800)
    r.to(here)
    sa1_start(r, reset=0xA000, nmi=0xA100, irq=0xA200)
    for k, v in enumerate((0x83, 0x15, 0x00)):              # with 512 turns of DEX, BNE before each
        r.put(0xA2, 0x00, 0x02, "=d%d" % k, 0xCA, 0xD0, "~d%d" % k)
        r.set(0x2200, v)
    for k in range(7):
        r.put(0xAD, 0x10 + k, 0x30, 0x85, 0x50 + k)         # LDA 3010+k, STA 50+k
    r.set(0x2201, 0x80)
    r.put(0x58, 0xEA, 0xEA, 0xEA, 0x78)                     # CLI, NOP x 3, SEI
    return sa1_end(r, "RECOMPARCH SA-1 IRQ")


def sa1dma():
    """The SA-1's own transfers: 16 bytes of the program (B000) to I-RAM (500), on to BW-RAM (100) and back to I-RAM (540); 32
    bytes of the program (B100, a 4-bit picture two dots a byte) to BW-RAM (800); 16 dots through its bitmap registers to I-RAM as
    picture data (character conversion 2, 600). The 65816 looks at the results (7E:0400-044F), and has the bitmap in BW-RAM
    converted while its own transfer reads it (character conversion 1; to 7E:0500). Before that it tries the write protection of
    BW-RAM (2226, 2228) and of I-RAM (2229): 7E:0060-65. 7E:0068-69: the SA-1's status 2301 when its first transfer was done, and
    cleared; 6A-6B: 2300 with conversion 1 waiting, and cleared."""
    r = begin()
    here = r.at
    r.to(0xB000).put(*[k * 7 + 3 & 255 for k in range(16)])
    r.to(0xB100).put(*[k * 37 + 11 & 255 for k in range(32)])
    r.to(0xA000).put(0x18, 0xFB)
    r.set(0x222A, 0xFF), r.set(0x2227, 0x80)

    def transfer(control, source, size, to, bw_ram=False):
        r.set(0x2230, control)
        r.set(0x2232, source & 255), r.set(0x2233, source >> 8), r.set(0x2234, 0)
        r.set(0x2238, size), r.set(0x2239, 0)
        r.set(0x2235, to & 255), r.set(0x2236, to >> 8)     # (to I-RAM: this starts it)
        if bw_ram:
            r.set(0x2237, 0)                                # (to BW-RAM: this does)
    transfer(0x80, 0xB000, 16, 0x500)
    r.put(0xAD, 0x01, 0x23, 0x85, 0x20)                     # LDA 2301, STA 20
    r.set(0x220B, 0x20)
    r.put(0xAD, 0x01, 0x23, 0x85, 0x21)
    transfer(0x86, 0x500, 16, 0x100, True)
    transfer(0x81, 0x100, 16, 0x540)
    transfer(0x84, 0xB100, 32, 0x800, True)
    r.set(0x2230, 0x00), r.set(0x2231, 0x01), r.set(0x2235, 0x00), r.set(0x2236, 0x06), r.set(0x2230, 0xA0)
    for k, v in enumerate((1, 2, 3, 4, 5, 6, 7, 8, 15, 0, 9, 6, 3, 12, 10, 5)):
        r.set(0x2240 + k, v)
    r.set(0x2230, 0xB0), r.set(0x2209, 0x81), r.put(0xDB)   # conversion 1 from now on; done; STP
    r.to(here)

    def write(v, at):                                       # LDA #v, STA long
        r.put(0xA9, v, 0x8F, at & 255, at >> 8 & 255, at >> 16)

    def keep(at, to):                                       # LDA long, STA to
        r.put(0xAF, at & 255, at >> 8 & 255, at >> 16, 0x85, to)
    write(0x11, 0x400020), keep(0x400020, 0x60)             # after a reset all of it is protected
    r.set(0x2228, 0x00)                                     # only the first 256 bytes are
    write(0x22, 0x400020), keep(0x400020, 0x61)
    write(0x33, 0x400200), keep(0x400200, 0x62)
    r.set(0x2226, 0x80)                                     # not even they
    write(0x44, 0x400020), keep(0x400020, 0x63)
    r.set(0x2226, 0x00), r.set(0x2228, 0x0F)
    r.set(0x3100, 0x55), keep(0x003100, 0x64)               # I-RAM: 3100-31FF is part 1
    r.set(0x2229, 0x02), r.set(0x3100, 0x55), keep(0x003100, 0x65)
    sa1_start(r, reset=0xA000)
    r.put("=done", 0xAD, 0x00, 0x23, 0x10, "~done")         # LDA 2300, BPL
    r.set(0x2202, 0x80)
    r.put(0xAD, 0x20, 0x30, 0x85, 0x68, 0xAD, 0x21, 0x30, 0x85, 0x69)
    for k, (at, to, n) in enumerate(((0x003500, 0x400, 16), (0x003540, 0x410, 16), (0x003600, 0x420, 32), (0x400100, 0x440, 16))):
        r.put(0xA2, 0x00, 0x00, "=c%d" % k, 0xBF, at & 255, at >> 8 & 255, at >> 16, 0x9D, to & 255, to >> 8)       # LDA long,X, STA abs,X
        r.put(0xE8, 0xE0, n, 0, 0xD0, "~c%d" % k)
    r.set(0x2231, 0x01), r.set(0x2232, 0x00), r.set(0x2233, 0x08), r.set(0x2234, 0x40), r.set(0x2235, 0x00), r.set(0x2236, 0x07)
    r.put(0xAD, 0x00, 0x23, 0x85, 0x6A)
    for reg, v in ((0x4300, 0), (0x4301, 0x80), (0x4302, 0), (0x4303, 8), (0x4304, 0x40), (0x4305, 32), (0x4306, 0), (0x2181, 0),
                   (0x2182, 5), (0x2183, 0), (0x420B, 1), (0x2231, 0x80), (0x2202, 0x20)):
        r.set(reg, v)
    r.put(0xAD, 0x00, 0x23, 0x85, 0x6B)
    return sa1_end(r, "RECOMPARCH SA-1 DMA")


def sa1speed():
    """What the SA-1's accesses cost. It reads one address 4000 times, first in I-RAM (3080), then, in a second run, in BW-RAM
    (40:0080), and says it is done; everything else is the same. Meanwhile the 65816 waits in the console's RAM and looks only at a
    register, so the two never want the same memory. It counts its turns: 7E:0040 and 7E:0042."""
    r = begin()
    here = r.at
    for start, at in ((0xA000, 0x003080), (0xA100, 0x400080)):
        r.to(start).put(0x18, 0xFB, 0xC2, 0x10, 0xE2, 0x20)                    # CLC, XCE, REP #10, SEP #20
        r.put(0xA2, 4000 & 255, 4000 >> 8, "=r%X" % start)                     # LDX #4000
        r.put(0xAF, at & 255, at >> 8 & 255, at >> 16, 0xCA, 0xD0, "~r%X" % start)      # LDA long, DEX, BNE
        r.set(0x2209, 0x80), r.put(0xDB)
    r.to(here)
    for k, b in enumerate((0xE8, 0xAD, 0x00, 0x23, 0x29, 0x80, 0xF0, 0xF8, 0x6B)):      # INX, LDA 2300, AND #80, BEQ back, RTL
        r.set(0x0200 + k, b)
    for start, to in ((0xA000, 0x40), (0xA100, 0x42)):
        r.set(0x2200, 0x20)                                 # (back) into its reset
        sa1_start(r, reset=start)
        r.put(0xA2, 0x00, 0x00, 0x22, 0x00, 0x02, 0x7E, 0x86, to)              # LDX #0, JSL 7E:0200, STX to
        r.set(0x2202, 0x80)
    return sa1_end(r, "RECOMPARCH SA-1 SPEED")


def sa1move():
    """A 2 MB program whose first part changes places with its second under the 65816 while it runs there (C0-CF; 2220 = 1).
    MOVED has the routines, one form for each part:
      9000  7E:0070 = AA or BB: which part is there. Before, during and after a switch by STA 2220: 71, 72, 73
      9100  switches by STA 2220 itself: the next instruction comes from the other part. 74 = BB
      9200  switches by a transfer from the B bus to the A bus (from_b_bus). That starts in the second cycle after 420B is
            written: the next instruction's first byte (A9, LDA #) still comes from the first part, its second byte from the
            other: 75 = BB. 76: what 9000 says afterwards, BB
      9300  runs in a loop until HDMA has switched; only the other part's loop has an end: 77 = BB; then 78 = BB
      9400  as 9100, but through the registers' other place, 80:2220: 7A = BB
    The DMA is transfer 7, the HDMA transfer 0: whoever looks for them must look at all eight.
    7E:0079 is AA again when all is back in place, and from then on compiled code may run again."""
    r = begin()

    def part(to):
        r.put(0x22, 0x00, 0x90, 0xC0, 0xA5, 0x70, 0x85, to)                    # JSL C0:9000, LDA 70, STA to
    part(0x71), r.set(0x2220, 0x01), part(0x72), r.set(0x2220, 0x00), part(0x73)
    r.put(0x22, 0x00, 0x91, 0xC0), r.set(0x2220, 0x00)
    r.put(0x22, 0x00, 0x94, 0xC0), r.set(0x2220, 0x00)
    from_b_bus(r, 0x01, 0x2220, 7)
    r.put(0x22, 0x00, 0x92, 0xC0), part(0x76), r.set(0x2220, 0x00)
    from_b_bus(r, 0x01, 0x2220, hdma=True)
    r.set(0x420C, 0x01)
    r.put(0x22, 0x00, 0x93, 0xC0)
    r.set(0x420C, 0x00), part(0x78), r.set(0x2220, 0x00), part(0x79)
    return sa1_end(r, "RECOMPARCH SA-1 MOVE")


MOVED = [(0x100000 * k + at, code) for k, v in enumerate((0xAA, 0xBB)) for at, code in (
    (0x9000, [0xA9, v, 0x85, 0x70, 0x6B]),                                     # LDA #v, STA 70, RTL
    (0x9100, [0xA9, 0x01, 0x8D, 0x20, 0x22, 0xA9, v, 0x85, 0x74, 0x6B]),       # LDA #1, STA 2220, LDA #v, STA 74, RTL
    (0x9400, [0xA9, 0x01, 0x8F, 0x20, 0x22, 0x80, 0xA9, v, 0x85, 0x7A, 0x6B]), # LDA #1, STA 80:2220, LDA #v, STA 7A, RTL
    (0x9200, [0xA9, 0x80, 0x8D, 0x0B, 0x42, (0xA9, 0xA2)[k], v, 0x85, 0x75, 0x6B]),     # LDA #80, STA 420B, LDA #v (or LDX #), STA 75, RTL
    (0x9300, [0xEA, 0xEA, 0x80, (0xFC, 0x02)[k], 0xDB, 0xDB, 0xA9, v, 0x85, 0x77, 0x6B]))]        # NOP, NOP, BRA back (or on)

SIZE_BANKS = (0xC0, 0xC8, 0xD0, 0xD8, 0xE0, 0xE8, 0xF0, 0xF8, 0x01, 0x11, 0x21, 0x31, 0x81, 0x91, 0xA1, 0xB1, 0x51, 0x61, 0x71)


def usual(title, **chip):
    """What games with a chip do all the time, and what must not keep compiled code out: transfers from the A bus to the B bus.
    HDMA (transfer 1) gives the picture chip a colour in every line of every picture, and in each turn of the loop transfer 0
    copies 16 bytes of the program (at 9040) to 7E:1800. BothWays() asks for compiled functions while they run."""
    r = begin()
    here = r.at
    r.to(0x9040).put(*(0x51 + 7 * k for k in range(16)))
    r.to(0x9100).put(0x7F, 0x21, 0x7F, 0x22, 0x00)          # HDMA's table: 127 lines, 127 lines, the end
    r.to(here)
    for k, b in enumerate((0x00, 0x32, 0x00, 0x91, 0x00)):
        r.set(0x4310 + k, b)
    for k, b in enumerate((0x00, 0x80, 0x40, 0x90, 0x00)):
        r.set(0x4300 + k, b)
    r.put("=blank", 0xAD, 0x12, 0x42, 0x30, "~blank")
    r.set(0x420C, 0x02), r.set(0x2100, 0x0F), r.set(0x4200, 0x81)
    r.put("=loop")
    r.set(0x4302, 0x40), r.set(0x4305, 16), r.set(0x4306, 0), r.set(0x2181, 0x00), r.set(0x2182, 0x18), r.set(0x2183, 0), r.set(0x420B, 1)
    r.put(0xCB, 0xE6, 0x16, 0x80, "~loop")                  # WAI, INC 16, BRA loop
    return end(r, title, **chip)


def sa1size():
    """For programs of 1.5 and 3 MB, two chips of which the smaller one repeats: the 65816 reads 9000 in each of SIZE_BANKS (there
    the image has the number of its 512 KB piece, 10 and up), and calls a routine in the last piece through F8:9100 (7E:006F =
    5C); the SA-1 reads the first 16 of them, the ones it sees as the program. 7E:0400 and 7E:0420."""
    r = begin()
    here = r.at
    r.to(0xA000).put(0x18, 0xFB)
    r.set(0x222A, 0xFF)
    for k, bank in enumerate(SIZE_BANKS[:16]):
        r.put(0xAF, 0x00, 0x90, bank, 0x85, 0x20 + k)       # LDA bank:9000, STA 20+k (I-RAM)
    r.set(0x2209, 0x80), r.put(0xDB)
    r.to(here)
    for k, bank in enumerate(SIZE_BANKS):
        r.put(0xAF, 0x00, 0x90, bank, 0x8D, k, 0x04)        # LDA bank:9000, STA 0400+k
    r.put(0x22, 0x00, 0x91, 0xF8)                           # JSL F8:9100
    sa1_start(r, reset=0xA000)
    r.put("=done", 0xAD, 0x00, 0x23, 0x10, "~done")
    r.put(0xA2, 0x0F, 0x00, "=copy", 0xBD, 0x20, 0x30, 0x9D, 0x20, 0x04, 0xCA, 0x10, "~copy")       # LDX #15; LDA 3020,X, STA 0420,X, DEX, BPL
    return sa1_end(r, "RECOMPARCH SA-1 SIZE")


def loop(r, title, **chip):
    """Pictures and pads as picture(), a WAI loop, and the header."""
    r.put("=blank", 0xAD, 0x12, 0x42, 0x30, "~blank")
    r.set(0x2100, 0x0F), r.set(0x4200, 0x81)
    r.put("=loop", 0xCB, 0xE6, 0x16, 0x80, "~loop")
    return end(r, title, **chip)


# How far the S-DD1 trusts its guess, 33 steps: the length of its runs (as a power of two), the next step after a right run and after a wrong one
# (Andreas Naive's description of the chip, 2003, public domain)
SDD1_STEPS = [(0, 25, 25), (0, 2, 1), (0, 3, 1), (0, 4, 2), (0, 5, 3), (1, 6, 4), (1, 7, 5), (1, 8, 6), (1, 9, 7), (2, 10, 8), (2, 11, 9), (2, 12, 10),
              (2, 13, 11), (3, 14, 12), (3, 15, 13), (3, 16, 14), (3, 17, 15), (4, 18, 16), (4, 19, 17), (5, 20, 18), (5, 21, 19), (6, 22, 20), (6, 23, 21),
              (7, 24, 22), (7, 24, 23), (0, 26, 1), (1, 27, 2), (2, 28, 4), (3, 29, 8), (4, 30, 12), (5, 31, 16), (6, 32, 18), (7, 24, 22)]


def sdd1_pack(data):
    """Packs a picture of four colours the way the S-DD1 unpacks it: bits of the two planes in turn, each guessed from its neighbours
    above and to the left; what is stored is how often the guesses were right."""
    before, step, guess, open_runs, codes = [0, 0], [0] * 32, [0] * 32, {}, []
    for k in range(0, len(data), 2):
        for x in range(7, -1, -1):
            for plane in (0, 1):
                bit = data[k + plane] >> x & 1
                around = plane << 4 | (before[plane] & 0x1C0) >> 5 | before[plane] & 1
                wrong, length = bit ^ guess[around], SDD1_STEPS[step[around]][0]
                if length not in open_runs:
                    open_runs[length] = [len(codes), 0]
                    codes.append("0")                       # (what a run that never ends looks like)
                run = open_runs[length]
                if wrong:
                    codes[run[0]] = "1" + "".join(str(~run[1] >> i & 1) for i in range(length))
                else:
                    run[1] += 1
                if wrong or run[1] == 1 << length:
                    del open_runs[length]
                    if wrong and step[around] < 2:
                        guess[around] ^= 1
                    step[around] = SDD1_STEPS[step[around]][2 if wrong else 1]
                before[plane] = (before[plane] << 1 | bit) & 0xFFFF
    bits = "0000" + "".join(codes)                          # (the first four bits: two planes, which neighbours)
    bits += "0" * (-len(bits) % 8)
    return [int(bits[k:k + 8], 2) for k in range(0, len(bits), 8)] + [0, 0]


UNPACKED = [(k * 5 ^ k >> 2) & 0xFF if 24 <= k < 72 else (0xF0, 0x3C)[k & 1] for k in range(128)]      # flat rows, and a middle that is hard to guess


def call(r, bank, to):                                      # JSL bank:9100 (it leaves its number at 71), kept at `to`
    r.put(0x22, 0x00, 0x91, bank, 0xA5, 0x71, 0x85, to)


def numbered(first, step, count):                           # those routines, one in each 1 MB part
    return [(first + step * k + 0x9100, [0xA9, 0xA0 + k, 0x85, 0x71, 0x6B]) for k in range(count)]


def sdd1():
    """An S-DD1 cartridge of 2 MB. The 65816 reads its save through both windows (40), calls a routine in part 0, 1 and 0 again through
    C0:9100 while 4804 chooses the part (72, 73, 74), reads 20:8000 with and without the repeating of 00-1F (47, 48), calls 20:9100 both ways (75, 76, 77), and lets transfer
    0 unpack the 128 bytes of UNPACKED from D0:A000 to 7E:0600: the chip gives the next byte each time that one address is read. 46: the
    chip's 4801 afterwards, where the transfer's bit is gone."""
    r = begin()
    r.put(0xAD, 0x34, 0x72, 0x85, 0x40)                     # LDA 7234, STA 40
    for part, to in ((0, 0x72), (1, 0x73), (0, 0x74)):
        r.set(0x4804, part), call(r, 0xC0, to)
    r.put(0xAF, 0x00, 0x80, 0x20, 0x85, 0x47)               # LDA 20:8000, STA 47
    r.set(0x4805, 0x81), r.put(0xAF, 0x00, 0x80, 0x20, 0x85, 0x48)
    here = r.at
    r.to(0x9100).put(0xA9, 0xB0, 0x85, 0x71, 0x6B).to(here)  # (the routine that 20:9100 is while 00-1F repeat)
    for repeat, to in ((0x01, 0x75), (0x81, 0x76), (0x01, 0x77)):
        r.set(0x4805, repeat), call(r, 0x20, to)
    for k, b in enumerate((0x08, 0x80, 0x00, 0xA0, 0xD0, 128, 0)):          # transfer 0: from one address to 2180
        r.set(0x4300 + k, b)
    r.set(0x2181, 0x00), r.set(0x2182, 0x06), r.set(0x2183, 0x00)
    r.set(0x4800, 0x01), r.set(0x4801, 0x01), r.set(0x420B, 1)
    r.put(0xAD, 0x01, 0x48, 0x85, 0x46)
    return loop(r, "RECOMPARCH S-DD1", kind=0x45, wiring=0x32)


SDD1_PIECES = [(0x100000, [0x77]), (0x101100, [0xA9, 0xB1, 0x85, 0x71, 0x6B]), (0x10A000, sdd1_pack(UNPACKED)), *numbered(0, 0x100000, 2)]


def spc7110(clock=False):
    """An SPC7110 cartridge of 3 MB, HiROM: 1 MB of program, 2 MB of data. The 65816 keeps a byte at 00:6010 and reads it at 20:6010 (40), reads
    two bytes of the data one after the other through 4810 (41, 42), multiplies 1234 by -3 with its sign (43-46: FFFFC964), divides
    100000 by 7 (47-48: 14285, 49: 5), and calls a routine in the part of the data at D0-DF, before 4831 chooses another one, then, and
    back again (72, 73, 74). With `clock`: sets the clock beside the chip to 12:34:56 on March 1, 1999, a Monday, if it has never been set (its
    month reads 0), and keeps minutes, hours, month and year (50-57)."""
    r = begin()
    r.put(0xA9, 0x5C, 0x8D, 0x10, 0x60, 0xAF, 0x10, 0x60, 0x20, 0x85, 0x40)
    for reg, v in ((0x4811, 0x00), (0x4812, 0x10), (0x4813, 0x00), (0x4818, 0x00)):
        r.set(reg, v)
    r.put(0xAD, 0x10, 0x48, 0x85, 0x41, 0xAD, 0x10, 0x48, 0x85, 0x42)
    for reg, v in ((0x482E, 1), (0x4820, 0x34), (0x4821, 0x12), (0x4824, 0xFD), (0x4825, 0xFF)):
        r.set(reg, v)
    for k in range(4):
        r.put(0xAD, 0x28 + k, 0x48, 0x85, 0x43 + k)
    for reg, v in ((0x482E, 0), (0x4820, 0xA0), (0x4821, 0x86), (0x4822, 0x01), (0x4823, 0x00), (0x4826, 7), (0x4827, 0)):
        r.set(reg, v)
    r.put(0xAD, 0x28, 0x48, 0x85, 0x47, 0xAD, 0x29, 0x48, 0x85, 0x48, 0xAD, 0x2C, 0x48, 0x85, 0x49)
    for part, to in ((0, 0x72), (1, 0x73), (0, 0x74)):
        r.set(0x4831, part), call(r, 0xD0, to)
    if clock:
        def ask(what, where):
            r.set(0x4840, 0), r.set(0x4840, 1), r.set(0x4841, what, where)
        ask(0x0C, 8)                                        # the month's two digits
        r.put(0xAD, 0x41, 0x48, 0x0D, 0x41, 0x48, 0xF0, "~new", 0x4C, "known", "=new")
        ask(0x03, 0)
        r.set(0x4841, 6, 5, 4, 3, 2, 1, 1, 0, 3, 0, 9, 9, 1, 0, 0, 0)       # seconds, minutes, hours, day, month, year, the weekday; it runs
        r.put("=known")
        ask(0x0C, 2)
        for k in range(10):
            r.put(0xAD, 0x41, 0x48, 0x85, 0x50 + k)
    here = r.at
    r.to(0xFFBF).put(0x00)                                  # which of the rare chips: this one
    r.to(here)
    return bytes([0xDB]) * 0x8000 + loop(r, "RECOMPARCH SPC7110", kind=0xF9 if clock else 0xF5, wiring=0x3A)


SPC7110_PIECES = [(0x101000, [0x3C, 0xC3]), *numbered(0x100000, 0x100000, 2)]


def obc1():
    """An OBC1 cartridge. The chip is a window for the picture chip's table of 128 moving pictures, kept in the cartridge's RAM: 7FF5 says which of two
    tables, 7FF6 which entry, 7FF0-7FF3 are its four bytes and 7FF4 its two bits. The 65816 fills entry 3 of the table at 7C00 and
    reads it back in the RAM (40-43), its two bits (44, among the ones that lay there) and one byte through the window (45)."""
    r = begin()
    r.set(0x7FF5, 0), r.set(0x7FF6, 3)
    for k in range(4):
        r.set(0x7FF0 + k, 0x11 * (k + 1))
    r.set(0x7FF4, 2)
    for k, at in enumerate((0x7C0C, 0x7C0D, 0x7C0E, 0x7C0F, 0x7E00, 0x7FF1)):
        r.put(0xAD, at & 255, at >> 8, 0x85, 0x40 + k)
    return loop(r, "RECOMPARCH OBC1", kind=0x25)


def sized(size):
    return [(0x80000 * k + 0x9000, [0x10 + k]) for k in range(size >> 19)] + [(size - 0x80000 + 0x9100, [0xA9, 0x5C, 0x85, 0x6F, 0x6B])]


def larger(low, size, pieces):
    """A program of `size` bytes: the first 32 KB, and pieces at their places; STP everywhere else."""
    rom = bytearray([0xDB]) * size
    rom[:len(low)] = low
    for at, code in pieces:
        rom[at:at + len(code)] = bytes(code)
    return bytes(rom)


def sa1():
    """An SA-1 cartridge (map byte 23, kind 35: ROM, SA-1, RAM, battery; 8 KB of BW-RAM). The 65816 tells the SA-1 where to
    start (CRV, 2203) and lets it out of its reset (CCNT, 2200), then counts turns until the SA-1 says it is done. The SA-1,
    from 00:A000: lets itself write I-RAM (CIWP, 222A) and BW-RAM (CBWE, 2227), adds 1 to 100 in 16 bits with X and a direct
    page in its I-RAM and stores the sum (5050 = 13BA) at 3000; multiplies 1234 by -3 (FFFD) with its arithmetic unit (2250-
    2254, signed) and stores the result (FFFFC964) from 2306-2309 at 3002; writes A5 to BW-RAM at 40:0010; then asks the 65816
    for an interrupt with message 5 (SCNT, 2209 = 85) and stops (STP).
    The 65816 keeps: 7E:0040-41 the sum from 3000, 42 its status 2300 (85: interrupt asked, message 5), 48 the status after
    clearing the interrupt (SIC, 2202: 05), 4A-4D the product from 3002, 43 BW-RAM at 40:0010, 44 the same byte through the
    window at 6010, 46-47 the turns it waited (the SA-1's speed and its waits against its own). Then it switches the SA-1's
    program part for C0-CF (CXB, 2220 = 01): the program isn't where it was after the reset any more, so its compiled code
    must not run from then on (BaseCartridge::Banked in snes_machine.cpp). (10-13 are the interrupt's.)
    The SA-1's instructions are the 65816's; its registers are from the SA-1's published description; no game's code."""
    r = begin()
    here = r.at
    r.to(0xA000).put(0x18, 0xFB)                            # CLC, XCE: native, A and X/Y still 8 bits
    r.put(0xA9, 0xFF, 0x8D, 0x2A, 0x22)                     # LDA #FF, STA 222A: all of I-RAM writable for the SA-1
    r.put(0xA9, 0x80, 0x8D, 0x27, 0x22)                     # LDA #80, STA 2227: BW-RAM writable
    r.put(0xC2, 0x30, 0xA9, 0x00, 0x00, 0xA2, 100, 0x00)    # REP #30, LDA #0, LDX #100
    r.put("=sloop", 0x86, 0x10, 0x18, 0x65, 0x10, 0xCA, 0xD0, "~sloop")    # STX 10, CLC, ADC 10, DEX, BNE
    r.put(0x8D, 0x00, 0x30, 0xE2, 0x20)                     # STA 3000 (16 bits), SEP #20
    r.put(0xA9, 0x00, 0x8D, 0x50, 0x22)                     # MCNT: multiply
    r.put(0xA9, 0x34, 0x8D, 0x51, 0x22, 0xA9, 0x12, 0x8D, 0x52, 0x22)      # MA = 1234
    r.put(0xA9, 0xFD, 0x8D, 0x53, 0x22, 0xA9, 0xFF, 0x8D, 0x54, 0x22)      # MB = FFFD: starts it
    r.put(*[0xEA] * 6, 0xC2, 0x20)                          # NOP x 6 (it takes 5 cycles), REP #20
    r.put(0xAD, 0x06, 0x23, 0x8D, 0x02, 0x30, 0xAD, 0x08, 0x23, 0x8D, 0x04, 0x30)  # LDA 2306, STA 3002, LDA 2308, STA 3004
    r.put(0xE2, 0x20, 0xA9, 0xA5, 0x8F, 0x10, 0x00, 0x40)   # SEP #20, LDA #A5, STA 40:0010
    r.put(0xA9, 0x85, 0x8D, 0x09, 0x22, 0xDB)               # LDA #85, STA 2209: interrupt for the 65816, message 5; STP
    r.to(here)
    r.set(0x2203, 0x00), r.set(0x2204, 0xA0)                # CRV: the SA-1 starts at A000
    r.set(0x2200, 0x00)                                     # CCNT: out of its reset
    r.put(0xA2, 0x00, 0x00, "=wait", 0xE8, 0xAD, 0x00, 0x23, 0x29, 0x80, 0xF0, "~wait")   # LDX #0; INX, LDA 2300, AND #80, BEQ
    r.put(0x86, 0x46, 0xAD, 0x00, 0x23, 0x85, 0x42)         # STX 46, LDA 2300, STA 42
    r.set(0x2202, 0x80)                                     # SIC: its interrupt cleared
    r.put(0xAD, 0x00, 0x23, 0x85, 0x48)                     # LDA 2300, STA 48
    for k, at in enumerate((0x40, 0x41, 0x4A, 0x4B, 0x4C, 0x4D)):           # 3000-3005: sum and product
        r.put(0xAD, (0, 1, 2, 3, 4, 5)[k], 0x30, 0x85, at)
    r.put(0xAF, 0x10, 0x00, 0x40, 0x85, 0x43, 0xAD, 0x10, 0x60, 0x85, 0x44)  # LDA 40:0010, STA 43, LDA 6010, STA 44
    r.set(0x2220, 0x01)                                     # CXB: C0-CF now show the program's second 1 MB part
    r.put("=blank", 0xAD, 0x12, 0x42, 0x30, "~blank")       # as picture(): then pictures and pads, a WAI loop
    r.set(0x2100, 0x0F), r.set(0x4200, 0x81)
    r.put("=loop", 0xCB, 0xE6, 0x16, 0x80, "~loop")
    return end(r, "RECOMPARCH SA-1", kind=0x35, wiring=0x23)


def voice(p, pitch=0x10):
    for reg, v in ((0x6C, 0x20), (0x5C, 0), (0x0C, 0x7F), (0x1C, 0x7F), (0x2C, 0), (0x3C, 0), (0x4D, 0), (0x3D, 0), (0x2D, 0),
                   (0x5D, 3), (0x00, 0x7F), (0x01, 0x40), (0x02, 0), (0x03, pitch), (0x04, 0), (0x05, 0), (0x07, 0x7F), (0x4C, 1)):
        p.put(0x8F, reg, 0xF2, 0x8F, v, 0xF3)               # MOV F2,#reg, MOV F3,#v


def samples(p):
    p.to(0x300).put(0, 4, 0, 4)
    p.to(0x400).put(0xC3, 0x77, 0x77, 0x77, 0x77, 0x88, 0x88, 0x88, 0x88)   # 8 samples up, 8 down, again and again
    return p.done()


def tone(pitch=0x10):
    """Port 0 plus one goes to port 1, until port 0 is F0: then back to the chip's start-up program."""
    p = Program(0x200, 0x209, 0)
    voice(p, pitch)
    p.put("=loop", 0xE4, 0xF4, 0x68, 0xF0, 0xF0, "~back", 0xBC, 0xC4, 0xF5, 0x2F, "~loop")
    p.put("=back", 0x8F, 0xB0, 0xF1, 0x5F, 0xC0, 0xFF)      # MOV F1,#B0: that program is there, ports cleared; JMP FFC0
    return samples(p)


def answer():
    p = Program(0x200, 0x209, 0)
    voice(p)
    p.put(0x8F, 20, 0xFA, 0x8F, 0x01, 0xF1)                 # timer 0 every 20
    p.put("=loop", 0xE4, 0xF4, 0xC4, 0xF5, 0x3D, 0xD8, 0xF7, 0x3F, "mix")   # port 0 to port 1; INC X, to port 3; CALL mix
    p.put(0x7D, 0x28, 0x0F, 0xD0, "~loop", 0x3F, "own", 0x2F, "~loop")      # every 16th round: CALL own
    p.put("=mix", 0xEB, 0xFD, 0x2D, 0xBA, 0xF4, 0xCF, 0xC4, 0xF6, 0xAE, 0x6F)   # timer, ports 0 and 1 at once, MUL, to port 2
    p.put(0, "=own", 0xE8, "=here", 0x05, 0xC4, 0xF6, 0xAC, "here", 0x6F)       # MOV A,#5; it adds one to that 5
    return samples(p)


def numbers(name, data):
    lines = ["static const uint8_t %s[%d] = {" % (name, len(data))]
    lines += ["    " + ",".join(map(str, data[k:k + 32])) + "," for k in range(0, len(data), 32)]
    return "\n".join(lines + ["};"]) + "\n"


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("out", type=Path)
    out = ap.parse_args().out
    text = []
    for name, rom, sounds in (("picture", picture([tone()]), [tone()]), ("silent", picture([]), []), ("talk", talk(), [answer()]),
                              ("twice", picture([tone(0x20), tone()]), [tone(0x20), tone()]),
                              ("lost", picture([bytes([0x5F, 0xC5, 0xFF])]), []), ("superfx", superfx(), []), ("fxrom", fxrom(), []),
                              ("fxromdma", fxrom("dma"), []), ("fxromhdma", fxrom("hdma", 5), []), ("sa1", sa1(), []),
                              ("sa1irq", sa1irq(), []), ("sa1dma", sa1dma(), []), ("sa1speed", sa1speed(), []),
                              ("usualsa1", usual("RECOMPARCH SA-1 USUAL", kind=0x35, wiring=0x23), []),
                              ("usualfx", usual("RECOMPARCH FX USUAL", kind=0x15, chip_ram=5), []), ("obc1", obc1(), [])):
        text.append(numbers(name + "_rom", rom))
        if sounds:
            text.append(numbers(name + "_sound", sounds[-1]))
        images = [recompile.sound_file(bytes(0x200) + s + bytes(0x10000 - 0x200 - len(s)), [0x200]) for s in sounds]
        code, _ = recompile.recompile(rom, name, sounds=images)
        text.append(code)
    text.append("struct Piece { uint32_t at, size; uint8_t code[160]; };\n")
    for name, low, size, pieces in (("sa1move", sa1move(), 0x200000, MOVED), ("sa1size15", sa1size(), 0x180000, sized(0x180000)),
                                    ("sa1size30", sa1size(), 0x300000, sized(0x300000)),        # 32 KB and a few pieces: Larger() in the test
                                    ("sdd1", sdd1(), 0x200000, SDD1_PIECES), ("spc7110", spc7110(), 0x300000, SPC7110_PIECES),
                                    ("spc7110clock", spc7110(True), 0x300000, SPC7110_PIECES)):
        text.append(numbers(name + "_rom", low))
        text.append("static const Piece %s_pieces[] = {%s};\n" % (name, ", ".join(
            "{0x%X, %d, {%s}}" % (at, len(code), ", ".join(map(str, code))) for at, code in pieces)))
        text.append(recompile.recompile(larger(low, size, pieces), name, sounds=[])[0])
    text.append(numbers("sdd1_unpacked", bytes(UNPACKED)))
    for kind in ("dma", "hdma", "start"):                   # (interpreted only: the rule is the same for compiled code)
        text.append(numbers("edge_%s_rom" % kind, edge(kind)))
    rows = []
    for n in range(GSU_PROGRAMS):                           # the Super FX's own code, recompiled (stage B's first slice)
        chip = gsu_random(1000 + n)
        rom = superfx(chip, "RECOMPARCH GSU %d" % n)
        text.append(numbers("gsu%d_rom" % n, rom))
        text.append(gsu.emit(lambda a, chip=chip: chip[a - 0xA000] if 0 <= a - 0xA000 < len(chip) else 0x01, [0xA000],
                             prefix="gsu%d" % n))
        rows.append("{gsu%d_rom, gsu%d_blocks, sizeof gsu%d_blocks / sizeof *gsu%d_blocks}" % (n, n, n, n))
    text.append("struct GsuProgram { const uint8_t* rom; const GsuBlock* code; uint32_t count; };\n"
                "static const GsuProgram gsu_programs[] = {%s};\n" % ", ".join(rows))
    out.write_text("\n".join(text), encoding="utf-8", newline="\n")


if __name__ == "__main__":
    main()
