#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Reads Wii U programs (.rpx) and their code libraries (.rpl), and links them as the console does.

  python tools/rpx.py <game.rpx | folder with the .rpx and its .rpl files> [--json <report.json>]
  python tools/rpx.py --help

WHAT THESE FILES ARE
A Wii U game's code is one .rpx (the program) and any number of .rpl files (libraries of its own).
Both are the same thing: a 32-bit big-endian PowerPC ELF file whose sections are mostly
zlib-compressed, plus four kinds of section only the Wii U has:
  imports    one per library and kind (functions or data) the module uses; the first 8 bytes are a
             count and a signature, then the library's name. The names wanted from it are symbols
             of the symbol table that point into that section.
  exports    what the module offers others: a count, a signature, then (address, name) pairs
  CRCs       a CRC-32 of every section's uncompressed contents
  file info  sizes of the code and data areas, the small-data bases, whether it is the program
Nothing is encrypted at this level: files as a player's already decrypted dump has them.

HOW THEY ARE LINKED HERE, AHEAD OF TIME
On the console the system's loader picks each module's address and fills in every address in its
code and data ("relocations"). In RecompArch the runtime IS the system, so it can promise every
module of a game the same address every time, and the build can link the whole game once:
  code       from 0x02000000 on, one module after the other, the program first
  data       from 0x10000000 on
  system functions   calls to the console's own libraries (coreinit, gx2, ...) go to a small stub
             each, from 0x00E00000 on, which the runtime answers
  system data        one slot per data item imported from a system library, from 0x01000000 on
A branch reaches 32 MiB each way. One that has to go farther is made an absolute branch to a
short jump placed below 0x02000000, where every absolute branch reaches (Linked.far_jumps says
where each goes, so the recompiler can call the target itself).

One thing can't be promised: the data of a library the game loads WHILE RUNNING. Its memory comes
from the game's own allocator (the game registers one with the system), so it moves from run to
run. Such modules (Linked.modules[n].floating) are linked at a stand-in data address, and every
instruction that carries a piece of a data address is listed in Linked.dyn; the recompiled code
reads that piece from memory instead, as tools/rel_modules.py does for GameCube modules.

