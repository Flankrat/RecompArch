/* SPDX-License-Identifier: GPL-3.0-or-later */
/* What overlay.c and its parts (overlay_part.c) agree on. */
#ifndef OVERLAY_H
#define OVERLAY_H
#define PART_BASE 0x80180000u
#define PART_SECTORS 3
typedef struct Part
{
    u32 id;
    u32 (*work)(u32 n, u32 (*shared)(u32));
    u32 (*table)(u32 n);
    u32 far_away; /* the first part's function in its last sector */
} Part;
#endif
