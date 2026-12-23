# SPDX-License-Identifier: GPL-3.0-or-later
"""What ARM's exception tables tell about a program's code (ARM's "Exception Handling ABI", and the table
GCC and LLVM hang on it for C++).

A program that may throw C++ exceptions holds a sorted list of all its functions. Beside a function
that catches or cleans up it says where: those "landing pads" lie inside the function, and only
the unwinder ever jumps there, by an address worked out from the table. No jump leads to them, so
without the table their code looks like nothing at all.

  read(image) -> Tables(starts, pads)        starts: addresses of functions; pads: {function: [address]}

The list is found by what it looks like, because a game file doesn't say where it is: rows that point
to code, each further on than the one before, and a last row that says "can't be unwound", which every
linker puts there to end the last function.
"""
from collections import namedtuple

Tables = namedtuple('Tables', 'starts pads')
FEWEST = 4          # rows; fewer could be chance


def _prel31(image, at):
    """An address stored as a distance in 31 bits, or None"""
    w = image.read(at, 4)
    if w is None or w >> 31:
        return None
    return at + (w - (1 << 31) if w >> 30 & 1 else w) & 0xFFFFFFFF


class _Bytes:
    def __init__(self, image, at):
        self.image, self.at = image, at

    def byte(self):
        v = self.image.read(self.at, 1)
        if v is None:
            raise ValueError
        self.at += 1
        return v

    def number(self):
        """ULEB128"""
        value = shift = 0
        while shift < 35:
            b = self.byte()
            value |= (b & 127) << shift
            shift += 7
            if not b >> 7:
                return value
        raise ValueError


def _row(image, at):
    """One row of the list -> (function, address of its own table or None, whether it says "can't"); None if it isn't one"""
    function = _prel31(image, at)
    if function is None or function & 1 or not image.is_code(function) and not image.is_code(function - 4):
        return None
    second = image.read(at + 4, 4)
    if second is None:
        return None
    if second == 1 or second >> 24 == 0x80:             # can't be unwound; or all it takes stands right here
        return function, None, second == 1
    table = _prel31(image, at + 4)
    if table is None or table & 3 or image.read(table, 4) is None:
        return None
    return function, table, False


def _pads(image, function, table):
    """The landing pads of one function, from the table of GCC's and LLVM's C++"""
    personality = _prel31(image, table)
    if personality is None or not image.is_code(personality & ~1):
        return []                                       # (ARM's own compact form: how to unwind, nothing to catch)
    try:
        r = _Bytes(image, table + 4 + 4 * ((image.read(table + 4, 4) or 0) >> 24) + 4)
        if r.byte() != 0xFF:                            # (pads counted from somewhere else: nobody writes that)
            return []
        if r.byte() != 0xFF:
            r.number()
        if r.byte() != 1:                               # how the numbers are written: ULEB128
            return []
        end = r.number()
        end += r.at
        out = []
        while r.at < end:
            r.number()
            r.number()
            pad = r.number()
            r.number()
            if pad:
                out.append(function + (pad & ~1))
        return out if r.at == end and all(image.is_code(p) for p in out) else []
    except ValueError:
        return []


def read(image):
    starts, pads = [], {}
    for s in image.segments:
        if not s.constant:
            continue
        at = s.address + (-s.address & 3)
        # Zeros look like rows too (each points to itself), and a cartridge may hold a megabyte of them. A run of rows without
        # an end mark holds no list, wherever in it one begins: so it's walked once, not again from each of its rows.
        # Rows are 8 bytes and may begin at every 4th, so there are two such runs side by side
        walked = [at, at]
        while at + 8 <= s.end:
            if at < walked[at >> 2 & 1]:
                at += 4
                continue
            rows, last, end = [], -1, at
            while end + 8 <= s.end:
                row = _row(image, end)
                if row is None or row[0] <= last:
                    break
                rows.append(row)
                last = row[0]
                end += 8
            walked[at >> 2 & 1] = end
            while rows and not rows[-1][2]:
                rows.pop()
                end -= 8
            if len(rows) < FEWEST:
                at += 4
                continue
            for function, table, _ in rows:
                if image.is_code(function):
                    starts.append(function)
                found = _pads(image, function, table) if table is not None else []
                if found:
                    pads[function] = found
            at = end
    return Tables(sorted(set(starts)), pads)
