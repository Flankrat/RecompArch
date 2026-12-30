# SPDX-License-Identifier: GPL-3.0-or-later
"""Tests for tools/ps2/vu_translate.py on programs put together here (no game data):
  * its reading of the instruction table, blocks, and what it refuses or leaves to the stepper;
  * random programs, compiled, against the stepper of runtime/ps2/vu.cpp: the same registers, memory, flags
    and things on their way after every slice of cycles;
  * the widened numbers of ee_wide.h against the plain functions of ee_float.h, its division and roots against the
    same digit by digit, and one program built plain and
    with AVX2 into one binary (these need clang++, and are skipped without it).

  python -m unittest discover -s tools/tests      (from the repo root)
  RECOMP_PS2_SEEDS=50 for more programs, RECOMP_PS2_FLAGS="-O2 -mavx2" for other ways to compile them
"""
import os
import random
import shutil
import struct
import subprocess
import sys
import tempfile
import unittest

TOOLS = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
ROOT = os.path.dirname(TOOLS)
sys.path[:0] = [os.path.join(TOOLS, "ps2"), TOOLS, os.path.join(TOOLS, "tests")]
import build_library  # noqa: E402
import vu_find  # noqa: E402
import vu_translate as vt  # noqa: E402
from cxx_compiler import find_cxx  # noqa: E402

END, HAND, NUMBER, LOWER = 1 << 30, 1 << 29, 1 << 31, 1 << 31


def special(name):
    n = next(n for n, op in vt.SPECIAL.items() if op.name == name)
    return n if n < 0x40 else n & 3 | 0x3C | (n - 0x40 & 0x7C) << 4


def low(name, t=0, s=0, imm=0):
    """A lower instruction with a main code of its own."""
    return next(n for n, op in vt.LOWER.items() if op.name == name) << 25 | t << 16 | s << 11 | imm & 0x7FF


NOP, IDLE = special("nop"), LOWER | special("move")


def memory(pairs, at=0, size=0):
    data = bytes(at) + b"".join(struct.pack("<2I", lo, up) for up, lo in pairs)
    return data + bytes(max(0, size - len(data)))


def random_program(rng, unit, pairs=120):
    """Any instructions, small loops, calls and returns, a few numbers, M and E bits, words that are no instruction."""
    uppers = [op.name for n, op in vt.SPECIAL.items() if vt.upper(special(op.name))]
    lowers = [("special", op.name) for op in vt.SPECIAL.values() if not vt.upper(special(op.name))] + \
             [("main", op.name) for op in vt.LOWER.values() if op.name not in vt.BRANCHES]
    exact = {op.name for op in vt.SPECIAL.values() if op.flags & vt.MAC}
    others = [name for name in uppers if name not in exact and name not in ("nop", "clip")]
    reads_fs = [name for name in "move mr32 mtir div rsqrt sq sqi sqd".split()]
    if rng.random() < 0.7:   # the slow functions rarely: they'd hide everything else
        slow = {op.name for op in vt.SPECIAL.values() if op.pipe == "EFU" and op.cycles > 20}
        lowers = [x for x in lowers if x[1] not in slow]
    registers = rng.choice([3, 6, 31])   # few registers: much waiting
    out, slot = [], False
    for n in range(pairs):
        def fields(word):
            keep = 0x01FFF800 if word & 0x3C == 0x3C else 0x01FFFFC0
            r = (rng.getrandbits(4) << 21 | rng.randint(0, registers) << 16 | rng.randint(0, registers) << 11 | rng.randint(0, registers) << 6)
            return word | r & keep
        up = fields(special(rng.choice(uppers))) if rng.random() < 0.7 else NOP
        kind, name = rng.choice(lowers)
        if kind == "special":
            lo = LOWER | fields(special(name))
        else:
            lo = low(name, rng.randint(0, registers), rng.randint(0, registers), rng.getrandbits(11)) | rng.getrandbits(4) << 21
        was_slot, odd = slot, rng.random() < 0.005    # a branch or an end where the translator gives up
        if (not slot or odd) and rng.random() < 0.15:
            name = rng.choice(sorted(vt.BRANCHES))
            if name in ("b", "jalr") and rng.random() < 0.7:
                name = "ibne"
            lo = low(name, rng.randint(0, 5), rng.randint(0, 5), rng.randint(-min(n, 12), 12))
            if name in ("bal", "jr") and rng.random() < 0.9:   # calls that find their way back
                lo = low(name, 15 if name == "bal" else 0, 15, rng.randint(1, 12))
            slot = True
            if out and not was_slot and rng.random() < 0.3:   # it often has to wait for a load
                reg = lo >> (16 if rng.random() < 0.5 else 11) & 15   # (or still sees the old value)
                before = low("ilw", reg, 0, rng.getrandbits(6)) | rng.getrandbits(4) << 21 if rng.random() < 0.5 else low("iaddiu", reg, 0, rng.getrandbits(3))
                out[-1] = (out[-1][0] & ~(NUMBER | END), before)
        else:
            slot = False
            if rng.random() < 0.02:   # both judge
                up, lo = fields(special("clip")), low("fcset", imm=rng.getrandbits(11))
            elif rng.random() < 0.08:   # the lower one reads what the upper one writes, and must see the old value
                reg, up = rng.randint(1, registers), special(rng.choice(others)) | rng.randint(1, 15) << 21
                up |= rng.randint(0, registers) << 11 | (reg << 16 if vt.upper(up).writes == "FT" else rng.randint(0, registers) << 16 | reg << 6)
                name = rng.choice(reads_fs)
                word = next((n << 25 for n, op in vt.LOWER.items() if op.name == name), None) or LOWER | special(name)
                lo = word | rng.randint(1, 15) << 21 | rng.randint(0, registers) << 16 | reg << 11
        r = rng.random()
        if r < 0.03:
            up |= NUMBER
            slot = False
        elif r < 0.05:
            up |= HAND
        elif r < 0.055 and not slot:
            up |= END
        if rng.random() < 0.0005:
            lo = 0x7FFFFFFF
        out.append((up, lo))
    return memory(out + [(NOP | END, IDLE), (NOP, IDLE)], 0, vt.SIZES[unit])


