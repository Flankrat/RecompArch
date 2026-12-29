# SPDX-License-Identifier: GPL-3.0-or-later
"""The Saturn disc's own header and what has to be loaded to start its program.

  python tools/saturn_ip.py <header.bin>      what the header says (the disc's first 32 KB of user data)
  python tools/saturn_ip.py -h

A Saturn disc starts with a header in its first 16 sectors: which console and region it is for, the
product number, the controllers it knows, and where its first program goes in memory. That program
is the first file in the disc's root directory, whatever its name. This module reads the header and
works out the loading plan; it reads no image files and no file system itself: boot_plan() is given
two functions by whoever does (the disc reader the CD consoles share):

    read_sectors(sector, count) -> bytes      user data, 2048 bytes a sector
    list_root() -> [(name, sector, size, is_dir), ...]      in the order they are on the disc

Only the header's fields are used. The code areas in those sectors are never run, taken apart or
kept: the family starts the program itself (cores-design SATURN-DESIGN.md, "Starting without a BIOS").

Where the facts come from: the field layout is as in Ymir (libs/ymir-core/include/ymir/media/
saturn_header.hpp, commit e12c8689), the way to the first program and the default stacks as in Kronos
(YabauseQuickLoadGame in yabause/src/ctrl/src/yabause.c, cs2.c, commit e21fe2f9). No code was taken.
"""
import argparse
import struct
import sys
from dataclasses import dataclass, field

SECTOR = 2048
HEADER_SECTORS = 16
HARDWARE = b'SEGA SEGASATURN'
AREAS = {'J': 'Japan', 'T': 'Asia (NTSC)', 'U': 'North America', 'B': 'Central/South America (NTSC)',
         'K': 'Korea', 'A': 'Asia (PAL)', 'E': 'Europe', 'L': 'Central/South America (PAL)'}
PERIPHERALS = {'J': 'control pad', 'A': 'analog pad', 'E': '3D pad', 'M': 'mouse', 'K': 'keyboard',
               'S': 'steering wheel', 'T': 'multitap', 'G': 'light gun', 'W': 'RAM cartridge',
               'R': 'ROM cartridge', 'C': 'link cable', 'D': 'link cable', 'X': 'modem',
               'Q': 'pachinko controller', 'F': 'floppy drive', 'P': 'Video CD card'}
MASTER_STACK, SLAVE_STACK = 0x06002000, 0x06001000
WORK_RAM = ((0x00200000, 0x00100000), (0x06000000, 0x00100000))


class SaturnDiscError(ValueError):
    """The disc can't be started; the text is for the player."""


@dataclass
class Header:
    maker: str
    product: str
    version: str
    date: str
    disc: int               # this disc's number and how many there are
    discs: int
    areas: str              # letters of AREAS, in the header's order
    peripherals: str        # letters of PERIPHERALS
    title: str
    master_stack: int
    slave_stack: int
    first_address: int
    first_size: int         # 0: the whole file


@dataclass
class BootPlan:
    header: Header
    name: str               # the first program's file, for logs
    sector: int
    size: int
    address: int            # where it goes, in the cached address range
    notes: list = field(default_factory=list)


def parse_header(data):
    if len(data) < 0x100:
        raise SaturnDiscError('This file is too short to be a Saturn disc.')
    if data[:15] != HARDWARE:
        raise SaturnDiscError('This is not a Saturn disc.')

    def text(start, end):
        return data[start:end].decode('latin-1').replace('\0', ' ').strip()
    # "CD-1/2": disc 1 of 2. Some discs write other things here; then it is the only disc.
    numbers = text(0x38, 0x40).rpartition('-')[2].split('/')
    disc, discs = (int(n) for n in numbers) if len(numbers) == 2 and all(n.isascii() and n.isdigit() for n in numbers) else (1, 1)
    master, slave, first, size = struct.unpack('>4I', data[0xE8:0xF8])
    return Header(maker=text(0x10, 0x20), product=text(0x20, 0x2A), version=text(0x2A, 0x30), date=text(0x30, 0x38),
                  disc=disc, discs=discs,
                  areas=''.join(c for c in text(0x40, 0x50) if c in AREAS),
                  peripherals=''.join(c for c in text(0x50, 0x60) if c in PERIPHERALS),
                  title=' '.join(text(0x60, 0xD0).split()),
                  master_stack=master or MASTER_STACK, slave_stack=slave or SLAVE_STACK,
                  first_address=first, first_size=size)


def in_work_ram(address, size):
    """The cached address of a block that lies wholly in one of the two work RAMs, or None."""
    a = address & 0x1FFFFFFF
    return a if address >> 29 in (0, 1) and any(lo <= a and a + size <= lo + n for lo, n in WORK_RAM) else None


def boot_plan(read_sectors, list_root):
    header = parse_header(read_sectors(0, HEADER_SECTORS))
    first = next((f for f in list_root() if not f[3]), None)
    if first is None:
        raise SaturnDiscError('This disc has no program to start: its root directory holds no file.')
    name, sector, size = first[:3]
    if not size:
        raise SaturnDiscError(f"This disc's first program ({name}) is empty.")
    address = in_work_ram(header.first_address, size)
    if address is None:
        raise SaturnDiscError(f"This disc's first program ({name}, {size} bytes) doesn't fit where its header "
                              f'puts it (0x{header.first_address:08X}).')
    plan = BootPlan(header, name, sector, size, address)
    if header.first_size not in (0, size):
        plan.notes.append(f'the header says {header.first_size} bytes, the file has {size}: the file is right')
    if not header.areas:
        plan.notes.append('the header names no region')
    return plan


def describe(h):
    return '\n'.join((
        f'title        {h.title}', f'product      {h.product}  {h.version}  {h.date}  ({h.maker})',
        f'disc         {h.disc} of {h.discs}', 'regions      ' + ', '.join(AREAS[c] for c in h.areas),
        'controllers  ' + ', '.join(dict.fromkeys(PERIPHERALS[c] for c in h.peripherals)),
        f'stacks       0x{h.master_stack:08X}, 0x{h.slave_stack:08X}',
        f'program at   0x{h.first_address:08X}'))


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('header')
    a = ap.parse_args(argv)
    try:
        with open(a.header, 'rb') as f:
            print(describe(parse_header(f.read(HEADER_SECTORS * SECTOR))))
    except (OSError, SaturnDiscError) as e:
        sys.exit(f'saturn_ip: {e}')


if __name__ == '__main__':
    main()
