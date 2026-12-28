/* SPDX-License-Identifier: MIT
 * Copyright (c) 2026 RecompArch contributors
 *
 * Memory of the original Xbox: eighteen kernel functions of our own (15, 17, 23, 165, 166, 168, 171, 173, 175, 176, 178 to
 * 182, 184, 199, 217). The declarations are those of INTERFACE.md. */
#ifndef XK_GROUP6_H
#define XK_GROUP6_H

#include "xk_call.h"

#ifdef __cplusplus
extern "C" {
#endif

/* ---- What this group provides ---- */

#define XK_USE_IMAGE  1u   /* the game's program */
#define XK_USE_STACK  2u
#define XK_USE_POOL   3u
#define XK_USE_CACHE  4u
#define XK_USE_SYSTEM 5u
#define XK_CHOOSE 0xFFFFFFFFu

typedef struct XkMemoryPiece {
    uint32_t address;   /* console address, multiple of 4096 */
    uint32_t bytes;     /* multiple of 4096, not 0 */
    uint32_t physical;  /* multiple of 4096, or XK_CHOOSE; for a window address it isn't looked at */
    uint32_t rights;    /* R10 */
    uint32_t use;       /* XK_USE_... */
} XkMemoryPiece;

typedef struct XkMemorySetup {
    uint32_t user_first;            /* multiple of 65536 */
    uint32_t user_last;             /* last byte, at most 0x7FFFFFFF; user_last + 1 is a multiple of 65536 */
    uint32_t unit;                  /* 4096, 16384 or 65536 (R5) */
    const XkMemoryPiece *pieces;    /* R56; valid only during the call */
    uint32_t piece_count;
} XkMemorySetup;

extern const XkEntry xk_group6[];
extern const unsigned xk_group6_count;                    /* 18 */
int xk_group6_start(const XkMemorySetup *setup);          /* R56: 1 or 0; before the first call of a game */
int xk_group6_restart(const XkMemorySetup *setup);        /* R57: 1 or 0; no thread of the game runs then */
uint32_t xk_memory_take(uint32_t bytes, uint32_t use);    /* R58: window address or 0 */
int xk_memory_give(uint32_t address);                     /* R58: 1, or 0 if nothing was taken there */
void xk_group6_note_counts(void);                         /* R59 */

/* ---- What the program provides ---- */

/* The host's address of RAM itself, always readable and writable, whatever the rights are. NULL beyond 64 MB or if bytes is 0. */
void *xk_ram(uint32_t physical, uint32_t bytes);
int xk_pages_show(uint32_t address, uint32_t physical, uint32_t bytes);
void xk_pages_hide(uint32_t address, uint32_t bytes);
void xk_pages_rights(uint32_t address, uint32_t bytes, uint32_t rights);
void xk_memory_lock(void);
void xk_memory_unlock(void);
/* Round 2 (ROUND-2.md R63): a second lock for whole slow calls; waits; never taken twice by one thread; interrupt code
 * never takes it. Always taken before xk_memory_lock. */
void xk_memory_work_begin(void);
void xk_memory_work_end(void);

#ifdef XK_GROUP6_CHECK
/* For the test program only: goes over all notes. NULL if they agree with each other, else what is wrong. */
const char *xk_group6_sound(void);
uint32_t xk_group6_locks(uint32_t physical); /* the lock count of that page */
/* Round 3 (R60): the larger of the page notes touched and the notes told in this stretch; both counts start again from 0. Inside the lock only. */
uint32_t xk_group6_notes(void);
#endif

#ifdef __cplusplus
}
#endif
#endif
