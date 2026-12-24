#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Makes the programs recomparch_gba_family_test plays: small cartridges of our own, and their compiled code as
tools/build_rom_code.py would make it for a player.

Every program shows the held buttons as the picture's one colour (bit 0 A ... bit 9 L) and plays a steady tone.
  plain               nothing else
  sram                counts its starts in a cartridge memory of that kind: at the file's byte 0
  flash64, flash128     (0 and 10000: the second half),
  eeprom512, eeprom8k   (1F8 and 1FF8: the last block of each)
  look                only looks at a cartridge memory (SRAM) and never writes to it
  wait                sleeps until each picture's end and shows how many there were, each divided by 7 after being taken
                      times 7: the console's system calls (IntrWait, Div) and its interrupt, which mGBA's replacement does
  rate                Start held: twice the sound samples a second, from the picture's line 80 on
  ram                 goes on in the console's fast RAM, where code isn't compiled
  hidden              jumps to an address worked out on the way, which the recompiler can't see ahead

No game code and no console code: everything is written out below. The header's picture area is left empty.

Usage: family_programs.py --out <folder>
Output: <folder>/roms/<name>.gba, <folder>/code/<name>/*.c, <folder>/programs.txt (the names)
"""
import argparse
import glob
import os
import sys

TOOLS = os.path.join(os.path.dirname(os.path.abspath(__file__)), '..')
sys.path.insert(0, TOOLS)
import build_rom_code  # noqa: E402
from gameboy import gba_build  # noqa: E402
from gba_test.make_tests import Asm, EQ, LR, NE, PALETTE, ROM, SRAM  # noqa: E402

AND, EOR, SUB, ADD, TST, CMP, ORR, MOV = 0, 1, 2, 4, 8, 10, 12, 13
IO, BUFFER, FAST = 0x04000000, 0x03001000, 0x03000000
EEPROM = 0x0D000000


class Program(Asm):
    """Asm with the few ARM instructions these programs need, by name"""

    def __init__(self, title):
        super().__init__(ROM)
        self.b('start')
        self.out += bytes(0xC0 - 4)
        self.out[0xA0:0xAC] = title.upper().encode().ljust(12)[:12]
        self.out[0xB2] = 0x96
        self.out[0xBD] = -(0x19 + sum(self.out[0xA0:0xBD])) & 0xFF
        self.label('start')

    def number(self, rd, value):
        """rd = value, in one instruction if it can be"""
        for turn in range(16):
            part = (value << 2 * turn | value >> 32 - 2 * turn) & 0xFFFFFFFF if turn else value
            if part < 256:
                return self.w(0xE3A00000 | rd << 12 | turn << 8 | part)
        return self.constant(rd, value)

    def op(self, code, rd, rn, imm, flags=False):
        assert 0 <= imm < 256
        self.w(0xE2000000 | code << 21 | (flags or code in (TST, CMP)) << 20 | rn << 16 | rd << 12 | imm)

    def reg(self, code, rd, rn, rm, left=0, right=0):
        assert 0 <= left < 32 and 0 <= right < 32
        self.w(0xE0000000 | code << 21 | rn << 16 | rd << 12 | (left or right) << 7 | (0x20 if right else 0) | rm)

    def half(self, load, rd, rn, offset=0, step=False):
        """ldrh / strh rd, [rn, #offset], or [rn], #2"""
        offset = 2 if step else offset
        self.w((0xE0C000B0 if step else 0xE1C000B0) | load << 20 | rn << 16 | rd << 12 | (offset >> 4) << 8 | offset & 15)

    def byte(self, load, rd, rn, offset=0):
        self.w(0xE5C00000 | load << 20 | rn << 16 | rd << 12 | offset)

    def word(self, load, rd, rn, offset=0):
        self.w(0xE5800000 | load << 20 | rn << 16 | rd << 12 | offset)

    def io(self, offset, value):
        """A 16-bit register; r8 holds their address"""
        self.number(0, value)
        if offset < 256:
            return self.half(0, 0, 8, offset)
        self.op(ADD, 1, 8, offset & 0xFF)
        self.w(0xE2811000 | 12 << 8 | offset >> 8)       # add r1, r1, #(offset's upper byte) << 8
        return self.half(0, 0, 1)

    def back(self):
        self.w(0xE12FFF1E)                              # bx lr

    def begin(self):
        """The picture on (one colour), a tone on both sides"""
        self.number(8, IO)
        for offset, value in ((0x00, 0), (0x84, 0x80), (0x80, 0x1177), (0x82, 2), (0x60, 0), (0x62, 0xF080), (0x64, 0x8600)):
            self.io(offset, value)
        self.number(9, PALETTE)

    def show_buttons(self):
        self.op(ADD, 2, 8, 0xFF)
        self.half(1, 0, 2, 0x31)                        # KEYINPUT, 04000130: a 0 for each held button
        self.number(1, 0x3FC)
        self.op(ORR, 1, 1, 3)
        self.reg(EOR, 0, 0, 1)
        self.half(0, 0, 9)

    def forever(self):
        self.label('loop')
        self.show_buttons()
        self.b('loop')
        return self.finish()


def plain():
    a = Program('plain')
    a.begin()
    return a.forever()


def sram():
    a = Program('sram')
    a.begin()
    a.number(3, SRAM)
    a.byte(1, 0, 3)
    a.op(ADD, 0, 0, 1)
    a.byte(0, 0, 3)
    return a.forever()


def look():
    a = Program('look')
    a.begin()
    a.number(3, SRAM)
    a.byte(1, 0, 3)
    return a.forever()


def flash(second_half):
    """As the chips want it: each command is AA at 5555, 55 at 2AAA, then its number at 5555"""
    a = Program('flash128' if second_half else 'flash64')
    a.begin()
    a.number(3, SRAM)
    a.constant(4, SRAM + 0x5555)
    a.constant(5, SRAM + 0x2AAA)

    def command(number, sector=False):
        for value, at in ((0xAA, 4), (0x55, 5), (number, 3 if sector else 4)):
            a.number(0, value)
            a.byte(0, 0, at)
    command(0x90)                                       # which chip? (a game asks this first)
    a.byte(1, 7, 3)
    command(0xF0)
    if second_half:
        command(0xB0)
        a.number(0, 1)
        a.byte(0, 0, 3)
    a.byte(1, 6, 3)
    a.op(ADD, 6, 6, 1)
    a.op(AND, 6, 6, 0xFF)
    command(0x80)
    command(0x30, sector=True)
    a.label('erased')
    a.byte(1, 0, 3)
    a.op(CMP, 0, 0, 0xFF)
    a.b('erased', NE)
    command(0xA0)
    a.byte(0, 6, 3)
    a.label('written')
    a.byte(1, 0, 3)
    a.reg(EOR, 0, 0, 6)
    a.op(CMP, 0, 0, 0)
    a.b('written', NE)
    return a.forever()


def eeprom(bits):
    """A chip behind a one-bit line: the bits stand in memory as half words, and DMA 3 moves them. `bits`: of a block's number"""
    a = Program('eeprom8k' if bits == 14 else 'eeprom512')
    block = (1 << (10 if bits == 14 else 6)) - 1
    a.begin()
    a.number(4, EEPROM)
    a.number(5, BUFFER)
    a.op(ADD, 7, 8, 0xD4)                               # DMA 3's registers

    def bit(value):                                     # to r2, onwards
        a.number(0, value)
        a.half(0, 0, 2, step=True)

    def start(*first):
        a.reg(MOV, 2, 0, 5)
        for value in first:
            bit(value)
        for i in range(bits - 1, -1, -1):
            bit(block >> i & 1)

    def move(source, to, count):
        a.word(0, source, 7)
        a.word(0, to, 7, 4)
        a.number(0, 0x80000000)
        a.op(ADD, 0, 0, count)
        a.word(0, 0, 7, 8)
    start(1, 1)
    bit(0)
    move(5, 4, bits + 3)
    move(4, 5, 68)
    a.op(ADD, 2, 5, 8)                                  # (four bits come first that mean nothing)
    a.number(6, 0)
    a.number(3, 8)
    a.label('take')
    a.half(1, 0, 2, step=True)
    a.op(AND, 0, 0, 1)
    a.reg(ORR, 6, 0, 6, left=1)
    a.op(SUB, 3, 3, 1, flags=True)
    a.b('take', NE)
    a.op(ADD, 6, 6, 1)
    a.op(AND, 6, 6, 0xFF)
    start(1, 0)
    a.number(3, 8)
    a.label('put')
    a.reg(MOV, 0, 0, 6, right=7)
    a.op(AND, 0, 0, 1)
    a.half(0, 0, 2, step=True)
    a.reg(MOV, 6, 0, 6, left=1)
    a.op(SUB, 3, 3, 1, flags=True)
    a.b('put', NE)
    for i in range(56):
        bit(0x5A >> 7 - i % 8 & 1)
    bit(0)
    move(5, 4, bits + 67)
    a.label('busy')
    a.half(1, 0, 4)
    a.op(TST, 0, 0, 1)
    a.b('busy', EQ)
    return a.forever()


def wait():
    a = Program('wait')
    a.begin()
    a.constant(0, 'interrupt')
    a.constant(1, 0x03007FFC)
    a.word(0, 0, 1)
    a.io(0x04, 8)                                       # tell of each picture's end
    a.io(0x200, 1)
    a.io(0x208, 1)
    a.number(4, 0)
    a.label('loop')
    a.w(0xEF050000)                                     # until the picture's end
    a.op(ADD, 4, 4, 1)
    a.reg(ADD, 0, 4, 4, left=1)
    a.reg(ADD, 0, 0, 4, left=2)
    a.number(1, 7)
    a.w(0xEF060000)                                     # r0 = r0 / 7
    a.half(0, 0, 9)
    a.b('loop')
    a.flush()
    a.label('interrupt')
    a.number(0, IO)
    a.w(0xE2801C02)                                     # add r1, r0, #200
    a.word(1, 2, 1)
    a.reg(AND, 2, 2, 2, right=16)
    a.half(0, 2, 1, 2)
    a.constant(1, 0x03007FF8)
    a.half(1, 3, 1)
    a.reg(ORR, 3, 3, 2)
    a.half(0, 3, 1)
    a.back()
    return a.finish()


def rate():
    a = Program('rate')
    a.begin()
    a.label('loop')
    a.show_buttons()
    a.op(AND, 0, 0, 8)
    a.reg(MOV, 0, 0, 0, left=11)                        # Start: 4000, one step finer
    a.w(0xE3800C02)                                     # orr r0, r0, #200
    a.half(1, 1, 8, 6)                                  # VCOUNT: the change must fall into the middle of a picture
    a.op(CMP, 0, 1, 80)
    a.b('loop', NE)
    a.half(0, 0, 8, 0x88)
    a.b('loop')
    return a.finish()


def ram():
    a = Program('ram')
    a.begin()
    a.constant(0, 'body')
    a.constant(1, 'end')
    a.number(2, FAST)
    a.label('copy')
    a.w(0xE4903004)                                     # ldr r3, [r0], #4
    a.w(0xE4823004)                                     # str r3, [r2], #4
    a.w(0xE1500001)                                     # cmp r0, r1
    a.b('copy', NE)
    a.number(0, FAST)
    a.w(0xE12FFF10)                                     # bx r0
    a.flush()
    a.label('body')
    a.show_buttons()
    a.b('body')
    a.label('end')
    a.w(0)
    return a.finish()


def hidden():
    a = Program('hidden')
    a.begin()
    mask = 0x5A5A5A5A
    a.constant(1, mask)
    a.op(ADD, 2, 8, 0xFF)
    a.half(1, 3, 2, 0x31)                               # KEYINPUT has ten bits: the upper ones are 0, but nobody can
    a.reg(ADD, 1, 1, 3, right=10)                       # know that ahead, so nor the address
    a.pool.append((len(a.out), 'arm', 0))
    masked = len(a.pool) - 1
    a.w(0xE59F0000)                                     # ldr r0, =(the address, masked)
    a.reg(EOR, 0, 0, 1)
    a.w(0xE12FFF10)                                     # bx r0
    a.pool[masked] = (*a.pool[masked][:2], (a.here + 4 * len(a.pool)) ^ mask)
    a.flush()
    a.label('body')
    return a.forever()


PROGRAMS = {
    'plain': plain, 'sram': sram, 'look': look, 'flash64': lambda: flash(False), 'flash128': lambda: flash(True),
    'eeprom512': lambda: eeprom(6), 'eeprom8k': lambda: eeprom(14), 'wait': wait, 'rate': rate, 'ram': ram, 'hidden': hidden,
}
assert LR == 14


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('--out', required=True)
    a = ap.parse_args()
    os.makedirs(os.path.join(a.out, 'roms'), exist_ok=True)
    build_rom_code.CORES.setdefault(gba_build.NAME, gba_build.CORE)
    for name, make in PROGRAMS.items():
        rom = make()
        with open(os.path.join(a.out, 'roms', name + '.gba'), 'wb') as f:
            f.write(rom)
        code = os.path.join(a.out, 'code', name)
        os.makedirs(code, exist_ok=True)
        written = {os.path.basename(p) for p in gba_build.game_boy_advance(rom, code, None)} | {'library.c'}
        build_rom_code.write_if_changed(os.path.join(code, 'library.c'), build_rom_code.library_c(gba_build.NAME))
        for path in glob.glob(os.path.join(code, '*.c')):
            if os.path.basename(path) not in written:
                os.remove(path)
    build_rom_code.write_if_changed(os.path.join(a.out, 'programs.txt'), '\n'.join(PROGRAMS) + '\n')


if __name__ == '__main__':
    main()
