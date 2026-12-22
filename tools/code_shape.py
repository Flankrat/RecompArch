#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Recognising a function by its code: how many words it has, which of them differ from game to
game and in what way, and a hash of all the rest. The same as runtime/cpu/code_shape.h, which the
native layers check a game's functions with; tools/sdk_libs.py and tools/code_patterns.py name
functions with it at build time.

The words that vary are listed as "<word>[-<word>]<kind>", in order, with a space between:
  b  a call (bl) to anywhere
  c  a call (bl or bla) to anywhere
  h  the low 16 bits vary (a small-data offset, half of an address)
  s  the low 16 bits and the base register vary (small data reached from r13 or r2)
  d  the low 16 bits and the target register vary
  n  the low 4 bits vary
  x  the whole word varies (the caller looks at it)
  u  these words are fixed, but come in any order
Every other word is the same in each game with this build. The hash is the first 128 bits of the
SHA-256 of the words, big-endian, their varying bits 0.
"""
import hashlib
import re
import struct

MASKS = {'b': 0xFC000003, 'c': 0xFC000001, 'h': 0xFFFF0000, 's': 0xFFE00000, 'd': 0xFC1F0000, 'n': 0xFFFFFFF0,
         'x': 0, 'u': 0xFFFFFFFF}
CALL = 0x48000001


def runs(vary):
    """[(first word, last word, kind)] of a list of varying words; ValueError if it isn't one."""
    out, after = [], 0
    for item in vary.split():
        m = re.fullmatch(r'(\d+)(?:-(\d+))?([bchsdnxu])', item)
        if not m:
            raise ValueError(f'not a run of varying words: {item!r}')
        first, last = int(m[1]), int(m[2] or m[1])
        if first < after or last < first:
            raise ValueError(f'out of order: {item!r}')
        out.append((first, last, m[3]))
        after = last + 1
    return out


def code_hash(words, vary):
    """The hash (32 hex digits) of a function's words with the varying bits of `vary` (a list, or its
    runs) cleared."""
    ws = list(words)
    for first, last, kind in runs(vary) if isinstance(vary, str) else vary:
        if last >= len(ws):
            raise ValueError(f'word {last} is past the end')
        mask = MASKS[kind]
        for i in range(first, last + 1):
            ws[i] &= mask
        if kind == 'u':
            ws[first:last + 1] = sorted(ws[first:last + 1])
    return hashlib.sha256(struct.pack(f'>{len(ws)}I', *ws)).hexdigest()[:32]


class CodeShape:
    """One build of a function: its length, its varying words and its hash."""

    def __init__(self, words, vary, digest):
        self.words, self.vary, self.digest = words, vary, digest
        self.runs = runs(vary)
        self.calls = [(i, MASKS[k]) for first, last, k in self.runs if k in 'bc' for i in range(first, last + 1)]

    @classmethod
    def of(cls, words, vary=''):
        """The shape of a function whose words are given."""
        return cls(len(words), vary, code_hash(words, vary))

    def at(self, words_at, start):
        """Whether the function at `start` has this shape. words_at(address, count): that many words
        from there, or None (tools/dol.py Dol.words_at)."""
        ws = words_at(start, self.words)
        if ws is None:
            return False
        for i, mask in self.calls:   # (first: most other functions have no calls at those words)
            if ws[i] & mask != CALL:
                return False
        return code_hash(ws, self.runs) == self.digest
