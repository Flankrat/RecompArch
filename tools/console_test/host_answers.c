/* SPDX-License-Identifier: GPL-3.0-or-later */
/* The same work as the console's test program (kernels.h) on this computer: what the recompiled
 * program must answer. Built with -ffp-contract=off, so no multiply and add are fused. */
#include "kernels.h"

#include <stdio.h>

int main(void)
{
    u32 answers[ANSWERS];
    RunKernels(answers);
    for (int i = 0; i < ANSWERS; i++) printf("%s %08x\n", kAnswerNames[i], answers[i]);
    /* paired singles, worked out by hand: 1.5 * 0.125 * 2 and -2.25 * 3 * 2, swapped */
    union { float f; u32 u; } a = { -13.5f }, b = { 0.375f };
    printf("paired %08x\n", a.u ^ (b.u >> 1));
    return 0;
}
