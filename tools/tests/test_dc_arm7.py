# SPDX-License-Identifier: GPL-3.0-or-later
"""Tests of the Dreamcast sound processor's interpreter (runtime/dreamcast/dc_arm7.cpp) against the shared ARM table.

1. Random instructions: each word is turned into C by tools/arm/semantics.py (arch V4, as a build would do it), that C
   and the interpreter run from the same registers, flags and memory, and everything must come out the same:
   r0-r14, N Z C V Q, where it goes next, and 64 KB of memory around the accesses. Only what the table and the
   interpreter both claim is compared: the forms ARM calls unpredictable (isa.py's `regular`), what the ARM7DI lacks
   (halfwords, long multiplies) and what the table leaves to a console (SWI, the saved status word, LDM/STM ^) are left
   out here; tools/dreamcast_test/main.cpp checks those with programs of our own.
2. The table's recorded ARMv4T cases (arm_vectors.txt, results of Unicorn's ARM models) replayed on the interpreter.

  python tools/tests/test_dc_arm7.py      (DC_ARM7_CASES: how many random ones, default 6000; DC_ARM7_SEED)
"""
import os
import random
import subprocess
import sys
import tempfile
import unittest

HERE = os.path.dirname(os.path.abspath(__file__))
TOOLS = os.path.dirname(HERE)
ROOT = os.path.dirname(TOOLS)
sys.path.insert(0, HERE)
sys.path.insert(0, TOOLS)
from arm import isa  # noqa: E402
from arm.semantics import Context, condition, emit  # noqa: E402
from cxx_compiler import find_cxx  # noqa: E402

CXX = find_cxx()
AT = 0x2000                         # where each instruction stands
WINDOW = 0x8000                     # memory compared: 8000-17FFF; the bases of loads and stores lie at 10000-107FF
CASES = int(os.environ.get('DC_ARM7_CASES', '6000'))
SEED = int(os.environ.get('DC_ARM7_SEED', '1'))

HEAD = r'''
#include <cstdio>
#include <cstring>
#include <vector>
#include "dreamcast/dc_arm7.h"
#include "arm/arm_ops.h"
static DcArm7 ref;                  // only its memory: the table's C loads and stores through it
static std::vector<uint8_t> mem_ref(0x200000 + 16), mem_run(0x200000 + 16), start(0x200000 + 16);
static int outside, undef, went;
static uint32_t went_to;
static uint32_t io_read(void*, uint32_t a, int) { return a * 0x9E3779B1u; }
static void io_write(void*, uint32_t, uint32_t, int) { outside = 1; }
static void look(uint32_t a) { if (a - 0x8000u >= 0x10000u - 4) outside = 1; }
#define ARM_LD8(a, s) (look(a), ref.Load((a), 1))
#define ARM_LD32(a, s) (look(a), ref.Load((a) & ~3u, 4))
#define ARM_ST8(a, v, s) (look(a), ref.Store((a), (v) & 0xFFu, 1))
#define ARM_ST32(a, v, s) (look(a), ref.Store((a) & ~3u, (v), 4))
#define ARM_GOTO(a, t) do { went_to = (a); went = 1; return; } while (0)
#define ARM_SWI(n, pc) (undef = 1)
#define ARM_UNDEF(w, pc) (undef = 1)
struct Case { uint32_t word, r[15], flags; void (*fn)(ArmCtx*); };
static int fails, skipped;
static void run(int id, const Case& t)
{
    ArmCtx a; memset(&a, 0, sizeof a); memcpy(a.r, t.r, 60);
    a.n = t.flags >> 4 & 1; a.z = t.flags >> 3 & 1; a.c = t.flags >> 2 & 1; a.v = t.flags >> 1 & 1; a.q = t.flags & 1;
    memcpy(&mem_ref[WINDOW_AT], &start[WINDOW_AT], WINDOW_SIZE);
    memcpy(&mem_run[WINDOW_AT], &start[WINDOW_AT], WINDOW_SIZE);
    outside = undef = went = 0;
    t.fn(&a);
    if (outside || undef) { skipped++; return; }
    DcArm7 cpu; cpu.ram = mem_run.data(); cpu.bus = nullptr; cpu.io_read = io_read; cpu.io_write = io_write;
    cpu.mode = ARM7_USR; cpu.irq_off = cpu.fiq_off = false;
    memcpy(cpu.c.r, t.r, 60); cpu.c.r[15] = AT_PC;
    cpu.c.n = t.flags >> 4 & 1; cpu.c.z = t.flags >> 3 & 1; cpu.c.c = t.flags >> 2 & 1; cpu.c.v = t.flags >> 1 & 1; cpu.c.q = t.flags & 1;
    memcpy(&mem_run[AT_PC], &t.word, 4);
    cpu.Step();
    memset(&mem_run[AT_PC], 0, 4);
    const uint32_t pc = went ? went_to : AT_PC + 4;
    const bool same = !memcmp(cpu.c.r, a.r, 60) && cpu.c.n == a.n && cpu.c.z == a.z && cpu.c.c == a.c && cpu.c.v == a.v && cpu.c.q == a.q &&
                      cpu.c.r[15] == pc && !memcmp(&mem_run[WINDOW_AT], &mem_ref[WINDOW_AT], WINDOW_SIZE) && cpu.undefined == 0;
    if (!same)
    {
        if (fails++ < 20)
        {
            printf("case %d word %08x:", id, t.word);
            for (int i = 0; i < 15; i++) if (cpu.c.r[i] != a.r[i]) printf(" r%d=%x (table %x)", i, cpu.c.r[i], a.r[i]);
            printf(" nzcvq %d%d%d%d%d (table %d%d%d%d%d) pc %x (table %x) undefined %d memory %s\n", cpu.c.n, cpu.c.z, cpu.c.c, cpu.c.v, cpu.c.q,
                   a.n, a.z, a.c, a.v, a.q, cpu.c.r[15], pc, int(cpu.undefined),
                   memcmp(&mem_run[WINDOW_AT], &mem_ref[WINDOW_AT], WINDOW_SIZE) ? "differs" : "same");
        }
    }
}
'''

