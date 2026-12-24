/* SPDX-License-Identifier: MIT
 * Copyright (c) 2026 RecompArch contributors
 *
 * xk_host.c: what our kernel functions ask of the PC. These are for the program around it. */
#ifndef XK_HOST_H
#define XK_HOST_H

#include "xk_group4.h"

#ifdef __cplusplus
extern "C" {
#endif

void xk_host_install(void); /* before any of our functions is called (xk_seam_install does it) */
void xk_host_start(void);   /* once the imports are filled in and before the game's first instruction */
void xk_host_finish(void);  /* at the end, while the log is still open: what our functions counted. Only the first call counts. */
/* What the program still has to do when the game ends itself, right before the process goes */
void xk_host_on_end(void (*last_words)(void));
/* For the self-test: is called in place of leaving the process, and gets DbgPrint's texts */
void xk_host_test(void (*leave)(const XkEnd *end, int code), void (*text)(const char *text, uint32_t bytes));

#ifdef __cplusplus
}
#endif
#endif
