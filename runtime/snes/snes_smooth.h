/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Where the SNES's sound chip makes one sample out of four: a voice plays its samples faster or slower than
 * they were recorded, so most of the time it is somewhere between two of them.
 *
 * STAND-IN: a straight line between the two nearest samples. The chip weighs all four; our own replacement for how
 * it does that is written separately and goes in here. Until then the sound isn't exactly a SNES's and
 * can't be compared with one sample by sample. */
#ifndef RECOMPARCH_SNES_SMOOTH_H
#define RECOMPARCH_SNES_SMOOTH_H

#include <stdint.h>

#define SNES_SMOOTH_IS_STAND_IN 1

/* position: how far between s[1] and s[2], 0 to 4095 (4096 would be s[2]); s: four samples, the oldest first. */
static inline int32_t snes_smooth(uint32_t position, const int16_t s[4])
{
    return s[1] + ((s[2] - s[1]) * (int32_t)(position & 0xFFF)) / 4096;
}

#endif