TAIL = r'''
int main()
{
    ref.ram = mem_ref.data(); ref.io_read = io_read; ref.io_write = io_write;
    for (size_t i = 0; i < start.size(); i++) start[i] = (uint8_t)(i * 37 + 11 + (i >> 8));
    mem_ref = start; mem_run = start;
    int i = 0;
    for (const Case& t : cases) run(i++, t);
    printf("done %d cases, %d differ, %d left out\n", i, fails, skipped);
    return 0;
}
'''


def wanted(insn):
    """Whether the table and the interpreter both claim this word (see the module's text)"""
    if insn is None or insn.ext:
        return False
    if not insn.regular:
        # one unpredictable form both claim: PC as an operand beside a shift by a register (+ 12, semantics.py's note)
        return insn.op in isa.DATA_OPS and insn.rs is not None and insn.rs != 15 and insn.rd != 15 and not (
            insn.op in ('MOV', 'MVN') and insn.rn) and not (insn.op in ('TST', 'TEQ', 'CMP', 'CMN') and insn.word >> 12 & 15)
    if insn.op in ('SVC', 'COP', 'UMULL', 'UMLAL', 'SMULL', 'SMLAL'):
        return False
    if insn.mem and (insn.mem.size == 2 or insn.mem.signed):
        return False
    if insn.op == 'MRS' and insn.imm or insn.op == 'MSR' and insn.lsb:
        return False
    return True


def random_word(rng):
    cond = rng.randrange(15) if rng.random() < 0.3 else 14
    kind = rng.randrange(9)
    if kind <= 2:                                   # data processing, immediate or shifted operand
        w = rng.getrandbits(26) & ~(1 << 25) | (rng.randrange(2) << 25)
        if rng.random() < 0.15:                     # writes r15 now and then
            w = w & ~0xF000 | 0xF000
    elif kind <= 4:                                 # LDR, STR, LDRB, STRB
        w = 1 << 26 | rng.getrandbits(26)
        if w >> 25 & 1:
            w &= ~0x10
    elif kind == 5:                                 # LDM, STM
        w = 4 << 25 | rng.getrandbits(25) & ~(1 << 22)
    elif kind == 6:                                 # B, BL
        w = 5 << 25 | rng.getrandbits(25)
    elif kind == 7:                                 # MUL, MLA, SWP
        if rng.random() < 0.6:
            w = rng.randrange(2) << 21 | rng.randrange(2) << 20 | rng.getrandbits(16) << 8 & 0xFFFF00 | 0x90 | rng.randrange(16)
        else:
            w = 0x01000090 | rng.randrange(2) << 22 | rng.randrange(16) << 16 | rng.randrange(16) << 12 | rng.randrange(16)
    else:                                           # MRS, MSR (CPSR: user mode, so only the flags change)
        r = rng.random()
        if r < 0.3:
            w = 0x010F0000 | rng.randrange(15) << 12
        elif r < 0.65:
            w = 0x0120F000 | rng.randrange(1, 16) << 16 | rng.randrange(15)
        else:
            w = 0x0320F000 | rng.randrange(1, 16) << 16 | rng.getrandbits(12)
    return cond << 28 | w & 0x0FFFFFFF


