// SPDX-License-Identifier: GPL-3.0-or-later
// RecompArch: the vector unit's sine, roots, logarithm and so on for the running console, from the same
// file the recompiled code uses (runtime/psp/vfpu_math.cpp). PPSSPP at the commit we fetch reads tables for
// them (assets/vfpu); without those it asks the PC's C library, which is less exact than the tables and not
// the same everywhere (the arcsine's last bits differ between Windows and Linux). These need no files, are
// what a PSP gives, and are the same on every PC. tools/psp/ppsspp_cuts.py takes PPSSPP's versions out of Core/MIPS/MIPSVFPUUtils.cpp.
//
// (declared here and not through PPSSPP's MIPSVFPUUtils.h, so that tools/tests/test_psp_vector_math.py can
// build this file without PPSSPP's source; a wrong name or argument is an error when the program is linked)
#include <cstring>

#include "psp/vfpu_math.h"

static uint32_t bits(float x)
{
    uint32_t u;
    memcpy(&u, &x, sizeof u);
    return u;
}
static float number(uint32_t u)
{
    float x;
    memcpy(&x, &u, sizeof x);
    return x;
}

float vfpu_sin(float x) { return number(recomp_psp::vfpu_sin(bits(x))); }
float vfpu_cos(float x) { return number(recomp_psp::vfpu_cos(bits(x))); }
void vfpu_sincos(float x, float& s, float& c)
{
    s = vfpu_sin(x);
    c = vfpu_cos(x);
}
float vfpu_asin(float x) { return number(recomp_psp::vfpu_asin(bits(x))); }
float vfpu_sqrt(float x) { return number(recomp_psp::vfpu_sqrt(bits(x))); }
float vfpu_rsqrt(float x) { return number(recomp_psp::vfpu_rsqrt(bits(x))); }
float vfpu_rcp(float x) { return number(recomp_psp::vfpu_rcp(bits(x))); }
float vfpu_exp2(float x) { return number(recomp_psp::vfpu_exp2(bits(x))); }
float vfpu_rexp2(float x) { return number(recomp_psp::vfpu_rexp2(bits(x))); }
float vfpu_log2(float x) { return number(recomp_psp::vfpu_log2(bits(x))); }

// (vh2f, vfim and vf2h: a half too small for a normal one is 0, and a float is cut off, not rounded)
float recomp_psp_from_half(uint16_t half) { return number(recomp_psp::vfpu_h2f(half)); }
uint16_t recomp_psp_to_half(float full) { return (uint16_t)recomp_psp::vfpu_f2h(bits(full)); }
