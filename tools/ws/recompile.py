#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""A WonderSwan game's code as the C files of its library (runtime/retro_mesen/ws_library.h), for tools/build_rom_code.py.

    files, found = library(contents, "game", folder, missed_list_or_None)
    python tools/ws/recompile.py <game.ws> <folder> [missed_code.txt]      writes them, to look at

The processor sees the cartridge in three windows: 768 KB of one of its megabytes at 40000 to FFFFF, and one bank of 64 KB each
at 20000 and 30000. Code is looked for window by window; the tables name the places in the file, so that it is found again
wherever a bank is mapped. Which bank a jump into the small windows leads to isn't known beforehand: that code, and what is
reached through addresses the game keeps in memory, is interpreted. The program notes where (missed_code.txt), and the next
build starts looking there as well.
The files are made from the player's own game: they stay on his computer.
"""

import argparse
import os
import sys
import zlib
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent.parent))

from v30mz import emit_blocks, flow  # noqa: E402

HEAD = "/* Made by tools/ws/recompile.py from the player's own game: never publish it. */\n#include \"ws_game.h\"\n\n"
PIECE = 14   # bits: each 16 KB of the cartridge have a file of their own
LINEAR = 0x40000
PORT_WRITES = (0xE6, 0xE7, 0xEE, 0xEF, 0x6E, 0x6F)
EMPTY_RUN = 32   # so many equal bytes 00 or FF are empty cartridge, not code


def is_cartridge(rom):
    """As runtime/retro_mesen/ws_cartridge.h: whole banks of 64 KB, and the far jump the processor starts with, into the
    cartridge, 16 bytes before the end."""
    return 0x10000 <= len(rom) <= 1 << 24 and not len(rom) & 0xFFFF and rom[-16] == 0xEA and \
        (rom[-12] << 8 | rom[-13]) + ((rom[-14] << 8 | rom[-15]) >> 4) >= 0x1000


class Cartridge:
    def __init__(self, rom):
        size = 0x10000
        while size < len(rom):
            size *= 2
        self.data = b"\xFF" * (size - len(rom)) + rom   # (ws_code_size: the end is what counts)
        self.size = size
        self.empty = bytearray(size)
        at = 0
        while at < size:
            end = at + 1
            if self.data[at] in (0, 0xFF):
                while end < size and self.data[end] == self.data[at]:
                    end += 1
                if end - at >= EMPTY_RUN:
                    self.empty[at:end] = b"\1" * (end - at)
            at = end
        self.top = (size - 1) >> 20   # the megabyte that is mapped at the start

    def place(self, window, addr):
        """Where in the file an address is, seen through a window; None: not in it. window: ("linear", megabyte) or ("bank", n)"""
        kind, n = window
        if kind == "linear":
            return (n << 20 | addr) & self.size - 1 if addr >= LINEAR else None
        return (n << 16 | addr & 0xFFFF) & self.size - 1 if addr >> 16 == 2 else None

    def reader(self, window):
        def read_byte(addr):
            at = self.place(window, addr)
            return None if at is None or self.empty[at] else self.data[at]
        return read_byte

    def entry(self, place, ip):
        """(window, (segment, offset)) through which a place is seen with this offset, or None"""
        if not 0 <= place < self.size or (place ^ ip) & 15:
            return None
        if self.size < 1 << 20:
            window, addr = ("linear", self.top), (1 << 20) - self.size + place
        elif place & 0xFFFFF >= LINEAR:
            window, addr = ("linear", place >> 20), place & 0xFFFFF
        else:
            window, addr = ("bank", place >> 16), 0x20000 | place & 0xFFFF
        segment = (addr - ip) >> 4
        return (window, (segment, ip)) if segment >= 0 else None


def read_list(path):
    """The places in the program's list of missed code (runtime/retro/retro_code.h): lines "v30mz rom <number> <state>", hexadecimal.
    number: the place in its lower 24 bits, the offset's bits 12 to 15 above them; state: the offset's bits 4 to 11; its lowest
    four are the place's. Lines nobody can read are left out."""
    try:
        with open(path, encoding="utf-8", errors="replace") as f:
            lines = f.read().splitlines()
    except OSError:
        return []
    out = set()
    for line in lines:
        w = line.split()
        try:
            if len(w) == 4 and w[:2] == ["v30mz", "rom"]:
                number, state = int(w[2], 16), int(w[3], 16)
                if 0 <= number < 1 << 28 and 0 <= state < 256:
                    out.add((number & 0xFFFFFF, number >> 24 << 12 | state << 4 | number & 15))
        except ValueError:
            continue
    return sorted(out)