def registers(rng, insn):
    pick = lambda: rng.choice([0, 1, 2, 31, 32, 33, 0x7FFFFFFF, 0x80000000, 0xFFFFFFFF, rng.getrandbits(32), rng.getrandbits(8),
                               rng.getrandbits(32)])
    r = [pick() for _ in range(15)]
    if insn.mem:                                    # the base inside the window, an index register small
        if insn.rn != 15:
            r[insn.rn] = 0x10000 + rng.randrange(0x800)
        if insn.rm is not None and insn.rm != 15:
            v = rng.randrange(0x400)
            kind, amount = insn.shift or ('lsl', 0)
            if kind == 'lsl':
                v >>= amount                        # so that the shifted offset stays small too
            elif kind == 'ror':
                v = (v << amount | v >> (32 - amount)) & 0xFFFFFFFF
            r[insn.rm] = v
            if insn.rn == insn.rm:
                r[insn.rn] = 0x10000 + rng.randrange(0x200)
    return r


def random_cases(n, seed):
    rng = random.Random(seed)
    out = []
    while len(out) < n:
        w = random_word(rng)
        insn = isa.decode(w, False, isa.V4)
        if wanted(insn):
            out.append((w, insn, registers(rng, insn), rng.getrandbits(5)))
    return out


def c_source(cases):
    ctx = Context(isa.V4)
    funcs, rows = [], []
    for i, (w, insn, r, flags) in enumerate(cases):
        body = '\n'.join('    ' + s for s in emit(insn, AT, ctx))
        test = condition(insn.cond)
        if test:
            body = f'    if ({test}) {{\n{body}\n    }}'
        funcs.append(f'static void f{i}(ArmCtx* c) {{   // {w:08x}\n    (void)c;\n{body}\n}}')
        rows.append(f'{{ 0x{w:08x}u, {{{",".join(f"0x{v:x}u" for v in r)}}}, {flags}u, f{i} }}')
    head = HEAD.replace('WINDOW_AT', f'0x{WINDOW:x}').replace('WINDOW_SIZE', '0x10000').replace('AT_PC', f'0x{AT:x}u')
    return head + '\n'.join(funcs) + '\nstatic const Case cases[] = {\n' + ',\n'.join(rows) + '\n};\n' + TAIL


VECTOR_HEAD = r'''
#include <cstdio>
#include <cstring>
#include <vector>
#include "dreamcast/dc_arm7.h"
static uint32_t io_read(void*, uint32_t, int) { return 0; }
static void io_write(void*, uint32_t, uint32_t, int) {}
struct Case { uint32_t word, r[15], f, r2[15], f2, pc; const char* writes; };
'''
VECTOR_TAIL = r'''
int main()
{
    std::vector<uint8_t> mem(0x200000 + 16);
    int fails = 0, i = 0;
    for (const Case& t : cases)
    {
        for (int k = 0; k < 256; k++) mem[0x10000 + k] = (uint8_t)(k * 37 + 11);
        uint8_t want[256];
        memcpy(want, &mem[0x10000], 256);
        for (const char* p = t.writes; *p; p += 5) { unsigned o, b; sscanf(p, "%2x=%2x", &o, &b); want[o] = (uint8_t)b; }
        DcArm7 cpu; cpu.ram = mem.data(); cpu.io_read = io_read; cpu.io_write = io_write;
        cpu.mode = ARM7_USR; cpu.irq_off = cpu.fiq_off = false;
        memcpy(cpu.c.r, t.r, 60); cpu.c.r[15] = 0x2000;
        cpu.c.n = t.f >> 4; cpu.c.z = t.f >> 3 & 1; cpu.c.c = t.f >> 2 & 1; cpu.c.v = t.f >> 1 & 1; cpu.c.q = t.f & 1;
        memcpy(&mem[0x2000], &t.word, 4);
        cpu.Step();
        const uint32_t f = (uint32_t)(cpu.c.n << 4 | cpu.c.z << 3 | cpu.c.c << 2 | cpu.c.v << 1 | cpu.c.q);
        if (memcmp(cpu.c.r, t.r2, 60) || f != t.f2 || cpu.c.r[15] != t.pc || memcmp(&mem[0x10000], want, 256) || cpu.undefined)
        {
            fails++;
            printf("case %d word %08x f=%x pc=%x", i, t.word, f, cpu.c.r[15]);
            for (int k = 0; k < 15; k++) if (cpu.c.r[k] != t.r2[k]) printf(" r%d=%x", k, cpu.c.r[k]);
            printf("\n");
        }
        i++;
    }
    printf("done %d cases, %d differ\n", i, fails);
    return 0;
}
'''


