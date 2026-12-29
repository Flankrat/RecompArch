/* SPDX-License-Identifier: GPL-3.0-or-later */
/* A Master System (.sms), Game Gear (.gg) or SG-1000 (.sg) game file: what is in it and how its cartridge shows it to the processor.
 * Plain C with the C library only; the installer, the console and the tests use the same (tools/sms/cart.py says the same to the
 * recompiler).
 *
 * Files have no mark every one of them carries: cartridges with Sega's header hold "TMR SEGA" near the end of one of their first
 * 8 KB, 16 KB or 32 KB, homebrew often has the "SDSC" tag with its name as well, SG-1000 games have neither. Some files have 512
 * bytes in front that a copying device wrote.
 *
 * Which cartridge board a file has is told as MesenCE b21adf2 does it (Core/SMS/SmsConsole.cpp InitCart, GPL-3.0-or-later, Copyright
 * (C) 2014-2026 Sour, 2026 contributors): Codemasters' by its checksum, a few Korean ones by the file's CRC-32. */
#ifndef RECOMPARCH_SMS_CART_H
#define RECOMPARCH_SMS_CART_H

#include <stdint.h>
#include <stdlib.h>
#include <string.h>

enum
{
    SMS_HEADER = 512,
    SMS_SMALLEST = 0x400,
    SMS_LARGEST = 0x400000, /* what a bank number of eight bits reaches: 256 banks of 16 KB */
    SMS_PLAIN = 0xC000      /* up to here the processor sees the whole file at once */
};

enum /* consoles */
{
    SMS_MASTER_SYSTEM,
    SMS_GAME_GEAR,
    SMS_SG1000
};

enum /* boards */
{
    SMS_BOARD_NONE,        /* 48 KB, always the same */
    SMS_BOARD_SEGA,        /* three windows of 16 KB, chosen at FFFD to FFFF; the first 1 KB stays; RAM by FFFC */
    SMS_BOARD_CODEMASTERS, /* the same windows, chosen by writes to 0000, 4000 and 8000 */
    SMS_BOARD_KOREAN,      /* the third window alone, by A000 */
    SMS_BOARD_MSX,         /* four windows of 8 KB from 4000 on, by 0000 to 0003 */
    SMS_BOARD_NEMESIS      /* the same, and the file's last 8 KB at 0000 */
};

typedef struct SmsFile
{
    uint8_t* bytes; /* without header, filled up with zeros to a power of two */
    uint32_t size;  /* with them */
    uint32_t used;  /* without them */
    uint32_t crc;   /* of the file without its header */
    int board, header;
} SmsFile;

static inline uint32_t sms_crc(const uint8_t* bytes, size_t size)
{
    uint32_t crc = ~0u;
    size_t i;
    int k;
    for (i = 0; i < size; i++)
        for (crc ^= bytes[i], k = 0; k < 8; k++)
            crc = crc >> 1 ^ (0xEDB88320u & (0u - (crc & 1)));
    return ~crc;
}

/* Whether the file can be a cartridge at all: its size, and something to run where the processor starts, at address 0. bytes: at
 * least the first SMS_HEADER + 256, or all of it. */
static inline int sms_is_cart(const uint8_t* bytes, size_t size, int console)
{
    size_t i;
    int same = 1, text = 1;
    if (size % 0x400 == SMS_HEADER)
    {
        if (size < SMS_HEADER + SMS_SMALLEST)
            return 0;
        bytes += SMS_HEADER, size -= SMS_HEADER;
    }
    if (size < SMS_SMALLEST || size > (size_t)(console == SMS_SG1000 ? SMS_PLAIN : SMS_LARGEST))
        return 0;
    if (bytes[0] == 0xFF || bytes[0] == 0x76) /* RST 38h into nothing, a halt: what empty chips and other files begin with */
        return 0;
    for (i = 0; i < 256; i++)
    {
        same &= bytes[i] == bytes[0]; /* filled with one value */
        text &= bytes[i] >= 0x20 || (bytes[i] >= 9 && bytes[i] <= 13); /* a program has other bytes there: addresses, empty places */
    }
    return !same && !text;
}

static inline int sms_board(const uint8_t* rom, size_t size, uint32_t crc)
{
    if (size > 0x8000 && ((rom[0x7FE6] | (uint32_t)rom[0x7FE7] << 8) + (rom[0x7FE8] | (uint32_t)rom[0x7FE9] << 8)) == 0x10000)
        return SMS_BOARD_CODEMASTERS;
    switch (crc)
    {
    case 0x77EFE84A: case 0x06965ED9: case 0xF89AF3CC: case 0x0A77FA5E: case 0x445525E2: case 0x83F0EEDE: case 0x9195C34C: case 0xA05258F5:
        return SMS_BOARD_MSX;
    case 0xE316C06D:
        return SMS_BOARD_NEMESIS;
    case 0x89B79E77: case 0x97D03541: case 0x929222C4: case 0x18FB98A3:
        return SMS_BOARD_KOREAN;
    default:
        return size <= SMS_PLAIN ? SMS_BOARD_NONE : SMS_BOARD_SEGA;
    }
}

/* 1: *cart is filled in (free its bytes with sms_file_free). 0: no cartridge, or out of memory; *why says it for the player. */
static inline int sms_file_read(const uint8_t* file, size_t size, int console, SmsFile* cart, const char** why)
{
    memset(cart, 0, sizeof *cart);
    if (!sms_is_cart(file, size, console))
    {
        *why = size > (size_t)SMS_LARGEST + SMS_HEADER ? "This file is larger than any cartridge for this console."
             : console == SMS_GAME_GEAR                ? "This isn't a Game Gear game."
             : console == SMS_SG1000                   ? "This isn't an SG-1000 game."
                                                       : "This isn't a Master System game.";
        return 0;
    }
    if (size % 0x400 == SMS_HEADER)
        cart->header = 1, file += SMS_HEADER, size -= SMS_HEADER;
    cart->used = (uint32_t)size;
    for (cart->size = SMS_SMALLEST; cart->size < size;)
        cart->size *= 2;
    cart->bytes = (uint8_t*)calloc(cart->size, 1);
    if (!cart->bytes)
    {
        *why = "There isn't enough memory for this game.";
        return 0;
    }
    memcpy(cart->bytes, file, size);
    cart->crc = sms_crc(file, size);
    cart->board = console == SMS_SG1000 ? SMS_BOARD_NONE : sms_board(file, size, cart->crc);
    return 1;
}
static inline void sms_file_free(SmsFile* cart)
{
    free(cart->bytes);
    cart->bytes = NULL;
}

/* The name in a homebrew's "SDSC" tag, into out (at most size bytes with the ending 0). 0: there is none. */
static inline int sms_name(const uint8_t* rom, size_t size, char* out, size_t room)
{
    size_t at, n = 0;
    if (size % 0x400 == SMS_HEADER)
        rom += SMS_HEADER, size -= SMS_HEADER;
    if (size < 0x8000 || memcmp(rom + 0x7FE0, "SDSC", 4))
        return 0;
    at = rom[0x7FEC] | (size_t)rom[0x7FED] << 8;
    if (at == 0 || at == 0xFFFF)
        return 0;
    while (at + n < size && n + 1 < room && rom[at + n] >= 0x20 && rom[at + n] < 0x7F)
        out[n] = (char)rom[at + n], n++;
    if (at + n >= size || rom[at + n]) /* (not a text that ends) */
        return 0;
    while (n && out[n - 1] == ' ')
        n--;
    out[n] = 0;
    return n != 0;
}

#endif