The file layout and the order of the steps follow Cemu (cemu-project/Cemu, MPL-2.0, commit
cf79c586: src/Cafe/OS/RPL/rpl.cpp and rpl_structs.h), the reference for the Wii U here; this
reader is written new. Code addresses are the ones Cemu gives the program and the libraries it
starts with, so an address in one can be looked up in the other.
"""
import argparse
import json
import os
import struct
import sys
import zlib
from collections import namedtuple

# section types
SHT_NULL, SHT_PROGBITS, SHT_SYMTAB, SHT_STRTAB, SHT_RELA, SHT_NOBITS = 0, 1, 2, 3, 4, 8
SHT_RPL_EXPORTS, SHT_RPL_IMPORTS, SHT_RPL_CRCS, SHT_RPL_FILEINFO = 0x80000001, 0x80000002, 0x80000003, 0x80000004
# section flags
SHF_WRITE, SHF_ALLOC, SHF_EXECINSTR, SHF_TLS, SHF_COMPRESSED = 1, 2, 4, 0x04000000, 0x08000000
# symbol kinds
STT_FUNC, STT_TLS = 2, 6
FILE_INFO_MAGIC = 0xCAFE0402
FILE_INFO_IS_PROGRAM = 2

# relocation types (the PowerPC ELF numbers)
R_NONE, R_ADDR32, R_ADDR16_LO, R_ADDR16_HI, R_ADDR16_HA, R_REL24, R_REL14 = 0, 1, 4, 5, 6, 10, 11
R_DTPMOD32, R_DTPREL32, R_EMB_SDA21 = 68, 78, 109
R_REL16_HA, R_REL16_HI, R_REL16_LO = 251, 252, 253
IMMEDIATE_TYPES = (R_ADDR16_LO, R_ADDR16_HI, R_ADDR16_HA)

# where things go (the areas are Cemu's: src/Cafe/HW/MMU/MMU.h, cf79c586)
STUB_BASE, STUB_END = 0x00E00000, 0x01000000
SYSTEM_DATA_BASE, SYSTEM_DATA_END = 0x01000000, 0x01800000
SYSTEM_DATA_SLOT = 0x800     # room for the largest item expected (coreinit's table of open files)
CODE_BASE, CODE_END = 0x02000000, 0x0E000000
DATA_BASE, DATA_END = 0x10000000, 0x50000000
PAGE = 0x1000
MAX_SIZE = 1 << 29           # a game whose sections come to more than this together is a broken file

# A stub is one word no PowerPC program holds (primary opcode 1 isn't an instruction) with the
# import's number in it, then a return: what an interpreter meets when it runs into one.
STUB_OPCODE = 1 << 26
BLR = 0x4E800020

# The console's own libraries, which the runtime provides (the names are facts about the system;
# Cemu keeps the same list, rpl.cpp RPLLoader_IsKnownCafeOSModule). A game's own file wins.
SYSTEM_LIBRARIES = frozenset("""
avm camera coreinit dc dmae drmapp erreula gx2 h264 lzma920 mic nfc nio_prof nlibcurl nlibnss nlibnss2
nn_ac nn_acp nn_act nn_aoc nn_boss nn_ccr nn_cmpt nn_dlp nn_ec nn_fp nn_hai nn_hpad nn_idbe nn_ndm nn_nets2
nn_nfp nn_nim nn_olv nn_pdm nn_save nn_sl nn_spm nn_temp nn_uds nn_vctl nsysccr nsyshid nsyskbd nsysnet
nsysuhs nsysuvd ntag padscore proc_ui snd_core snd_user sndcore2 snduser2 swkbd sysapp tcl tve uac uac_rpl
usb_mic uvc uvd vpad vpadbase zlib125""".split())


class RpxError(ValueError):
    """The file isn't a Wii U program, or it can't be linked; the message says why."""


def align_up(value, alignment):
    return (value + alignment - 1) & -alignment


def c_string(data, offset):
    """The zero-terminated name at offset (latin-1: a name is bytes to the linker)."""
    if not 0 <= offset < len(data):
        raise RpxError(f'a name lies outside its table (offset {offset:#x} of {len(data):#x})')
    end = data.find(b'\0', offset)
    return bytes(data[offset:end if end >= 0 else len(data)]).decode('latin-1')


def module_name(path):
    """How a module is called in import lists: the file name, lower case, without .rpl / .rpx."""
    name = os.path.basename(path.replace('\\', '/')).lower()
    return name[:-4] if name.endswith(('.rpl', '.rpx')) else name


class ModuleSection:
    """One section of a file, unpacked."""
    __slots__ = ('index', 'name', 'type', 'flags', 'addr', 'size', 'link', 'info', 'data')

    @property
    def loaded(self):
        return bool(self.flags & SHF_ALLOC) and self.size > 0

    @property
    def is_code(self):
        return (self.loaded and bool(self.flags & SHF_EXECINSTR)
                and self.type not in (SHT_RPL_EXPORTS, SHT_RPL_IMPORTS))

    @property
    def is_data(self):
        return (self.loaded and self.flags & (SHF_EXECINSTR | SHF_WRITE) == SHF_WRITE
                and self.type not in (SHT_RPL_EXPORTS, SHT_RPL_IMPORTS))

    def holds(self, addr):
        return self.loaded and self.addr <= addr < self.addr + self.size


Symbol = namedtuple('Symbol', 'name value size kind section')
Relocation = namedtuple('Relocation', 'offset type symbol addend')
ImportLibrary = namedtuple('ImportLibrary', 'section library is_data')
FileInfo = namedtuple('FileInfo', 'code_size data_size loader_size code_offset sda_base sda2_base flags')


class Module:
    """A parsed .rpx or .rpl: its sections (unpacked), symbols, relocations and import list."""

    def __init__(self, data, name):
        self.name, self.problems = module_name(name), []
        self.size = 0              # of all its sections, unpacked, and the names read from them
        self._raw = memoryview(bytes(data))
        self._read_header()
        self._read_sections()
        self._check_overlaps()
        self._read_file_info()
        self._check_crcs()
        self._read_symbols()
        self._read_relocations()
        self.imports = [ImportLibrary(s.index, module_name(c_string(s.data, 8)), not s.flags & SHF_EXECINSTR)
                        for s in self.sections if s.type == SHT_RPL_IMPORTS and s.size > 8]

    @classmethod
    def load(cls, path):
        with open(path, 'rb') as f:
            return cls(f.read(), path)

    @property
    def is_program(self):
        return bool(self.file_info.flags & FILE_INFO_IS_PROGRAM)

    def _bytes(self, offset, size, what):
        if offset + size > len(self._raw):
            raise RpxError(f'{self.name}: {what} goes past the end of the file')
        return self._raw[offset:offset + size]

    def _read_header(self):
        if bytes(self._raw[:4]) != b'\x7fELF':
            raise RpxError(f'{self.name}: not a Wii U program (no ELF header; is the dump still encrypted?)')
        header = self._bytes(0, 0x34, 'the header')
        elf_class, endian, version, abi = struct.unpack_from('>3BH', header, 4)
        machine = struct.unpack_from('>H', header, 0x12)[0]
        if (elf_class, endian, machine) != (1, 2, 20) or version > 1 or abi != 0xCAFE:
            raise RpxError(f'{self.name}: an ELF file, but not one of the Wii U')
        self.entry, _, self._table_offset = struct.unpack_from('>3I', header, 0x18)
        entry_size, self._section_count, self._name_section = struct.unpack_from('>3H', header, 0x2E)
        if entry_size != 0x28 or self._section_count < 2:
            raise RpxError(f'{self.name}: unusual section table')

    def _read_sections(self):
        table = self._bytes(self._table_offset, 0x28 * self._section_count, 'the section table')
        self.sections, name_offsets = [], []
        for index in range(self._section_count):
            name, kind, flags, addr, offset, size, link_to, info = struct.unpack_from('>8I', table, 0x28 * index)
            section = ModuleSection()
            section.index, section.type, section.flags, section.addr = index, kind, flags, addr
            section.link, section.info, section.name = link_to, info, ''
            if kind == SHT_NOBITS:
                self._count_size(index, size)
            section.data = b'' if kind in (SHT_NULL, SHT_NOBITS) or not size else self._unpack(index, flags, offset, size)
            section.size = size if kind == SHT_NOBITS else len(section.data)
            if section.addr + section.size > 1 << 32:
                raise RpxError(f'{self.name}: section {index} is impossibly large')
            self.sections.append(section)
            name_offsets.append(name)
        if self._name_section < self._section_count and self.sections[self._name_section].data:
            names = self.sections[self._name_section].data
            for section, offset in zip(self.sections, name_offsets):
                section.name = self.read_name(section.index, names, offset)

    def read_name(self, index, names, offset):
        """The name at offset, for section index. It counts as memory: any number of entries can point at one long name."""
        name = c_string(names, offset)
        self._count_size(index, len(name))
        return name

    def _count_size(self, index, size):
        """Refuses a file before memory is made for it: a few hundred bytes can ask for gigabytes."""
        self.size += size
        if self.size > MAX_SIZE:
            raise RpxError(f'{self.name}: section {index} makes the file impossibly large')

    def _check_overlaps(self):
        loaded = sorted((s for s in self.sections if s.loaded and s.size), key=lambda s: s.addr)
        for before, after in zip(loaded, loaded[1:]):
            if before.addr + before.size > after.addr:
                raise RpxError(f'{self.name}: sections {before.index} and {after.index} lie on top of each other')

    def _unpack(self, index, flags, offset, size):
        raw = self._bytes(offset, size, f'section {index}')
        if not flags & SHF_COMPRESSED:
            self._count_size(index, size)
            return bytes(raw)
        if size < 4:
            raise RpxError(f'{self.name}: section {index} is cut short')
        full_size = struct.unpack_from('>I', raw)[0]
        self._count_size(index, full_size)
        unpacker = zlib.decompressobj()
        try:
            data = unpacker.decompress(raw[4:], full_size + 1)   # (one more: a longer stream shows)
        except zlib.error as error:
            raise RpxError(f'{self.name}: section {index} does not unpack ({error})') from None
        if len(data) != full_size:
            raise RpxError(f'{self.name}: section {index} unpacks to another size than it says')
        return data

    def _read_file_info(self):
        last = self.sections[-1]
        if last.type != SHT_RPL_FILEINFO or len(last.data) < 0x5A:
            raise RpxError(f'{self.name}: the last section is not the file information')
        words = struct.unpack_from('>20I', last.data)
        if words[0] != FILE_INFO_MAGIC:
            raise RpxError(f'{self.name}: unknown file information')
        self.file_info = FileInfo(code_size=words[1], data_size=words[3], loader_size=words[5],
                                  code_offset=words[8], sda_base=words[9], sda2_base=words[10], flags=words[13])

    def _check_crcs(self):
        """A wrong checksum is only noted, as Cemu does: modified files often keep the old ones."""
        table = next((s for s in self.sections if s.type == SHT_RPL_CRCS), None)
        if table is None:
            self.problems.append('no checksums in the file')
            return
        stored = struct.unpack(f'>{len(table.data) // 4}I', table.data[:len(table.data) & ~3])
        for section, crc in zip(self.sections, stored):
            if section.data and section is not table and zlib.crc32(section.data) != crc:
                self.problems.append(f'section {section.index} {section.name} differs from its checksum')

    def _read_symbols(self):
        self.symbols = {}   # {symbol table's section index: [Symbol]}
        for table in self.sections:
            if table.type != SHT_SYMTAB:
                continue
            if table.link >= len(self.sections):
                raise RpxError(f'{self.name}: a symbol table without names')
            names = self.sections[table.link].data
            self.symbols[table.index] = [
                Symbol(self.read_name(table.index, names, name) if name else '', value, size, info & 15, section)
                for name, value, size, info, _, section in struct.iter_unpack('>3I2BH', table.data[:len(table.data) & ~15])]

    def _read_relocations(self):
        self.relocations = []   # [(section they apply to, its symbols, [Relocation])]
        for table in self.sections:
            if table.type != SHT_RELA or not table.data:
                continue
            if table.info >= len(self.sections) or table.link not in self.symbols:
                raise RpxError(f'{self.name}: relocations {table.index} for a section or symbols that are not there')
            entries = [Relocation(offset, info & 0xFF, info >> 8, addend)
                       for offset, info, addend in struct.iter_unpack('>3I', table.data[:len(table.data) // 12 * 12])]
            self.relocations.append((self.sections[table.info], self.symbols[table.link], entries))


# a function of a system library the game calls: its number, names and stub address
ImportedFunction = namedtuple('ImportedFunction', 'number library name address')
ImportedData = namedtuple('ImportedData', 'library name address')


class PlacedModule:
    """A module at its addresses. code, data, tables: (first address, end) of each area (tables:
    read-only sections, imports and exports)."""

    def __init__(self, module, floating):
        self.module, self.name, self.floating = module, module.name, floating
        self.addresses = {}       # section index -> where it is
        self.images = {}          # section index -> its bytes, relocated
        self.code = self.data = self.tables = (0, 0)
        self.functions, self.data_items = {}, {}   # exported: name -> address
        self.entry = 0
        self.tls_index = 0

    def place(self, sections, base):
        """Puts sections at base, keeping their distances; returns the area's (start, end)."""
        if not sections:
            return base, base
        first = min(s.addr for s in sections)
        for s in sections:
            self.addresses[s.index] = base + s.addr - first
            self.images[s.index] = bytearray(s.data) if s.data else bytearray(s.size)
        return base, base + max(s.addr + s.size for s in sections) - first

    def address_of(self, value):
        """Where an address of the file is now, or None when no loaded section holds it."""
        for s in self.module.sections:
            if s.index in self.addresses and s.holds(value):
                return self.addresses[s.index] + value - s.addr
        return None


