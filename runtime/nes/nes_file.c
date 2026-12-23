/* SPDX-License-Identifier: GPL-3.0-or-later */
/* nes_file.c: see nes_file.h */
#include "nes_file.h"

#include <string.h>

#define LARGEST (64u << 20)

/* A size in the header; NES 2.0 can also give it as a power of two times 1, 3, 5 or 7. More than
 * LARGEST stands for every impossible one. */
static uint64_t size_of(uint32_t low, uint32_t high, uint32_t unit)
{
    if (high == 15)
        return (low >> 2) > 32 ? (uint64_t)LARGEST + 1 : ((uint64_t)1 << (low >> 2)) * ((low & 3) * 2 + 1);
    return (uint64_t)(high << 8 | low) * unit;
}

static uint32_t ram_of(uint32_t shift) { return shift ? 64u << shift : 0; }

NesFileResult nes_file_read(const uint8_t* data, size_t size, NesFile* file)
{
    const uint8_t* const h = data;
    uint64_t prg_size, chr_size, end;
    uint32_t version, upper, is_new, battery, console, has_misc, old_ram;
    size_t rest;
    memset(file, 0, sizeof *file);
    if (size >= 4 && (!memcmp(h, "FDS\x1a", 4) || !memcmp(h, "UNIF", 4) || !memcmp(h, "NESM", 4)))
        return NES_FILE_OTHER_FORMAT;
    if (size < 16 || memcmp(h, "NES\x1a", 4) != 0)
        return NES_FILE_NOT_NES;
    if ((h[7] & 0x0C) == 8)
        version = 2;
    else /* old tools wrote their name over bytes 7 to 15 */
        version = (h[7] & 0x0C) == 0 && !(h[12] | h[13] | h[14] | h[15]);
    upper = version ? h[7] : 0;
    is_new = version == 2;
    prg_size = size_of(h[4], is_new ? h[9] & 15u : 0, 0x4000);
    chr_size = size_of(h[5], is_new ? h[9] >> 4 : 0, 0x2000);
    if (prg_size == 0)
        return NES_FILE_NO_PROGRAM;
    if (prg_size > LARGEST || chr_size > LARGEST || prg_size + chr_size > LARGEST)
        return NES_FILE_TOO_LARGE;
    end = 16 + ((h[6] & 4) ? 512u : 0u) + prg_size + chr_size;
    if (size < end)
        return NES_FILE_CUT_OFF;
    rest = size - (size_t)end;
    battery = (h[6] >> 1) & 1;
    console = upper & 3;
    has_misc = console == NES_CONSOLE_PLAYCHOICE || (is_new && (h[14] & 3));
    if ((rest >= 0x2000 && !has_misc) || rest > UINT32_MAX)
        return NES_FILE_TOO_LONG;
    {
        const uint8_t* const prg = data + (size_t)(end - prg_size - chr_size);
        if (prg_size == 1 || !memcmp(prg, prg + 1, (size_t)prg_size - 1))
            return NES_FILE_EMPTY;
        file->prg = prg;
    }
    file->version = version;
    file->mapper = h[6] >> 4 | (upper & 0xF0) | (is_new ? (h[8] & 15u) << 8 : 0);
    file->submapper = is_new ? h[8] >> 4 : 0;
    file->trainer_size = (h[6] & 4) ? 512 : 0;
    file->trainer = file->trainer_size ? data + 16 : NULL;
    file->prg_size = (uint32_t)prg_size;
    file->chr_size = (uint32_t)chr_size;
    file->chr = chr_size ? file->prg + prg_size : NULL;
    file->misc_size = has_misc ? (uint32_t)rest : 0;
    file->extra_size = has_misc ? 0 : (uint32_t)rest;
    old_ram = version == 1 && h[8] ? h[8] * 0x2000u : 0x2000u; /* not said: 8 KB, as everyone assumes */
    file->prg_ram = is_new ? ram_of(h[10] & 15) : battery ? 0 : old_ram;
    file->prg_save_ram = is_new ? ram_of(h[10] >> 4) : battery ? old_ram : 0;
    file->chr_ram = is_new ? ram_of(h[11] & 15) : chr_size ? 0 : 0x2000;
    file->chr_save_ram = is_new ? ram_of(h[11] >> 4) : 0;
    file->mirroring = (h[6] & 8) ? NES_MIRROR_FOUR_SCREENS : (h[6] & 1u);
    file->battery = battery;
    file->console = is_new && console == 3 ? h[13] & 15u : console;
    file->timing = is_new ? h[12] & 3u : version ? h[9] & 1u : 0;
    file->expansion = is_new ? h[15] & 0x3Fu : 0;
    return NES_FILE_OK;
}

const char* nes_file_message(NesFileResult result)
{
    switch (result)
    {
    case NES_FILE_OK: return "";
    case NES_FILE_NOT_NES: return "This isn't a .nes file.";
    case NES_FILE_OTHER_FORMAT: return "This is a disk image, a music file or a UNIF file. Only .nes files are supported.";
    case NES_FILE_CUT_OFF: return "This .nes file is cut off: it is shorter than its header says.";
    case NES_FILE_NO_PROGRAM: return "This .nes file is damaged: its header names no program.";
    case NES_FILE_TOO_LARGE: return "This .nes file is damaged: its header names an impossible size.";
    case NES_FILE_TOO_LONG: return "This .nes file is damaged: it holds more than its header says.";
    case NES_FILE_EMPTY: return "This .nes file is damaged: its program is empty.";
    }
    return "This .nes file can't be read.";
}
