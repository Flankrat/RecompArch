# SPDX-License-Identifier: GPL-3.0-or-later
"""Builds an SD card image (FAT32, no partition table) from a folder, for the program's
emulated SD card (runtime/ios/dev_sdio.cpp).

  python tools/sd_image.py <folder> <image> [--free <MiB>]   build it (only if the folder changed)
  python tools/sd_image.py --list <image>                    list the files in an image
  python tools/sd_image.py --help

Some releases read files from the console's SD card (Project+: its characters, stages and
music, under sd/Project+/). The game's own FAT driver reads the card a block at a time, so
the program gives it a whole card: this image, made from the release's sd/ folder by
tools/build_generated.py. The folder is the copy to edit; the image is remade when the
folder changes (its files' names, sizes and times are kept next to it in <image>.stamp),
which also drops what the game wrote to the card (replays, saves) since then.

Layout: 512-byte sectors, 4 KiB clusters, 32 reserved sectors (boot sector, FSInfo, backup
at 6), two FATs, then the data; long file names (VFAT) for every name that isn't a plain
8.3 upper-case name. --free (default 64) MiB are left free for what the game writes. Cards up
to 2 GiB are standard SD; a bigger image is reported as SDHC by the program.
"""
import hashlib
import json
import os
import struct
import sys

SECTOR = 512
SPC = 8                      # sectors per cluster (4 KiB)
CLUSTER = SECTOR * SPC
RESERVED = 32
EOC = 0x0FFFFFFF             # end of a cluster chain
SHORT_OK = set('ABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789$%\'-_@~`!(){}^#&')


class Node:
    """A file or folder of the image: its name, data (files), children (folders), clusters."""

    def __init__(self, name, path, is_dir):
        self.name, self.path, self.is_dir = name, path, is_dir
        self.children = []
        self.size = 0 if is_dir else os.path.getsize(path)
        self.first = 0       # first cluster (0: an empty file)
        self.count = 0       # clusters
        self.short = None    # 11-byte 8.3 name
        self.mtime = os.path.getmtime(path)


def scan(folder):
    """The tree under folder (sorted names, so the image is the same every time)."""
    root = Node('', folder, True)
    stack = [root]
    while stack:
        d = stack.pop()
        for n in sorted(os.listdir(d.path), key=str.lower):
            p = os.path.join(d.path, n)
            c = Node(n, p, os.path.isdir(p))
            d.children.append(c)
            if c.is_dir:
                stack.append(c)
    return root


def short_names(d):
    """Gives each child of d an 8.3 name, unique in d (NAME~N.EXT for the others)."""
    used = set()
    for c in d.children:
        base, ext = os.path.splitext(c.name)
        ext = ext[1:]
        plain = (c.name == c.name.upper() and 0 < len(base) <= 8 and len(ext) <= 3 and '.' not in base
                 and all(ch in SHORT_OK for ch in base + ext))
        b = ''.join(ch for ch in base.upper() if ch in SHORT_OK) or 'FILE'
        e = ''.join(ch for ch in ext.upper() if ch in SHORT_OK)[:3]
        if plain:
            cand = (base.upper(), ext.upper())
        else:
            n = 1
            while True:
                tail = f'~{n}'
                cand = (b[:8 - len(tail)] + tail, e)
                if cand not in used:
                    break
                n += 1
        used.add(cand)
        c.short = (cand[0].ljust(8) + cand[1].ljust(3)).encode('ascii')
        c.needs_lfn = not plain


def lfn_entries(name, short):
    """The VFAT long-name entries for name (last part first, as they are stored)."""
    chk = 0
    for b in short:
        chk = (((chk & 1) << 7) | (chk >> 1)) + b & 0xFF
    units = list(name.encode('utf-16-le'))
    chars = [units[i] | units[i + 1] << 8 for i in range(0, len(units), 2)]
    parts = [chars[i:i + 13] for i in range(0, len(chars), 13)]
    out = []
    for k, part in enumerate(parts):
        part = part + ([0x0000] if len(part) < 13 else [])
        part = part + [0xFFFF] * (13 - len(part))
        order = (k + 1) | (0x40 if k == len(parts) - 1 else 0)
        e = struct.pack('<B10sBBB12sH4s', order, struct.pack('<5H', *part[:5]), 0x0F, 0, chk,
                        struct.pack('<6H', *part[5:11]), 0, struct.pack('<2H', *part[11:13]))
        out.append(e)
    return list(reversed(out))


