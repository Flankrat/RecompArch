# SPDX-License-Identifier: GPL-3.0-or-later
"""Writes programs/spus_code.h: the SPU program programs/spus_code.c, compiled (see its first lines), as numbers for spus.c.

    python3 tools/ps3_test/spus_code.py spus_code.elf"""
import pathlib
import struct
import sys


def main():
    elf = pathlib.Path(sys.argv[1]).read_bytes()
    # what the console needs: the file's head, the list of its parts, the parts. What the linker says about itself stays out
    table, count = struct.unpack_from(">I", elf, 28)[0], struct.unpack_from(">H", elf, 44)[0]
    end = table + 32 * count
    for k in range(count):
        _, offset, _, _, size = struct.unpack_from(">5I", elf, table + 32 * k)
        end = max(end, offset + size)
    data = bytearray(elf[:end].ljust((end + 3) // 4 * 4, b"\0"))
    struct.pack_into(">I", data, 32, 0)       # no list of sections
    struct.pack_into(">HHH", data, 46, 0, 0, 0)
    words = struct.unpack(f">{len(data) // 4}I", data)
    lines = ["    " + ", ".join(f"0x{w:08X}" if w else "0" for w in words[k:k + 12]) + "," for k in range(0, len(words), 12)]
    to = pathlib.Path(__file__).resolve().parent / "programs" / "spus_code.h"
    to.write_text("// SPDX-License-Identifier: GPL-3.0-or-later\n// Made by tools/ps3_test/spus_code.py from spus_code.c; not to be changed by hand\n"
                  f"static const u32 spus_code[{len(words)}] __attribute__((aligned(128))) = {{\n" + "\n".join(lines) + "\n};\n", encoding="utf-8", newline="\n")
    print(to, len(data), "bytes")


if __name__ == "__main__":
    main()
