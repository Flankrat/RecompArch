# SPDX-License-Identifier: GPL-3.0-or-later
"""The MIPS recompiler (tools/mips) against the R3000A interpreter (runtime/mips/r3000a_interp.h): random
programs run both ways and must agree on every register, every store in order and time, every
exception and interrupt. The two are written separately, so a mistake has to be made twice to hide.
Every second program is one a loader moved; every other pair looks at the time only at taken jumps.
Skipped where there is no C compiler.

  python -m unittest discover -s tools/tests -p test_mips_lockstep.py
  RECOMP_MIPS_SEEDS=100: more programs
"""
import os
import random
import re
import struct
import subprocess
import sys
import tempfile
import unittest

HERE = os.path.dirname(os.path.abspath(__file__))
TOOLS = os.path.dirname(HERE)
ROOT = os.path.dirname(TOOLS)
sys.path[:0] = [HERE, TOOLS]
import mips_random                               # noqa: E402
from cxx_compiler import find_cxx                # noqa: E402
from mips import emit, flow, isa                 # noqa: E402

CXX = find_cxx()


def build(files, sources, out, tmp, extra=()):
    """Compiles generated files (name: text) with test sources into the program `out`."""
    for name, text in files.items():
        with open(os.path.join(tmp, name), 'w') as f:
            f.write(text)
    made = [os.path.join(tmp, n) for n in files if n.endswith(('.c', '.cpp'))]
    subprocess.run([*CXX, '-x', 'c', '-std=c11', '-O1', '-Wall', '-Werror', '-Wno-unused',
                    '-D_CRT_SECURE_NO_WARNINGS',   # (Windows' headers would have fopen replaced)
                    '-I', tmp, '-I', os.path.join(HERE, 'mips'), '-I', os.path.join(ROOT, 'runtime', 'mips'),
                    *extra, '-o', out, *made, *[os.path.join(HERE, 'mips', s) for s in sources]], check=True)


def moved(image, starts, distance, seed):
    """(the image with random relocated fields, the program as built `distance` lower): every jump, and one
    in three of the instructions with a 16-bit constant, as if a loader had filled them in."""
    r, image, relocs, low = random.Random(seed), bytearray(image), {}, 0x80010000 - distance
    for at in range(0x10000, 0x20000, 4):
        w, = struct.unpack_from('<I', image, at)
        op, a = w >> 26, low + at - 0x10000
        if op in (2, 3):
            relocs[a] = ('26', (0x80000000 | (w & 0x3FFFFFF) << 2) - distance)
        elif r.random() < 0.33 and (op == 15 or 8 <= op < 15 or op in mips_random.LOADS + mips_random.STORES):
            target = 0x80100000 + r.randrange(0x40000)
            kind = 'hi' if op == 15 else r.choice(('lo', '16'))
            struct.pack_into('<I', image, at, w & 0xFFFF0000 | flow.reloc_value(kind, target))
            relocs[a] = (kind, target - distance)
    # (the program's file has other numbers in those fields: the loader's work isn't done in it)
    data = bytearray(image[0x10000:0x20000])
    for a in relocs:
        data[a - low] ^= 0x5A
    return bytes(image), flow.Program(isa.R3000A, [flow.Piece(low, data, relocs=relocs)], [s - distance for s in starts])


@unittest.skipUnless(CXX, 'no C compiler')
class Lockstep(unittest.TestCase):
    def test_random_programs(self):
        seeds = int(os.environ.get('RECOMP_MIPS_SEEDS', '4'))
        ran = interpreted = 0
        for seed in range(1, seeds + 1):
            image, starts = mips_random.program(seed)
            check = 'taken' if seed % 4 in (0, 3) else 'block'
            distance = 0x9AB0 * (seed & 0xFF) + 4 if seed % 2 == 0 else 0
            if distance:
                image, prog = moved(image, starts, distance, seed)
            else:
                prog = flow.Program(isa.R3000A, [flow.Piece(0x80010000, image[0x10000:0x20000])], starts)
            prog.find(scan=False)
            handler = flow.Program(isa.R3000A, [flow.Piece(0x80000080, image[0x80:0x94])], [0x80000080]).find(scan=False)
            with self.subTest(seed=seed, check=check, distance=distance), tempfile.TemporaryDirectory() as tmp:
                exe = os.path.join(tmp, 'lockstep.exe')
                build({**emit.write(prog, check=check), **emit.write(handler, 'handler')}, ['lockstep.c'], exe, tmp,
                      ['-DTEST_HOLD_CODE_STORES', f'-DMOVED={distance}u'])
                with open(os.path.join(tmp, 'image'), 'wb') as f:
                    f.write(image)
                with open(os.path.join(tmp, 'starts'), 'wb') as f:
                    f.write(struct.pack(f'<{len(starts)}I', *starts))
                r = subprocess.run([exe, os.path.join(tmp, 'image'), os.path.join(tmp, 'starts'), str(seed), '400'],
                                   capture_output=True, text=True)
                self.assertEqual(r.returncode, 0, r.stdout[-2000:] + r.stderr[-500:])
                numbers = [int(x) for x in re.findall(r'\d+', r.stdout)]
                ran, interpreted = ran + numbers[1], interpreted + numbers[2]
        # the comparison means something only when most of it was compiled code
        self.assertLess(interpreted, ran * 0.35, f'{interpreted} of {ran}')


if __name__ == '__main__':
    unittest.main()