def moved(data, by):
    """The same program `by` bytes further on: what goes over the end of the memory is at its beginning."""
    return data[-by:] + data[:-by] if by else data


# ee_wide.h, as it is compiled here (its AVX2 half or the other one), against the plain functions of ee_float.h.
NUMBERS = r"""
#include <cstdio>
#include <cstdlib>
#include <random>
#include "ps2/vu_built.h"
using namespace ee;
static std::mt19937_64 rng;
static uint32_t seen[8]; // numbers used again, or with the other sign: sums that are nearly or exactly 0
static uint32_t Number()
{
    const uint64_t r = rng();
    const uint32_t few = r >> 40 & 31;
    uint32_t m = (uint32_t)r & 0x7FFFFF, e;
    switch (r >> 32 & 7) // mantissas with few bits set or clear are where carries go wrong
    {
    case 0: m &= ~0u << few % 24; break;
    case 1: m |= 0x7FFFFFu >> few % 24; break;
    case 2: m = 1u << few % 23; break;
    case 3: m &= 0xFF; break;
    default: break;
    }
    switch (r >> 36 & 7)
    {
    case 0: e = r >> 45 & 3; break;           // 0, a denormal, next to nothing
    case 1: e = 255 - (r >> 45 & 3); break;   // the biggest
    case 2: e = 62 + (r >> 45 & 3); break;    // products at the lower edge
    case 3: e = 190 + (r >> 45 & 3); break;   // and at the upper one
    default: e = 112 + (r >> 45 & 31);
    }
    uint32_t& s = seen[r >> 50 & 7];
    if ((r >> 53 & 7) == 0)
        return s ^ (uint32_t)(r >> 63) << 31;
    return s = (uint32_t)(r >> 63) << 31 | e << 23 | m;
}
// The divider, one digit after the other as PCSX2's exact floats do it (PS2Float.cpp, pull request 12001, GPL-3.0+). FDigits
// works out three digits' next steps at once and must choose the same ones.
static uint32_t Digits(uint32_t rest, uint32_t divisor, bool root)
{
    uint32_t sum = rest, carry = 0, so_far = 0;
    int digit = 1;
    const auto next_digit = [](uint32_t s, uint32_t c) {
        const uint32_t low = (1u << 24) - 1;
        const int32_t estimate = (int32_t)(((s & ~low) + c) | (s & low));
        return estimate >= 1 << 23 ? 1 : estimate < -(1 << 24) ? -1 : 0;
    };
    for (int i = 0; i < 25; i++)
    {
        const uint32_t amount = root ? so_far * 2 + (uint32_t)(digit * (1 << (24 - i))) : divisor;
        so_far += (uint32_t)(digit * (1 << (24 - i)));
        const uint32_t add = digit > 0 ? ~amount : digit < 0 ? amount : 0;
        carry += digit > 0;
        const uint32_t u = sum ^ carry, s = u ^ add, c = ((sum & carry) | (u & add)) << 1;
        digit = digit ? next_digit(s, c) : next_digit(sum, carry);
        sum = s << 1, carry = c << 1;
    }
    return so_far;
}
static U4 Numbers() { return U4{Number(), Number(), Number(), Number()}; }
int main(int argc, char** argv)
{
    rng.seed((uint64_t)atoi(argv[1]));
    const int rounds = atoi(argv[argc - 1]);
    const char* const names[] = {"add", "sub", "mul", "madd", "msub", "mul by 1", "madd by 1", "msub by 1", "+ 0", "- 0"};
    const uint32_t one = 0x3F800000;
    U4 acc{}, over{};
    wide::Acc now = wide::WidenAcc(acc, over);
    int bad = 0, special[2] = {};
    for (int n = 0; n < rounds; n++)
    {
        const uint32_t a = FMantissa(Number()) << 2, b = FMantissa(Number()) << 2, c = FMantissa(Number()) << (1 + n % 2);
        if ((FDigits<false>(a, b) != Digits(a, b, false) || FDigits<true>(c, 0) != Digits(c, 0, true)) && ++bad < 4)
            std::printf("divider: %08x %08x, root %08x\\n", a, b, c);
    }
    // The multiplier's missing carry alone: products with next to nothing below the bits that are kept, four different ones at a time.
    int missing = 0, close = 0;
    for (int n = 0; n < rounds / 30; n++)
    {
        U4 a, b, want;
        for (int k = 0; k < 4; k++)
        {
            do
                a[k] = Number(), b[k] = Number();
            while (FIsZero(a[k]) || FIsZero(b[k]) || (((uint64_t)FMantissa(a[k]) * FMantissa(b[k]) & 0x7FFFFF) >= 0x8000 && (k != n % 5)));
            const uint32_t ma = FMantissa(a[k]), mb = FMantissa(b[k]);
            const uint64_t full = (uint64_t)ma * mb, real = FMulMantissa(ma, mb);
            close += (full & 0x7FFFFF) < 0x8000, missing += real != full;
            want[k] = FMul(a[k], b[k]).v;
        }
        const wide::Out o = wide::Mul(wide::Widen(a), wide::Widen(b));
        if (Any4(wide::Narrow(o.v) ^ want) && ++bad < 4)
            for (int k = 0; k < 4; k++)
                std::printf("carry: %08x %08x: %08x, wanted %08x\n", a[k], b[k], wide::Narrow(o.v)[k], want[k]);
    }
    std::printf("%d products with nearly nothing below, in %d the carry is missing\n", close, missing);
    if (missing < close / 20 || missing > close * 19 / 20)
        bad++;
    // Round first numbers have an answer of their own: every lower half of the second, with 1 and three others whose lowest 15 bits are 0. And the ones
    // that just miss it: only the highest of those bits is set.
    for (uint32_t n = 0; n < 0x20000; n++)
    {
        const uint32_t low = n & 0xFFFF, not_quite = n >> 16 << 14, some = (uint32_t)rng();
        const U4 a{0x3F800000 | not_quite, 0x3F800000 | (some & 0xFF8000 & 0x7FFFFF) | not_quite, 0xBF400000 | not_quite, low & 1 ? 0u : 0x80000000u}, b{0x3F800000 | low, 0x40000000 | (some & 0x7F) << 16 | low, 0xC2550000 ^ low, 0x3F810000 | low};
        U4 want;
        for (int k = 0; k < 4; k++)
            want[k] = FMul(a[k], b[k]).v;
        if (const wide::Out o = wide::Mul(wide::Widen(a), wide::Widen(b)); Any4(wide::Narrow(o.v) ^ want) && ++bad < 4)
            std::printf("round: %08x: %08x %08x %08x %08x\n", n, wide::Narrow(o.v)[0], wide::Narrow(o.v)[1], wide::Narrow(o.v)[2], wide::Narrow(o.v)[3]);
    }
    for (int n = 0; n < rounds; n++)
    {
        const uint32_t op = rng() % 10;
        U4 a = Numbers(), b = Numbers();
        if (op == 1 && n % 3 == 0) b = a;
        if (op >= 5) { const uint32_t v = op < 8 ? one : 0; b = U4{v, v, v, v}; }
        const wide::Num x = wide::Widen(a), y = wide::Widen(b);
        const wide::Out o = op == 0 ? wide::Add(x, y) : op == 1 ? wide::Sub(x, y) : op == 2 ? wide::Mul(x, y) : op == 3 ? wide::MulAdd<false>(now, x, y) :
                            op == 4 ? wide::MulAdd<true>(now, x, y) : op == 5 ? wide::MulByOne(x) : op == 6 ? wide::MulAddOne<false>(now, x) :
                            op == 7 ? wide::MulAddOne<true>(now, x) : op == 8 ? wide::AddZero(x) : wide::SubZero(x);
        U4 want, want_over{};
        uint32_t flags = 0;
        for (int k = 0; k < 4; k++)
        {
            const FloatResult r = op == 0 || op == 8 ? FAdd(a[k], b[k]) : op == 1 || op == 9 ? FSub(a[k], b[k]) : op == 2 || op == 5 ? FMul(a[k], b[k]) :
                                  FMulAdd(acc[k], over[k] != 0, a[k], b[k], op == 4 || op == 7);
            want[k] = r.v;
            want_over[k] = r.flags & F_OVER ? ~0u : 0;
            flags |= (FIsZero(r.v) * 1u | (r.v >> 31) << 4 | (r.flags & F_UNDER ? 1u : 0u) << 8 | (r.flags & F_OVER ? 1u : 0u) << 12) << (3 - k);
        }
        special[0] += (flags & 0xF000) != 0, special[1] += (flags & 0xF00) != 0;
        const vu::CalcFlags f = vu::FlagsOf<15>(o);
        const U4 v = wide::Narrow(o.v);
        if (Any4(v ^ want) || vu::MacBits(f) != flags)
            if (++bad < 4)
                for (int k = 0; k < 4; k++)
                    std::printf("%s: %08x %08x, accumulator %08x: %08x, wanted %08x; flags %04x, wanted %04x\n", names[op], a[k], b[k], acc[k], v[k], want[k], vu::MacBits(f), flags);
        if (n % 3) // the accumulator goes on, or a new one
            acc = want, over = want_over, now = wide::BlendAcc<15>(now, o);
        else
        {
            acc = Numbers(), over = U4{};
            for (int k = 0; k < 4; k++)
                acc[k] = FIsZero(acc[k]) ? acc[k] & FSIGN : acc[k];
            now = wide::WidenAcc(acc, over);
        }
        const Float4 back = wide::NarrowAcc(now);
        if ((Any4(back.v ^ acc) || Any4(back.over ^ over)) && ++bad < 4)
            std::printf("%s: the accumulator\n", names[op]);
    }
    std::printf("%d rounds, %d too big, %d too small, %d bad\n", rounds, special[0], special[1], bad);
    return bad || !special[0] || !special[1];
}
"""

