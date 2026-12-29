/* SPDX-License-Identifier: GPL-3.0-or-later */
/* What a Nintendo 64 cartridge file is: the same rules as tools/n64/n64_rom.py, for the hub's row (n64_row.h) and the family.
 * The header's layout is on n64brew.dev ("ROM Header"). */
#ifndef RECOMPARCH_N64_CARD_H
#define RECOMPARCH_N64_CARD_H

#include <stddef.h>
#include <stdint.h>

#define N64_CARD_SMALLEST 0x1004u
#define N64_CARD_LARGEST (64u << 20)

/* Which byte of four the console's first one (always 80) is in the file: 0 as the console reads it (.z64), 1 every two swapped
 * (.v64), 3 every four turned round (.n64); -1: this is no cartridge. The byte of the file for the console's byte n is n ^ order. */
static inline int n64_card_order(const uint8_t* file, size_t size)
{
    int order = -1;
    if (size < N64_CARD_SMALLEST || size > N64_CARD_LARGEST) return -1;
    for (int n = 0; n < 4; n++)
        if (file[n] == 0x80)
        {
            if (order >= 0 || n == 2) return -1;
            order = n;
        }
    if (order < 0) return -1;
    /* the address the program starts at: a word of the console's own memory */
    return (file[8 ^ order] & 0xC0) == 0x80 && !(file[11 ^ order] & 3) ? order : -1;
}
static inline uint8_t n64_card_byte(const uint8_t* file, int order, uint32_t at) { return file[at ^ (uint32_t)order]; }

/* The name inside, printable ASCII only; "" for others (Japanese cartridges have Japanese names) */
static inline void n64_card_title(const uint8_t* file, int order, char out[21])
{
    int length = 0;
    for (uint32_t i = 0; i < 20; i++)
    {
        const uint8_t c = n64_card_byte(file, order, 0x20 + i);
        if (!c) break;
        if (c < 0x20 || c > 0x7E) { length = 0; break; }
        out[length++] = (char)c;
    }
    while (length && out[length - 1] == ' ') length--;
    out[length] = 0;
}

/* Televisions with 50 pictures a second, by the country letter */
static inline int n64_card_pal(const uint8_t* file, int order)
{
    static const char kPal[] = "PDFHISUWLXYZ";
    const char c = (char)n64_card_byte(file, order, 0x3E);
    for (const char* p = kPal; *p; p++)
        if (*p == c) return 1;
    return 0;
}

/* Only homebrew says which save memory it has (libdragon's header, game ID "ED"): 0 none, 1 and 2 EEPROM of 512 and 2048 bytes,
 * 3 32 KB, 4 96 KB, 5 flash of 128 KB, 6 128 KB; -1: not known */
static inline int n64_card_save(const uint8_t* file, int order)
{
    const int kind = n64_card_byte(file, order, 0x3F) >> 4;
    return n64_card_byte(file, order, 0x3C) == 'E' && n64_card_byte(file, order, 0x3D) == 'D' && kind <= 6 ? kind : -1;
}
#endif
