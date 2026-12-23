/* SPDX-License-Identifier: MIT
 * Copyright (c) 2026 RecompArch contributors
 *
 * The original Xbox kernel's clock, floating point state and short waits:
 * KeQueryInterruptTime, KeQuerySystemTime, KeRestoreFloatingPointState,
 * KeSaveFloatingPointState, KeStallExecutionProcessor and the counter KeTickCount. */
#ifndef XK_GROUP2_H
#define XK_GROUP2_H

#include <stdint.h>

#include "xk_call.h"

#ifdef __cplusplus
extern "C" {
#endif

#ifndef XK_DATA_DECLARED
#define XK_DATA_DECLARED
typedef struct XkData {
    uint16_t number;                  /* the export's number */
    uint16_t bytes;                   /* its size */
    const char *name;
    void (*fill)(uint32_t address);   /* called once, before the game starts */
} XkData;
#endif

/* What this group provides. */
extern const XkEntry xk_group2[];
extern const unsigned xk_group2_count;        /* 5 */
extern const XkData xk_group2_data[];
extern const unsigned xk_group2_data_count;   /* 1 */

/* Brings KeTickCount up to date. From any thread, as often as you like; about once per millisecond is needed. */
void xk_group2_clock_step(void);

/* One log line for each kind of line that was held back after its first time, with the total. Call it once at the
 * end. Changes nothing. */
void xk_group2_note_counts(void);

/* What the program provides. */

/* Steps of 100 ns since the console was started. Never goes back. */
uint64_t xk_clock(void);
/* What has to be added to xk_clock to get steps of 100 ns since January 1, 1601, Greenwich time. */
int64_t xk_clock_to_date(void);
/* Tells the host's processor that we are spinning. Comes back at once. */
void xk_relax(void);
/* The whole floating point state of the calling game thread, out and in; laid out like FXSAVE in 32-bit code. */
void xk_fp_read(uint8_t image[512]);
void xk_fp_write(const uint8_t image[512]);

#ifdef __cplusplus
}
#endif
#endif
