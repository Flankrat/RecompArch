# SPDX-License-Identifier: GPL-3.0-or-later
"""Brawl's ".pac" archives (the "ARC" format; the file may be LZ10-compressed, tools/lz.py).

  python tools/brawl_arc.py <file.pac>           lists the entries (index, type, size, REL id)
  python tools/brawl_arc.py <file.pac> <index>   writes entry <index> to <index>.bin

Layout: a 0x40-byte header ("ARC\\0", version, entry count at 6, the archive's name at 0x10),
then each entry: a 0x20-byte header (type u16, index u16, size u32, group u8, redirect s16)
and its data, padded to 0x20. Entries are found by their index field, which is how the game
asks for them (Project+'s Syringe loader reads "file 18 in common2.pac", its core module).
"""
import functools
import struct
import sys

import lz

ENTRY = 0x20


@functools.lru_cache(maxsize=2)
def _unpacked(data):
    return lz.decompress(data)


def unpack(data):
    """The archive's bytes, uncompressed. (The last two are kept: a build asks for the same one several times.)"""
    return _unpacked(bytes(data)) if lz.is_lz10(data) else data


def entries(data):
    """[(index, type, data)] of an archive (raw or compressed bytes); [] if it isn't one."""
    data = unpack(data)
    if data[:4] != b'ARC\0' or len(data) < 0x40:
        return []
    n = struct.unpack_from('>H', data, 6)[0]
    out, o = [], 0x40
    for _ in range(n):
        if o + ENTRY > len(data):
            break
        kind, index, size = struct.unpack_from('>HHI', data, o)
        out.append((index, kind, data[o + ENTRY:o + ENTRY + size]))
        o += ENTRY + ((size + 0x1F) & ~0x1F)
    return out


def read(data, index):
    """The data of the entry with that index."""
    for i, _, d in entries(data):
        if i == index:
            return d
    raise KeyError(f'no entry {index} in the archive')


def rel_id(data):
    """The module id if data is a REL module (version 1-3 header, unlinked), else None."""
    if len(data) < 0x40:
        return None
    mid, nxt, prv, nsec, secoff, _, _, ver = struct.unpack_from('>8I', data, 0)
    if nxt or prv or not 0 < nsec < 64 or secoff not in (0x40, 0x48, 0x4C) or ver not in (1, 2, 3):
        return None
    return mid


def main():
    if len(sys.argv) < 2 or sys.argv[1] in ('-h', '--help'):
        print(__doc__)
        return
    data = open(sys.argv[1], 'rb').read()
    if len(sys.argv) > 2:
        d = read(data, int(sys.argv[2], 0))
        open(f'{sys.argv[2]}.bin', 'wb').write(d)
        print(f'{sys.argv[2]}.bin: {len(d)} bytes')
        return
    for index, kind, d in entries(data):
        rid = rel_id(d)
        print(f'{index:5} type {kind} size {len(d):#x}' + (f' REL id {rid}' if rid is not None else ''))


if __name__ == '__main__':
    main()
