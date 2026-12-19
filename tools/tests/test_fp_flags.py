# SPDX-License-Identifier: GPL-3.0-or-later
"""Tests for the floating-point helpers Dolphin's per-game settings ask for
(runtime/cpu/ppc_context.h ppc_zero_divide / ppc_nan_result, used by the code tools/recomp.py
makes for needs_div_by_zero / needs_accurate_nans games) and the XFB encoder that writes display
copies into RAM (runtime/gx/xfb_encode.h): the helpers give Dolphin's results (the C++ part runs
where a C++ compiler is on PATH, else it is skipped). What the recompiled instructions do with
those settings (and without them) is checked by running recompiled code, not by comparing the
generated text.

  python -m unittest discover -s tools/tests      (from the repo root)
"""
import os
import subprocess
import tempfile
import sys
import unittest

TOOLS = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
ROOT = os.path.dirname(TOOLS)

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from cxx_compiler import find_cxx   # noqa: E402


CXX = find_cxx()

PROGRAM = r'''
#include "runtime/cpu/ppc_context.h"
#include "runtime/gx/xfb_encode.h"
#include <cstdio>
#include <cstring>
static uint64_t bits(double d) { uint64_t u; memcpy(&u, &d, 8); return u; }
static double from(uint64_t u) { double d; memcpy(&d, &u, 8); return d; }
// the game's handler, made up (the runtime's runs the game's: cpu.cpp, reached through the
// pseudo SPR PPC_SPR_FP_EXCEPTION): clears the exception bits as the SDK does, then goes past
// the instruction, or back to it `repeat` times first
static int calls = 0, repeat = 0;
static bool again = false;
extern "C" void ppc_mtspr(PPCContext& ctx, uint8_t*, uint32_t spr, uint32_t)
{
    if (spr != PPC_SPR_FP_EXCEPTION) return;
    calls++;
    ctx.fpscr &= ~0xC6000000u;   // FX FEX ZX
    again = repeat-- > 0;
}
extern "C" uint32_t ppc_mfspr(PPCContext&, uint32_t spr) { return spr == PPC_SPR_FP_EXCEPTION && again; }
int main()
{
    // division by zero: ZX and FX; with ZE also FEX and no result
    static PPCContext c{};
    c.fpscr = 0;
    bool w1 = ppc_zero_divide(c, nullptr, 0x80001234);
    uint32_t f = c.fpscr;
    c.fpscr = 0x10;
    bool w2 = ppc_zero_divide(c, nullptr, 0x80001234);
    printf("%d %08x %d %08x %d\n", w1, f, w2, c.fpscr, calls);
    // exceptions on (MSR FE0): with ZE the handler runs once, and its clearing stays; going
    // back to the instruction twice runs it three times; without ZE no exception
    c.msr = 0x800;
    c.fpscr = 0x10;
    bool w3 = ppc_zero_divide(c, nullptr, 0x80001234);
    printf("%d %08x %d\n", w3, c.fpscr, calls);
    repeat = 2;
    c.fpscr = 0x10;
    (void)ppc_zero_divide(c, nullptr, 0x80001234);
    c.fpscr = 0;
    bool w4 = ppc_zero_divide(c, nullptr, 0x80001234);
    printf("%d %d %08x\n", calls, w4, c.fpscr);
    // NaNs: numbers that give one -> the positive default; else the first NaN operand, quiet
    double inf = 1e308 * 10;
    printf("%016llx\n", (unsigned long long)bits(ppc_nan_result(inf - inf, inf, inf, inf)));
    double snan = from(0x7FF0000000000001ull), qnan2 = from(0xFFF8000000000002ull);
    printf("%016llx\n", (unsigned long long)bits(ppc_nan_result(snan + qnan2, 1.0, qnan2, snan)));
    printf("%016llx\n", (unsigned long long)bits(ppc_nan_result(2.5, 1.0, 1.0, 1.0)));
    // the XFB encoder: white, black, red, and an odd last pixel
    uint8_t px[] = { 255, 255, 255, 255, 0, 0, 0, 255, 255, 0, 0, 255 }, o[8];
    XfbEncodeRow(px, 2, o);
    printf("%d %d %d %d\n", o[0], o[1], o[2], o[3]);
    XfbEncodeRow(px + 8, 1, o);
    printf("%d %d %d %d\n", o[0], o[1], o[2], o[3]);
}
'''


@unittest.skipUnless(CXX, 'no C++ compiler on PATH')
class Helpers(unittest.TestCase):
    def test_helpers(self):
        with tempfile.TemporaryDirectory() as tmp:
            src, exe = os.path.join(tmp, 't.cpp'), os.path.join(tmp, 't.exe')
            with open(src, 'w') as f:
                f.write(PROGRAM)
            subprocess.run([*CXX, '-std=c++20', '-I', ROOT, '-o', exe, src], check=True)
            out = subprocess.run([exe], check=True, capture_output=True, text=True).stdout.split('\n')
        # (MSR FE0/FE1 off: the bits only, no exception)
        self.assertEqual(out[0], '1 84000000 0 c4000010 0')
        # on: the handler once, the result not written (ZE), the bits as it left them
        self.assertEqual(out[1], '0 00000010 1')
        # back to the instruction twice: 1 + 3 calls; without ZE no exception and a result
        self.assertEqual(out[2], '4 1 84000000')
        self.assertEqual(out[3], '7ff8000000000000')   # (an x86 processor gives fff8...)
        self.assertEqual(out[4], 'fff8000000000002')   # frB's NaN: frA is a number
        self.assertEqual(out[5], '4004000000000000')   # 2.5 unchanged
        # white Y 235, black Y 16, the pair's U and V grey (128); red Y 82 U 90 V 239
        self.assertEqual(out[6], '235 128 16 128')
        self.assertEqual(out[7], '82 90 82 239')


if __name__ == '__main__':
    unittest.main()
