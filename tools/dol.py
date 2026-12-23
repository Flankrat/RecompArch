# SPDX-License-Identifier: GPL-3.0-or-later
"""DOL executable loader.

Some games carry a second program inside main.dol: a whole DOL stored in one of main.dol's
sections, as is or zlib-compressed, that the game copies into its virtual memory and runs
there. Factor 5's Rogue Squadron II keeps its game code at 0x7FC00000 that way (main.dol's
text section 2 holds the DOL), Rogue Squadron III at 0x7F200000 (data section 7 holds it
compressed: big-endian compressed size, full size, then the zlib stream). Dol finds such a
program (embedded_dol) and gives its sections like main.dol's own, at the addresses the
game runs them at, so the analysis and the recompiler treat its code as code; the section
that holds it becomes data (the game reuses that memory once the program is copied out).
"""
import struct
import zlib


class Section:
    """One loaded piece of a program: its kind ('text' for code, 'data' otherwise), its
    number, where its bytes sit in the file (None when they were stored compressed), the
    address it loads at and the bytes themselves."""

    def __init__(self, kind, index, offset, addr, data, embedded=False):
        self.kind = kind
        self.index = index
        self.offset = offset
        self.addr = addr
        self.data = data
        self.size = len(data)
        # True for a section of a program found inside another section (embedded_dol)
        self.embedded = embedded
        # set by Dol on the section that carries such a program
        self.container = False

    @property
    def end(self):
        """First address past the section."""
        return self.addr + self.size

    def __repr__(self):
        return f'<Section {self.kind} #{self.index} {self.addr:08x}-{self.end:08x}>'


def parse_sections(d):
    """The non-empty sections of the DOL in d as (kind, index, offset, addr, size), or None
    when d isn't a plausible DOL: every section inside d past the 0x100-byte header, at
    word-aligned addresses, none overlapping another, and at least one text section."""
    if len(d) < 0x100:
        return None
    # the header's three tables of 18 words each: file offsets, load addresses, sizes
    offs = struct.unpack_from('>18I', d, 0x00)
    addrs = struct.unpack_from('>18I', d, 0x48)
    sizes = struct.unpack_from('>18I', d, 0x90)
    out = []
    for i in range(18):
        if not sizes[i]:
            continue
        if offs[i] < 0x100 or offs[i] + sizes[i] > len(d) or addrs[i] & 3 or addrs[i] + sizes[i] > 1 << 32:
            return None
        out.append(('text' if i < 7 else 'data', i, offs[i], addrs[i], sizes[i]))
    if not any(k == 'text' for k, *_ in out):
        return None
    spans = sorted((a, a + n) for _, _, _, a, n in out)
    if any(spans[k][1] > spans[k + 1][0] for k in range(len(spans) - 1)):
        return None
    return out


def embedded_dol(data):
    """A program stored inside a section (see the module docstring): (its bytes, whether they
    were compressed) when data holds a DOL whose sections are all in the virtual address
    space below the GameCube's RAM mirrors (under 0x80000000, where only a paging game maps
    memory), else None. Real code in a section never parses as such a header."""
    candidates = [(data, False)]
    # compressed: compressed size, full size, then a zlib stream (0x78 and a valid check)
    if len(data) > 10:
        csize, usize = struct.unpack_from('>2I', data, 0)
        if 8 + csize <= len(data) and data[8] == 0x78 and (data[8] << 8 | data[9]) % 31 == 0 and usize < 64 << 20:
            try:
                # (never more than the size it states: a small stream can unpack to gigabytes)
                z = zlib.decompressobj()
                u = z.decompress(data[8:8 + csize], usize + 1)
                if len(u) == usize and z.eof:
                    candidates.append((u, True))
            except zlib.error:
                pass
    for d, packed in candidates:
        secs = parse_sections(d)
        if secs and all(a + n <= 0x80000000 and a >= 0x10000000 for _, _, _, a, n in secs):
            return d, packed
    return None


class Dol:
    """A DOL file's sections and header fields. path: a file name, or the file's contents
    (bytes or bytearray, e.g. a patched copy)."""

    def __init__(self, path):
        if isinstance(path, (bytes, bytearray)):
            raw = bytes(path)
        else:
            with open(path, 'rb') as fp:
                raw = fp.read()
        self.raw = raw
        # the three header tables: 7 text slots then 11 data slots
        offs = struct.unpack_from('>18I', raw, 0x00)
        addrs = struct.unpack_from('>18I', raw, 0x48)
        sizes = struct.unpack_from('>18I', raw, 0x90)
        # .bss start and size, and the entry point
        self.bss_addr, self.bss_size, self.entry = struct.unpack_from('>3I', raw, 0xD8)
        self.sections = []
        for i in range(18):
            if not sizes[i]:
                continue   # an unused slot
            kind = 'text' if i < 7 else 'data'
            self.sections.append(Section(kind, i, offs[i], addrs[i], raw[offs[i]:offs[i] + sizes[i]]))
        # programs stored inside a section: their sections are added after main.dol's own,
        # numbered from 100, and the section holding them is treated as data
        for outer in list(self.sections):
            found = embedded_dol(outer.data)
            if not found:
                continue
            inner, packed = found
            outer.kind = 'data'
            outer.container = True
            for kind, i, off, addr, size in parse_sections(inner):
                # a compressed program has no place in the file to point at
                where = None if packed else outer.offset + off
                self.sections.append(Section(kind, 100 + i, where, addr, inner[off:off + size], embedded=True))
        self.text = [s for s in self.sections if s.kind == 'text']
        self.data = [s for s in self.sections if s.kind == 'data']

    def section_at(self, addr):
        """The first section that holds addr, or None."""
        for s in self.sections:
            if s.addr <= addr < s.end:
                return s
        return None

    def is_text(self, addr):
        """Whether addr lies in a code section."""
        s = self.section_at(addr)
        return s is not None and s.kind == 'text'

    def read32(self, addr):
        """The big-endian word at addr, or None when no section holds addr."""
        s = self.section_at(addr)
        if s is None:
            return None
        return struct.unpack_from('>I', s.data, addr - s.addr)[0]

    def words_at(self, addr, count):
        """The `count` big-endian words from addr on, as a tuple, or None when their section doesn't
        hold them all."""
        s = self.section_at(addr)
        if s is None or addr - s.addr + 4 * count > len(s.data):
            return None
        return struct.unpack_from(f'>{count}I', s.data, addr - s.addr)

    def words(self, sec):
        """Every whole big-endian word of sec's data, from its start, as a tuple."""
        return struct.unpack_from(f'>{sec.size // 4}I', sec.data, 0)
