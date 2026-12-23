# SPDX-License-Identifier: GPL-3.0-or-later
"""Disc images as sectors: open_image(path) -> Disc, for .cue (with one or many .bin files), .gdi
(one file per track), .bin, .iso and .cso (an ISO in deflated blocks).

  disc.tracks          [Track]: number, kind ('audio', 'mode1', 'mode2'), start, pregap, sectors, session
  disc.sectors         how many sectors there are
  disc.read_raw(n)     the 2352 bytes of sector n; None when the image holds only the user data
  disc.read_data(n, count=1)   the user data of sectors, 2048 bytes each
  disc.subheader(n)    a Mode 2 sector's 8-byte subheader (file, channel, submode, coding, twice), else None
  disc.subq(n)         12 bytes of subchannel Q, or None (none of these formats has it)

Sector 0 is the first after the two-second lead-in gap (MSF 00:02:00); a GD-ROM's second area starts at
sector 45000 (session 2), and nothing is stored for the sectors between. An image is untrusted: a wrong
or cut-off file raises DiscError with one sentence the player can use.
"""
import os
import re
import struct
import zlib
from dataclasses import dataclass

RAW, USER = 2352, 2048
SYNC = b'\0' + b'\xff' * 10 + b'\0'


class DiscError(Exception):
    pass


@dataclass
class Track:
    number: int
    kind: str
    start: int         # its first sector (index 01)
    pregap: int        # sectors before it that belong to it (index 00)
    sectors: int
    session: int = 1


@dataclass
class _Extent:
    """Sectors first..first+count-1 are at `offset` in `file`, `size` bytes each; file None: silence
    or zeros the CUE sheet describes without storing them."""
    first: int
    count: int
    file: object
    offset: int
    size: int
    kind: str


class Disc:
    def __init__(self, tracks, extents, files):
        self.tracks, self._extents, self._files = tracks, extents, files
        self.sectors = max((e.first + e.count for e in extents), default=0)

    def close(self):
        for f in self._files:
            f.close()

    def __enter__(self):
        return self

    def __exit__(self, *_):
        self.close()

    def _extent(self, n):
        for e in self._extents:
            if e.first <= n < e.first + e.count:
                return e
        raise DiscError(f'The disc image has no sector {n} (it ends at {self.sectors}).')

    def _stored(self, e, n):
        if e.file is None:
            return bytes(e.size)
        e.file.seek(e.offset + (n - e.first) * e.size)
        data = e.file.read(e.size)
        if len(data) != e.size:
            raise DiscError(f'The disc image is cut off at sector {n}.')
        return data

    def read_raw(self, n):
        e = self._extent(n)
        return self._stored(e, n) if e.size == RAW else None

    def subheader(self, n):
        e = self._extent(n)
        if e.kind == 'audio' or e.size == USER:
            return None
        data = self._stored(e, n)
        if e.size == 2336:
            return data[:8]
        return data[16:24] if data[15] == 2 else None

    def read_data(self, n, count=1):
        return b''.join(self._user(k) for k in range(n, n + count))

    def _user(self, n):
        e = self._extent(n)
        if e.kind == 'audio':
            raise DiscError(f'Sector {n} is sound, not data.')
        data = self._stored(e, n)
        if e.size == USER:
            return data
        if e.size == 2336:              # Mode 2 without sync and header: the 8-byte subheader first
            return data[8:8 + USER]
        # the sector's own mode byte decides, not what the CUE sheet calls it
        return data[24:24 + USER] if data[15] == 2 else data[16:16 + USER]

    def subq(self, n):
        self._extent(n)
        return None


def _open(path):
    try:
        return open(path, 'rb')
    except OSError as e:
        raise DiscError(f"The file {os.path.basename(path)} can't be opened: {e.strerror or e}.") from None


def open_image(path):
    ext = os.path.splitext(path)[1].lower()
    if ext == '.cue':
        return _open_cue(path)
    if ext == '.gdi':
        return _open_gdi(path)
    f = _open(path)
    size = os.fstat(f.fileno()).st_size
    head = f.read(24)
    if head[:4] == b'CISO' and len(head) == 24:
        return _open_cso(f, head, size, path)
    if head[:12] == SYNC and size % RAW == 0:
        kind, sector = ('mode2' if head[15] == 2 else 'mode1'), RAW
    elif size and size % USER == 0:
        kind, sector = 'mode1', USER
    else:
        f.close()
        raise DiscError(f'{os.path.basename(path)} is not a disc image this program knows '
                        '(it takes .cue with .bin, .gdi, .bin, .iso and .cso).')
    n = size // sector
    return Disc([Track(1, kind, 0, 0, n)], [_Extent(0, n, f, 0, sector, kind)], [f])


