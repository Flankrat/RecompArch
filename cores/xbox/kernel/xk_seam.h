/* SPDX-License-Identifier: MIT
 * Copyright (c) 2026 RecompArch contributors
 *
 * The seam between xboxrecomp's kernel functions and RecompArch's own (cores/xbox/kernel/): both kinds
 * live side by side and each import of a game goes to one of them, chosen once at the start, when the
 * toolkit fills its table of the game's imports (patch 0050). A call costs nothing extra.
 *
 * RECOMP_XBOX_KERNEL      not set: each function as its default says (s_default_ours in xk_seam.c)
 *                         old: xboxrecomp's everywhere, with its argument sizes (201 and 208: patch 0051's)
 *                         ours: every function and data export there is of ours
 *                         ours:289,335-337: these are ours, all others xboxrecomp's
 * RECOMP_XBOX_KERNEL_COUNT=1: the log says how often each function was called */
#ifndef XK_SEAM_H
#define XK_SEAM_H

#include <stddef.h>
#include <stdint.h>
#include "xk_call.h"

#ifdef __cplusplus
extern "C" {
#endif

#define XK_NUMBERS 379 /* one more than the highest export number */

enum { XK_STDCALL, XK_FASTCALL, XK_CDECL, XK_DATA };

typedef struct XkNumber {
    uint16_t number;
    uint8_t kind;      /* XK_... */
    uint8_t arg_bytes; /* all arguments, the two in registers of a fastcall function included */
    const char *name;
} XkNumber;

extern const XkNumber xk_numbers[]; /* xk_numbers.c, from nxdk's list, sorted by number */
extern const unsigned xk_numbers_count;

/* A data export of ours. The game reads it where it lies, so it has a place in the console's memory. */
#ifndef XK_DATA_DECLARED /* (the groups' own headers declare the same type) */
#define XK_DATA_DECLARED
typedef struct XkData {
    uint16_t number;                  /* the export's number */
    uint16_t bytes;                   /* its size */
    const char *name;
    void (*fill)(uint32_t address);   /* called once, before the game starts */
} XkData;
#endif

const XkNumber *xk_number(uint32_t number); /* NULL: no such export */
unsigned xk_stack_bytes(const XkNumber *n); /* what the function takes off the stack when it returns */

/* Before xbox_kernel_bridge_init: reads RECOMP_XBOX_KERNEL and has the toolkit ask xk_seam_import */
void xk_seam_install(void);
/* xk_console.c: what our functions say about the console, set before any of them is called (xk_seam_install does) */
void xk_console_install(void);
/* The same with xboxrecomp's user part of the settings (96 bytes) given, or NULL when it gave none */
void xk_console_install_from(const uint8_t *user);
/* After xbox_kernel_bridge_init: the start line, which every log carries. Returns how many of the game's
 * imports it calls ours. */
unsigned xk_seam_report(void);
/* How often each function was called so far; prints nothing unless RECOMP_XBOX_KERNEL_COUNT=1 */
void xk_seam_calls(void);

/* What the toolkit asks for each import of the game: *bridge and *arg_bytes come in as the toolkit would
 * have them (-1: size not known) and go out as chosen. Data exports: data_va, and the other two NULL; one
 * of ours is filled here. The toolkit's own code goes on using ITS copy: an export both sides write or
 * read while the game runs (KeTickCount, LaunchDataPage) can't be ours before that code is. */
void xk_seam_import(uint32_t number, uint32_t *data_va, void (**bridge)(void), int *arg_bytes);

/* Adds functions of ours. One that doesn't match nxdk's list (number, name, bytes) is refused with a
 * line; returns how many were taken. The repository's groups are added by xk_seam_install. */
unsigned xk_seam_add(const XkEntry *entries, unsigned count);
/* The same for data exports; each gets a place of its own in the console's memory, 4 KB for all of them.
 * One that has a place keeps it when it is added again. */
unsigned xk_seam_add_data(const XkData *exports, unsigned count);
uint32_t xk_seam_data_address(uint32_t number); /* 0: none of ours */
/* Chooses as RECOMP_XBOX_KERNEL does (NULL: the defaults). Returns 0 if part of it was refused (and a
 * line says why); what was refused stays xboxrecomp's. */
int xk_seam_choose(const char *text);
int xk_seam_is_ours(uint32_t number);
/* How many lines xk_note has handed to the log (written, or dropped when the ring was full): it stops after 16 of
 * one kind (the same line but for its numbers) */
unsigned xk_seam_notes(void);
/* our functions' lines go through a ring that a thread of our own writes out: this writes what is still in it, and how many were dropped */
void xk_seam_flush(void);
#define XK_SEAM_RING_SLOTS 1024u /* the lines the ring holds; more while its writer is behind are dropped */
unsigned xk_seam_notes_waiting(void); /* lines in the ring not yet written (for tests) */
/* For tests: lines written to the log, lines dropped (ring full), and the writer thread (0 not started, 1 running,
 * -1 couldn't be started, 2 being started). Every line xk_seam_notes counts is either written or dropped. */
void xk_seam_ring_counts(unsigned *written, unsigned *dropped, int *writer);
/* The whole table, one line a function (recomparch_xbox_check --kernel) */
void xk_seam_table(void (*line)(const char *text));

#ifdef __cplusplus
}
#endif
#endif
