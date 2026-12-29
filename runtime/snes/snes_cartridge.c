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

/* The next power of two: how far the console sees a program of that size before it begins again */
static uint32_t whole_of(uint32_t size)
{
    uint32_t whole = 1;
    while (whole < size)
        whole *= 2;
    return whole;
}

static uint16_t sum_of(const uint8_t* rom, uint32_t size)
{
    uint32_t sum = 0, at;
    const uint32_t whole = whole_of(size);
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
    if (h[KIND] == 0x17 || h[KIND] == 0x18)
        return SNES_CHIP_OTHER; /* MesenCE's "FX3", a newer Super FX for homebrew with its own wiring: not yet */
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
    /* (kind ..A, as MesenCE's BaseCartridge counts it, is a battery too: the Super FX 2's ROM+RAM+battery is 1A) */
    out->battery = h[KIND] != 0xFF && ((h[KIND] & 15) == 2 || (h[KIND] & 15) == 5 || (h[KIND] & 15) == 6 || (h[KIND] & 15) == 9 || (h[KIND] & 15) == 10);
    out->ram_size = (h[KIND] & 15) == 0 || h[RAM] == 0 || h[RAM] > 9 ? 0 : 1024u << h[RAM];
    if (out->chip == SNES_CHIP_SUPERFX) /* the Super FX's own RAM, which is also the save: as MesenCE, the size at 00FFBD, else 64 KB */
        out->ram_size = h[-3] >= 1 && h[-3] <= 7 ? 1024u << h[-3] : 0x10000;
    out->clock = out->chip == SNES_CHIP_SPC7110 && (h[KIND] & 15) == 9;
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

int snes_chip_known(SnesChip chip)
{
    return chip == SNES_CHIP_NONE || chip == SNES_CHIP_SUPERFX || chip == SNES_CHIP_SA1 || chip == SNES_CHIP_SDD1 || chip == SNES_CHIP_SPC7110 ||
           chip == SNES_CHIP_OBC1;
}

int snes_cartridge_known(const SnesCartridge* cart)
{
    /* Super FX: LoROM-wired, at least one 4 KB page of its RAM (MesenCE's handlers need it), and a program whose length is a
     * power of two of at least 4 KB. MesenCE pads other lengths up to the next power of two (BaseCartridge's LoadRom) and its
     * Gsu maps the padded program; snes_cartridge_place() maps what is there, so such files are refused rather than wired
     * differently. (Every Super FX game is 512 KB, 1 MB or 2 MB.) */
    /* SA-1: LoROM-wired (its header's map byte is 23), at least one 4 KB page of BW-RAM (MesenCE's Sa1 maps it in 4 KB pages
     * and its handlers need one), and a program of at least 32 KB in one chip or two: a power of two, or the sum of two
     * (1.5 MB and 3 MB games exist). In the second case the smaller chip repeats, see wrap(). A length of three or more
     * chips is refused, as nobody has said how such a cartridge would be wired. */
    /* S-DD1 and SPC7110: the same about the program's length (Star Ocean has 6 MB, Far East of Eden Zero 5), RAM none or whole
     * 4 KB pages. The SPC7110 is HiROM-wired, and behind the first 1 MB of its program lies what it unpacks. OBC1: it keeps its
     * table in the last KB of 8 KB of RAM. */
    const uint32_t rest = cart->size & (cart->size - 1); /* without the smaller chip */
    const int two_chips = (cart->size & 0x7FFF) == 0 && (rest & (rest - 1)) == 0, whole_ram = !cart->ram_size || cart->ram_size >= 0x1000;
    return cart->chip == SNES_CHIP_NONE ||
           (cart->chip == SNES_CHIP_SUPERFX && cart->map == SNES_MAP_LOROM && cart->ram_size >= 0x1000 && cart->size >= 0x1000 &&
            (cart->size & (cart->size - 1)) == 0) ||
           (cart->chip == SNES_CHIP_SA1 && cart->map == SNES_MAP_LOROM && cart->ram_size >= 0x1000 && cart->size >= 0x8000 &&
            two_chips) ||
           (cart->chip == SNES_CHIP_SDD1 && cart->map == SNES_MAP_LOROM && cart->size >= 0x8000 && two_chips && whole_ram) ||
           (cart->chip == SNES_CHIP_SPC7110 && cart->map == SNES_MAP_HIROM && cart->size > 0x100000 && two_chips && whole_ram) ||
           (cart->chip == SNES_CHIP_OBC1 && cart->map == SNES_MAP_LOROM && cart->ram_size >= 0x2000);
}

/* The program's byte at `low` of its 4 KB page `page`. The pages are counted round, as MesenCE's MemoryMappings::RegisterHandler does; a
 * program of two chips ends where the smaller one, repeated, is as long as the large one. */
static SnesPlace program_page(const SnesCartridge* cart, uint32_t page, uint32_t low, uint32_t* offset)
{
    const uint32_t pages = whole_of(cart->size) >> 12;
    if (!pages)
        return SNES_PLACE_NONE;
    *offset = wrap((page % pages) << 12 | (low & 0xFFF), cart->size);
    return SNES_PLACE_ROM;
}

/* The S-DD1's wiring after a reset, as MesenCE's Sdd1 maps it (Core/SNES/Coprocessors/SDD1/Sdd1.cpp, Sdd1Mmc.cpp, b21adf2): the program
 * LoROM-wise in 00-3F and 80-BF, its RAM at 6000-7FFF there and in 70-73, the chip's registers at 4800-4807, and in C0-FF four parts of
 * 1 MB, whole, which registers 4804-4807 choose (after a reset 0, 1, 2, 3). Nothing at 40-6F and 74-7D. */
static SnesPlace sdd1_place(const SnesCartridge* cart, uint32_t bank, uint32_t low, uint32_t* offset)
{
    const int lower = bank < 0x40 || (bank >= 0x80 && bank < 0xC0);
    if (cart->ram_size && ((lower && low >= 0x6000 && low < 0x8000) || (bank >= 0x70 && bank < 0x74)))
        return *offset = (lower ? (bank & 0x3F) * 0x2000 + low - 0x6000 : (bank - 0x70) << 16 | low) % cart->ram_size, SNES_PLACE_RAM;
    if (lower && low >= 0x8000)
        return program_page(cart, (bank & 0x3F) << 3 | (low - 0x8000) >> 12, low, offset);
    return bank >= 0xC0 ? program_page(cart, (bank - 0xC0) << 4 | low >> 12, low, offset) : SNES_PLACE_NONE;
}

/* The SPC7110's wiring after a reset, as MesenCE's Spc7110 maps it (Core/SNES/Coprocessors/SPC7110/Spc7110.cpp, b21adf2): the program
 * HiROM-wise at 8000-FFFF of 00-3F and 80-BF, its RAM at 6000-7FFF there, its first 1 MB whole in C0-CF, and in D0-DF, E0-EF and F0-FF a
 * 1 MB part each of what lies behind (registers 4831-4833, after a reset 0, 1, 2). Programs of 6 MB and more, which are games made longer
 * by their translators, have the part from 6 MB on in 40-4F as well. The chip's registers are at 4800-4842 and all over 50 and 58. */
static SnesPlace spc7110_place(const SnesCartridge* cart, uint32_t bank, uint32_t low, uint32_t* offset)
{
    const int lower = bank < 0x40 || (bank >= 0x80 && bank < 0xC0), longer = cart->size >= 0x600000;
    const uint32_t first = longer ? 0x200000 : 0x100000, data = cart->size > first ? (cart->size - first) >> 12 : 0;
    if (lower && low < 0x8000)
    {
        if (low < 0x6000 || !cart->ram_size)
            return SNES_PLACE_NONE;
        *offset = ((bank & 0x3F) * 0x2000 + low - 0x6000) % cart->ram_size;
        return SNES_PLACE_RAM;
    }
    if (lower || (bank >= 0xC0 && bank < 0xD0))
        return program_page(cart, (bank & 0x3F) << 4 | low >> 12, low, offset);
    if (longer && bank >= 0x40 && bank < 0x50)
        return program_page(cart, 0x600 + ((bank - 0x40) << 4 | low >> 12), low, offset);
    if (bank < 0xD0 || !data)
        return SNES_PLACE_NONE;
    return program_page(cart, 0x100 + (((bank >> 4) - 0xD) * 0x100) % data + ((bank & 15) << 4 | low >> 12), low, offset);
}

/* The SA-1's wiring as the main processor sees it after a reset, as MesenCE's Sa1 maps it (Core/SNES/Coprocessors/SA1/Sa1.cpp,
 * b21adf2: the constructor, UpdatePrgRomMappings, UpdateSaveRamMappings) over BaseCartridge's LoROM wiring:
 * - 00-3F and 80-BF below 8000: the console's own, the SA-1's registers at 2200-23FF and its I-RAM at 3000-37FF (nothing
 *   here: I-RAM isn't the cartridge's RAM in this sense), BW-RAM's first 8 KB at 6000-7FFF (register 2224 moves that window);
 * - 40-4F: the whole BW-RAM, repeated;
 * - the program in four 1 MB parts (the Super MMC's registers 2220-2223, after a reset 0, 1, 2, 3): 00-1F, 20-3F, 80-9F and
 *   A0-BF LoROM-wise at 8000-FFFF, and C0-CF, D0-DF, E0-EF, F0-FF whole;
 * - 50-7D at 8000-FFFF: BaseCartridge's plain LoROM wiring, which the SA-1 leaves there.
 * A game that switches the parts sees something else: snes_machine.cpp then runs no compiled code of the main processor
 * (BaseCartridge::Banked). Pages of 4 KB wrap at the program's end, as MesenCE's MemoryMappings::RegisterHandler counts them;
 * a program of two chips ends where the smaller one, repeated, is as long as the large one (wrap()). */
static SnesPlace sa1_place(const SnesCartridge* cart, uint32_t bank, uint32_t low, uint32_t* offset)
{
    const uint32_t pages = whole_of(cart->size) >> 12; /* known(): at least 32 KB */
    const int lower = bank < 0x40 || (bank >= 0x80 && bank < 0xC0);
    uint32_t page;
    if (lower && low < 0x8000)
    {
        if (low < 0x6000 || !cart->ram_size)
            return SNES_PLACE_NONE;
        *offset = (low - 0x6000) % cart->ram_size;
        return SNES_PLACE_RAM;
    }
    if (bank >= 0x40 && bank < 0x50 && cart->ram_size)
        return *offset = ((bank - 0x40) << 16 | low) % cart->ram_size, SNES_PLACE_RAM;
    if (lower)
        page = (bank & 0x80 ? 0x200 : 0) + ((bank & 0x3F) << 3) + ((low - 0x8000) >> 12);
    else if (bank >= 0xC0)
        page = ((bank - 0xC0) << 4) + (low >> 12);
    else if (low >= 0x8000 && bank < 0x7E)
        page = (bank << 3) + ((low - 0x8000) >> 12);
    else
        return SNES_PLACE_NONE;
    if (!pages)
        return SNES_PLACE_NONE;
    *offset = wrap((page % pages) << 12 | (low & 0xFFF), cart->size);
    return SNES_PLACE_ROM;
}

/* The Super FX's wiring as the main processor sees it, as MesenCE's Gsu constructor maps it (Core/SNES/Coprocessors/GSU/
 * Gsu.cpp, b21adf2): the program LoROM-wise in 00-3F:8000-FFFF and whole in 40-5F; the chip's RAM in 70-71 and at 6000-7FFF
 * of 00-3E and 80-BE (MesenCE leaves banks 3F and BF out there); the chip's registers at 3000-3FFF (nothing here). Up to 1 MB
 * (Super FX 1) 80-BF and C0-DF repeat the program and F0-F1 the RAM; above (Super FX 2) 80-BF begins at 2 MB and C0-FF at
 * 4 MB, and only where the program is that long, so a 2 MB one has nothing at 80-FF. Pages of 4 KB are counted on from an
 * area's first one and wrap at the end, as MesenCE's MemoryMappings::RegisterHandler counts them. */
static SnesPlace superfx_place(const SnesCartridge* cart, uint32_t bank, uint32_t low, uint32_t* offset)
{
    const uint32_t pages = (cart->size + 0xFFF) >> 12, small = pages <= 0x100;
    const int lower = bank < 0x40 || (bank >= 0x80 && bank < 0xC0); /* the banks with registers and RAM below 8000 */
    uint32_t first, page;
    if (lower && low >= 0x3000 && low < 0x4000)
        return SNES_PLACE_NONE;
    if (lower && (bank & 0x3F) != 0x3F && low >= 0x6000 && low < 0x8000)
        return cart->ram_size ? (*offset = (low - 0x6000) % cart->ram_size, SNES_PLACE_RAM) : SNES_PLACE_NONE;
    if (bank == 0x70 || bank == 0x71 || (small && (bank == 0xF0 || bank == 0xF1))) /* (read() never gives a Super FX no RAM) */
        return cart->ram_size ? (*offset = ((bank & 1) << 16 | low) % cart->ram_size, SNES_PLACE_RAM) : SNES_PLACE_NONE;
    if (bank < 0x40 && low >= 0x8000)
        first = 0, page = bank << 3 | (low - 0x8000) >> 12;
    else if (bank >= 0x40 && bank < 0x60)
        first = 0, page = (bank - 0x40) << 4 | low >> 12;
    else if (bank >= 0x80 && bank < 0xC0 && low >= 0x8000 && (small || pages > 0x200))
        first = small ? 0 : 0x200 % pages, page = (bank - 0x80) << 3 | (low - 0x8000) >> 12;
    else if (bank >= 0xC0 && (small ? bank < 0xE0 : pages > 0x400))
        first = small ? 0 : 0x400 % pages, page = (bank - 0xC0) << 4 | low >> 12;
    else
        return SNES_PLACE_NONE;
    *offset = (((first + page) % pages) << 12 | (low & 0xFFF)) % cart->size; /* (the last page may be short in a file known() refuses) */
    return SNES_PLACE_ROM;
}

SnesPlace snes_cartridge_place(const SnesCartridge* cart, uint32_t address, uint32_t* offset)
{
    const uint32_t bank = address >> 16 & 0xFF, low = address & 0xFFFF, half = bank & 0x7F;
    *offset = 0;
    if (bank == 0x7E || bank == 0x7F)
        return SNES_PLACE_NONE; /* the console's own RAM */
    if (cart->chip == SNES_CHIP_SUPERFX)
        return superfx_place(cart, bank, low, offset);
    if (cart->chip == SNES_CHIP_SA1)
        return sa1_place(cart, bank, low, offset);
    if (cart->chip == SNES_CHIP_SDD1)
        return sdd1_place(cart, bank, low, offset);
    if (cart->chip == SNES_CHIP_SPC7110)
        return spc7110_place(cart, bank, low, offset);
    if (cart->chip == SNES_CHIP_OBC1 && half < 0x40 && low >= 0x6000 && low < 0x8000 && cart->ram_size)
        return *offset = (low - 0x6000) % cart->ram_size, SNES_PLACE_RAM; /* (7FF0-7FF7 lead to other places of it: data all the same) */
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
