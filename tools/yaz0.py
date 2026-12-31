# SPDX-License-Identifier: GPL-3.0-or-later
"""Yaz0 decompression: Nintendo's compression for files on GameCube and Wii discs (the Wind
Waker demo's .rel modules on Zelda: Collector's Edition, .szs archives).

  python tools/yaz0.py <in> <out>      (writes the decompressed bytes)
  python tools/yaz0.py --help

The format: "Yaz0", the decompressed size (big-endian), 8 bytes of padding, then groups of a
code byte and up to 8 items, one per code bit from the highest: bit 1 = one byte as it is,
bit 0 = a copy of earlier output: 2 bytes "NR RR" (distance R + 1 back, N + 2 bytes), or
3 bytes "0R RR NN" when N is 0 (NN + 0x12 bytes). A copy may overlap what it writes.
"""
import struct
import sys

MAGIC = b'Yaz0'


def is_yaz0(data):
    return data[:4] == MAGIC


def decompress(data):
    """The decompressed bytes of Yaz0 data; ValueError if it isn't Yaz0 or is cut off."""
    if not is_yaz0(data) or len(data) < 16:
        raise ValueError('not Yaz0 data')
    size = struct.unpack_from('>I', data, 4)[0]
    out = bytearray()
    src = 16
    try:
        while len(out) < size:
            code = data[src]
            src += 1
            if code == 0xFF and src + 8 <= len(data) and len(out) + 8 <= size:   # (eight bytes as they are)
                out += data[src:src + 8]
                src += 8
                continue
            for bit in range(7, -1, -1):
                if len(out) >= size:
                    break
                if code >> bit & 1:
                    out.append(data[src])
                    src += 1
                    continue
                b1, b2 = data[src], data[src + 1]
                src += 2
                back = ((b1 & 0x0F) << 8 | b2) + 1
                n = b1 >> 4
                if n == 0:
                    n = data[src] + 0x12
                    src += 1
                else:
                    n += 2
                if back > len(out):
                    raise ValueError('a copy reaches before the start')
                start = len(out) - back
                if n <= back:
                    out += out[start:start + n]
                else:   # it overlaps what it writes: what is there, again and again
                    out += (out[start:] * (n // back + 1))[:n]
    except IndexError:
        raise ValueError(f'cut off ({len(out)} of {size} bytes)') from None
    return bytes(out[:size])


def main(argv):
    if len(argv) != 2 or argv[0] in ('-h', '--help'):
        print(__doc__)
        return 0 if argv and argv[0] in ('-h', '--help') else 1
    data = decompress(open(argv[0], 'rb').read())
    with open(argv[1], 'wb') as fp:
        fp.write(data)
    print(f'{argv[1]}: {len(data):,} bytes')
    return 0


if __name__ == '__main__':
    sys.exit(main(sys.argv[1:]))
