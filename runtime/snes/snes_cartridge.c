/* SPDX-License-Identifier: GPL-3.0-or-later */
/* snes_cartridge.h */
#include "snes_cartridge.h"

#include <string.h>

/* The header's fields, from its first byte (seen at 00FFC0) */
enum { TITLE = 0x00, MAP = 0x15, KIND = 0x16, RAM = 0x18, REGION = 0x19, VERSION = 0x1B, INVERSE = 0x1C, SUM = 0x1E, RESET = 0x3C };
#define SUBTYPE (-1) /* in front of the title: which of the rare chips */
#define LARGEST 0x800000u

static uint32_t word(const uint8_t* p) { return p[0] | (uint32_t)p[1] << 8; }

/* A cartridge whose size isn't a power of two holds a large chip and a smaller one behind it; the smaller one
 * repeats until its part is as long as the large one. */
static uint32_t wrap(uint32_t at, uint32_t size)
{
    uint32_t base = 0;
    while (size)
    {
        uint32_t large = 1;
        while (large <= size / 2)
            large *= 2;
        if (large == size)
            return base + at % size;
        at %= 2 * large;
        if (at < large)
            return base + at;
        at -= large, base += large, size -= large;
    }
    return 0;
}

static uint16_t sum_of(const uint8_t* rom, uint32_t size)
{
    uint32_t sum = 0, at, whole = 1;
    while (whole < size)
        whole *= 2;
    for (at = 0; at < whole; at++)
        sum += rom[whole == size ? at : wrap(at, size)];
    return (uint16_t)sum;
}

/* How much the 64 bytes at `at` look like the header of a cartridge wired as `map`. Below 1: not at all.
 * The method is that of bsnes (scoreHeader in bsnes/heuristics/super-famicom.cpp, GPL-3.0-or-later) and MAME
 * (snes_validate_infoblock in src/devices/bus/snes/snes_slot.cpp by Fabio Priuli and Cowering, BSD-3-Clause): refuse a start
 * below 8000, judge the program's first instruction, then the checksum pair and the map byte. The instructions that are
 * refused or liked are from bsnes' lists; the points and the look at the title are our own. */
static int judge(const uint8_t* rom, uint32_t size, uint32_t at, SnesMap map)
{
    const uint8_t* h;
    uint32_t reset, mode;
    int points = 0, k, text = 1;
    uint8_t first;
    if (at + 64 > size)
        return 0; /* the file ends before it */
    h = rom + at;
    reset = word(h + RESET), mode = h[MAP] & 0x2F;
    if (reset < 0x8000)
        return 0; /* the program must start in the cartridge */
    first = rom[(at & ~0x7FFFu) | (reset & 0x7FFF)];
    if (first == 0x00 || first == 0xFF || first == 0xDB || first == 0x02)
        return 0; /* BRK, empty memory, STP, COP: nothing starts like that */
    if (first == 0x78 || first == 0x18 || first == 0x4C || first == 0x5C || first == 0xC2 || first == 0xE2)
        points += 4; /* SEI, CLC, jumps, REP, SEP: how nearly all do */
    points += 1;
    if ((word(h + INVERSE) ^ word(h + SUM)) == 0xFFFF)
        points += 6;
    if (mode == (map == SNES_MAP_LOROM ? 0x20u : map == SNES_MAP_HIROM ? 0x21u : 0x25u))
        points += 4;
    else if (map == SNES_MAP_LOROM ? mode == 0x23 || mode == 0x22 : map == SNES_MAP_HIROM && mode == 0x2A)
        points += 3; /* SA-1 and S-DD1; SPC7110 */
    for (k = 0; k < 21; k++)
        text = text && h[TITLE + k] >= 0x20 && h[TITLE + k] < 0x7F;
    return points + 2 * text;
}

