# SPDX-License-Identifier: GPL-3.0-or-later
"""Behaviour tests for tools/analyze.py (unit C1c), written from SPEC-C1c.md (v2) alone.

Run in the repo:  python -m unittest discover -s tools/tests -v   (whole suite, as CI does)
              or  python tools/tests/test_analyze_c1c.py          (this file alone)
Env:   C1C_TOOLS  folder holding the analyze.py to test (default: the repo's tools/ folder)
       C1C_HUB    optional hub folder: enables the real-game totals test (spec 4.2)
       C1C_KEEP   set to 1 to keep the c1c-run-* folders the command-line tests make under the
                  system temporary folder (by default each is removed after its test)
Test names carry the spec ids: test_B17_*, test_E3_*, test_T9_*.  Synthetic inputs only.
"""
import contextlib
import io
import json
import os
import random
import re
import shutil
import struct
import subprocess
import sys
import tempfile
import unittest

HERE = os.path.dirname(os.path.abspath(__file__))
F_DIR = os.path.dirname(HERE)       # the repo's tools/ folder
TOOLS = os.path.abspath(os.environ.get('C1C_TOOLS') or F_DIR)
sys.path.insert(0, TOOLS)
import analyze                                  # noqa: E402
from dol import Dol, Section                    # noqa: E402
from rso import Image                           # noqa: E402

SCRATCH = tempfile.gettempdir()   # one c1c-run-* folder per command-line test, removed afterwards
BASE = 0x80004000
TBL = 0x80100000
M32 = 0xFFFFFFFF


# --------------------------------------------------------------------------- encoder
def _D(op, rt, ra, imm):
    return (op << 26) | (rt << 21) | (ra << 16) | (imm & 0xFFFF)


def _X(xo, rt, ra, rb, rc=0):
    return (31 << 26) | (rt << 21) | (ra << 16) | (rb << 11) | (xo << 1) | rc


def li(rd, imm):
    return _D(14, rd, 0, imm)


def lis(rd, imm):
    return _D(15, rd, 0, imm)


def addi(rd, ra, imm):
    return _D(14, rd, ra, imm)


def ori(ra, rs, imm):
    return _D(24, rs, ra, imm)


def cmplwi(ra, imm, crf=0, l=0):
    return (10 << 26) | (crf << 23) | (l << 21) | (ra << 16) | (imm & 0xFFFF)


def lwzx(rd, ra, rb):
    return _X(23, rd, ra, rb)


def mtspr(spr, rs):
    return (31 << 26) | (rs << 21) | ((spr & 31) << 16) | (((spr >> 5) & 31) << 11) | (467 << 1)


def mfspr(rd, spr):
    return (31 << 26) | (rd << 21) | ((spr & 31) << 16) | (((spr >> 5) & 31) << 11) | (339 << 1)


def mtctr(rs):
    return mtspr(9, rs)


def mtlr(rs):
    return mtspr(8, rs)


def mflr(rd):
    return mfspr(rd, 8)


def mr(ra, rs):
    return _X(444, rs, ra, rs)


def slwi(ra, rs, n):
    return (21 << 26) | (rs << 21) | (ra << 16) | (n << 11) | ((31 - n) << 1)


def stwu(rs, ra, d):
    return _D(37, rs, ra, d)


def bclr(bo, bi=0, lk=0):
    return (19 << 26) | (bo << 21) | (bi << 16) | (16 << 1) | lk


def bcctr(bo, bi=0, lk=0):
    return (19 << 26) | (bo << 21) | (bi << 16) | (528 << 1) | lk


NOP = ori(0, 0, 0)
BLR = 0x4E800020
BCTR = 0x4E800420
RFI = 0x4C000064
LI1 = li(3, 1)


def _off(here, target, aa, bits):
    off = (target if aa else target - here) & M32
    if off & 0x80000000:
        off -= 1 << 32
    assert off % 4 == 0 and -(1 << (bits - 1)) <= off < (1 << (bits - 1)), (hex(here), hex(target))
    return off


def enc_b(here, target, lk=0, aa=0):
    return (18 << 26) | (_off(here, target, aa, 26) & 0x03FFFFFC) | (aa << 1) | lk


def enc_bc(here, bo, bi, target, lk=0, aa=0):
    return (16 << 26) | (bo << 21) | (bi << 16) | (_off(here, target, aa, 16) & 0xFFFC) | (aa << 1) | lk


def ha_lo(addr):
    lo = addr & 0xFFFF
    if lo >= 0x8000:
        lo -= 0x10000
    return ((addr - lo) >> 16) & 0xFFFF, lo


def tbl_pre(reg=3, addr=TBL):
    hi, lo = ha_lo(addr)
    return [lis(reg, hi), addi(reg, reg, lo)]


