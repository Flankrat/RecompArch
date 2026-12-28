/* SPDX-License-Identifier: GPL-3.0-or-later */
/* A whole TurboGrafx-16 / PC Engine for HuCards (or a SuperGrafx): MesenCE's picture chips, sound, timer and memory map with
 * RecompArch's HuC6280, compiled or interpreted. One call runs one picture; nothing in it asks what time it is on the PC.
 * Cards need no file from a console. A CD needs the System Card's contents, which are the player's own (install/system_card.h). */
#ifndef RECOMPARCH_PCE_MACHINE_H
#define RECOMPARCH_PCE_MACHINE_H

#include <stddef.h>
#include <stdint.h>
#include "pce_card.h"
#include "huc6280/huc6280_state.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct PceMachine PceMachine;
struct Huc6280Block;

enum
{
    PCE_KEPT_SIZE = 0x800,   /* the backup memory of the CD unit and its relatives; cards use it too */
    PCE_POINTS = 682,        /* a line of pce_machine_points */
    PCE_LINES = 242,
    PCE_SOUND_RATE = 96000
};

/* card: stays the caller's. supergrafx: the console with the second picture chip and more memory. kept: what
 * pce_machine_kept gave when the game was played before, or NULL. NULL: out of memory. */
PceMachine* pce_machine_new(const PceCard* card, int supergrafx, const uint8_t* kept, uint32_t kept_size);
void pce_machine_free(PceMachine* m);

/* A console with the CD unit and a disc in it. The disc is read through these, on the thread that calls pce_machine_frame. */
typedef struct PceDiscTrack
{
    uint32_t first, end; /* its first sector, and the one behind its last; sector 0 stands at 00:02:00 */
    int audio;
} PceDiscTrack;
typedef struct PceDisc
{
    void* user;
    const PceDiscTrack* tracks; /* in order; copied */
    uint32_t count;             /* 1 to 99 */
    int (*data)(void* user, uint32_t sector, uint8_t out[2048]);      /* 0: it can't be read (out is all zeros) */
    int (*music)(void* user, uint32_t sector, int16_t out[1176]);     /* left and right in turn; 0 as above */
} PceDisc;
/* system_card: the program in the slot; stays the caller's. The unit is a Super CD-ROM with 192 KB in the card; arcade: 2 MB more,
 * which the few games made for the Arcade Card look for. The rest as pce_machine_new. */
PceMachine* pce_machine_new_cd(const PceCard* system_card, const PceDisc* disc, int arcade, int supergrafx, const uint8_t* kept, uint32_t kept_size);
/* 1: the disc has the mark of a PC Engine CD game in one of its first data track's sectors; supergrafx (may be NULL): it asks for one */
int pce_disc_is_game(const PceDisc* disc, int* supergrafx);

/* Recompiled code: the table of recompile.py and how many rows it has (one without a function is left out).
 * It has to stay where it is. Returns how many places have code now. */
size_t pce_machine_code(PceMachine* m, const struct Huc6280Block* blocks, size_t count);

enum
{
    PCE_I = 0x001, PCE_II = 0x002, PCE_SELECT = 0x004, PCE_RUN = 0x008, PCE_UP = 0x010, PCE_RIGHT = 0x020, PCE_DOWN = 0x040, PCE_LEFT = 0x080,
    PCE_III = 0x100, PCE_IV = 0x200, PCE_V = 0x400, PCE_VI = 0x800
};
typedef struct PcePads
{
    uint16_t held[5]; /* the buttons, PCE_* above */
    uint8_t connected, six; /* one bit per pad; six: it is one with six buttons */
    uint8_t tap;            /* 1: they hang on a tap; 0: only the first is there, without one */
} PcePads;

/* Runs until the next picture is finished. */
void pce_machine_frame(PceMachine* m, const PcePads* pads);

/* 1: the program wrote to the picture chip while its settings never give the processor a turn, and has waited for about a
 * second. Nothing goes on from here: pce_machine_frame comes back at once, with the last picture and without sound; what the
 * battery keeps stays as it was. */
int pce_machine_stuck(const PceMachine* m);

/* The picture as the chip gives it: PCE_LINES lines of PCE_POINTS 9-bit colours (bit 9: without colour), then one line that
 * holds each line's width of a point in clocks: 4, 3 or 2. */
const uint16_t* pce_machine_points(const PceMachine* m);
/* The same to look at: 0xFFRRGGBB in `out` (at most PCE_MAX_WIDTH x PCE_LINES). edges: with the border televisions hid. */
#define PCE_MAX_WIDTH 1168
typedef struct PcePicture
{
    uint32_t width, height;
    float aspect;
} PcePicture;
PcePicture pce_machine_picture(const PceMachine* m, int edges, uint32_t* out);
/* The sound made since the picture before, left and right in turn, PCE_SOUND_RATE pairs a second. */
const int16_t* pce_machine_sound(const PceMachine* m, uint32_t* pairs);
double pce_machine_rate(const PceMachine* m); /* pictures a second; a program can change it a little */

/* The PCE_KEPT_SIZE bytes the battery keeps, as they are now. Valid until the machine goes. */
const uint8_t* pce_machine_kept(const PceMachine* m);

/* How much of the time ran compiled, and the places without compiled code that were reached: "place address" lines for
 * recompile.py --missed. The list's leading whole lines that fit are written to `text` (at most `size` bytes with the
 * ending 0, always written when size > 0; text may be NULL with size 0); returns its full length. */
typedef struct PceMachineTime /* in the processor's cycles */
{
    uint64_t all, compiled, in_ram;  /* in_ram: interpreted, because the code lies in RAM */
    uint64_t entries, own_bank;      /* times compiled code was entered; and switched away the bank it ran in */
} PceMachineTime;
void pce_machine_time(const PceMachine* m, PceMachineTime* time);
size_t pce_machine_missed(const PceMachine* m, char* text, size_t size);

/* For tests: every access of the processor (what: 0 a read, 1 a write, 2 a write to the picture chip by ST0 to ST2), and the
 * console's own memory. */
typedef void (*PceWatch)(void* user, uint64_t clock, uint16_t addr, uint8_t value, int what);
void pce_machine_watch(PceMachine* m, PceWatch watch, void* user);
const uint8_t* pce_machine_memory(PceMachine* m, uint32_t* size);
const Huc6280* pce_machine_processor(const PceMachine* m);

#ifdef __cplusplus
}
#endif
#endif