def vector_source():
    rows = []
    with open(os.path.join(HERE, 'arm_vectors.txt'), encoding='utf-8') as f:
        lines = [line.strip() for line in f if line.startswith('v4t A ')]
    for line in lines:
        head, before, after = (p.strip() for p in line.split('|')[:3])
        word = int(head.split()[2], 16)
        insn = isa.decode(word, False, isa.V4)
        if insn is None or insn.op in ('SVC', 'COP', 'UMULL', 'UMLAL', 'SMULL', 'SMLAL') or insn.mem and (insn.mem.size == 2 or insn.mem.signed):
            continue                                # (what an ARM7DI doesn't have)
        *r, f = before.split()
        r2, f2, pc, writes = list(r), f, f'{AT + 4:x}', ''
        for change in after.split():
            name, value = change.split('=')
            if name == 'f':
                f2 = value
            elif name == 'pc':
                pc = value
            elif name[0] == 'm':
                writes += f'{name[1:]}={value}'
            elif name[0] == 'r':
                r2[int(name[1:])] = value
        regs = lambda x: '{' + ','.join(f'0x{v}u' for v in x) + '}'
        rows.append(f'{{ 0x{word:08x}u, {regs(r)}, {int(f, 2)}u, {regs(r2)}, {int(f2, 2)}u, 0x{pc}u, "{writes}" }}')
    return VECTOR_HEAD + 'static const Case cases[] = {\n' + ',\n'.join(rows) + '\n};\n' + VECTOR_TAIL, len(rows)


def build_and_run(source, name):
    with tempfile.TemporaryDirectory() as d:
        cpp, exe = os.path.join(d, name + '.cpp'), os.path.join(d, name + '.exe')
        with open(cpp, 'w', encoding='utf-8') as f:
            f.write(source)
        r = subprocess.run(CXX + ['-std=c++20', '-O1', '-w', '-I', ROOT, '-I', os.path.join(ROOT, 'runtime'), cpp,
                                  os.path.join(ROOT, 'runtime', 'dreamcast', 'dc_arm7.cpp'), '-o', exe], capture_output=True, text=True)
        if r.returncode:
            raise AssertionError(r.stderr[-4000:])
        return subprocess.run([exe], capture_output=True, text=True, timeout=600).stdout.replace('\r', '')


@unittest.skipUnless(CXX, 'needs a C++ compiler')
class DcArm7(unittest.TestCase):
    def test_same_as_the_shared_table(self):
        out = build_and_run(c_source(random_cases(CASES, SEED)), 'table')
        last = out.strip().split('\n')[-1]
        self.assertTrue(last.startswith('done'), out[-3000:])
        n, differ, left = (int(x) for x in last.replace(',', '').split()[1:6:2])
        self.assertEqual(differ, 0, out[-4000:])
        self.assertLess(left, n // 20, last)        # nearly all were compared, not left out

    def test_recorded_cases(self):
        source, count = vector_source()
        self.assertGreater(count, 60)
        out = build_and_run(source, 'vectors')
        self.assertTrue(out.strip().endswith(f'done {count} cases, 0 differ'), out[-4000:])

    def test_every_kind_is_drawn(self):
        """The random words reach every kind of instruction the comparison is meant for."""
        seen = {insn.op for _, insn, _, _ in random_cases(CASES, SEED)}
        for op in ('AND', 'EOR', 'SUB', 'RSB', 'ADD', 'ADC', 'SBC', 'RSC', 'TST', 'TEQ', 'CMP', 'CMN', 'ORR', 'MOV', 'BIC', 'MVN',
                   'MUL', 'MLA', 'SWP', 'SWPB', 'LDR', 'STR', 'LDM', 'STM', 'B', 'BL', 'MRS', 'MSR'):
            self.assertIn(op, seen)


if __name__ == '__main__':
    unittest.main()
