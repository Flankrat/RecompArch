# SPDX-License-Identifier: GPL-3.0-or-later
"""Tests of tools/arm/v7a.py, neon.py and thumb2.py: what ARMv7-A's instructions do.

arm_v7_vectors.txt holds what random instructions did in qemu-arm (its Cortex-A9; recorded by
arm_v7_vectors.py of RecompArch's toolbox, no game code). The replay turns each word into C++ the way a
build does, compiles that and compares registers, flags, memory and vectors. One line per case:

  A|T word seed | what changed: rN=value  f=flags  g=GE  mOFFSET=byte  sN=value  c=FPSCR's flags

The registers before the instruction follow from the seed (state_before), so they aren't in the file.
flags: N Z C V Q as five binary digits; of FPSCR only N Z C V and QC count. Memory: 256 bytes at
MEMORY, byte i holds (i * 37 + 11) & 255. (RECOMP_ARM_V7_VECTORS: another recording, e.g. a large one.)
"""
import os
import random
import struct
import subprocess
import sys
import tempfile
import unittest
from concurrent.futures import ThreadPoolExecutor

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
sys.path.insert(0, os.path.join(HERE, '..'))
from arm import isa  # noqa: E402
from arm.semantics import Context, emit, test  # noqa: E402
from cxx_compiler import find_cxx  # noqa: E402

VECTORS = os.environ.get('RECOMP_ARM_V7_VECTORS') or os.path.join(HERE, 'arm_v7_vectors.txt')
RUNTIME = os.path.join(HERE, '..', '..', 'runtime')
MEMORY = 0x08000000
AT = 0x2000
SINGLES = (0, 0x80000000, 1, 0x807FFFFF, 0x00800000, 0x80800000, 0x3F800000, 0xBF800000, 0x7F7FFFFF, 0x7F800000, 0xFF800000, 0x7FC00000,
           0x7F800001, 0xFFC12345, 0x4F000000, 0xCF000000, 0x4F800000, 0x3F000000, 0x40400000, 0x00FFFFFF, 0x7E800000, 0x33800000, 0x47800000)
WORDS = (0, 0xFFFFFFFF, 0x80000000, 0x7FFFFFFF, 0x80808080, 0x7F7F7F7F, 0x80008000, 0x7FFF7FFF, 0x00010001, 0x01010101, 0x7C01FC00, 0x03FF8001)


def state_before(word, seed, insn):
    """-> (r0-r14, flags as a CPSR word, FPSCR, s[64])"""
    rng = random.Random(word << 32 | seed)
    r = [rng.choice(WORDS) if rng.random() < .2 else rng.getrandbits(32) for _ in range(15)]
    if rng.random() < .3:
        r = [v & 0xFF if rng.random() < .5 else v for v in r]
    if getattr(insn, 'mem', None):
        if insn.rm is not None and insn.rm < 15:
            r[insn.rm] = 8 * rng.randrange(8)
        if insn.rn is not None and insn.rn < 15:
            r[insn.rn] = MEMORY + 0x40 + 32 * rng.randrange(3)
    flags = rng.getrandbits(5) << 27 | rng.getrandbits(4) << 16
    fpscr = rng.choice((0, 0, 0x03000000, 0x03000000, 0x01000000, 0x02000000, 0x00400000, 0x00800000, 0x03C00000)) | rng.getrandbits(4) << 28
    kind = rng.randrange(4)
    s = []
    for n in range(32):
        if kind == 0:
            pair = rng.getrandbits(64)
        elif kind == 1:
            pair = rng.choice(SINGLES) | rng.choice(SINGLES) << 32
        elif kind == 2:
            near = lambda: rng.getrandbits(1) << 31 | rng.randrange(110, 150) << 23 | rng.getrandbits(23)
            pair = near() | near() << 32
            if n & 1:       # a double of ordinary size
                pair = rng.getrandbits(1) << 63 | rng.randrange(1000, 1060) << 52 | rng.getrandbits(52)
        else:
            pair = rng.choice(WORDS) | rng.choice(WORDS) << 32
            if rng.random() < .4:
                pair = sum((rng.randrange(-20, 20) & 0xFF) << 8 * k for k in range(8))
        # and what decides in single operations
        if insn.op == 'Table':                      # numbers just inside and just past a table's end
            pair = sum(rng.randrange(36) << 8 * k for k in range(8))
        elif insn.op.endswith(('FMax', 'FMin')) and kind < 2:
            pair = rng.choice((0, 0x80000000, 0x3F800000)) | rng.choice((0, 0x80000000, 0xBF800000)) << 32
        elif insn.op in ('ToHalves', 'VCVT_HALF') and kind < 2:     # exactly between two halves
            tie = lambda: rng.getrandbits(1) << 31 | rng.randrange(113, 143) << 23 | rng.getrandbits(10) << 13 | 0x1000
            pair = tie() | tie() << 32
        s += [pair & 0xFFFFFFFF, pair >> 32]
    return r, flags, fpscr, s


