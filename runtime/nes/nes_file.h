/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Reads .nes files (iNES and NES 2.0) and refuses damaged ones. tools/nes/nes_file.py is the
 * recompiler's copy of the same rules and says where they come from; recomparch_nes_test checks that
 * both say the same of the same files.
 *
 * Nothing is copied: the pointers in NesFile point into `data`. */
#ifndef RECOMPARCH_NES_FILE_H
#define RECOMPARCH_NES_FILE_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum NesFileResult
{
    NES_FILE_OK,
    NES_FILE_NOT_NES,
    NES_FILE_OTHER_FORMAT, /* .fds, .nsf, .unf */
    NES_FILE_CUT_OFF,
    NES_FILE_NO_PROGRAM,
    NES_FILE_TOO_LARGE,    /* a size no cartridge has */
    NES_FILE_TOO_LONG,     /* a bank or more behind what the header names */
    NES_FILE_EMPTY         /* the program is one byte again and again */
} NesFileResult;

enum { NES_MIRROR_HORIZONTAL, NES_MIRROR_VERTICAL, NES_MIRROR_FOUR_SCREENS };
enum { NES_CONSOLE_NES, NES_CONSOLE_VS, NES_CONSOLE_PLAYCHOICE };      /* others: the wiki's list */
enum { NES_TIMING_NTSC, NES_TIMING_PAL, NES_TIMING_BOTH, NES_TIMING_DENDY };

typedef struct NesFile
{
    uint32_t version;            /* 2: NES 2.0; 1: iNES; 0: iNES from before the header's second half meant anything */
    uint32_t mapper, submapper;  /* the cartridge's board */
    const uint8_t *trainer, *prg, *chr;
    uint32_t trainer_size, prg_size, chr_size;
    uint32_t misc_size;          /* other chips' contents behind them */
    uint32_t extra_size;         /* bytes that belong to nothing */
    uint32_t prg_ram, prg_save_ram, chr_ram, chr_save_ram; /* bytes; "save" keeps its contents when switched off */
    uint32_t mirroring, battery, console, timing, expansion;
} NesFile;

NesFileResult nes_file_read(const uint8_t* data, size_t size, NesFile* file); /* not OK: *file is all 0 */
const char* nes_file_message(NesFileResult result);                           /* what to tell the player */

#ifdef __cplusplus
}
#endif
#endif
