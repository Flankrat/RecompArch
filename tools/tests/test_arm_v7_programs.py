# SPDX-License-Identifier: GPL-3.0-or-later
"""Whole small programs through the ARM recompiler: tools/arm/flow.py finds the code, emit_functions.py
writes it as C++, and what that computes must equal what the same C source computes on this machine.

arm_v7_programs/*.c are ours and freestanding. The project's clang compiles each for ARMv7-A in Thumb-2
and in ARM state, at every optimisation level: that covers IT blocks, CBZ, TBB and TBH tables, tail
calls and constant pools as a real compiler lays them out. Skipped where clang can't build for ARM.
"""
import os
import re
import struct
import subprocess
import sys
import tempfile
import unittest
from concurrent.futures import ThreadPoolExecutor

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
sys.path.insert(0, os.path.join(HERE, '..'))
from arm import emit_functions, flow, isa  # noqa: E402
from cxx_compiler import find_cxx  # noqa: E402

RUNTIME = os.path.join(HERE, '..', '..', 'runtime')
PROGRAMS = os.path.join(HERE, 'arm_v7_programs')
BASE = 0x81000000
SEEDS = (1, 77, 0x12345678)

HEADER = '''
#pragma once
#include <cstring>
#include "arm/arm_functions.h"
#include "arm/arm_ops.h"
#include "arm/arm_v5te.h"
#include "arm/arm_v6_media.h"
#include "arm/arm_vfp_host.h"
#include "arm/arm_v7.h"
#include "arm/arm_neon_ops.h"
extern unsigned char g_memory[];
[[noreturn]] void stop(const char* why, uint32_t where);
template <class T> inline T load(uint32_t a) { T v; if (a - 0x81000000u > 0x200000u) stop("read", a); memcpy(&v, g_memory + (a - 0x81000000u), sizeof v); return v; }
template <class T> inline void store(uint32_t a, T v) { if (a - 0x81000000u > 0x200000u) stop("write", a); memcpy(g_memory + (a - 0x81000000u), &v, sizeof v); }
#define ARM_LD8(a, s) load<uint8_t>(a)
#define ARM_LD16(a, s) load<uint16_t>(a)
#define ARM_LD32(a, s) load<uint32_t>(a)
#define ARM_LD16U ARM_LD16
#define ARM_LD32U ARM_LD32
#define ARM_ST8(a, v, s) store<uint8_t>(a, (uint8_t)(v))
#define ARM_ST16(a, v, s) store<uint16_t>(a, (uint16_t)(v))
#define ARM_ST32(a, v, s) store<uint32_t>(a, v)
#define ARM_ST16U ARM_ST16
#define ARM_ST32U ARM_ST32
#define ARM_SWI(n, pc) stop("system call", pc)
#define ARM_UNDEF(w, pc) stop("undefined instruction", pc)
#define ARM_UNALIGNED(a) stop("not aligned", a)
#define ARM_HINT(n) ((void)0)
#define ARM_EXCL_MARK(a, n) ((void)0)
#define ARM_EXCL_TAKE(a, n) 1u
#define ARM_EXCL_CLEAR() ((void)0)
#define ARM_CP15_READ(key) 0u
#define ARM_CP15_WRITE(key, v) ((void)(v))
#define ARM_VFP_VECTOR(w) stop("vector", w)
'''
MAIN = '''
#include <cstdio>
#include <cstdlib>
#include "test.h"
extern const ArmModule arm_program;
unsigned char g_memory[0x200008];
void stop(const char* why, uint32_t where) { printf("%s at %x\\n", why, where); exit(1); }
static void give_time(ArmCtx* c) { c->ticks += 1000000; }
int main(int, char** v)
{
    FILE* f = fopen(v[1], "rb");
    const size_t got = fread(g_memory, 1, 0x100000, f);
    (void)got;
    for (int i = 3; v[i]; i++)
    {
        ArmCtx c;
        memset(&c, 0, sizeof c);
        ArmCode code;
        code.tick = give_time;
        code.Add(arm_program);
        c.code = &code;
        c.r[0] = (uint32_t)strtoul(v[i], 0, 10);
        c.r[13] = 0x81180000u;
        c.r[14] = 0xFFFFFFF0u;
        c.r[15] = (uint32_t)strtoul(v[2], 0, 16);
        for (int n = 4; n < 12; n++) c.r[n] = 0x1111u * n;
        arm_set_fpscr_v7(&c, 0);
        if (!arm_run(&c, 0xFFFFFFF0u)) stop("nobody recompiled", c.r[15]);
        arm::vfp::LeaveHostFpu();
        for (int n = 4; n < 12; n++) if (c.r[n] != 0x1111u * n) stop("a kept register changed", n);
        if (c.r[13] != 0x81180000u) stop("stack", c.r[13]);
        printf("%u\\n", c.r[0]);
    }
}
'''


def run(command, what):
    r = subprocess.run(command, capture_output=True, text=True, errors='replace')
    if r.returncode:
        raise AssertionError(f'{what}: {r.stdout[-1500:]}{r.stderr[-3000:]}')
    return r.stdout


def read_elf(path):
    """-> (entry, [(address, bytes, code?, constant?)])"""
    with open(path, 'rb') as f:
        data = f.read()
    entry, at = struct.unpack_from('<II', data, 24)
    size, count = struct.unpack_from('<HH', data, 42)
    parts = []
    for n in range(count):
        kind, offset, address, _, length, _, flags, _ = struct.unpack_from('<8I', data, at + n * size)
        if kind == 1:
            parts.append((address, data[offset:offset + length], bool(flags & 1), not flags & 2))
    return entry, parts


