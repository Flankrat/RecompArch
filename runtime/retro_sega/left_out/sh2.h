/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Stands in for the header BlastEm makes for the 32X's processors, which aren't part of this build:
 * only what BlastEm's own headers and genesis.c name. */
#ifndef SH2_H_
#define SH2_H_
#include <stdint.h>
#include "backend.h"
typedef struct sh2_options sh2_options;
typedef struct sh2_context
{
    uint32_t cycles;
} sh2_context;
#endif
