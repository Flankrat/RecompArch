# SPDX-License-Identifier: GPL-3.0-or-later
"""Tests of tools/arm/v5te.py and runtime/arm/arm_v5te.h: ARMv5TE's additions (Nintendo DS).

arm_v5te_vectors.txt holds what the instructions did in an outside reference (qemu-arm as an
ARM946E-S; the words come from LLVM's assembler, our own programs, no game code). The replay test
turns each word into C the way a build does, compiles that and compares registers, memory, Q and
jump targets.

  python -m unittest discover -s tools/tests -v
"""
import os
import re
import subprocess
import sys
import tempfile
import unittest

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
sys.path.insert(0, os.path.join(HERE, '..'))
from arm.v5te import decode_v5te, emit  # noqa: E402
from cxx_compiler import find_cxx  # noqa: E402

# (RECOMP_ARM_V5TE_VECTORS: another recording, e.g. the toolbox's large random one)
VECTORS = os.environ.get('RECOMP_ARM_V5TE_VECTORS') or os.path.join(HERE, 'arm_v5te_vectors.txt')
RUNTIME = os.path.join(HERE, '..', '..', 'runtime')

OPS = {'clz': 'CLZ', 'qadd': 'QADD', 'qsub': 'QSUB', 'qdadd': 'QDADD', 'qdsub': 'QDSUB', 'ldrd': 'LDRD', 'strd': 'STRD',
       'pld': 'PLD'}


def op_of(name):
    m = name.split()[0]
    if m in OPS:
        return OPS[m]
    if m.startswith('smlal'):
        return 'SMLAL16'
    for prefix, op in (('smlaw', 'SMLAW'), ('smulw', 'SMULW'), ('smla', 'SMLA'), ('smul', 'SMUL')):
        if m.startswith(prefix):
            return op
    raise ValueError(name)


def load_vectors(path=VECTORS):
    out = {'A': [], 'M': [], 'B': []}
    with open(path, encoding='utf-8') as f:
        for line in f:
            if line[0] in out:
                out[line[0]].append([p.strip() for p in line[2:].split('|')])
    return out


PROGRAM_HEAD = '''
#include <cstdio>
#include <cstring>
#include "arm/arm_v5te.h"
static uint32_t R[16], memBase, gotoAddr, gotoThumb; static int Q, went, undef; static uint8_t mem[48];
#define ARM_R(n) R[n]
#define ARM_SET_Q() (Q = 1)
static uint32_t ld(uint32_t a) { uint32_t v = 0xBAD0BAD0u; if (a - memBase <= 44) memcpy(&v, mem + (a - memBase), 4); else undef = 1; return v; }
static void st(uint32_t a, uint32_t v) { if (a - memBase <= 44) memcpy(mem + (a - memBase), &v, 4); else undef = 1; }
#define ARM_LD32(a, seq) ld(a)
#define ARM_ST32(a, v, seq) st(a, v)
#define ARM_GOTO(a, t) (gotoAddr = (a), gotoThumb = (t), went = 1)
#define ARM_UNDEF(w, pc) (undef = 1)
static int fails;
static void check(int id, const uint32_t* before, const uint32_t* after, int q, uint32_t base, const char* m0, const char* m1, void (*fn)())
{
    memcpy(R, before, 32); Q = 0; undef = 0; went = 0; memBase = base;
    for (int i = 0; i < 48; i++) { unsigned b = 0; if (m0) sscanf(m0 + 2 * i, "%2x", &b); mem[i] = (uint8_t)b; }
    fn();
    bool bad = memcmp(R, after, 32) || Q != q || undef || went;
    for (int i = 0; m1 && i < 48; i++) { unsigned b = 0; sscanf(m1 + 2 * i, "%2x", &b); if (mem[i] != b) bad = true; }
    if (bad) { fails++; printf("case %d\\n", id); }
}
static void branch(int id, uint32_t r3, uint32_t r14, uint32_t target, uint32_t thumb, uint32_t link, void (*fn)())
{
    memset(R, 0, sizeof R); R[3] = r3; R[14] = r14; Q = undef = went = 0;
    fn();
    if (!went || undef || Q || gotoAddr != target || gotoThumb != thumb || R[14] != link) { fails++; printf("case %d\\n", id); }
}
'''


