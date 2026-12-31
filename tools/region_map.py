# SPDX-License-Identifier: GPL-3.0-or-later
"""Maps addresses from one release of a game's main.dol onto another release of it.

  python tools/region_map.py <game ID>            summary: paired functions, text covered, data shifts
  python tools/region_map.py <game ID> ADDR ...   each reference-release address and where it lands

Another release (say the European or Japanese one next to the USA one) is set side by side
with the reference release, which recipe.json lists first. Comparing them yields three results:

* func_pairs: for each function in one release, its counterpart in the other (exact keeps
  the pairs with code that matches after the addresses in it are masked);
* runs: for each instruction, its counterpart, as stretches of code that align one to one;
* shifts: how far the bss and every data section moved, worked out from the addresses
  identical functions put together through lis + addi/ori/load/store pairs.

The analysis must have written out/<ID>/functions.json for both DOLs.
"""
import bisect
import difflib
import hashlib
import json
import struct
import os
import sys

# (run as a script or imported from elsewhere: tools/ must be importable)
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from dol import Dol                              # noqa: E402
from regions import REFERENCE, by_id             # noqa: E402

# Primary opcodes whose 16-bit immediate can be the low half of an address: addi, addis,
# ori, oris, and every D-form load and store (lwz through stfdu).
ADDR_IMM_OPS = {14, 15, 24, 25} | set(range(32, 56))

# Base registers whose offsets don't move between releases: r1 (stack pointer), r2 and r13
# (the two small-data area bases).
FIXED_BASES = (1, 2, 13)

# Opcodes of the D-form stores (stw, stwu, stb, stbu, sth, sthu, stmw, stfs, stfsu, stfd, stfdu):
# rD is read, not written, so a high half held in it stays.
STORE_OPS = {36, 37, 38, 39, 44, 45, 52, 53, 54, 55}

# The shortest run of matching instructions trusted inside rewritten code.
MIN_RUN = 8

MASK32 = 0xFFFFFFFF


def norm(w):
    """The instruction word w with the parts that differ between releases masked out:
    branch displacements and the immediates that may be address halves."""
    op = w >> 26
    if op == 18:   # b / bl / ba / bla: opcode and the AA/LK bits only
        return w & 0xFC000003
    if op == 16:   # bc: opcode, BO, BI, and AA/LK; the displacement goes
        return w & 0xFFFF0003
    if op in ADDR_IMM_OPS and ((w >> 16) & 31) not in FIXED_BASES:
        return w & 0xFFFF0000   # keep opcode and registers, drop the immediate
    return w


def _norm_masks():
    """What norm keeps of a word, by the word's upper half: it looks at the opcode and rA only."""
    out = []
    for op in range(64):
        ones = [op << 26 | 31 << 21 | ra << 16 | 0xFFFF for ra in range(32)]
        out += [norm(w) | w ^ MASK32 for w in ones] * 32       # (for every rD)
    return out


NORM_MASKS = _norm_masks()
# the same, but the offsets from r2 and r13 go too: each of a disc's programs lays out its small data itself (kinds_of)
_R2_R13 = [op << 10 | rd << 5 | ra for op in ADDR_IMM_OPS for rd in range(32) for ra in (2, 13)]
PROGRAM_MASKS = list(NORM_MASKS)
for _high in _R2_R13:
    PROGRAM_MASKS[_high] = 0xFFFF0000


def load_funcs(path):
    """The (start, end) of every function in a functions.json, in file order."""
    with open(path, encoding='utf-8') as fp:
        return [(f['start'], f['end']) for f in json.load(fp)]


