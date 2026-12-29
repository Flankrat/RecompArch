# SPDX-License-Identifier: GPL-3.0-or-later
"""Homebrew made with libdragon (https://github.com/DragonMinded/libdragon, Unlicense) keeps its program in the cartridge file as
an ELF file, usually packed, and its loader unpacks it. This does the same at build time, so that the recompiler sees the program as
it lies in memory. libdragon's boot/loader.c and tools/n64elfcompress say how the file is made; the code here is our own."""
import struct
from collections import namedtuple

MARK = b'Libdragon IPL3'
LOAD, PACKED = 1, 0x1000            # a segment's type; the flag of a packed one
MOST = 8 << 20                      # the console's memory

Segment = namedtuple('Segment', 'address data')


def is_libdragon(rom):
    return MARK in rom[0x40:0x1000]


def unpack(data, most):
    """An LZ4 block (libdragon's first and usual level), or None if it isn't one."""
    out, at, end = bytearray(), 0, len(data)

    def more(n):
        nonlocal at
        while n is not None:
            if at >= end:
                return None
            byte = data[at]
            at += 1
            n += byte
            if byte != 255:
                return n
        return None

    while at < end:
        token = data[at]
        at += 1
        literals = token >> 4
        if literals == 15:
            literals = more(15)
        if literals is None or at + literals > end or len(out) + literals > most:
            return None
        out += data[at:at + literals]
        at += literals
        if end - at < 2:            # (the last piece has literals only; a filler byte may follow it)
            return bytes(out)
        back = data[at] | data[at + 1] << 8
        at += 2
        length = token & 15
        if length == 15:
            length = more(15)
        if length is None or not 0 < back <= len(out) or len(out) + length + 4 > most:
            return None
        length += 4
        start = len(out) - back
        if back >= length:
            out += out[start:start + length]
        else:
            piece = out[start:]
            out += (piece * (length // back + 1))[:length]
    return bytes(out)


def program(rom):
    """(start address, [Segment]) of a libdragon cartridge's program, or (None, why not)."""
    base = next((a for a in range(0x1000, len(rom) - 0x34, 0x100) if rom[a:a + 4] == b'\x7fELF'), None)
    if base is None:
        return None, 'there is no program in it'
    elf = rom[base:]
    wide, order = elf[4] == 2, elf[5]
    if order != 2:
        return None, "its program isn't one for this console"
    try:
        entry, first = struct.unpack_from('>QQ', elf, 0x18) if wide else struct.unpack_from('>II', elf, 0x18)
        size, count = struct.unpack_from('>HH', elf, 0x36 if wide else 0x2A)
        found = []
        for n in range(count):
            row = first + n * size
            if wide:
                kind, flags, offset, address, physical, length, memory = struct.unpack_from('>IIQQQQQ', elf, row)
            else:
                kind, offset, address, physical, length, memory, flags = struct.unpack_from('>IIIIIII', elf, row)
            if kind != LOAD or not length:
                continue
            data = elf[offset:offset + length]
            if len(data) != length or memory > MOST:
                return None, 'its program is cut off'
            if flags & PACKED:
                address, data = physical, unpack(data, memory + 8)
                if data is None:
                    return None, 'its program is packed in a way RecompArch can\'t unpack yet'
            address &= 0xFFFFFFFF
            if address >> 30 != 2 or address & 3:
                return None, 'its program lies outside the memory'
            found.append(Segment(address, data + bytes(-len(data) % 4)))
    except struct.error:
        return None, 'its program is cut off'
    entry &= 0xFFFFFFFF
    if not any(s.address <= entry < s.address + len(s.data) for s in found):
        return None, 'its start address is outside of its program'
    return entry, found
