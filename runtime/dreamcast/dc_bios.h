// SPDX-License-Identifier: GPL-3.0-or-later
// dc_bios.h: the agreement between the machine and our own replacements of the console's system calls.
// Each of them is a unit in runtime/dreamcast/bios/, written from a description of what the call does by
// somebody who hasn't seen any original (none is there yet). Plain C, so a unit can be tested alone
// with a host made by the test. A unit has no globals, opens no files and asks the PC for no time.
//
// HOW A CALL RUNS. The program jumps to an address it has read from a call entry. The machine recognises
// the address (DcBiosHost::call_address), fills a DcBiosRegs, sets `pc` to `pr` (back to the caller) and
// calls the unit's function. The unit changes what the call changes, and the program goes on at `pc`.
//
// TIME. A disc read never finishes at once: the unit asks disc_ready_at and says "busy" until now() has
// got there. So the order of events depends on the console's clock only, never on how fast the PC reads.
#pragma once
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

// ---- the processor, as far as a unit gets to see it
typedef struct DcBiosRegs
{
    uint32_t r[16];                     // of the register bank in force
    uint32_t pr, pc;
    // Only looked at when a program is started; in a call they are there to be read, changes are ignored
    uint32_t sr, vbr, fpscr;
} DcBiosRegs;

// ---- the disc. All sector numbers here count from 0 at the start of the disc's first track.
enum { DC_DISC_NONE = 0, DC_DISC_SOUND = 1, DC_DISC_CD = 2, DC_DISC_CD_XA = 3, DC_DISC_GDROM = 4 };     // what is in the drive
struct DcTrack
{
    int number, session;                // 1..99; the session counts from 1 on a CD too. For a GD-ROM's parts use `area`
    int audio;                          // 1: music, 0: data
    uint32_t start, sectors;            // counted from the start of the disc
    int area;                           // 1: the high density area of a GD-ROM (from sector 45000); 0: everything else
};
enum { DC_SOUND_NONE = 0, DC_SOUND_PLAYING = 1, DC_SOUND_PAUSED = 2, DC_SOUND_ENDED = 3 };
#define DC_REPEAT_FOR_EVER (-1)

// ---- the settings memory's five parts, whichever places the machine gave them
typedef struct DcSettingsPart { uint32_t offset, size; } DcSettingsPart;

// ---- the addresses that stand for calls, in the order of call_address
enum { DC_CALL_INFO = 0, DC_CALL_FONT = 1, DC_CALL_SETTINGS = 2, DC_CALL_DISC = 3, DC_CALL_LEAVE = 4, DC_CALL_COUNT = 5 };

// ---- why the program gives up the console
enum { DC_LEAVE_ENDED = 0, DC_LEAVE_MENU = 1, DC_LEAVE_RESTART = 2, DC_LEAVE_MUSIC_MENU = 3, DC_LEAVE_OTHER = 4, DC_LEAVE_CRASHED = 5 };

