# SPDX-License-Identifier: GPL-3.0-or-later
"""PlayStation Vita files: open what is already readable, refuse the rest politely.

A Vita program comes wrapped like this:

    VPK        a plain zip: eboot.bin (the program), sce_sys/param.sfo (title, ID), sce_module/ (libraries)
    folder     the same, unpacked; or a folder (or zip) of several, perhaps as the console keeps them:
               app/<ID> the game, patch/<ID> its update (files that replace the game's), addcont/<ID>/<name> additions
    SELF       eboot.bin, *.suprx: a header, a table of segments, the segments (perhaps zlib-packed)
    ELF        the program itself, 32-bit ARM

A SELF's segment table says for every segment whether it is encrypted. Homebrew isn't; games as sold
are, and usually the folder around them too. Nothing here can decrypt. Whether a game can be opened is
decided by its program files alone, by what their own tables say (find_games, Game.check):

    ready        every program file can be read
    protected    one can't, or most data files don't look like what their names say
    damaged      a file is not what it should be; the problem names it
    incomplete   something is missing, or the copy replaced a file of the game with one of its own

Every size and offset in a file is checked before it is used, and a game's programs together may be no
larger than the console's memory: a damaged or malicious file ends in BadFile, never in a crash or in
more memory than a real game of that size takes.

SELF layout: vita-toolchain's src/self.h (MIT, Copyright 2015 Sergi Granell, Danielle Church), read
as documentation of the format; no code from it is used.
"""
import bisect
import os
import struct
import zipfile
import zlib
from dataclasses import dataclass, field

MAX_FILE = 512 << 20            # the console's memory: all programs of a game together, as files and unpacked
MAX_SFO = 64 << 10              # param.sfo; real ones have a few thousand bytes
LOCKED = "This file is encrypted. RecompArch can only open files that aren't."

SELF_MAGIC = b'SCE\0'
ELF_MAGIC = b'\x7fELF'
ET_SCE_EXEC, ET_SCE_RELEXEC = 0xFE00, 0xFE04
EM_ARM = 40
PT_LOAD, PT_SCE_RELA = 1, 0x60000000

READY, PROTECTED, DAMAGED, INCOMPLETE = 'ready', 'protected', 'damaged', 'incomplete'
_PROGRAMS = ('.suprx', '.self')
# Not the game's: a loader that an old way of copying games left in place of the game's own start-up
_FOREIGN = 'sce_module/steroid.suprx'

# How files of well-known kinds begin. A folder whose data is still encrypted has none of these right.
_KINDS = {'.png': b'\x89PNG', '.sfo': b'\0PSF', '.gxt': b'GXT\0', '.gxp': b'GXP\0', '.at9': b'RIFF', '.wav': b'RIFF', '.ogg': b'OggS',
          '.jpg': b'\xff\xd8\xff', '.zip': b'PK'}
_SAMPLE = 12

# What Python's zip reader raises for damaged files besides BadZipFile: ValueError for names that aren't the
# text they claim to be, OverflowError and struct.error for impossible offsets, NotImplementedError for versions
_ZIP_ERRORS = (zipfile.BadZipFile, zlib.error, struct.error, EOFError, NotImplementedError, OSError, OverflowError, ValueError)

# Files that are encrypted packages by design, by their first bytes
_PACKAGES = (b'\x7fPKG', b'SCEUF\0')


class BadFile(Exception):
    """Damaged, or not what it says it is."""


class TooLarge(BadFile):
    """More than the limit for all of a game's programs: the rest isn't looked at any more."""


class Refused(Exception):
    """A file RecompArch doesn't open. The text is meant for the player."""


@dataclass
class Segment:
    type: int
    vaddr: int
    flags: int
    memsize: int
    data: bytes

    @property
    def executable(self):
        return bool(self.flags & 1)


@dataclass
class Program:
    """One program or library, unwrapped."""
    type: int                   # ET_SCE_EXEC: fixed addresses; ET_SCE_RELEXEC: can load anywhere
    entry: int                  # where the module information is: segment << 30 | offset
    segments: list

    @property
    def size(self):
        """Bytes it takes, unpacked and with its zeroed memory"""
        return sum(max(len(s.data), s.memsize if s.type == PT_LOAD else 0) for s in self.segments)


@dataclass
class Package:
    """A game as the player gave it."""
    info: dict                  # param.sfo
    main: Program
    libraries: dict = field(default_factory=dict)       # path in the game, in small letters -> Program
    updated: bool = False       # an update's files were used
    additions: list = field(default_factory=list)       # names of additional content beside it

    @property
    def title_id(self):
        return self.info.get('TITLE_ID', '')


