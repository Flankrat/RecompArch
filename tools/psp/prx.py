# Copyright (c) 2012- PPSSPP Project.
# SPDX-License-Identifier: GPL-2.0-or-later
# Modified for RecompArch (2026-12; used here under GPL-3.0-or-later): how a PSP program is placed in memory and
# relocated follows PPSSPP's Core/ELF/ElfReader.cpp (LoadInto, LoadRelocations, LoadRelocations2) and
# how its library tables are read follows Core/HLE/sceKernelModule.cpp (commit
# 161d8cfd7f0f7b5327a786b1db1f9cd28ab36866). Changed: Python for build time; the program goes into a byte
# array instead of the emulated memory; every relocated place is written down for the recompiler.
"""Reads a PSP program or module (PRX, or a plain ELF) for the recompiler.

  python tools/psp/prx.py FILE [--base 0x08804000] [--imports]     prints what is in it

A PSP game is one main program (EBOOT.BIN) and often a few modules it loads while playing. Each is an
ELF file with Sony's additions:
  - most can be loaded at any address: a list of RELOCATIONS says which instructions and data words
    hold an address and have to be changed. Two list formats exist (the older table, and a packed
    one: PT_PSPREL2). load() applies them and also remembers them (Module.relocs), so that the
    generated code can be written as "base + offset" and one build fits every address.
  - a module info block names the module and points to its IMPORTS (system functions by library name
    and a 32-bit number, each with a two-instruction stub the system fills in) and EXPORTS.

Only files that are already plain are read. On a normal game disc the program is encrypted; then
ProgramError says so and that is all: there are no keys and no decryption here.

Everything in the file is untrusted: every offset and size is checked before it is used.
"""
import argparse
import struct
import sys

ET_EXEC = 2
ET_PRX = 0xFFA0
EM_MIPS = 8
PT_LOAD = 1
PT_PSPREL1 = 0x700000A0
PT_PSPREL2 = 0x700000A1
SHT_PSPREL = 0x700000A0
SHF_ALLOC = 2
SHF_EXECINSTR = 4
PF_X = 1

R_NONE, R_16, R_32, R_26, R_HI16, R_LO16, R_GPREL16 = 0, 1, 2, 4, 5, 6, 7
DEFAULT_BASE = 0x08804000        # where the system puts a game's main program
MAX_IMAGE = 64 * 1024 * 1024     # the PSP has 32 or 64 MB
# export numbers of a module's own entry points (not functions for others)
SPECIAL_EXPORTS = {0xD632ACDB: 'module_start', 0xCEE8593C: 'module_stop', 0x2F064FA6: 'module_reboot_before',
                   0xADF12745: 'module_reboot_phase', 0xD3744BE0: 'module_bootstart', 0xF01D73A7: 'module_info',
                   0x0F7C276C: 'module_start_thread_parameter', 0xCF0CC697: 'module_stop_thread_parameter',
                   0x11B97506: 'module_sdk_version'}


class ProgramError(Exception):
    """The file can't be used; the text is for the player."""


class EncryptedProgram(ProgramError):
    """The file is an encrypted PSP program."""


class Reloc:
    """One place that holds an address. kind: '32' a data word, '26' a jump, 'hi' / 'lo' the halves of an
    address in two instructions, '16' a half on its own. The address is segment `segment`'s start +
    addend (for 'lo' and '16' only its low 16 bits are known here)."""
    __slots__ = ('kind', 'segment', 'addend')

    def __init__(self, kind, segment, addend):
        self.kind, self.segment, self.addend = kind, segment, addend & 0xFFFFFFFF

    def __eq__(self, other):
        return (self.kind, self.segment, self.addend) == (other.kind, other.segment, other.addend)

    def __repr__(self):
        return f'Reloc({self.kind!r}, {self.segment}, 0x{self.addend:X})'


class Segment:
    """A loaded piece: where it is, how much of it came from the file, and whether it holds code."""
    __slots__ = ('index', 'address', 'file_size', 'size', 'flags')

    def __init__(self, index, address, file_size, size, flags):
        self.index, self.address, self.file_size, self.size, self.flags = index, address, file_size, size, flags


class Import:
    __slots__ = ('library', 'number', 'stub')

    def __init__(self, library, number, stub):
        self.library, self.number, self.stub = library, number, stub


