/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Where the SNES's sound chip makes one sample out of four: a voice plays its samples faster or slower than
 * they were recorded, so most of the time it is somewhere between two of them. The chip weighs four samples with
 * a table of its own. smooth4.c does the same with weights it works out from a formula, written without that table
 * (clean room), so the sound is very close to a SNES's but can't be compared with one sample by sample. */
#ifndef RECOMPARCH_SNES_SMOOTH_H
#define RECOMPARCH_SNES_SMOOTH_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#include "smooth4.h"

typedef struct smooth4_weights SnesSmooth; /* the sound chip's state holds one */

/* Once, before the first sound. */
void snes_smooth_prepare(SnesSmooth* w);

/* position: how far between s[1] and s[2], 0 to 4095 (4096 would be s[2]); the chip ignores its lowest four bits.
 * s: four samples as the chip's decoder gives them (the lowest bit is 0), the oldest first. */
int32_t snes_smooth(const SnesSmooth* w, uint32_t position, const int16_t s[4]);

#ifdef __cplusplus
}
#endif
#endif