def decode(state, word):
    if state == 'T':
        return isa.decode_at(lambda a: (word >> 16 if a == AT else word & 0xFFFF), None, AT, True, isa.V7A)
    return isa.decode(word, False, isa.V7A)


HEAD = '''
#include <cstdio>
#include <cstring>
#include "arm/arm_state.h"
#include "arm/arm_ops.h"
#include "arm/arm_v5te.h"
#include "arm/arm_v6_media.h"
#include "arm/arm_vfp_host.h"
#include "arm/arm_v7.h"
#include "arm/arm_neon_ops.h"
static uint8_t mem[256]; static int bad;
template <class T> static T ld(uint32_t a) { T v = 0; if (a - 0x08000000u > 256 - sizeof(T)) bad = 1; else memcpy(&v, mem + (a - 0x08000000u), sizeof(T)); return v; }
template <class T> static void st(uint32_t a, T v) { if (a - 0x08000000u > 256 - sizeof(T)) bad = 1; else memcpy(mem + (a - 0x08000000u), &v, sizeof(T)); }
#define ARM_LD8(a, s) ld<uint8_t>(a)
#define ARM_LD16(a, s) ld<uint16_t>(a)
#define ARM_LD32(a, s) ld<uint32_t>(a)
#define ARM_LD16U(a, s) ld<uint16_t>(a)
#define ARM_LD32U(a, s) ld<uint32_t>(a)
#define ARM_ST8(a, v, s) st<uint8_t>(a, (uint8_t)(v))
#define ARM_ST16(a, v, s) st<uint16_t>(a, (uint16_t)(v))
#define ARM_ST32(a, v, s) st<uint32_t>(a, v)
#define ARM_ST16U(a, v, s) st<uint16_t>(a, (uint16_t)(v))
#define ARM_ST32U(a, v, s) st<uint32_t>(a, v)
#define ARM_GOTO(a, t) (bad = 2)
#define ARM_SWI(n, pc) (bad = 2)
#define ARM_UNDEF(w, pc) (bad = 2)
#define ARM_UNALIGNED(a) (bad = 3)
static uint32_t marked, markedBytes;
#define ARM_EXCL_MARK(a, n) (marked = (a), markedBytes = (n))
#define ARM_EXCL_TAKE(a, n) (marked == (a) && markedBytes == (n) ? (markedBytes = 0, 1u) : (markedBytes = 0, 0u))
#define ARM_EXCL_CLEAR() (markedBytes = 0)
#define ARM_HINT(n) ((void)0)
#define ARM_CP15_READ(key) 0u
#define ARM_CP15_WRITE(key, v) ((void)(v))
#define ARM_VFP_VECTOR(w) (bad = 2)
'''
MAIN = '''
struct State { uint32_t r[15], flags, fpscr, s[64]; uint8_t mem[256]; };
int main(int, char** v)
{
    FILE* in = fopen(v[1], "rb");
    int id = 0, fails = 0;
    for (auto fn : cases)
    {
        State a, b;
        if (fread(&a, sizeof a, 1, in) != 1 || fread(&b, sizeof b, 1, in) != 1) { puts("short"); return 1; }
        ArmCtx c; memset(&c, 0, sizeof c);
        memcpy(c.r, a.r, 60); memcpy(c.s, a.s, 256); memcpy(mem, a.mem, 256);
        arm_set_cpsr_word(&c, a.flags, ~0u); arm_set_fpscr_v7(&c, a.fpscr);
        bad = 0;
        fn(&c);
        arm::vfp::LeaveHostFpu();
        const uint32_t flags = arm_cpsr_word(&c) & 0xF80F0000u;
        if (bad || memcmp(c.r, b.r, 60) || memcmp(c.s, b.s, 256) || memcmp(mem, b.mem, 256) || flags != b.flags || (c.fpscr ^ b.fpscr) >> 27)
        {
            fails++;
            printf("case %d bad=%d", id, bad);
            for (int i = 0; i < 15; i++) if (c.r[i] != b.r[i]) printf(" r%d=%x(%x)", i, c.r[i], b.r[i]);
            for (int i = 0; i < 64; i++) if (c.s[i] != b.s[i]) printf(" s%d=%x(%x)", i, c.s[i], b.s[i]);
            if (memcmp(mem, b.mem, 256)) printf(" memory");
            if (flags != b.flags) printf(" flags=%x(%x)", flags, b.flags);
            if ((c.fpscr ^ b.fpscr) >> 27) printf(" fpscr=%x(%x)", c.fpscr, b.fpscr);
            puts("");
        }
        id++;
    }
    printf("done %d\\n", fails);
}
'''


