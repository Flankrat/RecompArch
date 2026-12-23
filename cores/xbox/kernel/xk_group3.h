/* SPDX-License-Identifier: MIT
 * Copyright (c) 2026 RecompArch contributors
 *
 * What the original Xbox says about itself: nine data exports and ExQueryNonVolatileSetting. */
#ifndef XK_GROUP3_H
#define XK_GROUP3_H

#include "xk_call.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Data exports live in the console's memory. Other groups declare the same type. */
#ifndef XK_DATA_DECLARED
#define XK_DATA_DECLARED
typedef struct XkData {
    uint16_t number;                  /* the export's number */
    uint16_t bytes;                   /* its size */
    const char *name;
    void (*fill)(uint32_t address);   /* called once, before the game starts */
} XkData;
#endif

/* Both lists are sorted by number. */
extern const XkEntry xk_group3[];
extern const unsigned xk_group3_count;        /* 1 */
extern const XkData xk_group3_data[];
extern const unsigned xk_group3_data_count;   /* 9 */

/* The settings of a console nobody has set up yet. */
void xk_group3_default_settings(uint8_t block[256]);

/* Provided by the program. The rule numbers are those of NOTE.md. */
typedef struct XkConsole {
    uint32_t cache_partitions;        /* R5 */
    uint32_t hardware_flags;          /* R7 */
    uint8_t graphics_revision;        /* R6 */
    uint8_t media_revision;           /* R6 */
    uint16_t kernel_version[4];       /* R9: major, minor, build, Qfe */
    uint32_t video_cable;             /* R14 */
    uint8_t hd_key[16];               /* R8 */
    uint8_t signature_key[16];
    uint8_t alternate_keys[16][16];
    const char *program_path;         /* R10 to R13, ends with a zero byte */
} XkConsole;

const XkConsole *xk_console(void);                /* never NULL; what it points to doesn't change */
void xk_settings_read(uint8_t block[256]);        /* a copy of the block as it is now; any thread */

#ifdef __cplusplus
}
#endif
#endif
