/* SPDX-License-Identifier: GPL-3.0-or-later */
/* What a SNES game file is, and where its bytes appear in the console's memory. Plain C, no files opened
 * here: the caller gives the contents. tools/snes/cartridge.py answers the same for the recompiler;
 * recomparch_snes_test compares the two.
 *
 * A cartridge describes itself in 64 bytes that the console sees at 00FFC0. Where they lie in the file depends on
 * how the cartridge is wired, which is what they are needed for; so every possible place is judged by
 * how much it looks like a header, and the best one is taken. Many homebrew games leave fields empty. */
#ifndef RECOMPARCH_SNES_CARTRIDGE_H
#define RECOMPARCH_SNES_CARTRIDGE_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum SnesMap
{
    SNES_MAP_LOROM,  /* 32 KB of the file per bank, in its upper half   */
    SNES_MAP_HIROM,  /* 64 KB per bank                                  */
    SNES_MAP_EXHIROM /* the same for files over 4 MB                    */
} SnesMap;

typedef enum SnesChip /* what else is on the board */
{
    SNES_CHIP_NONE, SNES_CHIP_DSP, SNES_CHIP_SUPERFX, SNES_CHIP_OBC1, SNES_CHIP_SA1, SNES_CHIP_SDD1, SNES_CHIP_SRTC,
    SNES_CHIP_SPC7110, SNES_CHIP_ST010, SNES_CHIP_ST018, SNES_CHIP_CX4, SNES_CHIP_OTHER
} SnesChip;

typedef struct SnesCartridge
{
    SnesMap map;
    SnesChip chip;
    uint32_t skip;     /* bytes in front of the program that a copier added (0 or 512): not part of `size` */
    uint32_t size;     /* of the program                                                        */
    uint32_t ram_size; /* 0: none                                                               */
    uint8_t battery;   /* 1: the RAM is a save                                                  */
    uint8_t clock;     /* 1: the chip has a clock beside it                                     */
    uint8_t fast;      /* 1: made for the faster memory                                         */
    uint8_t pal;       /* 1: for 50 Hz consoles                                                 */
    uint8_t region, version;
    uint8_t checksum_ok;
    uint16_t reset;    /* where the program starts, in bank 0                                   */
    char title[22];    /* printable ASCII only, "" if there is none                             */
} SnesCartridge;

/* Reads a game file. 0: it isn't one that this can tell (nothing in it looks like a SNES program's start). */
int snes_cartridge_read(const uint8_t* file, size_t length, SnesCartridge* out);

/* 1: the machine has this chip: a Super FX (1 or 2), an SA-1, an S-DD1, an SPC7110, an OBC1, or none. The others (DSP-1 to 4, Cx4, ST010,
 * ST011, ST018) run a program of their own, which lies inside the chip and not in the game's file; the S-RTC isn't written yet. */
int snes_chip_known(SnesChip chip);

/* 1: the machine can run this very cartridge: a chip it has, wired and sized as the games with that chip are */
int snes_cartridge_known(const SnesCartridge* cart);

typedef enum SnesPlace { SNES_PLACE_NONE, SNES_PLACE_ROM, SNES_PLACE_RAM } SnesPlace;
/* What the cartridge answers at a 24-bit address: the program (*offset into it, without `skip`), its RAM (*offset into
 * that), or nothing: the console's own memory and registers, or no answer at all. */
SnesPlace snes_cartridge_place(const SnesCartridge* cart, uint32_t address, uint32_t* offset);

#ifdef __cplusplus
}
#endif
#endif
