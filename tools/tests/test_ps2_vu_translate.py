# SPDX-License-Identifier: GPL-3.0-or-later
"""Tests for tools/ps2/vu_translate.py on programs put together here (no game data):
  * its reading of the instruction table, blocks, and what it refuses or leaves to the stepper;
  * random programs, compiled, against the stepper of runtime/ps2/vu.cpp: the same registers, memory, flags
    and things on their way after every slice of cycles (skipped without clang++).

  python -m unittest discover -s tools/tests      (from the repo root)
  RECOMP_PS2_SEEDS=50 for more programs, RECOMP_PS2_FLAGS="-O2 -mavx2" for other ways to compile them
"""
import os
import random
import struct
import subprocess
import sys
import tempfile
import unittest

TOOLS = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
ROOT = os.path.dirname(TOOLS)
sys.path[:0] = [os.path.join(TOOLS, "ps2"), TOOLS, os.path.join(TOOLS, "tests")]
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
#if defined(__x86_64__)
    if (argc == 1) return !__builtin_cpu_supports("avx2");
#endif
    if (argc == 1) return 1;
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
                    const uint32_t word = p.code[0].words[1] ^ 1u << 21; // (a lane of the first pair)
                    for (Side& a : s) Upload(a.m, p.code[0].address + 4, &word, 4);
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
    def test_built_equals_stepped(self):
        cxx = find_cxx()
        if not cxx or "g++" in os.path.basename(cxx[0]).replace("clang++", ""):
            self.skipTest("no clang++")
        many = os.environ.get("RECOMP_PS2_SEEDS", "2")   # "8", or "9-16"
        seeds = range(int(many.split("-")[0]) if "-" in many else 1, int(many.split("-")[-1]) + 1)
        for seed in seeds:
            rng, programs = random.Random(seed), []
            while len(programs) < 12:
                try:
                    programs.append(vt.Program(random_program(rng, len(programs) & 1), len(programs) & 1, 0))
                except vt.VuError:
                    pass   # (it begins with something for the stepper)
            with tempfile.TemporaryDirectory() as d:
                for name, text in (("p.cpp", vt.translate(programs)), ("driver.cpp", DRIVER)):
                    with open(os.path.join(d, name), "w", encoding="utf-8") as f:
                        f.write(text)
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
                    build(*flags, "-mavx2")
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
