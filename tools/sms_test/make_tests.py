#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""The test programs of the Master System, Game Gear and SG-1000, written here, with their recompiled code:

    python tools/sms_test/make_tests.py <folder>

writes sms_test_programs.inc (the files as arrays <name>_file, their code as <name>_blocks, and places the tests look at) for
recomparch_sms_machine_test and recomparch_sms_family_test, and game_000.c ... game_index.c: the first program's library as the
hub's build step makes it (tools/sms/recompile.py library()).
"""

import sys
import zlib
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
sys.path.insert(0, str(Path(__file__).resolve().parent.parent))

from asm import Asm  # noqa: E402
from sms import recompile  # noqa: E402

BANK = 0x4000
VDP, DATA, PSG = 0xBF, 0xBE, 0x7F
RESULTS = 0xC100


def made_for(file, crc, at):
    """The file with four bytes at `at` chosen so that it has this checksum: what is known of real cartridges by theirs can be
    tested without them."""
    def back(value, bits):
        for _ in range(bits):
            value = ((value ^ 0xEDB88320) << 1 | 1) & 0xFFFFFFFF if value >> 31 else value << 1
        return value
    behind = crc ^ 0xFFFFFFFF
    for b in reversed(file[at + 4:]):
        behind = back(behind, 8) ^ b
    patch = zlib.crc32(file[:at]) ^ 0xFFFFFFFF ^ back(behind, 32)
    made = file[:at] + patch.to_bytes(4, "little") + file[at + 4:]
    assert zlib.crc32(made) == crc
    return made


def start(a, main="main", irq="irq", nmi="nmi"):
    a("DI")
    a("IM 1")
    a("LD SP,nn", 0xDFF0)
    a("JP nn", main)
    a.pad(0x38)
    a("JP nn", irq)
    a.pad(0x66)
    a("JP nn", nmi)
    a.label("nothing")
    a("RETN")
    a.label("quiet")
    a("PUSH AF")
    a("IN A,(n)", VDP)
    a("POP AF")
    a("EI")
    a("RETI")


def address(a, where):
    """The picture chip's address: 0 to 3FFF writes its memory, C000 on the colours."""
    a("LD A,n", where & 0xFF)
    a("OUT (n),A", VDP)
    a("LD A,n", where >> 8 | (0 if where >= 0xC000 else 0x40))
    a("OUT (n),A", VDP)


def registers(a, values):
    for k, v in enumerate(values):
        a("LD A,n", v)
        a("OUT (n),A", VDP)
        a("LD A,n", 0x80 | k)
        a("OUT (n),A", VDP)


def fill(a, name, value, count):
    """count (up to 65535) times the same byte to the picture chip."""
    a("LD BC,nn", count)
    a.label(name)
    a("LD A,n", value)
    a("OUT (n),A", DATA)
    a("DEC BC")
    a("LD A,B")
    a("OR A,C")
    a("JR NZ,e", name)


def sound(a, *values):
    for v in values:
        a("LD A,n", v)
        a("OUT (n),A", PSG)


def bump(a, where):
    a("LD HL,nn", where)
    a("INC (HL)")