def _cut(data, offset, size, what):
    if offset + size > len(data):
        raise BadFile(f'{what} lies outside the file')
    return data[offset:offset + size]


def _unpack(fmt, data, offset, what):
    return struct.unpack(fmt, _cut(data, offset, struct.calcsize(fmt), what))


def _inflate(packed, size, what):
    try:
        out = zlib.decompressobj().decompress(packed, size)
    except zlib.error as e:
        raise BadFile(f'{what}: {e}') from None
    if len(out) != size:
        raise BadFile(f'{what}: {len(out)} bytes unpacked, {size} expected')
    return out


def read_program(data, room=MAX_FILE):
    """Program from the bytes of a SELF or a plain ELF. room: how much it may take, unpacked."""
    if data.startswith(_PACKAGES):
        raise Refused(LOCKED)
    is_self = data[:4] == SELF_MAGIC
    elf_at = phdr_at = table = 0
    if is_self:
        version, _sdk, kind = _unpack('<IHH', data, 4, 'the SELF header')
        if version != 3 or kind != 1:
            raise BadFile(f'not a Vita SELF (version {version}, kind {kind})')
        elf_at, phdr_at, _shdr, table = _unpack('<4Q', data, 0x40, 'the SELF header')
    (magic, wide, order, _version, _abi, kind, machine, _v, entry, phoff, _shoff, _flags, _ehsize, phsize,
     phnum) = _unpack('<4s4B8xHHIIIIIHHH', data, elf_at, 'the ELF header')
    if magic != ELF_MAGIC:
        raise BadFile('not a Vita program (no ELF inside)')
    if wide != 1 or order != 1 or machine != EM_ARM:
        raise BadFile('not a Vita program (not 32-bit little-endian ARM)')
    if kind not in (ET_SCE_EXEC, ET_SCE_RELEXEC):
        raise BadFile(f'not a Vita program (ELF type {kind:#x})')
    if phsize != 32 or not 0 < phnum <= 64:
        raise BadFile(f'{phnum} segments of {phsize} bytes')
    if not is_self:
        phdr_at = phoff

    where = []
    for n in range(phnum if is_self else 0):        # refuse before unpacking anything
        offset, length, packing, secrecy = _unpack('<4Q', data, table + n * 32, f'segment {n} of the SELF table')
        if secrecy != 2:
            raise Refused(LOCKED)
        if packing not in (1, 2):
            raise BadFile(f'segment {n}: unknown packing {packing}')
        where.append((offset, length, packing == 2))

    segments, total = [], 0
    for n in range(phnum):
        name = f'segment {n}'
        ptype, offset, vaddr, _paddr, filesize, memsize, flags, _align = _unpack('<8I', data, phdr_at + n * 32, name)
        total += max(filesize, memsize if ptype == PT_LOAD else 0)
        if total > room:
            raise TooLarge("its segments are larger than the console's memory")
        if ptype == PT_LOAD and (memsize < filesize or vaddr + memsize > 1 << 32):
            raise BadFile(f'{name} has impossible sizes')
        packed = False
        if is_self:
            offset, length, packed = where[n]
        if not filesize:
            body = b''
        elif packed:
            body = _inflate(_cut(data, offset, length, name), filesize, name)
        else:
            body = _cut(data, offset, filesize, name)
        segments.append(Segment(ptype, vaddr, flags, memsize, body))
    return Program(kind, entry, segments)


def read_sfo(data):
    """param.sfo: a small table of names and values (text or whole numbers)."""
    magic, _version, keys, values, count = _unpack('<4sIIII', data, 0, 'param.sfo')
    if magic != b'\0PSF' or count > 1024:
        raise BadFile('param.sfo is not a parameter file')
    out, room = {}, len(data)
    for n in range(count):
        key, form, size, _room, value = _unpack('<HHIII', data, 20 + n * 16, 'param.sfo')
        name = data[keys + key:keys + key + 64].split(b'\0', 1)[0].decode('ascii', 'replace')
        raw = _cut(data, values + value, size, f'param.sfo: {name}')
        room -= size
        if room < 0:                            # (values that lie on top of each other)
            raise BadFile('param.sfo: its values are larger than the file')
        if form == 0x404:
            out[name] = int.from_bytes(raw[:4], 'little')
        else:
            out[name] = raw.split(b'\0', 1)[0].decode('utf-8', 'replace')
    return out