class Export:
    __slots__ = ('library', 'number', 'address', 'is_variable')

    def __init__(self, library, number, address, is_variable):
        self.library, self.number, self.address, self.is_variable = library, number, address, is_variable


class Module:
    """A program placed in memory. image[0] is address `start`."""

    def __init__(self):
        self.name = ''
        self.info = 0               # where its module info block is
        self.kernel = False
        self.relocatable = False
        self.start = 0
        self.image = bytearray()
        self.entry = None           # address of the first instruction, None when the file has none
        self.gp = 0
        self.segments = {}          # program header number -> Segment
        self.relocs = {}            # address -> Reloc
        self.code = []              # [(address, size)] of the parts marked as code
        self.imports = []
        self.variable_imports = []  # [(library, number, address of the place, relocation type)]
        self.exports = []
        self.problems = []          # what was skipped, in words
        self.budget = 0             # bytes of tables that may still be read (_spend)

    def contains(self, address, size=1):
        return self.start <= address and address + size <= self.start + len(self.image)

    def u32(self, address):
        return struct.unpack_from('<I', self.image, address - self.start)[0]

    def put32(self, address, value):
        struct.pack_into('<I', self.image, address - self.start, value & 0xFFFFFFFF)

    def text(self, address, limit=64):
        """A zero-terminated name in memory, or None."""
        if not self.contains(address):
            return None
        at = address - self.start
        end = self.image.find(b'\0', at, at + limit)
        return self.image[at:end].decode('ascii', 'replace') if end >= 0 else None

    def problem(self, text):
        if len(self.problems) < 50:
            self.problems.append(text)


def plain_elf(data):
    """The ELF inside a program file, or ProgramError in words the hub can show."""
    if data[:4] == b'~SCE' and len(data) >= 8:      # a small wrapper with version details in front
        size = struct.unpack_from('<I', data, 4)[0]
        if 8 <= size < len(data):
            data = data[size:]
    if data[:4] == b'~PSP':
        # Homebrew tools use this header around programs that aren't encrypted at all
        if data[0x150:0x154] == b'\x7fELF':
            return data[0x150:]
        raise EncryptedProgram('This PSP program is encrypted. RecompArch can only use games whose program is not encrypted.')
    if data[:4] == b'\x7fELF':
        return data
    if data[:4] == b'\0PBP':
        raise ProgramError('This is a PBP package; its program has to be taken out first (tools/psp/pbp.py).')
    if not data.strip(b'\0'):
        raise ProgramError('This program file is empty (only zeros).')
    raise ProgramError('This is not a PSP program.')


class _Elf:
    """The headers, with every table checked against the file's size."""

    def __init__(self, data):
        if len(data) < 52:
            raise ProgramError('The program file is cut off.')
        if data[4] not in (0, 1) or data[5] != 1:
            raise ProgramError('This is an ELF file, but not a PSP one (32 bit, little endian).')
        self.data = data
        (self.type, self.machine, _version, self.entry, phoff, shoff, self.flags, _ehsize, phsize, phnum,
         shsize, shnum, self.names) = struct.unpack_from('<HHIIIIIHHHHHH', data, 16)
        if self.machine != EM_MIPS:
            raise ProgramError('This is an ELF file for another processor, not for a PSP.')
        if phnum and phsize < 32 or shnum and shsize < 40:
            raise ProgramError('The program file is damaged (bad table sizes).')
        if phoff + phsize * phnum > len(data) or shoff + shsize * shnum > len(data):
            raise ProgramError('The program file is cut off.')
        # type, offset, vaddr, paddr, filesz, memsz, flags, align
        self.segments = [struct.unpack_from('<8I', data, phoff + phsize * i) for i in range(phnum)]
        # name, type, flags, addr, offset, size, link, info, addralign, entsize
        self.sections = [struct.unpack_from('<10I', data, shoff + shsize * i) for i in range(shnum)]

    def section_name(self, i):
        if not 0 < self.names < len(self.sections):
            return ''
        at = self.sections[self.names][4] + self.sections[i][0]
        end = self.data.find(b'\0', at, at + 256) if at < len(self.data) else -1
        return self.data[at:end].decode('ascii', 'replace') if end >= 0 else ''

    def module_info_offset(self):
        """Where the module info block is in the file, or None."""
        for i, s in enumerate(self.sections):
            if self.section_name(i) == '.rodata.sceModuleInfo' and s[4] + 52 <= len(self.data):
                return s[4]
        if self.segments and (self.segments[0][3] & 0x7FFFFFFF) + 52 <= len(self.data):
            return self.segments[0][3] & 0x7FFFFFFF
        return None


