# SPDX-License-Identifier: GPL-3.0-or-later
"""A Vita program, loaded: its name, what it offers to others, what it asks of the system.

A Vita program never talks to hardware. It asks libraries for everything, each function named by a
32-bit number. For each imported function the program has a small stub it calls; the loader decides
where that leads. So the import list is the whole list of things RecompArch must provide natively
for this program, and the exports are certain starting points for finding its code.

    module = Module(program, base=0x81000000)
    module.name, module.exports, module.imports, module.start
    module.import_at(address)           the import a stub stands for, or None
    module.entries()                    certain code addresses; bit 0 set = Thumb code

    python tools/vita/module.py GAME.vpk          what a file needs

Structures: vita-toolchain's src/sce-elf-defs.h (MIT, Copyright 2015 Sergi Granell, Danielle
Church), read as documentation of the format; no code from it is used.
"""
import argparse
import os
import struct
import sys
from collections import namedtuple

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import relocations                                                                       # noqa: E402
from container import ET_SCE_RELEXEC, PT_LOAD, PT_SCE_RELA, BadFile, Refused, open_package, read_program  # noqa: E402

Import = namedtuple('Import', 'library library_nid nid stub')            # stub: its address
Export = namedtuple('Export', 'library library_nid nid address')
DEFAULT_BASE = 0x81000000
START = 0x935CD196              # the number of the program's own start function
_MOST = 0x10000                 # functions in all tables together; real programs have a few thousand at most


