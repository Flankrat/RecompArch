# SPDX-License-Identifier: GPL-3.0-or-later
"""Recompiles the Genesis test program (genesis.s, z80prog.s): both processors' code as one C file.

usage: make_code.py genesis.bin game.inc genesis_rom.inc
"""

import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent.parent))

from m68k import emit_blocks as m68k_blocks  # noqa: E402
from cpu8 import blocks  # noqa: E402
from genesis import md_recomp  # noqa: E402
from z80 import emit_blocks as z80_blocks  # noqa: E402


def own_z80():
    """A small Z80 program for probes.c: interrupts, the second registers, HALT, code it changes itself.
    1E00 counts interrupts, 1E02 gets the changed instruction's number, 1E04 BC', 1E06 A', 1E08 a copy of 1E00."""
    p = bytearray(0x100)
    p[0x00:0x09] = bytes.fromhex("F3 31001F ED56 C36000")  # di; ld sp,1F00; im 1; jp 60
    # 38: push af; push hl; hl = (1E00) + 1; exx; inc bc; exx; ex af,af'; inc a; ex af,af'; pop; pop; ei; ret
    p[0x38:0x4C] = bytes.fromhex("F5 E5 2A001E 23 22001E D9 03 D9 08 3C 08 E1 F1 FB C9")
    p[0x60:0x66] = bytes.fromhex("D9 013412 D9 FB")  # BC' = 1234; ei
    # 66: call 90; inc (0091); (1E04) = BC'; (1E06) = A'; halt; (1E08) = (1E00); again
    p[0x66:0x81] = bytes.fromhex("CD9000 219100 34 D9 ED43041E D9 08 32061E 08 76 3A001E 32081E 18E5")
    p[0x90:0x96] = bytes.fromhex("3E10 32021E C9")  # ld a,10 (the 10 is counted up); (1E02) = a; ret
    return p


def busy_z80():
    """A Z80 program for probes.c that never halts: its loop goes through an instruction the library leaves out
    (ld a,n, whose n changes), so an interrupt often comes due while pc stands on it. 1E00 counts interrupts."""
    p = bytearray(0x100)
    p[0x00:0x07] = bytes.fromhex("F3 31001F ED56 FB")  # di; ld sp,1F00; im 1; ei
    p[0x07:0x0E] = bytes.fromhex("3E10 32021E 18F9")  # 07: ld a,10 (left out); (1E02) = a; jr 07
    p[0x38:0x43] = bytes.fromhex("E5 2A001E 23 22001E E1 FB C9")  # push hl; (1E00) = (1E00) + 1; pop hl; ei; ret
    return p


def main():
    if len(sys.argv) != 4:
        sys.exit(__doc__)
    rom = Path(sys.argv[1]).read_bytes()

    def long(a):
        return int.from_bytes(rom[a:a + 4], "big")

    def read_word(a):
        return int.from_bytes(rom[a:a + 2], "big") if 0 <= a < len(rom) - 1 and not a & 1 else None

    z80 = rom[long(0x1C8):long(0x1CC)]

    def read_byte(a):
        return z80[a] if 0 <= a < len(z80) else None

    # the vectors: start, exceptions, line and frame interrupts, TRAP 0
    entries = sorted({long(4 * v) for v in range(1, 48)})
    main_text, main_code = m68k_blocks.emit_code(read_word, entries, "game")
    sound_text, sound_code = z80_blocks.emit_code(read_byte, [0x00, 0x38], "sound")
    own = own_z80()
    own_text, _ = z80_blocks.emit_code(lambda a: own[a] if 0 <= a < len(own) else None, [0x00, 0x38], "own")
    # the same as a game's second build makes it, from notes of the memory at three moments: what changes is left out
    later = bytearray(own)
    later[0x91] += 5
    last = bytearray(later)
    last[0x45], last[0x90] = 0x3D, 0x06   # (what the 68000 does)
    program, = md_recomp.sound_programs([(0x00, bytes(own)), (0x90, bytes(later)), (0x38, bytes(last))])
    functions, left_out = program.functions("kept")
    assert [r[0] for r in left_out] == [0x45, 0x90]
    own_text += "\n".join(text for _, text, _ in functions)
    own_text += blocks.table("kept", "Z80", left_out + [r for _, _, rows in functions for r in rows])
    own_text += "const unsigned char own_z80[256] = {%s};\n" % ",".join(map(str, own))
    # busy_z80 likewise: its ld a,n is noted with two values of n, so the library leaves it to the interpreter (the
    # answer's note first: in a program this small, one changed byte of the loop alone would read as another program)
    busy = busy_z80()
    moved = bytearray(busy)
    moved[0x08] += 5
    program, = md_recomp.sound_programs([(0x00, bytes(busy)), (0x38, bytes(busy)), (0x07, bytes(moved))])
    functions, left_out = program.functions("busy")
    assert [r[0] for r in left_out] == [0x07]
    own_text += "\n".join(text for _, text, _ in functions)
    own_text += blocks.table("busy", "Z80", left_out + [r for _, _, rows in functions for r in rows])
    own_text += "const unsigned char busy_z80[256] = {%s};\n" % ",".join(map(str, busy))
    Path(sys.argv[2]).write_text("/* Made by tools/sega_test/make_code.py */\n" + main_text + sound_text + own_text,
                                 encoding="utf-8", newline="\n")
    Path(sys.argv[3]).write_text("static const unsigned char genesis_rom[] = {\n%s};\n" % "\n".join(
        ",".join(map(str, rom[i:i + 32])) + "," for i in range(0, len(rom), 32)), encoding="utf-8", newline="\n")
    print("Genesis test program: %d 68000 and %d Z80 instructions recompiled -> %s" % (
        len(main_code.insns), len(sound_code.insns), sys.argv[2]))


if __name__ == "__main__":
    main()