def load(data, base=DEFAULT_BASE):
    """The program placed in memory: a relocatable one from `base` on, another where it belongs."""
    elf = _Elf(plain_elf(bytes(data)))
    loadable = [(i, p) for i, p in enumerate(elf.segments) if p[0] == PT_LOAD]
    if not loadable:
        raise ProgramError('The program file has nothing to load.')
    m = Module()
    m.budget = len(elf.data)
    m.relocatable = elf.type != ET_EXEC
    low = min(p[2] for _, p in loadable)
    high = max(p[2] + p[5] for _, p in loadable)
    if high - low > MAX_IMAGE or sum(p[5] for _, p in loadable) > MAX_IMAGE:       # (parts may lie over each other)
        raise ProgramError('The program file is damaged (larger than the PSP\'s memory).')
    shift = base if m.relocatable else 0
    m.start = low + shift
    if m.start + (high - low) > 0xFFFFFFFF:
        raise ProgramError('The program file is damaged (it ends past the last address).')
    m.image = bytearray(high - low)
    for i, (_type, offset, vaddr, _paddr, filesz, memsz, flags, _align) in loadable:
        m.segments[i] = Segment(i, vaddr + shift, filesz, memsz, flags)
        if filesz > memsz or offset + filesz > len(elf.data):
            m.problem(f'segment {i} runs past the end of the file; left empty')
            m.segments[i].file_size = 0
            continue
        at = vaddr - low
        m.image[at:at + memsz] = elf.data[offset:offset + filesz] + bytes(memsz - filesz)
    if elf.entry != 0xFFFFFFFF:
        m.entry = (elf.entry + shift) & 0xFFFFFFFF
    if m.relocatable:
        _relocate(m, elf)
    _find_code(m, elf, shift)
    _read_module_info(m, elf)
    return m


# ---------------------------------------------------------------------------------- relocations

def _relocate(m, elf):
    budget = [len(elf.data)]     # a damaged file can name the same table again and again

    def spend(size):
        budget[0] -= size
        if budget[0] < 0:
            m.problem('more relocations than the file can hold; the rest is ignored')
            return False
        return True

    for i, s in enumerate(elf.sections):
        if s[1] != SHT_PSPREL:
            continue
        target, offset, size = s[7], s[4], s[5]
        if target >= len(elf.sections):
            m.problem(f'relocation table {i} belongs to no section')
        elif elf.sections[target][2] & SHF_ALLOC:      # (tables for debug details that aren't loaded: skipped)
            _table(m, elf.data, offset, size, spend)
    if not elf.sections:
        for i, p in enumerate(elf.segments):
            if p[0] == PT_PSPREL1:
                _table(m, elf.data, p[1], p[4], spend)
            elif p[0] == PT_PSPREL2:
                _packed(m, elf.data, i, p[1], p[4], spend)


