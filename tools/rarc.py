"""Reads RARC archives: Nintendo's GameCube archive format (.arc; The Wind Waker keeps most of
its .rel modules in RELS.arc, also in its demo on Zelda: Collector's Edition). A Yaz0-compressed
archive (.szs) is decompressed first (tools/yaz0.py).

  python tools/rarc.py <file.arc>                   (lists the files: size, path)
  python tools/rarc.py <file.arc> <path> <out>      (writes one file out)
  python tools/rarc.py --help

The layout (big-endian): a 0x20-byte header ("RARC", archive size, header size 0x20, the file
data's offset and size, from 0x20), then an info block at 0x20: node count and offset, entry
count and offset, string table size and offset (offsets from 0x20). Nodes (16 bytes: type, name
offset, name hash, entry count, first entry) are folders; entries (20 bytes: id, name hash,
flags (0x01 file, 0x02 folder) and name offset, data offset (from the file data's start) or the
node index of a folder, size) are a folder's files and subfolders ('.' and '..' included).
"""
import struct
import sys

import yaz0

MAGIC = b'RARC'


def is_rarc(data):
    return data[:4] == MAGIC


def files(data):
    """The files of a RARC archive (Yaz0 data is decompressed first), as {path: bytes}, '/'
    between folders, the root folder's name left out. ValueError if it isn't one."""
    if yaz0.is_yaz0(data):
        data = yaz0.decompress(data)
    if not is_rarc(data) or len(data) < 0x40:
        raise ValueError('not a RARC archive')
    data_off = 0x20 + struct.unpack_from('>I', data, 0x0C)[0]
    nodes_n, nodes_off, _entries_n, entries_off, _str_size, str_off = struct.unpack_from('>6I', data, 0x20)
    nodes_off += 0x20
    entries_off += 0x20
    str_off += 0x20

    def name(off):
        start = str_off + off
        return data[start:data.index(b'\0', start)].decode('latin-1')

    out = {}

    def walk(node, prefix, depth):
        if depth > 32 or node >= nodes_n:   # (a damaged archive: no endless walk)
            return
        _type, _name, _hash, count, first = struct.unpack_from('>IIHHI', data, nodes_off + node * 16)
        for k in range(count):
            e = entries_off + (first + k) * 20
            _id, _h, flags_name, off, size = struct.unpack_from('>HHIII', data, e)
            flags, name_off = flags_name >> 24, flags_name & 0xFFFF
            n = name(name_off)
            if flags & 0x02:   # a folder (its node index in `off`), not '.' or '..'
                if n not in ('.', '..'):
                    walk(off, f'{prefix}{n}/', depth + 1)
            elif flags & 0x01:
                out[prefix + n] = bytes(data[data_off + off:data_off + off + size])

    walk(0, '', 0)
    return out


def main(argv):
    if not argv or argv[0] in ('-h', '--help'):
        print(__doc__)
        return 0
    entries = files(open(argv[0], 'rb').read())
    if len(argv) == 1:
        for p, d in sorted(entries.items()):
            print(f'{len(d):9,} {p}')
        return 0
    with open(argv[2], 'wb') as fp:
        fp.write(entries[argv[1]])
    print(f'{argv[2]}: {len(entries[argv[1]]):,} bytes')
    return 0


if __name__ == '__main__':
    sys.exit(main(sys.argv[1:]))