def show(busy=False):
    """Master System, 64 KB on Sega's board. In memory: C000 pictures, C002/3 the pads' ports, C004 line interrupts, C005 Pause,
    C010-C013 what code in banks 2 and 3 counts, C014/5 code that switches its own bank away, C018-A a jump table, C01C code in
    memory, C01D a jump nobody can foresee. In the save: 0 starts, 1 and 2 the pads, and with 2 at 18h a save of 1F00h bytes in eight steps."""
    a = Asm(0)
    start(a)
    a.label("irq")
    a("PUSH AF")
    a("PUSH HL")
    a("IN A,(n)", VDP)
    a("ADD A,A")
    a("JR NC,e", "line")
    bump(a, 0xC000)
    a("LD A,n", 1)
    a("LD (nn),A", 0xC001)
    a("JR e", "irq_end")
    a.label("line")
    bump(a, 0xC004)
    a.label("irq_end")
    a("POP HL")
    a("POP AF")
    a("EI")
    a("RETI")
    a.label("nmi")
    a("PUSH AF")
    a("PUSH HL")
    bump(a, 0xC005)
    a("POP HL")
    a("POP AF")
    a("RETN")

    a.label("main")
    a("LD HL,nn", 0xC000)
    a("LD DE,nn", 0xC001)
    a("LD BC,nn", 0x7FF)
    a("LD (HL),n", 0)
    a("LDIR")
    registers(a, (0x36, 0x80, 0xFF, 0xFF, 0xFF, 0xFF, 0xFB, 0x00, 0x00, 0x00, 0x0F))
    address(a, 32)  # tile 1: all colour 1 (the picture chip's memory is empty at the start, so tile 0 is)
    a("LD B,n", 8)
    a.label("tile")
    for v in (0xFF, 0, 0, 0):
        a("LD A,n", v)
        a("OUT (n),A", DATA)
    a("DJNZ e", "tile")
    address(a, 0x3F00)  # twelve sprites in one line, at 100
    a("LD B,n", 12)
    a.label("ys")
    a("LD A,n", 100)
    a("OUT (n),A", DATA)
    a("DJNZ e", "ys")
    a("LD A,n", 0xD0)
    a("OUT (n),A", DATA)
    address(a, 0x3F80)
    a("LD BC,nn", 0x0C20)
    a.label("xs")
    a("LD A,C")
    a("OUT (n),A", DATA)
    a("ADD A,n", 16)
    a("LD C,A")
    a("LD A,n", 1)
    a("OUT (n),A", DATA)
    a("DJNZ e", "xs")
    address(a, 0xC000)  # colours: all black, 11h (the sprites') light blue
    fill(a, "black", 0, 17)
    a("LD A,n", 0x38)
    a("OUT (n),A", DATA)
    sound(a, 0x80 | 254 & 15, 254 >> 4, 0x90, 0xBF, 0xDF, 0xFF)  # 440 Hz
    a("LD HL,nn", "in_memory")
    a("LD DE,nn", 0xC200)
    a("LD BC,nn", "memory_size")
    a("LDIR")
    a("LD A,n", "<hidden")  # an address in two halves
    a("LD (nn),A", 0xC020)
    a("LD A,n", ">hidden")
    a("LD (nn),A", 0xC021)
    a("LD A,n", 8)  # one more start in the save
    a("LD (nn),A", 0xFFFC)
    bump(a, 0x8000)
    a("LD A,(nn)", 0x8018)
    a("LD (nn),A", 0xC030)
    a("LD A,(HL)")
    a("LD (nn),A", 0xC031)
    a("XOR A,A")
    a("LD (nn),A", 0xFFFC)
    a("LD A,n", 0xE0)
    a("OUT (n),A", VDP)
    a("LD A,n", 0x81)
    a("OUT (n),A", VDP)
    a("EI")

    a.label("loop")
    if busy:
        a("LD A,n", 8)
        a("LD (nn),A", 0xFFFC)
        bump(a, 0x8040)
        a("XOR A,A")
        a("LD (nn),A", 0xFFFC)
    else:
        a("HALT")
    a("LD HL,nn", 0xC001)
    a("LD A,(HL)")
    a("OR A,A")
    a("JR Z,e", "loop")
    a("LD (HL),n", 0)
    a("LD C,n", 0xDC)
    a("IN B,(C)")
    a("INC C")
    a("IN E,(C)")
    a("LD A,B")
    a("LD (nn),A", 0xC002)
    a("CPL")
    a("AND A,n", 0x3F)
    a("LD D,A")
    address(a, 0xC000)  # the first pad's buttons are the first colour
    a("LD A,D")
    a("OUT (n),A", DATA)
    a("LD A,E")
    a("LD (nn),A", 0xC003)
    a("LD A,n", 8)
    a("LD (nn),A", 0xFFFC)
    a("LD A,(nn)", 0xC002)
    a("LD (nn),A", 0x8001)
    a("LD A,E")
    a("LD (nn),A", 0x8002)
    a("LD A,(nn)", 0xC030)
    a("CP A,n", 2)
    a("CALL Z,nn", "keep")
    a("XOR A,A")
    a("LD (nn),A", 0xFFFC)
    for bank in (2, 3):
        a("LD A,n", bank)
        a("LD (nn),A", 0xFFFF)
        a("CALL nn", 0x8000)
    a("CALL nn", 0x8020)
    a("LD A,(nn)", 0xC000)  # a jump table
    a("AND A,n", 1)
    a("ADD A,A")
    a("LD E,A")
    a("LD D,n", 0)
    a("LD HL,nn", "table")
    a("ADD HL,DE")
    a("LD A,(HL)")
    a("INC HL")
    a("LD H,(HL)")
    a("LD L,A")
    a("JP (HL)")
    a.label("table")
    a.raw("first", "second")
    a.label("first")
    bump(a, 0xC018)
    a("JR e", "joined")
    a.label("second")
    bump(a, 0xC019)
    a.label("joined")
    a("CALL nn", 0xC200)
    a("LD HL,(nn)", 0xC020)
    a("JP (HL)")
    a.label("in_memory")
    bump(a, 0xC01C)
    a("RET")
    a.label("behind")
    a.labels["memory_size"] = a.labels["behind"] - a.labels["in_memory"]

    # 45 pictures later (what was written at the start is on the disk by then) a save in eight steps, one each picture, then rest:
    # 1F00h bytes that all hold the number of this start
    a.label("keep")
    a("LD HL,nn", 0xC033)
    a("LD A,(HL)")
    a("CP A,n", 45)
    a("JR NC,e", "now")
    a("INC (HL)")
    a("RET")
    a.label("now")
    a("LD A,(nn)", 0xC032)
    a("CP A,n", 8)
    a("RET NC")
    a("INC A")
    a("LD (nn),A", 0xC032)
    a("LD HL,nn", 0x8100 - 0x3E0)
    a("LD DE,nn", 0x3E0)
    a("LD B,A")
    a.label("find")
    a("ADD HL,DE")
    a("DJNZ e", "find")
    a("LD D,H")
    a("LD E,L")
    a("INC DE")
    a("LD BC,nn", 0x3DF)
    a("LD A,(nn)", 0xC031)
    a("LD (HL),A")
    a("LDIR")
    a("RET")

    a.pad(0x2000)
    a.raw(bytes([0x00] * 16))
    a.label("hidden")
    bump(a, 0xC01D)
    a("JP nn", "loop")
    a.pad(2 * BANK)
    rom = a.bytes()
    for bank in (2, 3):
        b = Asm(0x8000)
        bump(b, 0xC010 + bank)
        b("RET")
        b.pad(0x8020)
        b("LD A,n", 5 - bank)  # the other one: from the next instruction on it is that bank's code
        b("LD (nn),A", 0xFFFF)
        bump(b, 0xC014 + bank - 2)
        b("RET")
        b.pad(0x8000 + BANK)
        rom += b.bytes()
    rom = bytearray(rom)
    # the "SDSC" tag homebrew carries, with a name
    rom[0x7F00:0x7F0A] = b"Own Show \0"
    rom[0x7FE0:0x7FF0] = b"SDSC\1\0\x28\x12\x26\x20" + b"\0\0" + (0x7F00).to_bytes(2, "little") + b"\0\0"
    return bytes(rom)


