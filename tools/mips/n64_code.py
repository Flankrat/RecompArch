#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Finds the pieces of code in an N64 cartridge file, and the addresses they run at.

A game loads many pieces of code to the same address one after another (requirement 7), and the file says
nowhere what they are. So: code is searched for in the whole file; each piece's address is worked out from
its own calls, which only fit at one address; and each piece is searched for functions by itself, with the
piece that is always there at hand. DESIGN.md has the reasons.

  found = Cartridge(image, records).find()
  found.pieces      [CodePiece], in file order; .program is its N64Program
  found.homeless    [(file offset, bytes)]: code whose address nobody knows. Normal, never an error (requirement 8)
  found.refused     [(record, why)]
  found.complete    False when a limit was reached (n64_finder.py) and functions are missing
  found.start_known False when no code was found at the start address the header gives

A record says that `size` bytes from a file offset were loaded at an address, as noted while playing.

How sure an address is: `how` and `assumed` name the parts that have theirs only because of what lies next to them. That
list isn't complete. Calls can fit a wrong address by accident, and then nothing is listed: a part that isn't listed
isn't proven for that reason. A small piece straight behind a large first one is the likeliest to go wrong. Only a record settles it.

  python n64_code.py game.z64 [--loaded 9E000:80280000:14]... [--json]
