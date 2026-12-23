/* SPDX-License-Identifier: GPL-3.0-or-later */
/* The Super Game Boy functions SameBoy's core calls, doing nothing: its Core/sgb.c isn't used
 * (cmake/sameboy.cmake says why). The original, Pocket and Color models never need them. */
#include "gb.h"

void GB_sgb_write(GB_gameboy_t* gb, uint8_t value) { (void)gb; (void)value; }
void GB_sgb_render(GB_gameboy_t* gb, bool incomplete) { (void)gb; (void)incomplete; }
void GB_sgb_load_default_data(GB_gameboy_t* gb) { (void)gb; }