class Linked:
    """A whole game linked: link(modules) makes it (see the module docstring)."""

    def __init__(self, modules, floating=(), place_code=None):
        """modules: Module objects, the program first, then its libraries in loading order.
        floating: names of those loaded while the game runs (their data moves).
        place_code: {name: code address}, to put a module somewhere else (tests, comparisons)."""
        if not modules or not modules[0].is_program:
            raise RpxError('the first module has to be the program (.rpx)')
        names = [m.name for m in modules]
        if len(set(names)) != len(names):
            raise RpxError('two modules have the same name')
        if sum(m.size for m in modules) > MAX_SIZE:
            raise RpxError('the game is impossibly large')
        self.modules = [PlacedModule(m, m.name in floating) for m in modules]
        self.by_name = {p.name: p for p in self.modules}
        self.imported_functions, self.imported_data = {}, {}   # (library, name) -> Imported...
        self.far_jumps = {}        # address of a short jump -> where it goes
        self._far_jump_for = {}
        self.low_code = bytearray()   # what is at STUB_BASE: the stubs and the short jumps
        self.dyn = {}              # instruction address -> 'imm' (recomp.FuncGen's linker_filled)
        self.code_pointers = set()    # code addresses that sit in data (callbacks, tables, cases)
        self.code_references = set()  # code addresses an instruction pair makes (function pointers)
        self.missing = []          # (module, library, name): imported from a game library without it
        self.problems = [f'{m.name}: {p}' for m in modules for p in m.problems]
        self.sda_base = self.sda2_base = 0
        self._place(place_code or {})
        for tls_index, placed in enumerate(self.modules, 1):
            placed.tls_index = tls_index
        self._find_small_data()
        for placed in self.modules:
            self._relocate(placed, imports=False)
        for placed in self.modules:
            self._read_exports(placed)
        for placed in self.modules:
            self._relocate(placed, imports=True)
            entry = placed.address_of(placed.module.entry)
            if entry is None:
                raise RpxError(f'{placed.name}: its entry point is in no section')
            placed.entry = entry

    # -- addresses --

    def _place(self, place_code):
        code_next, data_next = CODE_BASE, DATA_BASE
        for placed in self.modules:
            module = placed.module
            code = [s for s in module.sections if s.is_code]
            data = [s for s in module.sections if s.is_data]
            tables = [s for s in module.sections if s.loaded and not s.is_code and not s.is_data]
            base = place_code.get(placed.name, code_next)
            # (the file asks for room before its code, where the console's loader puts jumps)
            placed.code = placed.place(code, base + module.file_info.code_offset)
            placed.data = placed.place(data, data_next)
            placed.tables = placed.place(tables, align_up(placed.data[1], PAGE))
            data_next = align_up(placed.tables[1], PAGE)
            if placed.name not in place_code:
                # (one more page after each module, as Cemu's RPLLoader_LoadSections leaves)
                code_next = align_up(placed.code[1], PAGE) + PAGE
            if max(code_next, placed.code[1]) > CODE_END or data_next > DATA_END:
                raise RpxError(f'{placed.name}: the game does not fit into the console\'s memory areas')

    def _find_small_data(self):
        """r13's and r2's bases: 0x8000 past the start of a data section of the program. (Both
        0x8000 means the program has none: Cemu's rpl.cpp, for Wii U Party.)"""
        program = self.modules[0]
        info = program.module.file_info
        if (info.sda_base, info.sda2_base) == (0x8000, 0x8000):
            return

        def moved(base):
            if base < 0x8000:
                return 0
            start = program.address_of(base - 0x8000)
            if start is None:      # (an empty area: right after a section's end, as Cemu allows)
                before = program.address_of(base - 0x8000 - 1)
                start = before + 1 if before is not None else None
            if start is None:
                self.problems.append(f'{program.name}: its small-data base {base:08X} is in no section')
                return 0
            return start + 0x8000
        self.sda_base, self.sda2_base = moved(info.sda_base), moved(info.sda2_base)

    def _add_low_code(self, words):
        address = STUB_BASE + len(self.low_code)
        if address + 4 * len(words) > STUB_END:
            raise RpxError('too many system functions and far jumps')
        self.low_code += struct.pack(f'>{len(words)}I', *words)
        return address

    def _function_stub(self, library, name):
        found = self.imported_functions.get((library, name))
        if found is None:
            number = len(self.imported_functions)
            address = self._add_low_code((STUB_OPCODE | number, BLR))
            found = self.imported_functions[library, name] = ImportedFunction(number, library, name, address)
        return found.address

    def _data_slot(self, library, name):
        found = self.imported_data.get((library, name))
        if found is None:
            address = SYSTEM_DATA_BASE + SYSTEM_DATA_SLOT * len(self.imported_data)
            if address >= SYSTEM_DATA_END:
                raise RpxError('too many system data items')
            found = self.imported_data[library, name] = ImportedData(library, name, address)
        return found.address

    def _far_jump(self, target):
        """A short jump to target below 0x02000000: lis r11 / addi r11 / mtctr r11 / bctr."""
        address = self._far_jump_for.get(target)
        if address is None:
            high, low = ((target + 0x8000) >> 16) & 0xFFFF, target & 0xFFFF
            address = self._far_jump_for[target] = self._add_low_code(
                (0x3D600000 | high, 0x396B0000 | low, 0x7D6903A6, 0x4E800420))
            self.far_jumps[address] = target
        return address

    # -- symbols and relocations --

    def _import(self, placed, library, symbol):
        """The address of what `symbol` names in `library`; None when nothing has it."""
        exporter = self.by_name.get(library.library)
        if exporter is not None:
            table = exporter.data_items if library.is_data else exporter.functions
            address = table.get(symbol.name)
            if address is None:
                self.missing.append((placed.name, library.library, symbol.name))
            return address
        make = self._data_slot if library.is_data else self._function_stub
        return make(library.library, symbol.name)

    def _symbol_address(self, placed, library, symbol):
        """Where a symbol is after placing; None: nowhere (its section isn't loaded, or no
        library has it)."""
        sections = placed.module.sections
        if library is not None:
            # (a symbol of the import section itself has no name)
            return self._import(placed, library, symbol) if symbol.name else None
        if symbol.kind == STT_TLS or not 0 < symbol.section < len(sections):
            return symbol.value      # an offset, or an absolute number
        if symbol.section in placed.addresses:
            return placed.addresses[symbol.section] + symbol.value - sections[symbol.section].addr
        self.problems.append(f'{placed.name}: {symbol.name or "a symbol"} is in a section that is not loaded')
        return None

    def _relocate(self, placed, imports):
        """Fills in the addresses of a module: those of its own (imports False), or those that
        come from another module or the system."""
        module = placed.module
        libraries = {library.section: library for library in module.imports}
        resolved = {}
        for section, symbols, entries in module.relocations:
            image = placed.images.get(section.index)
            if image is None:
                continue   # debugging information: not loaded
            for entry in entries:
                if entry.type == R_NONE:
                    continue
                if entry.symbol >= len(symbols):
                    raise RpxError(f'{module.name}: a relocation names symbol {entry.symbol}, which is not there')
                symbol = symbols[entry.symbol]
                library = libraries.get(symbol.section)
                if (library is not None) != imports:
                    continue
                key = (id(symbols), entry.symbol)
                if key not in resolved:
                    resolved[key] = self._symbol_address(placed, library, symbol)
                self._apply(placed, section, image, entry, ((resolved[key] or 0) + entry.addend) & 0xFFFFFFFF,
                            self._moves(placed, library, symbol))

    def _apply(self, placed, section, image, entry, target, moves):
        """One relocation: target written the way its type says. moves: it is an address of data that
        is somewhere else in every run."""
        at, kind = entry.offset - section.addr, entry.type
        here = placed.addresses[section.index] + at
        halfword = kind in IMMEDIATE_TYPES or kind in (R_REL16_HA, R_REL16_HI, R_REL16_LO)
        if not 0 <= at <= len(image) - (2 if halfword else 4):
            raise RpxError(f'{placed.name}: a relocation lies outside {section.name}')
        if halfword:
            # HA: the high half, one more when the low half counts as negative
            value = target - here if kind in (R_REL16_HA, R_REL16_HI, R_REL16_LO) else target
            if kind in (R_ADDR16_HA, R_REL16_HA):
                value += 0x8000
            if kind not in (R_ADDR16_LO, R_REL16_LO):
                value >>= 16
            struct.pack_into('>H', image, at, value & 0xFFFF)
            if kind == R_ADDR16_LO and self._is_code(target):
                self.code_references.add(target)
        elif kind == R_ADDR32:
            struct.pack_into('>I', image, at, target)
            if self._is_code(target):
                self.code_pointers.add(target)
        elif kind in (R_REL24, R_REL14):
            self._apply_branch(placed, image, at, here, kind, target)
        elif kind == R_DTPMOD32:
            struct.pack_into('>I', image, at, placed.tls_index)
        elif kind == R_DTPREL32:
            struct.pack_into('>I', image, at, target)
        elif kind == R_EMB_SDA21:
            word = struct.unpack_from('>I', image, at)[0]
            register = (word >> 16) & 31
            if register not in (2, 13):
                raise RpxError(f'{placed.name}: small-data access through r{register} at {here:08X}')
            base = self.sda2_base if register == 2 else self.sda_base
            distance = ((target - base + 0x80000000) & 0xFFFFFFFF) - 0x80000000
            if not -0x8000 <= distance < 0x8000:
                self.problems.append(f'{placed.name}: small data at {target:08X} is out of reach of {here:08X}')
            struct.pack_into('>I', image, at, word & 0xFFFF0000 | distance & 0xFFFF)
        else:
            raise RpxError(f'{placed.name}: unknown relocation type {kind} at {here:08X}')

        if section.is_code and kind not in (R_REL24, R_REL14) and moves:
            if kind in IMMEDIATE_TYPES:
                self.dyn[here & ~3] = 'imm'
            else:
                self.problems.append(f'{placed.name}: {here:08X} holds an address of data that moves, '
                                     f'in a form the recompiled code cannot read again (type {kind})')

    def _apply_branch(self, placed, image, at, here, kind, target):
        word = struct.unpack_from('>I', image, at)[0]
        reach, mask = (1 << 25, 0x03FFFFFC) if kind == R_REL24 else (1 << 15, 0xFFFC)
        distance = target - here
        if target & 3:
            raise RpxError(f'{placed.name}: a branch at {here:08X} goes to {target:08X}, not an instruction')
        if -reach <= distance < reach:
            word = word & ~mask | distance & mask
        elif kind == R_REL24:
            # Too far. An absolute branch reaches everything below 0x02000000: the system
            # functions' stubs directly, anything else through a short jump there.
            if target >= 0x02000000:
                target = self._far_jump(target)
            word = word & ~mask | target & mask | 2
        else:
            raise RpxError(f'{placed.name}: a conditional branch at {here:08X} cannot reach {target:08X}')
        struct.pack_into('>I', image, at, word)

    def _is_code(self, address):
        return any(p.code[0] <= address < p.code[1] for p in self.modules)

    def _moves(self, placed, library, symbol):
        """Whether a symbol is data of a module whose data moves from run to run. (Asked of the symbol,
        not of the address: the end of an array, or a point before it, lies outside the data.)"""
        if library is not None:
            exporter = self.by_name.get(library.library)
            return exporter is not None and exporter.floating and library.is_data
        sections = placed.module.sections
        return (placed.floating and symbol.kind != STT_TLS and 0 < symbol.section < len(sections)
                and symbol.section in placed.addresses and not sections[symbol.section].is_code)

    def _read_exports(self, placed):
        for section in placed.module.sections:
            if section.type != SHT_RPL_EXPORTS or section.index not in placed.images:
                continue
            table = placed.images[section.index]
            count = struct.unpack_from('>I', table)[0] if len(table) >= 8 else 0
            if 8 + 8 * count > len(table):
                raise RpxError(f'{placed.name}: its export table is cut short')
            wanted = placed.functions if section.flags & SHF_EXECINSTR else placed.data_items
            # the addresses were filled in like any other; an entry without a relocation still
            # holds the file's own address
            relocated = {entry.offset - section.addr for target, _, entries in placed.module.relocations
                         if target is section for entry in entries}
            for offset in range(8, 8 + 8 * count, 8):
                address, name = struct.unpack_from('>2I', table, offset)
                if offset not in relocated:
                    address = placed.address_of(address)
                wanted[placed.module.read_name(section.index, table, name)] = address

    # -- the result --

    def segments(self):
        """[(address, bytes, what)] of everything to put into memory, by address."""
        out = [(STUB_BASE, bytes(self.low_code), 'system function stubs')] if self.low_code else []
        for placed in self.modules:
            out += [(address, bytes(placed.images[index]), f'{placed.name} {placed.module.sections[index].name}')
                    for index, address in placed.addresses.items()]
        return sorted(out)

    def report(self):
        """What a person (or the build) wants to know, as plain data for JSON."""
        libraries = sorted({f.library for f in self.imported_functions.values()})
        return {
            'modules': [{'name': p.name, 'code': list(p.code), 'data': list(p.data), 'entry': p.entry,
                         'loaded_while_running': p.floating, 'exported_functions': len(p.functions),
                         'exported_data': len(p.data_items)} for p in self.modules],
            'system_functions': {library: sorted(f.name for f in self.imported_functions.values()
                                                 if f.library == library) for library in libraries},
            'system_data': sorted(f'{d.library}.{d.name}' for d in self.imported_data.values()),
            'missing': [list(m) for m in self.missing],
            'problems': self.problems,
        }