class _Cso:
    """The part of a file object Disc uses, over a CSO's blocks: each deflated on its own, or stored
    as it is when its index entry's top bit is set."""

    def __init__(self, f, name, size, block, index, shift):
        self.f, self.name, self.size, self.block, self.index, self.shift = f, name, size, block, index, shift
        self.at, self.last = 0, (None, b'')

    def seek(self, at):
        self.at = at

    def close(self):
        self.f.close()

    def _block(self, n):
        if self.last[0] != n:
            here, following = self.index[n], self.index[n + 1]
            at = (here & 0x7FFFFFFF) << self.shift
            length = ((following & 0x7FFFFFFF) << self.shift) - at
            want = min(self.block, self.size - n * self.block)
            if not 0 < length <= self.block * 2 + (1 << self.shift):
                raise DiscError(f'{self.name} is damaged (block {n}).')
            self.f.seek(at)
            data = self.f.read(length)
            if not here >> 31:
                try:
                    data = zlib.decompressobj(-15).decompress(data, want)
                except zlib.error:
                    data = b''
            if len(data) < want:
                raise DiscError(f'{self.name} is damaged or cut off (block {n}).')
            self.last = (n, data[:want])
        return self.last[1]

    def read(self, count):
        out = b''
        while len(out) < count and self.at < self.size:
            n, skip = divmod(self.at, self.block)
            part = self._block(n)[skip:skip + count - len(out)]
            out += part
            self.at += len(part)
        return out


def _open_cso(f, head, length, path):
    name = os.path.basename(path)
    _, _, size, block, version, shift = struct.unpack_from('<4sIQIBB', head)
    blocks = (size + block - 1) // block if block else 0
    if version > 1 or block < USER or block > 1 << 20 or shift > 11 or not size or size % USER or 24 + 4 * (blocks + 1) > length:
        f.close()
        raise DiscError(f'{name} is a kind of CSO this program does not know, or it is damaged.')
    f.seek(24)
    index = struct.unpack(f'<{blocks + 1}I', f.read(4 * (blocks + 1)))
    n = size // USER
    cso = _Cso(f, name, size, block, index, shift)
    return Disc([Track(1, 'mode1', 0, 0, n)], [_Extent(0, n, cso, 0, USER, 'mode1')], [cso])


KINDS = {'AUDIO': ('audio', RAW), 'MODE1/2048': ('mode1', USER), 'MODE1/2352': ('mode1', RAW),
         'MODE2/2336': ('mode2', 2336), 'MODE2/2352': ('mode2', RAW), 'CDI/2352': ('mode2', RAW)}


def is_number(text):
    """Whether int() takes it: isdigit alone also says yes to a superscript 2, and int() refuses thousands
    of digits."""
    return text.isascii() and text.isdigit() and len(text) <= 9


def _msf(text, line):
    m = re.fullmatch(r'(\d{1,3}):(\d{2}):(\d{2})', text)
    if not m or int(m[2]) > 59 or int(m[3]) > 74:
        raise DiscError(f'The CUE sheet has a time that is not mm:ss:ff on line {line}: {text}.')
    return (int(m[1]) * 60 + int(m[2])) * 75 + int(m[3])


def _beside(folder, name):
    """The file a CUE sheet names, next to the sheet (never elsewhere: sheets carry the paths of the
    computer they were made on); case doesn't matter."""
    name = re.split(r'[\\/]', name)[-1]
    path = os.path.join(folder, name)
    if not os.path.isfile(path):
        for other in os.listdir(folder or '.'):
            if other.lower() == name.lower():
                return os.path.join(folder, other)
        raise DiscError(f"The CUE sheet needs the file {name}, which isn't next to it.")
    return path


def _open_cue(path):
    with _open(path) as f:
        text = f.read(1 << 20).decode('utf-8-sig', 'replace')
    folder = os.path.dirname(path)
    files, tracks = [], []      # tracks: dicts, turned into sectors below
    session = 1
    for line, raw in enumerate(text.splitlines(), 1):
        words = re.findall(r'"([^"]*)"|(\S+)', raw)
        words = [a or b for a, b in words]
        if not words:
            continue
        what = words[0].upper()
        if what == 'FILE' and len(words) >= 3:
            if words[-1].upper() != 'BINARY':
                raise DiscError(f'The CUE sheet uses a {words[-1]} file; only BINARY ones are supported.')
            files.append(' '.join(words[1:-1]))
        elif what == 'TRACK' and len(words) >= 3:
            if words[2].upper() not in KINDS or not is_number(words[1]):
                raise DiscError(f'The CUE sheet has a kind of track this program does not know: {words[2]}.')
            if not files:
                raise DiscError('The CUE sheet has a track before its first FILE line.')
            tracks.append(dict(number=int(words[1]), type=words[2].upper(), file=len(files) - 1, index={},
                               pregap=0, postgap=0, session=session))
        elif what in ('INDEX', 'PREGAP', 'POSTGAP') and tracks and len(words) >= 2:
            if what == 'INDEX' and len(words) >= 3 and is_number(words[1]):
                tracks[-1]['index'][int(words[1])] = _msf(words[2], line)
            elif what != 'INDEX':
                tracks[-1][what.lower()] = _msf(words[1], line)
        elif what == 'REM' and len(words) >= 3 and words[1].upper() == 'SESSION' and is_number(words[2]):
            session = int(words[2])
        # (CATALOG, FLAGS, ISRC, TITLE...: nothing a reader needs)
    if not tracks:
        raise DiscError('The CUE sheet has no tracks.')
    if [t['number'] for t in tracks] != list(range(tracks[0]['number'], tracks[0]['number'] + len(tracks))):
        raise DiscError('The CUE sheet\'s tracks are not in order.')

    handles = []
    try:
        for name in files:
            handles.append(_open(_beside(folder, name)))
        return Disc(*_lay_out(tracks, handles, files), handles)
    except Exception:
        for h in handles:
            h.close()
        raise


