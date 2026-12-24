# SPDX-License-Identifier: GPL-3.0-or-later
"""Nintendo DS game files (.nds): the header, both processors' programs, overlays and files.

What a DS game file holds, and what this module makes of it:

* A header: title, game code, where everything else is.
* Two programs, one for each processor (ARM9: the game; ARM7: sound, touch screen, wireless).
  The ARM9 one is often stored packed; `Program.data` is the unpacked code.
* Autoload blocks: parts of a program that its start-up code copies to other memory before the
  game begins, above all into the small fast memories (ITCM, DTCM). The game runs them there, so
  a build has to know them by that address: Program.blocks().
* Overlays: pieces of code the game loads and unloads while it runs, many of them at the same
  address in turns. Each has its own number, file, address and (often) packing.
* A file system: names and numbers of all other files.
* DSi games: two more programs for the DSi's extra memory.

Encrypted game files are recognised and refused; nothing here decrypts.

Written for RecompArch from public descriptions of the format: GBATEK (header, file tables,
overlay table) and AetiasHax/ds-rom 417eefa (MIT; the start-up parameters, the autoload list's
two forms, the packing). No code of theirs is in here.

  python tools/nds_rom.py game.nds                 what is in it
  python tools/nds_rom.py game.nds --files         its files too
  python tools/nds_rom.py game.nds --code <folder> its code, unpacked, with a list (code.json)
"""
import argparse
import json
import os
import struct
import sys
from collections import Counter
from dataclasses import dataclass, field

HEADER_SIZE = 0x200
DSI_HEADER_SIZE = 0x1000
# What plain (not encrypted) code starts with when a game was made with Nintendo's library
PLAIN_MARK = 0xE7FFDEFF
# These two words follow the start-up parameters in a program made with Nintendo's library
PARAMS_MARK = struct.pack('<2I', 0xDEC00621, 0x2106C0DE)
PARAMS_WORDS = 7
SECURE_SIZE = 0x800
MAIN_RAM = 0x02000000
MAIN_RAM_END = 0x03000000
# The packing can't make anything longer than this many times its size (18 bytes from 2, and a
# flag bit): a larger claim is a damaged file, not a reason to reserve gigabytes
MAX_GROWTH = 9
# No path in a game is anywhere near this long; a damaged file can nest its folders without end
MAX_PATH = 1024
# ... nor do all paths together fill megabytes: long names in deep folders would make a small file huge
MAX_PATHS = 16 << 20
# Files have 16-bit numbers, and those from F000 on are folders
MAX_FILES = 0xF000
# No block a program copies at its start (with its zeroed memory) is larger than the DS's main memory
MAX_BLOCK = 16 << 20


class NdsError(Exception):
    """The file is no DS game, is damaged, or can't be used as it is; the text says which."""


def crc16(data, crc=0xFFFF):
    """The CRC-16 the DS header uses (polynomial A001, start FFFF)."""
    for b in data:
        crc ^= b
        for _ in range(8):
            crc = crc >> 1 ^ (0xA001 if crc & 1 else 0)
    return crc