class _Zip:
    def __init__(self, path):
        try:
            self.zip = zipfile.ZipFile(path)
        except _ZIP_ERRORS as e:
            raise BadFile(f'not a readable VPK: {e}') from None
        self.names = {i.filename.replace('\\', '/').lower(): i for i in self.zip.infolist() if not i.is_dir()}
        self.sorted = sorted(self.names)            # so that a folder's files lie together

    def close(self):
        self.zip.close()

    def _inside(self, top):
        """The names below a folder ('' or 'x/y/')"""
        if not top:
            return self.sorted
        first = bisect.bisect_left(self.sorted, top)
        return self.sorted[first:bisect.bisect_left(self.sorted, top[:-1] + chr(ord('/') + 1), first)]

    def games(self):
        """The folders inside that hold a program ('' for the top), not looking inside one again"""
        found = {}
        for name in sorted((n for n in self.names if n.rpartition('/')[2] == 'eboot.bin'), key=lambda n: n.count('/')):
            top = name[:-len('eboot.bin')]
            if '' not in found and not any(top[:k + 1] in found for k, c in enumerate(top) if c == '/'):
                found[top] = None
        return list(found)

    def under(self, top):
        """{name inside the folder: name for read()}"""
        return {n[len(top):]: n for n in self._inside(top)}

    def written(self, name):
        """The name as it is written, with its capital letters"""
        return self.names[name].filename.replace('\\', '/')

    def additions(self, top):
        return sorted({n[len(top):].split('/')[0] for n in self._inside(top) if '/' in n[len(top):]})

    def read(self, name, limit=MAX_FILE, part=False):
        """The file, which may be no larger than limit; part: its first `limit` bytes"""
        info = self.names[name]
        if info.flag_bits & 1:
            raise Refused(LOCKED)
        if not part and info.file_size > limit:
            raise TooLarge(f'{name} is too large')
        if info.compress_type not in (zipfile.ZIP_STORED, zipfile.ZIP_DEFLATED):
            # The two a VPK can have. The others (LZMA, bzip2) can ask for much memory, and not every Python has them
            raise BadFile(f'{name} is packed in a way RecompArch can\'t read. Unpack it and choose the folder instead')
        try:
            with self.zip.open(info) as fp:
                return fp.read(limit)
        except _ZIP_ERRORS as e:
            raise BadFile(f'{name}: {e}') from None


class _Folder:
    """The same for folders. Names are paths from `path`; '..' reaches the update beside a game."""
    DEPTH = 4                                   # how far down games are looked for

    def __init__(self, path):
        self.path = path

    def close(self):
        pass

    def _full(self, name):
        return os.path.join(self.path, *name.split('/'))

    def _entries(self, name):
        try:
            return sorted(os.scandir(self._full(name)), key=lambda e: e.name)
        except OSError:
            return []

    def games(self, top='', depth=0):
        entries = self._entries(top)
        if any(e.name.lower() == 'eboot.bin' and e.is_file() for e in entries):
            return [top]
        found = []
        for e in entries:
            if depth < self.DEPTH and e.is_dir(follow_symlinks=False):
                found += self.games(f'{top}{e.name}/', depth + 1)
        return found

    def written(self, name):
        return name

    def under(self, top):
        out, start = {}, self._full(top)
        for folder, _dirs, files in os.walk(start):         # doesn't follow links to other folders
            for name in files:
                inside = os.path.relpath(os.path.join(folder, name), start).replace(os.sep, '/')
                out[inside.lower()] = top + inside
        return out

    def additions(self, top):
        return [e.name for e in self._entries(top) if e.is_dir(follow_symlinks=False)]

    def read(self, name, limit=MAX_FILE, part=False):
        full = self._full(name)
        try:
            if not part and os.path.getsize(full) > limit:
                raise TooLarge(f'{name} is too large')
            with open(full, 'rb') as fp:
                return fp.read(limit)
        except OSError as e:
            raise BadFile(f'{name}: {e.strerror}') from None


def _beside(top, kind):
    """'x/app/<ID>/' -> 'x/patch/<ID>/' (or addcont), or None if the game doesn't lie in an `app` folder"""
    parts = top.split('/')
    if len(parts) < 3 or parts[-3].lower() != 'app':
        return None
    return '/'.join(parts[:-3] + [kind] + parts[-2:])


