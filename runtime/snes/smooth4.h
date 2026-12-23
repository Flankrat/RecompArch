/* SPDX-License-Identifier: GPL-3.0-or-later */
/*
 * smooth4: a value between two stored samples, as a weighted sum of the four
 * samples around that place. The weights are a cubic B-spline, worked out in
 * whole numbers by smooth4_prepare(). DESIGN.md has the mathematics.
 */
#ifndef SMOOTH4_H
#define SMOOTH4_H

#include <stdint.h>

#define SMOOTH4_PLACES 256  /* places between two neighbouring samples */
#define SMOOTH4_UNITY  2048 /* the weight that stands for 1.0 */

/*
 * One row per place, oldest sample first. The caller owns this, fills it once
 * with smooth4_prepare() and only reads it afterwards. Several threads may
 * share it once it is filled.
 */
struct smooth4_weights {
    int16_t row[SMOOTH4_PLACES][4];
};

void smooth4_prepare(struct smooth4_weights *weights);

/*
 * samples: four neighbouring samples, oldest first, lowest bit 0.
 * place:   0..255, the upper 8 bits of the 12-bit position between samples[1]
 *          and samples[2].
 * Returns the smoothed sample on the same scale, lowest bit 0.
 */
int16_t smooth4_apply(const struct smooth4_weights *weights,
                      const int16_t samples[4], uint8_t place);

#endif