class Programs(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.cxx = find_cxx()
        if not cls.cxx or 'g++' in os.path.basename(cls.cxx[0]) and 'clang' not in cls.cxx[0]:
            raise unittest.SkipTest('no clang')
        cls.dir = tempfile.TemporaryDirectory()
        cls.addClassCleanup(cls.dir.cleanup)
        cls.shared = []
        cls.flags = ['-std=c++20', '-frounding-math', '-ffp-contract=off', '-I', RUNTIME, '-I', cls.dir.name]
        with open(os.path.join(cls.dir.name, 'test.h'), 'w') as f:
            f.write(HEADER)
        with open(os.path.join(cls.dir.name, 'main.cpp'), 'w') as f:
            f.write(MAIN)
        for source in (os.path.join(RUNTIME, 'arm', 'arm_vfp.cpp'), os.path.join(RUNTIME, 'arm', 'arm_functions.cpp'),
                       os.path.join(cls.dir.name, 'main.cpp')):
            made = os.path.join(cls.dir.name, os.path.basename(source) + '.o')
            run(cls.cxx + cls.flags + ['-O1', '-c', source, '-o', made], source)
            cls.shared.append(made)

    def build_arm(self, name, options, out):
        cc = [c for c in self.cxx if c != '--driver-mode=g++'] + ['-x', 'c']
        command = cc + ['--target=armv7a-none-eabihf', '-mcpu=cortex-a9', '-mfpu=neon', '-ffreestanding', '-fno-math-errno', '-nostdlib', '-fuse-ld=lld', '-w',
                        *options, os.path.join(PROGRAMS, name), f'-Wl,--image-base={BASE:#x},-e,test_main', '-o', out]
        r = subprocess.run(command, capture_output=True, text=True)
        if r.returncode and re.search(r'unable to create target|No available targets|invalid linker|unknown target', r.stderr):
            self.skipTest('this clang does not build for ARM')
        self.assertEqual(r.returncode, 0, r.stderr[-3000:])

    def recompiled(self, name, options, tag):
        d = os.path.join(self.dir.name, tag)
        os.makedirs(d)
        elf = os.path.join(d, 'prog.elf')
        self.build_arm(name, options, elf)
        entry, parts = read_elf(elf)
        image = flow.Image([flow.Segment(a, b, code=x, constant=c) for a, b, x, c in parts if b])
        program = flow.discover(image, [(entry & ~1, bool(entry & 1))], isa.V7A)
        report = emit_functions.write(program, d, emit_functions.Options(header='test.h', name='arm_program'))
        self.assertEqual((report.unknown, report.bad), ([], []), tag)
        memory = bytearray(0x100000)
        for a, b, _, _ in parts:
            memory[a - BASE:a - BASE + len(b)] = b
        # (not "memory": d is on the include path, and on a Mac libc++'s headers include <memory>)
        with open(os.path.join(d, 'memory.bin'), 'wb') as f:
            f.write(memory)
        exe = os.path.join(d, 'prog.exe')
        run(self.cxx + self.flags + ['-O1', '-w', '-I', d, *(os.path.join(d, n) for n in report.files), *self.shared, '-o', exe], tag)
        out = run([exe, os.path.join(d, 'memory.bin'), f'{entry:x}', *map(str, SEEDS)], tag)
        return [int(v) for v in out.split()], program

    def native(self, name):
        exe, main = os.path.join(self.dir.name, name + '.exe'), os.path.join(self.dir.name, name + '_main.c')
        with open(main, 'w') as f:
            f.write('#include <stdio.h>\n#include <stdint.h>\nuint32_t test_main(uint32_t);\nint main(void) {'
                    + ''.join(f'printf("%u\\n", test_main({s}u));' for s in SEEDS) + '}\n')
        cc = [c for c in self.cxx if c != '--driver-mode=g++'] + ['-x', 'c']
        # (the program brings its own memcpy and memset, and so does Windows' C library: other names here)
        names = ['-Dmemcpy=our_memcpy', '-Dmemset=our_memset']
        run(cc + ['-O1', '-ffp-contract=off', '-fno-builtin', '-w', *names, main, os.path.join(PROGRAMS, name), '-o', exe], name)
        return [int(v) for v in run([exe], name).split()]

    def check(self, name, variants):
        want = self.native(name)

        def one(variant):
            return variant, self.recompiled(name, variant.split(), name[:-2] + variant.replace(' ', ''))
        with ThreadPoolExecutor(min(4, os.cpu_count() or 1)) as pool:
            results = list(pool.map(one, variants))
        for variant, (got, _) in results:
            self.assertEqual(got, want, f'{name} {variant}')
        return {v: p for v, (_, p) in results}

    def test_shapes(self):
        programs = self.check('shapes.c', [f'{state} -O{level}' for state in ('-mthumb', '-marm') for level in '0123s'])
        used = {i.op for p in programs.values() for f in p.functions.values() for i in f.code.values()}
        self.assertLessEqual({'IT', 'CBZ', 'CBNZ', 'TBB', 'TBH', 'MOVT', 'UBFX', 'BFI', 'MLS'}, used)

    def test_vectors(self):
        self.check('vectors.c', ['-mthumb -O2', '-mthumb -O0', '-marm -O2', '-mthumb -O3 -ffast-math'])


if __name__ == '__main__':
    unittest.main()
