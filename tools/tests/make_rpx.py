# SPDX-License-Identifier: GPL-3.0-or-later
"""Makes small Wii U program files (.rpx / .rpl) for test_rpx.py and test_cafe_recomp.py: made-up code and
data, no game's. Rpx collects sections, symbols and relocations and packs them as a file; the
functions at the end give the PowerPC words the tests write by hand."""
import struct
import zlib

ALLOC, WRITE, EXEC, COMPRESSED = 2, 1, 4, 0x08000000
PROGBITS, SYMTAB, STRTAB, RELA, NOBITS = 1, 2, 3, 4, 8
EXPORTS, IMPORTS, CRCS, FILEINFO = 0x80000001, 0x80000002, 0x80000003, 0x80000004
ADDR32, LO, HI, HA, REL24, REL14, SDA21 = 1, 4, 5, 6, 10, 11, 109
DTPMOD32, DTPREL32, REL16_HA, REL16_HI, REL16_LO = 68, 78, 251, 252, 253
TLS = 0x04000000
TEXT, DATA, RODATA, TABLES = 0x02000000, 0x10000000, 0x10100000, 0xC0000000


class Rpx:
    def __init__(self, program=True, code_offset=0, sda=0, sda2=0):
        self.sections = [('', 0, 0, 0, b'', 0, 0, 0)]   # name type flags addr data link info size
        self.symbols = [('', 0, 0, 0)]                # name value kind section
        self.relocations = {}                         # section -> [(offset, symbol, type, addend)]
        self.program, self.code_offset, self.sda, self.sda2 = program, code_offset, sda, sda2
        self.entry, self.tables_end = TEXT, TABLES

    def section(self, name, kind, flags, addr, data, size=None):
        self.sections.append((name, kind, flags, addr, data, 0, 0, size if size is not None else len(data)))
        return len(self.sections) - 1

    def text(self, words, addr=TEXT, extra=b''):
        return self.section('.text', PROGBITS, ALLOC | EXEC, addr, struct.pack(f'>{len(words)}I', *words) + extra)

    def constants(self, data, addr=RODATA):
        return self.section('.rodata', PROGBITS, ALLOC, addr, data)

    def data(self, data, addr=DATA):
        return self.section('.data', PROGBITS, ALLOC | WRITE, addr, data)

    def bss(self, size, addr):
        return self.section('.bss', NOBITS, ALLOC | WRITE, addr, b'', size)

    def symbol(self, name, value, section, kind=0):
        self.symbols.append((name, value, kind, section))
        return len(self.symbols) - 1

    def relocate(self, section, offset, symbol, kind, addend=0):
        """offset: from the section's start. (An address half sits in an instruction's low half.)"""
        self.relocations.setdefault(section, []).append((self.sections[section][3] + offset, symbol, kind, addend))

    def _table(self, name, kind, flags, data):
        addr = self.tables_end
        self.tables_end += (len(data) + 0xFF) & ~0xFF
        return self.section(name, kind, ALLOC | flags, addr, data), addr

    def imports(self, library, names, functions=True):
        """An import section; returns the symbol number of each name."""
        body = struct.pack('>2I', len(names), 0x12345678) + library.encode() + b'\0'
        body = body.ljust(max(len(body), 8 + 8 * len(names) + 8), b'\0')
        section, addr = self._table(('.fimport_' if functions else '.dimport_') + library, IMPORTS, EXEC if functions else 0, body)
        self.symbol('', addr, section)
        return [self.symbol(n, addr + 8 + 8 * k, section, 2 if functions else 1) for k, n in enumerate(names)]

    def exports(self, items, functions=True, relocated=True):
        """An export section of {name: (section, address in the file)}."""
        entries, names = b'', b''
        for name, (_, address) in items.items():
            entries += struct.pack('>2I', address, 8 + 8 * len(items) + len(names))
            names += name.encode() + b'\0'
        section, _ = self._table('.fexports' if functions else '.dexports', EXPORTS, EXEC if functions else 0,
                                 struct.pack('>2I', len(items), 0x87654321) + entries + names)
        if relocated:
            for k, (name, (home, address)) in enumerate(items.items()):
                self.relocate(section, 8 + 8 * k, self.symbol(name, address, home, 2 if functions else 1), ADDR32)

    def build(self, damage_crc=False):
        sections = list(self.sections)
        strings = b'\0'
        packed_symbols = b''
        for name, value, kind, home in self.symbols:
            offset = len(strings) if name else 0
            strings += name.encode() + b'\0' if name else b''
            packed_symbols += struct.pack('>3I2BH', offset, value, 0, 0x10 | kind, 0, home)
        symbol_table = len(sections)
        sections.append(('.symtab', SYMTAB, 0, 0, packed_symbols, symbol_table + 1, 0, len(packed_symbols)))
        sections.append(('.strtab', STRTAB, 0, 0, strings, 0, 0, len(strings)))
        for home, entries in self.relocations.items():
            body = b''.join(struct.pack('>3I', offset, symbol << 8 | kind, addend & 0xFFFFFFFF)
                            for offset, symbol, kind, addend in entries)
            sections.append(('.rela', RELA, 0, 0, body, symbol_table, home, len(body)))
        names, name_at = b'\0', []
        name_section = len(sections)
        sections.append(('.shstrtab', STRTAB, 0, 0, b'', 0, 0, 0))
        for name in [s[0] for s in sections] + ['', '']:
            name_at.append(len(names) if name else 0)
            names += name.encode() + b'\0' if name else b''
        sections[name_section] = ('.shstrtab', STRTAB, 0, 0, names, 0, 0, len(names))
        words = [0] * 24
        words[0], words[1], words[3], words[8] = 0xCAFE0402, 0x1000, 0x1000, self.code_offset
        words[9], words[10], words[13] = self.sda, self.sda2, 2 if self.program else 0
        info = struct.pack('>24I', *words)
        crcs = [zlib.crc32(s[4]) if s[4] else 0 for s in sections] + [0, zlib.crc32(info)]
        if damage_crc:
            crcs[1] ^= 1
        crc_table = struct.pack(f'>{len(crcs)}I', *crcs)
        sections += [('', CRCS, 0, 0, crc_table, 0, 0, len(crc_table)), ('', FILEINFO, 0, 0, info, 0, 0, len(info))]
        table_at, body = 0x40, b''
        body_at = table_at + 0x28 * len(sections)
        table = b''
        for (name, kind, flags, addr, data, link, target, size), name_offset in zip(sections, name_at):
            offset = body_at + len(body) if data else 0
            if data and kind not in (CRCS, FILEINFO) and len(data) > 0x18:   # (as the real files: most are packed)
                flags, data = flags | COMPRESSED, struct.pack('>I', len(data)) + zlib.compress(data)
                size = len(data)
            body += data
            table += struct.pack('>10I', name_offset, kind, flags, addr, offset, size, link, target, 4, 0)
        header = struct.pack('>4s3BH7x2HI3II6H', b'\x7fELF', 1, 2, 1, 0xCAFE, 0xFE01, 20, 1, self.entry, 0, table_at,
                             0, 0x34, 0, 0, 0x28, len(sections), name_section)
        return header.ljust(table_at, b'\0') + table + body


