# SPDX-License-Identifier: GPL-3.0-or-later
"""Tests of tools/arm/semantics.py and runtime/arm/arm_ops.h: what ARM and Thumb instructions do.

arm_vectors.txt holds what random instructions did in an outside reference (the ARM processor models
of Unicorn; made by arm_vectors.py of RecompArch's toolbox, no game code). The replay test turns each
word into C the way a build does, compiles that and compares registers, flags, memory and where the
code goes next. One line per case:

  arch A|T word | r0-r14 before, flags | what changed: rN=value f=flags g=GE pc=address+t mOFFSET=byte sN=value c=FPSCR
     and, for floating-point instructions,  | s0-s31 before, FPSCR

flags: N Z C V Q as five binary digits (GE starts as 0110; of FPSCR only N Z C V are compared). Memory: 256 bytes at 10000, byte i holds (i * 37 + 11) & 255.
Every instruction stands at 2000. (RECOMP_ARM_VECTORS: another recording, e.g. a large one.)
"""
import os
import subprocess
import sys
import tempfile
import unittest

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
sys.path.insert(0, os.path.join(HERE, '..'))
from arm import isa  # noqa: E402
from arm.semantics import Context, condition, emit  # noqa: E402
from cxx_compiler import find_cxx  # noqa: E402

VECTORS = os.environ.get('RECOMP_ARM_VECTORS') or os.path.join(HERE, 'arm_vectors.txt')
RUNTIME = os.path.join(HERE, '..', '..', 'runtime')
AT = 0x2000

PROGRAM_HEAD = '''
#include <cstdio>
#include <cstring>
#include "arm/arm_state.h"
#include "arm/arm_ops.h"
#include "arm/arm_v5te.h"
#include "arm/arm_v6_media.h"
#include "arm/arm_vfp_host.h"
static uint8_t mem[256]; static int bad_access, undef, went; static uint32_t went_to;
template <class T> static T ld(uint32_t a, bool aligned) { T v = 0; if (aligned) a &= ~(uint32_t)(sizeof(T) - 1);
    if (a - 0x10000u > 256 - sizeof(T)) bad_access = 1; else memcpy(&v, mem + (a - 0x10000u), sizeof(T)); return v; }
template <class T> static void st(uint32_t a, T v, bool aligned) { if (aligned) a &= ~(uint32_t)(sizeof(T) - 1);
    if (a - 0x10000u > 256 - sizeof(T)) bad_access = 1; else memcpy(mem + (a - 0x10000u), &v, sizeof(T)); }
#define ARM_LD8(a, s) ld<uint8_t>(a, true)
#define ARM_LD16(a, s) ld<uint16_t>(a, true)
#define ARM_LD32(a, s) ld<uint32_t>(a, true)
#define ARM_LD16U(a, s) ld<uint16_t>(a, false)
#define ARM_LD32U(a, s) ld<uint32_t>(a, false)
#define ARM_ST8(a, v, s) st<uint8_t>(a, (uint8_t)(v), true)
#define ARM_ST16(a, v, s) st<uint16_t>(a, (uint16_t)(v), true)
#define ARM_ST32(a, v, s) st<uint32_t>(a, v, true)
#define ARM_ST16U(a, v, s) st<uint16_t>(a, (uint16_t)(v), false)
#define ARM_ST32U(a, v, s) st<uint32_t>(a, v, false)
#define ARM_GOTO(a, t) do { went_to = (a) | ((t) ? 1u : 0u); went = 1; return; } while (0)
#define ARM_SWI(n, pc) (undef = 1)
#define ARM_UNDEF(w, pc) (undef = 1)
static uint32_t marked, markedBytes;
#define ARM_EXCL_MARK(a, n) (marked = (a), markedBytes = (n))
#define ARM_EXCL_TAKE(a, n) (marked == (a) && markedBytes == (n) ? (markedBytes = 0, 1u) : (markedBytes = 0, 0u))
#define ARM_EXCL_CLEAR() (markedBytes = 0)
#define ARM_HINT(n) ((void)0)
#define ARM_CP15_READ(key) 0u
#define ARM_CP15_WRITE(key, v) ((void)(v))
#define ARM_VFP_VECTOR(w) (undef = 1)
static int fails;
struct Case { uint32_t r[15], f, r2[15], f2; int goes; uint32_t to; const char* writes; const char *s, *s2; uint32_t g2; void (*fn)(ArmCtx*); };
static void run(int id, const Case& t)
{
    ArmCtx c; memset(&c, 0, sizeof c); memcpy(c.r, t.r, 60);
    c.n = t.f >> 4; c.z = t.f >> 3 & 1; c.c = t.f >> 2 & 1; c.v = t.f >> 1 & 1; c.q = t.f & 1; c.ge = 6;
    uint8_t want[256];
    for (int i = 0; i < 256; i++) mem[i] = want[i] = (uint8_t)(i * 37 + 11);
    for (const char* p = t.writes; *p; p += 5) { unsigned o, b; sscanf(p, "%2x=%2x", &o, &b); want[o] = (uint8_t)b; }
    bad_access = undef = went = 0; went_to = 0;
    uint32_t s2[33] = {};
    if (t.s)
    {
        const char* p = t.s;
        for (int i = 0; i < 33; i++) { int n = 0; sscanf(p, "%x%n", &s2[i], &n); p += n; }
        memcpy(c.s, s2, 128); arm_set_fpscr(&c, s2[32]);
        for (p = t.s2; *p; ) { int i, n = 0; unsigned v; sscanf(p, "%d=%x%n", &i, &v, &n); p += n; s2[i] = v; }
    }
    t.fn(&c);
    arm::vfp::LeaveHostFpu();
    const bool vfpBad = t.s && (memcmp(c.s, s2, 128) || (c.fpscr ^ s2[32]) >> 28);
    const uint32_t f = (uint32_t)(c.n << 4 | c.z << 3 | c.c << 2 | c.v << 1 | c.q);
    if (vfpBad || c.ge != t.g2 || memcmp(c.r, t.r2, 60) || f != t.f2 || went != t.goes || (went && went_to != t.to) || memcmp(mem, want, 256) || bad_access || undef)
    {
        fails++;
        printf("case %d f=%x", id, f);
        for (int i = 0; i < 15; i++) if (c.r[i] != t.r2[i]) printf(" r%d=%x", i, c.r[i]);
        for (int i = 0; t.s && i < 32; i++) if (c.s[i] != s2[i]) printf(" s%d=%x", i, c.s[i]);
        printf(" ge=%x fpscr=%x went=%d to=%x bad=%d undef=%d\\n", c.ge, c.fpscr, went, went_to, bad_access, undef);
    }
}
'''


