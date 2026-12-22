# SPDX-License-Identifier: GPL-3.0-or-later
"""Tests of the shared SuperH front end (tools/superh, runtime/superh; SH-2 and SH-4).

- the table: every opcode has at most one meaning, and the generated interpreters are up to date
- finding code: calls through literal pools, loops, the switch shapes compilers write
- tools/superh_test/main.cpp: what the instructions compute (needs a C++ compiler)
- recompiled against interpreted: random programs run both ways from the same start must end with
  the same registers, memory and cycles (needs a C++ compiler)

All programs here are made up; no game code.

  python -m unittest discover -s tools/tests      (from the repo root)
  python tools/tests/test_superh.py
"""
import os
import random
import subprocess
import sys
import tempfile
import unittest

TOOLS = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
ROOT = os.path.dirname(TOOLS)
sys.path.insert(0, TOOLS)
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from cxx_compiler import find_cxx   # noqa: E402
from superh import cgen, flow, isa   # noqa: E402

CXX = find_cxx()
FLAGS = ['-std=c++20', '-O1', '-Wall', '-Wextra', '-Wno-unused-function', '-Wno-unused-parameter',
         '-ffp-contract=off', '-frounding-math', '-I', ROOT]


def build(folder, name, source):
    """Compiles one C++ file; returns the program's path."""
    exe = os.path.join(folder, name + ('.exe' if os.name == 'nt' else ''))
    r = subprocess.run(CXX + FLAGS + ['-o', exe, source] + ([] if os.name == 'nt' else ['-lm']),
                       capture_output=True, text=True)
    if r.returncode:
        raise AssertionError('compiler: ' + (r.stdout + r.stderr)[-6000:])
    if r.stderr.strip():
        print(r.stderr[:3000])
    return exe


class Image:
    """A made-up console: one piece of memory that never changes."""

    def __init__(self, arch, base, words):
        self.arch, self.base = arch, base
        self.order = 'big' if arch == isa.SH2 else 'little'
        self.data = b''.join(w.to_bytes(2, self.order) for w in words)

    def read(self, addr, size):
        at = addr - self.base
        if at < 0 or at + size > len(self.data):
            return None
        return int.from_bytes(self.data[at:at + size], self.order)

    def long(self, value):
        """A 32-bit constant as the two words this byte order stores it in."""
        pair = [value >> 16, value & 0xFFFF]
        return pair if self.order == 'big' else pair[::-1]


class Table(unittest.TestCase):
    def test_one_meaning_per_opcode(self):
        # (isa.table raises when two rows claim one opcode)
        self.assertEqual(len({r.index for r in isa.table(isa.SH2) if r}), 142)
        self.assertEqual(len({r.index for r in isa.table(isa.SH4) if r}), 209)
        self.assertRaises(ValueError, isa.table, 'sh9')

    def test_versions(self):
        for word, sh2, sh4 in ((0x412C, None, 'shad R2,R1'), (0xF120, None, 'fadd FR2,FR1'),
                               (0x312C, 'add R2,R1', 'add R2,R1'), (0x0123, 'braf R1', 'braf R1'),
                               (0x0192, None, 'stc R1_BANK,R1'), (0xFFFF, None, None)):
            for arch, want in ((isa.SH2, sh2), (isa.SH4, sh4)):
                insn = isa.decode(word, arch)
                self.assertEqual(isa.text(insn) if insn else None, want, f'{word:04X} {arch}')

    def test_registers(self):
        for word, read, written in ((0x312C, {1, 2}, {1}), (0x6123, {2}, {1}), (0x6126, {2}, {1, 2}), (0x2126, {1, 2}, {1}),
                                    (0x3124, {1, 2}, {1}), (0xC501, set(), {0}), (0xCD01, {0}, set()), (0x410B, {1}, set())):
            self.assertEqual(isa.registers(isa.decode(word, isa.SH2)), (read, written), f'{word:04X}')

    def test_cache_lines(self):
        img = Image(isa.SH2, 0x100C, [0xA006, 0x0009] + [0x0009] * 6 + [0x000B, 0x0009])     # over a line, into another
        code = cgen.emit_function(flow.find(img, [0x100C])[0x100C], 'f', line=16)
        self.assertEqual([x.split('0x')[1][4:8] for x in code.split('\n') if 'SH_FETCH_LINE' in x], ['1000', '1010'])

    def test_targets(self):
        at = lambda w: isa.branch_target(isa.decode(w, isa.SH4), 0x1000)
        self.assertEqual([at(0xAFFE), at(0x8902), at(0x8BFD), at(0xB7FF), at(0x402B)], [0x1000, 0x1008, 0xFFE, 0x2002, None])

    def test_generated_files_are_current(self):
        for arch in isa.ARCHS:
            with open(os.path.join(ROOT, 'runtime', 'superh', f'{arch}_interp.inc'), encoding='utf-8') as f:
                self.assertEqual(f.read(), cgen.interpreter(arch), 'run python tools/superh/cgen.py')


