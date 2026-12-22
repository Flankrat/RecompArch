# SPDX-License-Identifier: GPL-3.0-or-later
"""PlayStation Vita files: open what is already readable, refuse the rest politely.

A Vita program comes wrapped like this:

    VPK        a plain zip: eboot.bin (the program), sce_sys/param.sfo (title, ID), sce_module/ (libraries)
    folder     the same, unpacked
    SELF       eboot.bin, *.suprx: a header, a table of segments, the segments (perhaps zlib-packed)
    ELF        the program itself, 32-bit ARM

A SELF's segment table says for every segment whether it is encrypted. Homebrew isn't. Games as
sold are, and usually the folder around them too. Nothing here can decrypt: those are refused with one
sentence (Refused).

Every size and offset in a file is checked before it is used: a damaged or malicious file ends in
BadFile, never in a crash or in gigabytes of memory.

SELF layout: vita-toolchain's src/self.h (MIT, Copyright 2015 Sergi Granell, Danielle Church), read
as documentation of the format; no code from it is used.
"""
import os
import struct
import zipfile
import zlib
from dataclasses import dataclass, field

MAX_FILE = 512 << 20            # nothing on a Vita comes near this
ENCRYPTED = "This file is encrypted. RecompArch can only open files that aren't."

SELF_MAGIC = b'SCE\0'
ELF_MAGIC = b'\x7fELF'
ET_SCE_EXEC, ET_SCE_RELEXEC = 0xFE00, 0xFE04
EM_ARM = 40
PT_LOAD, PT_SCE_RELA = 1, 0x60000000

# Files that are encrypted packages by design, by their first bytes
_PACKAGES = (b'\x7fPKG', b'SCEUF\0')


class BadFile(Exception):
    """Damaged, or not what it says it is."""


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


@dataclass
class Package:
    """A game as the player gave it."""
    info: dict                  # param.sfo
    main: Program
    libraries: dict = field(default_factory=dict)       # name in sce_module/ -> Program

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


def read_program(data):
    """Program from the bytes of a SELF or a plain ELF."""
    if data.startswith(_PACKAGES):
        raise Refused(ENCRYPTED)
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
            raise Refused(ENCRYPTED)
        if packing not in (1, 2):
            raise BadFile(f'segment {n}: unknown packing {packing}')
        where.append((offset, length, packing == 2))

    segments, total = [], 0
    for n in range(phnum):
        name = f'segment {n}'
        ptype, offset, vaddr, _paddr, filesize, memsize, flags, _align = _unpack('<8I', data, phdr_at + n * 32, name)
        total += max(filesize, memsize if ptype == PT_LOAD else 0)
        if total > MAX_FILE:
            raise BadFile("its segments are larger than the console's memory")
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
    out = {}
    for n in range(count):
        key, form, size, _room, value = _unpack('<HHIII', data, 20 + n * 16, 'param.sfo')
        name = data[keys + key:keys + key + 64].split(b'\0', 1)[0].decode('ascii', 'replace')
        raw = _cut(data, values + value, size, f'param.sfo: {name}')
        if form == 0x404:
            out[name] = int.from_bytes(raw[:4], 'little')
        else:
            out[name] = raw.split(b'\0', 1)[0].decode('utf-8', 'replace')
    return out


class _Zip:
    def __init__(self, path):
        try:
            self.zip = zipfile.ZipFile(path)
        except (zipfile.BadZipFile, OSError) as e:
            raise BadFile(f'not a readable VPK: {e}') from None
        self.names = {i.filename.replace('\\', '/').lower(): i for i in self.zip.infolist() if not i.is_dir()}

    def close(self):
        self.zip.close()

    def read(self, name):
        info = self.names[name]
        if info.flag_bits & 1:
            raise Refused(ENCRYPTED)
        if info.file_size > MAX_FILE:
            raise BadFile(f'{name} is too large')
        try:
            with self.zip.open(info) as fp:
                return fp.read(MAX_FILE)
        except (zipfile.BadZipFile, zlib.error, EOFError, NotImplementedError, OSError) as e:
            raise BadFile(f'{name}: {e}') from None


class _Folder:
    def __init__(self, path):
        self.names = {}
        for top, _dirs, files in os.walk(path):         # doesn't follow links to other folders
            for name in files:
                full = os.path.join(top, name)
                self.names[os.path.relpath(full, path).replace(os.sep, '/').lower()] = full

    def close(self):
        pass

    def read(self, name):
        if os.path.getsize(self.names[name]) > MAX_FILE:
            raise BadFile(f'{name} is too large')
        with open(self.names[name], 'rb') as fp:
            return fp.read()


def open_package(path):
    """Package from a .vpk file or an unpacked folder."""
    if os.path.isdir(path):
        files = _Folder(path)
    else:
        with open(path, 'rb') as fp:
            start = fp.read(8)
        if start.startswith(_PACKAGES):
            raise Refused(ENCRYPTED)
        files = _Zip(path)
    try:
        if any(name.startswith('sce_pfs/') for name in files.names):    # the mark of an encrypted folder
            raise Refused(ENCRYPTED)
        if 'eboot.bin' not in files.names:
            raise BadFile('no eboot.bin: this is not a Vita program')
        sfo = 'sce_sys/param.sfo'
        package = Package(read_sfo(files.read(sfo)) if sfo in files.names else {}, read_program(files.read('eboot.bin')))
        for name in sorted(files.names):
            folder, _, leaf = name.rpartition('/')
            if folder == 'sce_module' and leaf.endswith(('.suprx', '.self')):
                package.libraries[leaf] = read_program(files.read(name))
        return package
    finally:
        files.close()
