# SPDX-License-Identifier: GPL-3.0-or-later
"""The MIPS recompiler (tools/mips) against the R3000A interpreter (runtime/mips/r3000a_interp.h): random
programs run both ways and must agree on every register, every store in order and time, every
exception and interrupt. The two are written separately, so a mistake has to be made twice to hide.
Skipped where there is no C compiler.

  python -m unittest discover -s tools/tests -p test_mips_lockstep.py
  RECOMP_MIPS_SEEDS=100: more programs
"""
import os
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
    made = [os.path.join(tmp, n) for n in files if n.endswith('.c')]
    subprocess.run([*CXX, '-x', 'c', '-std=c11', '-O1', '-Wall', '-Werror', '-Wno-unused',
                    '-D_CRT_SECURE_NO_WARNINGS',   # (Windows' headers would have fopen replaced)
                    '-I', tmp, '-I', os.path.join(HERE, 'mips'), '-I', os.path.join(ROOT, 'runtime', 'mips'),
                    *extra, '-o', out, *made, *[os.path.join(HERE, 'mips', s) for s in sources]], check=True)


@unittest.skipUnless(CXX, 'no C compiler')
class Lockstep(unittest.TestCase):
    def test_random_programs(self):
        seeds = int(os.environ.get('RECOMP_MIPS_SEEDS', '4'))
        ran = interpreted = 0
        for seed in range(1, seeds + 1):
            image, starts = mips_random.program(seed)
            prog = flow.Program(isa.R3000A, [flow.Piece(0x80010000, image[0x10000:0x20000]),
                                             flow.Piece(0x80000080, image[0x80:0x94])],
                                starts + [0x80000080]).find(scan=False)
            with self.subTest(seed=seed), tempfile.TemporaryDirectory() as tmp:
                exe = os.path.join(tmp, 'lockstep.exe')
                build(emit.write(prog), ['lockstep.c'], exe, tmp, ['-DTEST_HOLD_CODE_STORES'])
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
