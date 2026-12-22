# SPDX-License-Identifier: GPL-3.0-or-later
"""Code modules of Nintendo 3DS games (.cro) and the description of the main program for them (.crs):
what the recompiler needs to know of them.

A module's file is its picture in memory: the system loads it anywhere, writes the addresses its
relocation tables ask for into it, and connects it with the others by name or number. Its tables tell
the recompiler exactly what it would otherwise have to guess: where functions begin.

The format is publicly described; where a description leaves something open this follows Azahar,
the 3DS family's base emulator (src/core/hle/service/ldr_ro/cro_helper.h and .cpp, commit
47578f8, GPL-2.0-or-later).
"""
import struct
from dataclasses import dataclass, field

HEADER = 0x138
CODE, READ_ONLY, DATA, ZEROED = 0, 1, 2, 3          # kinds of segments
ABSOLUTE, RELATIVE = (2, 38), (3,)                  # kinds of relocations a module is known to have
OTHER_KINDS = (10, 28, 29, 42)                      # these patch branches; seen in no game yet
NOWHERE = 0xFFFFFFFF
MOST_SEGMENTS = 16                                  # a position has four bits for the segment's number
# The header's numbers, counted from 0x80. A table is two of them: where it is, how many entries
NAME, STARTERS, CODE_AT = 1, slice(8, 12), 12
SEGMENTS, NAMED_EXPORTS, NUMBERED_EXPORTS, FROM_OTHERS, OWN, FROM_MAIN = 18, 20, 22, 30, 42, 44


class BadModule(ValueError):
    """The file's tables make no sense"""


@dataclass
class Module:
    name: str
    data: bytes                 # the file with its own relocations done, as if it were loaded at address 0
    segments: list              # (address, size, kind); a module's address counts from the file's start,
                                # the main program's is the real one
    exports: dict               # address (bit 0: Thumb) -> name; '' for one that only has a number
    pointers: list              # every address inside code that the module's own relocations write somewhere
    patched: set                # addresses of the words that get an address outside the file (another
                                # module's, or its own data, which is loaded elsewhere)
    odd: set = field(default_factory=set)       # kinds of relocations met that nobody has seen used


def read(data, main_program=False):
    """main_program: a .crs, whose segments lie at fixed addresses outside the file"""
    if len(data) < HEADER or data[0x80:0x84] not in (b'CRO0', b'FIXD'):
        raise BadModule('no 3DS code module')
    head = struct.unpack_from('<46I', data, 0x80)
    out = bytearray(data)

    def table(first, layout, what):
        at, count = head[first], head[first + 1]
        size = struct.calcsize(layout)
        if count and (at > len(data) or count > (len(data) - at) // size):
            raise BadModule(f'its {what} go past its end')
        return struct.iter_unpack(layout, data[at:at + count * size])

    if head[SEGMENTS + 1] > MOST_SEGMENTS:
        raise BadModule('it has more segments than a position can name')
    segments, in_file = [], 0
    for address, size, kind in table(SEGMENTS, '<3I', 'segments'):
        if not main_program and kind != ZEROED:
            if address > len(data) or size > len(data) - address:
                raise BadModule('a segment goes past its end')
            in_file += size             # (each has bytes of its own, and is copied when it is recompiled)
        segments.append((address, size, kind))
    if in_file > len(data):
        raise BadModule('its segments lie over each other')

    def place(tag):
        """A position: the segment's number in the lowest four bits, then the distance from its start"""
        index, offset = tag & 15, tag >> 4
        if index >= len(segments) or offset >= segments[index][1]:
            raise BadModule('a position lies outside its segment')
        return segments[index][0] + offset, segments[index][2]

    names, room = {}, len(data)         # names read so far, by place; every name has bytes of its own, so
                                        # all of them together can't be longer than the file

    def text(at):
        nonlocal room
        if at not in names:
            end = data.find(b'\0', at)
            if at >= len(data) or end < 0:
                raise BadModule('a name goes past its end')
            room -= end + 1 - at
            if room < 0:
                raise BadModule('its names lie over each other')
            names[at] = data[at:end].decode('ascii', 'replace')
        return names[at]

    exports, pointers, patched, odd = {}, [], set(), set()
    for (tag,) in table(NUMBERED_EXPORTS, '<I', 'numbered exports'):
        address, kind = place(tag)
        if kind == CODE:
            exports[address] = ''
    for tag in head[STARTERS]:                      # what runs when it is loaded and unloaded
        if tag != NOWHERE and tag & 15 < len(segments) and tag >> 4 < segments[tag & 15][1] and segments[tag & 15][2] == CODE:
            exports[place(tag)[0]] = ''
    for name, tag in table(NAMED_EXPORTS, '<2I', 'named exports'):
        address, kind = place(tag)
        if kind == CODE:
            exports[address] = text(name)

    for tag, kind, symbol, _, addend in table(OWN, '<IBBHI', 'relocations'):
        if kind == 0:
            continue
        where, inside = place(tag)
        if symbol >= len(segments):
            raise BadModule('a relocation names a segment it lacks')
        value = segments[symbol][0] + addend & 0xFFFFFFFF
        if kind in OTHER_KINDS:
            odd.add(kind)
            patched.add(where & ~3)
            continue
        if kind not in ABSOLUTE + RELATIVE:
            raise BadModule(f'it has an unknown kind of relocation ({kind})')
        if segments[symbol][2] == CODE:
            pointers.append(value)
        if segments[symbol][2] in (DATA, ZEROED):
            patched.add(where)
        if not main_program and inside != ZEROED and where + 4 <= len(out):
            struct.pack_into('<I', out, where, value - (where if kind in RELATIVE else 0) & 0xFFFFFFFF)

    for first in (FROM_OTHERS, FROM_MAIN):
        for tag, kind, _, _, _, _ in table(first, '<IBBBBI', 'relocations to others'):
            if kind:
                patched.add(place(tag)[0] & ~3)
                if kind not in ABSOLUTE + RELATIVE:
                    odd.add(kind)
    return Module(text(head[NAME]) if head[NAME] else '', bytes(out), segments, exports, pointers, patched, odd)