static SnesChip chip_of(const uint8_t* h)
{
    static const SnesChip by_number[6] = {SNES_CHIP_DSP, SNES_CHIP_SUPERFX, SNES_CHIP_OBC1, SNES_CHIP_SA1, SNES_CHIP_SDD1, SNES_CHIP_SRTC};
    const uint32_t kind = h[KIND] >> 4;
    if ((h[KIND] & 15) < 3 || h[KIND] == 0xFF)
        return SNES_CHIP_NONE;
    if (kind < 6)
        return by_number[kind];
    if (kind != 15)
        return SNES_CHIP_OTHER;
    switch (h[SUBTYPE])
    {
    case 0x00: return SNES_CHIP_SPC7110;
    case 0x01: return SNES_CHIP_ST010;
    case 0x02: return SNES_CHIP_ST018;
    case 0x10: return SNES_CHIP_CX4;
    default: return SNES_CHIP_OTHER;
    }
}

int snes_cartridge_read(const uint8_t* file, size_t length, SnesCartridge* out)
{
    static const uint32_t place[3] = {0x7FC0, 0xFFC0, 0x40FFC0};
    const uint8_t *rom, *h;
    int best = 0, k;
    memset(out, 0, sizeof *out);
    out->skip = length % 1024 == 512 ? 512 : 0;
    length -= out->skip;
    if (length < 0x8000 || length > LARGEST)
        return 0;
    rom = file + out->skip;
    out->size = (uint32_t)length;
    for (k = 2; k >= 0; k--) /* a file over 4 MB first: its lower half may hold a second header */
    {
        const int points = judge(rom, out->size, place[k], (SnesMap)k);
        if (points > best)
            best = points, out->map = (SnesMap)k;
    }
    if (best < 3)
        return 0;
    h = rom + place[out->map];
    out->chip = chip_of(h);
    out->battery = h[KIND] != 0xFF && ((h[KIND] & 15) == 2 || (h[KIND] & 15) == 5 || (h[KIND] & 15) == 6 || (h[KIND] & 15) == 9);
    out->ram_size = (h[KIND] & 15) == 0 || h[RAM] == 0 || h[RAM] > 9 ? 0 : 1024u << h[RAM];
    out->fast = (h[MAP] & 0xF0) == 0x30;
    out->region = h[REGION];
    out->pal = (h[REGION] >= 2 && h[REGION] <= 12) || h[REGION] == 17;
    out->version = h[VERSION];
    out->reset = (uint16_t)word(h + RESET);
    out->checksum_ok = sum_of(rom, out->size) == word(h + SUM) && (word(h + INVERSE) ^ word(h + SUM)) == 0xFFFF;
    for (k = 0; k < 21 && h[TITLE + k] >= 0x20 && h[TITLE + k] < 0x7F; k++)
        out->title[k] = (char)h[TITLE + k];
    while (k > 0 && out->title[k - 1] == ' ')
        out->title[--k] = 0;
    return 1;
}

int snes_cartridge_known(const SnesCartridge* cart) { return cart->chip == SNES_CHIP_NONE; }

SnesPlace snes_cartridge_place(const SnesCartridge* cart, uint32_t address, uint32_t* offset)
{
    const uint32_t bank = address >> 16 & 0xFF, low = address & 0xFFFF, half = bank & 0x7F;
    *offset = 0;
    if (bank == 0x7E || bank == 0x7F)
        return SNES_PLACE_NONE; /* the console's own RAM */
    if (cart->map == SNES_MAP_LOROM)
    {
        if (low < 0x8000)
        {
            if (half < 0x70 || !cart->ram_size)
                return SNES_PLACE_NONE;
            *offset = ((half - 0x70) << 15 | low) % cart->ram_size;
            return SNES_PLACE_RAM;
        }
        *offset = wrap(half << 15 | (low & 0x7FFF), cart->size);
        return SNES_PLACE_ROM;
    }
    if (half < 0x40 && low < 0x8000)
    {
        if (low < 0x6000 || !cart->ram_size || (cart->map == SNES_MAP_HIROM ? half < 0x20 : bank < 0x80))
            return SNES_PLACE_NONE;
        *offset = ((half & 0x1F) << 13 | (low & 0x1FFF)) % cart->ram_size;
        return SNES_PLACE_RAM;
    }
    *offset = (half & 0x3F) << 16 | low;
    if (cart->map == SNES_MAP_EXHIROM && bank < 0x80) /* the part behind the first 4 MB */
        *offset |= 0x400000;
    *offset = wrap(*offset, cart->size);
    return SNES_PLACE_ROM;
}