def read_case(line):
    """-> (state, word, instruction, state before, state after); a state is packed as struct State"""
    head, after = line.split('|')
    state, word, seed = head.split()
    word = int(word, 16)
    insn = decode(state, word)
    if insn is None:
        raise AssertionError(f'not recognised: {line}')
    r, flags, fpscr, s = state_before(word, int(seed), insn)
    memory = bytearray((i * 37 + 11) & 255 for i in range(256))
    pack = lambda: struct.pack('<17I64I256s', *r, flags, fpscr, *s, bytes(memory))
    before = pack()
    for change in after.split():
        name, value = change.split('=')
        if name == 'f':
            flags = flags & 0x07FFFFFF | int(value, 2) << 27
        elif name == 'g':
            flags = flags & 0xFFF0FFFF | int(value, 16) << 16
        elif name == 'c':
            fpscr = int(value, 16)
        elif name[0] == 'm':
            memory[int(name[1:], 16)] = int(value, 16)
        else:
            {'r': r, 's': s}[name[0]][int(name[1:])] = int(value, 16)
    return state, word, insn, before, pack()


def case_by_hand(state, word, registers, changes):
    """The same from given registers ({'r1': value, 's0': value}, the others 0) and what is to change"""
    r, s = [0] * 15, [0] * 64
    memory = bytes((i * 37 + 11) & 255 for i in range(256))

    def put(values):
        for name, value in values.items():
            {'r': r, 's': s}[name[0]][int(name[1:])] = value
        return struct.pack('<17I64I256s', *r, 0, 0, *s, memory)
    return state, word, decode(state, word), put(registers), put(changes)


