# SPDX-License-Identifier: GPL-3.0-or-later
"""What a SNES game file is, and where its bytes appear in the console's memory: runtime/snes/snes_cartridge.c in
Python, for the recompiler. How it decides is explained there; recomparch_snes_test compares the two.

    cart = read(contents)            None: not a SNES game that this can tell
    cart.place(address)              ("rom", offset), ("ram", offset) or None
    cart.read_byte(address)          the program's byte there, or None: what tools/w65816/flow.py asks for
"""

from dataclasses import dataclass

LOROM, HIROM, EXHIROM = 0, 1, 2
HEADER = (0x7FC0, 0xFFC0, 0x40FFC0)
LARGEST = 0x800000
STARTS = (0x78, 0x18, 0x4C, 0x5C, 0xC2, 0xE2)       # SEI, CLC, jumps, REP, SEP
CHIPS = ("none", "dsp", "superfx", "obc1", "sa1", "sdd1", "srtc", "spc7110", "st010", "st018", "cx4", "other")


def wrap(at, size):
    base = 0
    while size:
        large = 1 << size.bit_length() - 1
        if large == size:
            return base + at % size
        at %= 2 * large
        if at < large:
            return base + at
        at, base, size = at - large, base + large, size - large
    return 0


def total(rom):
    """The sum of all bytes the console sees, repeated parts included (as wrap() repeats them)."""
    if not rom:
        return 0
    large = 1 << len(rom).bit_length() - 1
    rest = rom[large:]
    return sum(rom[:large]) + (total(rest) * (large >> (len(rest) - 1).bit_length()) if rest else 0)


def _word(rom, at):
    return rom[at] | rom[at + 1] << 8


@dataclass
class Cartridge:
    rom: bytes
    map: int
    chip: str
    ram_size: int
    battery: bool
    fast: bool
    pal: bool
    checksum_ok: bool
    reset: int
    title: str
    skip: int

    def place(self, address):
        bank, low, half = address >> 16 & 0xFF, address & 0xFFFF, address >> 16 & 0x7F
        if bank in (0x7E, 0x7F):
            return None
        if self.chip == "superfx":
            return self._superfx_place(bank, low)
        if self.chip == "sa1":
            return self._sa1_place(bank, low)
        if self.chip == "sdd1":
            return self._sdd1_place(bank, low)
        if self.chip == "spc7110":
            return self._spc7110_place(bank, low)
        if self.chip == "obc1" and half < 0x40 and 0x6000 <= low < 0x8000 and self.ram_size:
            return "ram", (low - 0x6000) % self.ram_size
        if self.map == LOROM:
            if low >= 0x8000:
                return "rom", wrap(half << 15 | low & 0x7FFF, len(self.rom))
            if half >= 0x70 and self.ram_size:
                return "ram", (half - 0x70 << 15 | low) % self.ram_size
            return None
        if half < 0x40 and low < 0x8000:
            if low >= 0x6000 and self.ram_size and (half >= 0x20 if self.map == HIROM else bank >= 0x80):
                return "ram", ((half & 0x1F) << 13 | low & 0x1FFF) % self.ram_size
            return None
        upper = 0x400000 if self.map == EXHIROM and bank < 0x80 else 0
        return "rom", wrap(upper | (half & 0x3F) << 16 | low, len(self.rom))

    def _superfx_place(self, bank, low):
        """The Super FX's wiring, as MesenCE's Gsu constructor maps it: see superfx_place() in snes_cartridge.c. The chip's
        RAM is "ram", so the code finder takes it for data."""
        size = len(self.rom)
        pages = size + 0xFFF >> 12
        small = pages <= 0x100
        lower = bank < 0x40 or 0x80 <= bank < 0xC0
        if lower and 0x3000 <= low < 0x4000:
            return None                                   # the chip's registers
        if lower and bank & 0x3F != 0x3F and 0x6000 <= low < 0x8000:
            return ("ram", (low - 0x6000) % self.ram_size) if self.ram_size else None
        if bank in (0x70, 0x71) or small and bank in (0xF0, 0xF1):
            return ("ram", ((bank & 1) << 16 | low) % self.ram_size) if self.ram_size else None
        if bank < 0x40 and low >= 0x8000:
            first, page = 0, bank << 3 | (low - 0x8000) >> 12
        elif 0x40 <= bank < 0x60:
            first, page = 0, (bank - 0x40) << 4 | low >> 12
        elif 0x80 <= bank < 0xC0 and low >= 0x8000 and (small or pages > 0x200):
            first, page = 0 if small else 0x200 % pages, (bank - 0x80) << 3 | (low - 0x8000) >> 12
        elif bank >= 0xC0 and (bank < 0xE0 if small else pages > 0x400):
            first, page = 0 if small else 0x400 % pages, (bank - 0xC0) << 4 | low >> 12
        else:
            return None
        return "rom", (((first + page) % pages) << 12 | low & 0xFFF) % size

    def _sa1_place(self, bank, low):
        """The SA-1's wiring after a reset, as MesenCE's Sa1 maps it for the main processor: see sa1_place() in
        snes_cartridge.c. BW-RAM is "ram"; I-RAM (3000-37FF) and the SA-1's registers are nothing here."""
        size = len(self.rom)
        pages = (1 << (size - 1).bit_length()) >> 12       # two chips (1.5, 3 MB): the smaller one repeats, see wrap()
        lower = bank < 0x40 or 0x80 <= bank < 0xC0
        if lower and low < 0x8000:
            return ("ram", (low - 0x6000) % self.ram_size) if low >= 0x6000 and self.ram_size else None
        if 0x40 <= bank < 0x50 and self.ram_size:
            return "ram", ((bank - 0x40) << 16 | low) % self.ram_size
        if lower:
            page = (0x200 if bank & 0x80 else 0) + ((bank & 0x3F) << 3) + (low - 0x8000 >> 12)
        elif bank >= 0xC0:
            page = (bank - 0xC0 << 4) + (low >> 12)
        elif low >= 0x8000 and bank < 0x7E:
            page = (bank << 3) + (low - 0x8000 >> 12)
        else:
            return None
        return ("rom", wrap((page % pages) << 12 | low & 0xFFF, size)) if pages else None

    def _page(self, page, low):
        """The program's byte at `low` of its 4 KB page `page`, counted round: see program_page() in snes_cartridge.c."""
        size = len(self.rom)
        pages = (1 << (size - 1).bit_length()) >> 12
        return ("rom", wrap((page % pages) << 12 | low & 0xFFF, size)) if pages else None

    def _sdd1_place(self, bank, low):
        """The S-DD1's wiring after a reset: see sdd1_place() in snes_cartridge.c."""
        lower = bank < 0x40 or 0x80 <= bank < 0xC0
        if self.ram_size and (lower and 0x6000 <= low < 0x8000 or 0x70 <= bank < 0x74):
            return "ram", ((bank & 0x3F) * 0x2000 + low - 0x6000 if lower else bank - 0x70 << 16 | low) % self.ram_size
        if lower and low >= 0x8000:
            return self._page((bank & 0x3F) << 3 | low - 0x8000 >> 12, low)
        return self._page(bank - 0xC0 << 4 | low >> 12, low) if bank >= 0xC0 else None

    def _spc7110_place(self, bank, low):
        """The SPC7110's wiring after a reset: see spc7110_place() in snes_cartridge.c."""
        size, lower = len(self.rom), bank < 0x40 or 0x80 <= bank < 0xC0
        longer = size >= 0x600000
        data = max(0, size - (0x200000 if longer else 0x100000)) >> 12
        if lower and low < 0x8000:
            return ("ram", ((bank & 0x3F) * 0x2000 + low - 0x6000) % self.ram_size) if low >= 0x6000 and self.ram_size else None
        if lower or 0xC0 <= bank < 0xD0:
            return self._page((bank & 0x3F) << 4 | low >> 12, low)
        if longer and 0x40 <= bank < 0x50:
            return self._page(0x600 + (bank - 0x40 << 4 | low >> 12), low)
        if bank < 0xD0 or not data:
            return None
        return self._page(0x100 + ((bank >> 4) - 0xD) * 0x100 % data + ((bank & 15) << 4 | low >> 12), low)

    def read_byte(self, address):
        at = self.place(address)
        return self.rom[at[1]] if at and at[0] == "rom" else None


