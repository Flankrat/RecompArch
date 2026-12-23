/* SPDX-License-Identifier: GPL-3.0-or-later */
/* A part that overlay.c loads: PART is 0, 1 or 2. It starts with its table of addresses. */
#include "console.h"
#include "overlay.h"
void on_interrupt(void) {}
static u32 work(u32 n, u32 (*shared)(u32))
{
    u32 k, sum = PART;
    for (k = 0; k < n; k++) sum = shared(sum) + k * (PART + 3);
    return sum;
}
static u32 table(u32 n)
{
    switch (n + PART)
    {
    case 0: return 11;
    case 1: return 22 + PART;
    case 2: return 33 * (n + 1);
    case 3: return n << 8 | PART;
    case 4: return 0x44;
    case 5: return n * n;
    default: return PART;
    }
}
#if PART == 0
/* far from the start: in the last sector */
__attribute__((section(".far"), used, noinline)) u32 far_away(u32 x) { u32 n, s = 0; for (n = 0; n < x; n++) s += n * n; return s; }
#else
#define far_away 0
#endif
__attribute__((section(".start"), used)) const Part part = { 100 + PART, work, table, (u32)far_away };
