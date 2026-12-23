# SPDX-License-Identifier: MIT (cores/xbox/LICENSE)
"""Reads the open header of an original Xbox program (default.xbe) for the recompiler's steps.

RecompArch's own reader, in the place of the toolkit's (tools/fetch_cores.py puts it there). It keeps
what the other steps use: the class XBEParser with its section list and addresses, and the summary
file (--json) tools.disasm looks for. Layout of the file: https://xboxdevwiki.net/Xbe. Names of the
kernel's functions: kernel_exports.py, from nxdk.
"""
import argparse
import json
import struct
import sys
from dataclasses import dataclass, field
from datetime import datetime, timezone

from .kernel_exports import KERNEL_EXPORTS

# The header hides these two addresses with a fixed value, one for games as sold and one for
# development builds; the entry point tells which it is (only one of the two lands in the program).
HIDE_ENTRY = {'retail': 0xA8FC57AB, 'debug': 0x94859D4B}
HIDE_THUNKS = {'retail': 0x5B6D40B6, 'debug': 0xEFB1F152}
SECTION_FLAGS = ((0x01, 'W'), (0x02, 'PRE'), (0x04, 'X'), (0x08, 'INS'), (0x10, 'HRO'), (0x20, 'TRO'))


@dataclass
class Header:
    base_address: int
    image_size: int
    timestamp: int
    kind: str                  # 'retail' or 'debug'
    entry_point: int
    kernel_thunk_addr: int


@dataclass
class Section:
    name: str
    flags: int
    virtual_addr: int
    virtual_size: int
    raw_addr: int
    raw_size: int


@dataclass
class Library:
    name: str
    major: int
    minor: int
    build: int
    flags: int


@dataclass
class KernelImport:
    ordinal: int
    name: str
    thunk_addr: int


@dataclass
class Xbe:
    header: Header
    title: str = ''
    title_id: int = 0
    build_path: str = ''
    sections: list = field(default_factory=list)
    libraries: list = field(default_factory=list)
    kernel_imports: list = field(default_factory=list)
    tls: tuple = None          # (address of the index, bytes of zero fill), or None


class XBEParser:
    def __init__(self, path):
        with open(path, 'rb') as f:
            self.data = f.read()

    def _unpack(self, layout, offset, what):
        """Numbers of the file; a place outside it means the file is damaged, said in a sentence a player can use."""
        if not 0 <= offset <= len(self.data) - struct.calcsize(layout):
            raise ValueError(f'the file is cut off or damaged: {what} should be at byte {offset}, and it has {len(self.data)} '
                             'bytes. Install the game again from your disc image.')
        return struct.unpack_from(layout, self.data, offset)

    def _u32(self, offset, count=1, what='a part of its header'):
        values = self._unpack(f'<{count}I', offset, what)
        return values if count > 1 else values[0]

    def _text(self, offset, limit):
        return self.data[offset:offset + limit].split(b'\0', 1)[0].decode('ascii', errors='replace')

    def parse(self):
        if self.data[:4] != b'XBEH':
            raise ValueError(f'not an Xbox program: it starts with {self.data[:4]!r}, not XBEH')
        base, _, image_size, _, timestamp, certificate, section_count, sections_at = self._u32(0x104, 8)
        entry, tls_at = self._u32(0x128, 2)
        path_at, thunks = self._u32(0x14C), self._u32(0x158)
        library_count, libraries_at = self._u32(0x160, 2)
        kind = next((k for k, v in HIDE_ENTRY.items() if base <= entry ^ v < base + image_size), 'retail')
        xbe = Xbe(Header(base, image_size, timestamp, kind, entry ^ HIDE_ENTRY[kind], thunks ^ HIDE_THUNKS[kind]))
        for i in range(section_count):
            flags, va, size, raw, raw_size, name_at = self._u32(sections_at - base + 56 * i, 6, f'entry {i + 1} of its section list')
            name = self._text(name_at - base, 32) if name_at and 0 <= name_at - base < len(self.data) else ''
            if raw_size:
                self._unpack('<B', raw + raw_size - 1, f'the end of its section {name}')   # (all of it is there)
            xbe.sections.append(Section(name, flags, va, size, raw, raw_size))
        self._sections, self._base = xbe.sections, base
        certificate -= base
        xbe.title_id = self._u32(certificate + 8)
        xbe.title = self.data[certificate + 12:certificate + 92].decode('utf-16-le', errors='replace').rstrip('\0')
        for i in range(library_count if libraries_at else 0):
            name, *version = self._unpack('<8s4H', libraries_at - base + 16 * i, f'entry {i + 1} of its library list')
            xbe.libraries.append(Library(name.decode('ascii', errors='replace').rstrip('\0'), *version))
        xbe.kernel_imports = self._kernel_imports(xbe.header.kernel_thunk_addr)
        if tls_at:
            _, _, index_at, _, zero_fill = self._u32(self._offset(tls_at), 5)
            xbe.tls = (index_at, zero_fill)
        if path_at:
            xbe.build_path = self._text(self._offset(path_at), 256)
        return xbe

    def _offset(self, va):
        """Where a guest address is in the file: the headers come first, unchanged, then the sections."""
        for s in self._sections:
            if s.virtual_addr <= va < s.virtual_addr + s.virtual_size:
                return s.raw_addr + va - s.virtual_addr
        return va - self._base

    def _kernel_imports(self, table):
        """The kernel functions the program calls, by number: a list of 32-bit words with the top bit
        set, ended by a zero."""
        found, at, va = [], self._offset(table), table
        while table and at + 4 <= len(self.data) and (word := self._u32(at)):
            if word >> 31:
                number = word & 0x7FFFFFFF
                found.append(KernelImport(number, KERNEL_EXPORTS.get(number, f'Unknown_{number}'), va))
            at, va = at + 4, va + 4
        return found


