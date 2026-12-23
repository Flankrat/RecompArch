// SPDX-License-Identifier: GPL-3.0-or-later
// dc_bios.h: what the machine offers to our own replacements of the console's system calls. Each of
// them is a unit in runtime/dreamcast/bios/, written from a description of what the call does by
// somebody who hasn't seen any original (none is there yet). Plain C, so a unit can be tested alone.
//
// A disc read never finishes at once: the unit asks disc_ready_at and says "busy" until now() has got
// there. So the order of events depends on the console's clock only, never on how fast the PC reads.
#pragma once
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

struct DcTrack
{
    int number, session;                // 1..99; 1 = the ordinary area, 2 = the high density area (from sector 45000)
    int audio;                          // 1: music, 0: data
    uint32_t start, sectors;            // counted from the start of the disc
};

typedef struct DcBiosHost               // `m` is passed back to every call
{
    void* m;
    uint8_t* (*ram)(void* m, uint32_t addr, uint32_t size);     // main memory, or NULL when any of it lies outside
    int (*disc_tracks)(void* m, struct DcTrack* out, int max);  // how many there are; 0 = no disc
    int (*disc_read)(void* m, uint32_t sector, uint32_t count, uint8_t* out);      // 2048 bytes a sector; 0 = failed
    uint64_t (*now)(void* m);                                   // console time in processor cycles (200 MHz)
    uint32_t (*disc_ready_at)(void* m, uint32_t sector, uint32_t count);           // cycles until such a read is done
    uint8_t* flash;                                             // 128 KB of settings memory, made by us
    void (*leave_game)(void* m, int reason);
} DcBiosHost;

#ifdef __cplusplus
}
#endif
