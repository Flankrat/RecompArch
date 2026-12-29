#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""What every VR4300 instruction does, as a program that does it: the slow, plain reference that
translated code can be compared with. Section numbers: NEC's VR4300 User's Manual, U10504EJ7V0UM00.

  m = Model(Memory(0x80000000, bytes))
  m.pc = 0x80001000; m.step()         one instruction (a branch or jump and its delay slot are two)

Registers are Python numbers from 0 to 2**64 - 1. Exceptions are precise (6.2): what comes before
the instruction has happened, nothing of the instruction itself or after it has. Where the manual
leaves a result open (division by zero, 32-bit instructions on numbers that aren't sign-extended),
the model does what ares does, which is the project's reference; the test names those places.

User and supervisor mode: coprocessor 0, the 64-bit instructions (reserved unless Status bits UX or SX are set) and
the addresses (5.2). 64-bit addresses: where Status bit KX, SX or UX switches them on for the mode at work.

Not modelled: time (Count and Random stand still unless the caller moves them; replace cop0_read and cop0_write to be
asked for them and told what the program writes), what is in the caches, WatchLo, coprocessor 2 when Status allows it (its words are reserved instructions then).

  python vr4300_model.py game.z64 [--steps N]        runs a test cartridge (tests, README part 1)
"""
import argparse
import math
import os
import sys

if __package__ in (None, ''):
    sys.path.insert(0, os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
    from mips import isa, vr4300
else:
    from . import isa, vr4300

M64, M32 = (1 << 64) - 1, (1 << 32) - 1
INT, MOD, TLBL, TLBS, ADEL, ADES, SYS, BP, RI, CPU, OV, TR, FPE = 0, 1, 2, 3, 4, 5, 8, 9, 10, 11, 12, 13, 15
STATUS, CAUSE, EPC, ERROR_EPC, BADVADDR, LLADDR, XCONTEXT = 12, 13, 14, 30, 8, 17, 20

# 5.2.2 to 5.2.4, tables 5-1, 5-2 and 5-4: what 64-bit addressing adds to the 32-bit segments. First and last address, the
# modes that have it (0 kernel, 1 supervisor, 2 user), and whether the TLB is asked. xkphys is eight stretches of 4 GiB.
LONG_SEGMENTS = [
    (0x0000000000000000, 0x000000FFFFFFFFFF, (0, 1, 2), True),
    (0x4000000000000000, 0x400000FFFFFFFFFF, (0, 1), True),
    (0xC000000000000000, 0xC00000FF7FFFFFFF, (0,), True),
    *((first, first + 0xFFFFFFFF, (0,), False) for first in range(0x8000000000000000, 0xC000000000000000, 1 << 59))]
FAR = 1 << 32       # with this added, an address given to Memory is a physical one that no 32-bit segment reaches


def s32(v):
    """The low 32 bits as a signed number."""
    return ((v & M32) ^ 0x80000000) - 0x80000000


def s64(v):
    return ((v & M64) ^ (1 << 63)) - (1 << 63)


def wide(v):
    """The low 32 bits, sign-extended into a 64-bit register."""
    return s32(v) & M64


class Raised(Exception):
    def __init__(self, code, cop=0, bad=None, vector=0x180):
        super().__init__(code)
        self.code, self.cop, self.bad, self.vector = code, cop, bad, vector


class Memory:
    """RAM at one fixed address, reads and writes by size; anything outside is an address error. Addresses are those of the
    unmapped 32-bit segments, or FAR + a physical address from 20000000 on (64-bit addressing reaches those)."""

    def __init__(self, base, data):
        self.base, self.data = base, bytearray(data)

    def _place(self, addr, size, code):
        at = (addr if addr >> 32 == 1 else addr & M32) - self.base
        if not 0 <= at <= len(self.data) - size:
            raise Raised(code, bad=addr)
        return at

    def read(self, addr, size):
        at = self._place(addr, size, ADEL)
        return int.from_bytes(self.data[at:at + size], 'big')

    def write(self, addr, size, value):
        at = self._place(addr, size, ADES)
        self.data[at:at + size] = value.to_bytes(size, 'big')


# ---- floating point: numbers as (sign, mantissa, exponent), rounded once at the end (7.3, 8.4) ----
class Format:
    def __init__(self, bits, frac):
        self.bits, self.frac = bits, frac
        self.top = (1 << bits - 1 - frac) - 1         # exponent field of infinities and NaNs
        self.bias = self.top >> 1
        self.sign = 1 << bits - 1
        self.inf = self.top << frac
        self.qnan = self.inf | (1 << frac - 1) - 1    # quiet: the fraction's top bit is clear (7.3)
        self.smallest, self.largest = 1 << frac, self.inf - 1


FMT = {'s': Format(32, 23), 'd': Format(64, 52)}
INEXACT, UNDERFLOW, OVERFLOW, DIVZERO, INVALID, UNIMPLEMENTED = 1, 2, 4, 8, 16, 32


def kind(v, f):
    e, m = v >> f.frac & f.top, v & (1 << f.frac) - 1
    if e == f.top:
        return 'inf' if not m else 'snan' if m >> f.frac - 1 else 'qnan'
    return 'normal' if e else 'denormal' if m else 'zero'


def parts(v, f):
    """(sign, mantissa, exponent) of a number that isn't an infinity or NaN."""
    e, m = v >> f.frac & f.top, v & (1 << f.frac) - 1
    if e:
        m |= 1 << f.frac
    return v >> f.bits - 1, m, (e or 1) - f.bias - f.frac


def round_up(sign, odd, half, more, mode):
    """Whether the cut-off part (its top bit, whether anything is below) moves the last bit up."""
    if mode == 0:
        return half and (more or odd)
    return (half or more) and mode == (3 if sign else 2)


class Model:
    def __init__(self, memory, status=0x34000000):
        self.memory = memory
        self.r = [0] * 32
        self.f = [0] * 32
        self.hi = self.lo = self.fcr31 = self.ll = 0
        self.pc, self.branch = wide(0x80001000), None      # branch: where to go after the delay slot
        self.cop0 = [0] * 32
        self.cop0[STATUS] = status
        self.cop0[15] = 0xB22
        self.tlb = [[0, 0, 0, 0] for _ in range(32)]   # PageMask, EntryHi, EntryLo0, EntryLo1
        self.raised = None            # the last exception: (code, coprocessor, in a delay slot)
        self.steps = 0
        self._seen = {}               # word at an address -> what to do

    # ---- running ----
    def step(self):
        pc, slot = self.pc, self.branch
        self.steps += 1
        self.raised = None
        try:
            if pc & 3:
                raise Raised(ADEL, bad=pc)
            word = self.load(pc, 4)         # (as any other: an exception tells the whole virtual address)
            known = self._seen.get((pc, word))
            if known is None:
                insn = isa.decode(word, vr4300.VR4300, pc & M32)
                if insn is None:
                    if word >> 26 == 18:        # coprocessor 2, which this processor doesn't have
                        self.need(2)
                    raise Raised(RI)
                known = self._seen[pc, word] = (insn, getattr(self, _METHOD.get(insn.op) or method_of(insn)))
            self.branch = None
            self.next = pc + 4 if slot is None else slot
            if self.mode() and vr4300.only_64_bit(known[0].row) and not self.cop0[STATUS] >> (7 - self.mode()) & 1:
                if known[0].row.cop is not None:
                    self.need(known[0].row.cop)
                raise Raised(RI)
            known[1](known[0])
            self.r[0] = 0
            self.pc = self.next & M64
        except Raised as x:
            self._exception(x, pc, slot is not None)

    def interrupt(self):
        """6.3: takes an interrupt that is waiting (Cause) and allowed (Status), before the instruction at pc; whether it
        did. For the caller to ask before each step: the model itself never looks."""
        c = self.cop0
        if c[STATUS] & 7 != 1 or not c[STATUS] & c[CAUSE] & 0xFF00 or self.branch is not None:
            return False
        self._exception(Raised(INT), self.pc, False)
        return True

    def _exception(self, x, pc, in_slot):
        """6.1, 6.3: where the program was, why, and on to the handler."""
        c = self.cop0
        self.raised = (x.code, x.cop, in_slot)
        vector = x.vector
        if not c[STATUS] & 2:
            c[EPC] = (pc - 4 if in_slot else pc) & M64
            c[CAUSE] = c[CAUSE] & 0x7FFFFFFF | in_slot << 31
        else:
            vector = 0x180
        c[CAUSE] = c[CAUSE] & ~0x3000007C | x.code << 2 | x.cop << 28
        if x.bad is not None:
            c[BADVADDR] = x.bad & M64
        c[STATUS] |= 2
        self.branch = None
        self.pc = wide(0xBFC00200 if c[STATUS] >> 22 & 1 else 0x80000000) + vector & M64

    def mode(self):
        """5.2: 0 kernel, 1 supervisor, 2 user."""
        st = self.cop0[STATUS]
        return 0 if st & 6 else min(st >> 3 & 3, 2)

    def long_addresses(self):
        """6.3.5: whether the mode at work has 64-bit addresses."""
        return bool(self.cop0[STATUS] & {0: 0x80, 1: 0x40, 2: 0x20}[self.mode()])

    def long_space(self, addr):
        """6.4.8: whether the address space that addr belongs to is a 64-bit one (tables 5-1, 5-2, 5-4: user, supervisor, kernel)."""
        if addr < 1 << 62:
            return bool(self.cop0[STATUS] & 0x20)
        if addr < 1 << 63:
            return bool(self.cop0[STATUS] & 0x40)
        return self.long_addresses()        # (the supervisor's own part up there is his: csseg)

    def address(self, addr, store):
        """5.2, 5.1: the address to use for memory: unmapped segments as they are, the others
        through the TLB."""
        low = addr & M32
        if self.cop0[STATUS] & 4 and addr < 0x80000000:     # 5.2.4: with ERL these 2 GiB are physical addresses
            return 0x80000000 + low if low < 0x20000000 else FAR + low
        if addr != wide(addr):
            for first, last, modes, mapped in LONG_SEGMENTS if self.long_addresses() else ():
                if first <= addr <= last and self.mode() in modes:
                    break
            else:
                raise Raised(ADES if store else ADEL, bad=addr)
            if not mapped:
                return 0x80000000 + low if low < 0x20000000 else FAR + low
        else:
            if self.mode() and low >> 31 and not (self.mode() == 1 and low >> 29 == 6):
                raise Raised(ADES if store else ADEL, bad=addr)
            if low >> 30 == 2:
                return low
        asid = self.cop0[10] & 0xFF
        looked_at = [n for n in range(64) if n < 32 or self.long_addresses() and (n < 40 or n > 61)]    # 5.4.9
        looked_at = sum(1 << n for n in looked_at)
        for mask, hi, lo0, lo1 in self.tlb:
            pages = mask | 0x1FFF
            if (addr ^ hi) & ~pages & looked_at or not (lo0 & lo1 & 1 or hi & 0xFF == asid):
                continue
            size = pages + 1 >> 1
            lo = lo1 if low & size else lo0
            if not lo & 2:
                self._tlb_registers(addr)
                raise Raised(TLBS if store else TLBL, bad=addr)
            if store and not lo & 4:
                self._tlb_registers(addr)
                raise Raised(MOD, bad=addr)
            return 0x80000000 | (lo >> 6 << 12 & -size | low & size - 1) & 0x1FFFFFFF
        self._tlb_registers(addr)
        raise Raised(TLBS if store else TLBL, bad=addr, vector=0x80 if self.long_space(addr) else 0)

    def _tlb_registers(self, addr):
        """5.4: what a TLB exception leaves for the handler."""
        c = self.cop0
        c[10] = addr & 0xC00000FFFFFFE000 | c[10] & 0xFF
        c[4] = c[4] & ~0x7FFFFF | addr >> 9 & 0x7FFFF0
        if self.long_addresses() or self.long_space(addr):          # figure 6-10: R in bits 32..31, BadVPN2 in 30..4
            region, pair = addr >> 62, (addr & (1 << 40) - 1) >> 13
            c[XCONTEXT] = (c[XCONTEXT] >> 33 << 33) + (region << 31) + (pair << 4)

    def load(self, addr, size):
        if addr & size - 1:
            raise Raised(ADEL, bad=addr)
        at = self.address(addr, False)
        try:
            return self.memory.read(at, size)
        except Raised as x:
            raise Raised(x.code, bad=addr) from None

    def store(self, addr, size, value):
        if addr & size - 1:
            raise Raised(ADES, bad=addr)
        at = self.address(addr, True)
        try:
            self.memory.write(at, size, value & (1 << 8 * size) - 1)
        except Raised as x:
            raise Raised(x.code, bad=addr) from None

    def ea(self, i):
        return self.r[i.rs] + i.imm & M64

    def put(self, n, value):
        self.r[n] = value & M64

    # ---- 3.2.2: calculations ----
    def shift32(self, i):
        t, o, n = self.r[i.rt], i.op, i.sa if i.row.form == 'd,t,sa' else self.r[i.rs] & 31
        # (SRA shifts all 64 bits and then keeps 32: seen only when the register isn't sign-extended)
        self.put(i.rd, wide(t << n if o[1:3] == 'll' else (t & M32) >> n if o[2] == 'l' else s64(t) >> n))

    def shift64(self, i):
        o = i.op
        n = self.r[i.rs] & 63 if o.endswith('v') else i.sa + (32 if o.endswith('32') else 0)
        t = self.r[i.rt]
        self.put(i.rd, t << n if o[1:4] == 'sll' else t >> n if o[3] == 'l' else s64(t) >> n)

    def add32(self, i):
        o, s = i.op, self.r[i.rs]
        t = i.imm if i.row.form == 't,s,imm' else self.r[i.rt]
        v = s32(s) - s32(t) if o[0] == 's' else s32(s) + s32(t)
        if i.row.traps and v != s32(v):
            raise Raised(OV)
        self.put(i.rt if i.row.form == 't,s,imm' else i.rd, wide(v))

    def add64(self, i):
        s = s64(self.r[i.rs])
        t = i.imm if i.row.form == 't,s,imm' else s64(self.r[i.rt])
        v = s - t if i.op[1] == 's' else s + t
        if i.row.traps and v != s64(v):
            raise Raised(OV)
        self.put(i.rt if i.row.form == 't,s,imm' else i.rd, v)

    def logic(self, i):
        s, o = self.r[i.rs], i.op
        by_imm = i.row.form == 't,s,uimm'
        t = i.uimm if by_imm else self.r[i.rt]
        v = s & t if o[0] == 'a' else s ^ t if o[0] == 'x' else s | t
        self.put(i.rt if by_imm else i.rd, ~v if o == 'nor' else v)

    def compare(self, i):
        s = self.r[i.rs]
        by_imm = i.row.form == 't,s,imm'
        t = i.imm & M64 if by_imm else self.r[i.rt]
        self.put(i.rt if by_imm else i.rd, s < t if i.op.endswith('u') else s64(s) < s64(t))

    def lui(self, i):
        self.put(i.rt, wide(i.uimm << 16))

    def multiply(self, i):
        s, t, o = self.r[i.rs], self.r[i.rt], i.op
        if o[0] == 'd':
            p = s * t if o[-1] == 'u' else s64(s) * s64(t)
            self.lo, self.hi = p & M64, p >> 64 & M64
        else:
            # (of registers that aren't sign-extended MULT uses more than 32 bits: all of the first and
            # 33, 34 or 35 of the second; the six measured cases don't tell these three apart)
            t35 = (t & (1 << 35) - 1 ^ 1 << 34) - (1 << 34)
            p = (s & M32) * (t & M32) if o[-1] == 'u' else s64(s) * t35
            self.lo, self.hi = wide(p), wide(p >> 32)

    def divide(self, i):
        signed, big = i.op[-1] != 'u', i.op[1] == 'd'
        read = (s64 if signed else lambda v: v) if big else (s32 if signed else lambda v: v & M32)
        s, t = read(self.r[i.rs]), read(self.r[i.rt])
        if t == 0:     # (left open by the manual)
            q, r = (1 if signed and s < 0 else -1), s
        else:
            q = abs(s) // abs(t)
            q = -q if (s < 0) != (t < 0) else q
            r = s - q * t
        self.lo, self.hi = (q & M64, r & M64) if big else (wide(q), wide(r))

    def hilo(self, i):
        if i.op[1] == 'f':
            self.put(i.rd, self.hi if i.op == 'mfhi' else self.lo)
        elif i.op == 'mthi':
            self.hi = self.r[i.rs]
        else:
            self.lo = self.r[i.rs]

    # ---- 3.2.3: jumps and branches ----
    def go(self, target):
        """After the instruction in the delay slot, on to target."""
        self.branch = target & M64

    def jump(self, i):
        if i.op == 'jal':
            self.put(31, i_pc(self) + 8)
        self.go(i_pc(self) + 4 & ~0xFFFFFFF | (i.word & 0x3FFFFFF) << 2)

    def jump_register(self, i):
        to = self.r[i.rs]
        if i.op == 'jalr':
            self.put(i.rd, i_pc(self) + 8)
        self.go(to)

    def conditional(self, i):
        o, s, t = i.op, s64(self.r[i.rs]), s64(self.r[i.rt])
        if i.row.cop == 1:
            self.need(1)
            taken = self.fcr31 >> 23 & 1 == (i.word >> 16 & 1)
        elif o[1:3] in ('eq', 'ne'):
            taken = (s == t) == (o[1] == 'e')
        else:
            taken = {'lt': s < 0, 'ge': s >= 0, 'le': s <= 0, 'gt': s > 0}[o[1:3]]
        if i.writes:
            self.put(31, i_pc(self) + 8)
        if taken:
            self.go(i_pc(self) + 4 + 4 * i.imm)
        elif i.likely:
            self.next += 4
        else:
            self.go(i_pc(self) + 8)

    # ---- 3.2.4: traps ----
    def trap(self, i):
        o = i.op
        if o in ('syscall', 'break'):
            raise Raised(SYS if o == 'syscall' else BP)
        s, t = self.r[i.rs], (self.r[i.rt] if i.row.form == 's,t' else i.imm & M64)
        if not o.endswith('u'):
            s, t = s64(s), s64(t)
        if {'g': s >= t, 'l': s < t, 'e': s == t, 'n': s != t}[o[1]]:
            raise Raised(TR)

    def nothing(self, i):
        pass

    # ---- 3.2.1: memory ----
    def loads(self, i):
        size, signed, _ = i.mem
        a = self.ea(i)
        v = self.load(a, size)
        if i.op in ('lb', 'lh', 'lw', 'll'):
            v = (v ^ 1 << 8 * size - 1) - (1 << 8 * size - 1)
        self.put(i.rt, v)
        if i.op in ('ll', 'lld'):
            self.ll = 1
            self.cop0[LLADDR] = (a & (M32 if a >> 62 == 2 else 0x1FFFFFFF)) >> 4

    def stores(self, i):
        self.store(self.ea(i), i.mem[0], self.r[i.rt])

    def store_if(self, i):
        a = self.ea(i)
        if self.ll:         # (without LL before it, the address isn't even looked at)
            self.store(a, i.mem[0], self.r[i.rt])
        self.put(i.rt, self.ll)
        self.ll = 0

    def part(self, i):
        """The unaligned pairs: ...L takes the bytes from the address to the end of its word,
        ...R those from the word's start to the address; both leave the rest as it was."""
        size, a, left = i.mem[0], self.ea(i), i.op[-1] == 'l'
        n, all_ = a & size - 1, (1 << 8 * size) - 1
        store = i.op[0] == 's'
        try:
            at = self.address(a, store) & ~(size - 1)
            m = self.memory.read(at, size)
        except Raised as x:
            # (LDR reports the start of the doubleword, in the one measured case)
            raise Raised(ADES if store and x.code == ADEL else x.code, bad=a & ~7 if i.op == 'ldr' else a,
                         vector=x.vector) from None
        t = self.r[i.rt]
        shift = 8 * n if left else 8 * (size - 1 - n)
        if store:
            keep = all_ ^ (all_ >> shift if left else all_ << shift & all_)
            self.memory.write(at, size, m & keep | ((t & all_) >> shift if left else t << shift & all_))
            return
        keep = (1 << shift) - 1 if left else all_ ^ all_ >> shift
        v = t & keep | (m << shift & all_ if left else m >> shift)
        if size == 4:
            # (LWR writes the upper half only when it brings the sign bit along)
            v = wide(v) if left or shift == 0 else t & ~M32 | v
        self.put(i.rt, v)

    # ---- 3.2.6: the system coprocessor ----
    # For the caller to replace: Count (9) or Random (1) is about to be read; register n has been written. `steps` then
    # counts the instruction at work too.
    def cop0_read(self, n):
        pass

    def cop0_write(self, n):
        pass

    def need(self, cop):
        """6.4: coprocessor unusable, unless Status allows it (0 always in kernel mode)."""
        st = self.cop0[STATUS]
        if st >> 28 + cop & 1 or cop == 0 and (st & 6 or not st & 0x18):
            return
        raise Raised(CPU, cop=cop)

    def move0(self, i):
        self.need(0)
        n, o, c = i.rd, i.op, self.cop0
        if o[-3] == 'f':
            if n in (1, 9):
                self.cop0_read(n)
            self.put(i.rt, c[n] if o[0] == 'd' else wide(c[n]))
            return
        v = self.r[i.rt] if o[0] == 'd' else wide(self.r[i.rt])
        if n == CAUSE:                         # 6.3: only the two software interrupts can be written
            v = c[n] & ~0x300 | v & 0x300
        elif n == 6:                           # 5.4: writing Wired puts Random back to the top
            c[1], v = 31, v & 0x3F
        elif n == 11:                          # 6.3.4: writing Compare takes back the timer's interrupt
            c[CAUSE] &= ~0x8000
        elif n in (1, BADVADDR, 15):
            return
        c[n] = v
        self.cop0_write(n)

    def tlb_op(self, i):
        self.need(0)
        c, o = self.cop0, i.op
        if o == 'tlbp':
            c[0] = 1 << 31
            for n, (mask, hi, lo0, lo1) in enumerate(self.tlb):
                if not (hi ^ c[10]) & 0xC00000FFFFFFE000 & ~mask and (lo0 & lo1 & 1 or not (hi ^ c[10]) & 0xFF):
                    c[0] = n
                    return
        elif o == 'tlbr':
            c[5], c[10], c[2], c[3] = self.tlb[c[0] & 31]
        else:
            if o == 'tlbwr':
                self.cop0_read(1)
            both = c[2] & c[3] & 1             # 5.1: G holds only where both pages say so
            self.tlb[(c[0] if o == 'tlbwi' else c[1]) & 31] = [
                c[5], c[10] & ~c[5], c[2] & ~1 | both, c[3] & ~1 | both]

    def eret(self, i):
        """16.6: back to where the exception was; no delay slot; a pending LL is off."""
        self.need(0)
        c = self.cop0
        if c[STATUS] & 4:
            self.next, c[STATUS] = c[ERROR_EPC], c[STATUS] & ~4
        else:
            self.next, c[STATUS] = c[EPC], c[STATUS] & ~2
        self.ll = 0

    def cache(self, i):
        self.need(0)

    def nothing0(self, i):
        """16.7: a code of the TLB instructions' group that names none: no exception, no effect."""
        self.need(0)

    # ---- chapter 7: floating-point registers. With FR = 0 an odd register is the upper half of the
    # even one before it for moves and loads of 32 bits (7.2)
    def fr(self):
        return self.cop0[STATUS] >> 26 & 1

    def get32(self, n):
        if self.fr():
            return self.f[n] & M32
        return self.f[n & 30] >> 32 * (n & 1) & M32

    def set32(self, n, v):
        if self.fr():
            self.f[n] = self.f[n] & ~M32 | v & M32
        elif n & 1:
            self.f[n & 30] = self.f[n & 30] & M32 | (v & M32) << 32
        else:
            self.f[n] = self.f[n] & ~M32 | v & M32

    def index(self, n):
        return n if self.fr() else n & 30

    def move1(self, i):
        self.need(1)
        o, n = i.op, i.rd
        if o == 'mfc1':
            self.put(i.rt, wide(self.get32(n)))
        elif o == 'mtc1':
            self.set32(n, self.r[i.rt])
        elif o == 'dmfc1':
            self.put(i.rt, self.f[self.index(n)])
        elif o == 'dmtc1':
            self.f[self.index(n)] = self.r[i.rt]
        elif o == 'cfc1':
            self.put(i.rt, wide(self.fcr31 if n == 31 else 0xA00 if n == 0 else 0))
        elif n == 31:
            self.fcr31 = self.r[i.rt] & 0x0183FFFF
            if self.fcr31 >> 12 & (self.fcr31 >> 7 & 31 | UNIMPLEMENTED):   # 8.1
                raise Raised(FPE)

    def load1(self, i):
        self.need(1)
        a, size = self.ea(i), i.mem[0]
        if i.mem[2]:
            self.store(a, size, self.get32(i.rt) if size == 4 else self.f[self.index(i.rt)])
        elif size == 4:
            self.set32(i.rt, self.load(a, 4))
        else:
            self.f[self.index(i.rt)] = self.load(a, 8)

    # ---- chapters 7 and 8: floating-point calculations ----
    def cause(self, bits):
        """8.2: notes the exceptions; an enabled one (or 'unimplemented') stops the instruction,
        the others are added to the flags."""
        self.fcr31 |= bits << 12
        if bits & (self.fcr31 >> 7 & 31 | UNIMPLEMENTED):
            raise Raised(FPE)
        self.fcr31 |= bits << 2

    # With FR = 0 calculations may only name even registers (7.2). Given an odd one, the processor
    # takes the even one before it for the first operand and the odd one itself otherwise.
    def source(self, n, fmt, second=False):
        v = self.f[n if second else self.index(n)]
        return v & M32 if fmt in 'sw' else v

    def result(self, n, fmt, v):
        """(A 32-bit result clears the upper half.)"""
        self.f[n] = v & (M32 if fmt in 'sw' else M64)

    def rounded(self, sign, m, e, f):
        """The number (-1)**sign * m * 2**e in format f; m has a last bit set when something was
        cut off below it."""
        if not m:
            return f.sign if sign else 0
        mode = self.fcr31 & 3
        cut = m.bit_length() - f.frac - 1
        exp = e + cut + f.frac + f.bias            # the exponent field, before rounding
        if exp < 1:
            # the way through denormals doesn't exist: flushed when FS allows it (7.3, table 7-2)
            if not self.fcr31 >> 24 & 1 or self.fcr31 >> 7 & 3:
                self.cause(UNIMPLEMENTED)
            self.cause(UNDERFLOW | INEXACT)
            tiny = mode == (3 if sign else 2)
            return (f.smallest if tiny else 0) | (f.sign if sign else 0)
        half = more = False
        if cut > 0:
            half, more = bool(m >> cut - 1 & 1), bool(m & (1 << cut - 1) - 1)
            m >>= cut
        else:
            m <<= -cut
        if round_up(sign, m & 1, half, more, mode):
            m += 1
            if m >> f.frac + 1:
                m >>= 1
                exp += 1
        if exp >= f.top:
            self.cause(OVERFLOW | INEXACT)
            big = mode == 0 or mode == (3 if sign else 2)     # table 8-1
            return (f.inf if big else f.largest) | (f.sign if sign else 0)
        if half or more:
            self.cause(INEXACT)
        return sign << f.bits - 1 | exp << f.frac | m & (1 << f.frac) - 1

    def checked(self, values, f):
        """8.4: operands no arithmetic takes. True when the answer is the default NaN."""
        kinds = [kind(v, f) for v in values]
        if 'snan' in kinds:
            self.cause(INVALID)
            return kinds, True
        if 'qnan' in kinds or 'denormal' in kinds:
            self.cause(UNIMPLEMENTED)
        return kinds, False

    def float2(self, i):
        name, fmt = i.op.split('.')
        self.need(1)
        self.fcr31 &= ~0x3F000
        f = FMT[fmt]
        a, b = self.source(i.rd, fmt), self.source(i.rt, fmt, True)
        (ka, kb), nan = self.checked((a, b), f)
        if not nan and name == 'sub':
            b ^= f.sign
        v = f.qnan if nan else getattr(self, '_' + ('add' if name == 'sub' else name))(a, b, ka, kb, f)
        self.result(i.sa, fmt, v)

    def _invalid(self, f):
        self.cause(INVALID)
        return f.qnan

    def _add(self, a, b, ka, kb, f):
        if ka == 'inf' or kb == 'inf':
            if ka == kb and a != b:
                return self._invalid(f)
            return a if ka == 'inf' else b
        (sa, ma, ea), (sb, mb, eb) = parts(a, f), parts(b, f)
        e = min(ea, eb)
        v = (-ma if sa else ma) * (1 << ea - e) + (-mb if sb else mb) * (1 << eb - e)
        if v == 0:
            down = self.fcr31 & 3 == 3
            return f.sign if (sa and sb) or (sa != sb and down) else 0
        return self.rounded(int(v < 0), abs(v), e, f)

    def _mul(self, a, b, ka, kb, f):
        sign = (a ^ b) >> f.bits - 1
        if 'inf' in (ka, kb):
            return self._invalid(f) if 'zero' in (ka, kb) else f.inf | (f.sign if sign else 0)
        (_, ma, ea), (_, mb, eb) = parts(a, f), parts(b, f)
        if not ma or not mb:
            return f.sign if sign else 0
        return self.rounded(sign, ma * mb, ea + eb, f)

    def _div(self, a, b, ka, kb, f):
        sign = f.sign if (a ^ b) & f.sign else 0
        if ka == kb and ka in ('inf', 'zero'):
            return self._invalid(f)
        if ka == 'inf':
            return f.inf | sign
        if kb == 'inf' or ka == 'zero':
            return sign
        if kb == 'zero':
            self.cause(DIVZERO)
            return f.inf | sign
        (_, ma, ea), (_, mb, eb) = parts(a, f), parts(b, f)
        more = f.frac + 4
        q, r = divmod(ma << more, mb)
        return self.rounded(int(bool(sign)), q << 1 | bool(r), ea - eb - more - 1, f)

    def float1(self, i):
        name, fmt = i.op.split('.')
        self.need(1)
        f, v = FMT[fmt], self.source(i.rd, fmt)
        if name == 'mov':
            self.f[i.sa] = self.f[self.index(i.rd)]
            return
        self.fcr31 &= ~0x3F000
        (k,), nan = self.checked((v,), f)
        if nan:
            v = f.qnan
        elif name == 'neg':
            v ^= f.sign
        elif name == 'abs':
            v &= ~f.sign
        elif v & f.sign and k != 'zero':       # sqrt from here on
            v = self._invalid(f)
        elif k == 'normal':
            _, m, e = parts(v, f)
            up = f.frac + 6 + (e + f.frac & 1)
            m, e = m << up, e - up
            root = math.isqrt(m)
            v = self.rounded(0, root << 1 | (root * root != m), e // 2 - 1, f)
        self.result(i.sa, fmt, v)

    def float_compare(self, i):
        _, cond, fmt = i.op.split('.')
        self.need(1)
        self.fcr31 &= ~0x3F000
        f, n = FMT[fmt], i.word & 15
        a, b = self.source(i.rd, fmt), self.source(i.rt, fmt, True)
        ka, kb = kind(a, f), kind(b, f)
        if 'nan' in ka + kb:
            if n & 8 or 'snan' in (ka, kb):
                self.cause(INVALID)
            yes = n & 1
        else:
            x, y = (-(v & ~f.sign) if v & f.sign else v for v in (a, b))
            yes = n >> 2 & 1 and x < y or n >> 1 & 1 and x == y
        self.fcr31 = self.fcr31 & ~(1 << 23) | (1 << 23 if yes else 0)

    def float_convert(self, i):
        name, fmt = i.op.rsplit('.', 1)
        to = name[-1]
        self.need(1)
        self.fcr31 &= ~0x3F000
        v = self.source(i.rd, fmt)
        if fmt in 'wl':
            v = s32(v) if fmt == 'w' else s64(v)
            if fmt == 'l' and v >> 55 not in (0, -1):       # 17.5, CVT.S and CVT.D
                self.cause(UNIMPLEMENTED)
            self.result(i.sa, to, self.rounded(int(v < 0), abs(v), 0, FMT[to]))
            return
        f = FMT[fmt]
        if to in 'sd':
            (k,), nan = self.checked((v,), f)
            g = FMT[to]
            if nan:
                out = g.qnan
            elif k == 'inf':
                out = g.inf | (g.sign if v & f.sign else 0)
            else:
                out = self.rounded(*parts(v, f), g)
            self.result(i.sa, to, out)
            return
        if kind(v, f) not in ('normal', 'zero'):
            self.cause(UNIMPLEMENTED)
        sign, m, e = parts(v, f)
        mode = {'round': 0, 'trunc': 1, 'ceil': 2, 'floor': 3}.get(name[:-2], self.fcr31 & 3)
        half = more = False
        if e >= 0:
            m <<= min(e, 64)
        else:
            half, more = bool(m >> -e - 1 & 1), bool(m & (1 << -e - 1) - 1)
            m >>= -e
        if round_up(sign, m & 1, half, more, mode):
            m += 1
        out = -m if sign else m
        limit = 31 if to == 'w' else 53
        if not -(1 << limit) <= out < 1 << limit or to == 'l' and abs(out) >= 1 << 53:
            self.cause(UNIMPLEMENTED)
        if half or more:
            self.cause(INEXACT)
        self.result(i.sa, to, out)

    def float_unimplemented(self, i):
        self.need(1)
        self.fcr31 &= ~0x3F000
        self.cause(UNIMPLEMENTED)


def i_pc(model):
    return model.pc


_METHOD = {}
for _names, _how in (
        ('sll srl sra sllv srlv srav', 'shift32'),
        ('dsll dsrl dsra dsllv dsrlv dsrav dsll32 dsrl32 dsra32', 'shift64'), ('add addu sub subu addi addiu', 'add32'),
        ('dadd daddu dsub dsubu daddi daddiu', 'add64'), ('and or xor nor andi ori xori', 'logic'),
        ('slt sltu slti sltiu', 'compare'), ('lui', 'lui'), ('mult multu dmult dmultu', 'multiply'),
        ('div divu ddiv ddivu', 'divide'), ('mfhi mflo mthi mtlo', 'hilo'), ('j jal', 'jump'),
        ('jr jalr', 'jump_register'), ('syscall break', 'trap'), ('sync', 'nothing'),
        ('lb lbu lh lhu lw lwu ld ll lld', 'loads'), ('sb sh sw sd', 'stores'), ('sc scd', 'store_if'),
        ('lwl lwr ldl ldr swl swr sdl sdr', 'part'), ('mfc0 dmfc0 mtc0 dmtc0', 'move0'),
        ('tlbr tlbwi tlbwr tlbp', 'tlb_op'), ('eret', 'eret'), ('cache', 'cache'), ('cop0.none', 'nothing0'),
        ('mfc1 dmfc1 cfc1 mtc1 dmtc1 ctc1', 'move1'), ('lwc1 ldc1 swc1 sdc1', 'load1'),
        ('fp.unimplemented', 'float_unimplemented')):
    for _name in _names.split():
        _METHOD[_name] = _how


def method_of(insn):
    """The names that follow a pattern."""
    o = insn.op
    if insn.flow == 'branch':
        how = 'conditional'
    elif insn.op[0] == 't':
        how = 'trap' if '.' not in o else 'float_convert'
    elif o.startswith('c.'):
        how = 'float_compare'
    elif o.split('.')[0] in ('add', 'sub', 'mul', 'div'):
        how = 'float2'
    elif o.split('.')[0] in ('sqrt', 'abs', 'mov', 'neg'):
        how = 'float1'
    else:
        how = 'float_convert'
    _METHOD[o] = how
    return how


class Cartridge(Memory):
    """4 MiB of RAM, the file readable at B0000000, and a word at BFFFFFF0 that ends the program."""

    def __init__(self, image, size=4 << 20):
        super().__init__(0x80000000, bytes(size))
        self.image, self.done = image, False

    def read(self, addr, size):
        at = addr & 0x1FFFFFFF
        if addr >> 32 != 1 and at >= 0x10000000 and at - 0x10000000 + size <= len(self.image):
            at -= 0x10000000
            return int.from_bytes(self.image[at:at + size], 'big')
        return super().read(addr if addr >> 32 == 1 else 0x80000000 | at, size)

    def write(self, addr, size, value):
        if addr >> 32 == 1:
            super().write(addr, size, value)
        elif addr & 0x1FFFFFFF == 0x1FFFFFF0:
            self.done = True
        else:
            super().write(0x80000000 | addr & 0x1FFFFFFF, size, value)


def boot(image, start=0x80001000):
    """A model about to run a test cartridge: what lies behind file offset 1000 copied to start."""
    m = Model(Cartridge(image))
    m.memory.data[start & 0x1FFFFFFF:(start & 0x1FFFFFFF) + min(len(image) - 0x1000, 0x100000)] = \
        image[0x1000:0x101000]
    m.pc, m.r[29] = wide(start), wide(0x803FFFF0)
    return m


def main(argv=None):
    p = argparse.ArgumentParser(description='Runs a test cartridge on the plain VR4300 model.')
    p.add_argument('file')
    p.add_argument('--steps', type=int, default=50_000_000, help='stop after so many instructions')
    p.add_argument('--show', type=lambda v: int(v, 16), help='print nine words from this address at the end')
    a = p.parse_args(argv)
    with open(a.file, 'rb') as f:
        m = boot(f.read())
    while not m.memory.done and m.steps < a.steps:
        m.step()
        if m.raised:
            print(f'exception {m.raised} at {m.cop0[EPC] & M32:08x}, bad address {m.cop0[BADVADDR] & M32:08x}')
            break
    print(f'{m.steps} instructions, {"ended by itself" if m.memory.done else "stopped"} at {m.pc & M32:08x}')
    if a.show:
        print(' '.join(f'{m.memory.read(a.show + 4 * n, 4):08x}' for n in range(9)))
    return 0 if m.memory.done else 1


if __name__ == '__main__':
    sys.exit(main())
