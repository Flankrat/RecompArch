/* SPDX-License-Identifier: MIT
 * Copyright (c) 2026 RecompArch contributors
 *
 * How RecompArch's own original Xbox kernel functions are called. One call from the game is one XkCall.
 * INTERFACE.md explains each part. */
#ifndef XK_CALL_H
#define XK_CALL_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define XK_MAX_ARGS 10 /* the longest list among nxdk's exports with a fixed length: 40 bytes */

typedef struct XkCall {
    uint32_t arg[XK_MAX_ARGS]; /* in the order of the function's declaration; unused ones are 0 */
    uint32_t ret;              /* the result (register EAX); set to 0 before the call */
    uint32_t ret_hi;           /* upper half of a 64-bit result (EDX); leave it alone otherwise */
} XkCall;

typedef void (*XkFunction)(XkCall *call);

typedef struct XkEntry {
    uint16_t number;    /* the export's number */
    uint8_t arg_bytes;  /* bytes of arguments, checked against nxdk's list */
    const char *name;
    XkFunction function;
} XkEntry;

/* Provided by the program (by your own stand-ins in your test program). */

/* The host's address of `bytes` bytes of the console's memory at `address`, in one piece, readable and writable.
 * NULL if any of them doesn't exist, or if bytes is 0. */
void *xk_mem(uint32_t address, uint32_t bytes);

/* Bytes before the first zero byte at `address`, at most `most`. 0 if the address doesn't exist. */
uint32_t xk_cstr_len(uint32_t address, uint32_t most);

/* One line for the log, like printf, without a line end. Never contents of the console's memory. */
void xk_note(const char *format, ...);

#ifdef __cplusplus
}
#endif
#endif