typedef struct DcBiosHost               // what the machine offers; `m` is passed back to every call
{
    void* m;
    uint8_t* (*ram)(void* m, uint32_t addr, uint32_t size);     // main memory, or NULL when any of it lies outside
    uint64_t (*now)(void* m);                                   // console time in processor cycles (200 MHz)
    void (*log)(void* m, const char* line);                     // one line for the log; a unit tells each thing once

    // Starting. The machine's memory is all zero before a start, but for a few words of its own at
    // call_address and at vector_base; a unit leaves those alone.
    uint32_t call_address[DC_CALL_COUNT];                       // what a unit puts into the call entries
    uint32_t end_address;                                       // PR at the start: arriving here means the program has ended
    uint32_t vector_base;                                       // VBR at the start: handlers of the machine's own that end a crashed program
    void (*restore_entries)(void* m);                           // the call entries as they were at the start

    // The disc
    int (*disc_kind)(void* m);                                  // DC_DISC_...
    int (*disc_tracks)(void* m, struct DcTrack* out, int max);  // how many there are; 0 = no disc
    int (*disc_read)(void* m, uint32_t sector, uint32_t count, uint8_t* out);      // 2048 bytes a sector; 0 = failed
    int (*disc_has_whole)(void* m);                             // 1: disc_read_whole can answer for this disc
    int (*disc_read_whole)(void* m, uint32_t sector, uint32_t count, uint8_t* out);     // 2352 bytes a sector, music too; 0 = failed
    uint32_t (*disc_ready_at)(void* m, uint32_t sector, uint32_t count);           // cycles from now until such a read is done
    void (*disc_dma_done)(void* m);                             // raises the interrupt "the disc's DMA transfer is done"
    void (*disc_dma_seen)(void* m);                             // clears that interrupt's state, nothing else; may be NULL

    // Music on the disc. The machine plays and keeps the time; a unit only passes on what the program wants
    void (*sound_play)(void* m, uint32_t first, uint32_t end, int repeats);        // first <= sector < end; repeats 0: once
    void (*sound_pause)(void* m);
    void (*sound_resume)(void* m);
    void (*sound_stop)(void* m);
    int (*sound_state)(void* m, uint32_t* sector);              // DC_SOUND_...; the sector being played (sector may be NULL)

    // Runs a function of the program: after this call has returned to the program, before its next instruction.
    // The function gets `r4`; afterwards every register is as if it had never run. Several run in the order asked for.
    void (*call_program)(void* m, uint32_t address, uint32_t r4);

    // The settings memory, made by us
    uint8_t* flash;                                             // 128 KB
    DcSettingsPart settings_part[5];                            // they fill it without gaps or overlap
    void (*settings_changed)(void* m);                          // after a write or a clear: the machine keeps it for the next time
    uint8_t system_info[24];                                    // what the first system information call hands out
    uint32_t system_number_at;                                  // where in it the console's number lies: 8 bytes, at a multiple of 8

    uint32_t font_address;                                      // where the program sees the font; always readable
    void (*leave_game)(void* m, int reason);                    // DC_LEAVE_...; the program doesn't run on after this
} DcBiosHost;

// ==== The units. The machine calls these; everything else in a unit is its writer's.

// DCB1, start-up state (bios/start.cpp)
typedef struct DcBiosProgram { const uint8_t* bytes; uint32_t size; } DcBiosProgram;    // a plain program, whole in memory
enum { DC_START_OK = 0, DC_START_NO_DISC = 1, DC_START_NO_DATA_TRACK = 2, DC_START_READ_FAILED = 3, DC_START_NOT_A_FILE_SYSTEM = 4,
       DC_START_NO_SUCH_FILE = 5, DC_START_EMPTY = 6, DC_START_TOO_LARGE = 7, DC_START_DAMAGED = 8, DC_START_ORDINARY_CD = 9 };
// Puts a program and the call entries into memory and fills in *regs. `program` NULL: the one on the disc.
// Anything but DC_START_OK: the program doesn't run, and *regs means nothing.
int DcBiosStart_Run(const DcBiosHost* host, const DcBiosProgram* program, DcBiosRegs* regs);
void DcBiosStart_Entries(const DcBiosHost* host);               // only the call entries (what restore_entries does)

// DCB2, the disc calls and the miscellaneous group (bios/disc.cpp): entry DC_CALL_DISC
typedef struct DcBiosDisc DcBiosDisc;
DcBiosDisc* DcBiosDisc_New(void);                               // one for each machine and start
void DcBiosDisc_Free(DcBiosDisc* unit);
void DcBiosDisc_Call(DcBiosDisc* unit, const DcBiosHost* host, DcBiosRegs* regs);

// DCB3, system information, font, settings memory, leaving (bios/system.cpp)
typedef struct DcBiosSystem DcBiosSystem;
DcBiosSystem* DcBiosSystem_New(void);
void DcBiosSystem_Free(DcBiosSystem* unit);
void DcBiosSystem_Call(DcBiosSystem* unit, const DcBiosHost* host, int call, DcBiosRegs* regs);     // call: DC_CALL_INFO, _FONT, _SETTINGS or _LEAVE

#ifdef __cplusplus
}
#endif
