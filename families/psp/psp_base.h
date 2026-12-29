/* SPDX-License-Identifier: GPL-3.0-or-later */
/* psp_base.h: the PSP itself, played by PPSSPP's parts (tools/psp/ppsspp_cuts.py), as a handful of
 * functions. No window, no sound device, no controller in here: the caller asks for a frame at a time and
 * gets the picture and the sound; it says which buttons are down. One PSP per process (PPSSPP keeps its
 * console in global variables). */
#ifndef RECOMPARCH_PSP_BASE_H
#define RECOMPARCH_PSP_BASE_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* buttons, as the PSP's own controller library numbers them (PSPSDK, pspctrl.h) */
enum
{
    PSP_BASE_SELECT = 0x000001, PSP_BASE_START = 0x000008, PSP_BASE_UP = 0x000010, PSP_BASE_RIGHT = 0x000020,
    PSP_BASE_DOWN = 0x000040, PSP_BASE_LEFT = 0x000080, PSP_BASE_L = 0x000100, PSP_BASE_R = 0x000200,
    PSP_BASE_TRIANGLE = 0x001000, PSP_BASE_CIRCLE = 0x002000, PSP_BASE_CROSS = 0x004000, PSP_BASE_SQUARE = 0x008000
};

typedef struct PspBaseGame
{
    const char* program;  /* a disc image, a package (EBOOT.PBP) or a plain program (PRX, ELF); UTF-8 */
    const char* memory_stick; /* the folder that is the memory stick: saves go to PSP/SAVEDATA in it */
    const char* data;     /* PPSSPP's data files that we ship (compat.ini), or "" */
    int log;              /* 1: PPSSPP's log on standard output */
    int64_t clock;        /* what the console's clock shows at the start, in seconds since 1970 (UTC); 0: the PC's time.
                             Games draw their random numbers from it: a test that compares two runs sets it */
    const void* code;     /* PspLibrary (runtime/psp/psp_cpu.h) from the game's library, or NULL: everything is interpreted */
    int interpret;        /* 1: compiled code isn't used, but the time is looked at in the same places, so that both can be compared */
    const char* key_file; /* the player's PSP key file (keys/psp.key), or NULL / "": saves stay plain. Read again at
                             every encrypted save and load (families/psp/save_keys.h), never kept */
    const char* folder;   /* the name of the program's own folder on the memory stick (PSP/GAME/<folder>/): it is started from there, and what
                             it writes there goes to the stick. NULL / "": it is started where it lies, and can write nothing there */
    int whole_folder;     /* 1: what lies beside the program on the PC is the game's, too, and is in that folder (families/psp/game_folder.h) */
    const char* also;     /* another name by which the program finds the same folder; NULL / "": none */
} PspBaseGame;

/* 1: running. 0: `error` says why not, in words for the player */
int psp_base_start(const PspBaseGame* game, char* error, int error_size);
/* Runs to the next picture change (1/60 s of console time). 0: the game doesn't run any more, see psp_base_end */
int psp_base_frame(void);
/* Whether and how the game has come to its end. `why` (may be NULL): a sentence for the player */
enum { PSP_BASE_PLAYING = 0, PSP_BASE_ENDED = 1 /* by itself, as programs do */, PSP_BASE_STOPPED = 2 /* by an error */ };
int psp_base_end(char* why, int why_size);
/* What the player should know meanwhile (a file couldn't be saved, or was put in its place now): 1 a fact, 2 a warning, 0 nothing more.
 * Also after psp_base_stop */
int psp_base_notice(char* text, int size);
/* What the screen shows: 480 x 272, blue green red x, top first. 0: nothing yet */
int psp_base_picture(uint32_t pixels[480 * 272]);
/* Sound since the last call: pairs of left and right, 44100 a second; how many pairs */
int psp_base_sound(int16_t* pairs, int most);
void psp_base_buttons(uint32_t down, float stick_x, float stick_y);
/* Who ran the game so far */
typedef struct PspBaseCounts
{
    uint64_t compiled_cycles, interpreted_cycles; /* processor cycles of the game's own instructions */
    uint64_t interpreted;                         /* instructions the interpreter ran */
    uint64_t replaced;                            /* calls of functions the base does itself (memcpy and the like) */
    uint64_t system_calls;
    uint32_t modules, modules_compiled;           /* loaded so far, and how many of them have compiled code */
} PspBaseCounts;
void psp_base_counts(PspBaseCounts* counts);
/* Adds the places that weren't compiled to a file ("module address" a line), for the next build. How many there are in it now */
int psp_base_missed(const char* file);
/* console time since the start in microseconds */
uint64_t psp_base_time(void);
void psp_base_stop(void);

#ifdef __cplusplus
}
#endif
#endif