def link(modules, floating=(), place_code=None):
    """Links a game's modules (the program first); see Linked."""
    return Linked(modules, floating, place_code)


def load_order(program, libraries):
    """(modules in loading order, names loaded only while running): the program, the libraries it
    needs at its start (each one's own needs after it, in the order they are named, as the
    console's loader goes through them), then the game's other libraries, by name: nothing in the
    program names those, so the game must load them itself (OSDynLoad_Acquire)."""
    by_name = {library.name: library for library in libraries}
    order, seen = [program], {program.name}
    for module in order:                 # (grows while it is walked)
        for wanted in module.imports:
            if wanted.library in by_name and wanted.library not in seen:
                seen.add(wanted.library)
                order.append(by_name[wanted.library])
    late = [by_name[name] for name in sorted(by_name) if name not in seen]
    return order + late, frozenset(library.name for library in late)


def link_folder(path):
    """Links the game whose .rpx is at path, or in the folder at path, with the .rpl files next to it."""
    if os.path.isdir(path):
        programs = sorted(f for f in os.listdir(path) if f.lower().endswith('.rpx'))
        if len(programs) != 1:
            raise RpxError(f'{path}: {"no" if not programs else "more than one"} .rpx file')
        path = os.path.join(path, programs[0])
    folder = os.path.dirname(os.path.abspath(path))
    libraries = [Module.load(os.path.join(folder, f)) for f in sorted(os.listdir(folder)) if f.lower().endswith('.rpl')]
    return link(*load_order(Module.load(path), libraries))


def main(arguments=None):
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument('path', help='the .rpx file, or the folder it is in')
    parser.add_argument('--json', help='also write everything found to this file')
    options = parser.parse_args(arguments)
    try:
        linked = link_folder(options.path)
    except (RpxError, OSError) as error:
        sys.exit(f'rpx: {error}')
    report = linked.report()
    if options.json:
        with open(options.json, 'w', encoding='utf-8', newline='\n') as f:
            json.dump(report, f, indent=1)
    for m in report['modules']:
        print(f"{m['name']}: code {m['code'][0]:08X}-{m['code'][1]:08X}, data {m['data'][0]:08X}-{m['data'][1]:08X}, "
              f"starts at {m['entry']:08X}" + (', loaded while running' if m['loaded_while_running'] else ''))
    for library, functions in report['system_functions'].items():
        known = '' if library in SYSTEM_LIBRARIES else '  (NOT a library of the console: a file is missing)'
        print(f'{library}: {len(functions)} functions{known}')
    print(f"system data: {', '.join(report['system_data']) or 'none'}")
    for module, library, name in report['missing']:
        print(f'missing: {module} wants {name} from {library}')
    for problem in report['problems']:
        print(f'problem: {problem}')


if __name__ == '__main__':
    main()
