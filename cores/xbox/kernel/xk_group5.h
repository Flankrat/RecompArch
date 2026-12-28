/* SPDX-License-Identifier: MIT
 * Copyright (c) 2026 RecompArch contributors
 *
 * Video output and the settings of the devices on the console's bus: kernel functions 1, 2, 3, 4 and 46.
 * INTERFACE.md explains each part. */
#ifndef XK_GROUP5_H
#define XK_GROUP5_H

#include <stdint.h>

#include "xk_call.h"

#ifdef __cplusplus
extern "C" {
#endif

/* ---- Provided by xk_group5.c ---- */

extern const XkEntry xk_group5[];
extern const unsigned xk_group5_count;        /* 5 */
void xk_group5_start(uint32_t saved_picture); /* R2; called once at most, before the game starts */
void xk_group5_note_counts(void);             /* R30 */

/* ---- Provided by the program (stand-ins in the test program) ---- */

typedef struct XkVideoMode {
    uint32_t number;      /* DisplayMode as it came */
    uint32_t known;       /* 1, or 0 for R10 */
    uint32_t width;       /* points */
    uint32_t height;      /* lines of the whole picture, also for half pictures */
    uint32_t rate;        /* 50 or 60; the program knows that a television's 60 are 59.94 */
    uint32_t interlaced;  /* 1: half pictures */
    uint32_t format;      /* SourceColorFormat as it came */
    uint32_t bits;        /* 15, 16 or 32 */
    uint32_t pitch;       /* bytes, R13 */
    uint32_t picture;     /* address for the graphics chip, R6 */
} XkVideoMode;

/* These three come back at once and may be called from any thread and in interrupt code.
 * `mode` is valid only during the call. */
void xk_show_mode(const XkVideoMode *mode);
void xk_show_picture(int on);
void xk_show_filter(uint32_t option, uint32_t value);

/* The console's region number, the owner's video flags and the cable in the system chip's counting, as they are now. */
void xk_video_settings(uint32_t *region, uint32_t *flags, uint32_t *cable);

/* After a write that changed or could have changed a byte of a device that exists: where, and how many bytes. */
void xk_pci_written(uint32_t bus, uint32_t device, uint32_t function, uint32_t first, uint32_t bytes);

#ifdef __cplusplus
}
#endif
#endif