# One program in two builds in one binary: each must give the stepper's answer.
TWICE = r"""
#include <cstdio>
#include <vector>
#include "ps2/vu_built.h"
extern const vu::Library built_plain, built_avx2;
int main()
{
    std::vector<uint8_t> mem(0x4000), code(0x4000);
    vu::Machine m[3];
    const vu::Library* const with[3] = {nullptr, &built_plain, &built_avx2};
    for (int k = 0; k < 3; k++)
    {
        vu::Reset(m[k], 1, mem.data(), code.data());
        vu::Upload(m[k], 0, built_plain.pieces[0]->code[0].words, built_plain.pieces[0]->code[0].bytes);
        m[k].library = with[k];
        for (uint32_t n = 0; n < 4; n++)
            m[k].vf[1].w[n] = 0x3F800000 + n * 0x100000, m[k].vf[2].w[n] = 0x40000000 + n * 0x200000;
        vu::Start(m[k], 0);
        vu::Run(m[k], 1000);
        if (m[k].running || (k && !m[k].pairs_built) || __builtin_memcmp(&m[k].vf, &m[0].vf, sizeof m[0].vf) || __builtin_memcmp(&m[k].acc, &m[0].acc, 16) ||
            m[k].mac != m[0].mac || m[k].status != m[0].status || m[k].mac_new != m[0].mac_new || m[k].p != m[0].p)
            return std::printf("build %d: accumulator %08x, stepped %08x\n", k, m[k].acc.w[0], m[0].acc.w[0]), 1;
    }
    return 0;
}
"""