def game_gear():
    """32 KB: C002 port 0 (Start and what sort of console), C003 the pad, a colour of 12 bits, a tone on the left side only."""
    a = Asm(0)
    start(a, irq="quiet", nmi="nothing")
    a.label("main")
    registers(a, (0x06, 0x80, 0xFF, 0xFF, 0xFF, 0xFF, 0xFB, 0x00, 0x00, 0x00, 0xFF))
    address(a, 32)  # tile 1: all colour 1
    a("LD B,n", 8)
    a.label("tile")
    for v in (0xFF, 0, 0, 0):
        a("LD A,n", v)
        a("OUT (n),A", DATA)
    a("DJNZ e", "tile")
    address(a, 0x3F00)  # one sprite, in the corner of what the screen shows: 48, 24
    for v in (23, 0xD0):
        a("LD A,n", v)
        a("OUT (n),A", DATA)
    address(a, 0x3F80)
    for v in (48, 1):
        a("LD A,n", v)
        a("OUT (n),A", DATA)
    address(a, 0xC022)  # its colour: 000F, red
    for v in (0x0F, 0x00):
        a("LD A,n", v)
        a("OUT (n),A", DATA)
    address(a, 0xC000)
    for v in (0xF8, 0x04):  # red 8, green F, blue 4
        a("LD A,n", v)
        a("OUT (n),A", DATA)
    a("LD A,n", 0x10)
    a("OUT (n),A", 6)
    sound(a, 0x80 | 254 & 15, 254 >> 4, 0x90, 0xBF, 0xDF, 0xFF)
    a("LD A,n", 0xE0)
    a("OUT (n),A", VDP)
    a("LD A,n", 0x81)
    a("OUT (n),A", VDP)
    a("EI")
    a.label("loop")
    a("HALT")
    a("IN A,(n)", 0)
    a("LD (nn),A", 0xC002)
    a("IN A,(n)", 0xDC)
    a("LD (nn),A", 0xC003)
    a("JR e", "loop")
    a.pad(0x8000)
    return a.bytes()


