#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Reads a Nintendo 64 game file: all three byte orders, the header, and what is needed to start on a game nobody
has a recipe for.

A cartridge dump comes in one of three byte orders. The usual file extensions (.z64, .v64, .n64) are often wrong, so
the first four bytes decide:
  80 37 12 40  big-endian, the console's own order
  37 80 40 12  each pair of bytes swapped
  40 12 37 80  each group of four reversed
Everything after this works on the big-endian form; the player's file is never changed.

Usage:
  python tools/n64/n64_rom.py GAME [--json]          say what the file is
  python tools/n64/n64_rom.py GAME --recipe FOLDER   write a first, "experimental" recipe.json for it

Exit code 1 with a message when the file isn't an N64 game.
"""
import argparse
import hashlib
import json
import os
import re
import struct
import sys

HEADER = 0x40
CODE_START = 0x1000            # where the game proper begins; before it are the header and its first loader
MAX_SIZE = 64 << 20
# The loader in the file copies this much of the game to the start address before anything of the game runs.
BOOT_SIZE = 0x100000

ORDERS = {bytes((0x80, 0x37, 0x12, 0x40)): 'big-endian', bytes((0x37, 0x80, 0x40, 0x12)): 'byte-swapped',
          bytes((0x40, 0x12, 0x37, 0x80)): 'little-endian'}
REGIONS = {'E': 'USA', 'J': 'Japan', 'P': 'Europe', 'D': 'Germany', 'F': 'France', 'I': 'Italy', 'S': 'Spain',
           'U': 'Australia', 'X': 'Europe', 'Y': 'Europe', 'A': 'Japan, USA', 'N': 'Canada', 'B': 'Brazil', 'K': 'Korea',
           'C': 'China', 'G': 'USA', 'H': 'Netherlands', 'W': 'Scandinavia'}
PAL = set('PDFISUXYHW')


class NotARom(ValueError):
    pass


def byte_order(first4):
    """'big-endian', 'byte-swapped', 'little-endian' or None. The first byte (80) is fixed; the other three are
    the cartridge's timing settings, which homebrew may set differently."""
    known = ORDERS.get(bytes(first4))
    if known:
        return known
    at = [i for i, b in enumerate(first4) if b == 0x80]
    return {0: 'big-endian', 1: 'byte-swapped', 3: 'little-endian'}.get(at[0]) if len(at) == 1 else None


def to_big_endian(data, order):
    if order == 'big-endian':
        return bytes(data)
    out = bytearray(len(data))
    if order == 'byte-swapped':
        out[0::2], out[1::2] = data[1::2], data[0::2]
    else:
        for i in range(4):
            out[i::4] = data[3 - i::4]
    return bytes(out)


class Rom:
    """A game in big-endian form. data: the whole file; the header's fields as attributes."""

    def __init__(self, raw):
        if len(raw) < CODE_START + 16:
            raise NotARom(f'too small for a Nintendo 64 game ({len(raw)} bytes)')
        if len(raw) > MAX_SIZE:
            raise NotARom(f'too big for a Nintendo 64 game ({len(raw) >> 20} MiB)')
        self.order = byte_order(raw[:4])
        if self.order is None:
            raise NotARom('not a Nintendo 64 game file: the first four bytes aren\'t a cartridge header in any byte order')
        self.padding = -len(raw) % 4
        self.data = to_big_endian(raw + b'\0' * self.padding, self.order)
        h = self.data[:HEADER]
        self.entry, = struct.unpack_from('>I', h, 8)
        self.check_code = struct.unpack_from('>II', h, 0x10)
        self.title = ''.join(c if c.isprintable() else ' ' for c in h[0x20:0x34].decode('shift_jis', 'replace')).strip()
        self.game_id = ''.join(chr(c) if 0x20 < c < 0x7F else '' for c in h[0x3B:0x3F])
        self.revision = h[0x3F]
        self.region = REGIONS.get(self.game_id[3:4], '') if len(self.game_id) == 4 else ''
        self.pal = self.game_id[3:4] in PAL
        if not 0x80000000 <= self.entry < 0x80800000 or self.entry & 3:
            raise NotARom(f'the start address in the header ({self.entry:08X}) isn\'t in the console\'s memory')
        self.sha1 = hashlib.sha1(self.data[:len(self.data) - self.padding] if self.padding else self.data).hexdigest()

    @property
    def boot(self):
        """The bytes in memory when the game starts."""
        return self.data[CODE_START:CODE_START + BOOT_SIZE]

    def describe(self):
        return {'title': self.title, 'game_id': self.game_id, 'revision': self.revision, 'region': self.region,
                'video': 'PAL' if self.pal else 'NTSC', 'size': len(self.data) - self.padding, 'byte_order': self.order,
                'entry': f'0x{self.entry:08X}', 'check_code': '%08X-%08X' % self.check_code, 'sha1': self.sha1}


def load(path):
    try:
        if os.path.getsize(path) > MAX_SIZE:
            raise NotARom(f'too big for a Nintendo 64 game ({os.path.getsize(path) >> 20} MiB)')
        with open(path, 'rb') as f:
            return Rom(f.read())
    except OSError as e:
        raise NotARom(f'can\'t read {path}: {e.strerror or e}') from e


def folder_name(rom):
    name = ''.join(w[:1].upper() + w[1:].lower() for w in re.findall(r'[A-Za-z0-9]+', rom.title))
    return name or 'N64Game' + rom.sha1[:8].upper()


def recipe(rom):
    """The recipe of a game nobody has tried. What isn't known is said so, not guessed."""
    title = rom.title.title() if rom.title.isupper() else rom.title or 'Unknown Nintendo 64 game'
    return {'_comment': f'{title}: an experimental recipe made from the game file by tools/n64/n64_rom.py.',
            'title': title, 'console': 'n64', 'core': 'core_n64', 'short': folder_name(rom), 'experimental': True,
            'app_name': 'RecompArch_' + folder_name(rom), 'app_title': f'RecompArch - {title}',
            'releases': [{'id': rom.game_id, 'revision': rom.revision, 'name': rom.region or 'unknown region', 'sha1': rom.sha1}],
            'save_type': 'unknown'}


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument('game')
    p.add_argument('--json', action='store_true', help='print the facts as JSON')
    p.add_argument('--recipe', metavar='FOLDER', help='write recipe.json there')
    a = p.parse_args()
    try:
        rom = load(a.game)
    except NotARom as e:
        sys.exit(f'{os.path.basename(a.game)}: {e}')
    facts = rom.describe()
    print(json.dumps(facts, indent=1, ensure_ascii=False) if a.json else '\n'.join(f'{k:11} {v}' for k, v in facts.items()))
    if a.recipe:
        os.makedirs(a.recipe, exist_ok=True)
        with open(os.path.join(a.recipe, 'recipe.json'), 'w', encoding='utf-8', newline='\n') as f:
            json.dump(recipe(rom), f, indent=2, ensure_ascii=False)
            f.write('\n')


if __name__ == '__main__':
    main()