def load_vectors(path=VECTORS):
    with open(path, encoding='utf-8') as f:
        return [line.rstrip('\n') for line in f if line[0] not in '#\n']


def c_case(line, i):
    """One recorded line -> (its C function, its table entry)"""
    head, before, after, *vfp = (p.strip() for p in line.split('|'))
    arch, state, word = head.split()
    thumb, arch = state == 'T', isa.ARCHES[arch]
    if thumb:
        halves = [int(word[k:k + 4], 16) for k in range(0, len(word), 4)]
        insn = isa.decode_at(lambda a: dict(enumerate(halves)).get((a - AT) // 2), None, AT, True, arch)
    else:
        insn = isa.decode(int(word, 16), False, arch)
    lines = emit(insn, AT, Context(arch, thumb))
    test = condition(insn.cond)
    body = '\n'.join(['    ' + s for s in lines])
    if test:
        body = f'    if ({test}) {{\n{body}\n    }}'
    *r, f = before.split()
    r2, f2, goes, to, writes, s2, g2 = list(r), f, 0, '0', '', '', '6'
    for change in after.split():
        name, value = change.split('=')
        if name == 'f':
            f2 = value
        elif name == 'g':
            g2 = value
        elif name == 'c':
            s2 += f'32={value} '
        elif name[0] == 's':
            s2 += f'{name[1:]}={value} '
        elif name == 'pc':
            goes, to = 1, value
        elif name[0] == 'm':
            writes += f'{name[1:]}={value}'
        else:
            r2[int(name[1:])] = value
    vfp_text = f'"{vfp[0]}", "{s2.strip()}"' if vfp else '0, 0'
    regs = lambda x: '{' + ','.join(f'0x{v}u' for v in x) + '}'
    entry = f'{{ {regs(r)}, {int(f, 2)}, {regs(r2)}, {int(f2, 2)}, {goes}, 0x{to}u, "{writes}", {vfp_text}, 0x{g2}u, f{i} }}'
    return f'static void f{i}(ArmCtx* c) {{   // {line}\n    (void)c;\n{body}\n}}', entry


class ArmSemantics(unittest.TestCase):
    def test_same_results_as_the_reference(self):
        cxx = find_cxx()
        if not cxx:
            self.skipTest('no C++ compiler')
        rows = load_vectors()
        self.assertGreater(len(rows), 500)
        made = [c_case(line, i) for i, line in enumerate(rows)]
        source = PROGRAM_HEAD + '\n'.join(m[0] for m in made)
        source += '\nstatic const Case cases[] = {\n' + ',\n'.join(m[1] for m in made) + '\n};\n'
        source += 'int main() { int i = 0; for (const Case& t : cases) run(i++, t); printf("done %d\\n", fails); return 0; }\n'
        with tempfile.TemporaryDirectory() as d:
            cpp, exe = os.path.join(d, 't.cpp'), os.path.join(d, 't.exe')
            with open(cpp, 'w', encoding='utf-8') as f:
                f.write(source)
            r = subprocess.run(cxx + ['-std=c++20', '-O1', '-frounding-math', '-ffp-contract=off', '-I', RUNTIME, cpp,
                                      os.path.join(RUNTIME, 'arm', 'arm_vfp.cpp'), '-o', exe], capture_output=True, text=True)
            self.assertEqual(r.returncode, 0, r.stderr[-3000:])
            out = subprocess.run([exe], capture_output=True, text=True, timeout=300).stdout.split('\n')
        bad = [f'{rows[int(line.split()[1])]} -> {line}' for line in out if line.startswith('case ')]
        self.assertTrue(out[-2].startswith('done'), out[-3:])
        self.assertEqual(bad[:6], [], f'{len(bad)} of {len(rows)} cases differ')

    def test_a_module_that_moves(self):
        """Addresses inside the program go through the context, so a module can be loaded anywhere."""
        class Moving(Context):
            def address(self, value):
                return f'(base + 0x{value:x}u)'
        ctx = Moving(isa.V6K)
        self.assertIn('(base + 0x2010u)', emit(isa.decode(0xE59F0008, arch=isa.V6K), AT, ctx)[0])     # ldr r0,[pc,#8]
        self.assertIn('(base + 0x2008u)', emit(isa.decode(0xE08F0001, arch=isa.V6K), AT, ctx)[0])     # add r0,pc,r1
        self.assertIn('(base + 0x2004u)', emit(isa.decode(0xEBFFFFFE, arch=isa.V6K), AT, ctx)[0])     # bl: the return address
        self.assertIn('(base + 0x2000u)', emit(isa.decode(0xEBFFFFFE, arch=isa.V6K), AT, ctx)[1])

    def test_known_constants(self):
        class Fixed(Context):
            def literal(self, address):
                return '0x12345678u' if address == AT + 16 else None
        self.assertEqual(emit(isa.decode(0xE59F0008), AT, Fixed(isa.V4T)), ['ARM_R(0) = 0x12345678u;'])

    def test_version_differences(self):
        word = 0xE5910000                                                   # ldr r0,[r1]
        self.assertIn('arm_turn(ARM_LD32(', emit(isa.decode(word), AT, Context(isa.V4T))[0])
        self.assertIn('ARM_LD32U(', emit(isa.decode(word), AT, Context(isa.V6K))[0])
        word = 0xE8BD8000                                                   # pop {pc}
        self.assertIn('~3u, 0)', '\n'.join(emit(isa.decode(word), AT, Context(isa.V4T))))
        self.assertIn('t & 1u);', '\n'.join(emit(isa.decode(word, arch=isa.V5TE), AT, Context(isa.V5TE))))


if __name__ == '__main__':
    unittest.main()
