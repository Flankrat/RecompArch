# SPDX-License-Identifier: GPL-2.0-or-later
"""Read the export table of a Wii static module symbol file (.sel).

A .sel file uses the RSO header layout; only the section table and the export
table are read here.

Usage:
    python tools/sel.py <file.sel>      print one line per exported symbol:
                                        "<value as 8 hex digits> sec<NN> <name>"
    from sel import parse_sel           parse_sel(path) -> (sections, symbols)
        sections: [(offset, size), ...] in section-table order
        symbols:  [(name, value, section index), ...] in export-table order

All numbers in the file are big-endian 32-bit. Run with --help to show this text.
"""
import struct
import sys


def _words(data, offset, count):
    """Read `count` big-endian 32-bit words starting at `offset`."""
    return struct.unpack_from('>%dI' % count, data, offset)


def parse_sel(path):
    """Return (sections, symbols) for the .sel file at `path`."""
    with open(path, 'rb') as f:
        data = f.read()

    # Header: eight words; word 2 = section count, word 3 = section table offset.
    header = _words(data, 0, 8)
    sec_count, sec_table = header[2], header[3]

    # Export fields at 0x40: table offset, table size in bytes, name string base.
    exports_start, exports_bytes, names_off = _words(data, 0x40, 3)

    # Section table: (offset, size) pairs, 8 bytes each.
    sections = [_words(data, sec_table + 8 * i, 2) for i in range(sec_count)]

    # Export table: 16-byte entries (name offset, value, section, hash).
    symbols = []
    entry_count = exports_bytes // 16
    for i in range(entry_count):
        name_rel, value, section, _hash = _words(data, exports_start + 16 * i, 4)
        start = names_off + name_rel
        end = data.index(b'\0', start)   # raises ValueError if the NUL is missing
        symbols.append((data[start:end].decode('utf-8'), value, section))
    return sections, symbols


def main(argv):
    if any(a in ('-h', '--help') for a in argv):
        print(__doc__)
        return 0
    if len(argv) != 1:
        print(__doc__, file=sys.stderr)
        return 2
    _, symbols = parse_sel(argv[0])
    for name, value, section in symbols:
        print(f'{value:08x} sec{section:>2} {name}')
    return 0


if __name__ == '__main__':
    sys.exit(main(sys.argv[1:]))
