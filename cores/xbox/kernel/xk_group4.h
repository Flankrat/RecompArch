/* SPDX-License-Identifier: MIT
 * Copyright (c) 2026 RecompArch contributors
 *
 * Ending and restarting the program, the page for the next program, and a developer's texts:
 * DbgPrint, HalRegisterShutdownNotification, HalReturnToFirmware, KeBugCheck, HalInitiateShutdown,
 * and the data export LaunchDataPage. INTERFACE.md explains each declaration. */
#ifndef XK_GROUP4_H
#define XK_GROUP4_H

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

extern const XkEntry xk_group4[];
extern const unsigned xk_group4_count;        /* 5 */
extern const XkData xk_group4_data[];
extern const unsigned xk_group4_data_count;   /* 1 */
void xk_group4_note_counts(void);

/* What the program provides. */

enum {
    XK_END_HALT = 0,        /* stand still */
    XK_END_RESTART = 1,     /* start the same program once more */
    XK_END_LAUNCH = 2,      /* start the program that `path` names */
    XK_END_MENU = 3,        /* the console's own menu */
    XK_END_POWER_OFF = 4,
    XK_END_FAULT = 5
};

typedef struct XkEnd {
    uint32_t kind;          /* XK_END_... */
    uint32_t code;          /* R17 to R19 */
    const uint8_t *page;    /* 4096 bytes, or NULL if there is none */
    uint32_t page_kind;     /* bytes 0 and 4 of the page as numbers; 0 without a page */
    uint32_t page_program;
    const char *path;       /* never NULL; "" if there is none */
    uint32_t folder_length; /* R25 */
} XkEnd;

void xk_ending(uint32_t kind);
_Noreturn void xk_end(const XkEnd *end);
_Noreturn void xk_wait_for_end(void);
uint32_t xk_this_thread(void);
void xk_call_game(uint32_t function, uint32_t argument);
int xk_launch_kept(uint8_t page[4096]);
uint32_t xk_launch_new_page(void);
int xk_debug_text_wanted(void);
void xk_debug_text(const char *text, uint32_t bytes);

#ifdef __cplusplus
}
#endif
#endif
