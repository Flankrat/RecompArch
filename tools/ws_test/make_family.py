#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Writes recomparch_ws_family_test's game (a made-up cartridge of ours) as C++ text, and its recompiled code.

    python tools/ws_test/make_family.py <out.inc> <folder for the library's C files>

The game: SRAM word 0 + 1 at every start; then in every picture (it sleeps in between) SRAM 4 = the buttons, 8 = a routine only an
address in memory leads to (hidden from the recompiler); it counts how often a loop runs until the next picture's interrupt and shows
that number as dots of tile 2 (so whoever is late or early by one round shows another picture); and, if SRAM 2 (which the test writes into the save) is 1, SRAM 10h to 7FFFh = the
low byte of a counter; if 2, it saves as games do: 10h to 7FFFh over 8 pictures, then 56 without a change. With A and B held it hangs, without interrupts. The picture: green, with the tile in the upper left corner red; without colours, black with a white one.
Channel 1 makes a tone. The cartridge has 32 KB of memory. The one with a clock (second) reads it all the time."""
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent.parent))
from ws import recompile  # noqa: E402

RULES_FILES = ("000", "004", "007", "00C", "00F", "index")   # (cmake/ws.cmake names them too)
SEGMENT = 0xE000   # the program's; bank 2 of 4


def word(v):
    return (v & 0xFFFF).to_bytes(2, "little")


class Program:
    def __init__(self):
        self.code, self.labels, self.near = bytearray(), {}, []

    def b(self, *parts):
        for p in parts:
            self.code += bytes([p]) if isinstance(p, int) else p
        return self

    def label(self, name):
        self.labels[name] = len(self.code)

    def jump(self, op, name):   # one byte of distance
        self.b(op, 0)
        self.near.append((len(self.code), name))

    def out8(self, port, v):
        self.b(0xB0, v, 0xE6, port)

    def out16(self, port, v):
        self.b(0xB8, word(v), 0xE7, port)

    def store(self, at, v):   # mov word [at], v
        self.b(0xC7, 0x06, word(at), word(v))

    def fill(self, at, v, words):   # mov di, ax, cx; rep stosw
        self.b(0xBF, word(at), 0xB8, word(v), 0xB9, word(words), 0xF3, 0xAB)

    def done(self):
        for at, name in self.near:
            d = self.labels[name] - at
            assert -128 <= d < 128, name
            self.code[at - 1] = d & 255
        return bytes(self.code)


def cartridge(colour=True, upright=False, save_type=1, second=False):
    """(the file, the hidden routine's line in the list of missed code)"""
    p, hidden = Program(), 0x4321
    p.b(0xFA, 0xFC, 0xB8, word(0), 0x8E, 0xD8, 0x8E, 0xC0, 0x8E, 0xD0, 0xBC, word(0x2000))   # cli, cld, DS = ES = SS = 0, SP
    if colour:
        p.out8(0x60, 0x80)
        p.store(0xFE02, 0x0F0), p.store(0xFE22, 0xF00)   # colour 1 of palette 0: green, of palette 1: red
        p.store(0xFE42, 0x00F), p.store(0xFE44, 0x0FF), p.store(0xFE46, 0xFFF)   # and palette 2: the count
        p.out8(0x01, 1)
    else:
        p.out16(0x1C, 0xF0)      # shades 0: 0 (white), 1: 15 (black)
        p.out8(0x01, 1)          # the background is shade 1
        p.out16(0x22, 0x0000)    # palette 1: shade 0 only
    p.fill(0x1000, 4 << 9, 0x400)        # tile 0 in palette 4, where colour 0 is see-through
    p.store(0x1000, 1 << 9 | 1)          # the corner: tile 1 in palette 1
    p.store(0x1000 + (10 * 32 + 10) * 2, 2 << 9 | 2)   # tile 2, in the middle
    p.fill(0x2000, 0, 8), p.fill(0x2010, 0x00FF, 8), p.fill(0x2020, 0, 8)   # tile 1: colour 1 all over
    p.out8(0x07, 0x02), p.out8(0x00, 1)
    p.fill(0x0E00, 0xFFFF, 4), p.fill(0x0E08, 0, 4)   # a square wave, almost four times as loud on the left
    p.out8(0x8F, 0x0E00 >> 6), p.out16(0x80, 0x700), p.out8(0x88, 0xF4), p.out8(0x90, 1), p.out8(0x91, 0x09)
    # the address nobody can see beforehand
    p.store(0x0500, (hidden ^ 0x5555)), p.b(0x81, 0x36, word(0x0500), word(0x5555)), p.store(0x0502, SEGMENT)
    p.store(0x46 * 4, 0x0400), p.store(0x46 * 4 + 2, SEGMENT)
    p.out8(0xC1, 0), p.b(0xB8, word(0x1000), 0x8E, 0xC0)   # ES = the cartridge's memory
    p.b(0x26, 0xFF, 0x06, word(0))
    p.out8(0xB0, 0x40), p.out8(0xB6, 0xFF), p.out8(0xB2, 0x40), p.b(0xFB)
    p.label("loop")
    p.b(0xF4, 0x33, 0xD2)   # hlt; dx = 0
    if second:   # the cartridge's clock is asked for the time again and again, a byte in a picture: only then it goes on
        p.b(0xE4, 0xCA, 0xA8, 0x10, 0x75, 4), p.out8(0xCA, 0x15), p.b(0xE4, 0xCB)   # unless it is at work: "date and time"; the next byte
    for select, shift in ((0x40, 8), (0x20, 4), (0x10, 0)):
        p.out8(0xB5, select), p.b(0xE4, 0xB5, 0x25, word(15))
        if shift:
            p.b(0xC1, 0xE0, shift)
        p.b(0x0B, 0xD0)     # or dx, ax
    p.b(0x26, 0x89, 0x16, word(4))
    p.b(0x81, 0xFA, word(0xC00), 0x75, 3, 0xFA, 0xEB, 0xFE)   # A and B and nothing else: cli, and round and round for ever
    p.b(0xFF, 0x1E, word(0x0500))   # call far [0500]
    p.b(0x26, 0xA3, word(8))
    p.b(0xB9, word(1000), 0xE2, 0xFE)   # some work: 1000 rounds of LOOP
    p.b(0xC6, 0x06, word(0x0522), 0)
    p.label("count")
    p.b(0xFF, 0x06, word(0x0520), 0x80, 0x3E, word(0x0522), 0), p.jump(0x74, "count")   # inc word [0520] until the handler says so
    p.b(0xA1, word(0x0520), 0xA3, word(0x2020))
    p.b(0x26, 0x80, 0x3E, word(2), 1, 0x74, 45)   # es:[2] is 1: below; 2: an eighth of the memory in a picture, 8 times, then 56 at rest
    slot = len(p.code)
    p.b(0x26, 0x80, 0x3E, word(2), 2, 0x75, 34, 0xFF, 0x06, word(0x0510), 0xA1, word(0x0510), 0x8B, 0xC8, 0x83, 0xE1, 0x3F, 0x83, 0xF9, 8, 0x73, 17)   # cx = the picture's place in 64
    p.b(0xC1, 0xE8, 6, 0x8A, 0xE0, 0x69, 0xF9, word(4094), 0x83, 0xC7, 0x10, 0xB9, word(2047), 0xF3, 0xAB)   # ax = the round's number twice; di
    p.b(0xE9, word(p.labels["loop"] - len(p.code) - 3))
    assert len(p.code) - slot == 45
    p.b(0xFF, 0x06, word(0x0510), 0xA0, word(0x0510), 0x8A, 0xE0)   # ax = the counter's low byte twice
    p.b(0xBF, word(0x10), 0xB9, word((0x8000 - 0x10) // 2), 0xF3, 0xAB)
    p.b(0xE9, word(p.labels["loop"] - len(p.code) - 3))
    rom = bytearray(b"\xFF" * 0x40000)
    base = 0x20000
    code = p.done()
    assert len(code) < 0x400
    rom[base:base + len(code)] = code
    handler = bytes([0x50, 0xC6, 0x06, 0x22, 0x05, 0x01, 0xB0, 0xFF, 0xE6, 0xB6, 0x58, 0xCF])   # [0522] = 1; acknowledge
    rom[base + 0x400:base + 0x400 + len(handler)] = handler
    routine = bytes([0xB8, 0x34, 0x12, 0x05, 0x11, 0x11, 0xCB])   # ax = 1234h + 1111h; ret far
    rom[base + hidden:base + hidden + len(routine)] = routine
    rom[-16:] = b"\xEA" + word(0) + word(SEGMENT) + bytes([0, 1, int(colour), 1, 0, 1, save_type, 4 | int(upright), int(second), 0, 0])
    line = "v30mz rom %x %x" % (base + hidden | hidden >> 12 << 24, hidden >> 4 & 255)
    return bytes(rom), line


def rules():
    """(the file, the places in it that only a list of missed code names): a cartridge that goes through the rules for when recompiled
    code may run (runtime/retro_mesen/ws_machine.cpp, WsCpu::Exec and Find). Words in its memory: 10h, 12h the same address in two
    banks; 14h, 16h the same bytes under two offsets; 18h, 1Ah rounds until the serial line's interrupt, while it sends and when it
    is ready already; 1Ch rounds in a picture while sound samples are copied; 1Eh what runs after a bank was switched under the
    code's feet: the bytes fetched before, then the new ones; 20h, 22h a function that goes on in the next bank, and in the other
    window; 24h port A0; 26h where 16 pictures' interrupts met a row of NOPs while samples are copied; 0 = 1 at the end."""
    p, rom = Program(), bytearray(b"\xFF" * 0x40000)

    def keep(at):   # mov es:[at], ax
        p.b(0x26, 0xA3, word(at))

    def call(segment, offset):
        p.b(0x9A, word(offset), word(segment))

    def rounds(name):   # inc cx until a handler has set [0602]
        p.label(name)
        p.b(0x41, 0x80, 0x3E, word(0x0602), 0), p.jump(0x74, name)
        p.b(0xFA, 0xA1, word(0x0600), 0xC6, 0x06, word(0x0602), 0)   # cli; ax = the rounds; [0602] = 0

    p.b(0xFA, 0xFC, 0x33, 0xC0, 0x8E, 0xD8, 0x8E, 0xD0, 0xBC, word(0x2000), 0xB8, word(0x1000), 0x8E, 0xC0)
    p.out8(0xC1, 0), p.out8(0xB0, 0x40)
    p.store(0x40 * 4, 0x0800), p.store(0x40 * 4 + 2, 0xF000), p.store(0x46 * 4, 0x0800), p.store(0x46 * 4 + 2, 0xF000)
    p.out8(0xC2, 0), call(0x2000, 0x100), keep(0x10)
    p.out8(0xC2, 1), call(0x2000, 0x100), keep(0x12)
    call(0xC000, 0x200), keep(0x14), call(0xC010, 0x100), keep(0x16)
    p.out8(0xB3, 0xC0), p.b(0x33, 0xC9), p.out8(0xB1, 0x55), p.out8(0xB2, 1), p.b(0xFB)
    rounds("sending"), keep(0x18)
    p.b(0x33, 0xC9), p.b(0xFB), p.out8(0xB2, 1), p.b(b"\x41" * 24)
    rounds("ready"), keep(0x1A), p.out8(0xB3, 0)
    for port, v in ((0x4A, 0), (0x4B, 0), (0x4C, 0), (0x4E, 0xFF), (0x4F, 0xFF), (0x50, 0), (0x52, 0x8B)):
        p.out8(port, v)
    p.b(0x33, 0xC9), p.out8(0xB6, 0xFF), p.out8(0xB2, 0x40), p.b(0xFB)
    rounds("copying"), keep(0x1C)
    p.store(0x46 * 4, 0x0900), p.store(0x0604, 0), p.store(0x0606, 0), p.out8(0xB2, 0x40), p.b(0xFB)
    p.label("nops")   # 60 times one clock, until the handler below has come 16 times
    p.b(b"\x90" * 60, 0x80, 0x3E, word(0x0606), 16), p.jump(0x72, "nops")
    p.b(0xFA, 0xA1, word(0x0604)), keep(0x26), p.out8(0x52, 0)
    p.out8(0xC2, 0), p.b(0xBB, word(100)), call(0x2000, 0x300), p.b(0x8B, 0xC3), keep(0x1E)
    call(0xD800, 0x7FF8), keep(0x20)
    p.out8(0xC2, 1), p.out8(0xC3, 0), call(0x2800, 0x7FF8), keep(0x22)
    p.b(0xE4, 0xA0, 0x32, 0xE4), keep(0x24)
    p.b(0xB8, word(1)), keep(0)
    p.label("end")
    p.b(0xF4), p.jump(0xEB, "end")
    code = p.done()
    assert len(code) < 0x800
    handler = bytes([0x89, 0x0E, 0x00, 0x06, 0xC6, 0x06, 0x02, 0x06, 0x01, 0x50, 0xB0, 0, 0xE6, 0xB2, 0xB0, 0xFF, 0xE6, 0xB6, 0x58, 0xCF])
    where = bytes([0x50, 0x53, 0x8B, 0xDC, 0x36, 0x8B, 0x47, 4, 0x01, 0x06, 4, 6, 0xC1, 0x06, 4, 6, 3,   # [0604] = ([0604] + the interrupted offset) rol 3
                   0xFE, 0x06, 6, 6, 0xB0, 0xFF, 0xE6, 0xB6, 0x5B, 0x58, 0xCF])   # [0606] + 1; acknowledge
    switch = bytes([0xB0, 1, 0xE6, 0xC2])   # the bank under this code's feet
    for at, data in ((0x30000, code), (0x30800, handler), (0x30900, where), (0x00100, b"\xB8\x11\x11\xCB"), (0x10100, b"\xB8\x22\x22\xCB"),
                     (0x00200, b"\xE8\x00\x00\x58\xCB"),   # call the next instruction; pop ax: its own offset
                     (0x00300, switch + b"\x43" * 40 + b"\xCB"), (0x10300, switch + b"\x4B" * 40 + b"\xCB"),   # inc bx; dec bx
                     (0x1FFF8, b"\xB8\x07\x00" + b"\x40" * 5), (0x20000, b"\x05\x00\x10\xCB"), (0x00000, b"\x05\x00\x20\xCB")):
        rom[at:at + len(data)] = data
    rom[-16:] = b"\xEA" + word(0) + word(0xF000) + bytes([0, 1, 1, 1, 0, 1, 1, 4, 0, 0, 0])
    return bytes(rom), [(0x100, 0x100), (0x10100, 0x100), (0x300, 0x300), (0x10300, 0x300), (0x1FFF8, 0x7FF8)]


def eeprom():
    """a cartridge that keeps 128 bytes in an EEPROM: word 5 + 1 at every start. It never looks whether the last write is done."""
    p, rom = Program(), bytearray(b"\xFF" * 0x40000)
    p.b(0xFA), p.out16(0xC6, 0x0130), p.out8(0xC8, 0x40)    # writes allowed
    p.out16(0xC6, 0x0180 | 5), p.out8(0xC8, 0x10)           # read word 5
    p.label("wait")
    p.b(0xE4, 0xC8, 0xA8, 2), p.jump(0x74, "wait")
    p.b(0xE5, 0xC4, 0x40, 0xE7, 0xC4), p.out16(0xC6, 0x0140 | 5), p.out8(0xC8, 0x20)   # + 1, write it
    p.label("end")
    p.jump(0xEB, "end")
    code = p.done()
    rom[0x30000:0x30000 + len(code)] = code
    rom[-16:] = b"\xEA" + word(0) + word(0xF000) + bytes([0, 1, 1, 1, 0, 1, 0x10, 4, 0, 0, 0])
    return bytes(rom)


def main():
    if len(sys.argv) != 3 or sys.argv[1] in ("-h", "--help"):
        sys.exit(__doc__)
    rom, line = cartridge()
    files, found = recompile.library(rom, "library", sys.argv[2])
    assert [Path(f).name for f in files] == ["library_008.c", "library_00F.c", "library_index.c"], files   # (cmake/ws.cmake names them)
    ruled, places = rules()
    listed = Path(sys.argv[2]) / "rules_missed.txt"
    listed.write_text("".join("v30mz rom %x %x\n" % (at | ip >> 12 << 24, ip >> 4 & 255) for at, ip in places), encoding="utf-8")
    files, _ = recompile.library(ruled, "rules", sys.argv[2], str(listed))
    assert [Path(f).name for f in files] == ["rules_%s.c" % n for n in RULES_FILES], files
    text = ["// Made by tools/ws_test/make_family.py"]
    for name, data in (("family_game", rom), ("family_mono", cartridge(colour=False)[0]), ("family_rules", ruled),
                       ("family_upright", cartridge(upright=True, save_type=0x10)[0]), ("family_clock", cartridge(second=True)[0]), ("family_eeprom", eeprom())):
        # (256 KB nearly full of FF: only what differs is written down)
        rows = [i for i in range(0, len(data), 16) if data[i:i + 16] != b"\xFF" * 16]
        text.append("static const struct { uint32_t at; uint8_t b[16]; } %s[] = {" % name)
        text += ["    {0x%X, {%s}}," % (i, ",".join(map(str, data[i:i + 16]))) for i in rows] + ["};"]
    text.append('static const char family_game_hidden[] = "%s";' % line)
    Path(sys.argv[1]).write_text("\n".join(text) + "\n", encoding="utf-8", newline="\n")
    print("WonderSwan family test: " + found)


if __name__ == "__main__":
    main()