def find_all(cart, missed):
    """[(window, flow.Code)]: all code that can be found from the start and from the places in the list."""
    entries = {("linear", cart.top): [(0xFFFF, 0)]}
    for place, ip in missed:
        found = cart.entry(place, ip)
        if found:
            entries.setdefault(found[0], []).append(found[1])
    out = {}
    for window in [w for w in entries if w[0] == "bank"]:
        out[window] = code = flow.find_code(cart.reader(window), entries[window])
        # what a bank jumps to outside itself is mostly in the large window, which nearly always shows the last megabyte
        far = {i.far for i in code.insns.values() if i.far and (i.far[0] << 4) + i.far[1] & 0xFFFFF >= LINEAR}
        entries["linear", cart.top] = sorted(far) + entries["linear", cart.top]
    for window in [w for w in entries if w[0] == "linear"]:
        out[window] = flow.find_code(cart.reader(window), entries[window])
    # After a port write the code comes back to the console, which looks whether an interrupt is due now (ws_machine.cpp,
    # WsCpu::Out): what follows has to be a place where it can go on
    for code in out.values():
        for (segment, offset), insn in code.insns.items():
            if insn.op in PORT_WRITES and (segment, offset + insn.size) in code.insns:
                code.leaders.add((segment, offset + insn.size))
    return sorted(out.items())


def write_if_changed(path, text):
    try:
        with open(path, encoding="utf-8") as f:
            if f.read() == text:
                return
    except OSError:
        pass
    with open(path, "w", encoding="utf-8", newline="\n") as f:
        f.write(text)


def library(rom, name, out_dir, missed=None):
    """Writes the files; returns (their paths, what was found, in words). Raises ValueError with a sentence. Several cores can
    compile the pieces, and code found later changes only its own file and the index."""
    if not is_cartridge(rom):
        raise ValueError("This isn't a WonderSwan game file, or it is cut off.")
    cart = Cartridge(rom)
    os.makedirs(out_dir, exist_ok=True)
    pieces, declared, rows, known, insns, computed = {}, [], [], set(), 0, 0
    for window, code in find_all(cart, read_list(missed) if missed else []):
        insns += len(code.insns)
        computed += len(code.computed)
        prefix = "%s%X" % (window[0][0], window[1])
        for fn, text, table in emit_blocks.functions(prefix, code):
            new = [(cart.place(window, addr), ip, fn, cart.place(window, first), size, crc)
                   for addr, ip, fn, first, size, crc in table]
            new = [r for r in new if r[:2] not in known]   # (seen through another window already)
            if not new:
                continue
            known |= {r[:2] for r in new}
            rows += new
            assert text.startswith("static void ")
            declared.append("HIDDEN void %s(V30* c);\n" % fn)
            pieces.setdefault(new[0][3] >> PIECE, []).append("HIDDEN " + text[len("static "):])
    files = []
    for piece, texts in sorted(pieces.items()):
        files.append(os.path.join(out_dir, "%s_%03X.c" % (name, piece)))
        write_if_changed(files[-1], HEAD + "\n".join(texts))
    files.append(os.path.join(out_dir, name + "_index.c"))
    write_if_changed(files[-1], HEAD + "".join(declared) + "\nstatic const V30Block s_blocks[] = {\n"
                     + "".join("    {0x%Xu, 0x%Xu, %s, 0x%Xu, %d, 0x%08Xu},\n" % r for r in sorted(rows)) + "};\n"
                     "const WsGame* ws_%s(uint32_t abi)\n{\n"
                     "    static const WsGame g = { WS_LIBRARY_ABI, %d, 0x%08Xu, %d, s_blocks };\n"
                     "    return abi == WS_LIBRARY_ABI ? &g : 0;\n}\n" % (name, len(rom), zlib.crc32(rom), len(rows)))
    return files, "%d KB: %d instructions in %d functions, %d computed jumps; %d files" % (
        len(rom) // 1024, insns, len(declared), computed, len(files))


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("rom")
    ap.add_argument("folder")
    ap.add_argument("missed", nargs="?")
    a = ap.parse_args()
    try:
        print(library(Path(a.rom).read_bytes(), "game", a.folder, a.missed)[1])
    except ValueError as e:
        sys.exit(str(e))


if __name__ == "__main__":
    main()