DRIVER = r"""
#include <cstdio>
#include <cstdlib>
#include <random>
#include <vector>
#include "ps2/vu_built.h"
extern const vu::Library vu_programs;
using namespace vu;
struct Side
{
    std::vector<uint8_t> mem = std::vector<uint8_t>(0x4000), code = std::vector<uint8_t>(0x4000), mem1 = mem, code1 = code;
    Machine m, other;
    uint64_t kicks = 0;
};
static void Kick(Unit& u, uint32_t address)
{
    Side& s = *(Side*)u.user;
    s.kicks = s.kicks * 1000003 + address * 31 + (uint64_t)s.m.cycles;
}
static const char* what;
static bool Same(const Side& a, const Side& b)
{
    const Machine &x = a.m, &y = b.m;
#define SAME(f) if (__builtin_memcmp(&x.f, &y.f, sizeof x.f)) return what = #f, false
    SAME(cycles); SAME(pc); SAME(running); SAME(handover); SAME(ending); SAME(branch); SAME(vf); SAME(acc); SAME(acc_over); SAME(vi);
    SAME(r); SAME(i); SAME(q); SAME(p); SAME(status); SAME(mac); SAME(clip); SAME(mac_new); SAME(clip_new); SAME(status_set);
    SAME(q_new); SAME(div_flags); SAME(p_new); SAME(problem); SAME(flags_count); SAME(q_coming); SAME(p_coming);
    if (x.branch) { SAME(target); SAME(again); if (x.again) SAME(next_target); }
    if (x.q_coming) SAME(q_at);
    if (x.p_coming) SAME(p_at);
    const int64_t now = x.cycles + 1; // (what is ready for the next pair is ready)
    for (int r = 0; r < 32; r++)
        for (int n = 0; n < 4; n++)
            if (std::max(x.vf_ready[r][n], now) != std::max(y.vf_ready[r][n], now)) return what = "vf_ready", false;
    for (int r = 0; r < 16; r++)
        if (std::max(x.vi_ready[r], now) != std::max(y.vi_ready[r], now)) return what = "vi_ready", false;
    for (uint32_t n = 0; n < x.flags_count; n++)
    {
        const auto &f = x.flags_coming[(x.flags_first + n) & 3], &g = y.flags_coming[(y.flags_first + n) & 3];
        if (f.at != g.at || f.which != g.which ||
            ((f.which & (SETS_MAC | SETS_STATUS)) && f.mac != g.mac) || ((f.which & SETS_CLIP) && f.clip != g.clip) ||
            ((f.which & SETS_STATUS) && f.status_set != g.status_set)) return what = "flags_coming", false;
    }
    const bool old = x.old_left > 1, old2 = y.old_left > 1;
    if (old != old2 || (old && (x.old_reg != y.old_reg || x.old_value != y.old_value))) return what = "old_value", false;
    if (a.mem != b.mem) return what = "memory", false;
    if (a.kicks != b.kicks) return what = "lists handed over", false;
    if (__builtin_memcmp(a.other.vf, b.other.vf, sizeof a.other.vf) || __builtin_memcmp(a.other.vi, b.other.vi, sizeof a.other.vi)) return what = "the other unit", false;
    return true;
}
// t.exe SEED ROUNDS CYCLES [CHANGE]: every program of the library, built and stepped.
int main(int argc, char** argv)
{
    if (argc == 1) return !HasAvx2();
    std::mt19937 rng((uint32_t)atoi(argv[1]));
    const int rounds = atoi(argv[2]), longest = atoi(argv[3]);
    const bool change = argc > 4;
    int64_t built = 0, all = 0;
    int bad = 0;
    for (uint32_t n = 0; n < vu_programs.count; n++)
    {
        const Piece& p = *vu_programs.pieces[n];
        Side s[2];
        for (Side& a : s)
        {
            Reset(a.m, p.unit, a.mem.data(), a.code.data());
            Reset(a.other, 1, a.mem1.data(), a.code1.data());
            a.m.user = &a, a.m.kick = Kick, a.m.top = 0x123, a.m.itop = 0x45;
            if (p.unit == 0) a.m.other = &a.other;
            for (uint32_t k = 0; k < p.code_count; k++) Upload(a.m, p.code[k].address, p.code[k].words, p.code[k].bytes);
        }
        s[0].m.library = &vu_programs;
        auto number = [&]() -> uint32_t { const uint32_t v = rng(); switch (rng() & 7) { case 0: return v; case 1: return v & 0xFFFF; case 2: return v | 0x7F800000; default: return (v & 0x807FFFFF) | (112 + rng() % 32) << 23; } };
        for (int round = 0; round < rounds && !bad; round++)
        {
            if (!s[0].m.running || (change && rng() % 4 == 0)) // (many of them never end)
            {
                for (int k = 0; k < 8; k++)
                {
                    const uint32_t reg = 1 + rng() % 31, lane = rng() & 3, v = number(), vi = 1 + rng() % 15, w = rng() & 0xFFFF, at = rng() % 0x3FFC, b = number();
                    for (Side& a : s) a.m.vf[reg].w[lane] = v, a.m.vi[vi] = w, __builtin_memcpy(&a.mem[at], &b, 4);
                }
                if (change && round > rounds / 2) // another program in its place: the built one must not run
                {
                    const Stretch& t = p.code[rng() % p.code_count]; // (a lane of one of its pairs)
                    const uint32_t at = (rng() % (t.bytes / 8)) * 8 + 4, word = t.words[at / 4] ^ 1u << 21;
                    for (Side& a : s) for (uint32_t k = 0; k < p.code_count; k++) Upload(a.m, p.code[k].address, p.code[k].words, p.code[k].bytes);
                    for (Side& a : s) Upload(a.m, t.address + at, &word, 4);
                }
                else if (change)
                    for (Side& a : s) for (uint32_t k = 0; k < p.code_count; k++) Upload(a.m, p.code[k].address, p.code[k].words, p.code[k].bytes);
                // Now and then there is time for everything to arrive before the next start.
                if (rng() & 1) for (Side& a : s) a.m.cycles += 60;
                for (Side& a : s) Start(a.m, p.start);
                // Built code begins with nothing on its way. When something is, it must notice, and leave the start to the stepper.
                const uint32_t kind = rng() % 16, reg = 1 + rng() % 6, value = rng(), wait = 2 + rng() % 3;
                for (Side& a : s)
                {
                    Machine& m = a.m;
                    if (kind == 0) m.vf_ready[reg][value & 3] = m.cycles + wait;
                    if (kind == 1) m.vi_ready[reg] = m.cycles + wait;
                    if (kind == 2 && !m.flags_count) m.flags_count = 1, m.flags_coming[m.flags_first] = {m.cycles + wait, value & 0xFFFF, 0, 0, SETS_MAC};
                    if (kind == 3 && !m.q_coming) m.q_coming = true, m.q_at = m.cycles + wait, m.q_new = value, m.div_flags = 0x10;
                    if (kind == 4 && !m.p_coming) m.p_coming = true, m.p_at = m.cycles + wait, m.p_new = value;
                    if (kind == 5) m.old_left = 2, m.old_reg = reg, m.old_value = value & 0xFFFF;
                    if (kind == 6) m.branch = 1, m.target = (value & 63) * 8;
                }
                if (change && round > rounds / 2 && s[0].m.piece) return std::printf("a built program ran in place of another\n"), 1;
            }
            else if (change && round <= rounds / 2 && rng() % 16 == 0) // the program is changed while it runs, until its next start
            {
                const Stretch& t = p.code[rng() % p.code_count];
                const uint32_t at = (rng() % (t.bytes / 8)) * 8 + 4, word = t.words[at / 4] ^ 1u << 22;
                for (Side& a : s) Upload(a.m, t.address + at, &word, 4);
            }
            const int64_t cycles = 1 + rng() % (uint32_t)longest;
            const bool hand = rng() % 4 == 0;
            for (Side& a : s) Run(a.m, cycles, hand);
            if (!Same(s[0], s[1]))
                std::printf("program %u (start %x), round %d: %s differs, pc %x and %x, cycle %lld and %lld\n", n, p.start, round, what,
                            s[0].m.pc, s[1].m.pc, (long long)s[0].m.cycles, (long long)s[1].m.cycles), bad++;
        }
        built += s[0].m.pairs_built, all += s[0].m.pairs_built + s[0].m.pairs_stepped;
        if (s[0].m.pairs_built + s[0].m.pairs_stepped != s[1].m.pairs_stepped) std::printf("the pairs were counted wrong\n"), bad++;
        if (bad) break;
    }
    std::printf("%lld pairs, %.1f %% built\n", (long long)all, all ? 100.0 * (double)built / (double)all : 0);
    return bad != 0;
}
"""


