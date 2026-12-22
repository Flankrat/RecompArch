# SPDX-License-Identifier: GPL-3.0-or-later
"""The files on a disc: ISO 9660, as PlayStation, PlayStation 2, PSP, Saturn and Dreamcast discs
have it. No extensions (Joliet, Rock Ridge, UDF): games don't use them.

  fs = FileSystem(disc)             disc: anything with read_data(sector) -> 2048 bytes
  fs = FileSystem(disc, start=n)    a volume that begins at sector n (a second session or layer);
                                    its descriptors are at n + 16
  fs.root()                         the root directory's records in the order they have on the disc
  fs.walk()                         every file and directory, depth first
  fs.find('DIR/NAME.EXT')           File or None; case and ';1' don't matter
  fs.read(file)                     its bytes

A File says where it is, so a console's own way of reading (by sector) works from it too.
"""
from dataclasses import dataclass

SECTOR = 2048


class FileSystemError(Exception):
    pass


@dataclass
class File:
    path: str           # 'DIR/NAME.EXT', without the version
    lba: int            # its first sector on the disc
    size: int           # bytes, 2048 a sector (also for CD-XA files whose sectors hold more)
    is_dir: bool
    version: int = 1
    xa: int = 0         # the CD-XA attribute word (0: the record has none)
    interleave: tuple = (0, 0)    # (sectors per unit, gap): files woven into each other

    @property
    def name(self):
        return self.path.rsplit('/', 1)[-1]


class FileSystem:
    MAX_DIR = 1 << 22            # a directory larger than 4 MB is a broken image

    def __init__(self, disc, start=0):
        self.disc, self.volume = disc, ''
        for n in range(start + 16, start + 32):
            d = disc.read_data(n)
            if d[1:6] != b'CD001':
                break
            if d[0] == 1:
                self.volume = d[40:72].decode('ascii', 'replace').rstrip()
                self._root = self._record(d[156:190], '')
                if self._root is None or not self._root.is_dir:
                    break
                return
            if d[0] == 255:
                break
        raise FileSystemError('The disc has no file system this program knows (ISO 9660).')

    @staticmethod
    def _record(r, folder):
        """A directory record as a File; None for one that makes no sense."""
        if len(r) < 34 or 33 + r[32] > len(r):
            return None
        name = r[33:33 + r[32]].decode('ascii', 'replace')
        base, _, version = name.partition(';')
        xa_at = 33 + r[32] + (1 - r[32] % 2)
        xa = int.from_bytes(r[xa_at + 4:xa_at + 6], 'big') if r[xa_at + 6:xa_at + 8] == b'XA' else 0
        return File(f'{folder}/{base}' if folder else base, int.from_bytes(r[2:6], 'little'),
                    int.from_bytes(r[10:14], 'little'), bool(r[25] & 2),
                    int(version) if version.isascii() and version.isdigit() and len(version) < 6 else 1, xa, (r[26], r[27]))

    def list(self, folder):
        """The records of a directory (a File), in disc order, without '.' and '..'."""
        if folder.size > self.MAX_DIR:
            raise FileSystemError(f'The directory {folder.path or "/"} is impossibly large: the disc image is damaged.')
        out = []
        prefix = '' if folder is self._root else folder.path
        for n in range((folder.size + SECTOR - 1) // SECTOR):
            data, at = self.disc.read_data(folder.lba + n), 0
            while at < SECTOR and data[at]:       # (a record never crosses a sector; 0: the rest is empty)
                f = self._record(data[at:at + data[at]], prefix)
                if f is None:
                    raise FileSystemError(f'The directory {folder.path or "/"} is damaged.')
                if data[at + 33:at + 33 + data[at + 32]] not in (b'\0', b'\1'):
                    out.append(f)
                at += data[at]
        return out

    def root(self):
        return self.list(self._root)

    def walk(self):
        todo, seen = [iter(self.root())], {self._root.lba}
        while todo:
            f = next(todo[-1], None)
            if f is None:
                todo.pop()
                continue
            yield f
            if f.is_dir and f.lba not in seen:    # (a damaged image could loop)
                seen.add(f.lba)
                todo.append(iter(self.list(f)))

    def find(self, path):
        folder, parts = self._root, [p for p in path.replace('\\', '/').split('/') if p]
        for k, part in enumerate(parts):
            want = part.partition(';')[0].upper()
            folder = next((f for f in self.list(folder)
                           if f.name.upper().rstrip('.') == want.rstrip('.') and (f.is_dir or k == len(parts) - 1)), None)
            if folder is None:
                return None
        return folder

    def read(self, f):
        if f.interleave[0]:
            raise FileSystemError(f'{f.path} is woven into another file, which this program can\'t read yet.')
        out = bytearray()
        for n in range((f.size + SECTOR - 1) // SECTOR):
            out += self.disc.read_data(f.lba + n)
        return bytes(out[:f.size])