def _table(m, data, offset, size, spend):
    """The older list: (place, type | place's segment << 8 | address's segment << 16) pairs."""
    count = size // 8
    if offset + 8 * count > len(data):
        m.problem('a relocation table runs past the end of the file')
        return
    if not count or not spend(8 * count):
        return
    entries = []
    for i in range(count):
        place, info = struct.unpack_from('<II', data, offset + 8 * i)
        kind = info & 0xF
        segment = m.segments.get((info >> 8) & 0xFF)
        address = place + segment.address if segment else None
        inside = segment is not None and m.contains(address, 4)
        usable = kind != R_NONE and inside and (kind == R_32 or address & 3 == 0)
        if kind != R_NONE and not usable:
            m.problem(f'relocation {i} (type {kind}) names a place outside the program')
        entries.append((kind, address if inside else None, (info >> 16) & 0xFF, usable))
    # every value is taken before the first one is changed
    before = [m.u32(e[1]) if e[3] else 0 for e in entries]
    # A 'hi' half needs its 'lo' half to be worked out (the low half is signed, so it can carry): the
    # next LO16 in the list, or a plain 16-bit one, which some games have instead. (One at a crooked
    # address counts too, with a low half of 0: so PPSSPP does it, and it only happens in broken files.)
    following, partner = None, [None] * count
    for i in reversed(range(count)):
        partner[i] = following
        if entries[i][0] in (R_LO16, R_16) and entries[i][1] is not None:
            following = i
    for i, (kind, address, to, usable) in enumerate(entries):
        if not usable:
            continue
        op = before[i]
        target = m.segments.get(to)
        move = target.address if target else 0
        if kind == R_32:
            record, value = ('32', op), op + move
        elif kind == R_26:
            record = ('26', (op & 0x03FFFFFF) << 2)
            value = op & 0xFC000000 | (op + (move >> 2)) & 0x03FFFFFF
        elif kind == R_HI16:
            if partner[i] is None:
                m.problem(f'relocation {i}: the high half of an address without a low half; left alone')
                m.put32(address, op)
                m.relocs.pop(address, None)
                continue
            full = ((op & 0xFFFF) << 16) + _signed16(before[partner[i]])
            record = ('hi', full)
            value = op & 0xFFFF0000 | ((full + move + 0x8000) >> 16) & 0xFFFF
        elif kind in (R_LO16, R_16):
            record = ('lo' if kind == R_LO16 else '16', op & 0xFFFF)
            value = op & 0xFFFF0000 | (op + move) & 0xFFFF
        else:
            if kind != R_GPREL16:       # (relative to gp: nothing to change)
                m.problem(f'relocation {i}: unknown type {kind}')
            m.put32(address, op)        # (of two relocations of one word the last one counts, this kind too)
            m.relocs.pop(address, None)
            continue
        m.put32(address, value)
        if target:
            m.relocs[address] = Reloc(record[0], to, record[1])


def _packed(m, data, own_segment, offset, size, spend):
    """The newer list (PT_PSPREL2): 16-bit commands whose fields index two small tables in front."""
    end = offset + size
    if end > len(data) or size < 4:
        m.problem('a packed relocation list runs past the end of the file')
        return
    if not spend(size):
        return
    flag_bits, type_bits = data[offset + 2], data[offset + 3]
    seg_bits = 1
    while 1 << seg_bits < own_segment:
        seg_bits += 1
    if flag_bits + seg_bits + type_bits > 16:
        m.problem('a packed relocation list has impossible field sizes')
        return
    at = offset + 4
    tables = []
    for _ in range(2):          # each starts with its own length
        length = data[at] if at < end else 0
        if at + length > end or at >= end:
            m.problem('a packed relocation list is cut off')
            return
        tables.append(data[at:at + length])
        at += length
    flags, types = tables
    head_bits = flag_bits + seg_bits + type_bits
    place, place_segment, low, last_type = 0, 0, 0, None

    def more(n):
        nonlocal at
        if at + n > end:
            raise EOFError
        value = int.from_bytes(data[at:at + n], 'little')
        at += n
        return value

    try:
        while at < end:
            command = more(2)
            flag = command & ((1 << flag_bits) - 1)
            segment = (command >> flag_bits) & ((1 << seg_bits) - 1)
            kind = (command >> (flag_bits + seg_bits)) & ((1 << type_bits) - 1)
            if flag >= len(flags) or kind >= len(types):
                m.problem('a packed relocation list names a table entry that isn\'t there')
                return
            flag, kind = flags[flag], types[kind]
            if not flag & 1:            # moves the current place, changes nothing
                place_segment = segment
                if flag & 6 == 0:
                    place = command >> (seg_bits + flag_bits)
                elif flag & 6 == 4:
                    place = more(4)
                else:
                    m.problem('a packed relocation has an unknown size')
                    place = 0
                continue
            target = m.segments.get(segment)
            if target is None:
                m.problem(f'a packed relocation points into segment {segment}, which isn\'t loaded')
                continue
            signed = command - 0x10000 if command & 0x8000 else command
            if flag & 6 == 0:
                place += signed >> head_bits
            elif flag & 6 == 2:
                place += (signed >> head_bits) << 16 | more(2)
            elif flag & 6 == 4:
                place = more(4)
            else:
                m.problem('a packed relocation has an unknown size')
            place &= 0xFFFFFFFF
            home = m.segments.get(place_segment)
            address = place + home.address if home else 0
            if home is None or address & 3:
                m.problem('a packed relocation names a place outside the program')
                continue
            if flag & 0x38 == 0:
                low = 0
            elif flag & 0x38 == 8:      # the low half of the 'hi' before this one counts again
                if last_type != 4:
                    low = 0
            elif flag & 0x38 == 0x10:
                low = _signed16(more(2))
            else:
                m.problem('a packed relocation has an unknown low half')
            if not m.contains(address, 4):
                m.problem('a packed relocation names a place outside the program')
                last_type = kind
                continue
            op = m.u32(address)
            move = target.address
            record = None
            if kind == 2:
                record, value = ('32', op), op + move
            elif kind in (3, 6, 7):
                record = ('26', (op & 0x03FFFFFF) << 2)
                top = {3: op & 0xFC000000, 6: 0x08000000, 7: 0x0C000000}[kind]     # 6 always j, 7 always jal
                value = top | (op + (move >> 2)) & 0x03FFFFFF
            elif kind == 4:
                full = ((op & 0xFFFF) << 16) + low
                record = ('hi', full)
                value = op & 0xFFFF0000 | ((full + move + 0x8000) >> 16) & 0xFFFF
            elif kind in (1, 5):
                record = ('lo' if kind == 5 else '16', op & 0xFFFF)
                value = op & 0xFFFF0000 | (op + move) & 0xFFFF
            elif kind != 0:
                m.problem(f'a packed relocation has the unknown type {kind}')
            if record:
                m.put32(address, value)
                m.relocs[address] = Reloc(record[0], segment, record[1])
            last_type = kind
    except EOFError:
        m.problem('a packed relocation list is cut off')