def replay(lines, cxx, extra=(), cases=None):
    """The lines whose C++ does something else, with what it did"""
    cases = cases or [read_case(line) for line in lines]
    body = []
    for n, (state, word, insn, _, _) in enumerate(cases):
        code = '\n'.join('    ' + x for x in emit(insn, AT, Context(isa.V7A, state == 'T')))
        when = test(insn)
        if when:
            code = f'    if ({when}) {{\n{code}\n    }}'
        body.append(f'static void f{n}(ArmCtx* c) {{   // {state} {word:08x} {insn.op}\n    (void)c;\n{code}\n}}')
    source = HEAD + '\n'.join(body) + f'\nstatic void (*const cases[])(ArmCtx*) = {{ {", ".join(f"f{n}" for n in range(len(cases)))} }};\n' + MAIN
    with tempfile.TemporaryDirectory() as d:
        cpp, exe, data = (os.path.join(d, n) for n in ('t.cpp', 't.exe', 't.bin'))
        with open(cpp, 'w', encoding='utf-8') as f:
            f.write(source)
        with open(data, 'wb') as f:
            f.write(b''.join(c[3] + c[4] for c in cases))
        run = subprocess.run(cxx + ['-std=c++20', '-O1', '-frounding-math', '-ffp-contract=off', *extra, '-I', RUNTIME, cpp,
                                    os.path.join(RUNTIME, 'arm', 'arm_vfp.cpp'), '-o', exe], capture_output=True, text=True)
        if run.returncode:
            raise AssertionError(run.stderr[:3000])
        out = subprocess.run([exe, data], capture_output=True, text=True, timeout=300).stdout.splitlines()
    if not out or not out[-1].startswith('done'):
        raise AssertionError(out[-3:])
    return [f'{lines[int(x.split()[1])]} {cases[int(x.split()[1])][2].op} -> {x}' for x in out if x.startswith('case')]


class ArmV7(unittest.TestCase):
    def test_same_results_as_the_reference(self):
        cxx = find_cxx()
        if not cxx:
            self.skipTest('no C++ compiler')
        with open(VECTORS, encoding='utf-8') as f:
            rows = [line.rstrip('\n') for line in f if line[0] not in '#\n']
        self.assertGreater(len(rows), 1000)
        parts = [rows[k:k + 700] for k in range(0, len(rows), 700)]
        with ThreadPoolExecutor(min(4, os.cpu_count() or 1)) as pool:
            bad = [x for part in pool.map(lambda p: replay(p, cxx), parts) for x in part]
        self.assertEqual(bad[:6], [], f'{len(bad)} of {len(rows)} cases differ')

    def test_what_the_recording_leaves_out(self):
        """Values and forms the random cases don't tell apart (numbers from qemu-arm's Cortex-A9)"""
        cxx = find_cxx()
        if not cxx:
            self.skipTest('no C++ compiler')
        word = int.from_bytes(bytes((i * 37 + 11) & 255 for i in range(0x48, 0x4C)), 'little')
        cases = {
            # to fixed point, 8 bits behind the point: towards zero, just below the next number, both signs
            **{f'VCVT to fixed {a:08x}': case_by_hand('T', 0xEEBE0ACC, {'s0': a}, {'s0': b})
               for a, b in ((0x3FFFFFFF, 0x1FF), (0xBFFFFFFF, 0xFFFFFE01), (0x3F7FFFFF, 0xFF), (0xC0490FDB, 0xFFFFFCDC))},
            # half precision too small for an exponent of its own (VCVTB.F32.F16 S1, S0)
            **{f'VCVTB half {a:04x}': case_by_hand('T', 0xEEF20A40, {'s0': a}, {'s1': b})
               for a, b in ((1, 0x33800000), (0x83FF, 0xB87FC000), (0x200, 0x38000000), (0x3FF, 0x387FC000))},
            'VMOV.I32 #0x12ffff': case_by_hand('T', 0xEF811D12, {}, {'s2': 0x12FFFF, 's3': 0x12FFFF}),
            'LDREX with an offset': case_by_hand('T', 0xE8520F02, {'r2': MEMORY + 0x40}, {'r0': word}),
        }
        self.assertEqual([c[2].op for c in cases.values()][-1], 'LDREX')
        self.assertEqual(replay(list(cases), cxx, cases=list(cases.values())), [])

    def test_a_pair_from_the_program_at_an_odd_halfword(self):
        """LDRD r0, r1, [pc, #8] at 2002: counted from the pc rounded down to a word, 2004"""
        insn = decode('T', 0xE9DF0102)
        self.assertEqual(insn.op, 'LDRD')
        self.assertIn('0x0000200cu', ''.join(emit(insn, 0x2002, Context(isa.V7A, True))))
        self.assertIn('0x0000200cu', ''.join(emit(insn, 0x2000, Context(isa.V7A, True))))


if __name__ == '__main__':
    unittest.main()