def summary(xbe):
    """What tools.disasm reads (<name>_analysis.json next to the program), and what a person may want."""
    def address(v):
        return f'0x{v:08X}'
    try:
        built = datetime.fromtimestamp(xbe.header.timestamp, tz=timezone.utc).strftime('%Y-%m-%d %H:%M:%S UTC')
    except (OSError, ValueError):
        built = address(xbe.header.timestamp)
    return {
        'title': xbe.title,
        'title_id': address(xbe.title_id),
        'type': xbe.header.kind,
        'build_date': built,
        'xdk_version': xbe.libraries[0].build if xbe.libraries else 0,
        'build_path': xbe.build_path,
        'base_address': address(xbe.header.base_address),
        'image_size': xbe.header.image_size,
        'entry_point': address(xbe.header.entry_point),
        'kernel_thunk_addr': address(xbe.header.kernel_thunk_addr),
        'sections': [{
            'name': s.name,
            'virtual_addr': address(s.virtual_addr),
            'virtual_size': s.virtual_size,
            'raw_addr': address(s.raw_addr),
            'raw_size': s.raw_size,
            'flags': ', '.join(t for bit, t in SECTION_FLAGS if s.flags & bit) or 'NONE',
            'writable': bool(s.flags & 1),
            'executable': bool(s.flags & 4),
        } for s in xbe.sections],
        'libraries': [{'name': x.name, 'version': f'{x.major}.{x.minor}.{x.build}', 'flags': f'0x{x.flags:04X}'}
                      for x in xbe.libraries],
        'kernel_imports': [{'ordinal': k.ordinal, 'name': k.name, 'thunk_addr': address(k.thunk_addr)}
                           for k in xbe.kernel_imports],
        'tls': {'index_addr': address(xbe.tls[0]), 'zero_fill_size': xbe.tls[1]} if xbe.tls else None,
    }


def main():
    ap = argparse.ArgumentParser(prog='python -m tools.xbe_parser', description=__doc__.split('\n')[0])
    ap.add_argument('xbe', help='default.xbe')
    ap.add_argument('--json', metavar='FILE', help='write the summary to FILE')
    a = ap.parse_args()
    try:
        xbe = XBEParser(a.xbe).parse()
    except ValueError as e:
        sys.exit(f"{a.xbe} can't be read: {e}")
    print(f'{xbe.title} ({xbe.title_id:08X}, {xbe.header.kind}): {len(xbe.sections)} sections, '
          f'{len(xbe.kernel_imports)} kernel functions, entry point 0x{xbe.header.entry_point:08X}')
    if a.json:
        with open(a.json, 'w') as f:
            json.dump(summary(xbe), f, indent=2)