def sg1000(own_memory):
    """16 KB: C002/3 the pads, C005 Pause, the whole picture in the colour that the first pad's four directions name; and memory
    of its own at 2000 for a cartridge that leaves that place empty: C006 reads what was written there."""
    a = Asm(0)
    start(a, irq="quiet", nmi="nmi")
    a.label("nmi")
    a("PUSH AF")
    a("PUSH HL")
    bump(a, 0xC005)
    a("POP HL")
    a("POP AF")
    a("RETN")
    a.label("main")
    a("XOR A,A")
    a("LD (nn),A", 0xC005)
    registers(a, (0x00, 0x80, 0x06, 0x80, 0x00, 0x36, 0x07, 0x00))
    address(a, 0x1B00)
    a("LD A,n", 0xD0)
    a("OUT (n),A", DATA)
    a("LD A,n", 0x5A)
    a("LD (nn),A", 0x2345)
    a("LD A,(nn)", 0x2345)
    a("LD (nn),A", 0xC006)
    a("LD A,n", 0xE0)
    a("OUT (n),A", VDP)
    a("LD A,n", 0x81)
    a("OUT (n),A", VDP)
    a("EI")
    a.label("loop")
    a("HALT")
    a("IN A,(n)", 0xDC)
    a("LD (nn),A", 0xC002)
    a("LD B,A")
    a("IN A,(n)", 0xDD)
    a("LD (nn),A", 0xC003)
    a("LD A,B")
    a("CPL")
    a("AND A,n", 15)
    a("OUT (n),A", VDP)
    a("LD A,n", 0x87)
    a("OUT (n),A", VDP)
    a("JR e", "loop")
    a.pad(0x2000)
    a.raw(bytes([0xFF if own_memory else 0x11]) * 0x2000)
    return a.bytes()