# -- PowerPC words --

def _d(op, d, a, imm):
    return op << 26 | d << 21 | a << 16 | imm & 0xFFFF


def _x(d, a, b, xo, rc=0):
    return 31 << 26 | d << 21 | a << 16 | b << 11 | xo << 1 | rc


def addi(d, a, imm): return _d(14, d, a, imm)
def li(d, imm): return _d(14, d, 0, imm)
def lis(d, imm): return _d(15, d, 0, imm)
def addic_(d, a, imm): return _d(13, d, a, imm)
def ori(a, s, imm): return _d(24, s, a, imm)
def cmpwi(a, imm): return _d(11, 0, a, imm)
def cmplwi(a, imm): return _d(10, 0, a, imm)
def lwz(d, imm, a): return _d(32, d, a, imm)
def stw(s, imm, a): return _d(36, s, a, imm)
def stwu(s, imm, a): return _d(37, s, a, imm)
def lfs(d, imm, a): return _d(48, d, a, imm)
def stfs(s, imm, a): return _d(52, s, a, imm)
def lfd(d, imm, a): return _d(50, d, a, imm)
def stfd(s, imm, a): return _d(54, s, a, imm)
def psq_l(d, imm, a, w, i): return 56 << 26 | d << 21 | a << 16 | w << 15 | i << 12 | imm & 0xFFF
def psq_st(s, imm, a, w, i): return 60 << 26 | s << 21 | a << 16 | w << 15 | i << 12 | imm & 0xFFF
def add(d, a, b): return _x(d, a, b, 266)
def subf(d, a, b): return _x(d, a, b, 40)
def mr(a, s): return _x(s, a, s, 444)
def lwzx(d, a, b): return _x(d, a, b, 23)
def lwarx(d, a, b): return _x(d, a, b, 20)
def stwcx_(s, a, b): return _x(s, a, b, 150, 1)
def srwi(a, s, n): return 21 << 26 | s << 21 | a << 16 | (32 - n) % 32 << 11 | n << 6 | 31 << 1
def slwi(a, s, n): return 21 << 26 | s << 21 | a << 16 | n << 11 | (31 - n) << 1
def b(offset): return 18 << 26 | offset & 0x03FFFFFC
def bl(offset=0): return b(offset) | 1
def bc(bo, bi, offset): return 16 << 26 | bo << 21 | bi << 16 | offset & 0xFFFC
def beq(offset): return bc(12, 2, offset)
def bne(offset): return bc(4, 2, offset)
def bgt(offset): return bc(12, 1, offset)
def bdnz(offset): return bc(16, 0, offset)
def dcbz(a, b): return _x(0, a, b, 1014)
def mfcr(d): return _x(d, 0, 0, 19)
def mfspr(d, n): return _x(d, n & 31, n >> 5, 339)
def mtspr(n, s): return _x(s, n & 31, n >> 5, 467)
def mflr(d): return mfspr(d, 8)
def mtlr(s): return mtspr(8, s)
def mtctr(s): return mtspr(9, s)


BLR, BCTR, BCTRL = 0x4E800020, 0x4E800420, 0x4E800421
SYNC, LWSYNC, ISYNC, EIEIO = 0x7C0004AC, 0x7C2004AC, 0x4C00012C, 0x7C0006AC