class Finding(unittest.TestCase):
    def test_call_loop_and_literal(self):
        for arch in isa.ARCHS:
            img = Image(arch, 0x8C010000, [])
            words = [0xE10A,            # 00 mov #10,r1
                     0x4110,            # 02 dt r1
                     0x8BFD,            # 04 bf 02
                     0xD302,            # 06 mov.l @(2,PC),r3 -> 10
                     0x430B,            # 08 jsr @r3
                     0x0009,            # 0A
                     0x000B,            # 0C rts
                     0x0009,            # 0E
                     *img.long(0x8C010020),
                     0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF,
                     0x000B, 0x7101]    # 20 rts; add #1,r1
            img = Image(arch, 0x8C010000, words)
            found = flow.find(img, [0x8C010000])
            self.assertEqual(sorted(found), [0x8C010000, 0x8C010020])
            f = found[0x8C010000]
            self.assertEqual(sorted(b & 0xFF for b in f.blocks), [0x00, 0x02, 0x06, 0x0C])
            self.assertEqual((f.calls, f.unknown, f.end), ({0x8C010020}, set(), 0x8C010014))
            self.assertEqual(flow.coverage(found, 0x8C010000, 0x8C010024), 20)

    def test_switches(self):
        shapes = {
            # table of 16-bit distances from the BRAF: mova; add r1,r1; mov.w @(r0,r1),r1; braf r1
            'braf': ([0xE203, 0x3126, 0x890D, 0xC703, 0x311C, 0x011D, 0x0123, 0x0009],
                     lambda t: (t - 0x1010) & 0xFFFF, 2),
            # table of bytes, doubled: mova; mov.b @(r0,r1),r0; extu.b; shll; mov r0,r1; braf r1
            'bytes': ([0xE203, 0x3126, 0x890D, 0xC703, 0x001C, 0x600C, 0x4000, 0x6103, 0x0123, 0x0009],
                      lambda t: (t - 0x1014) >> 1, 1),
        }
        for arch in isa.ARCHS:
            for name, (code, entry, size) in shapes.items():
                words = list(code)
                # the mova's displacement and the table right behind the code
                table = (0x1000 + len(words) * 2 + 3) & ~3
                words += [0x0009] * ((table - 0x1000) // 2 - len(words))
                words[3] = 0xC700 | (table - ((0x1006 + 4) & ~3)) >> 2
                targets = [0x1028, 0x102C, 0x1030, 0x1028]
                if size == 2:
                    words += [entry(t) for t in targets]
                else:
                    b = bytes(entry(t) for t in targets)
                    words += [int.from_bytes(b[i:i + 2], 'big' if arch == isa.SH2 else 'little') for i in (0, 2)]
                words += [0x0009] * (0x14 - len(words)) + [0x000B, 0x0009] * 5
                f = flow.find(Image(arch, 0x1000, words), [0x1000])[0x1000]
                self.assertEqual(list(f.switches.values()), [targets], f'{arch} {name}')
                self.assertFalse(f.unknown)
                self.assertTrue(set(targets) <= set(f.blocks))

    def test_pointers_in_data(self):
        for arch in isa.ARCHS:
            img = Image(arch, 0, [])
            words = [0x000B, 0x0009,                                  # 1000 rts
                     0x7101, 0x000B, 0x0009, 0xFFFF,                  # 1004 add #1,r1; rts
                     *img.long(0x1004), *img.long(0x1000),            # 100C a table: found, known already,
                     *img.long(0x100A), *img.long(0x1005), *img.long(0x5000)]     # not code, odd, outside
            img = Image(arch, 0x1000, words)
            found = flow.find(img, [0x1000])
            self.assertEqual(flow.pointers(img, 0x1000, 0x1000 + len(words) * 2, found), [0x1004])

    def test_unknown_is_reported(self):
        f = flow.find(Image(isa.SH4, 0x1000, [0x412B, 0x0009]), [0x1000])[0x1000]      # jmp @r1
        self.assertEqual((f.unknown, sorted(f.blocks)), ({0x1000}, [0x1000]))


# Runs every program twice from the same state, recompiled and interpreted, and compares.
LOCKSTEP = r'''
#include <cstdint>
#include <cstdio>
#include <cstring>
struct ShCpu;
static uint8_t* mem_of(ShCpu* cpu);
static void note(ShCpu* cpu, uint32_t a);
static uint32_t rd(ShCpu* cpu, uint32_t a, int n, bool data = true)
{
    uint32_t v = 0;
    if (data) note(cpu, a);
    for (int i = 0; i < n; i++) v |= uint32_t(mem_of(cpu)[(a + i) & 0xFFFF]) << 8 * (BIG ? n - 1 - i : i);
    return v;
}
// (the program's own page is read-only, so a random store can't change the code)
static void wr(ShCpu* cpu, uint32_t a, uint32_t v, int n)
{
    note(cpu, a);
    for (int i = 0; i < n; i++)
        if (((a + i) & 0xF000) != 0x1000) mem_of(cpu)[(a + i) & 0xFFFF] = uint8_t(v >> 8 * (BIG ? n - 1 - i : i));
}
#define SH_RD8(cpu, a) rd(cpu, a, 1)
#define SH_RD16(cpu, a) rd(cpu, a, 2)
#define SH_RD32(cpu, a) rd(cpu, a, 4)
#define SH_WR8(cpu, a, v) wr(cpu, a, v, 1)
#define SH_WR16(cpu, a, v) wr(cpu, a, v, 2)
#define SH_WR32(cpu, a, v) wr(cpu, a, v, 4)
#define SH_FETCH(cpu, a) rd(cpu, a, 2, false)
#define SH_FPSCR_WRITTEN(cpu) sh4_host_fpu_set((cpu)->fpscr)
static inline void sh4_host_fpu_set(uint32_t fpscr);
#include "runtime/superh/sh_state.h"
#include "runtime/superh/sh_fpu.h"
#include INTERP
static uint8_t* mem_of(ShCpu* cpu) { return static_cast<uint8_t*>(cpu->user); }
#include "code.inc"
static uint8_t image[0x1000 * COUNT + 1] = {
#include "image.inc"
};
static uint32_t seed = 12345;
static uint32_t rnd() { seed ^= seed << 13; seed ^= seed >> 17; seed ^= seed << 5; return seed; }
static uint8_t m1[0x10000], m2[0x10000];
// ACCESS: the cycle count must be right at each memory access, not only at the end
static uint32_t seen[2];
static void note(ShCpu* cpu, uint32_t a)
{
    uint32_t& h = seen[cpu->user == m2];
    if (ACCESS) h = (h ^ a ^ uint32_t(cpu->cycles) * 0x9E3779B1u) * 0x01000193;
}
int main()
{
    int bad = 0, finished = 0;
    long steps = 0, left = 0;
    for (unsigned p = 0; p < COUNT; p++)
        for (int round = 0; round < 8; round++)
        {
            if (sh_code_hash(image + p * 0x1000, code[p].end - code[p].start) != code[p].hash) { printf("hash\n"); return 1; }
            for (auto& b : m1) b = uint8_t(rnd());
            memcpy(m1 + 0x1000, image + p * 0x1000, 0x1000);
            memcpy(m2, m1, sizeof m1);
            seen[0] = seen[1] = 0;
            ShCpu a{};
            for (auto& r : a.r) r = rnd() % 4 ? rnd() : rnd() % 64;
            for (auto& r : a.rbank) r = rnd();
            for (auto& r : a.fr) r = rnd() % 4 ? 0x3F000000 + rnd() % 0x2000000 : rnd();
            for (auto& r : a.xf) r = 0x3F000000 + rnd() % 0x2000000;
            a.gbr = rnd(), a.mach = rnd(), a.macl = rnd(), a.fpul = rnd(), a.t = rnd() & 1;
            a.pr = 0x9000, a.pc = 0x1000, a.cycles = 3000;
            a.sr = rnd() & (BIG ? SH2_SR_MASK : SH4_SR_MASK & ~SH_SR_FD);
            a.fpscr = BIG ? 0 : (rnd() & (SH_FPSCR_PR | SH_FPSCR_SZ | SH_FPSCR_FR | SH_FPSCR_DN | 1));
            ShCpu b = a;
            a.user = m1, b.user = m2;
            // interpreted, until it returns (pc 9000) or its time is up
            sh4_host_fpu_set(a.fpscr);
            while (a.pc != 0x9000 && a.cycles >= -2000 && !a.fault) steps += STEP(&a);
            // recompiled: the same, but it can only stop at a loop's end, so compare finished runs
            sh4_host_fpu_set(b.fpscr);
            for (int k = 0; b.pc != 0x9000 && b.cycles >= 0 && !b.fault && k < 100000; k++) code[p].run(&b), left++;
            if (a.pc != 0x9000 || b.pc != 0x9000) { if ((a.pc == 0x9000) != (b.pc == 0x9000) && a.cycles >= 0) bad++, printf("program %u: one didn't finish\n", p); continue; }
            finished++;
            a.user = b.user = nullptr;
            if (memcmp(&a, &b, sizeof a) || memcmp(m1, m2, sizeof m1) || seen[0] != seen[1])
            {
                if (bad++ < 5)
                {
                    printf("program %u round %d differs:", p, round);
                    for (unsigned i = 0; i < sizeof a / 4; i++)
                        if (((uint32_t*)&a)[i] != ((uint32_t*)&b)[i]) printf(" word %u %08x/%08x", i, ((uint32_t*)&a)[i], ((uint32_t*)&b)[i]);
                    printf("\n");
                }
            }
        }
    printf("%d of %d runs finished, %ld instructions, %ld entries, %d different\n", finished, COUNT * 8, steps, left, bad);
    return bad || finished < COUNT * 4;
}
'''


def random_program(rng, arch):
    """A made-up function: straight stretches, forward branches with random delay slots, counted
    loops, ending in rts. R14 counts the loops, so nothing else may write it."""
    plain = [r for r in isa.ROWS if arch in r.archs and r.flow == isa.SEQ and 'sr' not in r.flags]
    slots = [r for r in plain if 'pcrel' not in r.flags]
    counted = [r for r in plain if 'pcrel' in r.flags]       # (in a slot: legal on the SH-2 only)
    # PR must survive to the rts, and FR/FP modes may change anywhere
    banned = ('lds Rn,PR', 'lds.l @Rn+,PR')

    def one(rows):
        while True:
            r = rng.choice(rows)
            if r.name in banned:
                continue
            word = r.value | (rng.getrandbits(16) & ~r.mask & 0xFFFF)
            insn = isa.decode(word, arch)
            if insn.row is r and 14 not in isa.registers(insn)[1]:
                return word
    words = []
    for _ in range(rng.randint(2, 6)):
        words += [one(plain) for _ in range(rng.randint(1, 8))]
        kind = rng.randint(0, 3)
        skip = rng.randint(1, 5)
        if kind == 0:                     # bt, bf over a few instructions
            words += [rng.choice((0x8900, 0x8B00)) | (skip - 1)] + [one(plain) for _ in range(skip)]
        elif kind == 1:                   # bt/s, bf/s, bra, with a slot
            words += [rng.choice((0x8D00, 0x8F00, 0xA000)) | skip, one(slots if arch == isa.SH4 or rng.random() < .5 else counted)]
            words += [one(plain) for _ in range(skip)]
        elif kind == 2:                   # a loop: mov #count,r14; ...; dt r14; bf (or bf/s with a slot)
            body = [one(plain) for _ in range(rng.randint(1, 6))]
            back = -(len(body) + 1 + 2) & 0xFF
            words += [0xEE00 | rng.randint(1, 5)] + body + [0x4E10]
            words += [0x8B00 | back] if rng.random() < .5 else [0x8F00 | back, one(slots)]
    return words + [0x000B, one(slots)]


@unittest.skipUnless(CXX, 'no C++ compiler')
class Running(unittest.TestCase):
    def test_instructions(self):
        with tempfile.TemporaryDirectory() as d:
            exe = build(d, 'superh_test', os.path.join(TOOLS, 'superh_test', 'main.cpp'))
            r = subprocess.run([exe], capture_output=True, text=True)
            print('\n' + r.stdout.strip())
            self.assertEqual(r.returncode, 0, r.stdout + r.stderr)

    def test_recompiled_matches_interpreter(self):
        count = int(os.environ.get('SUPERH_PROGRAMS', '60'))
        for arch in isa.ARCHS:
            for cost in ('block', 'access'):
                rng = random.Random(f'{arch} {cost} {os.environ.get("SUPERH_SEED", "1")}')
                code, table, image = [], [], []
                for p in range(count):
                    img = Image(arch, 0x1000, random_program(rng, arch))
                    f = flow.find(img, [0x1000])[0x1000]
                    code.append(cgen.emit_function(f, f'p{p}', cost=cost))
                    data = img.data[:f.end - f.start].ljust(f.end - f.start, b'\0')
                    table.append((f, f'p{p}', data))
                    image.append(data.ljust(0x1000, b'\0'))
                with tempfile.TemporaryDirectory() as d:
                    with open(os.path.join(d, 'code.inc'), 'w') as f:
                        f.write('\n'.join(code) + cgen.emit_table(table, 'code').replace('const ShCode', 'static const ShCode'))
                    with open(os.path.join(d, 'image.inc'), 'w') as f:
                        f.write(','.join(str(b) for b in b''.join(image)))
                    main = os.path.join(d, 'main.cpp')
                    with open(main, 'w') as f:
                        f.write(f'#define COUNT {count}\n#define BIG {int(arch == isa.SH2)}\n#define ACCESS {int(cost == "access")}\n#define STEP {arch}_step\n'
                                f'#define INTERP "runtime/superh/{arch}_interp.inc"\n' + LOCKSTEP)
                    r = subprocess.run([build(d, 'lockstep', main)], capture_output=True, text=True)
                    print(f'\n{arch}, cost by {cost}: {r.stdout.strip()}')
                    self.assertEqual(r.returncode, 0, r.stdout + r.stderr)


if __name__ == '__main__':
    unittest.main()
