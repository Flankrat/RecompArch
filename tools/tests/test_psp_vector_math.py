# SPDX-License-Identifier: GPL-3.0-or-later
"""The running PSP's vector arithmetic (families/psp/vector_math.cpp): PPSSPP's interpreter gets, for every
number, the same bits as recompiled code (runtime/psp/vfpu_math.cpp), and none come from the PC's C library,
which is less exact and not the same on Windows and Linux. Built without PPSSPP's source."""
import os
import re
import sys
import unittest

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(os.path.dirname(HERE))
sys.path.insert(0, os.path.join(ROOT, 'tools', 'psp'))
import ppsspp_cuts as cuts          # noqa: E402
from test_psp_vfpu import CXX, run_cxx     # noqa: E402

FAMILY = os.path.join(ROOT, 'families', 'psp')
NAMES = ('sin', 'cos', 'asin', 'sqrt', 'rsqrt', 'rcp', 'exp2', 'rexp2', 'log2')

PROGRAM = '''
#include <stdio.h>
#include "%s"
int main()
{
    struct { const char* name; float (*ours)(float); uint32_t (*exact)(uint32_t); } all[] = { %s };
    for (auto& f : all)
    {
        unsigned wrong = 0;
        for (uint64_t u = 0; u < 0x100000000ull; u += 9973) wrong += bits(f.ours(number((uint32_t)u))) != f.exact((uint32_t)u);
        printf("%%s %%u %%08x\\n", f.name, wrong, bits(f.ours(0.3f)));
    }
    float s, c;
    vfpu_sincos(0.3f, s, c);
    printf("sincos %%d\\n", s == vfpu_sin(0.3f) && c == vfpu_cos(0.3f));
}
''' % (os.path.join(FAMILY, 'vector_math.cpp').replace('\\', '/'),
       ', '.join(f'{{ "{n}", vfpu_{n}, recomp_psp::vfpu_{n} }}' for n in NAMES))


class VectorMath(unittest.TestCase):
    @unittest.skipUnless(CXX, 'no C++ compiler')
    def test_the_same_bits_as_recompiled_code(self):
        lines = run_cxx(PROGRAM)
        self.assertEqual([line.split()[:2] for line in lines[:-1]], [[n, '0'] for n in NAMES])
        self.assertEqual(len({line.split()[2] for line in lines[:-1]}), len(NAMES), 'two functions give the same')
        self.assertEqual(lines[-1], 'sincos 1')

    def test_ppsspps_own_are_out(self):
        """Its table readers are cut, the fallbacks to the C library aren't built, the exact roots are switched on."""
        firsts = [(name, first) for name, first, _, _ in cuts.CUTS]
        self.assertIn(('Core/MIPS/MIPSVFPUUtils.cpp', '// Lookup tables.'), firsts)
        self.assertIn(('Core/MIPS/InterpreterVFPU.cpp', 'static const bool USE_VFPU_SQRT'), firsts)
        with open(os.path.join(FAMILY, 'CMakeLists.txt'), encoding='utf-8') as f:
            self.assertIn('Core/MIPS/MIPSVFPUFallbacks', f.read())
        with open(os.path.join(FAMILY, 'vector_math.cpp'), encoding='utf-8') as f:
            self.assertFalse(re.search(r'<c?math', f.read()))


if __name__ == '__main__':
    unittest.main()
