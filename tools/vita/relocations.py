# Vita3K emulator project
# Copyright (C) 2026 Vita3K team
#
# This program is free software; you can redistribute it and/or modify
# it under the terms of the GNU General Public License as published by
# the Free Software Foundation; either version 2 of the License, or
# (at your option) any later version.
#
# This program is distributed in the hope that it will be useful,
# but WITHOUT ANY WARRANTY; without even the implied warranty of
# MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
# GNU General Public License for more details.
#
# You should have received a copy of the GNU General Public License along
# with this program; if not, write to the Free Software Foundation, Inc.,
# 51 Franklin Street, Fifth Floor, Boston, MA 02110-1301 USA.
#
# SPDX-License-Identifier: GPL-2.0-or-later
#
# Ported for RecompArch (December 2026) from Vita3K's vita3k/kernel/src/relocation.cpp, commit
# 187b09edef29b162c7d169c7aa3f30a197e218a0. Modified: Python; reading the list is split from
# applying it, so the recompiler can ask which words hold addresses; everything is bounds-checked;
# an unknown relocation kind is an error instead of being skipped; the unpacked list is stored in
# arrays and has a limit, so that a damaged one can't fill the memory.
#
# Vita3K's file says that its writers for Thumb calls and Thumb MOVW/MOVT were adapted from UVLoader
# (https://github.com/yifanlu/UVLoader, Copyright 2012 Yifan Lu, Apache License 2.0:
# http://www.apache.org/licenses/LICENSE-2.0). The same two cases in apply() follow them, modified.
# The licence's text, as UVLoader ships it: data/licenses/UVLoader-Apache-2.0.txt.
"""The relocation list of a Vita program: which words hold addresses, and what they point at.

A program that can load anywhere lists every place holding an address. The list is packed ten
different ways, most of them "same as the one before, a little further on". read() unpacks it to
plain Relocation entries; apply() writes the final values for chosen load addresses.

The list also helps the recompiler: a word named here that points into code is a function pointer,
known for certain, not guessed.
"""
import struct
from array import array
from dataclasses import dataclass

NONE, ABS32, REL32, ABS8, THM_CALL, CALL, JUMP24 = 0, 2, 3, 8, 10, 28, 29
TARGET1, V4BX, TARGET2, PREL31, MOVW, MOVT, THM_MOVW, THM_MOVT, RBASE = 38, 40, 41, 42, 43, 44, 47, 48, 255
NO_SEGMENT = 15
MOST = 1 << 22              # places in one program; far more than any program that fits in the console


class BadRelocation(Exception):
    """A list that is damaged or uses something unknown."""


@dataclass(frozen=True)
class Relocation:
    kind: int
    segment: int            # where the word is: segment and offset
    offset: int
    to_segment: int         # what it points at: segment (NO_SEGMENT: a plain number) and offset
    to_offset: int


class Relocations:
    """A long list of Relocation, 12 bytes each. A list may hold as many places as the program has bytes
    for, and never more than MOST: a few bytes of a damaged one can name the same place again and again."""

    def __init__(self, room=MOST):
        self.room = min(room, MOST)
        self._what, self._offset, self._to = array('I'), array('I'), array('I')

    def add(self, kind, segment, offset, to_segment, to_offset):
        if len(self._what) >= self.room:
            raise BadRelocation('the relocation list names more places than the program has')
        if offset >> 32:
            raise BadRelocation(f'segment {segment} offset {offset:#x} is outside the program')
        self._what.append(kind | segment << 8 | to_segment << 12)
        self._offset.append(offset)
        self._to.append(to_offset)

    def __len__(self):
        return len(self._what)

    def __iter__(self):
        for what, offset, to in zip(self._what, self._offset, self._to):
            yield Relocation(what & 0xFF, what >> 8 & 15, offset, what >> 12, to)


def _bits(word, *widths):
    out = []
    for width in widths:
        out.append(word & (1 << width) - 1)
        word >>= width
    return out