def _judge(rom, at, wiring):
    """The method is that of bsnes (scoreHeader) and MAME (snes_validate_infoblock); see judge() in snes_cartridge.c."""
    if at + 64 > len(rom):
        return 0
    reset, mode = _word(rom, at + 0x3C), rom[at + 0x15] & 0x2F
    if reset < 0x8000:
        return 0
    first = rom[at & ~0x7FFF | reset & 0x7FFF]
    if first in (0x00, 0xFF, 0xDB, 0x02):
        return 0
    points = 1 + 4 * (first in STARTS) + 6 * (_word(rom, at + 0x1C) ^ _word(rom, at + 0x1E) == 0xFFFF)
    if mode == (0x20, 0x21, 0x25)[wiring]:
        points += 4
    elif mode in ((0x23, 0x22), (0x2A,), ())[wiring]:
        points += 3
    return points + 2 * all(0x20 <= b < 0x7F for b in rom[at:at + 21])


def read(contents):
    skip = 512 if len(contents) % 1024 == 512 else 0
    rom = bytes(contents[skip:])
    if not 0x8000 <= len(rom) <= LARGEST:
        return None
    points, wiring = max((_judge(rom, HEADER[w], w), w) for w in (LOROM, HIROM, EXHIROM))
    if points < 3:
        return None
    at = HEADER[wiring]
    kind, ram, region = rom[at + 0x16], rom[at + 0x18], rom[at + 0x19]
    if kind & 15 < 3 or kind == 0xFF:
        chip = "none"
    elif kind in (0x17, 0x18):
        chip = "other"                                    # MesenCE's "FX3", a newer Super FX for homebrew: not yet
    elif kind >> 4 < 6:
        chip = CHIPS[1 + (kind >> 4)]
    else:
        chip = {0x00: "spc7110", 0x01: "st010", 0x02: "st018", 0x10: "cx4"}.get(rom[at - 1], "other") if kind >> 4 == 15 else "other"
    stored = _word(rom, at + 0x1E)
    title = ""
    for b in rom[at:at + 21]:
        if not 0x20 <= b < 0x7F:
            break
        title += chr(b)
    ram_size = 0 if kind & 15 == 0 or not 0 < ram < 10 else 1024 << ram
    if chip == "superfx":                                 # its own RAM, also the save: the size at 00FFBD, else 64 KB (MesenCE)
        ram_size = 1024 << rom[at - 3] if 1 <= rom[at - 3] <= 7 else 0x10000
    return Cartridge(rom, wiring, chip, ram_size, kind != 0xFF and kind & 15 in (2, 5, 6, 9, 10),
                     rom[at + 0x15] & 0xF0 == 0x30, 2 <= region <= 12 or region == 17,
                     total(rom) & 0xFFFF == stored and stored ^ _word(rom, at + 0x1C) == 0xFFFF, _word(rom, at + 0x3C), title.rstrip(" "), skip)
