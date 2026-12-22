#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Finds the code in a Nintendo 64 game file, without a list from anybody.

What a game file gives away:
  1. The start. The console copies the first megabyte after the header to the start address and runs it. (Some
     cartridges' first loader copies it 1 or 2 MiB below the address in the header; the code's own calls show which.)
  2. Functions. From the start we follow every call, branch and switch table, then addresses the code builds, then
     what stands between finished functions (tools/n64/n64_flow.py find_functions).
  3. Pieces loaded later ("overlays"). They lie elsewhere in the file and the file doesn't say where they go in
     memory. But code calls its own functions by absolute address: if a piece really runs at address X, its calls
     land exactly on the starts of its functions. The address where that works is found by counting.
  4. A recording, if there is one: every load the game did while it was played (--loads).

What it can't see: packed code (it isn't code yet), pieces too small to have three calls of their own, code moved
to a different address each time. Those are reported or missing, never guessed; the interpreter runs them and the
recording names them for the next build.

Usage:
  python tools/n64/n64_code.py GAME [--out MAP.json] [--loads LOADS.json]
  LOADS.json: [{"rom": 4096, "vram": 2147484672, "size": 1024}, ...], e.g. written while playing

The map holds places, sizes, addresses and hashes; no code.
"""
import argparse
import collections
import hashlib
import json
import os
import struct
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import n64_flow as mips  # noqa: E402
import n64_rom as rom_file  # noqa: E402

JR_RA = 0x03E00008
SHIFTS = (0, 0x100000, 0x200000)
MIN_CALLS = 3                 # distinct calls into itself that place a piece
MAX_REACH = 0x80000           # how far apart in the file a piece's functions may be
MAX_DATA = 0x40000            # how far after a piece's code its tables are looked for
MAP_VERSION = 1


class Piece:
    def __init__(self, rom, base, data, how, functions):
        self.rom, self.base, self.how, self.functions = rom, base & 0xFFFFFFFF, how, functions
        self.code = mips.Code(data, base)

    @property
    def start(self):
        return min(self.functions)

    @property
    def end(self):
        return max(f.end for f in self.functions.values())

    def bytes(self):
        return b''.join(struct.pack('>I', self.code.word(a)) for a in range(self.start, self.end, 4))


def boot_piece(rom):
    """The piece the console loads by itself, at the address where its own calls make sense."""
    best = None
    for shift in SHIFTS:
        base = rom.entry - shift
        if base < 0x80000000:
            continue
        code = mips.Code(rom.boot, base)
        funcs = mips.find_functions(code, {base: 'start'}, gaps=False)
        if funcs and (best is None or len(funcs) > best[0]):
            best = len(funcs), base, code
    if best is None:
        return None
    _, base, code = best
    funcs = mips.find_functions(code, {base: 'start'})
    return Piece(rom_file.CODE_START, base, rom.boot, 'start of the game', funcs)


def _regions(words, skip):
    """Runs of the file that read as code: [(first word, end word)]. skip: word indexes already known."""
    ok_cache = {}

    def ok(w):
        if w not in ok_cache:
            i = mips.decode(w)
            ok_cache[w] = i is not None and not mips.unlikely(i)
        return ok_cache[w]
    returns = [n for n, w in enumerate(words) if w == JR_RA and n not in skip]
    out = []
    for n in returns:
        if out and n < out[-1][1]:
            continue
        lo = n
        while lo > 0 and lo - 1 not in skip and ok(words[lo - 1]) and not (words[lo - 1] == 0 and words[max(lo - 4, 0):lo] == (0,) * 4):
            lo -= 1
            if out and lo <= out[-1][1]:
                break
        hi, last = n + 2, n + 2
        while hi < len(words) and hi not in skip and ok(words[hi]) and hi - last < 0x1000 and words[hi:hi + 4] != (0,) * 4:
            if words[hi] == JR_RA:
                last = hi + 2
            hi += 1
        while lo < n and words[lo] == 0:
            lo += 1
        if out and lo <= out[-1][1]:
            out[-1] = (out[-1][0], max(last, out[-1][1]))
        else:
            out.append((lo, last))
    return [(a, b) for a, b in out if b - a >= 4]


def _starts(words, a, b):
    """Word indexes in [a, b) where a function may start: the first word, and what follows a return."""
    out, n = [a], a
    while n < b:
        if words[n] == JR_RA:
            n += 2
            while n < b and words[n] == 0:
                n += 1
            if n < b:
                out.append(n)
        else:
            n += 1
    return out


def place_overlays(words, skip, known=()):
    """[(first word, end word, address of the first)] and what stayed without an address, by counting where calls
    land. known: address ranges [(start, end)] whose calls are explained already."""
    placed, unplaced = [], []
    for a, b in _regions(words, skip):
        starts = _starts(words, a, b)
        calls = [(n, 0x80000000 | (words[n] & 0x3FFFFFF) << 2) for n in range(a, b) if words[n] >> 26 == 3]
        votes = collections.defaultdict(set)
        start_list = starts
        for n, t in calls:
            for p in start_list:
                if abs(p - n) * 4 <= MAX_REACH:
                    votes[t - p * 4].add(t)      # address minus place in the file
        good = [s for s, ts in votes.items() if len(ts) >= MIN_CALLS and not s & 3]
        good.sort(key=lambda s: -len(votes[s]))
        # which shift explains each function's calls
        bounds = starts + [b]
        owner = [None] * len(starts)
        start_set = set(starts)
        by_func = [[] for _ in starts]
        k = 0
        for n, t in calls:
            while bounds[k + 1] <= n:
                k += 1
            by_func[k].append(t)
        for s in good[:64]:
            hits = [k for k, ts in enumerate(by_func) if owner[k] is None and any((t - s) % 4 == 0 and (t - s) // 4 in start_set for t in ts)]
            targets = {(t - s) // 4 for k in hits for t in by_func[k]} & start_set
            hit_starts = set(hits) | {starts.index(t) for t in targets}
            if len({t for k in hits for t in by_func[k] if (t - s) // 4 in start_set}) < MIN_CALLS:
                continue
            lo, hi = min(hit_starts), max(hit_starts)
            if any(o is not None for o in owner[lo:hi + 1]):
                continue
            # Calls that land inside must land on starts. Not every start follows a return, so some miss; at a wrong
            # address about one in a hundred would hit.
            inside = [t for k in range(lo, hi + 1) for t in by_func[k] if s + bounds[lo] * 4 <= t < s + bounds[hi + 1] * 4]
            exact = sum((t - s) // 4 in start_set for t in inside)
            base = s + bounds[lo] * 4
            if not inside or exact < (0.6 if len(targets) > MIN_CALLS else 0.95) * len(inside) or not 0x80000000 <= base < 0x80800000:
                continue
            for k in range(lo, hi + 1):
                owner[k] = s
        # functions before, after and between: they belong to a neighbour only when nothing speaks against it
        for order in (range(1, len(owner)), range(len(owner) - 2, -1, -1)):
            step = -1 if order.step > 0 else 1
            for k in order:
                s = owner[k + step]
                if owner[k] is not None or s is None:
                    continue
                other = next((owner[j] for j in (range(k + 1, len(owner)) if step < 0 else range(k - 1, -1, -1)) if owner[j] is not None), None)
                if other not in (None, s):
                    continue                 # between two pieces: can't tell which one's it is
                if all(not (s + bounds[k] * 4 <= t < s + bounds[k + 1] * 4) or (t - s) // 4 in start_set for t in by_func[k]):
                    owner[k] = s
        k = 0
        while k < len(owner):
            e = k
            while e + 1 < len(owner) and owner[e + 1] == owner[k]:
                e += 1
            if owner[k] is None:
                unplaced.append((bounds[k], bounds[e + 1]))
            else:
                placed.append((bounds[k], bounds[e + 1], owner[k] + bounds[k] * 4))
            k = e + 1
    return placed, unplaced


def _inner_calls(code):
    """The entries of a piece: its first word and every place inside that one of its calls names."""
    out = {code.base: 'start of the piece'}
    for w in code.words:
        t = 0x80000000 | (w & 0x3FFFFFF) << 2
        if w >> 26 == 3 and t in code:
            out[t] = 'call'
    return out


def find(rom, loads=()):
    """(pieces, unplaced [(rom, size)]) of a rom.Rom."""
    words = struct.unpack(f'>{len(rom.data) // 4}I', rom.data)
    pieces, skip = [], set(range(rom_file.CODE_START // 4))
    boot = boot_piece(rom)
    if boot:
        pieces.append(boot)
        delta = boot.rom - boot.base
        for f in boot.functions.values():
            skip.update((a + delta) // 4 for a in f.insns)
    for load in loads:
        off, vram, size = load['rom'], load['vram'] & 0xFFFFFFFF, load['size'] & ~3
        if off < rom_file.CODE_START or off + size > len(rom.data) or off & 3 or size < 8 or not 0x80000000 <= vram < 0xF0000000:
            continue
        code = mips.Code(rom.data[off:off + size], vram)
        entries = {e & 0xFFFFFFFF: 'seen while playing' for e in load.get('entries', ())}
        if JR_RA in code.words:
            entries.update(_inner_calls(code))
        funcs = {a: f for a, f in mips.find_functions(code, entries).items() if len(f.insns) > 1}
        if funcs:
            p = Piece(off, vram, rom.data[off:off + size], 'seen while playing', funcs)
            pieces.append(p)
            skip.update(range(off // 4, (off + size) // 4))
    placed, unplaced = place_overlays(words, skip)
    for a, b, base in placed:
        # What follows the code in the file is most likely its data: switch tables are read from there.
        data = rom.data[a * 4:min([c * 4 for c, _, _ in placed if c >= b] + [b * 4 + MAX_DATA])]
        code = mips.Code(data, base)
        funcs = mips.find_functions(code, _inner_calls(mips.Code(data[:(b - a) * 4], base)), stop=base + (b - a) * 4)
        if funcs:
            pieces.append(Piece(a * 4, base, data, 'placed by its own calls', funcs))
    return pieces, [(a * 4, (b - a) * 4) for a, b in unplaced]


def to_map(rom, pieces, unplaced):
    out = []
    for p in pieces:
        out.append({'rom': p.rom + p.start - p.base, 'vram': p.start, 'size': p.end - p.start, 'how': p.how,
                    'sha1': hashlib.sha1(p.bytes()).hexdigest(),
                    'functions': [{'at': s, 'size': f.end - f.start, 'by': f.why} for s, f in sorted(p.functions.items())],
                    'unknown_jumps': sorted(a for f in p.functions.values() for a in f.unknown_jumps)})
    return {'version': MAP_VERSION, 'rom_sha1': rom.sha1, 'pieces': out, 'unplaced': [{'rom': a, 'size': n} for a, n in unplaced]}


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument('game')
    p.add_argument('--out', help='write the map there')
    p.add_argument('--loads', help='a recording of what the game loaded')
    a = p.parse_args()
    try:
        rom = rom_file.load(a.game)
    except rom_file.NotARom as e:
        sys.exit(f'{os.path.basename(a.game)}: {e}')
    loads = json.load(open(a.loads, encoding='utf-8')) if a.loads else ()
    pieces, unplaced = find(rom, loads)
    for q in pieces:
        print(f'{q.start:08X}..{q.end:08X}  file {q.rom + q.start - q.base:07X}  {len(q.functions):5} functions  {q.how}')
    if unplaced:
        print(f'{len(unplaced)} more runs of code without a known address ({sum(n for _, n in unplaced)} bytes)')
    if a.out:
        with open(a.out, 'w', encoding='utf-8', newline='\n') as f:
            json.dump(to_map(rom, pieces, unplaced), f, indent=1)
            f.write('\n')


if __name__ == '__main__':
    main()