class Game:
    """One game somewhere in what the player chose."""

    def __init__(self, files, top):
        self.files, self.top = files, top
        self.names = files.under(top)
        self.updated, self.additions = False, []
        patch, more = _beside(top, 'patch'), _beside(top, 'addcont')
        if patch:
            newer = files.under(patch)
            self.updated = bool(newer)
            self.names.update(newer)                        # an update's files replace the game's
            self.additions = files.additions(more)
        self.state, self.problem, self.package = None, '', None

    def read(self, name, limit=MAX_FILE, part=False):
        return self.files.read(self.names[name], limit, part)

    def path_of(self, name):
        """The path inside the game as its maker wrote it: programs ask for their files that way, and names here are in small letters"""
        return self.files.written(self.names[name])[-len(name):]

    def programs(self):
        return ['eboot.bin'] + sorted(n for n in self.names if n.endswith(_PROGRAMS))

    def _look(self):
        if _FOREIGN in self.names:
            return INCOMPLETE, 'This copy lacks a file of the game. Another program\'s file stands in its place.'
        sfo = 'sce_sys/param.sfo'
        info, bad_info = {}, None
        if sfo in self.names:
            try:
                info = read_sfo(self.read(sfo, MAX_SFO))
            except BadFile as e:                            # (it may be encrypted: the programs decide)
                bad_info = e
        package = Package(info, None, updated=self.updated, additions=self.additions)
        self.package = package
        damaged = None
        unread = room = MAX_FILE                            # for all programs together: as files, unpacked
        for name in self.programs():
            try:
                data = self.read(name, unread)
                unread -= len(data)
                program = read_program(data, room)
                room -= program.size
            except Refused as e:
                return PROTECTED, str(e)
            except TooLarge as e:
                return DAMAGED, f'{name}: {e}' if name not in str(e) else str(e)
            except BadFile as e:
                damaged = damaged or (DAMAGED, f'{name}: {e}')
                continue
            if name == 'eboot.bin':
                package.main = program
            else:
                package.libraries[name] = program
        if self._data_is_strange():
            return PROTECTED, LOCKED
        if damaged:
            return damaged
        if bad_info:
            return DAMAGED, str(bad_info)
        return READY, ''

    def _data_is_strange(self):
        """Whether most of a few data files don't begin the way their kind does"""
        known = sorted(n for n in self.names if os.path.splitext(n)[1] in _KINDS)
        step = max(1, len(known) // _SAMPLE)
        wrong = seen = 0
        for name in known[::step][:_SAMPLE]:
            start = self.read(name, 8, part=True)
            if start:
                seen += 1
                wrong += not start.startswith(_KINDS[os.path.splitext(name)[1]])
        return seen > 0 and wrong * 2 > seen

    def check(self):
        """Fills in state, problem and, when ready, package. -> self"""
        if self.state is None:
            try:
                self.state, self.problem = self._look()
            except Refused as e:                            # (a zip with a password)
                self.state, self.problem = PROTECTED, str(e)
            except BadFile as e:
                self.state, self.problem = DAMAGED, str(e)
            if self.state != READY:
                self.package = None
        return self


def find_games(path):
    """Every game in a .vpk or .zip, a game's folder, or a folder of several -> [Game], not checked yet.
    A chosen folder `app` or app/<ID> is seen together with the updates that lie beside it."""
    if os.path.isdir(path):
        path = os.path.abspath(path)
        start, up = '', path                    # look from above the folders app, patch and addcont
        for _ in range(2):
            up, name = os.path.split(up)
            start = f'{name}/{start}'
            if name.lower() in ('app', 'patch', 'addcont'):
                files = _Folder(up)
                break
        else:
            files, start = _Folder(path), ''
        tops = files.games(start)
    else:
        try:
            with open(path, 'rb') as fp:
                start = fp.read(8)
        except OSError as e:
            raise BadFile(f'{os.path.basename(path)}: {e.strerror}') from None
        if start.startswith(_PACKAGES):
            raise Refused(LOCKED)
        files = _Zip(path)
        tops = files.games()

    def role(top):
        parts = top.lower().split('/')
        return parts[-3] if len(parts) > 2 else ''
    games = [t for t in tops if role(t) not in ('patch', 'addcont')]
    if not games:
        files.close()
        raise BadFile('only an update: the game itself is missing' if tops else 'no eboot.bin: this is not a Vita program')
    return [Game(files, t) for t in games]


def open_package(path):
    """The Package of a file or folder that holds exactly one game; Refused or BadFile if it can't be used."""
    games = find_games(path)
    try:
        if len(games) > 1:
            raise BadFile(f'{len(games)} games in here; choose one')
        game = games[0].check()
        if game.state == PROTECTED:
            raise Refused(game.problem)
        if game.state != READY:
            raise BadFile(game.problem)
        return game.package
    finally:
        games[0].files.close()