def _masked_words(dol, start, end, masks=NORM_MASKS):
    """The masked instruction words of dol from start up to end, as a tuple."""
    whole = dol.words_at(start, (end - start + 3) // 4) if end > start else ()
    if whole is not None:
        return tuple([w & masks[w >> 16] for w in whole])
    out = []
    for addr in range(start, end, 4):
        w = dol.read32(addr)
        out.append(None if w is None else w & masks[w >> 16])   # (outside any section: kept as a gap marker)
    return tuple(out)


def _sections(dol):
    """(start, end, key) of the DOL's data sections, then its bss (key 'bss') last."""
    secs = [(s.addr, s.end, s.index) for s in dol.data]
    secs.append((dol.bss_addr, dol.bss_addr + dol.bss_size, 'bss'))
    return secs


def _signed_hex(v):
    """A 32-bit value as a signed hex number with an explicit sign (-0x20, +0x1c0)."""
    if v & 0x80000000:
        v -= 1 << 32
    return f'{v:+#x}'


class RegionMap:
    """The map from release a (the first DOL and its functions) to release b.

    a_funcs and b_funcs are lists of (start, end) in address order."""

    def __init__(self, a, a_funcs, b, b_funcs):
        self.a = a
        self.b = b
        self.runs = []        # (a_start, a_end, b_start): code that corresponds word for word
        self.func_pairs = {}  # function start in a -> function start in b
        self.exact = {}       # the pairs whose masked code is the same
        self.shifts = {}      # data section key (Section.index or 'bss') -> 32-bit shift
        self._exact_len = {}  # exact pair's a start -> its length in bytes (for the shift walk)
        self._a_sections = _sections(a)
        self._align_functions(a_funcs, b_funcs)
        self._derive_section_moves()

    # ------------------------------------------------------------------ code

    def _align_functions(self, a_funcs, b_funcs):
        """Pairs functions by their masked code, then lines up the code of the rest."""
        a_code = [_masked_words(self.a, s, e) for s, e in a_funcs]
        b_code = [_masked_words(self.b, s, e) for s, e in b_funcs]
        sm = difflib.SequenceMatcher(None, a_code, b_code, autojunk=False)
        rewritten = []   # (a functions, b functions) of each 'replace' block
        for tag, i1, i2, j1, j2 in sm.get_opcodes():
            if tag == 'equal':
                # same code: each pair is a run, a pair, and an exact pair
                for (sa, ea), (sb, _) in zip(a_funcs[i1:i2], b_funcs[j1:j2]):
                    self.runs.append((sa, ea, sb))
                    self.func_pairs[sa] = sb
                    self.exact[sa] = sb
                    self._exact_len[sa] = ea - sa
            elif tag == 'replace':
                # changed code: line it up instruction by instruction over the whole block
                fa, fb = a_funcs[i1:i2], b_funcs[j1:j2]
                rewritten.append((fa, fb))
                self._pair_matching_runs(fa[0][0], fa[-1][1], fb[0][0], fb[-1][1])
            # ('insert' / 'delete': functions only one release has)
        self.runs.sort()
        self._run_starts = [r[0] for r in self.runs]
        # a changed function whose first instruction lands on the start of one of the
        # block's b functions is that function
        for fa, fb in rewritten:
            b_starts = {s for s, _ in fb}
            for sa, _ in fa:
                sb = self.map_code(sa)
                if sb is not None and sb in b_starts:
                    self.func_pairs[sa] = sb

    def _pair_matching_runs(self, a_start, a_end, b_start, b_end):
        """Adds the runs of MIN_RUN or more matching masked instructions between two stretches."""
        wa = _masked_words(self.a, a_start, a_end)
        wb = _masked_words(self.b, b_start, b_end)
        sm = difflib.SequenceMatcher(None, wa, wb, autojunk=False)
        for tag, i1, i2, j1, _ in sm.get_opcodes():
            if tag == 'equal' and i2 - i1 >= MIN_RUN:
                self.runs.append((a_start + 4 * i1, a_start + 4 * i2, b_start + 4 * j1))

    def map_code(self, addr):
        """The instruction in b that corresponds to addr in a, or None."""
        k = bisect.bisect_right(self._run_starts, addr) - 1   # last run starting at or before addr
        if k < 0:
            return None
        a_start, a_end, b_start = self.runs[k]
        if addr < a_end:
            return b_start + (addr - a_start)
        return None

    def map_func(self, addr):
        """The start in b of the function that starts at addr in a, or None."""
        function_pairs = self.func_pairs
        if addr not in function_pairs:
            return None
        return function_pairs[addr]

    # ------------------------------------------------------------------ data

    def section_key(self, addr):
        """The key of a's data section (or 'bss') holding addr, or None. The real data
        sections are searched before the bss, which encloses the small-data sections."""
        for start, end, key in self._a_sections:
            if start <= addr < end:
                return key
        return None

    def _derive_section_moves(self):
        """Learns how far each data section moved from the addresses built in exact pairs."""
        counts = {}     # section key -> {difference: number of examples}, in first-seen order
        examples = {}   # section key -> [(a address, difference)] in the order seen
        for fa, fb in self.exact.items():
            upper = {}   # register -> high half it holds in (a, b), this function only
            for wa, wb in zip(self._words(self.a, fa, self._exact_len[fa]), self._words(self.b, fb, self._exact_len[fa])):
                op = wa >> 26
                # (nothing to follow until a lis)
                if op != 15 and not upper:
                    continue
                rd = (wa >> 21) & 31
                ra = (wa >> 16) & 31
                # lis rD, hi: remember the high half in both releases
                if op == 15 and ra == 0:
                    upper[rd] = (wa & 0xFFFF) << 16, (wb & 0xFFFF) << 16
                    continue
                # an address formed from a remembered high half and a low 16-bit immediate
                if ra in upper and op in ADDR_IMM_OPS and ra not in FIXED_BASES:
                    lo_a, lo_b = wa & 0xFFFF, wb & 0xFFFF
                    if op not in (24, 25):   # (ori/oris take it unsigned, the rest signed)
                        lo_a = lo_a - 0x10000 if lo_a & 0x8000 else lo_a
                        lo_b = lo_b - 0x10000 if lo_b & 0x8000 else lo_b
                    addr_a = (upper[ra][0] + lo_a) & MASK32
                    addr_b = (upper[ra][1] + lo_b) & MASK32
                    key = self.section_key(addr_a)
                    if key is not None:
                        diff = (addr_b - addr_a) & MASK32
                        per = counts.setdefault(key, {})
                        per[diff] = per.get(diff, 0) + 1
                        examples.setdefault(key, []).append((addr_a, diff))
                # a load/store with update writes the address back to rA
                if 32 <= op <= 55 and op & 1:
                    upper.pop(ra, None)
                # anything else that writes rD replaces what it held
                if rd in upper and op not in STORE_OPS and op != 15:
                    upper.pop(rd, None)
        for key, per in counts.items():
            self.shifts[key] = self._pick_shift(key, per, examples[key])
        # sections no address pointed into: same-sized sections at the same position move
        # by the difference of their starts
        for (sa, ea, ka), (sb, eb, _) in zip(self._a_sections, _sections(self.b)):
            if ka not in self.shifts and ea - sa == eb - sb:
                self.shifts[ka] = (sb - sa) & MASK32

    @staticmethod
    def _words(dol, start, size):
        """The words of size bytes of code from start on (None for one no section holds)."""
        whole = dol.words_at(start, (size + 3) // 4)
        return whole if whole is not None else [dol.read32(a) for a in range(start, start + size, 4)]

    @staticmethod
    def _pick_shift(key, per, examples):
        """The shift of one section from its differences {difference: count}."""
        cands = [d for d in per if d] or [0]
        best = cands[0]
        for d in cands[1:]:
            if per.get(d, 0) > per.get(best, 0):   # (a tie keeps the one seen first)
                best = d
        # a few changed functions in a modded disc must not move a section that stayed
        if best and per.get(0, 0) > 10 * per[best]:
            best = 0
        others = [d for d in per if d not in (best, 0)]
        if others:
            bad = sum(per[d] for d in others)
            total = sum(per.values())
            odd = [f'{a:08X} {d:08X}' for a, d in examples if d in others][:5]
            facts = (f'section {key}: {bad} of {total} addresses disagree with shift {best:08X} '
                     f'(for example {", ".join(odd)})')
            if bad * 50 > total:
                raise RuntimeError(f'no consistent shift for data {facts}')
            print(f'warning: ignored for data {facts}', file=sys.stderr)
        return best

    def map_data(self, addr):
        """addr in a's data or bss moved by its section's shift, or None."""
        key = self.section_key(addr)
        if key is None or key not in self.shifts:
            return None
        return (addr + self.shifts[key]) & MASK32

    def map(self, addr):
        """Any address of a in b: code by instruction, low memory as is, data by its section."""
        if self.a.is_text(addr):
            return self.map_code(addr)
        if addr < 0x80004000:   # (low memory holds the OS globals, which main.dol does not contain)
            return addr
        return self.map_data(addr)


def kinds_of(dol, funcs, fewest=8):
    """{code but for what may be an address or an offset into the small data: [starts of the functions with it]}. Two of a kind can be
    made of different numbers all the same: what they share is only that one text can serve both (tools/recomp.py Generator.merge).
    fewest: words; a shorter function saves nothing."""
    kinds = {}
    for start, end in funcs:
        if end - start >= 4 * fewest:
            code = _masked_words(dol, start, end, PROGRAM_MASKS)
            if None not in code:
                kinds.setdefault(hashlib.sha1(struct.pack(f'>{len(code)}I', *code)).digest(), []).append(start)
    return kinds


def same_functions(ours, theirs):
    """{function start: start in the other program} from two kinds_of(). Where both have as many of a kind: the first with the first and
    so on. Else the one behind a function that has found its partner with the one behind that partner, and the others in order: any
    two of a kind can share a text, but the closer it is to the truth, the more of their callers call the same function by name."""
    pairs = {x: y for code, starts in ours.items() if len(theirs.get(code, ())) == len(starts) for x, y in zip(starts, theirs[code])}
    left = {code: starts for code, starts in ours.items() if code in theirs and starts[0] not in pairs}
    if left:
        kind, taken = {s: code for code, starts in theirs.items() for s in starts}, set(pairs.values())
        mine, others = sorted(s for starts in ours.values() for s in starts), sorted(kind)
        behind, its_kind = dict(zip(others, others[1:])), {s: code for code, starts in left.items() for s in starts}
        for before, start in zip(mine, mine[1:]):
            other = behind.get(pairs.get(before))
            if start in its_kind and other not in taken and kind.get(other) == its_kind[start]:
                pairs[start] = other
                taken.add(other)
        for code, starts in left.items():
            pairs.update(zip([s for s in starts if s not in pairs], [s for s in theirs[code] if s not in taken]))
    return pairs


def shift_order(shifts):
    """The (key, shift) items in the order the summary prints them: by the text of the
    whole pair, so ('bss', ...) comes before (7, ...) and (107, ...) before (7, ...)."""
    return sorted(shifts.items(), key=str)


def load(region):
    """Builds the reference-to-region RegionMap; each of the two releases needs its DOL and functions.json."""
    return RegionMap(Dol(REFERENCE.dol()), load_funcs(REFERENCE.out('functions.json')),
                     Dol(region.dol()), load_funcs(region.out('functions.json')))


def main():
    args = sys.argv[1:]
    if not args or args[0] in ('-h', '--help'):
        print(__doc__)
        return
    region = by_id(args[0])
    m = load(region)
    if len(args) > 1:
        # each given address and its counterpart
        for x in args[1:]:
            a = int(x, 16)
            b = m.map(a)
            print(f'{a:08x} -> ' + (f'{b:08x}' if b is not None else 'no counterpart'))
        return
    # the summary: functions paired, share of the reference text lined up, data shifts
    total_ref = len(load_funcs(REFERENCE.out('functions.json')))
    covered = sum(e - s for s, e, _ in m.runs)
    text = sum(s.size for s in m.a.text)
    print(f'matched {len(m.func_pairs)} functions out of {total_ref} in the reference release; '
          f'runs cover {100.0 * covered / text:.2f}% of its code')
    for key, shift in shift_order(m.shifts):
        print(f'  data {key}: shift {_signed_hex(shift)}')


if __name__ == '__main__':
    main()