"""
import argparse
import array
import bisect
import collections
import json
import math
import os
import sys

if __package__ in (None, ''):
    sys.path.insert(0, os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
    from mips import flow, isa, vr4300
    from mips.n64_finder import N64Program, RAM, RETURN, looks_written
else:
    from . import flow, isa, vr4300
    from .n64_finder import N64Program, RAM, RETURN, looks_written

FIRST = 0x1000                 # the file offset loaded at the start address
AT_START = 1 << 20             # and how much of the file is loaded there before the game runs
MANY_ZEROS = 16                # words: more than a linker leaves between two functions
ANOTHER_LOAD = 256             # words, all the same: more than lies between two parts of what is loaded together
FRAME = 0x27BD8000, 0x67BD8000 # addiu / daddiu sp, sp, -n
PAIRS = 3000000                # pairs of a call target and a start that are looked at for one area, at most
STATES = 4000000               # and pairs of a call and a proposed address when it is divided
ASSUMED = 'what lies next to it (assumed)'     # .how of code whose address nothing in the file proves
NOT_ALL = ('What is listed as assumed has nothing to prove its address. The list is not complete: '
           'an address that is not listed is not proven for that reason.')
SURELY = 0.01                  # how much more certain the calls must be to refuse a record than to place a piece
Record = collections.namedtuple('Record', 'offset address size')


def in_order(image):
    """(the image with the most significant byte first, how it was stored). The first byte of a cartridge is 80;
    copying devices stored the bytes of each half word, or of each word, the other way round."""
    head = image[:4]
    if head[1:2] == b'\x80' and head[:1] != b'\x80':
        out = bytearray(image)
        out[::2], out[1::2] = image[1::2], image[::2]
        return bytes(out), 'half words swapped'
    if head[3:4] == b'\x80' and head[:1] != b'\x80':
        out = bytearray(image)
        for n in range(4):
            out[n::4] = image[3 - n::4]
        return bytes(out), 'words swapped'
    return image, 'big-endian'


class Area:
    """A run of words in the file that are all code: [lo, hi)."""

    def __init__(self, lo, hi):
        self.lo, self.hi = lo, hi
        self.shift = None      # address minus file offset
        self.how = ''


class CodePiece:
    def __init__(self, offset, address, program, how):
        self.offset, self.address, self.program, self.how = offset, address, program, how
        self.assumed = []      # [(file offset, bytes)]: parts with this address only because of what lies next to them (NOT_ALL)

    @property
    def shift(self):
        return self.address - self.offset

    @property
    def functions(self):
        return self.program.functions

    @property
    def code_end(self):
        return self.program.code_end


class Cartridge:
    def __init__(self, image, records=()):
        self.image, self.order = in_order(bytes(image[:len(image) & ~3]))
        self.start = int.from_bytes(self.image[8:12], 'big')
        self.records = [Record(*r) for r in records]
        self.pieces, self.homeless, self.refused = [], [], []
        self._known = {}
        self._starts = {}
        self.stopped = []      # [(file offset, bytes)]: code in which a limit was reached before any function was found
        self._judged = {}      # number of a record -> why it was refused (None: it is good)
        self._ends = {}        # number of a record -> where its piece ends, if before the record does
        self._used = set()     # numbers of the records that placed something
        self._always = None    # (first address, end, shift) of the code that is always there, top bits left out
        self._functions = frozenset()       # where functions can start in it
        self._exchanged = None # the first address at which another piece takes the place of the first one's end

    def word(self, offset):
        return int.from_bytes(self.image[offset:offset + 4], 'big')

    def insn(self, offset):
        """The word at offset if a compiler may have written it, else None (targets are relative to 0)."""
        w = self.word(offset)
        if w not in self._known:
            i = isa.decode(w, vr4300.VR4300)
            self._known[w] = i if looks_written(i) else None
        return self._known[w]

    # ---- where code is ----
    def areas(self):
        """What the header's address points at, whatever it is; then every return is looked up, and the code around it."""
        out, at = self._start_area(), FIRST
        needle = RETURN.to_bytes(4, 'big')
        while True:
            at = self.image.find(needle, at)
            if at < 0:
                return out
            if at & 3:
                at += 1
                continue
            if out and at < out[-1].hi:
                at = out[-1].hi
                continue
            lo = self._grow(at, -4, out[-1].hi if out else FIRST)
            hi = self._grow(at + 8, 4, len(self.image))
            out.append(Area(lo, max(hi, at + 8)))
            at = out[-1].hi

    def _start_area(self):
        """The start code often never returns, so no return leads to it."""
        hi = self._grow(FIRST, 4, len(self.image)) if len(self.image) > FIRST else FIRST
        return [Area(FIRST, hi)] if hi > FIRST else []

    def _start_leads_to(self, most=64):
        """The addresses the start code calls or jumps to, without the top four bits: also through a register it has
        just filled."""
        out, regs, last = set(), {}, None
        for at in range(FIRST, min(FIRST + 4 * most, len(self.image)), 4):
            i = self.insn(at)
            if i is None:
                break
            if i.flow in ('call', 'jump'):
                out.add((i.word & 0x3FFFFFF) << 2)
            elif i.flow in ('jump_reg', 'call_reg') and i.rs in regs:
                out.add(regs[i.rs] & 0xFFFFFFF)
            elif i.op == 'lui':
                regs[i.rt] = i.uimm << 16
            elif i.op in ('addiu', 'daddiu', 'ori') and i.rs in regs:
                regs[i.rt] = regs[i.rs] + (i.uimm if i.op == 'ori' else i.imm)
            else:
                for n in range(1, 32):
                    if i.writes >> n & 1:
                        regs.pop(n, None)
            if last is not None and last.flow in ('jump', 'jump_reg') or i.flow == 'eret':
                break
            last = i
        return out

    def _another_load(self, lo, hi):
        """Whether the gap [lo, hi) between two pieces of code says that they aren't loaded together."""
        same = 0
        for at in range(lo + 4, hi, 4):
            same = same + 1 if self.word(at) == self.word(at - 4) else 0
            if same >= ANOTHER_LOAD - 1:
                return True
        return False

    def _grow(self, at, step, limit):
        """The last place from `at` on (in steps of 4 forwards or backwards) that still belongs to it."""
        zeros, good = 0, at
        while at != limit:
            here = at if step > 0 else at - 4
            if not 0 <= here < len(self.image):
                break
            if self.word(here) == 0:
                zeros += 1
                if zeros >= MANY_ZEROS:
                    break
            elif self.insn(here) is None:
                past = self._filler(here, step)
                if past is None:
                    break
                at = past
                continue
            else:
                zeros = 0
                good = at + step
            at += step
        return good

    def _filler(self, here, step):
        """Up to three equal words that are no instruction, between a function's end and a multiple of 16."""
        w = self.word(here)
        lo = here
        while lo > FIRST and self.word(lo - 4) == w and here - lo <= 12:
            lo -= 4
        hi = here
        while hi < len(self.image) and self.word(hi) == w and hi - lo <= 12:
            hi += 4
        if hi & 15 or hi - lo > 12 or self._ends_at(lo) is None:
            return None
        return hi if step > 0 else lo

    def _ends_at(self, offset):
        """The offset if a function can end right before it (a jump that doesn't come back, its slot)."""
        i = self.insn(offset - 8) if offset - 8 >= FIRST else None
        e = self.insn(offset - 4) if offset - 4 >= FIRST else None
        return offset if i and i.flow in ('jump', 'jump_reg') or e and e.flow == 'eret' else None

    # ---- at which address ----
    def _evidence(self, lo, hi):
        """(places where a function can start, [(place, call target)], [(place, jump target)])."""
        starts, calls, jumps, fresh = set(), [], [], True
        slot = False
        for at in range(lo, hi, 4):
            i = self.insn(at)
            w = self.word(at)
            if fresh and w and i is not None:
                starts.add(at)
                fresh = False
            if w & 0xFFFF8000 in FRAME:
                starts.add(at)
            if slot:
                fresh, slot = True, False
            if i is None:
                continue
            if i.flow == 'call':
                calls.append((at, (w & 0x3FFFFFF) << 2))
            elif i.flow == 'jump':
                jumps.append((at, (w & 0x3FFFFFF) << 2))
                slot = True
            elif i.flow == 'jump_reg':
                slot = True
            elif i.flow == 'eret':
                fresh = True
        return starts, calls, jumps

    @staticmethod
    def _fits(shift, area, starts, targets):
        """(targets at a place where a function can start, targets elsewhere in the area)."""
        hits = misses = 0
        for t in targets:
            at = t - shift
            if at in starts:
                hits += 1
            elif area[0] <= at < area[1]:
                misses += 1
        return hits, misses

    def _own_function(self, shift, area, starts, frames, jumps):
        """(jumps that stay in their own function, jumps that leave it for a function's start or for
        somewhere outside, jumps into the middle of another): J inside a function holds an address too, and
        J is a call in the last line. A function is taken to reach from one stack frame to the next."""
        stay = leave = 0
        for at, t in jumps:
            n = bisect.bisect_right(frames, at)
            lo = frames[n - 1] if n else 0
            hi = frames[n] if n < len(frames) else len(self.image)
            if lo <= t - shift < hi:
                stay += 1
            elif t - shift in starts or not area[0] <= t - shift < area[1]:
                leave += 1
        return stay, leave, len(jumps) - stay - leave

    def _proposals(self, starts, targets, most):
        """[(votes, shift)], the most often proposed first. Memory stays bounded: with many pairs only the
        remainders are counted at first, and then the shifts whose remainder came often."""
        few = targets[::len(targets) * len(starts) // PAIRS + 1]
        few = few if len(few) > 100 else targets[::len(targets) // 100 + 1]
        some = sorted(starts)
        some = some[::len(some) * len(few) // PAIRS + 1]
        pairs = len(few) * len(some)
        if pairs <= PAIRS // 10:
            votes = collections.Counter(t - s for t in few for s in some)
        else:
            size = 1 << 20
            counts = array.array('I', bytes(4 * size))
            for t in few:
                for s in some:
                    counts[t - s >> 2 & size - 1] += 1
            enough = max(2, sorted(counts, reverse=True)[4 * most])
            votes = collections.Counter()
            for t in few:
                for s in some:
                    if counts[t - s >> 2 & size - 1] >= enough:
                        votes[t - s] += 1
                if len(votes) > PAIRS // 10:
                    votes = collections.Counter({s: n for s, n in votes.items() if n > 1})
        return [(n, s) for s, n in votes.most_common(most)]

    def _over_main(self, lo, hi, shift):
        """Whether this address lies in the code that is always there. What stands behind the first piece in the file may
        be the first of several that take turns there, so its end can be taken; that needs more proof than usual."""
        return bool(self._always and lo + shift < self._always[1] and self._always[0] < hi + shift
                    and shift != self._always[2])

    def _foreign(self, targets):
        """Without the calls that hit a function of the code that is always there: they say nothing about where the
        caller is. (One that hits none counts: it may be meant for something else that is loaded there.)"""
        return [t for t in targets if t not in self._functions]

    def _vote(self, area, starts, targets, jumps, first=None, sure=1.0):
        """The shift (address minus file offset, without the top four bits) nearly all of the call targets
        and jumps agree on, or None. `first`: a proposal to weigh with the others. `sure`: how much less likely than usual
        an accident has to be."""
        targets = self._foreign(sorted(set(targets)))
        votes = self._proposals(starts, targets, 3000)
        best = [s for _, s in (votes[:8] if votes and votes[0][0] > 4 else votes)]
        frames = sorted(s for s in starts if self.word(s) & 0xFFFF8000 in FRAME and self._after_end(s))
        jumps = jumps[::len(jumps) // 300 + 1]
        if first is not None and first not in best:
            best.append(first)
        judged = []
        for shift in best:
            hits, misses = self._fits(shift, area, starts, targets)
            if self._over_main(*area, shift) and not (
                    area[0] + shift > self._always[0] and hits > 2 * misses
                    and self._no_accident(area, starts, targets, hits, misses, SURELY)):
                continue
            stay, leave, wrong = self._own_function(shift, area, starts, frames, jumps)
            judged.append((hits - 2 * misses - wrong, stay, shift, hits, misses, leave + wrong))
        judged.sort(reverse=True)
        if not judged:
            return None
        score, stay, shift, hits, misses, gone = judged[0]
        second = max(judged[1][0], 0) if len(judged) > 1 else 0
        if score < 1 or score < 2 * second:
            return None
        # Jumps inside functions say about where the area lies (a few hundred bytes further they still fit),
        # calls say exactly where. One call is enough only when the jumps leave no other choice.
        if stay >= 10 and gone * 20 <= len(jumps) and not misses:
            return shift
        return shift if self._no_accident(area, starts, targets, hits, misses, sure) else None

    @staticmethod
    def _no_accident(area, starts, targets, hits, misses, sure=1.0):
        """Calls into other pieces hit starts of this one by accident at some address or other: with 20
        functions and 20 targets two hits are normal and three not rare. How many of all addresses would
        show so many hits by accident? Must be far below one."""
        step = 16 if len({t & 15 for t in targets}) == 1 else 4
        rest = collections.Counter(s & 15 for s in starts).most_common(1)[0][1] if step == 16 else len(starts)
        length = area[1] - area[0]
        chance = min(1, rest * step / length)       # that a target anywhere in the area is a start
        most = max(bisect.bisect_left(targets, t + length) - n for n, t in enumerate(targets))
        # only addresses at which that many targets lie in the area at all
        addresses, done = 0, -length
        for low, high in zip(targets, targets[max(hits, 1) - 1:]):
            lo, hi = max(done, high - length), low
            if lo < hi:
                addresses, done = addresses + (hi - lo) / step, hi
        addresses = max(addresses, 1)
        # the binomial distribution's upper end, by logarithms (thousands of hits are possible)
        if chance >= 1:
            return False
        logs = [math.lgamma(most + 1) - math.lgamma(k + 1) - math.lgamma(most - k + 1)
                + k * math.log(chance) + (most - k) * math.log1p(-chance) for k in range(hits, most + 1)]
        top = max(logs, default=0)
        accident = math.log(addresses) + top + math.log(sum(math.exp(x - top) for x in logs) or 1)
        return accident < math.log(sure * (0.001 if misses or hits < len(targets) else 0.01))

    def _place(self, area, first=None):
        """Finds the area's address, or addresses when several pieces lie end to end; [Area]."""
        evidence = self._evidence(area.lo, area.hi)
        out = []
        for lo, hi, one in self._divide(area, evidence, first):
            a = Area(lo, hi)
            starts = {s for s in evidence[0] if lo <= s < hi} if one else evidence[0]
            calls, jumps = ([x for x in some if lo <= x[0] < hi] for some in evidence[1:])
            a.shift = self._vote((lo, hi), starts, [t for _, t in calls], jumps, first if lo == area.lo else None)
            if a.shift is not None:
                a.how = 'its calls'
            if out and a.shift is None and out[-1].shift is None:
                out[-1].hi = hi
            else:
                out.append(a)
        return out

    def _divide(self, area, evidence, first, depth=0):
        """Pieces that lie end to end: [(lo, hi, whether it is a part)]. Every call votes for the addresses
        at which its target is a start. Going through the calls in file order, staying at one address costs
        nothing and changing to another costs as much as three calls that fit; the cheapest way is taken."""
        whole = [(area.lo, area.hi, depth > 0)]
        starts, calls, jumps = evidence
        calls = [c for c in calls if c[1] not in self._functions]
        if len(calls) < 6 or len(starts) < 4:
            return whole
        most = max(16, min(400, STATES // len(calls)))
        shifts = [s for n, s in self._proposals(starts, sorted({t for _, t in calls}), most) if n > 1]
        if first is not None and first not in shifts:
            shifts.append(first)
        if len(shifts) < 2:
            return whole
        # (calls into the piece at the start of the file fit from everywhere. Its address is the one the first calls
        # agree on: what comes behind it may have more calls)
        main = None
        if area.lo == FIRST:
            main = max(shifts, key=lambda s: (sum(.75 ** n for n, (_, t) in enumerate(calls[:40]) if t - s in starts), s == first))
        # (they fit nearly as well for a piece behind it, so the way has to begin with the first one)
        value = [0.0 if main in (None, s) else -3.0 for s in shifts]
        came = []       # came: (the best before the call, the proposals reached from it as bits)
        for at, t in calls:
            top = max(value)
            back = value.index(top)
            ways, common = 0, main is not None and t - main in starts
            for k, s in enumerate(shifts):
                if value[k] < top - 3:
                    value[k] = top - 3
                    ways |= 1 << k
                x = t - s
                if x in starts:
                    value[k] += 1
                elif common:
                    value[k] += 0.9
                elif area.lo <= x < area.hi:
                    value[k] -= 1.5
            came.append((back, ways))
        k = value.index(max(value))
        way = []
        for back, ways in reversed(came):
            way.append(k)
            if ways >> k & 1:
                k = back
        way.reverse()
        runs = []                       # [shift, places that belong to it: calls that fit and what they call]
        for (at, t), k in zip(calls, way):
            if not runs or runs[-1][0] != shifts[k]:
                runs.append([shifts[k], [], []])
            x = t - shifts[k]
            if x in starts:
                runs[-1][1].append(at)
                runs[-1][2].append(x)
        runs = [r for r in runs if len(r[1]) >= 3]
        cuts = [area.lo]
        for one, two in zip(runs, runs[1:]):
            # (a call or two next to the border can fit the other piece by accident)
            lower, upper = max(one[1][-3], cuts[-1]), two[1][2]
            cuts.append(self._cut(starts, calls, jumps, lower, upper, one[0], two[0]))
        cuts.append(area.hi)
        return [(a, b, True) for a, b in zip(cuts, cuts[1:]) if a < b] if len(cuts) > 2 else whole

    def _cut(self, starts, calls, jumps, lower, upper, one, two):
        """Where, between the last call of one piece and the first of the next, the border is: calls and
        jumps inside functions fit on their own side only; then a multiple of 16 in the file and in memory, after zeros or at
        a round address, is most likely. (Functions right at the border without calls may end up on the wrong side.)"""
        between = sorted(s for s in starts if lower < s <= upper and self._after_end(s))
        if not between:
            return upper
        near = [(at, t) for at, t in jumps if lower - 0x1000 < at < upper + 0x1000]
        around = [(at, t) for at, t in calls if lower - 0x1000 < at < upper + 0x1000]

        def fits(cut):
            return sum(abs(t - (one if at < cut else two) - at) < 0x1000 for at, t in near) \
                + sum(t - one in starts and t - one < cut if at < cut else t - two in starts and t - two >= cut
                      for at, t in around)

        def likely(s):
            address = s + two & 0xFFFFFFF
            return fits(s), not (s | address) & 15, address & -address, self.word(s - 4) == 0, -s
        return max(between, key=likely)

    def _after_end(self, offset):
        while self.word(offset - 4) == 0 and self._ends_at(offset) is None and offset > FIRST:
            offset -= 4
        return self._ends_at(offset) is not None

    # ---- records ----
    # What was seen while playing is stronger than anything worked out from the file, so records come before
    # the votes: each is judged by the code between its own borders only, then the areas are cut at the borders
    # of the good ones, and the votes are only about what is left.
    def _judge_records(self, raw, only=None):
        """Sorts the records that touch these areas (of them only those that touch `only`; for raw = None, all that
        are left) into good and refused."""
        for n, r in enumerate(self.records):
            if n in self._judged:
                continue
            why = self._impossible(r)
            if not why:
                touched = [a for a in ([only] if only else raw or ()) if a.lo < r.offset + r.size and r.offset < a.hi]
                if raw is not None and not touched:
                    continue
                why = self._contradicts(n, raw or ())
            self._judged[n] = why

    @staticmethod
    def _shift(r):
        address = r.address & 0x1FFFFFFF | 0x80000000 if r.address >> 30 == 2 else r.address
        return address - r.offset

    def _contradicts(self, n, raw):
        """Why the calls in the recorded bytes speak against record n, or None. Calls and starts outside its borders
        belong to other pieces and say nothing about this one. A load is often rounded up and brings the beginning of
        what follows: where another record begins, or the calls stop fitting, the piece ends."""
        r = self.records[n]
        end = r.offset + r.size
        nearest = min((q.offset for q in self.records if r.offset < q.offset < end and self._shift(q) != self._shift(r)
                       and not self._impossible(q)), default=end)
        for stop in (nearest, end):
            around, seen = (r.offset, stop), (set(), [], [])
            for a in raw:
                if a.lo < stop and r.offset < a.hi:
                    for all_, some in zip(seen, self._evidence(max(a.lo, r.offset), min(a.hi, stop))):
                        all_.update(some) if all_ is seen[0] else all_.extend(some)
            starts, calls, jumps = seen
            if calls and starts:
                break
        else:
            return None
        shift = self._shift(r) & 0xFFFFFFF
        targets = {t for _, t in calls}
        hits, misses = self._fits(shift, around, starts, targets)
        other = None
        if misses <= hits:
            other = self._vote(around, starts, targets, jumps, shift, SURELY)
            if other is None or not other - shift & 0xFFFFFFF or self._fits(other, around, starts, targets)[0] <= 2 * hits:
                return None
        score = best = last = 0
        for at, t in calls:
            if t - shift in starts:
                score += 1
            elif around[0] <= t - shift < around[1]:
                score -= 2
            if score > best:
                best, last = score, at
        behind = [s for s in starts if s > last and self._after_end(s)] if best >= 3 else ()
        if behind:                      # (three calls more that fit than that don't: the beginning is right)
            self._ends[n] = min(behind)
            return None
        return 'the calls in the code there fit another address'

    def _end(self, n):
        return self._ends.get(n, self.records[n].offset + self.records[n].size)

    def _place_with_records(self, area, first=None):
        """_place, for an area cut at the borders of the records that were found good."""
        good = [(n, r) for n, r in enumerate(self.records)
                if self._judged.get(n, '') is None and r.offset < area.hi and area.lo < self._end(n)]
        if not good:
            return self._place(area, first)
        cuts = {area.lo, area.hi}
        for n, r in good:
            cuts |= {x for x in (r.offset, self._end(n)) if area.lo < x < area.hi}
        cuts = sorted(cuts)
        parts = []                          # [lo, hi, record's shift or None]
        for lo, hi in zip(cuts, cuts[1:]):
            over = [(n, r) for n, r in good if r.offset <= lo and hi <= self._end(n)]
            shift = None
            if over:
                n, r = self._best(over, lo, hi)
                self._used.add(n)
                shift = self._shift(r)
            elif not any(self.word(at) and self.insn(at) for at in range(lo, hi, 4)):
                continue                    # zeros between two records
            if parts and shift is not None and parts[-1][1:] == [lo, shift]:
                parts[-1][1] = hi           # one piece loaded in several goes
            else:
                parts.append([lo, hi, shift])
        out = []
        for lo, hi, shift in parts:
            if shift is None:
                out += self._place(Area(lo, hi), first if lo == area.lo else None)
                continue
            a = Area(lo, hi)
            starts, calls, jumps = self._evidence(lo, hi)
            by_calls = self._vote((lo, hi), starts, [t for _, t in calls], jumps) if calls and starts else None
            a.shift = shift
            a.how = 'its calls and a record' if by_calls is not None and not by_calls - shift & 0xFFFFFFF else 'a record'
            out.append(a)
        self._next_to_records(out)
        return out

    def _best(self, over, lo, hi):
        """Of several records for the same bytes: one the calls there allow, then the one that begins last (a load
        is rounded up at its end, not at its start), then the one the calls fit best."""
        if len(over) == 1:
            return over[0]
        targets = {t for _, t in self._evidence(lo, hi)[1]}

        def rank(x):
            n, r = x
            around = r.offset, r.offset + r.size
            hits, misses = self._fits(self._shift(r) & 0xFFFFFFF, around, self._evidence(*around)[0], targets)
            return misses <= hits, r.offset, hits - 2 * misses, -r.size, -n
        return max(over, key=rank)

    def _next_to_records(self, areas):
        """What touches a recorded part and calls into it, or is called at the same address by its own calls,
        is the rest of the same piece: a record needn't cover all of it."""
        for order in (areas, areas[::-1]):
            for one, two in zip(order, order[1:]):
                if not one.how.endswith('record') or two.how.endswith('record') or max(one.lo, two.lo) != min(one.hi, two.hi):
                    continue
                if two.shift is None:
                    lo, hi = min(one.lo, two.lo), max(one.hi, two.hi)
                    there = self._evidence(lo, hi)[0]
                    targets = self._foreign(sorted({t for _, t in self._evidence(two.lo, two.hi)[1]}))
                    if not self._fits(one.shift & 0xFFFFFFF, (lo, hi), there, targets)[0] \
                            or not self._agrees(two, one.shift, (lo, hi), there):
                        continue
                elif one.shift - two.shift & 0xFFFFFFF:
                    continue
                two.shift, two.how = one.shift, 'its calls and a record'    # (the top four bits come from the record)

    def _impossible(self, r):
        if r.offset < FIRST or r.size <= 0:
            return 'no code can be loaded from there'
        if r.offset + r.size > len(self.image):
            return 'beyond the end of the file'
        if r.offset & 3 or r.address & 3:
            return 'not a multiple of 4'
        if r.address >> 30 == 2:
            if (r.address & 0x1FFFFFFF) + r.size > RAM[1] - RAM[0]:
                return 'beyond the memory'
        elif not 0x10000 <= r.address <= 0xFFFFFFFF - r.size:
            return 'no program runs at the lowest addresses'       # (kept free to catch empty pointers)
        return None

    # ---- all of it ----
    def find(self):
        areas = []
        header = (self.start & 0xFFFFFFF) - FIRST
        main = None
        raw = self.areas()
        together = self._loaded_together(raw)       # so many of them are loaded at the start, by the gaps between them
        for n, a in enumerate(raw):
            if n < 2:       # (first those of the first piece: with its addresses known the others are judged better)
                self._judge_records(raw, None if n else a)
            areas += self._place_with_records(a, header if a.lo == FIRST else
                                              main.shift & 0xFFFFFFF if main and n < together else None)
            if a.lo == FIRST:
                main = areas[0]
                if main.shift is None:
                    main.shift, main.how = self._start_shift(raw[1:together], header)
                areas = self._always_there(areas, main)
            if main and n == together - 1 > 0:
                self._beside(areas, main)
                areas = self._always_there(areas, main)
        if main:
            self._called_parts(areas, main)
            self._beside(areas, main)
        self._judge_records(None)
        for n, r in enumerate(self.records):
            why = self._judged[n]
            if why:
                self.refused.append((r, why))
            elif n not in self._used and any(a.lo < r.offset + r.size and r.offset < a.hi for a in raw):
                self.refused.append((r, 'other records of the same bytes fit better'))
        self._between(areas)

        groups = []                  # neighbours with the same shift are one piece, data in between included
        for a in areas:
            if a.shift is None or not self._in_memory(a):
                self.homeless.append((a.lo, a.hi - a.lo))
                groups.append(None)
            elif groups and groups[-1] and groups[-1][-1].shift == a.shift:
                groups[-1].append(a)
            else:
                groups.append([a])
        ends = [a.lo for a in areas]
        todo = []
        for g in groups:
            if g:
                n = bisect.bisect_right(ends, g[-1].lo)
                after = ends[n] if n < len(ends) else len(self.image)
                if g[-1].how == 'a record':
                    after = g[-1].hi
                todo.append((g, after))
        first = None
        if main and main.shift is not None:
            here = main.lo + main.shift
            self._exchanged = min((g[0].lo + g[0].shift for g, _ in todo if main not in g and g[0].lo + g[0].shift > here), default=None)
        every = self._all_calls(areas)
        for g, end in sorted(todo, key=lambda x: main not in x[0]):
            piece = self._piece(g, end if main not in g else min(end, FIRST + AT_START), main in g, first)
            if piece:
                piece.assumed = self._assumed(g, every, main in g)
                self.pieces.append(piece)
                if main in g:
                    first = piece
            else:
                self.homeless += [(a.lo, a.hi - a.lo) for a in g]
        if first:
            self._calls_into(first)
        self.pieces.sort(key=lambda p: p.offset)
        self.homeless.sort()
        return self

    def _all_calls(self, areas):
        """[(call target, where the caller's own area lies in memory: from, to)], by target; without the top four bits."""
        out = []
        for a in areas:
            if a.shift is not None:
                shift = a.shift & 0xFFFFFFF
                out += [(t, a.lo + shift, a.hi + shift) for t in {t for _, t in self._evidence(a.lo, a.hi)[1]}]
        return sorted(out)

    def _assumed(self, group, every, is_main):
        """The parts of a piece that no record, no call that fits and no start address says anything about: they have its
        address only because they lie next to the rest. [(file offset, bytes)], whole functions. `every`: _all_calls."""
        out = []
        if all(a.how.endswith('record') or a.how == ASSUMED for a in group):
            return [(a.lo, a.hi - a.lo) for a in group if a.how == ASSUMED]
        evidence = [self._evidence(a.lo, a.hi) for a in group]
        there = set().union(*(e[0] for e in evidence))
        for a, (starts, calls, _) in zip(group, evidence):
            if a.how.endswith('record'):
                continue
            lo, first, last = a.lo, None, None
            if a.how != ASSUMED:
                shift = a.shift & 0xFFFFFFF
                around = group[0].lo, group[-1].hi
                # the stretch in which most calls fit; where others that don't fit come behind it (or before it), its last
                # (or first) two may fit by accident
                points = [1 if t - shift in there else -2 if around[0] <= t - shift < around[1] else 0 for _, t in calls]
                score = best = begin = lo_call = hi_call = 0
                for n, x in enumerate(points):
                    if score <= 0:
                        score, begin = 0, n
                    score += x
                    if score > best:
                        best, lo_call, hi_call = score, begin, n + 1
                seen = [c for c, x in zip(calls[lo_call:hi_call], points[lo_call:hi_call]) if x > 0]
                seen = seen[2 if -2 in points[:lo_call] else 0:len(seen) - (2 if -2 in points[hi_call:] else 0)]
                seen = [x for at, t in seen for x in (at, t - shift) if a.lo <= x < a.hi]
                # called from elsewhere, but not at an address the caller has itself
                here = every[bisect.bisect_left(every, (a.lo + shift,)):bisect.bisect_left(every, (a.hi + shift,))]
                seen += [t - shift for t, lo_, hi_ in here if t - shift in starts and not lo_ <= t < hi_]
                if is_main and a.lo == FIRST and shift == (self.start & 0xFFFFFFF) - FIRST:
                    seen.append(FIRST)
                first, last = min(seen, default=None), max(seen, default=None)
            if last is None:
                out.append((lo, a.hi - lo))
                continue
            borders = sorted(s for s in starts if self._after_end(s))
            n = bisect.bisect_right(borders, first)
            if n and borders[n - 1] > lo:
                out.append((lo, borders[n - 1] - lo))
            n = bisect.bisect_right(borders, last)
            if n < len(borders):
                out.append((borders[n], a.hi - borders[n]))
        return out

    def _loaded_together(self, raw):
        for n in range(1, len(raw)):
            if raw[n].hi > FIRST + AT_START or self._another_load(raw[n - 1].hi, raw[n].lo):
                return n
        return len(raw)

    def _start_shift(self, behind, header):
        """The start code's own calls and jumps don't place it. The header does, unless the code behind it runs at
        another address and that is where the start code leads (some headers are wrong)."""
        leads = self._start_leads_to()
        for a in behind if leads else ():
            shift = next((b.shift for b in self._place(a, header) if b.shift is not None), None)
            if shift is None:
                continue
            starts = self._evidence(a.lo, a.hi)[0]
            if any(t - shift in starts for t in leads) and not any(t - header in starts for t in leads):
                return shift, 'its calls'
            break
        return header, 'the header'

    def _always_there(self, areas, main):
        """Notes what is always in memory; places again what was placed before that was known."""
        end = main.hi
        for before, b in zip(areas, areas[1:]):
            if b.shift is None or b.shift - main.shift & 0xFFFFFFF or before.hi != b.lo and self._another_load(before.hi, b.lo):
                break
            end = b.hi
        shift = main.shift & 0xFFFFFFF
        known = main.lo + shift, end + shift, shift
        if known == self._always:
            return areas
        self._always = known
        self._functions = {s + shift for s in self._evidence(main.lo, end)[0]}
        out = []
        for b in areas:
            again = b.shift is not None and b.lo >= end and not b.how.endswith('record')
            out += self._place(b) if again else [b]
        return out

    def _beside(self, areas, main):
        """What lies next to code of the first piece, with no gap that means another load, was loaded with it, unless
        its own calls speak against that."""
        n = 0
        while n < len(areas):
            k = n + 1
            while k < len(areas) and areas[k].hi <= FIRST + AT_START and not self._another_load(areas[k - 1].hi, areas[k].lo):
                k += 1
            some, n = areas[n:k], k
            around, there, known = (some[0].lo, some[-1].hi), None, False
            for a in some:
                if a.shift is not None:
                    known = not a.shift - main.shift & 0xFFFFFFF
                elif known:
                    there = self._evidence(*around)[0] if there is None else there
                    known = self._agrees(a, main.shift, around, there, 1)
                    if known:
                        a.shift, a.how = main.shift, ASSUMED

    @staticmethod
    def _in_memory(a):
        """Calls don't say the top four bits of an address: it is taken for ordinary memory if it fits there.
        Otherwise it is code that runs mapped, and only a record can tell the rest."""
        if a.how.endswith('record'):
            return True
        if 0 <= a.lo + a.shift and a.hi + a.shift <= RAM[1] - RAM[0]:
            a.shift += RAM[0]
            return True
        return False

    def _called_parts(self, areas, main):
        """Code in what is loaded at the start, after data and without calls of its own: a call from known code
        that hits one of its functions places it."""
        leads = self._start_leads_to()
        targets = leads | {t for a in areas if a.shift is not None for _, t in self._evidence(a.lo, a.hi)[1]}
        ordered = sorted(targets)
        for a in areas:
            if a.shift is None and a.hi <= FIRST + AT_START:
                starts = self._evidence(a.lo, a.hi)[0]
                here = ordered[bisect.bisect_left(ordered, a.lo + main.shift):bisect.bisect_left(ordered, a.hi + main.shift)]
                hits, misses = self._fits(main.shift, (a.lo, a.hi), starts, here)
                led = any(t - (main.shift & 0xFFFFFFF) in starts for t in leads)
                if hits > 2 * misses and (led or self._agrees(a, main.shift, (a.lo, a.hi), starts)):
                    a.shift, a.how = main.shift, 'calls from other code'

    def _agrees(self, a, shift, around, there, odd=0):
        """Whether the area's own calls and jumps allow this address. `around`, `there`: the piece it would belong
        to and the starts in it. Calls to somewhere else entirely, and none that fits: they allow nothing.
        `odd`: so many jumps, and calls to where no memory is, prove nothing: the last word of a text in front of the
        code can look like one."""
        starts, calls, jumps = self._evidence(a.lo, a.hi)
        every = sorted({t for _, t in calls})
        targets = self._foreign(every)
        into_main = len(every) - len(targets)
        nowhere = [t for t in targets if t >= RAM[1] - RAM[0]]
        if len(nowhere) <= odd:
            targets = [t for t in targets if t not in nowhere]
        hits, misses = self._fits(shift & 0xFFFFFFF, around, there, targets)
        if self._always:            # (not every function of the first piece can be seen before it is followed)
            misses -= min(misses, into_main // 10)
            targets = [t for t in targets if not self._always[0] <= t < self._always[1]] if not misses else targets
        frames = sorted(s for s in starts if self.word(s) & 0xFFFF8000 in FRAME and self._after_end(s))
        stay, leave, wrong = self._own_function(shift & 0xFFFFFFF, (a.lo, a.hi), starts, frames, jumps)
        return (not targets or hits > 2 * misses) and stay + odd >= leave + wrong

    def _between(self, areas):
        """Code between two parts of one piece belongs to it, if its own calls don't say otherwise."""
        after, following = None, [None] * len(areas)
        for n in range(len(areas) - 1, -1, -1):
            following[n] = after
            after = areas[n] if areas[n].shift is not None else after
        before = None
        for n, a in enumerate(areas):
            if a.shift is not None:
                before = a
            elif before and following[n] and before.shift == following[n].shift:
                around, there = (before.lo, following[n].hi), set()
                for x in (before, a, following[n]):
                    if (x.lo, x.hi) not in self._starts:
                        self._starts[x.lo, x.hi] = self._evidence(x.lo, x.hi)[0]
                    there |= self._starts[x.lo, x.hi]
                if self._agrees(a, before.shift, around, there):
                    a.shift, a.how = before.shift, ASSUMED

    def _piece(self, group, end, is_main, first):
        lo, shift = group[0].lo, group[0].shift
        data = self.image[lo:max(end, group[-1].hi)]
        elsewhere = None
        if first:
            known, span = first.program, (first.address, min(first.code_end, self._exchanged or first.code_end))

            def elsewhere(t):
                return known.good(t) if span[0] <= t < span[1] else None
            elsewhere.known = known, *span      # (for tools/blood_mips.py)
        prog = N64Program(vr4300.VR4300, [flow.Piece(lo + shift, data)], [FIRST + shift] if is_main else [],
                          elsewhere).find()
        if not prog.functions:
            if not prog.complete:
                self.stopped.append((lo, group[-1].hi - lo))
            return None
        at = prog.functions[0].start
        return CodePiece(at - shift, at, prog, group[0].how)

    @property
    def complete(self):
        """False when a limit was reached in one of the pieces: functions are missing from it."""
        return all(p.program.complete for p in self.pieces) and not self.stopped

    @property
    def start_known(self):
        """Whether there is code where the header says that the program starts."""
        return any(b.start - p.shift == FIRST for p in self.pieces if p.offset == FIRST for f in p.functions[:1]
                   for b in f.blocks.values())

    def _calls_into(self, first):
        """Functions of the first piece that only the others call."""
        prog = first.program
        known = {f.start for f in prog.functions}
        lo, hi = first.address, min(first.code_end, self._exchanged or first.code_end)
        new = {t for p in self.pieces if p is not first for b in p.program.bodies.values()
               for t in b.calls.values() if t is not None and lo <= t < hi and t not in known and prog.good(t)}
        if new:
            first.program = N64Program(prog.variant, prog.pieces, prog.entries + sorted(new)).find()

    def report(self):
        """Everything found, as plain numbers and lists."""
        out = {'complete': self.complete, 'assumed_is_complete': False, 'about_assumed': NOT_ALL, 'start': hex(self.start), 'code_at_the_start': self.start_known, 'stopped_at_a_limit': [[hex(o), n] for o, n in self.stopped],
               'pieces': [], 'code_without_address': [[hex(o), n] for o, n in self.homeless],
               'refused_records': [[hex(r.offset), hex(r.address), r.size, why] for r, why in self.refused]}
        for p in self.pieces:
            owner = {b.insns[-2].pc: f.start for f in p.functions for b in f.blocks.values() if b.kind == 'jump_reg'}
            out['pieces'].append({
                'file': hex(p.offset), 'address': hex(p.address), 'known_from': p.how, 'assumed': [[hex(o), n] for o, n in p.assumed], 'code_ends': hex(p.code_end),
                'complete': p.program.complete, 'functions_too_long': [hex(a) for a in sorted(set(p.program.too_long))],
                'functions': [[hex(a), b - a] for a, b in map(p.program.span, p.functions)],
                'jump_tables': [{'at': hex(t.at), 'in_function': hex(owner[jr]), 'targets': [hex(x) for x in t.targets],
                                 'length_proven': t.proven} for jr, t in p.program.tables.items()],
                'unknown_jumps': [hex(a) for a in p.program.unknown_jumps]})
        return out


def read_record(text):
    try:
        return Record(*(int(v, 16) for v in text.split(':')))
    except (ValueError, TypeError):
        raise argparse.ArgumentTypeError(f'{text!r} is not offset:address:size, all hexadecimal') from None


def main(argv=None):
    p = argparse.ArgumentParser(description='Finds the pieces of code in an N64 cartridge file (big-endian, .z64).', epilog=NOT_ALL)
    p.add_argument('file')
    p.add_argument('--loaded', action='append', default=[], type=read_record, metavar='OFFSET:ADDRESS:SIZE',
                   help='these bytes of the file were loaded at this address (hexadecimal; may be repeated)')
    p.add_argument('--json', action='store_true', help='print everything found')
    a = p.parse_args(argv)
    with open(a.file, 'rb') as f:
        found = Cartridge(f.read(), a.loaded).find()
    if a.json:
        print(json.dumps(found.report(), indent=1))
        return
    if not found.start_known:
        print(f'no code found at the start address {found.start:08x}')
    for q in found.pieces:
        print(f'file {q.offset:x} -> {q.address:08x}..{q.code_end:08x}: {len(q.functions)} functions, '
              f'{len(q.program.tables)} jump tables, {len(q.program.unknown_jumps)} jumps to unknown places '
              f'(address from {q.how})')
        for offset, size in q.assumed:
            if q.how != ASSUMED:
                print(f'  file {offset:x}: {size} bytes have this address only because of {ASSUMED}')
        if not q.program.complete:
            print('  not complete: a limit was reached, so functions are missing here'
                  + ''.join(f'; {a:08x} takes too many steps' for a in sorted(set(q.program.too_long))))
    for offset, size in found.stopped:
        print(f'file {offset:x}: not complete: a limit was reached before any function was found in {size} bytes')
    for offset, size in found.homeless:
        print(f'file {offset:x}: {size} bytes of code, address unknown')
    for r, why in found.refused:
        print(f'record {r.offset:x}:{r.address:x}:{r.size:x} not used: {why}')
    if found.pieces:
        print(NOT_ALL)


if __name__ == '__main__':
    main()