class Asm:
    """A growing list of words at consecutive addresses from base."""

    def __init__(self, base=BASE):
        self.base = base
        self.w = []

    @property
    def here(self):
        return self.base + 4 * len(self.w)

    def emit(self, *ws):
        a = self.here
        self.w.extend(x & M32 for x in ws)
        return a

    def patch(self, addr, word):
        self.w[(addr - self.base) // 4] = word & M32

    def b(self, t):
        return self.emit(enc_b(self.here, t))

    def bl(self, t):
        return self.emit(enc_b(self.here, t, lk=1))

    def bc(self, bo, bi, t, lk=0):
        return self.emit(enc_bc(self.here, bo, bi, t, lk))

    def bytes(self):
        return b''.join(struct.pack('>I', x) for x in self.w)


def wbytes(words):
    return b''.join(struct.pack('>I', x & M32) for x in words)


def tsec(a, idx=1):
    return Section('text', idx, 0, a.base, a.bytes())


def dsec(addr, words, idx=2):
    return Section('data', idx, 0, addr, wbytes(words))


def image(a, *datasecs):
    return Image(tsec(a), list(datasecs))


class Prog:
    """A free-form program object with Dol's interface (any text list order, recording read32)."""

    def __init__(self, text, data=(), entry=None):
        self.text = list(text)
        self.data = list(data)
        self.sections = self.text + self.data
        self.entry = self.text[0].addr if entry is None else entry
        self.reads = []

    def section_at(self, addr):
        holders = [sec for sec in self.sections if sec.addr <= addr < sec.end]
        return holders[0] if holders else None

    def read32(self, addr):
        self.reads.append(addr)
        holder = self.section_at(addr)
        return None if holder is None else struct.unpack_from('>I', holder.data, addr - holder.addr)[0]

    def words(self, sec):
        return struct.unpack_from('>%dI' % (sec.size // 4), sec.data, 0)


def make_dol(text, data=(), entry=None):
    """DOL file bytes. text: [(addr, bytes)] (<= 7), data: [(addr, bytes)] (<= 11)."""
    hdr = bytearray(0x100)
    body = bytearray()
    state = {'off': 0x100}

    def put(slot, addr, blob):
        struct.pack_into('>I', hdr, slot * 4, state['off'])
        struct.pack_into('>I', hdr, 0x48 + slot * 4, addr)
        struct.pack_into('>I', hdr, 0x90 + slot * 4, len(blob))
        pad = (-len(blob)) % 0x20
        body.extend(blob + b'\0' * pad)
        state['off'] += len(blob) + pad

    for i, (a, b) in enumerate(text):
        put(i, a, b)
    for j, (a, b) in enumerate(data):
        put(7 + j, a, b)
    struct.pack_into('>III', hdr, 0xD8, 0, 0, text[0][0] if entry is None else entry)
    return bytes(hdr) + bytes(body)


def make_sel(exports):
    """A .sel file with the given exports [(name, value, section index)]."""
    nsec, sec_table, exp_off = 3, 0x60, 0x80
    names_off = exp_off + 16 * len(exports)
    names = bytearray()
    rels = []
    for n, _, _ in exports:
        rels.append(len(names))
        names += n.encode('utf-8') + b'\0'
    buf = bytearray(names_off + len(names))
    struct.pack_into('>8I', buf, 0, 0, 0, nsec, sec_table, 0, 0, 0, 0)
    struct.pack_into('>3I', buf, 0x40, exp_off, 16 * len(exports), names_off)
    for i in range(nsec):
        struct.pack_into('>2I', buf, sec_table + 8 * i, 0x1000 * i, 0x100)
    for i, (_, v, s) in enumerate(exports):
        struct.pack_into('>4I', buf, exp_off + 16 * i, rels[i], v, s, 0)
    buf[names_off:] = names
    return bytes(buf)


# --------------------------------------------------------------------------- helpers
def run(prog, seeds=(), log=None):
    # the plain cutting rules alone; what CodeFinder adds to them: test_code_finder.py
    return analyze.find_functions(prog, seeds, log, analysis_class=analyze.BoundaryAnalysis)


def rng(funcs):
    return [(f.start, f.end) for f in funcs]


def jts(funcs):
    return [f.to_json().get('jt') for f in funcs]


def has_count(msg, n):
    return re.search(r'(?<![\w.])%d(?![\w.])' % n, msg) is not None


class Sw:
    """A switch function: [pre][tail] bctr, then ncases of (li; blr). Table at tbl_addr."""

    def __init__(self, pre=None, tail=None, ncases=2, tbl=None, tbl_addr=TBL, bctr=BCTR,
                 post=(), base=BASE, extra_data=(), prefix=()):
        a = Asm(base)
        for w in prefix:
            a.emit(w)
        self.F = a.here
        for w in (tbl_pre() if pre is None else pre):
            a.emit(w)
        for w in ([slwi(4, 4, 2), lwzx(5, 3, 4), mtctr(5)] if tail is None else tail):
            a.emit(w)
        self.x = a.emit(bctr)
        self.cases = []
        for k in range(ncases):
            self.cases.append(a.emit(li(3, k + 1)))
            a.emit(BLR)
        self.end = a.here
        for w in post:
            a.emit(w)
        self.asm = a
        self.table = self.cases if tbl is None else (tbl(self.cases) if callable(tbl) else list(tbl))
        self.img = image(a, dsec(tbl_addr, self.table), *extra_data)

    def run(self, seeds=(), log=None):
        return run(self.img, seeds, log)

    def first_jt(self):
        _, fs = self.run()
        return fs[0].to_json().get('jt')

    def found(self):
        """Expected output of the first function when the table is found."""
        return {str(self.x): list(self.cases)}


def e1_prog(mf=None, second=None):
    a = Asm()
    a.emit(stwu(1, 1, -16))
    a.bl(BASE + 0x10)
    a.emit(0x4229D5E5, 0x12345678)
    a.emit(mflr(25) if mf is None else mf)
    a.emit(BLR)
    a.emit(stwu(1, 1, -16) if second is None else second)
    a.emit(BLR)
    return image(a)


def e3_prog(table=None, count=True, extra=None):
    """The E3 program: cmplwi r4,2; bgt 402C; lis/addi; slwi; lwzx; mtctr; bctr; cases."""
    a = Asm()
    a.emit(cmplwi(4, 2) if count else NOP)
    a.bc(12, 1, BASE + 0x2C)
    a.emit(*tbl_pre())
    a.emit(slwi(4, 4, 2), lwzx(5, 3, 4), mtctr(5), BCTR)
    a.emit(li(3, 1), BLR, li(3, 2), BLR, NOP)
    t = [BASE + 0x20, BASE + 0x28, BASE + 0x20, BASE + 0x24] if table is None else table
    if extra:
        return image(a, dsec(TBL, t), dsec(0x80200000, extra, 3))
    return image(a, dsec(TBL, t))


def e7_prog():
    a = Asm()
    a.emit(BLR, li(3, 1), BLR, 0, li(3, 2), BLR)
    a.b(BASE + 0x20)                 # at 4018
    a.emit(li(3, 3), BLR)
    a.bl(BASE)                       # at 4024
    a.emit(li(3, 4), BLR, NOP, li(3, 5), BLR)
    ptrs = [BASE + 4, BASE + 0x10, BASE + 0x1C, BASE + 0x28, BASE + 0x34, BASE, BASE + 6]
    return image(a, dsec(TBL, ptrs))


E7_FINAL = [(BASE + o, BASE + e) for o, e in
            [(0, 4), (4, 0xC), (0x10, 0x18), (0x18, 0x1C), (0x1C, 0x20), (0x20, 0x24),
             (0x24, 0x30), (0x30, 0x3C)]]


def e10_prog(bcl=False):
    a = Asm()
    a.emit(li(3, 1), BLR, li(3, 2), li(3, 3), BLR)
    if bcl:
        a.emit(enc_bc(a.here, 20, 0, BASE + 0xC, lk=1))
    else:
        a.b(BASE + 0xC)
    return image(a)


def e8_prog(second_base):
    """Spec E8 (the spec's 7F000000 is out of branch range of 80004010, so 7FF00000 is used)."""
    a1 = Asm(BASE)
    a1.emit(li(3, 1), BLR, li(3, 2), BLR)
    a1.b(second_base + 4)
    a1.emit(BLR)
    a2 = Asm(second_base)
    a2.emit(li(3, 1), li(3, 2), BLR)
    return Prog([tsec(a1, 1), tsec(a2, 2)], [], entry=BASE)


def e11_prog():
    a = Asm()
    a.emit(cmplwi(3, 2))
    a.bc(12, 1, BASE + 0x24)
    a.emit(slwi(3, 3, 2), lwzx(3, 17, 3), mtctr(3), BCTR)
    a.emit(li(3, 1))
    a.b(BASE + 0x24)
    a.emit(li(3, 2), BLR)
    return image(a)


def getpc_prog(d, mf=None):
    """bl to C+d (d bytes ahead), d/4-1 nops of inline data, then mflr r25; blr."""
    a = Asm()
    a.bl(BASE + d)
    a.emit(*([NOP] * (d // 4 - 1)))
    a.emit(mflr(25) if mf is None else mf, BLR)
    return image(a)



class Base(unittest.TestCase):
    def check(self, prog, expected, seeds=(), log=None):
        an, fs = run(prog, seeds, log)
        self.assertEqual(rng(fs), expected)
        return an, fs

    def logged(self, prog, seeds=()):
        msgs = []
        _, fs = run(prog, seeds, msgs.append)
        return msgs, fs


def S(*pairs):
    """Shorthand: [(offset, end)] from BASE."""
    return [(BASE + a, BASE + b) for a, b in pairs]


# =========================================================================== 1 interface
class TestInterface(Base):
    def test_I_version_is_5(self):
        self.assertEqual(analyze.VERSION, 6)
        self.assertIs(type(analyze.VERSION), int)

    def test_I_terminators(self):
        self.assertEqual(analyze.TERMINATORS, (0x4E800020, 0x4E800420, 0x4C000064))
        self.assertIsInstance(analyze.TERMINATORS, tuple)

    def test_I_returns_pair_words_and_function_objects(self):
        a = Asm()
        a.emit(LI1, BLR, 0, LI1, BLR)
        an, fs = run(image(a), [])
        self.assertIsInstance(fs, list)
        self.assertEqual(an.words, {BASE: LI1, BASE + 4: BLR, BASE + 8: 0, BASE + 12: LI1, BASE + 16: BLR})
        self.assertEqual(an.words.get(0x12345678, 0), 0)
        self.assertEqual(rng(fs), S((0, 8), (12, 20)))
        for f in fs:
            self.assertIs(type(f.start), int)
            self.assertIs(type(f.end), int)
            self.assertGreater(f.end, f.start)
        self.assertEqual(fs[0].to_json(), {'start': BASE, 'end': BASE + 8})
        self.assertEqual(list(fs[1].to_json().keys()), ['start', 'end'])

    def test_I_seeds_positional_any_iterable_and_log_keyword(self):
        prog = e11_prog()
        r1 = rng(analyze.find_functions(prog, [BASE + 0x18, BASE + 0x20])[1])
        r2 = rng(analyze.find_functions(prog, (BASE + 0x18, BASE + 0x20))[1])
        r3 = rng(analyze.find_functions(prog, {BASE + 0x18, BASE + 0x20})[1])
        r4 = rng(analyze.find_functions(prog, iter([BASE + 0x18, BASE + 0x20]), log=lambda m: None)[1])
        self.assertEqual(r1, r2)
        self.assertEqual(r1, r3)
        self.assertEqual(r1, r4)
        self.assertEqual(r1, S((0, 0x18), (0x18, 0x20), (0x20, 0x24), (0x24, 0x28)))

    def test_I_library_never_attaches_names(self):
        for prog in (e7_prog(), e3_prog()):
            _, fs = run(prog, [])
            for f in fs:
                self.assertNotIn('name', f.to_json())

    def test_I_words_covers_every_text_section(self):
        a1 = Asm(BASE)
        a1.emit(LI1, BLR)
        a2 = Asm(BASE + 0x1000)
        a2.emit(NOP, 0, BLR)
        an, _ = run(Prog([tsec(a1, 1), tsec(a2, 2)], entry=BASE), [])
        self.assertEqual(an.words, {BASE: LI1, BASE + 4: BLR, BASE + 0x1000: NOP,
                                    BASE + 0x1004: 0, BASE + 0x1008: BLR})


# =========================================================================== B1-B6
class TestB1toB6(Base):
    def test_B1_every_word_is_a_code_word_including_zero_and_data(self):
        a = Asm()
        a.emit(LI1, 0x12345678, 0, 0xFFFFFFFF, BLR)
        an, fs = run(image(a), [])
        self.assertEqual(an.words, {BASE + 4 * i: w for i, w in enumerate(a.w)})
        self.assertEqual(rng(fs), S((0, 8), (12, 20)))

    def test_B1_text_list_order_decides_overlap_later_wins(self):
        a1 = Asm(BASE)
        a1.emit(LI1, BLR, LI1, BLR)
        a2 = Asm(BASE + 8)
        a2.emit(NOP, NOP, BLR)
        an, _ = run(Prog([tsec(a1, 1), tsec(a2, 2)], entry=BASE), [])
        self.assertEqual(an.words[BASE + 8], NOP)
        self.assertEqual(an.words[BASE + 12], NOP)
        self.assertEqual(an.words[BASE + 16], BLR)
        self.assertEqual(an.words[BASE], LI1)
        self.assertEqual(len(an.words), 5)

    def test_B2_rc_and_oe_bits_do_not_change_identity(self):
        # 'or.' still counts as the mr form (row 3); 'add.' / 'addo.' still count as add (row 7).
        chain = tbl_pre(6) + [NOP] * 30 + [_X(444, 6, 3, 6, rc=1)]
        sw = Sw(pre=chain)
        _, fs = sw.run()
        self.assertEqual(fs[0].to_json()['jt'], sw.found())
        for word in (_X(266, 3, 4, 5, rc=1), _X(266 | 0x200, 3, 4, 5), _X(266 | 0x200, 3, 4, 5, rc=1)):
            sw = Sw(pre=tbl_pre() + [word] + [NOP] * 30)
            self.assertIsNone(sw.first_jt(), hex(word))

    def test_B2_cmpli_any_crf_and_l_bit_gives_the_case_count(self):
        for crf, l in ((0, 0), (3, 0), (0, 1), (7, 1)):
            sw = Sw(pre=[cmplwi(4, 0, crf, l)] + tbl_pre(), tbl=None, ncases=3)
            _, fs = sw.run()
            self.assertEqual(fs[0].to_json()['jt'], {str(sw.x): sw.cases[:1]}, (crf, l))

    def test_B2_reserved_bits_of_blr_are_not_checked(self):
        for w in (BLR | 0x1800, BLR | (3 << 16), BLR | 0x0000F800):
            a = Asm()
            a.emit(LI1, w, LI1, BLR)
            self.check(image(a), S((0, 8), (8, 16)))

    def test_B3_spr_number_is_the_split_field(self):
        # the control: mtctr gives a table; SPR 8 (LR) and SPR 265 (low half 9, high half 8) do not
        sw = Sw()
        self.assertEqual(sw.first_jt(), sw.found())
        for bad in (mtlr(5), mtspr(265, 5), mtspr(9 + 32 * 8, 5)):
            sw = Sw(tail=[slwi(4, 4, 2), lwzx(5, 3, 4), bad])
            self.assertIsNone(sw.first_jt())
        # the split halves: SPR 9 spelled with its halves swapped is not CTR; plain CTR is
        self.assertEqual(mtctr(5), (31 << 26) | (5 << 21) | (9 << 16) | (467 << 1))

    def test_B4_relative_target_wraps_modulo_2_32(self):
        a1 = Asm(0x100)
        a1.emit(LI1, LI1, BLR)
        a2 = Asm(0xFFFFFF00)
        a2.emit(enc_b(0xFFFFFF00, 0x104, lk=1), BLR)
        prog = Prog([tsec(a1, 1), tsec(a2, 2)], entry=0x100)
        self.check(prog, [(0x100, 0x104), (0x104, 0x10C), (0xFFFFFF00, 0xFFFFFF08)])

    def test_B4_absolute_target_is_li_itself_low_address(self):
        a = Asm(0x4000)
        a.emit(enc_b(0x4000, 0x4010, lk=1, aa=1), NOP, NOP, NOP, mflr(25), BLR)
        self.check(image(a), [(0x4000, 0x4018)])

    def test_B4_absolute_target_sign_extended_modulo_2_32(self):
        a = Asm(0xFFFF7FF0)
        a.emit(enc_b(0xFFFF7FF0, 0xFFFF8000, lk=1, aa=1), NOP, NOP, NOP, mflr(25), BLR)
        self.check(image(a), [(0xFFFF7FF0, 0xFFFF8008)])

    def test_B4_conditional_branch_displacement_is_signed_16(self):
        # bc forward by +8 keeps the function open past a blr; bc backward does not
        a = Asm()
        a.emit(LI1)
        a.bc(12, 2, BASE + 0xC)
        a.emit(BLR, LI1, BLR)
        self.check(image(a), S((0, 0x14)))
        a = Asm()
        a.emit(LI1)
        a.bc(12, 2, BASE)
        a.emit(BLR, LI1, BLR)
        self.check(image(a), S((0, 0xC), (0xC, 0x14)))

    def test_B5_branch_always_needs_both_bo_bits_0x10_and_0x04(self):
        kinds = {
            'bclr': lambda here, bo: bclr(bo),
            'bcctr': lambda here, bo: bcctr(bo),
            'bc': lambda here, bo: enc_bc(here, bo, 0, BASE),
        }
        for name, mk in kinds.items():
            for bo in range(32):
                a = Asm()
                a.emit(LI1)
                a.emit(mk(a.here, bo))
                a.emit(LI1, BLR)
                always = (bo & 0x14) == 0x14
                want = S((0, 8), (8, 16)) if always else S((0, 16))
                with self.subTest(kind=name, bo=bo):
                    self.check(image(a), want)

    def test_B6_bl_and_bla_are_calls_but_bcl_is_not_for_start_discovery(self):
        # a bl into a function's middle is a start at once: no later split is needed (2 messages);
        # a bcl into the middle is only found as a split start (3 messages)
        a = Asm()
        a.emit(LI1, BLR, LI1, LI1, BLR)
        a.bl(BASE + 0xC)
        msgs, fs = self.logged(image(a))
        self.assertEqual(rng(fs), S((0, 8), (8, 0xC), (0xC, 0x14), (0x14, 0x18)))
        self.assertEqual(len(msgs), 2)
        msgs, fs = self.logged(e10_prog(bcl=True))
        self.assertEqual(rng(fs), S((0, 8), (8, 0xC), (0xC, 0x14), (0x14, 0x18)))
        self.assertEqual(len(msgs), 3)

    def test_B6_bcl_is_an_ordinary_word_not_a_terminator(self):
        a = Asm()
        a.emit(LI1)
        a.emit(enc_bc(a.here, 20, 0, BASE + 0x100, lk=1))   # always-taken bcl to nowhere
        a.emit(LI1, BLR)
        self.check(image(a), S((0, 0x10)))


# =========================================================================== B7-B11 get-PC, starts
class TestGetPC(Base):
    def test_E1_getpc_pair_over_inline_data(self):
        self.check(e1_prog(), S((0, 0x18), (0x18, 0x20)))

    def test_T1_getpc_variants(self):
        # (a) target also given as a seed: dropped (B10)
        self.check(e1_prog(), S((0, 0x18), (0x18, 0x20)), seeds=[BASE + 0x10])
        # (b) mflr r0 is not a pair: an ordinary call, target becomes a start
        self.check(e1_prog(mf=mflr(0)), S((0, 0x10), (0x10, 0x18), (0x18, 0x20)))
        # (c) a second branch to the target: no pair
        self.check(e1_prog(second=enc_b(BASE + 0x18, BASE + 0x10)),
                   S((0, 0x10), (0x10, 0x18), (0x18, 0x1C), (0x1C, 0x20)))

    def test_B7_second_branch_of_any_kind_breaks_the_pair(self):
        for second, want in ((enc_bc(BASE + 0x18, 12, 2, BASE + 0x10), S((0, 0x10), (0x10, 0x18), (0x18, 0x20))),
                             (enc_b(BASE + 0x18, BASE + 0x10, lk=1), S((0, 0x10), (0x10, 0x18), (0x18, 0x20)))):
            self.check(e1_prog(second=second), want)

    def test_B7_branch_inside_inline_data_also_counts(self):
        a = Asm()
        a.bl(BASE + 0x10)
        a.b(BASE + 0x10)            # inline word that also branches to the target
        a.emit(0x12345678, 0x12345678, mflr(25), BLR)
        self.check(image(a), S((0, 8), (8, 0x10), (0x10, 0x18)))

    def test_data_of_another_pair_does_not_break_a_pair(self):
        # the first pair's data holds a word that reads as a branch to the second pair's target
        for word in (enc_b(BASE + 4, BASE + 0x1C), enc_bc(BASE + 4, 12, 2, BASE + 0x1C), enc_b(BASE + 4, BASE + 0x1C, lk=1)):
            a = Asm()
            a.bl(BASE + 0xC)
            a.emit(word, 0x12345678, mflr(25), BLR)
            a.bl(BASE + 0x1C)
            a.emit(0x12345678, mflr(26), BLR)
            self.check(image(a), S((0, 0x14), (0x14, 0x24)))

    def test_no_function_starts_in_data_the_code_steps_over(self):
        # data after a function's end (no pair) reads as a branch into the pair's data: the function
        # with the pair stays whole, whatever kind of branch it is
        for lk in (0, 1):
            a = Asm()
            a.emit(stwu(1, 1, -16))
            a.bl(BASE + 0x14)
            a.emit(0x12345678, 0x12345678, 0x12345678, mflr(25), BLR)
            a.emit(LI1, enc_bc(BASE + 0x20, 12, 2, BASE + 0x10) | lk, BLR)
            self.check(image(a), S((0, 0x1C), (0x1C, 0x28)))

    def test_T2_getpc_distance_edges(self):
        self.check(getpc_prog(4), S((0, 12)))                       # bl to next word: no pair, no start
        self.check(getpc_prog(8), S((0, 0x10)))                     # C+8: pair
        self.check(getpc_prog(1024), S((0, 1024 + 8)))              # C+1024: pair
        self.check(getpc_prog(1028), S((0, 1028), (1028, 1028 + 8)))  # C+1028: not a pair

    def test_T3_getpc_bla_absolute_target(self):
        a = Asm(0x4000)
        a.emit(enc_b(0x4000, 0x4010, lk=1, aa=1), NOP, NOP, NOP, mflr(25), BLR)
        self.check(image(a), [(0x4000, 0x4018)])

    def test_B7_target_must_be_mflr_with_rc_zero(self):
        for mf in (mfspr(25, 9), mflr(25) | 1, mtlr(25)):
            self.check(getpc_prog(8, mf=mf), S((0, 8), (8, 0x10)))

    def test_B7_destination_register_other_than_r0(self):
        for rd in (1, 3, 31):
            self.check(getpc_prog(8, mf=mflr(rd)), S((0, 0x10)))
        self.check(getpc_prog(8, mf=mflr(0)), S((0, 8), (8, 0x10)))

    def test_B8_inline_data_is_the_union_of_all_pairs(self):
        a = Asm()
        a.emit(stwu(1, 1, -16))
        a.bl(BASE + 0x10)
        a.bl(BASE + 0x24)          # inline word: a call into the middle of the function
        a.emit(0x12345678)
        a.emit(mflr(25))
        a.bl(BASE + 0x20)
        a.emit(0x12345678, 0x87654321)
        a.emit(mflr(26))
        a.emit(BLR)
        self.assertEqual(a.here, BASE + 0x28)
        self.check(image(a), S((0, 0x28)))

    def test_E12_getpc_past_the_stop_address(self):
        a = Asm()
        a.emit(stwu(1, 1, -16))
        a.bl(BASE + 0x10)
        a.emit(0x11111111, 0x22222222, mflr(25), BLR)
        self.check(image(a), S((0, 0xC), (0xC, 0x18)), seeds=[BASE + 0xC])

    def test_B16_pair_skipped_without_zero_test_or_terminator_handling(self):
        a = Asm()
        a.bl(BASE + 0xC)
        a.emit(0, 0, mflr(25), BLR)
        self.check(image(a), S((0, 0x14)))
        a = Asm()
        a.bl(BASE + 0xC)
        a.emit(BLR, BLR, mflr(25), BLR)
        self.check(image(a), S((0, 0x14)))

    def test_FU_f04_pair_target_equal_to_the_stop_address_is_not_skipped(self):
        # B16: the jump over the inline words happens only while the target is BELOW the stop
        # address.  Here a data pointer makes the pair target T a start of its own (the word
        # before T is a blr), so in the later partition the first function stops exactly at T.
        a = Asm()
        a.bl(BASE + 0xC)
        a.emit(BLR, BLR, mflr(25), BLR)
        T = BASE + 0xC
        img = image(a, dsec(TBL, [T]))
        msgs, fs = self.logged(img)
        self.assertTrue(has_count(msgs[0], 1), msgs[0])
        # no jump: the inline blr at +4 ends the first function, the one at +8 is a function
        self.assertEqual(rng(fs), S((0, 8), (8, 0xC), (0xC, 0x14)))

    def test_E13_inline_data_never_names_a_start(self):
        a = Asm()
        a.bl(BASE + 0xC)
        a.bl(BASE + 0x20)
        a.b(BASE + 0x1C)
        a.emit(mflr(25), BLR, LI1, BLR, LI1, LI1, BLR)
        self.assertEqual(a.here, BASE + 0x28)
        self.check(image(a), S((0, 0x14), (0x14, 0x1C), (0x1C, 0x28)))

    def test_T19_E12_and_E13(self):
        self.test_E12_getpc_past_the_stop_address()
        self.test_E13_inline_data_never_names_a_start()

    def test_T19_E13_logs_no_split_start(self):
        # E12 and E13 results are pinned by test_E12_* / test_E13_*; here the log count of E13:
        a = Asm()
        a.bl(BASE + 0xC)
        a.bl(BASE + 0x20)
        a.b(BASE + 0x1C)
        a.emit(mflr(25), BLR, LI1, BLR, LI1, LI1, BLR)
        msgs, _ = self.logged(image(a))
        self.assertEqual(len(msgs), 2)       # no split start is ever found: data msg + one repartition


class TestStarts(Base):
    def test_B9_entry_is_a_start_even_when_not_a_code_word(self):
        a = Asm()
        a.emit(LI1, BLR, LI1, BLR)
        for entry in (0x70000000, 0x90000000, BASE + 0x100):
            prog = Prog([tsec(a)], entry=entry)
            self.check(prog, S((0, 8), (8, 0x10)))

    def test_T22_entry_outside_every_text_section_is_harmless(self):
        a = Asm()
        a.emit(LI1, LI1, BLR)
        self.check(Prog([tsec(a)], entry=0x70000000), S((0, 0xC)))

    def test_B9_entry_inside_text_cuts_functions(self):
        a = Asm()
        a.emit(LI1, LI1, LI1, BLR)
        self.check(Prog([tsec(a)], entry=BASE + 8), S((0, 8), (8, 0x10)))

    def test_B10_seeds_must_be_code_words(self):
        a = Asm()
        a.emit(LI1, LI1, LI1, BLR)
        img = image(a)
        base = rng(run(img, [])[1])
        self.assertEqual(base, S((0, 0x10)))
        for bad in (0x70000000, BASE + 0x10, BASE + 2, BASE + 9, 0):
            self.check(img, base, seeds=[bad])
        self.check(img, S((0, 8), (8, 0x10)), seeds=[BASE + 8])

    def test_B10_seed_that_is_a_getpc_target_is_dropped(self):
        self.check(e1_prog(), S((0, 0x18), (0x18, 0x20)), seeds=[BASE + 0x10])
        self.check(e1_prog(), S((0, 0x18), (0x18, 0x20)), seeds=[BASE + 0x10, BASE + 0x10])

    def test_B11_call_targets_from_every_code_word_are_starts(self):
        # the call sits in the middle of the code of a function that ends later
        a = Asm()
        a.emit(LI1, BLR, LI1, LI1, BLR)
        a.bl(BASE + 0xC)
        self.check(image(a), S((0, 8), (8, 0xC), (0xC, 0x14), (0x14, 0x18)))

    def test_B11_call_target_must_be_a_code_word(self):
        a = Asm()
        a.emit(LI1)
        a.bl(TBL)                     # a data address
        a.emit(LI1, BLR)
        self.check(image(a, dsec(TBL, [1, 2])), S((0, 0x10)))

    def test_T4_E2_bl_to_the_next_word_is_no_start(self):
        a = Asm()
        a.bl(BASE + 4)
        a.emit(mflr(3), BLR, NOP, BLR)
        self.check(image(a), S((0, 0xC), (0xC, 0x14)))

    def test_E2_bl_to_the_next_word(self):
        self.test_T4_E2_bl_to_the_next_word_is_no_start()

    def test_B11_bla_and_bl_both_calls(self):
        a = Asm(0x4000)
        a.emit(LI1, BLR, LI1, LI1, BLR)
        a.emit(enc_b(a.here, 0x400C, lk=1, aa=1))
        self.check(image(a), [(0x4000, 0x4008), (0x4008, 0x400C), (0x400C, 0x4014), (0x4014, 0x4018)])


# =========================================================================== B12-B29 cutting
class TestCutting(Base):
    def test_B12_B28_code_after_a_terminator_starts_a_function(self):
        a = Asm()
        a.emit(LI1, BLR, 0, 0, 0, LI1, BLR)
        self.check(image(a), S((0, 8), (0x14, 0x1C)))

    def test_B15_scan_is_in_address_order(self):
        a = Asm()
        a.emit(LI1, LI1, BLR, LI1, BLR)
        self.check(image(a), S((0, 0xC), (0xC, 0x14)))

    def test_E9_zero_word_wins_over_an_open_forward_branch(self):
        a = Asm()
        a.bc(12, 2, BASE + 0xC)
        a.emit(BLR, 0, LI1, BLR, 0, 0, LI1, 0, LI1, BLR)
        self.assertEqual(a.here, BASE + 0x2C)
        self.check(image(a), S((0, 8), (0xC, 0x14), (0x1C, 0x20), (0x24, 0x2C)))

    def test_T13_zeros_at_the_start_a_start_in_zero_padding(self):
        a = Asm()
        a.emit(0, 0, LI1, BLR)
        self.check(image(a), S((8, 0x10)))
        a = Asm()
        a.emit(LI1, BLR, 0, 0, LI1, BLR)
        base = S((0, 8), (0x10, 0x18))
        self.check(image(a), base)
        self.check(image(a), base, seeds=[BASE + 8])      # a start on a zero word: never a function
        self.check(image(a), base, seeds=[BASE + 0xC])

    def test_B13_stop_address_can_be_off_the_word_grid(self):
        a = Asm()
        a.emit(LI1, LI1, LI1, BLR)
        img = image(a)
        img.entry = BASE + 6
        self.check(img, S((0, 8), (8, 0x10)))

    def test_T26_entry_off_the_word_grid(self):
        a = Asm()
        a.emit(LI1, LI1, LI1, BLR)
        self.check(Prog([tsec(a)], entry=0x80004006), [(0x80004000, 0x80004008), (0x80004008, 0x80004010)])

    def test_B14_farthest_forward_target_is_the_maximum(self):
        for order in ((0x18, 0x10), (0x10, 0x18)):
            a = Asm()
            a.emit(LI1)
            a.bc(12, 2, BASE + order[0])
            a.bc(12, 2, BASE + order[1])
            a.emit(BLR, LI1, BLR, LI1, BLR)
            self.assertEqual(a.here, BASE + 0x20)
            self.check(image(a), S((0, 0x20)))

    def test_B25_targets_at_or_beyond_the_stop_address_do_not_move_p(self):
        a = Asm()
        a.emit(LI1)
        a.bc(12, 2, BASE + 0x18)
        a.emit(BLR, LI1, LI1, LI1, BLR)
        self.assertEqual(a.here, BASE + 0x1C)
        self.check(image(a), S((0, 0x1C)))
        # a seed at 400C makes 4018 lie beyond the stop address; the branch then splits (B49)
        self.check(image(a), S((0, 0xC), (0xC, 0x18), (0x18, 0x1C)), seeds=[BASE + 0xC])

    def test_B25_backward_targets_do_not_move_p(self):
        a = Asm()
        a.emit(LI1, LI1)
        a.b(BASE)
        a.emit(LI1, BLR)
        self.check(image(a), S((0, 0xC), (0xC, 0x14)))

    def test_B17_unconditional_forward_branch_keeps_the_function_open(self):
        a = Asm()
        a.b(BASE + 8)
        a.emit(LI1, BLR)
        self.check(image(a), S((0, 0xC)))
        a = Asm()
        a.b(BASE + 4)
        a.emit(LI1, BLR)
        self.check(image(a), S((0, 0xC)))

    def test_B17_ba_absolute_form(self):
        a = Asm(0x4000)
        a.emit(enc_b(0x4000, 0x4008, aa=1), LI1, BLR)
        self.check(image(a), [(0x4000, 0x400C)])

    def test_B17_b_is_a_terminator(self):
        a = Asm()
        a.emit(LI1)
        a.b(BASE)
        a.emit(LI1, BLR)
        self.check(image(a), S((0, 8), (8, 0x10)))

    def test_B18_conditional_branch_is_not_a_terminator_unless_always(self):
        a = Asm()
        a.emit(LI1)
        a.bc(12, 2, BASE + 0xC)
        a.emit(LI1, BLR)
        self.check(image(a), S((0, 0x10)))
        a = Asm()
        a.emit(LI1)
        a.bc(20, 0, BASE + 0xC)
        a.emit(LI1, BLR)
        self.check(image(a), S((0, 0x10)))              # always, but the forward target keeps it open
        a = Asm()
        a.emit(LI1)
        a.bc(20, 0, BASE)
        a.emit(LI1, BLR)
        self.check(image(a), S((0, 8), (8, 0x10)))

    def test_B19_conditional_blr_and_blrl_are_ordinary_words(self):
        for w in (bclr(12, 2), BLR | 1, bclr(4, 2), bclr(16)):
            a = Asm()
            a.emit(LI1, w, LI1, BLR)
            with self.subTest(w=hex(w)):
                self.check(image(a), S((0, 0x10)))

    def test_B20_conditional_bctr_and_bctrl_are_ordinary_and_get_no_table(self):
        for w in (BCTR | 1, bcctr(12, 2), bcctr(4, 1)):
            sw = Sw(bctr=w)
            _, fs = sw.run()
            with self.subTest(w=hex(w)):
                self.assertEqual(rng(fs), [(BASE, sw.x + 0xC), (sw.x + 0xC, sw.x + 0x14)])
                self.assertIsNone(fs[0].to_json().get('jt'))

    def test_B20_table_case_targets_move_p_only_below_the_stop_address(self):
        sw = Sw()
        x = sw.x
        _, fs = sw.run(seeds=[x + 8])
        self.assertEqual(rng(fs), [(BASE, x + 8), (x + 8, x + 0xC), (x + 0xC, x + 0x14)])
        self.assertEqual(fs[0].to_json()['jt'], {str(x): [x + 4, x + 0xC]})
        _, fs = sw.run()
        self.assertEqual(rng(fs), [(BASE, sw.end)])

    def test_B21_rfi_is_a_terminator(self):
        a = Asm()
        a.emit(LI1, RFI, LI1, BLR)
        self.check(image(a), S((0, 8), (8, 0x10)))

    def test_B22_calls_are_ordinary_words(self):
        a = Asm()
        a.emit(LI1)
        a.bl(TBL)
        a.emit(NOP, LI1, BLR)
        self.check(image(a, dsec(TBL, [1, 2])), S((0, 0x14)))

    def test_B23_zero_word_ends_the_function_at_that_word(self):
        a = Asm()
        a.emit(LI1, LI1, 0, LI1, BLR)
        self.check(image(a), S((0, 8), (0xC, 0x14)))

    def test_T15_forward_branch_to_a_plus_4_keeps_the_function_open(self):
        a = Asm()
        a.emit(LI1)
        a.bc(12, 2, BASE + 0xC)
        a.emit(BLR, LI1, BLR)
        self.check(image(a), S((0, 0x14)))
        a = Asm()
        a.emit(LI1)
        a.bc(12, 2, BASE + 8)               # target is the terminator itself: not past it
        a.emit(BLR, LI1, BLR)
        self.check(image(a), S((0, 0xC), (0xC, 0x14)))

    def test_B24_function_ends_at_a_plus_4_when_nothing_is_open(self):
        a = Asm()
        a.emit(LI1, BLR, LI1, BLR)
        self.check(image(a), S((0, 8), (8, 0x10)))

    def test_B26_function_has_at_least_its_first_word(self):
        a = Asm()
        a.emit(LI1, LI1, BLR)
        self.check(image(a), S((0, 4), (4, 0xC)), seeds=[BASE + 4])

    def test_B27_padding_zero_words_belong_to_no_function(self):
        a = Asm()
        a.emit(LI1, BLR, 0, 0, 0, 0, LI1, BLR)
        _, fs = run(image(a), [])
        self.assertEqual(rng(fs), S((0, 8), (0x18, 0x20)))

    def test_T14_terminator_matrix(self):
        cases = [
            ('beqlr', bclr(12, 2), False), ('bnelr', bclr(4, 2), False), ('blrl', BLR | 1, False),
            ('bctrl', BCTR | 1, False), ('beqctr', bcctr(12, 2), False), ('blr', BLR, True),
            ('bctr', BCTR, True), ('rfi', RFI, True), ('blr_hint', 0x4EA00020, True),
        ]
        for name, w, term in cases:
            a = Asm()
            a.emit(LI1, w, LI1, BLR)
            with self.subTest(name=name):
                self.check(image(a), S((0, 8), (8, 0x10)) if term else S((0, 0x10)))
        a = Asm()                                   # bdnz: conditional, not a terminator
        a.emit(LI1)
        a.bc(16, 0, BASE)
        a.emit(LI1, BLR)
        self.check(image(a), S((0, 0x10)))
        a = Asm()                                   # bc with BO = always: a terminator
        a.emit(LI1)
        a.bc(20, 0, BASE)
        a.emit(LI1, BLR)
        self.check(image(a), S((0, 8), (8, 0x10)))

    def test_B29_B58_text_section_with_a_partial_last_word_raises(self):
        a = Asm()
        a.emit(LI1, BLR)
        sec = Section('text', 1, 0, BASE, a.bytes() + b'\x00\x00')
        with self.assertRaises(Exception):
            run(Image(sec, []), [])
        sec = Section('text', 1, 0, BASE, a.bytes() + b'\x60')
        with self.assertRaises(Exception):
            run(Image(sec, []), [])

    def test_T20_odd_size_section_and_straddling_table_entry_raise(self):
        a = Asm()
        a.emit(LI1, BLR, LI1)
        with self.assertRaises(Exception):
            run(Image(Section('text', 1, 0, BASE, a.bytes() + b'\x00\x00\x00'), []), [])
        # a table entry that straddles the end of a DOL data section
        sw = Sw()
        a = sw.asm
        first = struct.pack('>I', sw.cases[0]) + b'\x80\x00'          # 6 bytes: entry 2 straddles
        dol = Dol(make_dol([(BASE, a.bytes())], [(TBL, first)]))
        with self.assertRaises(Exception):
            run(dol, [])


# =========================================================================== B30-B43 switch tables
def no_table_ranges(sw):
    """Function ranges when the switch's table is not found and nothing else holds code open."""
    x = sw.x
    return [(sw.F, x + 4)] + [(c, c + 8) for c in sw.cases]


class TestSwitch(Base):
    def found(self, sw, seeds=()):
        _, fs = sw.run(seeds)
        self.assertEqual(rng(fs)[0], (sw.F, sw.end))
        self.assertEqual(fs[0].to_json(), {'start': sw.F, 'end': sw.end, 'jt': sw.found()})
        return fs

    def absent(self, sw):
        _, fs = sw.run()
        self.assertEqual(rng(fs), no_table_ranges(sw))
        for f in fs:
            self.assertNotIn('jt', f.to_json())

    # ---- examples
    def test_E3_switch_with_a_case_count(self):
        an, fs = run(e3_prog(), [])
        x = BASE + 0x1C
        self.assertEqual(rng(fs), S((0, 0x30), (0x30, 0x34)))
        self.assertEqual(fs[0].to_json(), {'start': BASE, 'end': BASE + 0x30,
                                           'jt': {str(x): [BASE + 0x20, BASE + 0x28, BASE + 0x20]}})
        self.assertEqual(fs[1].to_json(), {'start': BASE + 0x30, 'end': BASE + 0x34})

    def test_E3_variants_no_count_and_short_table(self):
        x = BASE + 0x1C
        # the cmplwi replaced by nop and the fourth entry not a code word: range check, same targets
        _, fs = run(e3_prog(count=False, table=[BASE + 0x20, BASE + 0x28, BASE + 0x20, 0x12345678]), [])
        self.assertEqual(rng(fs), S((0, 0x30), (0x30, 0x34)))
        self.assertEqual(fs[0].to_json()['jt'], {str(x): [BASE + 0x20, BASE + 0x28, BASE + 0x20]})
        # count kept, table 4020, 00000005: only the first entry passes
        _, fs = run(e3_prog(table=[BASE + 0x20, 5]), [])
        self.assertEqual(rng(fs), S((0, 0x30), (0x30, 0x34)))
        self.assertEqual(fs[0].to_json()['jt'], {str(x): [BASE + 0x20]})

    def test_T5_table_cases_and_rejections(self):
        # short table: count 5, only two entries exist (the third read finds no section)
        sw = Sw(pre=[cmplwi(4, 4)] + tbl_pre())
        self.found(sw)
        # table address in no section
        self.absent(Sw(pre=tbl_pre(3, 0x90000000)))
        # every entry invalid
        self.absent(Sw(tbl=[0, 0]))
        self.absent(Sw(tbl=[0x12345678, BASE + 4]))
        # first entry valid, count unknown, the rest invalid: a table of one
        sw = Sw(tbl=lambda c: [c[0], 0, c[1]])
        _, fs = sw.run()
        self.assertEqual(fs[0].to_json()['jt'], {str(sw.x): [sw.cases[0]]})

    def test_E4_cmplwi_after_the_lwzx_is_not_the_case_count(self):
        sw = Sw(tail=[slwi(4, 4, 2), lwzx(5, 3, 4), cmplwi(4, 0), mtctr(5)], tbl=lambda c: c + [0])
        _, fs = sw.run()
        self.assertEqual(fs[0].to_json()['jt'], {str(sw.x): sw.cases})
        self.assertEqual(rng(fs)[0], (sw.F, sw.end))

    def test_T7_cmplwi_window_boundary(self):
        # cmplwi 96 bytes (24 words) before the bctr is inside the window: count 1
        sw = Sw(pre=[cmplwi(4, 0)] + tbl_pre() + [NOP] * 18)
        self.assertEqual(sw.x - sw.F, 96)
        self.assertEqual(sw.first_jt(), {str(sw.x): sw.cases[:1]})
        # one word further back: outside, ignored, so the range check gives both entries
        sw = Sw(pre=[cmplwi(4, 0)] + tbl_pre() + [NOP] * 19)
        self.assertEqual(sw.x - sw.F, 100)
        self.assertEqual(sw.first_jt(), {str(sw.x): sw.cases})

    def test_T6_lis_outside_the_window_needs_the_fallback(self):
        pre = [lis(3, 0x8010)] + [NOP] * 20 + [addi(3, 3, 0)]
        sw = Sw(pre=pre)
        self.assertEqual(sw.x - sw.F, 100)          # lis is 25 words before the bctr
        self.found(sw)
        # lis exactly 24 words before: inside the window
        sw = Sw(pre=[lis(3, 0x8010)] + [NOP] * 19 + [addi(3, 3, 0)])
        self.assertEqual(sw.x - sw.F, 96)
        self.found(sw)

    def test_B30_window_and_fallback_stop_at_the_function_start(self):
        # lis/addi belong to the previous function: the switch function cannot see them
        sw = Sw(pre=tbl_pre() + [BLR], tail=[slwi(4, 4, 2), lwzx(5, 3, 4), mtctr(5)])
        _, fs = sw.run()
        x = sw.x
        self.assertEqual(rng(fs), [(BASE, BASE + 0xC), (BASE + 0xC, x + 4), (x + 4, x + 0xC), (x + 0xC, x + 0x14)])
        self.assertEqual(jts(fs), [None] * 4)

    def test_B30_inline_data_is_not_skipped_in_the_window(self):
        # T28: bl over one inline word 'cmplwi r4,0' (a get-PC pair); the window reads that word
        a = Asm()
        a.bl(BASE + 8)
        a.emit(cmplwi(4, 0))
        a.emit(mflr(25))
        a.emit(*tbl_pre())
        a.emit(slwi(4, 4, 2), lwzx(5, 3, 4), mtctr(5))
        x = a.emit(BCTR)
        c0 = a.emit(LI1)
        a.emit(BLR)
        c1 = a.emit(LI1)
        a.emit(BLR)
        _, fs = run(image(a, dsec(TBL, [c0, c1])), [])
        self.assertEqual(rng(fs), [(BASE, x + 0xC), (x + 0xC, x + 0x14)])
        self.assertEqual(fs[0].to_json()['jt'], {str(x): [c0]})

    def test_T28_inline_cmplwi_gives_case_count_one(self):
        self.test_B30_inline_data_is_not_skipped_in_the_window()

    def test_FU_f10_or_that_is_not_a_register_move_stops_the_backward_search(self):
        # B41 row 8: `or r3,r6,r7` (A = r3 the wanted register, D = r6, B = r7) is no move, so the
        # search for r3 ends there; r6 holding 0x80100000 further back must not be followed.
        far = [lis(6, 0x8010), addi(6, 6, 0)] + [NOP] * 30       # beyond the 96-byte window
        self.absent(Sw(pre=far + [_X(444, 6, 3, 7)]))
        # control: `or r3,r6,r6` (D = B) is a move; the search continues with r6 and finds the table
        self.found(Sw(pre=far + [_X(444, 6, 3, 6)]))

    def test_B31_stage_one_only_looks_for_mtspr_ctr(self):
        # a decoy lwzx between the mtctr and the bctr is not the table load
        sw = Sw(tail=[slwi(4, 4, 2), lwzx(5, 3, 4), mtctr(5), lwzx(5, 7, 4)])
        self.found(sw)

    def test_B31_stage_two_needs_lwzx_with_matching_destination(self):
        self.absent(Sw(tail=[slwi(4, 4, 2), lwzx(6, 3, 4), mtctr(5)]))
        self.absent(Sw(tail=[slwi(4, 4, 2), _X(279, 5, 3, 4), mtctr(5)]))     # lhzx
        self.absent(Sw(tail=[slwi(4, 4, 2), _X(87, 5, 3, 4), mtctr(5)]))      # lbzx
        self.absent(Sw(tail=[slwi(4, 4, 2), lwzx(5, 3, 4)]))                  # no mtctr at all

    def test_B31_first_cmpli_after_the_lwzx_is_the_count(self):
        sw = Sw(pre=[cmplwi(4, 5), cmplwi(6, 1)] + tbl_pre(), ncases=3)
        self.assertEqual(sw.first_jt(), {str(sw.x): sw.cases[:2]})

    def test_E6_two_addi_the_farther_one_wins(self):
        pre = [cmplwi(4, 1), lis(3, 0x8010), addi(3, 3, 0), addi(3, 3, 8)]
        sw = Sw(pre=pre, tbl=lambda c: c + [c[1], c[0]])
        self.assertEqual(sw.first_jt(), {str(sw.x): sw.cases})

    def test_T10_secondary_register(self):
        sw = Sw(pre=[cmplwi(4, 1), lis(7, 0x8010), addi(3, 7, 0)])
        self.assertEqual(sw.first_jt(), {str(sw.x): sw.cases})
        # li T is ignored; an addis before any low half is ignored
        sw = Sw(pre=[lis(3, 0x8010), li(3, 7), addi(3, 3, 0)])
        self.assertEqual(sw.first_jt(), {str(sw.x): sw.cases})
        sw = Sw(pre=[lis(3, 0x8010), addi(3, 3, 0), lis(3, 0x9999)])
        self.assertEqual(sw.first_jt(), {str(sw.x): sw.cases})

    def test_T27_addi_chain_with_secondary_register_and_count(self):
        sw = Sw(pre=[cmplwi(4, 1), lis(7, 0x8010), addi(3, 3, 8), addi(3, 7, 0)], tbl_addr=TBL + 8)
        self.assertEqual(sw.first_jt(), {str(sw.x): sw.cases})

    def test_B32_case_count_is_kept_when_the_fallback_gives_the_address(self):
        sw = Sw(pre=tbl_pre() + [NOP] * 25 + [cmplwi(4, 0)])
        self.assertEqual(sw.first_jt(), {str(sw.x): sw.cases[:1]})

    # ---- range check, reading
    def _long_text(self, entry_for, below=False):
        a = Asm()
        if below:
            a.emit(LI1, BLR)
        f = a.here
        a.emit(*tbl_pre())
        a.emit(slwi(4, 4, 2), lwzx(5, 3, 4), mtctr(5))
        x = a.emit(BCTR)
        c0 = a.emit(LI1)
        a.emit(BLR)
        while a.here < f + 0x10000:
            a.emit(NOP)
        a.emit(BLR, BLR, NOP)
        return a, f, x, c0, [c0, entry_for(f)]

    def test_T11_range_check_edges(self):
        a, f, x, c0, tbl = self._long_text(lambda f: f + 0x10000)
        _, fs = run(image(a, dsec(TBL, tbl)), [])
        self.assertEqual(fs[0].to_json()['jt'], {str(x): [c0, f + 0x10000]})
        self.assertEqual(rng(fs)[0], (f, f + 0x10004))
        a, f, x, c0, tbl = self._long_text(lambda f: f + 0x10004)
        _, fs = run(image(a, dsec(TBL, tbl)), [])
        self.assertEqual(fs[0].to_json()['jt'], {str(x): [c0]})
        self.assertEqual(rng(fs)[0], (f, x + 0xC))

    def test_T11_entry_below_the_function_start_stops_the_table(self):
        a, f, x, c0, _ = self._long_text(lambda f: BASE, below=True)
        _, fs = run(image(a, dsec(TBL, [c0, BASE, c0])), [])
        self.assertEqual(rng(fs)[0], (BASE, BASE + 8))
        self.assertEqual(fs[1].to_json()['jt'], {str(x): [c0]})

    def test_T11_at_most_4096_entries_without_a_count(self):
        sw = Sw(tbl=lambda c: [c[0]] * 4100)
        self.assertEqual(sw.first_jt(), {str(sw.x): [sw.cases[0]] * 4096})

    def test_T11_count_limits_the_number_of_entries(self):
        sw = Sw(pre=[cmplwi(4, 0)] + tbl_pre(), tbl=lambda c: [c[0]] * 5)
        self.assertEqual(sw.first_jt(), {str(sw.x): [sw.cases[0]]})

    def test_B34_entries_may_run_on_into_the_adjacent_section(self):
        sw0 = Sw()
        c0, c1 = sw0.cases
        a = sw0.asm
        img = image(a, dsec(TBL, [c0, c1], 2), dsec(TBL + 8, [c1, c0, 0], 3))
        _, fs = run(img, [])
        self.assertEqual(fs[0].to_json()['jt'], {str(sw0.x): [c0, c1, c1, c0]})

    def test_B36_no_entry_passes_means_no_table_but_bctr_still_terminates(self):
        sw = Sw(tbl=[0xFFFFFFFC, 0])
        self.absent(sw)

    def test_B37_with_a_count_targets_are_not_range_checked_and_split_other_functions(self):
        sw = Sw(prefix=[LI1, LI1, LI1, BLR], pre=[cmplwi(4, 1)] + tbl_pre(), tbl=lambda c: [c[0], BASE + 8])
        _, fs = sw.run()
        x = sw.x
        self.assertEqual(rng(fs), [(BASE, BASE + 8), (BASE + 8, BASE + 0x10), (BASE + 0x10, x + 0xC),
                                   (x + 0xC, x + 0x14)])
        self.assertEqual(fs[2].to_json()['jt'], {str(x): [sw.cases[0], BASE + 8]})

    def test_B38_tables_are_recognised_afresh_in_every_partition(self):
        a = Asm()
        a.emit(*tbl_pre())
        a.b(BASE + 0xC)
        a.emit(slwi(4, 4, 2), lwzx(5, 3, 4), mtctr(5))
        x = a.emit(BCTR)
        c0 = a.emit(LI1)
        a.emit(BLR)
        c1 = a.emit(LI1)
        a.emit(BLR)
        img = image(a, dsec(TBL, [c0, c1], 2), dsec(0x80200000, [BASE + 0xC], 3))
        _, fs = run(img, [])
        # the data pointer 400C splits the function; the second function no longer sees lis/addi
        self.assertEqual(rng(fs), [(BASE, BASE + 0xC), (BASE + 0xC, x + 4), (x + 4, x + 0xC), (x + 0xC, x + 0x14)])
        self.assertEqual(jts(fs), [None] * 4)

    def test_B52_starts_found_after_the_first_partition_stay(self):
        self.test_B38_tables_are_recognised_afresh_in_every_partition()

    def test_B39_read32_is_called_for_the_entries_in_order_and_stops_at_the_first_failure(self):
        sw = Sw()
        prog = Prog([tsec(sw.asm)], [dsec(TBL, sw.table)])
        run(prog, [])
        self.assertEqual(prog.reads[:3], [TBL, TBL + 4, TBL + 8])
        self.assertEqual(set(prog.reads), {TBL, TBL + 4, TBL + 8})
        sw = Sw(pre=[cmplwi(4, 1)] + tbl_pre())
        prog = Prog([tsec(sw.asm)], [dsec(TBL, sw.table + [BASE, BASE])])
        run(prog, [])
        self.assertEqual(prog.reads[:2], [TBL, TBL + 4])
        self.assertEqual(set(prog.reads), {TBL, TBL + 4})

    def test_B33_table_address_may_lie_in_a_text_section(self):
        # section_at covers text as well as data: the table words sit in a second text section
        hi, lo = ha_lo(BASE + 0x1004)
        sw = Sw(pre=[lis(3, hi), addi(3, 3, lo)])
        pad = Asm(BASE + 0x1000)
        pad.emit(BLR, *sw.cases)
        prog = Prog([tsec(sw.asm, 1), tsec(pad, 2)], [])
        _, fs = run(prog, [])
        self.assertEqual(fs[0].to_json()['jt'], {str(sw.x): sw.cases})

    # ---- fallback search
    def test_E5_fallback_search_finds_the_table(self):
        sw = Sw(pre=tbl_pre(6) + [NOP] * 30 + [mr(3, 6)])
        self.found(sw)

    def test_T8_e5_register_variants(self):
        # base register r9: the dispatch's own mtctr (A field 9) stops the search
        sw = Sw(pre=tbl_pre(9) + [NOP] * 30, tail=[slwi(4, 4, 2), lwzx(9, 9, 4), mtctr(9)])
        self.absent(sw)
        # base r8, loaded value r9: found
        sw = Sw(pre=tbl_pre(8) + [NOP] * 30, tail=[slwi(4, 4, 2), lwzx(9, 8, 4), mtctr(9)])
        self.found(sw)
        # lis/ori instead of lis/addi
        sw = Sw(pre=[lis(6, 0x8010), ori(6, 6, 0)] + [NOP] * 30 + [mr(3, 6)])
        self.found(sw)

    def test_T8_mr_chain_depth_five_resolves_six_does_not(self):
        five = tbl_pre(10) + [NOP] * 30 + [mr(11, 10), mr(12, 11), mr(13, 12), mr(14, 13), mr(3, 14)]
        self.found(Sw(pre=five))
        six = tbl_pre(15) + [NOP] * 30 + [mr(10, 15), mr(11, 10), mr(12, 11), mr(13, 12), mr(14, 13), mr(3, 14)]
        self.absent(Sw(pre=six))

    def test_B40_B43_six_nested_searches_resolve_and_values_wrap_modulo_2_32(self):
        six = [lis(3, 0xFFFF)] + [addi(3, 3, 0x7FFC)] * 6 + [NOP] * 30
        # 0xFFFF0000 + 6 * 0x7FFC (= 0x2FFE8) = 0x1_0001FFE8, i.e. 0x0001FFE8 modulo 2^32 (spec B41/B43, A2)
        sw = Sw(pre=six, tbl_addr=0x1FFE8)
        self.found(sw)
        seven = [lis(3, 0xFFFF)] + [addi(3, 3, 0x7FFC)] * 7 + [NOP] * 30
        # where the seven-step value would point if the depth limit (B40) did not stop it: 0x27FE4
        self.absent(Sw(pre=seven, tbl_addr=0x1FFE8 + 0x7FFC))

    def test_B41_row2_ori_ors_the_immediate(self):
        sw = Sw(pre=[lis(6, 0x8010), ori(6, 6, 0x20)] + [NOP] * 30 + [mr(3, 6)], tbl_addr=TBL + 0x20)
        self.found(sw)

    def test_B41_row1_addis_with_a_source_register(self):
        sw = Sw(pre=[lis(7, 0x8010), _D(15, 3, 7, 1)] + [NOP] * 30, tbl_addr=TBL + 0x10000)
        self.found(sw)

    def test_B35_short_table_is_used_as_it_is(self):
        sw = Sw(pre=[cmplwi(4, 4)] + tbl_pre(), tbl=lambda c: c[:1] + [0, 0, 0])
        self.assertEqual(sw.first_jt(), {str(sw.x): sw.cases[:1]})

    def test_B42_imprecisions_kept_for_identical_output(self):
        # a base register r9 is stopped by the dispatch's own mtctr (A field 9)
        self.absent(Sw(pre=tbl_pre(9) + [NOP] * 30, tail=[slwi(4, 4, 2), lwzx(9, 9, 4), mtctr(9)]))
        # indexed stores with rA = G stop the search; real writers of G do not
        self.absent(Sw(pre=tbl_pre() + [_X(215, 4, 3, 5)] + [NOP] * 30))
        self.absent(Sw(pre=tbl_pre() + [_X(407, 4, 3, 5)] + [NOP] * 30))
        for w in (_D(33, 4, 3, 4), _D(37, 3, 3, -4), _D(46, 3, 5, 0), _X(10, 3, 4, 5), mfspr(3, 8),
                  _X(55, 3, 4, 5)):
            self.found(Sw(pre=tbl_pre() + [w] + [NOP] * 30))

    def test_B59_a_failing_read32_propagates(self):
        class Boom(Exception):
            pass

        class Bad(Prog):
            def read32(self, addr):
                if addr == TBL + 4:
                    raise Boom()
                return Prog.read32(self, addr)

        sw = Sw()
        with self.assertRaises(Boom):
            run(Bad([tsec(sw.asm)], [dsec(TBL, sw.table)]), [])

    def test_T9_fallback_blocked_by_rows_5_to_8(self):
        blocked = {
            'mulli': _D(7, 3, 4, 1), 'subfic': _D(8, 3, 4, 1), 'addic': _D(12, 3, 4, 1),
            'addic.': _D(13, 3, 4, 1), 'lwz': _D(32, 3, 4, 0), 'lwzu': _D(33, 3, 4, 4),
            'lbz': _D(34, 3, 4, 0), 'lbzu': _D(35, 3, 4, 1), 'lhz': _D(40, 3, 4, 0),
            'lhzu': _D(41, 3, 4, 2), 'lha': _D(42, 3, 4, 0), 'lhau': _D(43, 3, 4, 2),
            'rlwimi': (20 << 26) | (4 << 21) | (3 << 16), 'rlwinm': (21 << 26) | (4 << 21) | (3 << 16),
            'rlwnm': (23 << 26) | (4 << 21) | (3 << 16), 'oris': _D(25, 4, 3, 1),
            'xori': _D(26, 4, 3, 1), 'xoris': _D(27, 4, 3, 1), 'andi.': _D(28, 4, 3, 1),
            'andis.': _D(29, 4, 3, 1),
            'add': _X(266, 3, 4, 5), 'subf': _X(40, 3, 4, 5), 'mullw': _X(235, 3, 4, 5),
            'lbzx': _X(87, 3, 4, 5), 'lhzx': _X(279, 3, 4, 5),
            'and': _X(28, 4, 3, 5), 'andc': _X(60, 4, 3, 5), 'stbx': _X(215, 4, 3, 5),
            'sthx': _X(407, 4, 3, 5), 'or_not_mr': _X(444, 4, 3, 5), 'mtspr_a3': mtspr(3, 4),
            'addc_a3': _X(10, 4, 3, 5), 'neg_a3': _X(104, 4, 3, 0), 'mfspr_a3': mfspr(4, 3),
        }
        for name, w in sorted(blocked.items()):
            with self.subTest(name=name):
                self.absent(Sw(pre=tbl_pre() + [w] + [NOP] * 30))

    def test_T9_fallback_not_blocked_by_rows_9_and_the_listed_non_writers(self):
        here = BASE + 8
        free = {
            'stwx': _X(151, 3, 3, 5), 'cmp': _X(0, 3, 3, 5), 'cmpl': _X(32, 3, 3, 5),
            'stw': _D(36, 3, 3, 0), 'stb': _D(38, 3, 3, 0), 'stwu': _D(37, 3, 3, -4),
            'bl_next': enc_b(here, here + 4, lk=1), 'lwzu_updates_ra': _D(33, 4, 3, 4),
            'lmw': _D(46, 3, 5, 0), 'cmpi': _D(11, 3, 3, 0), 'cmpli': cmplwi(3, 0),
            'lfs': _D(48, 3, 3, 0), 'lwzx_ignored': lwzx(3, 6, 7), 'addc_d3': _X(10, 3, 4, 5),
            'neg_d3': _X(104, 3, 4, 0), 'mfspr_d3': mfspr(3, 8), 'lwzux_d3': _X(55, 3, 4, 5),
            'nop': NOP,
        }
        for name, w in sorted(free.items()):
            with self.subTest(name=name):
                self.found(Sw(pre=tbl_pre() + [w] + [NOP] * 30))


# =========================================================================== B44-B52 data pointers, splits
class TestDataPointers(Base):
    def test_E7_data_pointers(self):
        msgs, fs = self.logged(e7_prog())
        self.assertEqual(rng(fs), E7_FINAL)
        self.assertEqual(len(msgs), 3)
        self.assertTrue(has_count(msgs[0], 1))
        self.assertTrue(has_count(msgs[1], 7) and has_count(msgs[1], 1))
        self.assertTrue(has_count(msgs[2], 8) and has_count(msgs[2], 0))

    def test_T12_hinted_blr_does_not_qualify_a_plain_blr_does(self):
        for term, want in ((0x4EA00020, S((0, 0x14))), (BLR, S((0, 8), (8, 0x10), (0x10, 0x14)))):
            a = Asm()
            a.bc(12, 2, BASE + 0x10)
            a.emit(term, LI1, LI1, BLR)
            with self.subTest(term=hex(term)):
                self.check(image(a, dsec(TBL, [BASE + 8])), want)

    def test_T12_case_target_pointers_are_rejected_other_pointers_are_not(self):
        self.check(e3_prog(), S((0, 0x30), (0x30, 0x34)))
        # control: 4028 is no case target now, a data word points there, and 4024 is a blr
        self.check(e3_prog(table=[BASE + 0x20] * 3, extra=[BASE + 0x28]),
                   S((0, 0x28), (0x28, 0x2C), (0x2C, 0x30), (0x30, 0x34)))

    def test_B45_candidate_must_be_a_multiple_of_four_and_a_code_word(self):
        # code: li; b +8; li; li; blr ; the data word 4008 follows a b and is not yet a start
        a = Asm()
        a.emit(LI1)
        a.b(BASE + 0xC)
        a.emit(LI1, LI1, BLR)
        base = S((0, 0x14))
        self.check(image(a), base)
        self.check(image(a, dsec(TBL, [BASE + 8])), S((0, 8), (8, 0xC), (0xC, 0x14)))
        for bad in (BASE + 9, BASE + 0x14, 0x80004002, BASE, 0x12345678):
            with self.subTest(bad=hex(bad)):
                self.check(image(a, dsec(TBL, [bad])), base)

    def test_B45_the_word_before_must_be_blr_bctr_rfi_zero_or_a_plain_b(self):
        # (word before V, qualifies)
        cases = [(BLR, True), (BCTR, True), (RFI, True), (0, True), (enc_b(BASE + 8, BASE + 0x100), True),
                 (enc_b(BASE + 8, BASE + 0x100, lk=1), False), (NOP, False), (LI1, False),
                 (bclr(12, 2), False), (0x4EA00020, False), (BLR | 1, False)]
        for before, ok in cases:
            a = Asm()
            a.emit(LI1, LI1, before, LI1, LI1)
            # an open forward branch from the first word keeps the function from ending at the terminator
            a.w[0] = enc_bc(BASE, 12, 2, BASE + 0xC)
            a.emit(BLR)
            img = image(a, dsec(TBL, [BASE + 0xC]))
            if before == 0:
                want = S((0, 8), (0xC, 0x18))          # the zero word ends the first function itself
            else:
                want = S((0, 0xC), (0xC, 0x18)) if ok else S((0, 0x18))
            with self.subTest(before=hex(before)):
                self.check(img, want)

    def test_FU_m07_pointer_into_zero_padding_counts_when_the_word_before_is_zero(self):
        # B45: V points at a zero word of the padding after a terminator; the word at V - 4 is
        # zero too, which is enough.  Message 1 counts V; zero words stay outside every function.
        a = Asm()
        a.emit(LI1, BLR, 0, 0, 0, LI1, BLR)
        V = BASE + 0xC
        img = image(a, dsec(TBL, [V]))
        expected = S((0, 8), (0x14, 0x1C))
        self.check(image(a), expected)                       # without the pointer: same functions
        msgs, fs = self.logged(img)
        self.assertEqual(rng(fs), expected)
        self.assertTrue(has_count(msgs[0], 1), msgs[0])
        # control: a pointer to the first zero word (word before it is a blr) is also counted
        msgs, _ = self.logged(image(a, dsec(TBL, [BASE + 8])))
        self.assertTrue(has_count(msgs[0], 1), msgs[0])

    def test_FU_f20_data_section_with_fewer_bytes_than_its_size_fails(self):
        # A10/B44: words are read for every offset below `size`; a short `data` makes the read fail
        a = Asm()
        a.emit(LI1, BLR)
        sec = dsec(TBL, [0, 0])                  # 8 bytes of data
        sec.size = 12                            # claims one more word than it holds
        with self.assertRaises(Exception):
            run(image(a, sec))
        sec.size = 8                             # control: consistent section, no failure
        run(image(a, sec))

    def test_B44_only_aligned_words_from_the_section_start(self):
        a = Asm()
        a.emit(LI1)
        a.b(BASE + 0xC)
        a.emit(LI1, LI1, BLR)
        base = S((0, 0x14))
        hit = Section('data', 2, 0, 0x80100002, struct.pack('>I', BASE + 8) + b'\x00\x00')
        self.check(image(a, hit), S((0, 8), (8, 0xC), (0xC, 0x14)))
        miss = Section('data', 2, 0, 0x80100002, b'\x00\x00' + struct.pack('>I', BASE + 8))
        self.check(image(a, miss), base)

    def test_B44_data_sections_are_scanned_in_list_order_all_of_them(self):
        a = Asm()
        a.emit(LI1)
        a.b(BASE + 0x10)
        a.emit(LI1, LI1, LI1, BLR)
        img = image(a, dsec(TBL, [0], 2), dsec(TBL + 0x100, [BASE + 8], 3))
        self.check(img, S((0, 8), (8, 0x10), (0x10, 0x18)))

    def test_B47_pointers_inside_text_are_not_followed(self):
        a = Asm()
        a.emit(LI1)
        a.b(BASE + 0xC)
        a.emit(BASE + 8, LI1, BLR)           # a text word equal to a code address
        self.check(image(a), S((0, 0x14)))

    def test_T29_first_word_of_a_text_section_needs_the_previous_sections_last_word(self):
        def prog(first_last, gap=0, ptr=0x80004008):
            a1 = Asm(BASE)
            a1.emit(LI1, first_last)
            a2 = Asm(BASE + 8 + gap)
            a2.emit(0, LI1, BLR)
            return Prog([tsec(a1, 1), tsec(a2, 2)], [dsec(TBL, [ptr + gap])], entry=BASE)

        msgs, _ = self.logged(prog(BLR))
        self.assertTrue(has_count(msgs[0], 1), msgs[0])
        msgs, _ = self.logged(prog(NOP))
        self.assertTrue(has_count(msgs[0], 0), msgs[0])
        msgs, _ = self.logged(prog(BLR, gap=4))
        self.assertTrue(has_count(msgs[0], 0), msgs[0])

    def test_B46_message_counts_only_starts_not_already_known(self):
        a = Asm()
        a.emit(LI1, BLR, LI1, BLR)
        msgs, _ = self.logged(image(a, dsec(TBL, [BASE + 4, BASE + 8, BASE + 0xC])))
        # 4004 and 4008 qualify but 4008 is already a function start (after the blr); 4004 follows
        # 'li' so does not qualify; 400C follows a li
        self.assertTrue(has_count(msgs[0], 0), msgs[0])

    def test_B48_second_partition_always_happens(self):
        a = Asm()
        a.emit(LI1, BLR)
        msgs, fs = self.logged(image(a))
        self.assertEqual(len(msgs), 2)
        self.assertTrue(all(isinstance(m, str) for m in msgs))
        self.assertTrue(has_count(msgs[0], 0))
        self.assertTrue(has_count(msgs[1], 1) and has_count(msgs[1], 0))
        self.assertEqual(rng(fs), S((0, 8)))


class TestSplits(Base):
    def test_E10_split_by_a_branch_from_another_function(self):
        self.check(e10_prog(), S((0, 8), (8, 0xC), (0xC, 0x14), (0x14, 0x18)))

    def test_T16_bcl_splits_like_a_branch_and_bl_into_the_middle_does_too(self):
        self.check(e10_prog(bcl=True), S((0, 8), (8, 0xC), (0xC, 0x14), (0x14, 0x18)))
        a = Asm()
        a.emit(LI1, BLR, LI1, LI1, BLR)
        a.bl(BASE + 0xC)
        self.check(image(a), S((0, 8), (8, 0xC), (0xC, 0x14), (0x14, 0x18)))

    def test_B49_B50_a_target_in_zero_padding_is_a_split_start(self):
        a = Asm()
        a.emit(LI1)
        a.b(BASE + 8)
        a.emit(0, 0, LI1, BLR)
        msgs, fs = self.logged(image(a))
        self.assertEqual(rng(fs), S((0, 8), (0x10, 0x18)))
        self.assertEqual(len(msgs), 3)          # the zero word 4008 is a new split start (stop address only)

    def test_B50_targets_that_are_no_code_word_or_inside_the_function_do_not_split(self):
        a = Asm()
        a.emit(LI1)
        a.b(0x80100000)
        a.emit(LI1, BLR)
        img = image(a, dsec(TBL, [1, 2]))
        msgs, fs = self.logged(img)
        self.assertEqual(rng(fs), S((0, 8), (8, 0x10)))
        self.assertEqual(len(msgs), 2)
        a = Asm()
        a.emit(LI1)
        a.bc(12, 2, BASE + 0xC)
        a.emit(LI1, BLR)
        msgs, fs = self.logged(image(a))
        self.assertEqual(rng(fs), S((0, 0x10)))
        self.assertEqual(len(msgs), 2)

    def test_B49_bl_to_the_next_word_contributes_nothing(self):
        a = Asm()
        a.bl(BASE + 4)
        a.emit(mflr(3), BLR, NOP, BLR)
        msgs, _ = self.logged(image(a))
        self.assertEqual(len(msgs), 2)

    def test_E8_unsorted_text_list_binary_search_misses_the_split(self):
        low = 0x7FF00000
        self.check(e8_prog(low), [(BASE, BASE + 8), (BASE + 8, BASE + 0x10), (BASE + 0x10, BASE + 0x14),
                                  (BASE + 0x14, BASE + 0x18), (low, low + 0xC)])

    def test_B51_located_function_comes_from_a_bisect_over_the_output_order(self):
        self.test_E8_unsorted_text_list_binary_search_misses_the_split()
        self.test_T17_e8_in_address_order_splits()

    def test_T17_e8_in_address_order_splits(self):
        hi = BASE + 0x100
        self.check(e8_prog(hi), [(BASE, BASE + 8), (BASE + 8, BASE + 0x10), (BASE + 0x10, BASE + 0x14),
                                 (BASE + 0x14, BASE + 0x18), (hi, hi + 4), (hi + 4, hi + 0xC)])

    def test_B53_dol_with_an_embedded_program_keeps_its_unsorted_text_list(self):
        low = 0x7F200000
        a1 = Asm(BASE)
        a1.emit(LI1, BLR, LI1, BLR)
        a1.b(low + 4)
        a1.emit(BLR)
        a2 = Asm(low)
        a2.emit(LI1, LI1, BLR)
        inner = make_dol([(low, a2.bytes())], entry=low)
        dol = Dol(make_dol([(BASE, a1.bytes())], [(TBL, inner)], entry=BASE))
        self.assertEqual([s.addr for s in dol.text], [BASE, low])
        _, fs = run(dol, [])
        self.assertEqual(rng(fs), [(BASE, BASE + 8), (BASE + 8, BASE + 0x10), (BASE + 0x10, BASE + 0x14),
                                   (BASE + 0x14, BASE + 0x18), (low, low + 0xC)])

    def test_T21_words_map_later_section_wins_for_overlapping_text(self):
        a1 = Asm(BASE)
        a1.emit(LI1, BLR, LI1, BLR)
        a2 = Asm(BASE + 8)
        a2.emit(NOP, NOP, BLR)
        an, _ = run(Prog([tsec(a1, 1), tsec(a2, 2)], entry=BASE), [])
        self.assertEqual(an.words, {BASE: LI1, BASE + 4: BLR, BASE + 8: NOP, BASE + 12: NOP, BASE + 16: BLR})

    def test_T21_PIN_overlapping_text_sections_function_list(self):
        # The spec says the exact rule decides; this pins the reading in QUESTIONS.md (Q1).
        a1 = Asm(BASE)
        a1.emit(LI1, BLR, LI1, BLR)
        a2 = Asm(BASE + 8)
        a2.emit(NOP, NOP, BLR)
        self.check(Prog([tsec(a1, 1), tsec(a2, 2)], entry=BASE),
                   [(BASE, BASE + 8), (BASE + 8, BASE + 0x10), (BASE + 8, BASE + 0x14)])

    def test_E11_seeds_inside_a_switch(self):
        self.check(e11_prog(), S((0, 0x28)))
        self.check(e11_prog(), S((0, 0x28)), seeds=[BASE])
        self.check(e11_prog(), S((0, 0x18), (0x18, 0x20), (0x20, 0x24), (0x24, 0x28)),
                   seeds=[BASE, BASE + 0x18, BASE + 0x20])
        _, fs = run(e11_prog(), [BASE])
        self.assertIsNone(fs[0].to_json().get('jt'))

    def test_T18_e11_as_in_the_analysis_stamp_test(self):
        self.test_E11_seeds_inside_a_switch()


# =========================================================================== B56, B57, logging
class TestShape(Base):
    def test_B56_ranges_never_overlap_and_gaps_are_zero_words(self):
        r = random.Random(20260101)
        a = Asm()
        n = 600
        for i in range(n):
            here = a.here
            k = r.random()
            if k < 0.40:
                a.emit(li(3, r.randrange(1, 100)))
            elif k < 0.48:
                a.emit(NOP)
            elif k < 0.60:
                a.emit(BLR)
            elif k < 0.68:
                a.emit(0)
            elif k < 0.76:
                a.emit(enc_b(here, BASE + 4 * r.randrange(0, n)))
            elif k < 0.90:
                a.emit(enc_bc(here, 12, 2, BASE + 4 * r.randrange(0, n)))
            elif k < 0.95:
                tgt = BASE + 4 * r.randrange(0, n)
                a.emit(enc_b(here, tgt, lk=1) if tgt != here + 4 else NOP)
            else:
                a.emit(BCTR)
        a.emit(BLR)
        img = image(a)
        an, fs = run(img, [])
        end = a.here
        prev = BASE
        self.assertTrue(fs)
        for f in fs:
            self.assertGreaterEqual(f.start, prev)
            self.assertGreater(f.end, f.start)
            self.assertLessEqual(f.end, end)
            for addr in range(prev, f.start, 4):
                self.assertEqual(an.words[addr], 0, hex(addr))
            self.assertNotEqual(an.words[f.start], 0)
            for addr in range(f.start, f.end, 4):
                self.assertNotEqual(an.words[addr], 0, hex(addr))
            prev = f.end
        for addr in range(prev, end, 4):
            self.assertEqual(an.words[addr], 0)
        self.assertEqual(rng(fs), sorted(rng(fs)))

    def test_B57_functions_follow_text_list_order_and_tables_follow_bctr_order(self):
        a = Asm()
        beq_at = a.emit(0)                                  # opening conditional branch, patched below
        a.emit(cmplwi(4, 1))
        a.emit(*tbl_pre(3, TBL))
        a.emit(slwi(4, 4, 2), lwzx(5, 3, 4), mtctr(5))
        x1 = a.emit(BCTR)
        c1 = [a.emit(LI1)]
        a.emit(BLR)
        c1.append(a.emit(LI1))
        a.emit(BLR)
        a.emit(cmplwi(6, 1))
        a.emit(*tbl_pre(7, TBL + 0x100))
        a.emit(slwi(6, 6, 2), lwzx(8, 7, 6), mtctr(8))
        x2 = a.emit(BCTR)
        c2 = [a.emit(LI1)]
        a.emit(BLR)
        c2.append(a.emit(LI1))
        end_blr = a.emit(BLR)
        a.patch(beq_at, enc_bc(beq_at, 12, 2, end_blr))
        img = image(a, dsec(TBL, c1), dsec(TBL + 0x100, c2, 3))
        _, fs = run(img, [])
        self.assertEqual(rng(fs), [(BASE, end_blr + 4)])
        j = fs[0].to_json()
        self.assertEqual(list(j['jt'].keys()), [str(x1), str(x2)])
        self.assertEqual(j['jt'], {str(x1): c1, str(x2): c2})
        self.assertEqual(list(j.keys()), ['start', 'end', 'jt'])

    def test_B57_two_text_sections_output_in_list_order(self):
        a1 = Asm(BASE + 0x100)
        a1.emit(LI1, BLR)
        a2 = Asm(BASE)
        a2.emit(LI1, BLR, LI1, BLR)
        _, fs = run(Prog([tsec(a1, 1), tsec(a2, 2)], entry=BASE + 0x100), [])
        self.assertEqual(rng(fs), [(BASE + 0x100, BASE + 0x108), (BASE, BASE + 8), (BASE + 8, BASE + 0x10)])

    def test_T25_log_messages(self):
        msgs = []
        run(e7_prog(), [], msgs.append)
        self.assertEqual(len(msgs), 3)
        a = Asm()
        a.emit(LI1, BLR)
        msgs = []
        run(image(a), [], msgs.append)
        self.assertEqual(len(msgs), 2)
        for quiet in (None, False, 0):
            out, err = io.StringIO(), io.StringIO()
            with contextlib.redirect_stdout(out), contextlib.redirect_stderr(err):
                run(e7_prog(), [], quiet)
            self.assertEqual(out.getvalue(), '')
            self.assertEqual(err.getvalue(), '')
        out, err = io.StringIO(), io.StringIO()
        with contextlib.redirect_stdout(out), contextlib.redirect_stderr(err):
            analyze.find_functions(e7_prog())
        self.assertEqual(out.getvalue() + err.getvalue(), '')

    def test_T25_log_gets_one_message_per_later_partition(self):
        # E10: data message, then partition 2 (one new split start), partition 3 (none)
        msgs = []
        run(e10_prog(), [], msgs.append)
        self.assertEqual(len(msgs), 3)
        self.assertTrue(has_count(msgs[1], 1))
        self.assertTrue(has_count(msgs[2], 0))


# =========================================================================== command line
class TestCommandLine(unittest.TestCase):
    def setUp(self):
        self.d = tempfile.mkdtemp(prefix='c1c-run-', dir=SCRATCH)
        if os.environ.get('C1C_KEEP') != '1':
            self.addCleanup(shutil.rmtree, self.d, True)

    def path(self, name):
        return os.path.join(self.d, name)

    def write(self, name, data):
        mode = 'wb' if isinstance(data, bytes) else 'w'
        with open(self.path(name), mode) as fp:
            fp.write(data)
        return self.path(name)

    def read(self, name):
        with open(self.path(name), 'rb') as fp:
            return fp.read()

    def cli(self, *args):
        return subprocess.run([sys.executable, os.path.join(TOOLS, 'analyze.py')] + list(args),
                              cwd=self.d, capture_output=True, timeout=120)

    def two_section_dol(self):
        code0 = wbytes([LI1, BLR, LI1, LI1, BLR])
        code1 = wbytes([LI1, LI1, BLR])
        return self.write('p.dol', make_dol([(BASE, code0), (0x80026C00, code1)], entry=BASE))

    def test_E14_command_line_output_bytes(self):
        sw = Sw(pre=[cmplwi(4, 1)] + tbl_pre(), post=[LI1, BLR])
        self.write('g.dol', make_dol([(BASE, sw.asm.bytes())], [(TBL, wbytes(sw.table))]))
        self.write('g.sel', make_sel([('second', 0x2C, 1)]))
        r = self.cli('g.dol', 'g.sel', 'out.json')
        self.assertEqual(r.returncode, 0, r.stderr)
        want = ('[{"start": 2147500032, "end": 2147500076, "jt": {"2147500056": [2147500060, 2147500068]}}, '
                '{"start": 2147500076, "end": 2147500084, "name": "second"}]')
        self.assertEqual(self.read('out.json'), want.encode('ascii'))
        self.assertEqual(r.stdout, b'')

    def test_T23_symbols_starts_names_and_output_bytes(self):
        self.two_section_dol()
        self.write('s.sel', make_sel([('main', 0, 1), ('', 8, 1), ('A', 0xC, 1), ('B', 0xC, 1), ('x7', 4, 7),
                                      ('sec2', 0, 2), ('beyond', 0x100, 1)]))
        self.write('starts.json', json.dumps([0x80026C04, 0x80004002, 0x70000000, 0x80004004]))
        r = self.cli('p.dol', 's.sel', 'out.json', 'starts.json')
        self.assertEqual(r.returncode, 0, r.stderr)
        self.assertEqual(r.stdout, b'')
        self.assertNotEqual(r.stderr.strip(), b'')
        want = [
            {'start': BASE, 'end': BASE + 4, 'name': 'main'},
            {'start': BASE + 4, 'end': BASE + 8},
            {'start': BASE + 8, 'end': BASE + 0xC},
            {'start': BASE + 0xC, 'end': BASE + 0x14, 'name': 'B'},
            {'start': 0x80026C00, 'end': 0x80026C04, 'name': 'sec2'},
            {'start': 0x80026C04, 'end': 0x80026C0C},
        ]
        self.assertEqual(self.read('out.json'), json.dumps(want).encode('ascii'))

    def test_T23_dash_default_output_missing_starts_extra_arguments(self):
        self.two_section_dol()
        want = json.dumps([{'start': BASE, 'end': BASE + 8}, {'start': BASE + 8, 'end': BASE + 0x14},
                           {'start': 0x80026C00, 'end': 0x80026C0C}]).encode('ascii')
        r = self.cli('p.dol')
        self.assertEqual(r.returncode, 0, r.stderr)
        self.assertEqual(r.stdout, b'')
        self.assertEqual(self.read('functions.json'), want)
        r = self.cli('p.dol', '-', 'o2.json', 'does-not-exist.json')
        self.assertEqual(r.returncode, 0, r.stderr)
        self.assertEqual(self.read('o2.json'), want)
        self.write('empty.json', '[]')
        r = self.cli('p.dol', '-', 'o3.json', 'empty.json', 'extra', 'args')
        self.assertEqual(r.returncode, 0, r.stderr)
        self.assertEqual(self.read('o3.json'), want)
        self.assertEqual(self.read('o3.json').count(b'\n'), 0)

    def test_B54_symbol_bases_and_duplicate_addresses(self):
        self.two_section_dol()
        self.write('s.sel', make_sel([('first', 0x8, 1), ('second', 0x8, 1), ('t2', 0x4, 2), ('t7', 0, 7)]))
        r = self.cli('p.dol', 's.sel', 'out.json')
        self.assertEqual(r.returncode, 0, r.stderr)
        got = json.loads(self.read('out.json'))
        names = {f['start']: f.get('name') for f in got}
        self.assertEqual(names[BASE + 8], 'second')
        self.assertEqual(names[0x80026C04], 't2')
        self.assertEqual([f for f in got if f.get('name') not in ('second', 't2')],
                         [f for f in got if 'name' not in f])
        self.assertEqual(sum(1 for f in got if 'name' in f), 2)

    def test_B55_names_only_on_function_starts_and_empty_names_are_not_written(self):
        self.two_section_dol()
        self.write('s.sel', make_sel([('', 0, 1), ('mid', 2, 1)]))
        r = self.cli('p.dol', 's.sel', 'out.json')
        self.assertEqual(r.returncode, 0, r.stderr)
        self.assertNotIn(b'name', self.read('out.json'))

    def test_T24_non_ascii_names_are_escaped(self):
        self.two_section_dol()
        names = ['caf\u00e9', '\u540d\u524d', '\U0001F600x']
        self.write('s.sel', make_sel([(names[0], 0, 1), (names[1], 8, 1), (names[2], 0xC, 1)]))
        r = self.cli('p.dol', 's.sel', 'out.json')
        self.assertEqual(r.returncode, 0, r.stderr)
        out = self.read('out.json')
        self.assertTrue(all(b < 0x80 for b in out))
        self.assertIn(b'"name": "caf\\u00e9"', out)
        self.assertIn(b'\\ud83d\\ude00x', out)
        self.assertEqual([f.get('name') for f in json.loads(out) if 'name' in f], names)

    def test_T30_nonexistent_symbol_file_fails_and_leaves_the_output_alone(self):
        self.two_section_dol()
        self.write('out.json', b'OLD CONTENTS')
        r = self.cli('p.dol', 'missing.sel', 'out.json')
        self.assertNotEqual(r.returncode, 0)
        self.assertEqual(self.read('out.json'), b'OLD CONTENTS')

    def test_FU_f24_failing_output_path_still_gets_the_totals_line_first(self):
        # A8: the totals line goes to standard error before the output file is opened
        self.two_section_dol()
        r = self.cli('p.dol', '-', os.path.join('no-such-folder', 'out.json'))
        self.assertNotEqual(r.returncode, 0)
        self.assertFalse(os.path.exists(self.path('no-such-folder')))
        err = r.stderr.decode('utf-8', 'replace')
        totals = re.search(r'\d+ functions, \d+ switch tables', err)
        self.assertIsNotNone(totals, err)
        failure = err.find('Error')
        self.assertGreater(failure, totals.end(), err)

    def test_B60_failures(self):
        self.two_section_dol()
        self.assertNotEqual(self.cli().returncode, 0)
        self.assertNotEqual(self.cli('no-such.dol').returncode, 0)
        self.write('bad.dol', b'not a dol')
        self.assertNotEqual(self.cli('bad.dol', '-', 'x.json').returncode, 0)
        self.write('bad.json', 'this is not json')
        self.write('keep.json', b'KEEP')
        r = self.cli('p.dol', '-', 'keep.json', 'bad.json')
        self.assertNotEqual(r.returncode, 0)
        self.assertEqual(self.read('keep.json'), b'KEEP')

    def test_PIN_starts_file_with_a_non_integer_entry_fails(self):
        # Spec 1.3 says the file is an array of integers; a string entry cannot be compared with
        # section addresses.  Pinned reading: the run fails (see QUESTIONS.md Q2).
        self.two_section_dol()
        self.write('starts.json', json.dumps(['0x80004004']))
        r = self.cli('p.dol', '-', 'o.json', 'starts.json')
        self.assertNotEqual(r.returncode, 0)


# =========================================================================== real games (optional)
@unittest.skipUnless(os.environ.get('C1C_HUB'), 'C1C_HUB not set')
class TestRealGames(unittest.TestCase):
    TOTALS = {'RENE8P': (28819, 319), 'GLRE64': (20134, 40), 'GSWE64': (7945, 117),
              'GE4E7D': (3888, 87), 'GAFE01': (3196, 114), 'R3ME01': (20795, 213)}

    def test_H4_function_and_table_totals(self):
        hub = os.environ['C1C_HUB']
        seen = 0
        for name in sorted(os.listdir(hub)):
            gdir = os.path.join(hub, name, 'game')
            if not os.path.isdir(gdir):
                continue
            for gid in sorted(os.listdir(gdir)):
                dolp = os.path.join(gdir, gid, 'sys', 'main.dol')
                if gid not in self.TOTALS or not os.path.isfile(dolp):
                    continue
                with self.subTest(game=gid):
                    _, fs = run(Dol(dolp))
                    tables = sum(len(f.to_json().get('jt', {})) for f in fs)
                    self.assertEqual((len(fs), tables), self.TOTALS[gid])
                seen += 1
        if not seen:
            self.skipTest('none of the listed games found under C1C_HUB')


if __name__ == '__main__':
    unittest.main()
