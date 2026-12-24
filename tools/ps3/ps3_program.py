# SPDX-License-Identifier: GPL-3.0-or-later
"""Reads a PlayStation 3 program that is already a plain ELF file, for the build tools.

Protected files are refused: RecompArch has no keys and no code that opens them. The rules are those of
runtime/ps3/loader/ps3_file.h; what's here on top is finding where functions start. That a module's first
program header names the place of its description (module_info) is from PSL1GHT's tools/prxgen (MIT)."""
import collections
import dataclasses
import struct


class NotReadable(Exception):
    """The text is a sentence for the person who chose the file."""


@dataclasses.dataclass
class Segment:
    address: int
    data: bytes
    size: int  # in memory: what goes beyond the data is zero
    executable: bool
    writable: bool


@dataclasses.dataclass
class Program:
    entry: int
    toc: int  # register 2 at the start
    segments: list
    code: list  # (start, end) of the parts that hold instructions
    functions: dict  # start address: register 2 there, from the descriptors in the file
    headers: list  # all program headers: (type, flags, offset, address, file size, memory size)
    is_module: bool
    module_info: int = 0  # a module's description, as a place in the file

    def segment(self, address):
        for s in self.segments:
            if s.address <= address < s.address + s.size:
                return s
        return None

    def u32(self, address):
        """The word the file has at an address, or None."""
        s = self.segment(address)
        if s is None:
            return None
        o = address - s.address
        if o + 4 > len(s.data):
            return 0
        return int.from_bytes(s.data[o:o + 4], "big")

    def stored_words(self, address, count):
        """Up to `count` words from an address, but only what the file really holds there."""
        s = self.segment(address)
        if s is None:
            return []
        o = address - s.address
        n = max(0, min(count, (len(s.data) - o) // 4))
        return list(struct.unpack_from(f">{n}I", s.data, o)) if n else []

    def is_code(self, address):
        return address & 3 == 0 and any(a <= address < b for a, b in self.code)


def read_program(data):
    if data[:4] == b"SCE\0":
        raise NotReadable("This file is still protected. RecompArch can only read programs that are plain ELF files.")
    if data[:4] != b"\x7fELF" or len(data) < 64:
        raise NotReadable("This is not a PlayStation 3 program.")
    if data[4] != 2 or data[5] != 2 or data[18:20] != b"\0\x15":
        raise NotReadable("This program is for another kind of processor, not for the PlayStation 3's main one.")
    kind, = struct.unpack_from(">H", data, 16)
    entry, phoff, shoff = struct.unpack_from(">QQQ", data, 24)
    phentsize, phnum, shentsize, shnum = struct.unpack_from(">HHHH", data, 54)
    if phentsize < 56 or phoff + phnum * phentsize > len(data):
        raise NotReadable("This file is damaged: its table of contents doesn't fit it.")
    headers, segments, module_info = [], [], 0
    for k in range(phnum):
        t, flags, offset, address, physical, filesz, memsz, _ = struct.unpack_from(">IIQQQQQQ", data, phoff + k * phentsize)
        if k == 0:
            module_info = physical
        headers.append((t, flags, offset, address, filesz, memsz))
        if t != 1 or memsz == 0:
            continue
        if offset + filesz > len(data) or filesz > memsz or address + memsz > 1 << 32:
            raise NotReadable("This file is damaged: a part of the program lies outside of it.")
        segments.append(Segment(address, data[offset:offset + filesz], memsz, bool(flags & 1), bool(flags & 2)))
    if not segments:
        raise NotReadable("This file is damaged: nothing in it is loaded into memory.")
    # Homebrew keeps its section table, which tells code from constants; games have only the segments
    code = []
    if shoff and shentsize >= 64 and shoff + shnum * shentsize <= len(data):
        for k in range(shnum):
            _, t, flags, address, _, size = struct.unpack_from(">IIQQQQ", data, shoff + k * shentsize)
            # (Only what a loaded part has in the file: the numbers may be damaged. And only in parts that may be run: the
            # free kit marks its table of function descriptors, .opd, as code too, but it lies among the data.)
            inside = any(s.executable and s.address <= address and address + size <= s.address + len(s.data) for s in segments)
            if t == 1 and flags & 4 and size and address & 3 == 0 and inside:
                code.append((address, address + (size & ~3)))
    code = _merged(code)
    if not code:
        code = [(s.address, s.address + (len(s.data) & ~3)) for s in segments if s.executable]
    p = Program(0, 0, segments, sorted(code), {}, headers, kind == 0xFFA4, module_info)
    if not p.is_module:
        p.entry, p.toc = _descriptor(p, entry)
        if not p.is_code(p.entry):
            raise NotReadable("This file is damaged: it doesn't say where the program starts.")
    _find_descriptors(p)
    if p.is_code(p.toc):  # homebrew's start-up code sets register 2 itself, and its descriptor holds no use
        p.toc = p.functions.get(p.entry, 0)
    return p


def _merged(ranges):
    """The same places without overlaps, so that nothing is gone through twice."""
    out = []
    for a, b in sorted(ranges):
        if out and a < out[-1][1]:
            out[-1] = (out[-1][0], max(b, out[-1][1]))
        else:
            out.append((a, b))
    return out


def _descriptor(p, at):
    """Where a function pointer's target starts, and its register 2: two words, or two double words."""
    a, b = p.u32(at) or 0, p.u32(at + 4) or 0
    if a == 0:
        a, b = b, p.u32(at + 12) or 0
    return a, b


def _find_descriptors(p):
    """Function descriptors stand side by side in the data: the code's address, then register 2, of which
    there are only a few different ones. That tells them from other numbers."""
    found = []
    for s in p.segments:
        words = struct.unpack(f">{len(s.data) // 4}I", s.data[:len(s.data) & ~3])
        starts = [k for k in range(len(words) - 1) if words[k] and p.is_code(words[k])]
        for k in starts:
            at = s.address + 4 * k
            if p.is_code(at) and len(p.code) > 1:
                continue
            found.append((words[k], words[k + 1]))
            if k and words[k - 1] == 0 and k + 2 < len(words) and words[k + 1] == 0:
                found.append((words[k], words[k + 2]))
    # (register 2 points into the middle of 64 KiB around the data, so often to behind its end)
    around = [(s.address - 0x10000, s.address + s.size + 0x10000) for s in p.segments if s.writable]
    tocs = collections.Counter(b for _, b in found if b & 3 == 0 and any(x <= b < y for x, y in around) and not p.is_code(b))
    known = {t for t, n in tocs.items() if n >= 3} | ({p.toc} if p.toc and not p.is_code(p.toc) else set())
    for a, b in found:
        if b in known:
            p.functions.setdefault(a, b)