def read(table, segments, out=None):
    """Every Relocation in `table` (added to `out`, for a program with several lists). segments: [(vaddr, bytes, size in memory)] of the program's
    loadable segments as in the file; the shortest forms keep the target's original address in the
    word itself."""
    if out is None:
        out = Relocations(sum(len(data) for _vaddr, data, _size in segments))
    at = seg = offset = to = addend = kind = kind2 = 0

    def emit(what, where):
        if what not in (NONE, V4BX, RBASE):
            out.add(what, seg, where, to, addend)

    def words(count):
        if at + 4 * count > len(table):
            raise BadRelocation('the relocation list is cut short')
        return struct.unpack_from(f'<{count}I', table, at)

    def pointed():
        """The word's own value names the target: find the segment it lies in."""
        if seg >= len(segments) or offset + 4 > len(segments[seg][1]):
            raise BadRelocation(f'segment {seg} offset {offset:#x} is outside the program')
        value, = struct.unpack_from('<I', segments[seg][1], offset)
        for n, (vaddr, _data, size) in enumerate(segments):
            if vaddr <= value < vaddr + size:
                return n, value - vaddr
        return NO_SEGMENT, value

    while at < len(table):
        first, = words(1)
        form = first & 15
        if form == 0:
            first, addend, offset = words(3)
            _, to, kind, seg, kind2, gap = _bits(first, 4, 4, 8, 4, 8, 4)
            emit(kind, offset)
            emit(kind2, offset + gap * 2)
            at += 12
        elif form == 1:
            first, second = words(2)
            _, to, kind, seg, low = _bits(first, 4, 4, 8, 4, 12)
            high, addend = _bits(second, 10, 22)
            offset, kind2 = low | high << 12, 0
            emit(kind, offset)
            at += 8
        elif form == 2:
            first, addend = words(2)
            _, to, kind, step = _bits(first, 4, 4, 8, 16)
            offset, kind2 = offset + step, 0
            emit(kind, offset)
            at += 8
        elif form == 3:
            first, second = words(2)
            _, to, thumb, step, gap = _bits(first, 4, 4, 1, 18, 5)
            addend = second & 0x3FFFFF
            kind, kind2 = (THM_MOVW, THM_MOVT) if thumb else (MOVW, MOVT)
            offset += step
            emit(kind, offset)
            emit(kind2, offset + gap)
            at += 8
        elif form in (4, 5):
            _, *steps = _bits(first, 4, 23, 5) if form == 4 else _bits(first, 4, 9, 5, 9, 5)
            for step, gap in zip(steps[::2], steps[1::2]):
                offset += step
                emit(kind, offset)
                emit(kind2, offset + gap)
            at += 4
        elif form in (6, 7, 8, 9):
            width, scale = {6: (28, 1), 7: (7, 4), 8: (4, 4), 9: (2, 4)}[form]
            rest = first >> 4
            kind, kind2 = ABS32, 0
            while True:
                offset += (rest & (1 << width) - 1) * scale
                to, addend = pointed()
                emit(kind, offset)
                rest >>= width
                if not rest:
                    break
            at += 4
        else:
            raise BadRelocation(f'unknown relocation form {form}')
    return out


def apply(relocations, images, bases):
    """Write the addresses into images (bytearrays, one per segment) loaded at bases."""
    for r in relocations:
        if r.segment >= len(images) or r.offset + (1 if r.kind == ABS8 else 4) > len(images[r.segment]):
            raise BadRelocation(f'segment {r.segment} offset {r.offset:#x} is outside the program')
        if r.to_segment != NO_SEGMENT and r.to_segment >= len(bases):
            raise BadRelocation(f'target segment {r.to_segment} does not exist')
        data, at = images[r.segment], r.offset
        value = r.to_offset + (0 if r.to_segment == NO_SEGMENT else bases[r.to_segment]) & 0xFFFFFFFF
        away = value - bases[r.segment] - at & 0xFFFFFFFF
        if r.kind in (ABS32, TARGET1):
            struct.pack_into('<I', data, at, value)
        elif r.kind in (REL32, TARGET2):
            struct.pack_into('<I', data, at, away)
        elif r.kind == PREL31:
            struct.pack_into('<I', data, at, away & 0x7FFFFFFF)
        elif r.kind == ABS8:
            data[at] = value & 0xFF
        elif r.kind in (CALL, JUMP24):
            word, = struct.unpack_from('<I', data, at)
            struct.pack_into('<I', data, at, word & 0xFF000000 | away >> 2 & 0xFFFFFF)
        elif r.kind == THM_CALL:
            one, two = struct.unpack_from('<HH', data, at)
            sign, one_bit, two_bit = away >> 24 & 1, away >> 23 & 1, away >> 22 & 1
            one = one & 0xF800 | sign << 10 | away >> 12 & 0x3FF
            two = two & 0xD000 | (one_bit ^ 1 ^ sign) << 13 | (two_bit ^ 1 ^ sign) << 11 | away >> 1 & 0x7FF
            struct.pack_into('<HH', data, at, one, two)
        elif r.kind in (MOVW, MOVT):
            half = value >> 16 if r.kind == MOVT else value & 0xFFFF
            word, = struct.unpack_from('<I', data, at)
            struct.pack_into('<I', data, at, word & 0xFFF0F000 | half >> 12 << 16 | half & 0xFFF)
        elif r.kind in (THM_MOVW, THM_MOVT):
            half = value >> 16 if r.kind == THM_MOVT else value & 0xFFFF
            one, two = struct.unpack_from('<HH', data, at)
            struct.pack_into('<HH', data, at, one & 0xFBF0 | half >> 12 | (half >> 11 & 1) << 10,
                             two & 0x8F00 | (half >> 8 & 7) << 12 | half & 0xFF)
        else:
            raise BadRelocation(f'unknown relocation kind {r.kind}')
