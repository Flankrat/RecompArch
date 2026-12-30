# SPDX-License-Identifier: GPL-3.0-or-later
"""Reads files out of CRI .cvm archives (CRI ROFS: an ISO9660 volume behind a "CVMH" header).

  python tools/cvm.py <file.cvm> [<name>]      lists the files, or prints one file's size/offset
  python tools/cvm.py --help

Used by tools/modules.py for game code that sits inside a .cvm (Zero Gravity: _MAIN.REL in
Image2.cvm). Reads only; game files never leave the build folders.
"""
import io
import struct
import sys

SECTOR = 2048
LISTS_LIMIT = 16 << 20   # (bytes of all folders' lists and of the paths made from them; the biggest seen
                         # is a few sectors)


def _volume(fp):
    """(volume start, primary volume descriptor offset): the PVD is sector 16 of the volume."""
    fp.seek(0)
    head = fp.read(0x200000)   # header + volume descriptors sit near the start
    i = head.find(b'\x01CD001')
    while i >= 0:
        if i >= 16 * SECTOR:
            return i - 16 * SECTOR, i
        i = head.find(b'\x01CD001', i + 1)
    raise ValueError('no ISO9660 volume descriptor (scrambled, or not a CRI ROFS .cvm)')


def _walk(fp, base, lba, size, path, out, seen, spent=0):
    """Puts the files of a folder and of those in it into out. spent: the bytes of lists and paths before
    it; returns them with its own. A prepared archive can have thousands of folders name the same
    sectors, so a limit for each folder alone isn't enough."""
    # A damaged archive's folder can name itself or one above it: each is read once.
    if lba in seen:
        return spent
    seen.add(lba)
    spent += size
    if spent > LISTS_LIMIT or path.count('/') >= 32:
        raise ValueError(f'damaged .cvm: the folder "{path[-80:]}" is too big or too deep')
    fp.seek(base + lba * SECTOR)
    data = fp.read(size)
    o = 0
    while o < len(data):
        n = data[o]
        if n == 0:   # records never cross a sector: go on in the next one
            o = (o // SECTOR + 1) * SECTOR
            continue
        rec = data[o:o + n]
        o += n
        ext_lba, ext_size = struct.unpack_from('<I', rec, 2)[0], struct.unpack_from('<I', rec, 10)[0]
        flags, name = rec[25], rec[33:33 + rec[32]]
        if name in (b'\x00', b'\x01'):
            continue   # "." and ".."
        full = f'{path}/{name.decode("ascii", "replace").split(";")[0]}'.lstrip('/')
        spent += len(full)
        if spent > LISTS_LIMIT:
            raise ValueError('damaged .cvm: its folders name more files than any archive has')
        if flags & 2:
            spent = _walk(fp, base, ext_lba, ext_size, full, out, seen, spent)
        else:
            out[full] = (base + ext_lba * SECTOR, ext_size)
    return spent


def _files(fp):
    base, pvd = _volume(fp)
    fp.seek(pvd)
    root = fp.read(SECTOR)[156:156 + 34]   # root directory record inside the PVD
    out = {}
    _walk(fp, base, struct.unpack_from('<I', root, 2)[0], struct.unpack_from('<I', root, 10)[0], '', out, set())
    return out


def files(path):
    """{name: (offset in the .cvm, size)} for every file in the archive."""
    with open(path, 'rb') as fp:
        return _files(fp)


def read_bytes(data, name):
    """One file of an archive held in memory (a mod's modded .cvm, tools/stage.py)."""
    fp = io.BytesIO(data)
    for n, (off, size) in _files(fp).items():
        if n.lower() == name.lower():
            return data[off:off + size]
    raise FileNotFoundError(f'{name} is not in the archive')


def read(path, name):
    """Contents of one file (names compared case-insensitively)."""
    for n, (off, size) in files(path).items():
        if n.lower() == name.lower():
            with open(path, 'rb') as fp:
                fp.seek(off)
                return fp.read(size)
    raise FileNotFoundError(f'{name} is not in {path}')


if __name__ == '__main__':
    if len(sys.argv) < 2 or sys.argv[1] in ('-h', '--help'):
        print(__doc__)
        sys.exit(0)
    for n, (off, size) in files(sys.argv[1]).items():
        if len(sys.argv) < 3 or n.lower() == sys.argv[2].lower():
            print(f'{size:12,}  @{off:#012x}  {n}')
