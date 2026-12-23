# SPDX-License-Identifier: GPL-3.0-or-later
"""Finds vector unit programs in a PlayStation 2 game's files, so that they can be built before the game runs.

A game hands its data to a vector unit through the unit's data interface (VIF), as a list of small orders, and
one order writes program memory: MPG, 0x4A in the highest byte, then how many pairs (0 means 256) and where to,
followed by the pairs (what the order's bits mean: as in PCSX2's pcsx2/Vif_Codes.cpp, commit af2896354507).
Lists that lie ready in a file still have these orders in them. Some programs lie there bare
instead, and the game makes the order while it runs; those are found by being nothing but instructions.

Nothing here has to be certain. A built program only runs when the unit's memory holds exactly its pairs
(vu_built.h), so one that was found by mistake costs building time and is never started, and one that was missed is
stepped, and written down for the next build.

  python tools/ps2/vu_find.py FILE [FILE ...] [--bare] [--out programs.cpp]

--bare looks for programs without an order too. The output of --out holds the game's own programs, translated: it
is for the player who owns the game, not to publish.
"""
import argparse
import os
import re
import struct
import sys

if __package__:
    from . import vu_translate as vt
else:
    sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
    import vu_translate as vt

LEAST = 4             # pairs of a program; fewer are too easily something else
LEAST_BARE = 16       # the same without an order in front
MOST_PROGRAMS = 4000  # of one file: more isn't a game's file, or not ours to read
RESERVED = 3 << 25    # bits of an upper word that are 0 in every instruction


def _pair(data, at):
    """0: no pair of instructions, 1: one, 2: one with the end bit."""
    lo, up = struct.unpack_from("<2I", data, at)
    if up & RESERVED or not vt.upper(up) or not (up >> 31 or vt.lower(lo)):
        return 0
    return 2 if up >> 30 & 1 else 1


def orders(data):
    """[(place in the file, address in program memory, bytes)] of every MPG order with instructions behind it."""
    found = []
    high = data[7::8]  # the pairs lie at multiples of 8, so the order's last byte is the one before
    for m in re.finditer(rb"[\x4A\xCA]", high):
        at = m.start() * 8 + 4
        order, = struct.unpack_from("<I", data, at)
        pairs, address = (order >> 16 & 0xFF) or 256, (order & 0xFFFF) * 8
        end = at + 4 + pairs * 8
        if end > len(data) or address + pairs * 8 > vt.SIZES[1]:
            continue
        if found and at < found[-1][0] + len(found[-1][2]):  # (inside the one before)
            continue
        if all(_pair(data, k) for k in range(at + 4, end, 8)):
            found.append((at + 4, address, data[at + 4:end]))
    return found


def bare(data):
    """The same for stretches of the file that are nothing but instructions. Where they go to is a guess: 0."""
    found, start = [], None
    words = memoryview(data)
    for at in range(0, len(data) - 7, 8):
        # (an upper word is rarely 0 in a program, but files are full of zeros)
        good = words[at + 4:at + 8] != b"\0\0\0\0" and _pair(data, at)
        if good and start is None:
            start = at
        if start is not None and (not good or at + 16 > len(data) or at - start >= vt.SIZES[1] - 8):
            end = at + 8 if good else at
            if end - start >= LEAST_BARE * 8:
                found.append((start, 0, data[start:end]))
            start = None
    return found


def _join(found):
    """Orders that go on where the one before stopped are one program: [(address, bytes)]."""
    joined = []
    for _, address, part in found:
        if joined and joined[-1][0] + len(joined[-1][1]) == address:
            joined[-1][1].extend(part)
        else:
            joined.append((address, bytearray(part)))
    return joined


def programs(data, with_bare=False):
    """[vu_translate.Program] in a file's bytes, each once. They start where an order writes to, and behind every end."""
    out, tried, found = {}, set(), []
    for shift in (0, 4):  # pairs lie at multiples of 8 in memory, but not always in a file (an object file's header has 52 bytes)
        found += _join(orders(data[shift:]))
        if with_bare:
            found += _join(bare(data[shift:]))
    for address, part in found:
        if len(part) < LEAST * 8 or address + len(part) > vt.SIZES[1]:
            continue
        starts, last = [address], 0
        for k in range(0, len(part), 8):
            if _pair(part, k) == 2:
                last = k + 16
                starts.append(address + last)
        if not last:
            continue  # (without an end it would run into something we can't see)
        for unit in (1, 0):
            if address + len(part) > vt.SIZES[unit]:
                continue
            memory = bytes(address) + bytes(part)
            for start in starts:
                if start >= address + len(part) or (unit, start, memory) in tried:
                    continue
                tried.add((unit, start, memory))
                try:
                    p = vt.Program(memory, unit, start)
                except vt.VuError:
                    continue
                read = p.read()
                inside = read[0] >= address and read[-1] < address + len(part)
                only_unit_1 = any(q.l and (q.l.pipe in ("EFU", "KICK") or q.l.name in ("xtop", "xitop", "mfp"))
                                  for q in (p.pairs[at >> 3] for at in read))
                if not inside or not any(b.kind == "end" for b in p.blocks.values()) or unit == 0 and only_unit_1:
                    continue
                out.setdefault(p.key(), p)
                if len(out) >= MOST_PROGRAMS:
                    return list(out.values())
    return list(out.values())


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("files", nargs="+")
    ap.add_argument("--bare", action="store_true")
    ap.add_argument("--out")
    a = ap.parse_args()
    every = {}
    for path in a.files:
        try:
            with open(path, "rb") as f:
                data = f.read()
        except OSError as e:
            print(f"{path}: {e}", file=sys.stderr)
            return 1
        found = programs(data, a.bare)
        every.update((p.key(), p) for p in found)
        print(f"{path}: {len(orders(data)) + len(orders(data[4:]))} orders, {len(found)} programs, {sum(len(p.reached) for p in found)} pairs")
    if a.out and every:
        with open(a.out, "w", encoding="utf-8", newline="\n") as f:
            f.write(vt.translate(list(every.values())))
    return 0


if __name__ == "__main__":
    sys.exit(main())
