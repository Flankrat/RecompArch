/* SPDX-License-Identifier: GPL-3.0-or-later */
/* ps1_machine.h: a PlayStation to switch on and run frame by frame. */
#ifndef RECOMPARCH_PS1_MACHINE_H
#define RECOMPARCH_PS1_MACHINE_H

#include <stdbool.h>
#include <stdint.h>

typedef struct Ps1Frame
{
    const uint32_t* pixels; /* a row is `pitch` pixels; the picture is the rectangle below */
    int32_t pitch, x, y, width, height;
    const int32_t* line_widths; /* each line's own width when the picture changed its mode in between */
    const int16_t* sound; /* left, right; 44100 a second; valid until the next frame */
    uint32_t sound_frames;
    int32_t cycles;
} Ps1Frame;

int ps1_machine_open(bool pal); /* 0: out of memory */
/* region: the four letters the drive reads off a PlayStation disc ("SCEA"), or NULL for a disc that has none. They come
 * from the player's disc, never from a setting. 0: the image can't be opened */
int ps1_machine_disc(const char* path, const char* region);
void ps1_machine_close(void);
void ps1_machine_frame(Ps1Frame* out);
uint8_t* ps1_machine_ram(void);
void ps1_machine_pad(unsigned port, uint16_t buttons); /* 1 = pressed, in the pad's own order */

uint16_t ps1_machine_pad_lines(unsigned port); /* as the console reads them: 0 = pressed */

#endif
