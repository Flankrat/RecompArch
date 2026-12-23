/* SPDX-License-Identifier: GPL-3.0-or-later */
/* snes_smooth.h */
#include "snes_smooth.h"

void snes_smooth_prepare(SnesSmooth* w) { smooth4_prepare(w); }

int32_t snes_smooth(const SnesSmooth* w, uint32_t position, const int16_t s[4]) { return smooth4_apply(w, s, (uint8_t)(position >> 4)); }