def _signed16(v):
    v &= 0xFFFF
    return v - 0x10000 if v & 0x8000 else v


# ---------------------------------------------------------------------------------- what is in it

def _find_code(m, elf, shift):
    """Sections marked as code; without sections, the segments that may run (data may be in them too)."""
    for s in elf.sections:
        if s[2] & (SHF_ALLOC | SHF_EXECINSTR) == SHF_ALLOC | SHF_EXECINSTR and s[5] and m.contains(s[3] + shift, s[5]):
            m.code.append((s[3] + shift, s[5]))
    if not m.code:
        m.code = [(s.address, s.file_size) for s in m.segments.values() if s.flags & PF_X and s.file_size]
    m.code.sort()


def _read_module_info(m, elf):
    where = elf.module_info_offset()
    if where is None:
        m.problem('no module info')
        return
    # the block is read in memory (its pointers are relocated there), so find it in a segment
    for i, segment in m.segments.items():
        offset = elf.segments[i][1]
        if offset <= where and where + 52 <= offset + segment.file_size:
            address = segment.address + where - offset
            break
    else:
        m.problem('the module info isn\'t in a loaded part')
        return
    m.info = address
    at = address - m.start
    attributes, _version = struct.unpack_from('<HH', m.image, at)
    m.kernel = bool(attributes & 0x1000)
    m.name = m.image[at + 4:at + 32].split(b'\0')[0].decode('ascii', 'replace')
    m.gp, exports, exports_end, imports, imports_end = struct.unpack_from('<5I', m.image, at + 32)
    _read_imports(m, imports, imports_end)
    _read_exports(m, exports, exports_end)


def _spend(m, size):
    """Every list of functions and variables is in the file once, so together they can't be longer than the
    file. A damaged one can name the same list again and again."""
    m.budget -= size
    if m.budget < 0:
        m.problem('longer import and export lists than the file can hold; the rest is ignored')
        return False
    return True


def _entries(m, start, end, least, what):
    """The tables' entries: each says its own length in words in byte 8."""
    if start == end:
        return
    if start > end or not m.contains(start, end - start) or start & 3:
        m.problem(f'the {what} table is outside the program')
        return
    while start < end:
        words = m.image[start - m.start + 8] if m.contains(start, 4 * least) else 0
        if words < least:
            m.problem(f'an entry of the {what} table is damaged')
            return
        yield start, words
        start += 4 * words


