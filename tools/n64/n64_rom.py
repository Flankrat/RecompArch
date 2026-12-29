#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""What a Nintendo 64 cartridge file says about itself.

    python tools/n64/n64_rom.py <game.z64|.v64|.n64> [--json]

The first 64 bytes are the header (n64brew.dev, "ROM Header"). Devices that copied cartridges wrote the bytes in three orders;
Rom puts them back the way the console reads them. Nothing is written, and the player's file stays as it is.
"""
import argparse
import hashlib
import json
import sys
from pathlib import Path

HEADER, PROGRAM = 0x40, 0x1000      # the header's size; where the program begins, behind the cartridge's own loader
LARGEST = 64 << 20                  # what the console can address as a cartridge
# How far each byte of four has been moved: (its first bytes in the file, the order's name, where bytes 0 to 3 are to be found)
ORDERS = (0, 'big-endian', (0, 1, 2, 3)), (1, 'byte-swapped', (1, 0, 3, 2)), (3, 'little-endian', (3, 2, 1, 0))
# The country letter of the game ID, and whether its televisions show 50 pictures a second
REGIONS = {'E': ('USA', False), 'J': ('Japan', False), 'N': ('Canada', False), 'B': ('Brazil', False), 'K': ('Korea', False),
           'C': ('China', False), 'G': ('Gateway 64', False), 'A': ('all', False), 'P': ('Europe', True), 'D': ('Germany', True), 'F': ('France', True),
           'H': ('Netherlands', True), 'I': ('Italy', True), 'S': ('Spain', True), 'U': ('Australia', True), 'W': ('Scandinavia', True),
           'L': ('Gateway 64', True), 'X': ('Europe', True), 'Y': ('Europe', True), 'Z': ('Europe', True)}
# libdragon's "advanced homebrew header": game ID ED, and in the last byte what the cartridge holds
SAVES = ('none', 'eeprom4k', 'eeprom16k', 'sram256k', 'sram768k', 'flash1m', 'sram1m')


class NotARom(ValueError):
    """Why this file isn't a cartridge, in words for the player."""


def order_of(data):
    """The entry of ORDERS a file is written in, or None. The console's first byte is always 80, and no other of the four is."""
    fits = [row for row in ORDERS if data[row[0]] == 0x80]
    return fits[0] if len(fits) == 1 else None


def straight(data, places):
    """data with every four bytes put in order; what is over at the end stays."""
    whole = len(data) & ~3
    if places == (0, 1, 2, 3):
        return bytes(data)
    out = bytearray(data)
    for n, place in enumerate(places):
        out[n:whole:4] = data[place:whole:4]
    return bytes(out)


class Rom:
    """A cartridge file. data: in the console's order; file: as the player has it."""

    def __init__(self, file):
        if len(file) < PROGRAM + 4:
            raise NotARom('This file is too small for a Nintendo 64 game.')
        if len(file) > LARGEST:
            raise NotARom('This file is larger than any Nintendo 64 game.')
        order = order_of(file)
        if not order:
            raise NotARom('This file is not a Nintendo 64 game.')
        self.file, self.order = bytes(file), order[1]
        self.data = straight(file, order[2])
        self.entry = int.from_bytes(self.data[8:12], 'big')
        if self.entry >> 30 != 2 or self.entry & 3:
            raise NotARom("This Nintendo 64 file is damaged: its start address can't be right.")
        self.sha1 = hashlib.sha1(self.data).hexdigest()

    @property
    def title(self):
        """The name in the header: ASCII, or Shift-JIS on Japanese cartridges."""
        name = self.data[0x20:0x34].rstrip(b'\0 ').decode('shift_jis', 'replace')
        return ''.join(c for c in name if c.isprintable() and c != '\ufffd').strip()

    @property
    def game_id(self):
        letters = self.data[0x3B:0x3F]
        return letters.decode('ascii') if letters.isalnum() else ''

    @property
    def revision(self):
        return self.data[0x3F]

    @property
    def is_homebrew(self):
        return self.data[0x3C:0x3E] == b'ED'

    @property
    def save(self):
        """The kind of save memory if the file says so (only homebrew's can), else 'unknown'."""
        kind = self.revision >> 4
        return SAVES[kind] if self.is_homebrew and kind < len(SAVES) else 'unknown'

    @property
    def region(self):
        return REGIONS.get(chr(self.data[0x3E]), ('unknown', False))[0]

    @property
    def pal(self):
        return REGIONS.get(chr(self.data[0x3E]), ('unknown', False))[1]

    def describe(self):
        return {'title': self.title, 'game_id': self.game_id, 'revision': self.revision, 'region': self.region, 'pal': self.pal,
                'save': self.save, 'entry': f'{self.entry:08x}', 'size': len(self.file), 'byte_order': self.order, 'sha1': self.sha1}


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('game', type=Path)
    ap.add_argument('--json', action='store_true')
    a = ap.parse_args()
    try:
        found = Rom(a.game.read_bytes()).describe()
    except (NotARom, OSError) as e:
        sys.exit(f'{a.game.name}: {e}')
    print(json.dumps(found, indent=1) if a.json else '\n'.join(f'{k}: {v}' for k, v in found.items()))


if __name__ == '__main__':
    main()
