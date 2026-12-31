# SPDX-License-Identifier: GPL-3.0-or-later
"""Nintendo LZ77 decompression: the "LZ10" format (header byte 0x10) and "LZ11" (0x11), each
followed by the unpacked size in 3 bytes little-endian (0: in the next 4 bytes, LZ11).

  python tools/lz.py <file> [<out>]      unpacks a file (prints the size; writes <out> if given)
  python tools/lz.py --help

Used by tools/modules.py for code modules stored compressed on the disc (Super Paper Mario:
files/rel/rel.bin, LZ10), tools/rel_modules.py (New Super Mario Bros. Wii: rels/*.rel.LZ,
LZ11), Brawl's .pac archives and game icons. After the header, a flag byte precedes each group
of 8 blocks, high bit first; a 0 bit is one literal byte, a 1 bit a back-reference (it may
overlap what it copies):
  LZ10: 2 bytes "NR RR": N + 3 bytes from R + 1 back
  LZ11: by the first nibble: 0 -> 3 bytes "0N NR RR", N + 0x11 bytes; 1 -> 4 bytes
        "1N NN NR RR", N + 0x111 bytes; else 2 bytes "NR RR", N + 1 bytes (R + 1 back)
"""
import sys


def is_lz10(data):
    """Whether data looks like an LZ10 stream (header 0x10 and a plausible size)."""
    return len(data) > 4 and data[0] == 0x10 and 0 < int.from_bytes(data[1:4], 'little') < 64 << 20


def is_lz(data):
    """Whether data looks like an LZ10 or LZ11 stream (header 0x10/0x11 and a plausible size)."""
    if len(data) <= 4 or data[0] not in (0x10, 0x11):
        return False
    size = int.from_bytes(data[1:4], 'little')
    if size == 0 and data[0] == 0x11 and len(data) > 8:
        size = int.from_bytes(data[4:8], 'little')
    return 0 < size < 256 << 20


def decompress(data, limit=None):
    """Unpacks LZ10 or LZ11 data; with limit, only its first `limit` bytes (enough to read a
    header)."""
    kind = data[0]
    size = int.from_bytes(data[1:4], 'little')
    p = 4
    if kind == 0x11 and size == 0:
        size = int.from_bytes(data[4:8], 'little')
        p = 8
    if limit is not None:
        size = min(size, limit)
    out = bytearray()
    while len(out) < size:
        flags = data[p]
        p += 1
        if not flags and p + 8 <= len(data) and len(out) + 8 <= size:   # (eight literal bytes)
            out += data[p:p + 8]
            p += 8
            continue
        for bit in range(7, -1, -1):
            if len(out) >= size:
                break
            if not flags >> bit & 1:
                out.append(data[p])
                p += 1
                continue
            b1 = data[p]
            if kind != 0x11:
                length = (b1 >> 4) + 3
                dist = ((b1 & 15) << 8 | data[p + 1]) + 1
                p += 2
            elif b1 >> 4 == 0:
                length = ((b1 & 15) << 4 | data[p + 1] >> 4) + 0x11
                dist = ((data[p + 1] & 15) << 8 | data[p + 2]) + 1
                p += 3
            elif b1 >> 4 == 1:
                length = ((b1 & 15) << 12 | data[p + 1] << 4 | data[p + 2] >> 4) + 0x111
                dist = ((data[p + 2] & 15) << 8 | data[p + 3]) + 1
                p += 4
            else:
                length = (b1 >> 4) + 1
                dist = ((b1 & 15) << 8 | data[p + 1]) + 1
                p += 2
            start = len(out) - dist
            if start < 0:
                raise ValueError('a back-reference reaches before the start')
            if length <= dist:
                out += out[start:start + length]
            else:   # it overlaps what it copies: what is there, again and again
                out += (out[start:] * (length // dist + 1))[:length]
    return bytes(out[:size])


if __name__ == '__main__':
    if len(sys.argv) < 2 or sys.argv[1] in ('-h', '--help'):
        print(__doc__)
        sys.exit(0)
    raw = decompress(open(sys.argv[1], 'rb').read())
    print(f'{len(raw):,} bytes')
    if len(sys.argv) > 2:
        open(sys.argv[2], 'wb').write(raw)
