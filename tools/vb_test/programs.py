# SPDX-License-Identifier: GPL-3.0-or-later
"""Virtual Boy programs written for RecompArch's tests. Everything in them, pictures and sounds included, is made
by the code below; nothing comes from a game or from the console's maker.

    picture  scrolling background, a background bent line by line, a turning and growing one, objects, two eyes
             with depth, palettes and brightness that change; driven by the picture chip's interrupts, sleeps between
    sound    all six channels: waves, envelopes, sweep, modulation, noise; driven by the timer's interrupt
    clocks   how many loop rounds pass between pictures, timer ticks and pad reads; numbers kept in cartridge memory
    pad      waits by asking the chip again and again; the pad moves a square, every button lights a bar, the
             highest count is kept in cartridge memory; a table of routines (a compiler's "switch") picks the shade

    build() -> {name: (cartridge as bytes, entry points)}
"""

import math

from asm import Asm

ROM = 0x07000000
SIZE = 0x10000
VIP, PADS = 0x0005F800, 0x02000000
MAP, WORLDS, COLUMNS, OBJECTS, CHARS = 0x00020000, 0x0003D800, 0x0003DC00, 0x0003E000, 0x00078000
SP, RA = 3, 31
VECTORS = {"pad": 0xFE00, "timer": 0xFE10, "cartridge": 0xFE20, "link": 0xFE30, "vip": 0xFE40}
FAULTS = (0xFF60, 0xFF80, 0xFF90, 0xFFA0, 0xFFB0, 0xFFC0, 0xFFD0)


class Program:
    """Start-up code all programs share, data, and the cartridge around it."""

    def __init__(self, title):
        self.title, self.data, self.handlers = title, [], {}
        self.a = a = Asm(ROM)
        a.label("start")
        a.op("SEI")
        a.op("LDSR", 0, 0, 5)                 # status word 0 but for what SEI set next
        a.op("SEI")
        a.li(SP, 0x0500FFF0)
        a.op("MOV", 0, 10, 2)
        a.op("LDSR", 0, 10, 24)               # instruction cache on
        a.li(20, VIP)
        a.li(21, PADS)
        a.op("MOV", 0, 10, 1)
        a.op("ST.B", 21, 10, 0x24)            # one wait for the cartridge

    def shorts(self, name, values):
        self.data.append((name, [v & 0xFFFF for v in values]))

    def copy(self, name, to, count):
        """`count` halfwords from the data `name`."""
        a, loop = self.a, "copy%d" % len(self.a.halves)
        a.li(10, name)
        a.li(11, to)
        a.li(12, count)
        a.label(loop)
        a.op("LD.H", 10, 13, 0)
        a.op("ADD", 0, 10, 2)
        a.op("ST.H", 11, 13, 0)
        a.op("ADD", 0, 11, 2)
        a.op("ADD", 0, 12, -1)
        a.op("BNZ", to=loop)

    def vip(self, reg, value):
        self.a.op("MOVEA", 0, 10, value - 0x10000 if value >> 15 else value)
        self.a.op("ST.H", 20, 10, reg)

    def display(self, irqs):
        for reg, value in ((0x24, 32), (0x26, 64), (0x28, 24), (0x2A, 0), (0x2E, 0), (0x60, 0xE4), (0x62, 0x1B), (0x64, 0x90),
                           (0x66, 0xF8), (0x68, 0xE4), (0x6A, 0x1C), (0x6C, 0xD0), (0x6E, 0xE0), (0x70, 0),
                           (0x04, 0xE01F), (0x02, irqs), (0x22, 0x0302), (0x42, 0x0002)):
            self.vip(reg, value)

    def handler(self, which, saved):
        """Starts an interrupt handler that may use the registers `saved`; end it with leave()."""
        a = self.a
        self.handlers[which], self.saved = a.here(), saved
        a.op("ADDI", SP, SP, -4 * len(saved))
        for i, r in enumerate(saved):
            a.op("ST.W", SP, r, 4 * i)

    def leave(self):
        a = self.a
        for i, r in enumerate(self.saved):
            a.op("LD.W", SP, r, 4 * i)
        a.op("ADDI", SP, SP, 4 * len(self.saved))
        a.op("RETI")

    def finish(self):
        a = self.a
        for name, values in self.data:
            a.align4()
            a.label(name)
            a.halves += values
        rom = bytearray(b"\xFF" * SIZE)

        def put(at, halves):
            for i, h in enumerate(halves):
                rom[at + 2 * i:at + 2 * i + 2] = h.to_bytes(2, "little")

        code = a.done()
        assert 2 * len(code) < 0xFDE0, self.title
        put(0, code)
        rom[0xFDE0:0xFDF4] = self.title.encode().ljust(20)
        rom[0xFDF4:0xFE00] = b"\0" * 5 + b"RATEST" + b"\0"
        entries = []
        for which, at in VECTORS.items():
            v = Asm(at)
            v.labels["to"] = self.handlers.get(which, ROM) - ROM  # the vectors run in the last copy of the cartridge
            if which in self.handlers:
                v.op("JR", to="to")
                entries.append(0xFFFF0000 + at)
            else:
                v.op("RETI")
            put(at, v.done())
        for at in FAULTS:  # nothing here is expected to fail: stop where it can be seen
            v = Asm(at)
            v.op("HALT")
            put(at, v.done())
        v = Asm(0xFFF0)
        v.op("MOVHI", 0, 10, ROM >> 16)
        v.op("JMP", 10)
        put(0xFFF0, v.done())
        return bytes(rom), entries + [0xFFFFFFF0]