# Asked of the processor itself: the compiler's own question (__builtin_cpu_supports) needs a library that a Windows program doesn't have.
HAS_AVX2 = r"""
#if defined(__x86_64__)
struct Said { unsigned a, b, c, d; }; // (not <cpuid.h>: its macro clashes with Windows' <intrin.h>)
static Said Ask(unsigned leaf)
{
    Said s;
    __asm__ volatile("cpuid" : "=a"(s.a), "=b"(s.b), "=c"(s.c), "=d"(s.d) : "a"(leaf), "c"(0));
    return s;
}
static bool HasAvx2()
{
    if (Ask(0).a < 7 || !(Ask(1).c >> 27 & 1)) // (the system says which registers it keeps)
        return false;
    unsigned saved, high;
    __asm__ volatile("xgetbv" : "=a"(saved), "=d"(high) : "c"(0));
    return (saved & 6) == 6 && (Ask(7).b >> 5 & 1);
}
#else
static bool HasAvx2() { return false; }
#endif
"""


class ReadTest(unittest.TestCase):
    def test_table(self):
        self.assertEqual(len(vt.SPECIAL) + len(vt.LOWER), 164)
        for table in (vt.SPECIAL, vt.LOWER):
            for op in table.values():
                self.assertTrue(op.name not in vt.BRANCHES or op.pipe == "BRANCH", op.name)
                self.assertTrue(op.name in vt.BRANCHES or op.pipe != "BRANCH", op.name)
        names = {op.name for t in (vt.SPECIAL, vt.LOWER) for op in t.values()}
        self.assertLessEqual(set(vt.SETS_VI) | vt.BRANCHES, names)

    def test_blocks(self):
        """A loop entered with nothing on its way and with a register still coming: built twice."""
        add = special("addx") | 15 << 21 | 1 << 11 | 1 << 6
        p = vt.Program(memory([(NOP, IDLE), (add, IDLE), (NOP, low("ibne", 1, 0, -2)), (add, IDLE), (NOP | END, IDLE), (NOP, IDLE)]), 1, 0)
        self.assertEqual(len(p.reached), 4)   # (the slots belong to their branch)
        self.assertEqual(sorted(at for at, _ in p.blocks), [0, 8, 8, 0x20])
        self.assertEqual({len(s.late) for at, s in p.blocks if at == 8}, {0, 4})

    def test_comes_back_from_calls(self):
        p = vt.Program(memory([(NOP, low("bal", 5, imm=3)), (NOP, IDLE), (NOP | END, IDLE), (NOP, IDLE), (NOP, low("jr", s=5)), (NOP, IDLE)]), 1, 0)
        self.assertEqual(p.returns, [16])
        self.assertEqual({at for at, _ in p.blocks}, {0, 16, 32})

    def test_long_blocks_are_cut(self):
        """The main processor may look after a few cycles: built code must find a place to go on soon."""
        p = vt.Program(memory([(NOP, IDLE)] * 40 + [(NOP | END, IDLE), (NOP, IDLE)]), 1, 0)
        self.assertEqual([at // 8 for at, _ in p.blocks], [0, vt.LONGEST, 2 * vt.LONGEST, 3 * vt.LONGEST])

    def test_blocks_in_single_pairs(self):
        """For the end of a slice in which no whole block fits: every place inside a block can be gone on from, a branch only with the pair behind it."""
        p = vt.Program(memory([(NOP, IDLE)] * 5 + [(NOP, low("b", imm=3)), (NOP, IDLE)] + [(NOP, IDLE)] * 2 + [(NOP | END, IDLE), (NOP, IDLE)]), 1, 0)
        self.assertEqual({at // 8: b.pairs for (at, _), b in p.blocks.items()}, {0: 7, 9: 2})
        self.assertEqual({at // 8: b.pairs for (at, _), b in p.singles.items()}, {0: 1, 1: 1, 2: 1, 3: 1, 4: 1, 5: 2})
        for (at, state), b in p.singles.items():
            if at < 5 * 8:
                self.assertIn((b.behind, b.state), p.singles)
        self.assertEqual(vt.translate([p]).split("_singles[] = {\n")[1].split("};")[0].count("&bodies["), 1)  # (the others are rows of the first table: no whole block begins there)

    def test_bodies_are_shared(self):
        """What a block does is written once for all blocks that do the same, and never for two of which one does something else."""
        add, ends = special("addx") | 15 << 21 | 1 << 11 | 1 << 6, [(NOP | END, IDLE), (NOP, IDLE)]
        def of(pairs, unit=1, start=0, head=0):
            """The bodies of a program, those of the block at `head`."""
            p = vt.Program(memory([(NOP, IDLE)] * (start // 8) + pairs), unit, start)
            return {p.body(at, state) for at, state in p.blocks if at == start + head}
        base = [(add, IDLE), (NOP, low("ibne", 1, 0, 1)), (NOP, IDLE), *ends]
        self.assertEqual(len(of(base)), 1)
        # The same elsewhere: the same body, which is told where it lies.
        self.assertEqual(of(base), of(base, start=0x200))
        # One thing different each time: the unit, a register, a lane, a branch's distance and kind, the number of pairs, the pair behind a branch,
        # a number in a lower word, an M bit.
        others = [of(base, unit=0), of([(add ^ 1 << 6, IDLE), *base[1:]]), of([(add ^ 1 << 21, IDLE), *base[1:]]), of([base[0], (NOP, low("ibne", 1, 0, 2)), *base[2:]]),
                  of([base[0], (NOP, low("ibeq", 1, 0, 1)), *base[2:]]), of([(add, IDLE), *base]), of([*base[:2], (add, IDLE), *ends]),
                  of([(add | NUMBER, 5), *base[1:]]), of([(add | NUMBER, 6), *base[1:]]), of([*base[:2], (NOP | HAND, IDLE), *ends])]
        every = [of(base), *others]
        self.assertEqual(len(set.union(*every)), sum(map(len, every)))
        # Which flags are on their way when it begins, and whether somebody looks at them: the same pairs, but not the same body.
        look = [(NOP, low("fmand", 2, 1))] + ends
        came = [of([(up, IDLE)] + [(NOP, IDLE)] * wait + [(NOP, low("b", imm=1)), (NOP, IDLE), *look], head=8 * (wait + 2 + 1)) for up, wait in ((NOP, 0), (add, 0), (add, 1), (add, 9))]
        self.assertEqual([len(c) for c in came], [1] * 4)
        self.assertEqual(came[0], came[3])      # nothing on its way: long over
        self.assertNotEqual(came[0], came[1])
        # Waiting time alone makes no other body: the table holds it.
        reads = special("addx") | 15 << 21 | 1 << 11 | 7 << 6
        p = vt.Program(memory([(add, IDLE), (NOP, low("b", imm=1)), (NOP, IDLE), (reads, IDLE), *ends]), 1, 0)
        q = vt.Program(memory([(add, IDLE), (NOP, IDLE), (NOP, low("b", imm=1)), (NOP, IDLE), (reads, IDLE), *ends]), 1, 0)
        a, b = (next((k, x.blocks[k]) for k in x.blocks if k[0] == at) for x, at in ((p, 0x18), (q, 0x20)))
        self.assertNotEqual((a[1].last, a[1].cycles), (b[1].last, b[1].cycles))

    def test_old_value_passes(self):
        """A branch right behind a write still sees the value before it, but not when its pair had to wait meanwhile."""
        add = lambda to, a: special("addx") | 15 << 21 | a << 11 | to << 6
        for reads, left in ((3, 1), (1, 0)):
            p = vt.Program(memory([(add(1, 2), low("iaddiu", 1, 0, 5)), (add(4, reads), low("ibne", 1, 0, 1)), (NOP, IDLE), (NOP | END, IDLE), (NOP, IDLE)]), 1, 0)
            self.assertIn(f"m.old_left = {left};", next(line for line in vt.translate([p]).splitlines() if "op_ibne" in line))

    def test_leaves_to_the_stepper(self):
        twice = [(NOP, low("b", imm=1)), (NOP, low("b", imm=1)), (NOP, IDLE)]
        for pairs in ([(NOP, 0x7FFFFFFF)], twice, [(NOP | END, low("b", imm=1)), (NOP, IDLE)], [(NOP | END, IDLE), (NOP | END, IDLE)]):
            with self.assertRaises(vt.VuError):
                vt.Program(memory(pairs), 1, 0)
            p = vt.Program(memory([(NOP, IDLE)] + pairs), 1, 0)   # one good pair, then out
            self.assertEqual(p.reached, {0})

    def test_refuses(self):
        good = memory([(NOP | END, IDLE), (NOP, IDLE)])
        for data, unit, start in ((bytes(0x4001), 1, 0), (bytes(0x1001), 0, 0), (good, 1, 4), (good, 1, 0x4000), (good, 0, 0x1000), (good, 1, -8)):
            with self.assertRaises(vt.VuError):
                vt.Program(data, unit, start)
        with self.assertRaises(vt.VuError):
            vt.translate([vt.Program(good, 1, 0)], "no name")

    def test_no_end_to_states(self):
        """Calls and register jumps multiply the states; what comes out stays in proportion to the program."""
        for seed in range(3):
            p = vt.Program(random_program(random.Random(seed), 1, 2000), 1, 0)
            self.assertLessEqual(len(p.blocks), vt.MAX_STATES * len(p.reached))


class FindTest(unittest.TestCase):
    ADD = special("addx") | 15 << 21 | 1 << 11 | 1 << 6
    PROGRAM = [(ADD, IDLE)] * 6 + [(NOP | END, LOWER | special("xgkick")), (NOP, IDLE)]

    @staticmethod
    def order(pairs, address):
        return struct.pack("<I", 0x4A << 24 | (len(pairs) & 0xFF) << 16 | address // 8) + memory(pairs)

    def test_orders(self):
        rng = random.Random(3)
        junk = bytes(rng.getrandbits(8) for _ in range(5000)) + bytes(1000)
        data = junk + bytes(4) + self.order(self.PROGRAM, 0x100) + junk + bytes(4) + self.order(self.PROGRAM * 2, 0)
        found = vu_find.programs(data)
        # (the second order holds two programs; xgkick says that it is unit 1)
        self.assertEqual(sorted((p.unit, p.start, len(p.reached)) for p in found), [(1, 0, 7), (1, 0x40, 7), (1, 0x100, 7)])

    def test_long_programs_come_in_parts(self):
        whole = [(self.ADD, IDLE)] * 300 + self.PROGRAM
        data = bytes(4) + self.order(whole[:256], 0) + bytes(4) + self.order(whole[256:], 256 * 8)
        self.assertEqual([len(p.reached) for p in vu_find.programs(data)], [307])

    def test_bare(self):
        data = b"\xFF" * 64 + memory([(self.ADD, IDLE)] * 20 + self.PROGRAM) + b"\xFF" * 64
        self.assertEqual(vu_find.programs(data), [])
        for shift in (0, 4):
            self.assertEqual([len(p.reached) for p in vu_find.programs(bytes(shift) + data, True)], [27])

    def test_other_files(self):
        rng = random.Random(4)
        for data in (b"", b"\x4A", bytes(7) + b"\x4A", bytes(1 << 16), b"\x4A" * 4096, bytes(rng.getrandbits(8) for _ in range(1 << 17)),
                     bytes(4) + self.order(self.PROGRAM, 0x3FF8), (bytes(4) + self.order(self.PROGRAM, 0))[:40]):
            self.assertEqual(vu_find.programs(data, True), [])


class RunTest(unittest.TestCase):
    def setUp(self):
        self.cxx = find_cxx()
        if not self.cxx or "g++" in os.path.basename(self.cxx[0]).replace("clang++", ""):
            self.skipTest("no clang++")

    def make(self, folder, *arguments):
        """Runs the compiler in a folder."""
        r = subprocess.run([*self.cxx, "-std=c++20", "-w", "-I", os.path.join(ROOT, "runtime"), *arguments], capture_output=True, text=True, cwd=folder)
        self.assertEqual(r.returncode, 0, r.stderr[-3000:])

    def has_avx2(self, folder):
        with open(os.path.join(folder, "has.cpp"), "w", encoding="utf-8") as f:
            f.write(HAS_AVX2 + "int main() { return !HasAvx2(); }\n")
        self.make(folder, "has.cpp", "-o", "has.exe")
        return self.start([os.path.join(folder, "has.exe")]).returncode == 0

    def test_widened_numbers(self):
        with tempfile.TemporaryDirectory() as d:
            with open(os.path.join(d, "numbers.cpp"), "w", encoding="utf-8") as f:
                f.write(NUMBERS)
            for flags in [[]] + [["-mavx2"]] * self.has_avx2(d):
                self.make(d, "-O2", *flags, "numbers.cpp", "-o", "numbers.exe")
                r = self.start([os.path.join(d, "numbers.exe"), os.environ.get("RECOMP_PS2_SEEDS", "1").split("-")[0], "600000"])
                self.assertEqual(r.returncode, 0, f"{flags}: {r.stdout}{r.stderr}")
                if os.environ.get("RECOMP_PS2_SEEDS"):
                    print(flags, r.stdout.strip())

    def test_two_builds_in_one(self):
        """Each build has its own copy of every function: what another processor needs must not end up in the plain code."""
        calc = lambda name: special(name) | 15 << 21 | 1 << 16 | 2 << 11 | (3 << 6 if name == "maddx" else 0)
        p = vt.Program(memory([(calc("addax"), IDLE), (calc("maddx"), LOWER | special("eatan") | 1 << 11), (NOP | END, IDLE), (NOP, IDLE)]), 1, 0)
        with tempfile.TemporaryDirectory() as d:
            if not self.has_avx2(d):
                self.skipTest("no AVX2 here")
            for name, text in (("plain", vt.translate([p], "built_plain")), ("avx2", vt.translate([p], "built_avx2")), ("twice", TWICE)):
                with open(os.path.join(d, name + ".cpp"), "w", encoding="utf-8") as f:
                    f.write(text)
            for level in ("-O0", "-O2"):
                self.make(d, level, "-c", "plain.cpp", "-o", "plain.o")
                self.make(d, level, "-c", "-mavx2", "avx2.cpp", "-o", "avx2.o")
                self.make(d, level, "-c", "twice.cpp", "-o", "twice.o")
                self.make(d, level, "-c", os.path.join(ROOT, "runtime", "ps2", "vu.cpp"), "-o", "vu.o")
                for order in (["plain.o", "avx2.o"], ["avx2.o", "plain.o"]):
                    self.make(d, *order, "twice.o", "vu.o", "-o", "twice.exe")
                    r = self.start([os.path.join(d, "twice.exe")])
                    self.assertEqual(r.returncode, 0, f"{level}, {order}: {r.stdout}{r.stderr}")
                nm = self.find_nm()
                if nm:  # nothing that another file could pick up by its name, but the library itself
                    names = self.start([nm, "--defined-only", "--extern-only", os.path.join(d, "avx2.o")]).stdout.split("\n")
                    self.assertEqual(self.offered_names(names), ["built_avx2"], f"{level}: {names}")

    def find_nm(self):
        """llvm-nm beside the compiler first (it reads Windows' and Linux's object files alike), then llvm-nm or nm on PATH."""
        compiler = shutil.which(self.cxx[0]) or self.cxx[0]
        beside = [os.path.join(os.path.dirname(compiler), "llvm-nm" + end) for end in (".exe", "")]
        return next((p for p in beside if os.path.isfile(p)), None) or shutil.which("llvm-nm") or shutil.which("nm")

    def test_offered_names(self):
        """The names of both kinds of object file come out alike, and only constants named after their bytes are left out."""
        self.assertEqual(self.offered_names(["avx2.o:", "0000000000000000 R built_avx2", "0000000000000000 W _ZN2vu4StepEv", ""]),
                         ["built_avx2", "_ZN2vu4StepEv"])
        self.assertEqual(self.offered_names(["00000001 a @feat.00", "00000000 R ?built_avx2@@3ULibrary@vu@@B", "00000000 R __real@3f800000",
                                             "00000000 R __xmm@000000ff000000ff000000ff000000ff", "00000000 R ??_C@_05ABCDEFGH@hello?$AA@",
                                             "00000000 T ?Step@vu@@YAXXZ", "00000000 T ??0Machine@vu@@QEAA@XZ"]),
                         ["built_avx2", "Step", "??0Machine@vu@@QEAA@XZ"])

    @staticmethod
    def offered_names(lines):
        """The names an object file offers to other files (nm --defined-only --extern-only), as plain names.
        Windows' compilers mangle a variable's name too (?built_avx2@@3ULibrary@vu@@B: the part before the first @ is the name).
        They also give each constant they keep in memory a name made of its bytes (__real@3f800000 is the float 1.0, __xmm@, __ymm@,
        ??_C@ for texts), offered to every file so that the linker keeps one copy. Two files with the same such name hold the same
        bytes, so it doesn't matter which copy the linker keeps: these are left out. Everything else (also a function of an
        AVX2 build that the plain build could pick up) stays in the list."""
        out = []
        for line in lines:
            parts = line.split()
            if not parts or line.rstrip().endswith(":") or "@feat" in line:  # file name heading; Windows' marker of safe exceptions
                continue
            name = parts[-1]
            if name.startswith(("__real@", "__xmm@", "__ymm@", "__zmm@", "??_C@")):
                continue
            if name.startswith("?") and not name.startswith("??") and "@" in name[1:]:
                name = name[1:name.index("@", 1)]   # ?name@scope@@... -> name
            out.append(name)
        return out

    def test_built_equals_stepped(self):
        cxx = self.cxx
        many = os.environ.get("RECOMP_PS2_SEEDS", "2")   # "8", or "9-16"
        seeds = range(int(many.split("-")[0]) if "-" in many else 1, int(many.split("-")[-1]) + 1)
        for seed in seeds:
            rng, programs = random.Random(seed), []
            while len(programs) < 12:
                unit = len(programs) & 1
                # Some lie over the end of the program memory, which goes on at its beginning.
                by = rng.choice([0, 0, vt.SIZES[unit] - rng.randint(1, 100) * 8])
                try:
                    programs.append(vt.Program(moved(random_program(rng, unit), by), unit, by))
                except vt.VuError:
                    pass   # (it begins with something for the stepper)
            text = vt.translate(programs)
            if seed // 2 % 2:   # some bodies are missing, as when the compiler couldn't do them: those blocks are stepped
                head, row, rest = text.partition("const Body bodies[] = {")
                names, end, rest = rest.partition("}")
                names = [n if rng.random() < 0.7 else "nullptr" for n in names.split(",")]
                text = head + row + ", ".join(names) + end + rest
            with tempfile.TemporaryDirectory() as d:
                for name, what in (("p.cpp", text), ("driver.cpp", HAS_AVX2 + DRIVER)):
                    with open(os.path.join(d, name), "w", encoding="utf-8") as f:
                        f.write(what)
                exe, inc = os.path.join(d, "t.exe"), os.path.join(ROOT, "runtime")
                def build(*extra):
                    r = self.start(cxx + ["-std=c++20", "-O1", "-w", "-I", inc, *extra, "-c", os.path.join(d, "p.cpp"), "-o", os.path.join(d, "p.o")])
                    self.assertEqual(r.returncode, 0, r.stderr[-3000:])
                    r = self.start(cxx + ["-std=c++20", "-O1", "-w", "-I", inc, *flags, os.path.join(d, "p.o"), os.path.join(d, "driver.cpp"),
                                          os.path.join(inc, "ps2", "vu.cpp"), "-o", exe])
                    self.assertEqual(r.returncode, 0, r.stderr[-3000:])
                flags = os.environ.get("RECOMP_PS2_FLAGS", "").split()
                build(*flags)
                # Every other time with the widened numbers of ee_wide.h, where the machine has what they need.
                if seed % 2 == 0 and self.start([exe]).returncode == 0:
                    with open(os.path.join(d, "p.cpp"), "w", encoding="utf-8") as f:   # (as in a game's library)
                        f.write(build_library.WIDE[0] + text + build_library.WIDE[1])
                    build(*flags, "-ffreestanding", "-nostdlibinc", "-nostdinc++", "-I", os.path.join(inc, "ps2", "kit"))
                for args in ((seed, 3000, 8), (seed, 1500, 100), (seed, 300, 3000), (seed, 300, 300, "change")):
                    r = self.start([exe, *map(str, args)])
                    self.assertEqual(r.returncode, 0, f"seed {seed}, {args}: {r.stdout}{r.stderr}")
                    if os.environ.get("RECOMP_PS2_SEEDS"):
                        print(seed, args, r.stdout.strip())

    @staticmethod
    def start(command):
        return subprocess.run(command, capture_output=True, text=True)


if __name__ == "__main__":
    unittest.main()