class Module:
    """See the top of this file. BadFile if the program is damaged."""

    def __init__(self, program, base=None):
        parts = [s for s in program.segments if s.type == PT_LOAD]
        if not parts:
            raise BadFile('nothing to load')
        self.program = program
        self.images = [bytearray(s.data) + bytearray(s.memsize - len(s.data)) for s in parts]
        self.bases = [s.vaddr for s in parts]
        self.executable = [s.executable for s in parts]
        self.relocations = ()
        self.movable = program.type == ET_SCE_RELEXEC
        if base is not None and not self.movable:
            raise ValueError('this program has fixed addresses')
        if self.movable:
            self._relocate(parts, DEFAULT_BASE if base is None else base)
        self._read_info()

    def _relocate(self, parts, base):
        start = min(s.vaddr for s in parts)
        self.bases = [base + s.vaddr - start for s in parts]
        if any(at + s.memsize > 1 << 32 for at, s in zip(self.bases, parts)):
            raise BadFile('does not fit at that address')
        try:
            self.relocations = relocations.Relocations(sum(len(p.data) for p in parts))
            for s in self.program.segments:
                if s.type == PT_SCE_RELA:
                    relocations.read(s.data, [(p.vaddr, p.data, p.memsize) for p in parts], self.relocations)
            relocations.apply(self.relocations, self.images, self.bases)
        except relocations.BadRelocation as e:
            raise BadFile(str(e)) from None

    # ---- reading loaded memory
    def read(self, address, size):
        for image, base in zip(self.images, self.bases):
            if base <= address and address + size <= base + len(image):
                return bytes(image[address - base:address - base + size])
        raise BadFile(f'address {address:#010x} is outside the program')

    def _words(self, address, count):
        return struct.unpack(f'<{count}I', self.read(address, count * 4)) if count else ()

    def _text(self, address):
        out = b''
        while address and len(out) < 256:
            c = self.read(address + len(out), 1)
            if c == b'\0':
                break
            out += c
        return out.decode('ascii', 'replace')

    def _read_info(self):
        segment, offset = self.program.entry >> 30, self.program.entry & 0x3FFFFFFF
        if segment >= len(self.bases):
            raise BadFile('its module information is missing')
        home = self.bases[segment]
        (_attributes, _version, name, _type, _gp, exports, exports_end, imports, imports_end, self.nid, _tls, _tls_file,
         _tls_mem, start, _stop) = struct.unpack('<HH27sB11I', self.read(home + offset, 76))
        self.name = name.split(b'\0', 1)[0].decode('ascii', 'replace')
        self.exports, self.imports, self.variables = [], [], 0
        self.start = home + start if start else None
        # Every function takes 8 bytes of the file, a number and an address. Damaged tables can all
        # name the same bytes, so what counts is their sum.
        self._room = min(_MOST, sum(len(s.data) for s in self.program.segments if s.type == PT_LOAD) // 8)
        for at in self._tables(home + exports, home + exports_end, (0x20,)):
            _size, _version, _flags, functions, variables, _tls, lib, text, nids, places = struct.unpack('<4H6I', self.read(at, 32))
            library = self._text(text)
            pairs = self._pairs(nids, places, functions)
            self.exports += [Export(library, lib, nid, place) for nid, place in pairs]
            if not library:             # the program's own entry points
                self.start = dict(pairs).get(START, self.start)
        for at in self._tables(home + imports, home + imports_end, (0x24, 0x34)):
            size, _version, _flags, functions, variables, _tls = struct.unpack('<6H', self.read(at, 12))
            if size == 0x34:            # two forms are in use; the long one has two unused words
                _none, lib, text, _none2, nids, stubs = self._words(at + 12, 6)
            else:
                lib, text, nids, stubs = self._words(at + 12, 4)
            library = self._text(text)
            self.imports += [Import(library, lib, nid, stub) for nid, stub in self._pairs(nids, stubs, functions)]
            self.variables += variables
        self._stubs = {i.stub & ~1: i for i in self.imports}

    def _pairs(self, nids, places, count):
        """[(a function's number, its address)]"""
        self._room -= count
        if self._room < 0:
            raise BadFile('its import and export tables name more functions than the program has room for')
        return list(zip(self._words(nids, count), self._words(places, count)))

    def _tables(self, at, end, sizes):
        count = 0
        while at < end:
            size, = struct.unpack('<H', self.read(at, 2))
            count += 1
            if size not in sizes or at + size > end or count > 1024:
                raise BadFile('a damaged import or export table')
            yield at
            at += size

    # ---- for the recompiler
    def import_at(self, address):
        return self._stubs.get(address & ~1)

    def is_code(self, address):
        return any(x and base <= address & ~1 < base + len(image)
                   for image, base, x in zip(self.images, self.bases, self.executable))

    def entries(self):
        """Certain code addresses: the start, the exported functions and the relocated pointers to Thumb code."""
        found = {e.address for e in self.exports}
        if self.start:
            found.add(self.start)
        for r in self.relocations:
            if r.kind in (relocations.ABS32, relocations.TARGET1) and r.to_segment < len(self.bases):
                target = self.bases[r.to_segment] + r.to_offset
                # An odd address inside code may be a Thumb function or an odd byte of text kept beside
                # the code. Only a pointer whose target decodes should be believed; the code finder
                # checks that. An even one may be ARM code or data: left out.
                if target & 1 and target not in found and self.is_code(target):
                    found.add(target)
        return sorted(a for a in found if self.is_code(a) and not self.import_at(a))


def describe(module, title):
    libraries = {}
    for i in module.imports:
        libraries.setdefault(i.library or f'{i.library_nid:#010x}', []).append(i.nid)
    lines = [f'{title}: {module.name}, {"loads anywhere" if module.movable else "fixed addresses"}, '
             f'{len(module.exports)} exports, {len(module.imports)} imports, {len(module.entries())} known entries']
    return lines + [f'  needs {name}: {len(nids)}' for name, nids in sorted(libraries.items())]


def main(argv=None):
    ap = argparse.ArgumentParser(description='Say what a PlayStation Vita program needs (VPK, unpacked folder, SELF or ELF).')
    ap.add_argument('file')
    args = ap.parse_args(argv)
    try:
        data = b''
        if os.path.isfile(args.file):
            with open(args.file, 'rb') as fp:
                if fp.read(4) in (b'SCE\0', b'\x7fELF'):
                    fp.seek(0)
                    data = fp.read()
        if data:
            print('\n'.join(describe(Module(read_program(data)), os.path.basename(args.file))))
            return 0
        package = open_package(args.file)
        print(f'{package.info.get("TITLE", "?")} [{package.title_id}]')
        for name, program in {'eboot.bin': package.main, **package.libraries}.items():
            print('\n'.join(describe(Module(program), name)))
    except (BadFile, Refused, OSError) as e:
        print(e, file=sys.stderr)
        return 1
    return 0


if __name__ == '__main__':
    sys.exit(main())
