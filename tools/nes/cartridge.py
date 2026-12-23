# SPDX-License-Identifier: GPL-3.0-or-later
"""A cartridge's program as the code finder sees it (a `space` of tools/m6502/flow.py): which part of
the file can be at which address.

An NES game's program is up to a few MB; the processor sees 32 KB of it, from 8000 on, in windows
the game switches. For each common board this file says how large the windows are and which of them
always show the same bank; that is where the game starts and where most calls lead. What a switched
window shows is only known when the program has just chosen it with a fixed number. The rest is found
while playing: the running game notes what it ran without compiled code, for the next build.

Nothing here can make a game go wrong. If a board does something else than this says, code is
compiled that never runs, and code that runs isn't compiled at first: before a function runs,
m6502_block_fits looks whether all of it is really there, in steps of 2 KB, the smallest banks known. The
windows' sizes come from the boards' descriptions in the NESdev wiki.
"""

FIRST = 0x8000
SMALLEST = 0x1000  # what is taken for boards not listed here

# board -> its windows: (first address, size, bank from the end that is always there, or None)
_LAST_8K_FIXED = ((0x8000, 0x2000, None), (0xA000, 0x2000, None), (0xC000, 0x2000, None), (0xE000, 0x2000, 1))
_LAST_16K_FIXED = ((0x8000, 0x4000, None), (0xC000, 0x4000, 1))
_ONE_32K = ((0x8000, 0x8000, None),)
_BOARDS = {
    1: _LAST_16K_FIXED,   # MMC1 (can also switch the other half, or all 32 KB)
    2: _LAST_16K_FIXED,   # UxROM
    4: ((0x8000, 0x2000, None), (0xA000, 0x2000, None), (0xC000, 0x2000, 2), (0xE000, 0x2000, 1)),  # MMC3
    5: _LAST_8K_FIXED,    # MMC5
    7: _ONE_32K,          # AxROM
    9: ((0x8000, 0x2000, None), (0xA000, 0x2000, 3), (0xC000, 0x2000, 2), (0xE000, 0x2000, 1)),  # MMC2
    10: _LAST_16K_FIXED,  # MMC4
    11: _ONE_32K,         # Color Dreams
    34: _ONE_32K,         # BNROM, NINA-001
    66: _ONE_32K,         # GxROM
    69: _LAST_8K_FIXED,   # FME-7
    71: _LAST_16K_FIXED,  # Camerica
}
_NOT_SWITCHED = {0, 3}    # NROM, CNROM
_UNKNOWN = tuple((a, SMALLEST, (0x10000 - a) // SMALLEST if a >= 0xE000 else None) for a in range(FIRST, 0x10000, SMALLEST))


class Cartridge:
    """nes: a NesFile of nes_file.py"""

    def __init__(self, nes):
        self.prg, self.mapper = nes.prg, nes.mapper
        self.windows = []  # (first address, size, shift that is always there or None)
        if len(self.prg) % SMALLEST:
            return         # no board I know of; the interpreter plays it
        boards = ((FIRST, 0x8000, 1),) if self.mapper in _NOT_SWITCHED else _BOARDS.get(self.mapper, _UNKNOWN)
        for first, size, from_end in boards:
            if size >= len(self.prg):  # there is only one bank, perhaps seen several times
                self.windows += [(a, len(self.prg), -a) for a in range(first, first + size, len(self.prg))]
            else:
                place = None if from_end is None else (len(self.prg) - from_end * size) % len(self.prg)
                self.windows.append((first, size, None if place is None else place - first))

    def window(self, addr):
        for w in self.windows:
            if w[0] <= addr < w[0] + w[1]:
                return w
        return None

    def bank(self, shift, addr):
        """Two addresses with the same answer are always mapped together (blocks.groups)."""
        return self.window(addr)[0]

    # ---- what flow.py asks ----
    def reader(self, shift, addr):
        w, prg = self.window(addr), self.prg
        if w is None:
            return lambda a: None
        return lambda a: prg[a + shift] if w[0] <= a < w[0] + w[1] and 0 <= a + shift < len(prg) else None

    def shift_at(self, shift, addr, to, chosen):
        w = self.window(to)
        if w is None:
            return None
        if w == self.window(addr):
            return shift
        return chosen.get(w[0]) if w[2] is None else w[2]

    def chooses(self, addr, value):
        """Boards on which one write to the program's addresses chooses the bank."""
        if addr < FIRST or self.mapper not in (2, 7):
            return None
        first, size, _ = self.windows[0]
        banks = len(self.prg) // size
        return first, (value & (7 if self.mapper == 7 else 0xFF)) % banks * size - first

    def entries(self):
        """Where the processor starts and where interrupts lead, as (shift, address)."""
        w, found = self.window(0xFFFA), []
        if w is None:
            return found
        shifts = [w[2]] if w[2] is not None else [p - w[0] for p in range(0, len(self.prg) - w[1] + 1, w[1])]
        for shift in shifts:
            read = self.reader(shift, 0xFFFA)
            for v in (0xFFFC, 0xFFFA, 0xFFFE):
                to = read(v) | read(v + 1) << 8
                there = self.shift_at(shift, v, to, {})
                if there is not None:
                    found.append((there, to))
        return found
