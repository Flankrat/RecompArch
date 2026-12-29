# SPDX-License-Identifier: GPL-3.0-or-later
"""A Master System, Game Gear or SG-1000 game file as the recompiler sees it: the same rules as runtime/retro_mesen/sms_cart.h (the
console's reader), and which part of the file each cartridge board shows where (as MesenCE b21adf2's Core/SMS/Carts map them)."""

import zlib
from dataclasses import dataclass

HEADER, SMALLEST, LARGEST, PLAIN = 512, 0x400, 0x400000, 0xC000
MSX = {0x77EFE84A, 0x06965ED9, 0xF89AF3CC, 0x0A77FA5E, 0x445525E2, 0x83F0EEDE, 0x9195C34C, 0xA05258F5}
NEMESIS = {0xE316C06D}
KOREAN = {0x89B79E77, 0x97D03541, 0x929222C4, 0x18FB98A3}


class BadFile(ValueError):
    """What is wrong with the file, in words for the player."""


@dataclass(frozen=True)
class Window:
    """A piece of the processor's addresses that shows one bank at a time."""
    first: int
    end: int
    bank: int     # which one at the start
    fixed: int = -1  # always this place of the file, whatever the program does


def _board(rom, crc):
    """(name, windows, address written to -> the window it chooses a bank for)"""
    if len(rom) > 0x8000 and int.from_bytes(rom[0x7FE6:0x7FE8], "little") + int.from_bytes(rom[0x7FE8:0x7FEA], "little") == 0x10000:
        return "codemasters", [Window(0, 0x4000, 0), Window(0x4000, 0x8000, 1), Window(0x8000, 0xC000, 0)], {0: 0, 0x4000: 1, 0x8000: 2}
    if crc in MSX or crc in NEMESIS:
        first = [Window(0, 0x2000, 0, len(rom) - 0x2000), Window(0x2000, 0x4000, 0, 0x2000)] if crc in NEMESIS else [Window(0, 0x4000, 0, 0)]
        k = len(first)
        return "msx", first + [Window(a, a + 0x2000, 0) for a in range(0x4000, 0xC000, 0x2000)], {0: k + 2, 1: k + 3, 2: k, 3: k + 1}
    if crc in KOREAN:
        return "korean", [Window(0, 0x8000, 0, 0), Window(0x8000, 0xC000, 0)], {0xA000: 1}
    if len(rom) <= PLAIN:
        return "none", [Window(0, 0xC000, 0, 0)], {}
    return "sega", [Window(0, 0x4000, 0), Window(0x4000, 0x8000, 1), Window(0x8000, 0xC000, 2)], {0xFFFD: 0, 0xFFFE: 1, 0xFFFF: 2}


class Cart:
    def __init__(self, data):
        data = bytes(data)
        if len(data) > LARGEST + HEADER:
            raise BadFile("This file is larger than any cartridge for this console.")
        if len(data) % 0x400 == HEADER:
            data = data[HEADER:]
        if len(data) < SMALLEST or len(data) > LARGEST or data[0] in (0xFF, 0x76) or data[:256] == data[:1] * 256 or \
                all(b >= 0x20 or 9 <= b <= 13 for b in data[:256]):  # (text)
            raise BadFile("This isn't a Master System, Game Gear or SG-1000 game.")
        self.used, self.crc = len(data), zlib.crc32(data)
        self.board, self.windows, self.registers = _board(data, self.crc)
        size = SMALLEST
        while size < len(data):
            size *= 2
        self.bytes = data + bytes(size - len(data))

    def window(self, addr):
        """The number of the window an address is in, or None: the console's own memory."""
        for k, w in enumerate(self.windows):
            if w.first <= addr < w.end:
                return k
        return None

    def place(self, shown, addr):
        """Where in the file the byte is that stands at an address; None: nobody knows, or not in the file. shown: the bank in each window."""
        k = self.window(addr)
        if k is None:
            return None
        w = self.windows[k]
        if w.fixed >= 0:
            return (w.fixed + addr - w.first) % len(self.bytes)
        if self.board == "sega" and addr < 0x400:  # the first 1 KB stays, for the interrupts
            return addr
        return None if shown[k] is None else (shown[k] * (w.end - w.first) + addr - w.first) % len(self.bytes)

    def entries(self):
        """Where the processor starts and where interrupts lead (the picture's, and the Pause button's), and which banks are there."""
        first = tuple(w.bank for w in self.windows)
        later = tuple(w.bank if w.fixed >= 0 or w.first < 0x8000 else None for w in self.windows)
        return [(0, first), (0x38, later), (0x66, later)]