def unpack_backward(data):
    """Unpacks "backward LZ" (programs and overlays are stored so, because it can be unpacked in
    place, from the end to the start). data ends with an 8-byte note: the packed part's length
    (24 bits), the note's own length with padding (8 bits), and how much longer the result is
    than data. Bytes before the packed part are plain."""
    if len(data) < 8:
        raise NdsError('packed code is shorter than its own end note')
    info, extra = struct.unpack_from('<2I', data, len(data) - 8)
    if extra == 0:
        return bytes(data)   # (marked as packed, but stored plain)
    packed, note = info & 0xFFFFFF, info >> 24
    if not 8 <= note <= packed <= len(data) or extra > packed * MAX_GROWTH:
        raise NdsError('the end note of packed code makes no sense (damaged, or not packed)')
    start = len(data) - packed
    out = bytearray(len(data) + extra)
    out[:start] = data[:start]
    src, dst = len(data) - note, len(out)
    while dst > start:
        if src <= start:
            raise NdsError('packed code ends too early')
        src -= 1
        flags = data[src]
        for bit in range(7, -1, -1):
            if dst <= start:
                break
            if not flags >> bit & 1:
                if src <= start:
                    raise NdsError('packed code ends too early')
                src -= 1
                dst -= 1
                out[dst] = data[src]
                continue
            if src - 2 < start:
                raise NdsError('packed code ends too early')
            src -= 2
            pair = data[src + 1] << 8 | data[src]
            length, back = (pair >> 12) + 3, (pair & 0xFFF) + 3
            if dst - length < start or dst - 1 + back >= len(out):
                raise NdsError('packed code copies from or to a place outside the program')
            for _ in range(length):   # byte by byte: a copy may use bytes it has just written
                dst -= 1
                out[dst] = out[dst + back]
    if src != start:
        raise NdsError('packed code is longer than what it unpacks to')
    return bytes(out)


@dataclass
class Block:
    """A run of bytes at the address the game runs or reads it at."""
    address: int
    data: bytes
    bss: int = 0          # zeroed memory right after it
    kind: str = 'main'    # 'main', 'itcm', 'dtcm', 'autoload', 'overlay', 'dsi'
    overlay: int = None   # an overlay's number


@dataclass
class StartParams:
    """What the start-up code of a program made with Nintendo's library is told (addresses)."""
    autoload_list: int
    autoload_list_end: int
    autoload_start: int       # where the blocks lie, one after the other, before they are copied
    bss_start: int
    bss_end: int
    packed_end: int           # 0: the program isn't packed
    library_version: int


@dataclass
class Program:
    """One processor's program."""
    cpu: int                  # 9 or 7
    entry: int                # (None: a DSi program, which has no entry of its own)
    address: int
    stored: bytes             # as in the file
    data: bytes               # unpacked
    params: StartParams = None
    autoload: list = field(default_factory=list)
    dsi: bool = False
    autoload_start: int = None    # where the autoload blocks lie in the file's program (either kind of list)

    @property
    def packed(self):
        return self.params is not None and self.params.packed_end != 0

    def blocks(self):
        """Everything of the program by the address it is used at: the program itself up to its
        autoload blocks, then those blocks where the start-up code puts them."""
        data = self.data
        if self.autoload:
            data = data[:self.autoload_start - self.address]
        return [Block(self.address, data, kind='dsi' if self.dsi else 'main')] + self.autoload


@dataclass
class Overlay:
    """A piece of code loaded while the game runs."""
    cpu: int
    number: int
    address: int
    size: int                 # unpacked, without bss
    bss: int
    init_start: int           # its list of constructors
    init_end: int
    file_id: int
    packed: bool
    stored: bytes

    @property
    def end(self):
        """The address behind it and its zeroed memory."""
        return self.address + self.size + self.bss

    @property
    def data(self):
        data = unpack_backward(self.stored) if self.packed else self.stored
        if len(data) < self.size:
            raise NdsError(f'overlay {self.number} is {len(data)} bytes, its table entry says {self.size}')
        return data[:self.size]

    def block(self):
        return Block(self.address, self.data, self.bss, 'overlay', self.number)