def _read_imports(m, start, end):
    for at, words in _entries(m, start, end, 5, 'import'):
        name, _version, _flags, _size, variables, functions, numbers, stubs = struct.unpack_from('<IHHBBHII', m.image, at - m.start)
        library = m.text(name)
        if library is None:
            m.problem('an import without a library name')
            library = ''
        if functions and m.contains(numbers, 4 * functions) and stubs & 3 == 0 and m.contains(stubs, 8 * functions):
            if not _spend(m, 12 * functions):
                return
            m.imports += [Import(library, m.u32(numbers + 4 * i), stubs + 8 * i) for i in range(functions)]
        elif functions:
            m.problem(f'the functions imported from {library} are outside the program')
        if variables and words >= 6:
            _read_variable_imports(m, library, m.u32(at + 20), variables)


def _read_variable_imports(m, library, table, count):
    if not m.contains(table, 8 * count):
        m.problem(f'the variables imported from {library} are outside the program')
        return
    for i in range(count):
        if not _spend(m, 8):
            return
        places, number = m.u32(table + 8 * i), m.u32(table + 8 * i + 4)
        while places & 3 == 0 and m.contains(places, 4):
            if not _spend(m, 4):
                return
            word = m.u32(places)
            if word == 0:
                break
            m.variable_imports.append((library, number, (word & 0x03FFFFFF) << 2, word >> 26))
            places += 4
        else:
            m.problem(f'a variable imported from {library} has a list without an end')


def _read_exports(m, start, end):
    for at, words in _entries(m, start, end, 4, 'export'):
        name, _version, _flags, _size, variables, functions, table = struct.unpack_from('<IHHBBHI', m.image, at - m.start)
        if words > 4 and m.contains(at, 20):
            variables = max(variables, struct.unpack_from('<H', m.image, at + 16 - m.start)[0])
        library = (m.text(name) or '') if name else ''        # no name: the module's own entry points
        total = functions + variables
        if not m.contains(table, 8 * total):
            m.problem(f'the exports of {library or m.name} are outside the program')
            continue
        if not _spend(m, 8 * total):
            return
        for i in range(total):
            m.exports.append(Export(library, m.u32(table + 4 * i), m.u32(table + 4 * (total + i)), i >= functions))


def main(argv=None):
    parser = argparse.ArgumentParser(description='Shows what is in a PSP program or module (PRX / ELF) that is not encrypted.')
    parser.add_argument('file')
    parser.add_argument('--base', type=lambda t: int(t, 0), default=DEFAULT_BASE, help='where to load it (default 0x%08X)' % DEFAULT_BASE)
    parser.add_argument('--imports', action='store_true', help='list every imported and exported function')
    args = parser.parse_args(argv)
    try:
        with open(args.file, 'rb') as f:
            m = load(f.read(), args.base)
    except (OSError, ProgramError) as error:
        print(error, file=sys.stderr)
        return 1
    print(f'{m.name or "(no name)"}: {"kernel" if m.kernel else "user"} module, '
          f'{"relocatable" if m.relocatable else "fixed address"}, 0x{m.start:08X}-0x{m.start + len(m.image):08X}, '
          f'entry {f"0x{m.entry:08X}" if m.entry is not None else "none"}')
    for s in m.segments.values():
        print(f'  segment {s.index}: 0x{s.address:08X}, {s.size} bytes ({s.file_size} from the file){", code" if s.flags & PF_X else ""}')
    print(f'  {sum(size for _, size in m.code)} bytes of code, {len(m.relocs)} relocations, {len(m.imports)} imported functions '
          f'from {len({i.library for i in m.imports})} libraries, {len(m.exports)} exports')
    if args.imports:
        for i in m.imports:
            print(f'  import {i.library} 0x{i.number:08X} at 0x{i.stub:08X}')
        for e in m.exports:
            print(f'  export {e.library or m.name} {SPECIAL_EXPORTS.get(e.number, f"0x{e.number:08X}")} 0x{e.address:08X}')
    for text in m.problems:
        print(f'  note: {text}')
    return 0


if __name__ == '__main__':
    sys.exit(main())