class ArmV5teTest(unittest.TestCase):
    def test_words_are_recognised(self):
        vectors = load_vectors()
        self.assertGreater(len(vectors['A']), 100)
        for kind in 'AM':
            for row in vectors[kind]:
                insn = decode_v5te(int(row[1], 16))
                self.assertIsNotNone(insn, row[0])
                self.assertEqual(insn.op, op_of(row[0]), row[0])
                # (loading into the base register and a doubled r2 are regular forms too)
                self.assertTrue(insn.regular, row[0])
                named = 0
                for reg in re.findall(r'\br(\d+)', row[0]):
                    named |= 1 << int(reg)
                self.assertEqual(insn.reads | insn.writes, named, row[0])

    def test_same_results_as_the_reference(self):
        cxx = find_cxx()
        if not cxx:
            self.skipTest('no C++ compiler')
        rows, body, calls = [], [], []

        def words(text):
            return '{' + ','.join(f'0x{w}u' for w in text.split()) + '}'

        def add(row, lines):
            i = len(rows)
            rows.append(row)
            body.append(f'static void f{i}() {{\n' + '\n'.join(lines) + '\n}')
            return i

        vectors = load_vectors()
        for kind in 'AM':
            for row in vectors[kind]:
                i = add(row, emit(decode_v5te(int(row[1], 16)), 0x02000000))
                mem = [f'0x{row[5]}u', f'"{row[6]}"', f'"{row[7]}"'] if kind == 'M' else ['0', '0', '0']
                calls.append(f'{{ static const uint32_t a[8] = {words(row[2])}, b[8] = {words(row[3])}; '
                             f'check({i}, a, b, {row[4]}, {", ".join(mem)}, f{i}); }}')
        for row in vectors['B']:
            word, pc, thumb = int(row[1], 16), int(row[2], 16), row[3] == '1'
            lines = []
            if word >> 27 == 0x1E and thumb:   # a two-part call: the first part is ARMv4T's
                high = word >> 16 & 0x7FF
                high -= (high & 0x400) << 1
                lines.append(f'ARM_R(14) = 0x{(pc + 4 + (high << 12)) & 0xFFFFFFFF:08x}u;')
                word, pc = word & 0xFFFF, pc + 2
            insn = decode_v5te(word, thumb)
            self.assertIsNotNone(insn, row[0])
            i = add(row, lines + emit(insn, pc))
            calls.append(f'branch({i}, 0x{row[4]}u, 0x{row[5]}u, 0x{row[6]}u, {row[7]}, 0x{row[8]}u, f{i});')
        # (in pieces: one function with thousands of calls compiles slowly)
        parts = [calls[k:k + 200] for k in range(0, len(calls), 200)]
        source = PROGRAM_HEAD + '\n'.join(body)
        for k, part in enumerate(parts):
            source += f'\nstatic void part{k}() {{\n' + '\n'.join(part) + '\n}'
        source += '\nint main() { ' + ' '.join(f'part{k}();' for k in range(len(parts)))
        source += ' printf("done %d\\n", fails); return 0; }\n'
        with tempfile.TemporaryDirectory() as d:
            cpp, exe = os.path.join(d, 't.cpp'), os.path.join(d, 't.exe')
            with open(cpp, 'w', encoding='utf-8') as f:
                f.write(source)
            r = subprocess.run(cxx + ['-O1', '-I', RUNTIME, cpp, '-o', exe], capture_output=True, text=True)
            self.assertEqual(r.returncode, 0, r.stderr[-3000:])
            out = subprocess.run([exe], capture_output=True, text=True, timeout=120).stdout.split('\n')
        bad = [rows[int(line.split()[1])] for line in out if line.startswith('case ')]
        self.assertEqual(bad[:5], [], f'{len(bad)} of {len(rows)} cases differ')
        self.assertIn('done 0', out)

    def test_leaves_armv4t_alone(self):
        for word in (0xE0010293,   # mul r1, r3, r2
                     0xE0C10392,   # smull r0, r1, r2, r3
                     0xE1010092,   # swp r0, r2, [r1]
                     0xE1D100B2,   # ldrh r0, [r1, #2]
                     0xE1D100D2,   # ldrsb
                     0xE1D100F2,   # ldrsh
                     0xE1C100B2,   # strh
                     0xE10F0000,   # mrs r0, cpsr
                     0xE129F000,   # msr cpsr_fc, r0
                     0xE12FFF11,   # bx r1
                     0xE1510002,   # cmp r1, r2
                     0xE1300231,   # teq r0, r1, lsr r2
                     0xEB000000, 0xEF000000, 0xE8BD8000, 0xEE010F10):   # bl, swi, pop {pc}, mcr
            self.assertIsNone(decode_v5te(word), f'{word:08x}')
        self.assertIsNone(decode_v5te(0xF75FF418))   # like PLD with a register, but bit 4 is set
        for half in (0x4718, 0xF000, 0xF800, 0xE000, 0xBD00, 0xDF00):   # bx, bl (both parts), b, pop {pc}, swi
            self.assertIsNone(decode_v5te(half, thumb=True), f'{half:04x}')

    def test_loads_into_pc_are_left_to_the_front_end(self):
        # On ARMv5TE they choose ARM or Thumb by bit 0, on ARMv4T they don't: the same instruction,
        # so it isn't one of the additions here. Whoever emits it must know the processor; the
        # description at the top says so.
        for word in (0xE59FF004,   # ldr pc, [pc, #4]
                     0xE49DF004,   # ldr pc, [sp], #4
                     0xE79FF102,   # ldr pc, [pc, r2, lsl #2]
                     0xE8BD8010,   # pop {r4, pc}
                     0xE89DA800,   # ldm sp, {r11, sp, pc}
                     0x08BD8000):  # popeq {pc}
            self.assertIsNone(decode_v5te(word), f'{word:08x}')
        for half in (0xBD00, 0xBD10, 0xBDF0):   # pop {pc}, {r4, pc}, {r4-r7, pc}
            self.assertIsNone(decode_v5te(half, thumb=True), f'{half:04x}')
        self.assertIn('loading r15 from memory (LDR, LDM, POP)', sys.modules[decode_v5te.__module__].__doc__)

    def test_undefined_forms_raise_the_exception(self):
        for word, thumb in ((0xE1C110D0, False),   # ldrd r1, ...: an odd first register
                            (0xE1200070, False),   # bkpt
                            (0xFE000000, False),   # cdp2: a coprocessor the DS hasn't got
                            (0xE801, True), (0xBE00, True)):
            insn = decode_v5te(word, thumb)
            self.assertEqual(insn.flow, 'exception')
            self.assertTrue(emit(insn, 0x02000000)[0].startswith('ARM_UNDEF('))

    def test_unpredictable_forms_are_marked(self):
        for word in (0xE16F0F1F,   # clz r0, pc
                     0xE1600F12,   # clz with a reserved field cleared
                     0xE1E000D8,   # ldrd r0, r1, [r0, #8]!: loads into the base it also moves
                     0xE1C0E0D0):  # ldrd r14, r15
            self.assertFalse(decode_v5te(word).regular, f'{word:08x}')

    def test_conditions_are_kept(self):
        self.assertEqual(decode_v5te(0x016F0F11).cond, 0)
        self.assertEqual(decode_v5te(0xFA000000).cond, 14)

    def test_loads_relative_to_the_program(self):
        for word in (0xE1CF00D8, 0xE1CF00F8):   # ldrd / strd r0, r1, [pc, #8]: r15 reads two instructions on
            self.assertEqual(emit(decode_v5te(word), 0x02000000)[0], '{ const uint32_t n = 0x02000008u + 8u;')

    def test_what_they_name(self):
        self.assertEqual(decode_v5te(0xE1212374).imm, 0x1234)        # bkpt 0x1234
        self.assertEqual(decode_v5te(0xBE5A, thumb=True).imm, 0x5A)
        for word in (0xEC410F02, 0xEC510F02):                        # mcrr, mrrc: a coprocessor the DS hasn't got
            insn = decode_v5te(word)
            self.assertEqual((insn.op, insn.flow, insn.regular), ('COP2', 'exception', False))
        for word, thumb, reads in ((0xFA000000, False, 0), (0xE12FFF33, False, 8), (0x4798, True, 8), (0xE802, True, 1 << 14)):
            insn = decode_v5te(word, thumb)
            self.assertEqual((insn.reads, insn.writes), (reads, 0xC000), f'{word:08x}')

    def test_edges_of_saturation_and_a_crooked_jump(self):
        cxx = find_cxx()
        if not cxx:
            self.skipTest('no C++ compiler')
        # A result that just fits doesn't set Q; one more does. (Values from the definition, not from the code.)
        most, least = 0x7FFFFFFF, 0x80000000
        cases = [('qadd', most - 1, 1, most, 0), ('qadd', most, 1, most, 1), ('qsub', least + 1, 1, least, 0),
                 ('qsub', least, 1, least, 1), ('qdadd', 1, 0x3FFFFFFF, most, 0), ('qdadd', 2, 0x3FFFFFFF, most, 1),
                 ('qdadd', 0, 0x40000000, most, 1), ('qdsub', 0, 0xC0000000, most, 1), ('qdsub', least + 2, 1, least, 0),
                 ('qdsub', least + 1, 1, least, 1)]
        source = PROGRAM_HEAD + 'static void jump() {' + ' '.join(emit(decode_v5te(0xE12FFF33), 0x02000000)) + '}\nint main() {\n'
        for i, (op, a, b, result, q) in enumerate(cases):
            source += f'{{ int q = 0; if (arm_{op}({a}u, {b}u, &q) != {result}u || !!q != {q}) {{ fails++; printf("case {i}\\n"); }} }}\n'
        # bits 1 and 0 of the address are 10: no such ARM address; the processor drops both (melonDS's JumpTo too)
        source += 'branch(99, 0x02000102u, 0, 0x02000100u, 0, 0x02000004u, jump); printf("done %d\\n", fails); (void)check; return 0; }\n'
        with tempfile.TemporaryDirectory() as d:
            cpp, exe = os.path.join(d, 't.cpp'), os.path.join(d, 't.exe')
            with open(cpp, 'w', encoding='utf-8') as f:
                f.write(source)
            r = subprocess.run(cxx + ['-O1', '-I', RUNTIME, cpp, '-o', exe], capture_output=True, text=True)
            self.assertEqual(r.returncode, 0, r.stderr[-3000:])
            self.assertEqual(subprocess.run([exe], capture_output=True, text=True, timeout=60).stdout.split('\n')[0], 'done 0')


if __name__ == '__main__':
    unittest.main()
