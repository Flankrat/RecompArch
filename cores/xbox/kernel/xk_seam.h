/* SPDX-License-Identifier: MIT
 * Copyright (c) 2026 RecompArch contributors
 *
 * The seam between xboxrecomp's kernel functions and RecompArch's own (cores/xbox/kernel/): both kinds
 * live side by side and each import of a game goes to one of them, chosen once at the start, when the
 * toolkit fills its table of the game's imports (patch 0050). A call costs nothing extra.
 *
 * RECOMP_XBOX_KERNEL      not set: each function as its default says (s_default_ours in xk_seam.c)
 *                         old: xboxrecomp's everywhere, with its argument sizes, as before the seam
 *                         ours: every function there is of ours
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

const XkNumber *xk_number(uint32_t number); /* NULL: no such export */
unsigned xk_stack_bytes(const XkNumber *n); /* what the function takes off the stack when it returns */

/* Before xbox_kernel_bridge_init: reads RECOMP_XBOX_KERNEL and has the toolkit ask xk_seam_import */
void xk_seam_install(void);
/* After it: the start line, which every log carries */
void xk_seam_report(void);
/* How often each function was called so far; prints nothing unless RECOMP_XBOX_KERNEL_COUNT=1 */
void xk_seam_calls(void);

/* What the toolkit asks for each import of the game: *bridge and *arg_bytes come in as the toolkit would
 * have them (-1: size not known) and go out as chosen. Data exports: data_va, and the other two NULL. */
void xk_seam_import(uint32_t number, uint32_t *data_va, void (**bridge)(void), int *arg_bytes);

/* Adds functions of ours. One that doesn't match nxdk's list (number, name, bytes) is refused with a
 * line; returns how many were taken. The repository's groups are added by xk_seam_install. */
unsigned xk_seam_add(const XkEntry *entries, unsigned count);
/* Chooses as RECOMP_XBOX_KERNEL does (NULL: the defaults). Returns 0 if part of it was refused (and a
 * line says why); what was refused stays xboxrecomp's. */
int xk_seam_choose(const char *text);
int xk_seam_is_ours(uint32_t number);
/* The whole table, one line a function (recomparch_xbox_check --kernel) */
void xk_seam_table(void (*line)(const char *text));

#ifdef __cplusplus
}
#endif
#endif