class NdsRom:
    """A DS game file. The header and tables are read and checked at once; code is unpacked when
    asked for (programs(), Overlay.data)."""

    def __init__(self, data):
        self.raw = data
        self.warnings = []
        if len(data) < HEADER_SIZE:
            raise NdsError('too small for a DS game file')
        self.title = data[0:12].split(b'\0')[0].decode('ascii', 'replace').strip()
        self.game_code = data[0x0C:0x10].decode('ascii', 'replace')
        self.maker = data[0x10:0x12].decode('ascii', 'replace')
        self.unit = data[0x12]            # 0: DS, 2: DS with DSi extras, 3: DSi only
        self.version = data[0x1E]
        self.arm9_offset, self.arm9_entry, self.arm9_address, self.arm9_size = self._words(0x20, 4)
        self.arm7_offset, self.arm7_entry, self.arm7_address, self.arm7_size = self._words(0x30, 4)
        self.fnt_offset, self.fnt_size, self.fat_offset, self.fat_size = self._words(0x40, 4)
        self.ovt9_offset, self.ovt9_size, self.ovt7_offset, self.ovt7_size = self._words(0x50, 4)
        self.banner_offset, = self._words(0x68, 1)
        self.header_size, = self._words(0x84, 1)
        self.header_crc_ok = crc16(data[:0x15E]) == struct.unpack_from('<H', data, 0x15E)[0]
        self._check_header()
        self.fat = self._read_fat()
        self.overlays = self._overlays(9, self.ovt9_offset, self.ovt9_size) + \
            self._overlays(7, self.ovt7_offset, self.ovt7_size)
        self._files = None

    @classmethod
    def open(cls, path):
        with open(path, 'rb') as f:
            return cls(f.read())

    # ---- helpers

    def _words(self, offset, count):
        return struct.unpack_from(f'<{count}I', self.raw, offset)

    def _slice(self, offset, size, what):
        if offset + size > len(self.raw):
            raise NdsError(f'{what} lies past the end of the file (at {offset:#x}, {size:#x} bytes; the file has '
                           f'{len(self.raw):#x}): the file is cut off or damaged')
        return self.raw[offset:offset + size]

    def _check_header(self):
        # (the checksum alone doesn't decide: modified and homebrew files may have a wrong one)
        plausible = (self.arm9_offset >= HEADER_SIZE and self.arm7_offset >= HEADER_SIZE and
                     not self.arm9_address & 3 and not self.arm7_address & 3 and
                     self.arm9_address >> 24 == 2 and self.arm7_address >> 24 in (2, 3) and
                     self.arm9_address <= self.arm9_entry < self.arm9_address + self.arm9_size and
                     self.arm7_address <= self.arm7_entry < self.arm7_address + self.arm7_size)
        if not plausible:
            raise NdsError('not a DS game file')
        if not self.header_crc_ok:
            self.warnings.append('the header checksum is wrong (a modified or homebrew file)')

    @property
    def console(self):
        return {0: 'DS', 2: 'DS + DSi', 3: 'DSi'}.get(self.unit, f'unknown ({self.unit})')

    @property
    def secure_area(self):
        """The first 2 KB of a cartridge's ARM9 program: 'none' (homebrew has none), 'plain', or
        'encrypted'.

        Homebrew may put its program at the same place in the file and begin with code at once, so the
        missing mark alone says nothing. Encrypted bytes are spread evenly over all 256 values; code
        never is (zeros, the condition in every ARM instruction's top bits). A small unpacker with
        packed data behind it comes close, so homebrew is asked for its game code first: '####' or
        zeros, which no cartridge game has."""
        size = SECURE_SIZE
        if not 0x4000 <= self.arm9_offset < 0x8000 or self.arm9_size < size:
            return 'none'
        data = self._slice(self.arm9_offset, size, 'the ARM9 program')
        if struct.unpack_from('<2I', data) in ((PLAIN_MARK, PLAIN_MARK), (0, 0)):
            return 'plain'
        if self.raw[0x0C:0x10] in (b'####', bytes(4)):
            return 'none'
        # How often two bytes of it are equal. Even spread: one pair in 256, at most 6 per cent more in
        # 80,000 tries with this many bytes; code: several times that.
        pairs = sum(n * (n - 1) for n in Counter(data).values())
        return 'encrypted' if pairs * 256 < 1.2 * size * (size - 1) else 'none'

    # ---- files

    def _read_fat(self):
        table = self._slice(self.fat_offset, self.fat_size, 'the file table')
        if self.fat_size // 8 > MAX_FILES:
            raise NdsError('the file table is damaged: it has more files than there are numbers')
        out = []
        for i in range(self.fat_size // 8):
            start, end = struct.unpack_from('<2I', table, i * 8)
            if end < start:
                raise NdsError(f'file {i} ends before it starts: the file table is damaged')
            out.append((start, end))
        return out

    def file(self, file_id):
        """A file's bytes by its number."""
        if not 0 <= file_id < len(self.fat):
            raise NdsError(f'there is no file number {file_id} (the game has {len(self.fat)})')
        start, end = self.fat[file_id]
        return self._slice(start, end - start, f'file {file_id}')

    @property
    def files(self):
        """{'folder/name': file number} of every named file (overlays have no name)."""
        if self._files is None:
            self._files = self._read_names()
        return self._files

    def _read_names(self):
        if not self.fnt_size:
            return {}
        fnt = self._slice(self.fnt_offset, self.fnt_size, 'the file name table')
        damaged = NdsError('the file name table is damaged')
        if len(fnt) < 8:
            raise damaged
        folders = struct.unpack_from('<H', fnt, 6)[0]   # (the root's "parent" is the folder count)
        if folders * 8 > len(fnt):
            raise damaged
        # Folders that share one list of names would make a small file name millions. In a sound table
        # every name has bytes of its own, so all of them together can't take more than the table has.
        room, paths = len(fnt), MAX_PATHS
        out, seen, todo = {}, set(), [(0, '')]
        while todo:
            number, path = todo.pop()
            if number >= folders or number in seen:
                raise damaged   # (a folder that doesn't exist, or one inside itself)
            seen.add(number)
            pos, file_id = struct.unpack_from('<IH', fnt, number * 8)
            while True:
                if pos >= len(fnt):
                    raise damaged
                kind, pos = fnt[pos], pos + 1
                if kind == 0:
                    break
                length = kind & 0x7F
                end = pos + length + (2 if kind & 0x80 else 0)
                room -= end - pos + 1
                paths -= len(path) + length
                if end > len(fnt) or room < 0 or paths < 0 or len(path) + length > MAX_PATH:
                    raise damaged
                name = fnt[pos:pos + length].decode('shift_jis', 'replace')
                if name in ('', '.', '..') or any(c in name for c in '/\\:'):
                    # (never a path outside the folder the files are written to)
                    raise NdsError(f'a file in it has a name that can\'t be used: {name!r}')
                if kind & 0x80:
                    todo.append((struct.unpack_from('<H', fnt, pos + length)[0] & 0xFFF, path + name + '/'))
                else:
                    out[path + name] = file_id
                    file_id += 1
                pos = end
        return dict(sorted(out.items(), key=lambda kv: kv[1]))

    # ---- code

    def _overlays(self, cpu, offset, size):
        table = self._slice(offset, size, f'the ARM{cpu} overlay table') if size else b''
        # Entries that share one file would make a small game file fill the memory. In a sound file every
        # overlay has bytes of its own, so all of them together can't take more than the file has.
        out, room = [], len(self.raw)
        for i in range(size // 32):
            number, address, length, bss, init, init_end, file_id, flags = struct.unpack_from('<8I', table, i * 32)
            stored = self.file(file_id)
            packed = bool(flags >> 24 & 1)
            if packed and 0 < flags & 0xFFFFFF <= len(stored):
                stored = stored[:flags & 0xFFFFFF]
            room -= len(stored)
            if room < 0:
                raise NdsError(f'the ARM{cpu} overlay table is damaged: its overlays take more room than the file has')
            out.append(Overlay(cpu, number, address, length, bss, init, init_end, file_id, packed, stored))
        return out

    def programs(self):
        """[ARM9, ARM7] and, for a DSi game, its extra programs."""
        if self.secure_area == 'encrypted':
            raise NdsError('this game file looks encrypted and can\'t be used')
        return [self._program(9, self.arm9_entry, self.arm9_address, self.arm9_offset, self.arm9_size),
                self._program(7, self.arm7_entry, self.arm7_address, self.arm7_offset, self.arm7_size)] + \
            self._dsi_programs()

    def _dsi_programs(self):
        if not self.unit & 2 or self.header_size < DSI_HEADER_SIZE or len(self.raw) < DSI_HEADER_SIZE:
            return []
        if self.raw[0x1C] & 2:
            note = 'its DSi programs are encrypted and were left out'
            if note not in self.warnings:
                self.warnings.append(note)
            return []
        out = []
        for cpu, at in ((9, 0x1C0), (7, 0x1D0)):
            offset, _, address, size = self._words(at, 4)
            if size:
                data = self._slice(offset, size, f'the DSi ARM{cpu} program')
                out.append(Program(cpu, None, address, data, data, dsi=True))
        return out

    def _program(self, cpu, entry, address, offset, size):
        stored = self._slice(offset, size, f'the ARM{cpu} program')
        params = self._start_params(stored, address)
        data = stored
        if params and params.packed_end:
            end = params.packed_end - address
            if not 8 <= end <= len(stored):
                raise NdsError(f'the ARM{cpu} program says it is packed up to {params.packed_end:08x}, outside itself')
            data = unpack_backward(stored[:end])
        program = Program(cpu, entry, address, stored, data, params)
        if params:
            program.autoload = self._autoload(program)
            program.autoload_start = params.autoload_start
        else:
            self._load_list(program)
        return program

    @staticmethod
    def _kind(cpu, address):
        """What kind of autoload block lives at an address"""
        if cpu == 9 and not MAIN_RAM <= address < MAIN_RAM_END:
            # (the ARM9 sees nothing but its ITCM below main memory; the DTCM's place is
            # the game's choice, usually above it)
            return 'itcm' if address < MAIN_RAM else 'dtcm'
        return 'autoload'

    @staticmethod
    def _load_list(program):
        """Homebrew made with today's devkitPro (devkitARM's DS start-up code) has a list of its own, read
        from the examples it builds (not from its sources). The program's entry is a jump over a small
        header: a mark ("MOD9" or "MOD7"), a word whose low half is 1, then where the blocks to be copied
        lie, where the list starts and where it ends (then the same three for the DSi's extra memory,
        which a DS never loads). Each entry has three words: where the block goes, where its bytes end
        there, where its zeroed memory ends. The blocks' bytes lie one after the other in the program,
        from the first address to the list itself. On the ARM9 a first stub also copies the start-up
        code to its place: three words (from, to, end) in the program's first part, whose bytes end
        where the listed blocks begin. All of this must add up; if it doesn't, nothing is taken
        (the code then simply stays where the file has it, as before)."""
        d, base = program.data, program.address
        at = (program.entry or 0) - base        # (the ARM9's starts behind the 2 KB of its secure area)
        if not 0 <= at <= len(d) - 0x18 or at & 3 or d[at + 3] != 0xEA or d[at + 4:at + 7] != b'MOD' or d[at + 7:at + 8] != b'%d' % program.cpu:
            return
        version, start, lo, hi = struct.unpack_from('<4I', d, at + 8)
        if version & 0xFFFF != 1 or not base + at + 0x18 <= start <= lo <= hi <= base + len(d) or (hi - lo) % 12 or (start | lo | hi) & 3:
            return
        words = struct.unpack_from(f'<{(hi - lo) // 4}I', d, lo - base)
        entries = [words[i:i + 3] for i in range(0, len(words), 3)]
        if any(not e[0] <= e[1] <= e[2] < e[0] + MAX_BLOCK for e in entries) or sum(e[1] - e[0] for e in entries) != lo - start:
            return
        out, pos, first = [], start - base, start
        stub = struct.unpack_from(f'<{(start - base - at) // 4}I', d, at)
        for k in range(len(stub) - 2):          # (the start-up code, copied by the stub)
            source, to, end = stub[k:k + 3]
            if to < end and base + 0x10 <= source and source + (end - to) == start and not base <= to < base + len(d):
                out.append(Block(to, d[source - base:start - base], 0, NdsRom._kind(program.cpu, to)))
                first = source
                break
        for e in entries:
            if e[2] > e[0]:
                out.append(Block(e[0], d[pos:pos + e[1] - e[0]], e[2] - e[1], NdsRom._kind(program.cpu, e[0])))
            pos += e[1] - e[0]
        program.autoload, program.autoload_start = out, first

    @staticmethod
    def _start_params(data, address):
        """The start-up parameters, found by the mark right behind them; None for a program made
        without Nintendo's library. (They lie in the part that is never packed.)"""
        at = data.find(PARAMS_MARK)
        while at >= 0:
            if at >= PARAMS_WORDS * 4 and not at & 3:
                p = StartParams(*struct.unpack_from(f'<{PARAMS_WORDS}I', data, at - PARAMS_WORDS * 4))
                if address <= p.autoload_start <= p.autoload_list <= p.autoload_list_end and \
                        not (p.autoload_start | p.autoload_list | p.autoload_list_end) & 3:
                    return p
            at = data.find(PARAMS_MARK, at + 1)
        return None

    @staticmethod
    def _autoload(program):
        """The blocks the start-up code copies elsewhere. Their list has 3 words per block
        (address, size, zeroed memory after it), or 4 in later libraries (address, size,
        constructors, zeroed memory): the form whose sizes add up to the space the blocks take is
        the right one."""
        p, base = program.params, program.address
        lo, hi, start = p.autoload_list - base, p.autoload_list_end - base, p.autoload_start - base
        if lo == hi:
            return []
        if hi > len(program.data):
            raise NdsError(f'the ARM{program.cpu} program\'s autoload list lies outside it')
        words = struct.unpack_from(f'<{(hi - lo) // 4}I', program.data, lo)
        for step in (3, 4):
            entries = [words[i:i + step] for i in range(0, len(words), step)]
            if len(words) % step or sum(e[1] for e in entries) != lo - start:
                continue
            out, pos = [], start
            for e in entries:
                out.append(Block(e[0], program.data[pos:pos + e[1]], e[-1], NdsRom._kind(program.cpu, e[0])))
                pos += e[1]
            return out
        raise NdsError(f'the ARM{program.cpu} program\'s autoload list doesn\'t fit the blocks it describes')

    # ---- the title the DS menu shows

    @property
    def banner_titles(self):
        """The game's names as the DS menu shows them, by language."""
        at = self.banner_offset
        if not at or at + 0x840 > len(self.raw):
            return {}
        version = self.raw[at]
        names = ['Japanese', 'English', 'French', 'German', 'Italian', 'Spanish'] + \
            (['Chinese'] if version >= 2 else []) + (['Korean'] if version >= 3 else [])
        out = {}
        for i, name in enumerate(names):
            raw = self.raw[at + 0x240 + i * 0x100:at + 0x340 + i * 0x100]
            text = raw.decode('utf-16-le', 'replace').split('\0')[0].strip()
            if text:
                out[name] = text
        return out


def shared_places(overlays):
    """Which overlays can't be in memory together: {(cpu, number): [numbers that overlap it]}.
    Code at such an address can only be named together with its overlay."""
    return {(a.cpu, a.number): [b.number for b in overlays if b is not a and a.cpu == b.cpu and
                                a.address < b.end and b.address < a.end] for a in overlays}


def count_sharing(overlays):
    """How many of one processor's overlays share their place with another. (By address, each against
    the one that reaches furthest so far: a damaged table can have thousands.)"""
    sharing, furthest = set(), None
    for i, o in sorted(enumerate(overlays), key=lambda e: e[1].address):
        if o.end == o.address:
            continue   # (empty: in nobody's way)
        if furthest is not None and o.address < overlays[furthest].end:
            sharing |= {i, furthest}
        if furthest is None or o.end > overlays[furthest].end:
            furthest = i
    return len(sharing)


def describe(rom, with_files=False):
    lines = [f'{rom.title} [{rom.game_code}{rom.maker}] version {rom.version}, for {rom.console}']
    titles = rom.banner_titles
    if titles:
        lines.append('  ' + ' / '.join((titles.get('English') or next(iter(titles.values()))).split('\n')))
    for p in rom.programs():
        lines.append(f'  ARM{p.cpu}{" (DSi)" if p.dsi else ""}: {len(p.stored)} bytes at {p.address:08x}' +
                     (f', entry {p.entry:08x}' if p.entry is not None else '') +
                     (f', packed: {len(p.data)} unpacked' if p.packed else ''))
        for b in p.autoload:
            lines.append(f'    copied to {b.address:08x} ({b.kind}): {len(b.data)} bytes, then {b.bss} zeroed')
    for cpu in (9, 7):
        ovl = [o for o in rom.overlays if o.cpu == cpu]
        if ovl:
            lines.append(f'  ARM{cpu} overlays: {len(ovl)}, {sum(o.packed for o in ovl)} packed, '
                         f'{sum(o.size for o in ovl)} bytes unpacked, {count_sharing(ovl)} share their place with others')
    lines.append(f'  files: {len(rom.fat)}, {len(rom.files)} with names')
    if with_files:
        lines += [f'    {i:5} {rom.fat[i][1] - rom.fat[i][0] if i < len(rom.fat) else -1:10} {n}'
                  for n, i in rom.files.items()]
    return lines + ['  note: ' + w for w in rom.warnings]


def write_code(rom, folder):
    """Writes every piece of code as a file named after processor and address, and code.json
    listing them (address, size, zeroed memory after it, kind, overlay, entry). Pieces for the same
    address get a file each (..._2.bin, ..._3.bin), in the order the start-up code copies them."""
    pieces = [(p.cpu, p.entry, b) for p in rom.programs() for b in p.blocks()] + \
        [(o.cpu, None, o.block()) for o in rom.overlays]
    os.makedirs(folder, exist_ok=True)
    listing, taken = [], Counter()
    for cpu, entry, b in pieces:
        number = f'{b.overlay:04d}_' if b.overlay is not None else ''
        name = f'arm{cpu}_{b.kind}_{number}{b.address:08x}'
        taken[name] += 1
        name += f'_{taken[name]}.bin' if taken[name] > 1 else '.bin'
        with open(os.path.join(folder, name), 'wb') as f:
            f.write(b.data)
        listing.append({'file': name, 'cpu': cpu, 'address': f'{b.address:08x}', 'size': len(b.data), 'bss': b.bss,
                        'kind': b.kind, 'overlay': b.overlay,
                        'entry': f'{entry:08x}' if entry is not None and b.kind == 'main' else None})
    with open(os.path.join(folder, 'code.json'), 'w', encoding='utf-8', newline='\n') as f:
        json.dump({'title': rom.title, 'game_code': rom.game_code, 'version': rom.version, 'pieces': listing}, f, indent=1)
        f.write('\n')
    return listing


def main():
    ap = argparse.ArgumentParser(description='What a Nintendo DS game file (.nds) holds.')
    ap.add_argument('rom')
    ap.add_argument('--files', action='store_true', help='list its files')
    ap.add_argument('--code', metavar='FOLDER', help='write its unpacked code there')
    args = ap.parse_args()
    if hasattr(sys.stdout, 'reconfigure'):      # (a Western Windows console can't show a Japanese title)
        sys.stdout.reconfigure(errors='backslashreplace')
    try:
        rom = NdsRom.open(args.rom)
        print('\n'.join(describe(rom, args.files)))
        if args.code:
            print(f'{len(write_code(rom, args.code))} pieces of code written to {args.code}')
    except (NdsError, OSError) as e:
        print(f'{args.rom}: {e}', file=sys.stderr)
        return 1
    return 0


if __name__ == '__main__':
    sys.exit(main())
