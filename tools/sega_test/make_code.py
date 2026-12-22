# SPDX-License-Identifier: GPL-3.0-or-later
"""Recompiles the Genesis test program (genesis.s, z80prog.s): both processors' code as one C file.

usage: make_code.py genesis.bin game.inc genesis_rom.inc
"""

import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent.parent))

from m68k import emit_blocks as m68k_blocks  # noqa: E402
from z80 import emit_blocks as z80_blocks  # noqa: E402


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
    Path(sys.argv[2]).write_text("/* Made by tools/sega_test/make_code.py */\n" + main_text + sound_text,
                                 encoding="utf-8", newline="\n")
    Path(sys.argv[3]).write_text("static const unsigned char genesis_rom[] = {\n%s};\n" % "\n".join(
        ",".join(map(str, rom[i:i + 32])) + "," for i in range(0, len(rom), 32)), encoding="utf-8", newline="\n")
    print("Genesis test program: %d 68000 and %d Z80 instructions recompiled -> %s" % (
        len(main_code.insns), len(sound_code.insns), sys.argv[2]))


if __name__ == "__main__":
    main()