def board(size, choices, at=0, looks=(0x1FF0, 0x3FF0, 0x5FF0, 0x7FF0, 0x9FF0, 0xBFF0)):
    """A file whose pieces of 8 KB hold their numbers at 1FF0 of each. For each of `choices` (address, bank) the program writes the
    bank there and then notes at C100 on what it sees in the six places. at: where in the file the processor starts."""
    a = Asm(0)
    start(a, irq="quiet", nmi="nothing")
    a.label("main")
    a("LD DE,nn", RESULTS)
    for where, bank in choices:
        a("LD A,n", bank)
        a("LD (nn),A", where)
        for look in looks:
            a("LD A,(nn)", look)
            a("LD (DE),A")
            a("INC DE")
    a.label("rest")
    a("JR e", "rest")
    rom = bytearray((b"\x11" * 0x1FF0 + b"\0" * 16) * (size // 0x2000))
    rom[at:at + len(a.out)] = a.bytes()
    if at:  # (what starts is the last piece, but it reads the first one's vectors nowhere)
        rom[0] = 0xC3
    for k in range(size // 0x2000):
        rom[k * 0x2000 + 0x1FF0] = k
    return bytes(rom)


def big(body):
    """64 KB on Sega's board that starts at `body` and then rests."""
    a = Asm(0)
    start(a, irq="quiet", nmi="nothing")
    a.label("main")
    body(a)
    a.label("rest")
    a("JR e", "rest")
    a.pad(0x10000)
    return a.bytes()


def keeps(control, where):
    """Writes one byte into the cartridge's memory, takes it back 60 pictures later (the time that a loop takes), and rests."""
    def body(a):
        a("LD A,n", control)
        a("LD (nn),A", 0xFFFC)
        a("LD A,n", 0x77)
        a("LD (nn),A", where)
        a("LD D,n", 60)
        a.label("pictures")
        a("LD BC,nn", 2297)  # 26 cycles each
        a.label("wait")
        a("DEC BC")
        a("LD A,B")
        a("OR A,C")
        a("JR NZ,e", "wait")
        a("DEC D")
        a("JR NZ,e", "pictures")
        a("XOR A,A")
        a("LD (nn),A", where)
    return big(body)


def switched_off(a):
    """Takes the cartridge away from under itself through port 3E: from the next instruction on there is nothing but FF."""
    a("LD A,n", 0xE8)
    a("OUT (n),A", 0x3E)
    a("LD A,n", 0x5A)
    a("LD (nn),A", 0xC100)


def restless(a):
    """Chooses 240 lines while line 100 to 199 is drawn and 192 lines else: the chip never comes to the line where a picture ends."""
    registers(a, (0x06, 0xC0))
    a.label("loop")
    a("IN A,(n)", 0x7E)
    a("LD C,n", 0xC0)
    a("SUB A,n", 100)
    a("CP A,n", 100)
    a("JR NC,e", "choose")
    a("LD C,n", 0xC8)
    a.label("choose")
    a("LD A,C")
    a("OUT (n),A", VDP)
    a("LD A,n", 0x81)
    a("OUT (n),A", VDP)
    bump(a, 0xC000)
    a("JR e", "loop")


def mixed():
    """Leaves mode 4 in the middle of a line whose sprites were read in it: the second byte of their shape, 15h, is then their colour."""
    a = Asm(0)
    start(a, irq="line", nmi="nothing")
    a.label("line")
    a("LD A,n", 0x10)
    a("OUT (n),A", VDP)
    a("LD A,n", 0x80)
    a("OUT (n),A", VDP)
    a("IN A,(n)", VDP)
    a("LD B,n", 12)  # until the next line
    a.label("wait")
    a("DJNZ e", "wait")
    registers(a, (0x14,))
    a("EI")
    a("RETI")
    a.label("main")
    registers(a, (0x04, 0x80, 0xFF, 0xFF, 0xFF, 0xFF, 0xFB, 0x00, 0x00, 0x00, 99))
    address(a, 32)
    a("LD B,n", 8)
    a.label("tile")
    for v in (0xFF, 0x15, 0, 0):
        a("LD A,n", v)
        a("OUT (n),A", DATA)
    a("DJNZ e", "tile")
    address(a, 0x3F00)
    for v in [95] * 8 + [0xD0]:
        a("LD A,n", v)
        a("OUT (n),A", DATA)
    address(a, 0x3F80)
    for k in range(8):
        for v in (0x88 + 8 * k, 1):
            a("LD A,n", v)
            a("OUT (n),A", DATA)
    registers(a, (0x14, 0xC0))
    a("EI")
    a.label("rest")
    a("JR e", "rest")
    a.pad(0x8000)
    return a.bytes()


def codemasters():
    rom = bytearray(board(0x20000, ((0x8000, 5), (0x4000, 6), (0x0000, 0), (0x8000, 1))))
    rom[0x7FE6:0x7FEA] = (0x1234).to_bytes(2, "little") + (0x10000 - 0x1234).to_bytes(2, "little")
    return bytes(rom)


def c_array(name, data):
    lines = ["static const uint8_t %s_file[%d] = {" % (name, len(data))]
    for i in range(0, len(data), 64):
        lines.append(",".join(map(str, data[i:i + 64])) + ",")
    return "\n".join(lines + ["};"]) + "\n"


def programs():
    msx = ((0, 6), (1, 7), (2, 4), (3, 5), (0, 1))
    return {
        "show": show(),
        "busy": show(True),
        "gear": game_gear(),
        "sg": sg1000(True),
        "sg_plain": sg1000(False),
        "keeps8": keeps(0x08, 0x8010),
        "keeps16": keeps(0x08, 0xA010),
        "keeps32": keeps(0x0C, 0x8010),
        "switched_off": big(switched_off),
        "restless": big(restless),
        "mixed": mixed(),
        "codemasters": codemasters(),
        "msx": made_for(board(0x10000, msx), 0x77EFE84A, 0x1800),
        "nemesis": made_for(board(0x10000, msx, 0xE000), 0xE316C06D, 0x1800),
        "korean": made_for(board(0x20000, ((0xA000, 7), (0xA000, 2))), 0x89B79E77, 0x1800),
        "sega": board(0x20000, ((0xFFFF, 5), (0xFFFE, 6), (0xFFFD, 3), (0xFFFF, 0))),
    }


def main():
    if len(sys.argv) != 2:
        sys.exit(__doc__)
    out = Path(sys.argv[1])
    out.mkdir(parents=True, exist_ok=True)
    text = ["// Made by tools/sms_test/make_tests.py\n#include <cstdint>\n#include \"sms_code.h\"\n#include \"sms_library.h\"\n"]
    for name, rom in programs().items():
        text.append(c_array(name, rom))
        text.append("#ifdef SMS_CODE\n" + recompile.recompile(rom, "", name)[0] + "#endif\n")
    text.append("enum { test_results = 0x%X };\n" % RESULTS)
    recompile.write_if_changed(str(out / "sms_test_programs.inc"), "\n".join(text))
    files, found = recompile.library(programs()["show"], "game", str(out))
    print(found, [Path(f).name for f in files])


if __name__ == "__main__":
    main()