def dos_time(t):
    """FAT date and time words for a file time."""
    import time
    lt = time.localtime(t)
    y = max(1980, min(2107, lt.tm_year))
    return (lt.tm_hour << 11 | lt.tm_min << 5 | lt.tm_sec // 2), ((y - 1980) << 9 | lt.tm_mon << 5 | lt.tm_mday)


def entry(short, attr, first, size, mtime):
    tm, dt = dos_time(mtime)
    return struct.pack('<11sBBBHHHHHHHI', short, attr, 0, 0, tm, dt, dt, first >> 16, tm, dt, first & 0xFFFF, size)


def build(folder, image, free_mib=64):
    root = scan(folder)
    # every folder: 8.3 names, and how many entries (so how many clusters) it needs
    dirs, files = [], []
    stack = [root]
    while stack:
        d = stack.pop()
        dirs.append(d)
        short_names(d)
        n = 0 if d is root else 2
        for c in d.children:
            n += 1 + (len(lfn_entries(c.name, c.short)) if c.needs_lfn else 0)
            (stack if c.is_dir else files).append(c)
        d.count = max(1, -(-(n * 32) // CLUSTER))
    for f in files:
        f.count = -(-f.size // CLUSTER)
    data_clusters = sum(d.count for d in dirs) + sum(f.count for f in files)
    want = data_clusters + free_mib * 1024 * 1024 // CLUSTER
    # FAT32 needs at least 65525 clusters
    clusters = max(want, 65525 + 16)
    fat_sectors = -(-((clusters + 2) * 4) // SECTOR)
    total = RESERVED + 2 * fat_sectors + clusters * SPC
    # allocation: folders first (root at cluster 2), then the files, each contiguous
    nxt = 2
    for d in dirs:
        d.first, nxt = nxt, nxt + d.count
    for f in files:
        if f.count:
            f.first, nxt = nxt, nxt + f.count
    fat = bytearray(fat_sectors * SECTOR)
    struct.pack_into('<II', fat, 0, 0x0FFFFFF8, 0x0FFFFFFF)
    for n in dirs + files:
        for k in range(n.count):
            c = n.first + k
            struct.pack_into('<I', fat, 4 * c, EOC if k == n.count - 1 else c + 1)
    data_start = RESERVED + 2 * fat_sectors
    free = clusters - (nxt - 2)
    with open(image + '.tmp', 'wb') as fp:
        fp.truncate(total * SECTOR)
        # boot sector (and its backup at sector 6)
        bs = bytearray(SECTOR)
        bs[0:3] = b'\xEB\x58\x90'
        bs[3:11] = b'RECOMPAR'
        struct.pack_into('<HBHBHHBHHHII', bs, 11, SECTOR, SPC, RESERVED, 2, 0, 0, 0xF8, 0, 63, 255, 0, total)
        struct.pack_into('<IHHIHH', bs, 36, fat_sectors, 0, 0, 2, 1, 6)
        struct.pack_into('<BBBI11s8s', bs, 64, 0x80, 0, 0x29,
                         int(hashlib.sha1(folder.encode()).hexdigest()[:8], 16), b'SD CARD    ', b'FAT32   ')
        bs[510:512] = b'\x55\xAA'
        info = bytearray(SECTOR)
        struct.pack_into('<I', info, 0, 0x41615252)
        struct.pack_into('<III', info, 484, 0x61417272, free, nxt)
        struct.pack_into('<I', info, 508, 0xAA550000)
        for at in (0, 6):
            fp.seek(at * SECTOR)
            fp.write(bs)
            fp.write(info)
        for k in range(2):
            fp.seek((RESERVED + k * fat_sectors) * SECTOR)
            fp.write(fat)

        def at(cluster):
            return (data_start + (cluster - 2) * SPC) * SECTOR

        parent = {id(c): d for d in dirs for c in d.children}
        for d in dirs:
            out = bytearray()
            if d is not root:
                p = parent[id(d)]
                out += entry(b'.          ', 0x10, d.first, 0, d.mtime)
                out += entry(b'..         ', 0x10, 0 if p is root else p.first, 0, p.mtime)
            for c in d.children:
                if c.needs_lfn:
                    out += b''.join(lfn_entries(c.name, c.short))
                out += entry(c.short, 0x10 if c.is_dir else 0x20, c.first, 0 if c.is_dir else c.size, c.mtime)
            fp.seek(at(d.first))
            fp.write(out)
        for f in files:
            if f.count:
                fp.seek(at(f.first))
                with open(f.path, 'rb') as src:
                    while True:
                        chunk = src.read(1 << 20)
                        if not chunk:
                            break
                        fp.write(chunk)
    os.replace(image + '.tmp', image)
    return len(files), len(dirs), total * SECTOR, free * CLUSTER


def stamp(folder):
    """What the image depends on: every file's path, size and time."""
    h = hashlib.sha1()
    for d, _, names in sorted(os.walk(folder)):
        for n in sorted(names):
            p = os.path.join(d, n)
            st = os.stat(p)
            h.update(f'{os.path.relpath(p, folder)}|{st.st_size}|{int(st.st_mtime)}\n'.encode('utf-8'))
    return h.hexdigest()


def ensure(folder, image, free_mib=64, log=print):
    """Builds the image if it is missing or the folder changed since it was built."""
    s = stamp(folder)
    sp = image + '.stamp'
    if os.path.exists(image) and os.path.exists(sp):
        with open(sp) as fp:
            if json.load(fp).get('stamp') == s:
                return False
    nf, nd, size, free = build(folder, image, free_mib)
    with open(sp, 'w') as fp:
        json.dump({'stamp': s, 'folder': os.path.abspath(folder)}, fp)
    log(f'SD card image {image}: {nf} files in {nd} folders, {size / 2**20:.0f} MiB '
        f'({free / 2**20:.0f} MiB free){" (SDHC: over 2 GiB)" if size > 2**31 else ""}')
    return True


# ---------------------------------------------------------------- reading (tests, --list)

def read_tree(image):
    """[(path, size, data offsets as (offset, length) runs)] of every file in an image."""
    fp = open(image, 'rb')
    bs = fp.read(SECTOR)
    spc, rsv, nfat = bs[13], struct.unpack_from('<H', bs, 14)[0], bs[16]
    fatsz, root = struct.unpack_from('<I', bs, 36)[0], struct.unpack_from('<I', bs, 44)[0]
    fp.seek(rsv * SECTOR)
    fat = fp.read(fatsz * SECTOR)
    data = (rsv + nfat * fatsz) * SECTOR
    csize = spc * SECTOR

    def chain(c):
        out = []
        while 2 <= c < 0x0FFFFFF8:
            out.append(c)
            c = struct.unpack_from('<I', fat, 4 * c)[0] & 0x0FFFFFFF
        return out

    def read(c, n=None):
        b = bytearray()
        for k in chain(c):
            fp.seek(data + (k - 2) * csize)
            b += fp.read(csize)
        return bytes(b[:n]) if n is not None else bytes(b)

    out = []

    def walk(c, prefix):
        raw = read(c)
        lfn = []
        for o in range(0, len(raw), 32):
            e = raw[o:o + 32]
            if e[0] == 0:
                break
            if e[0] == 0xE5:
                continue
            if e[11] == 0x0F:
                units = struct.unpack('<5H', e[1:11]) + struct.unpack('<6H', e[14:26]) + struct.unpack('<2H', e[28:32])
                lfn.insert(0, ''.join(chr(u) for u in units if u not in (0, 0xFFFF)))
                continue
            short = e[0:8].decode('ascii').rstrip() + ('.' + e[8:11].decode('ascii').rstrip() if e[8:11].strip() else '')
            name = ''.join(lfn) or short
            lfn = []
            if short in ('.', '..'):
                continue
            first = struct.unpack_from('<H', e, 20)[0] << 16 | struct.unpack_from('<H', e, 26)[0]
            if e[11] & 0x10:
                walk(first, prefix + name + '/')
            else:
                size = struct.unpack_from('<I', e, 28)[0]
                out.append((prefix + name, size, read(first, size) if size else b''))
    walk(root, '')
    fp.close()
    return out


def main(argv):
    if not argv or '-h' in argv or '--help' in argv:
        print(__doc__)
        return 0
    if argv[0] == '--list':
        for p, s, _ in read_tree(argv[1]):
            print(f'{s:>12}  {p}')
        return 0
    free = 64
    if '--free' in argv:
        i = argv.index('--free')
        free = int(argv[i + 1])
        argv = argv[:i] + argv[i + 2:]
    ensure(argv[0], argv[1], free)
    return 0


if __name__ == '__main__':
    sys.exit(main(sys.argv[1:]))