def _tiles():
    """32 characters of 8x8 dots in four shades: rings, slopes, checks, bars, diamonds, each in several weights."""
    out = []
    for n in range(32):
        for y in range(8):
            row = 0
            for x in range(8):
                k = n >> 3
                dot = ((x * x + y * y >> 2) + n, x + y * (k + 1) + n, (x >> (n & 1)) ^ (y >> (n >> 1 & 1)),
                       abs(2 * x - 7) + abs(2 * y - 7) >> 2)[n & 3]
                row |= (dot + k & 3) << 2 * x
            out.append(row if n else 0)
    return out


def _world(head, gx, gp, gy, mx, mp, my, w, h, param=0, over=0):
    return [head, gx, gp, gy, mx, mp, my, w, h, param, over, 0, 0, 0, 0, 0]


def _columns():
    """The column table: every fourth entry repeats the light once more towards the middle."""
    one = [(1 + (abs(i - 48) < 24)) << 8 | 0xFE for i in range(256)]
    return one + one


def picture():
    p = Program("RA TEST PICTURE")
    a = p.a
    p.shorts("tiles", _tiles())
    p.shorts("columns", _columns())
    p.shorts("map0", [(x * 3 + y * 5 + (x ^ y)) % 31 + 1 | (x >> 3 & 3) << 14 | (y & 1) << 13 | (x & 1) << 12
                      if (x + y) % 5 else 0 for y in range(64) for x in range(64)])
    p.shorts("map1", [(x // 2 + y // 2) % 7 + 17 | (y >> 4 & 3) << 14 for y in range(64) for x in range(64)])
    # objects: 40 on two rings; world 28 and 27 show the two groups
    p.shorts("objects", sum(([int(190 + (60 + 40 * (i & 1)) * math.cos(i * 0.157 * 2)) & 0xFFFF,
                              0xC000 | (i % 9 - 4) & 0x3FFF, int(108 + (50 + 30 * (i & 1)) * math.sin(i * 0.157 * 2)) & 0xFFFF,
                              (i & 3) << 14 | (i >> 2 & 3) << 12 | 1 + i % 24] for i in range(40)), []))
    p.shorts("worlds", _world(0x0040, 0, 0, 0, 0, 0, 0, 0, 0) * 27      # 26: END
             + _world(0xF000, 0, 0, 0, 0, 0, 0, 0, 0)                     # 27: objects, group 2
             + _world(0xF000, 0, 0, 0, 0, 0, 0, 0, 0)                     # 28: objects, group 3
             + _world(0xE001, 200, -6, 100, 0, 0, 0, 160, 110, 0x9000)    # 29: turning
             + _world(0xD001, 20, 3, 120, 0, -2, 0, 150, 90, 0x8800)      # 30: bent line by line
             + _world(0xC000, 0, 0, 0, 0, 4, 0, 383, 223))                # 31: the background, all of it
    p.shorts("bend", [int(12 * math.sin(2 * math.pi * i / 128)) for i in range(256)])
    p.shorts("sine", [int(512 * math.sin(2 * math.pi * i / 256)) for i in range(256 + 64)])
    p.copy("tiles", CHARS, 32 * 8)
    p.copy("columns", COLUMNS, 512)
    p.copy("map0", MAP, 4096)
    p.copy("map1", MAP + 0x2000, 4096)
    p.copy("worlds", WORLDS, 32 * 16)
    p.copy("objects", OBJECTS, 160)
    for reg, value in ((0x48, 0), (0x4A, 0), (0x4C, 19), (0x4E, 39)):
        p.vip(reg, value)
    a.li(22, 0x05000000)
    a.op("ST.W", 22, 0, 0)
    p.display(0x4008)          # a new game picture; drawing finished
    a.op("CLI")
    a.label("sleep")
    a.op("HALT")
    a.op("BT", to="sleep")

    p.handler("vip", list(range(6, 20)) + [24, 25, 26, 27, 30, 31])
    a.op("LD.H", 20, 6, 0)     # what happened
    a.op("ST.H", 20, 6, 4)     # seen
    a.op("ANDI", 6, 7, 8)
    a.op("BZ", to="drawn")
    # a new picture: count it, change palettes now and then
    a.op("LD.W", 22, 8, 0)
    a.op("ADD", 0, 8, 1)
    a.op("ST.W", 22, 8, 0)
    a.op("ANDI", 8, 9, 0x1F)
    a.op("BNZ", to="drawn")
    a.op("LD.H", 20, 9, 0x62)
    a.op("SHR", 0, 9, 2)
    a.op("XORI", 9, 9, 0x54)
    a.op("ST.H", 20, 9, 0x62)
    a.op("ANDI", 8, 9, 0x60)   # brightness
    a.op("SHR", 0, 9, 2)
    a.op("ADDI", 9, 9, 24)
    a.op("ST.H", 20, 9, 0x24)
    a.label("drawn")
    a.op("LD.H", 20, 6, 0x40)
    a.li(9, 0x4000)
    a.op("LD.W", 22, 8, 0)
    # the drawing is over (or about to start): move the worlds
    a.li(10, WORLDS)
    a.op("ST.H", 10, 8, 31 * 32 + 8)                      # background: to the left
    a.op("MOV", 8, 11)
    a.op("SHR", 0, 11, 1)
    a.op("ST.H", 10, 11, 31 * 32 + 12)                    # and up, half as fast
    a.op("ANDI", 8, 12, 15)
    a.op("ADDI", 12, 12, -8)
    a.op("ST.H", 10, 12, 29 * 32 + 4)                     # depth of the turning one
    # bent background: 91 lines, two eyes
    a.li(13, "bend")
    a.li(14, MAP + 0x8800 * 2)
    a.op("MOV", 0, 15, 0)
    a.label("line")
    a.op("ADD", 8, 15)
    a.op("ANDI", 15, 16, 0xFF)
    a.op("SUB", 8, 15)
    a.op("SHL", 0, 16, 1)
    a.op("ADD", 13, 16)
    a.op("LD.H", 16, 17, 0)
    a.op("ST.H", 14, 17, 0)
    a.op("NOT", 17, 17)
    a.op("ST.H", 14, 17, 2)
    a.op("ADDI", 14, 14, 4)
    a.op("ADD", 0, 15, 1)
    a.op("CMP", 0, 15, 0)                                 # (sets the flags the next test replaces)
    a.op("ADDI", 15, 18, -91)
    a.op("BNZ", to="line")
    # turning background: sine and cosine as steps of 1/512
    a.li(13, "sine")
    a.op("ANDI", 8, 16, 0xFF)
    a.op("SHL", 0, 16, 1)
    a.op("ADD", 13, 16)
    a.op("LD.H", 16, 17, 0)                               # sine
    a.op("LD.H", 16, 18, 128)                             # cosine
    a.li(14, MAP + 0x9000 * 2)
    a.op("MOV", 0, 15, 0)
    a.label("turn")
    a.op("ADDI", 15, 19, -55)
    a.op("MOV", 17, 24)
    a.op("MUL", 19, 24)
    a.op("SHR", 0, 24, 6)
    a.op("ADDI", 24, 24, 256 * 8 - 0)
    a.op("ST.H", 14, 24, 0)                               # where the line starts, across
    a.op("ST.H", 14, 0, 2)
    a.op("MOV", 18, 25)
    a.op("MUL", 19, 25)
    a.op("SHR", 0, 25, 6)
    a.op("ADDI", 25, 25, 256 * 8)
    a.op("ST.H", 14, 25, 4)                               # and down
    a.op("ST.H", 14, 18, 6)
    a.op("ST.H", 14, 17, 8)
    a.op("ADDI", 14, 14, 16)
    a.op("ADD", 0, 15, 1)
    a.op("ADDI", 15, 19, -111)
    a.op("BNZ", to="turn")
    # one object walks along
    a.li(10, OBJECTS)
    a.op("ANDI", 8, 11, 0xFF)
    a.op("ST.H", 10, 11, 0)
    p.leave()
    return p.finish()


def sound():
    p = Program("RA TEST SOUND")
    a = p.a
    waves = [int(31.5 + 31 * math.sin(2 * math.pi * i / 32)) for i in range(32)]
    waves += [63 if i < 16 else 0 for i in range(32)] + [2 * i for i in range(32)]
    waves += [63 if i < 6 else 10 for i in range(32)] + [(i * 37 + 11) % 64 for i in range(32)]
    p.shorts("waves", waves)
    p.shorts("shake", [int(40 * math.sin(2 * math.pi * i / 32)) & 0xFF for i in range(32)])
    # notes: channel offset, then what its registers get (S1INT, S1LRV, S1FQL, S1FQH, S1EV0, S1EV1, S1RAM)
    notes = []
    tune = (0x500, 0x590, 0x600, 0x640, 0x6A0, 0x640, 0x7F9, 0x590)
    for i in range(32):
        ch, f = (0, 1, 4, 2, 5, 3, 4, 0)[i % 8], tune[(i * 5 + i // 8) % 8]
        notes += [ch * 64, 0x80 | (0x20 | 5 + i % 9 if i & 1 else 0), (0xF - i % 5) << 4 | 6 + i % 9, f & 0xFF, f >> 8,
                  0xF0 - 0x10 * (i % 3) | 8 * (i % 7 == 0) | i % 4,
                  (0x40 | (0x10 if i % 16 < 8 else 0) | 0x20 if ch == 4 else (i % 8) << 4 if ch == 5 else 0) | 1 + 2 * (i % 11 == 0),
                  i % 5]
    p.shorts("notes", notes)
    a.li(23, 0x01000000)
    a.op("MOV", 0, 10, 1)
    a.op("MOVEA", 0, 11, 0x580)
    a.op("ADD", 23, 11)
    a.op("ST.B", 11, 10, 0)                               # everything off, so the waves can be written
    for name, at, count in (("waves", 0, 160), ("shake", 0x280, 32)):
        a.li(12, name)
        a.li(13, 0x01000000 + at)
        a.li(14, count)
        a.label(name + "_loop")
        a.op("LD.H", 12, 15, 0)
        a.op("ST.B", 13, 15, 0)
        a.op("ADD", 0, 12, 2)
        a.op("ADD", 0, 13, 4)
        a.op("ADD", 0, 14, -1)
        a.op("BNZ", to=name + "_loop")
    a.li(10, 0x01000400)
    a.op("MOVEA", 0, 11, 0x9B)                            # sweep: every 8th step, up, by a 1/8
    a.op("ST.B", 10, 11, 4 * 64 + 0x1C)
    a.li(22, 0x05000000)
    a.op("ST.W", 22, 0, 0)
    a.op("MOVEA", 0, 10, 0xE8)                            # 1,000 ticks of 100 us
    a.op("ST.B", 21, 10, 0x18)
    a.op("MOV", 0, 10, 3)
    a.op("ST.B", 21, 10, 0x1C)
    a.op("MOVEA", 0, 10, 0x0D)
    a.op("ST.B", 21, 10, 0x20)
    a.op("LDSR", 0, 0, 5)
    a.label("sleep")
    a.op("HALT")
    a.op("BT", to="sleep")

    p.handler("timer", [10, 11, 12, 13, 14, 15])
    a.op("LD.W", 22, 10, 0)
    a.op("ADDI", 10, 11, 1)
    a.op("ST.W", 22, 11, 0)
    a.op("ANDI", 10, 10, 31)
    a.op("SHL", 0, 10, 4)                                 # 8 halfwords per note
    a.li(11, "notes")
    a.op("ADD", 11, 10)
    a.op("LD.H", 10, 12, 0)
    a.li(13, 0x01000400)
    a.op("ADD", 12, 13)
    for i, reg in ((2, 0x04), (3, 0x08), (4, 0x0C), (5, 0x10), (6, 0x14), (7, 0x18), (1, 0x00)):
        a.op("LD.H", 10, 14, 2 * i)
        a.op("ST.B", 13, 14, reg)
    a.op("MOVEA", 0, 10, 0x0D)                            # "seen": the timer goes on
    a.op("ST.B", 21, 10, 0x20)
    p.leave()
    return p.finish()


def clocks():
    p = Program("RA TEST CLOCKS")
    a = p.a
    p.display(0x001F)
    a.li(22, 0x05000000)
    a.li(24, 0x06000000)
    for i in range(0, 32, 4):
        a.op("ST.W", 22, 0, i)
    a.op("MOVEA", 0, 10, 99)                              # the timer: every 100 ticks of 20 us
    a.op("ST.B", 21, 10, 0x18)
    a.op("ST.B", 21, 0, 0x1C)
    a.op("MOVEA", 0, 10, 0x1D)
    a.op("ST.B", 21, 10, 0x20)
    a.op("MOV", 0, 10, 4)                                 # read the pad, interrupt when it's there
    a.op("ST.B", 21, 10, 0x28)
    a.op("LDSR", 0, 0, 5)
    a.op("MOV", 0, 6, 0)                                  # rounds of the loop
    a.li(7, 0x9E3779B9)
    a.op("MOV", 0, 8, 1)
    a.op("CVT.WS", 8, 9)
    a.label("round")                                      # some of everything that takes time
    a.op("ADD", 0, 6, 1)
    a.op("MOV", 7, 10)
    a.op("MULU", 6, 10)
    a.op("ADD", 30, 10)
    a.op("DIVU", 6, 10)
    a.op("ADD", 9, 10)
    a.op("CVT.WS", 6, 11)
    a.op("ADDF.S", 9, 11)
    a.op("DIVF.S", 9, 11)
    a.op("ST.W", 22, 10, 0x40)
    a.op("ST.W", 22, 11, 0x44)
    a.op("LD.W", 22, 12, 0x40)
    a.op("XH", 0, 12)
    a.op("ST.W", 22, 12, 0x48)
    a.op("BT", to="round")
    # every interrupt counts itself and notes the loop's rounds: 64 notes per kind
    for which, slot in (("pad", 0), ("timer", 1), ("vip", 2)):
        p.handler(which, [10, 11, 12, 13])
        a.op("LD.W", 22, 10, 4 * slot)
        a.op("ADDI", 10, 11, 1)
        a.op("ST.W", 22, 11, 4 * slot)
        a.op("ANDI", 10, 10, 63)
        a.op("SHL", 0, 10, 2)
        a.op("ADD", 24, 10)
        a.op("ST.W", 10, 6, 0x100 * slot)
        if which == "pad":
            a.op("LD.B", 21, 11, 0x10)
            a.op("ST.B", 10, 11, 0x300)
            a.op("LD.B", 21, 11, 0x14)
            a.op("ST.B", 10, 11, 0x301)
            a.op("MOVEA", 0, 11, 0x84)
            a.op("ST.B", 21, 11, 0x28)                    # seen
            a.op("MOV", 0, 11, 4)
            a.op("ST.B", 21, 11, 0x28)                    # and again
        elif which == "timer":
            a.op("MOVEA", 0, 11, 0x1D)
            a.op("ST.B", 21, 11, 0x20)
        else:
            a.op("LD.H", 20, 11, 0)
            a.op("ST.H", 20, 11, 4)
            a.op("ST.H", 10, 11, 0x400)
        p.leave()
    return p.finish()


def pad():
    p = Program("RA TEST PAD")
    a = p.a
    p.shorts("tiles", _tiles())
    p.shorts("columns", _columns())
    p.shorts("map", [18 if 4 <= x < 12 and 4 <= y < 12 else 0 for y in range(64) for x in range(64)])
    p.shorts("worlds", _world(0x0040, 0, 0, 0, 0, 0, 0, 0, 0) * 30
             + _world(0xC001, 0, 0, 190, 0, 0, 0, 383, 15) + _world(0xC000, 100, 0, 60, 32, 0, 32, 63, 63))
    p.copy("tiles", CHARS, 32 * 8)
    p.copy("columns", COLUMNS, 512)
    p.copy("map", MAP, 4096)
    p.copy("worlds", WORLDS, 32 * 16)
    p.display(0)
    a.li(22, 0x05000000)
    a.li(24, 0x06000000)
    a.li(23, WORLDS + 31 * 32)
    a.op("MOVEA", 0, 6, 100)                              # x, y, depth
    a.op("MOVEA", 0, 7, 60)
    a.op("MOV", 0, 8, 0)
    a.label("frame")
    a.op("LD.H", 20, 10, 0)                               # wait: has a new picture begun?
    a.op("ANDI", 10, 10, 8)
    a.op("BZ", to="frame")
    a.op("ST.H", 20, 10, 4)
    a.op("MOVEA", 0, 10, 0x84)
    a.op("ST.B", 21, 10, 0x28)
    a.label("reading")
    a.op("LD.B", 21, 10, 0x28)
    a.op("ANDI", 10, 10, 2)
    a.op("BNZ", to="reading")
    a.op("IN.B", 21, 10, 0x14)
    a.op("SHL", 0, 10, 8)
    a.op("IN.B", 21, 11, 0x10)
    a.op("OR", 11, 10)                                    # r10: the 16 buttons
    for bit, reg, step in ((0x0100, 6, 2), (0x0200, 6, -2), (0x0400, 7, 2), (0x0800, 7, -2), (0x0080, 8, 1), (0x4000, 8, -1)):
        skip = "no%X" % bit
        a.op("ANDI", 10, 11, bit)
        a.op("BZ", to=skip)
        a.op("ADD", 0, reg, step)
        a.label(skip)
    a.op("ST.H", 23, 6, 2)
    a.op("ST.H", 23, 8, 4)
    a.op("ST.H", 23, 7, 6)
    # a bar per button
    a.li(12, MAP + 0x2000 + 2)
    a.op("MOV", 0, 13, 15)
    a.op("ADD", 0, 13, 1)
    a.op("MOV", 10, 14)
    a.label("bar")
    a.op("ANDI", 14, 15, 1)
    a.op("SHR", 0, 14, 1)
    a.op("MULU", 13, 15)
    a.op("ST.H", 12, 15, 0)
    a.op("ST.H", 12, 15, 2)
    a.op("ADD", 0, 12, 6)
    a.op("ADD", 0, 13, -1)
    a.op("BNZ", to="bar")
    # held buttons pick one of four shades through a table of routines
    a.op("MOV", 10, 14)
    a.op("SHR", 0, 14, 2)
    a.op("ANDI", 14, 14, 3)
    a.op("SHL", 0, 14, 2)
    a.li(15, "shades")
    a.op("ADD", 15, 14)
    a.op("LD.W", 14, 14, 0)
    a.op("JMP", 14)
    a.align4()
    a.label("shades")
    for n in range(4):
        a.word("shade%d" % n)
    for n, value in enumerate((0xE4, 0x90, 0xFC, 0x54)):
        a.label("shade%d" % n)
        a.op("MOVEA", 0, 11, value)
        a.op("BT", to="shaded")
    a.label("shaded")
    a.op("ST.H", 20, 11, 0x60)
    # pictures with a button held, and the most there ever were
    a.call("score")
    a.op("JR", to="frame")
    a.label("score")
    a.op("LD.W", 22, 11, 0)
    a.op("ANDI", 10, 12, 0xFFFC)
    a.op("SETF", 0, 12, 10)                               # 1 when not zero
    a.op("ADD", 12, 11)
    a.op("ST.W", 22, 11, 0)
    a.op("LD.W", 24, 12, 0)
    a.op("CMP", 11, 12)
    a.op("BNC", to="kept")
    a.op("ST.W", 24, 11, 0)
    a.label("kept")
    a.op("LD.W", 24, 12, 4)
    a.op("ADD", 0, 12, 1)
    a.op("ST.W", 24, 12, 4)
    a.ret()
    return p.finish()


def build():
    return {"picture": picture(), "sound": sound(), "clocks": clocks(), "pad": pad()}