def _lay_out(tracks, handles, names):
    """Where every track's sectors are on the disc and in the files. Index times count sectors from
    the start of the track's file; PREGAP and POSTGAP are sectors that are in no file."""
    out, extents, at = [], [], 0
    for k, t in enumerate(tracks):
        kind, size = KINDS[t['type']]
        index = t['index']
        if 1 not in index:
            raise DiscError(f"The CUE sheet's track {t['number']} has no INDEX 01.")
        first = index.get(0, index[1])      # where the track's bytes begin in its file
        same = [u for u in tracks[:k] if u['file'] == t['file']]
        if not same:
            first = 0                       # (whatever is before a file's first index is on the disc too)
            t['byte'] = 0
        else:
            t['byte'] = same[-1]['byte'] + (first - same[-1]['first']) * KINDS[same[-1]['type']][1]
        t['first'] = first
        if index[1] < first or (same and first < same[-1]['index'][1]):
            raise DiscError(f"The CUE sheet's times for track {t['number']} run backwards.")
        later = next((u for u in tracks[k + 1:] if u['file'] == t['file']), None)
        length = handles[t['file']].seek(0, os.SEEK_END)
        if later is not None:
            end = later['index'].get(0, later['index'].get(1, first))
            count = end - first
        else:
            count = (length - t['byte']) // size
        if count <= index[1] - first or t['byte'] + count * size > length:
            raise DiscError(f"Track {t['number']}'s file {names[t['file']]} is shorter than the CUE sheet says.")
        if k and t['session'] > tracks[k - 1]['session']:
            # between two sessions: the earlier one's lead-out (90 s behind the first session, 30 s behind later ones)
            # and the next one's lead-in (60 s); in no image and not in the sheet's times, but in the disc's sector numbers
            at += (6750 if tracks[k - 1]['session'] == tracks[0]['session'] else 2250) + 4500
        if t['pregap']:
            extents.append(_Extent(at, t['pregap'], None, 0, size, kind))
            at += t['pregap']
        extents.append(_Extent(at, count, handles[t['file']], t['byte'], size, kind))
        lead = index[1] - first
        out.append(Track(t['number'], kind, at + lead, t['pregap'] + lead, count - lead, t['session']))
        at += count
        if t['postgap']:
            extents.append(_Extent(at, t['postgap'], None, 0, size, kind))
            at += t['postgap']
    return out, extents


def _open_gdi(path):
    """One line per track: number, first sector, 0 (sound) or 4 (data), bytes per sector, file, offset."""
    with _open(path) as f:
        lines = [x for x in f.read(1 << 16).decode('utf-8-sig', 'replace').splitlines() if x.strip()]
    tracks, extents, handles, folder = [], [], [], os.path.dirname(path)
    try:
        if not lines or not is_number(lines[0].strip()) or int(lines[0]) != len(lines) - 1:
            raise DiscError('The GDI file does not list as many tracks as it says.')
        for line in lines[1:]:
            m = re.fullmatch(r'\s*(\d{1,9})\s+(\d{1,9})\s+([04])\s+(2048|2352)\s+(?:"([^"]+)"|(\S+))\s+(\d{1,9})\s*', line)
            if not m:
                raise DiscError(f'The GDI file has a line this program does not understand: {line.strip()}')
            number, start, size, offset = int(m[1]), int(m[2]), int(m[4]), int(m[7])
            handles.append(_open(_beside(folder, m[5] or m[6])))
            count = (handles[-1].seek(0, os.SEEK_END) - offset) // size
            if count <= 0 or (extents and start < extents[-1].first + extents[-1].count):
                raise DiscError(f"The GDI file's track {number} is empty or overlaps the one before it.")
            kind = 'audio' if m[3] == '0' else 'mode1'
            extents.append(_Extent(start, count, handles[-1], offset, size, kind))
            tracks.append(Track(number, kind, start, 0, count, 2 if start >= 45000 else 1))
        return Disc(tracks, extents, handles)
    except Exception:
        for h in handles:
            h.close()
        raise
