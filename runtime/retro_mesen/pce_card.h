/* SPDX-License-Identifier: GPL-3.0-or-later */
/* A .pce file: the contents of a HuCard, as the console sees them. Plain C with the C library only; the installer, the console and
 * the tests use the same (tools/pce/card.py says the same to the recompiler).
 *
 * A card has no title, no checksum and no mark. Some files have 512 bytes in front that a copying device wrote. American
 * consoles have the eight data lines the other way round, and some files were read without turning them back.
 * What every card has: the console starts with the card's first 8 KB at E000, so the address it starts at, in their last two
 * bytes, lies there. */
#ifndef RECOMPARCH_PCE_CARD_H
#define RECOMPARCH_PCE_CARD_H

#include <stdint.h>
#include <stdlib.h>
#include <string.h>

enum
{
    PCE_BANK = 0x2000,
    PCE_HEADER = 512,
    PCE_LARGEST = 0x440 * PCE_BANK /* what the largest board's choice of banks reaches */
};

typedef struct PceCard
{
    uint8_t* bytes;    /* without header, turned back, filled up with zeros to a power of two (or 384 or 768 KB) */
    uint32_t size;     /* with them */
    uint32_t used;     /* without them: what the file holds */
    uint32_t crc;      /* of the file without its header, turned back */
    int turned, header;
    int supergrafx;    /* one of the five cards made for it alone */
    int memory;        /* 32 KB of memory in the card (Populous) */
} PceCard;

static inline uint8_t pce_turn(uint8_t v)
{
    v = (uint8_t)(v >> 4 | v << 4);
    v = (uint8_t)((v & 0xCC) >> 2 | (v & 0x33) << 2);
    return (uint8_t)((v & 0xAA) >> 1 | (v & 0x55) << 1);
}

/* How much a card's first bank looks like one: 0 not at all; 2 with an instruction most programs begin with. */
static inline int pce_first_bank(const uint8_t* bank, int turned)
{
    const uint8_t low = turned ? pce_turn(bank[0x1FFE]) : bank[0x1FFE], high = turned ? pce_turn(bank[0x1FFF]) : bank[0x1FFF];
    const uint32_t at = (uint32_t)high << 8 | low;
    uint8_t op;
    if (at < 0xE000 || at >= 0xFFF6)
        return 0;
    op = turned ? pce_turn(bank[at & 0x1FFF]) : bank[at & 0x1FFF];
    if (op == 0x00 || op == 0xFF) /* empty */
        return 0;
    if (op == 0x78 || op == 0xD4 || op == 0xD8 || op == 0x4C) /* no interrupts; fast; no decimal numbers; a jump */
        return 2;
    return turned ? 0 : 1; /* (turned round, nearly any file could pass for a card) */
}

/* What the file is: 0 no card, else 1 + (1: with a header) + (2: turned). size: the whole file's; bytes: at least its first
 * PCE_HEADER + PCE_BANK, or all of it. */
static inline int pce_card_kind(const uint8_t* bytes, size_t size)
{
    const int header = size % PCE_BANK == PCE_HEADER;
    int straight, turned;
    if (size < PCE_BANK || size > (size_t)PCE_LARGEST + PCE_HEADER)
        return 0;
    if (header)
        bytes += PCE_HEADER;
    straight = pce_first_bank(bytes, 0);
    turned = pce_first_bank(bytes, 1);
    if (!straight && !turned)
        return 0;
    return 1 + header + (turned > straight ? 2 : 0);
}

static inline uint32_t pce_crc(const uint8_t* bytes, size_t size)
{
    uint32_t crc = ~0u;
    size_t i;
    int k;
    for (i = 0; i < size; i++)
        for (crc ^= bytes[i], k = 0; k < 8; k++)
            crc = crc >> 1 ^ (0xEDB88320u & (0u - (crc & 1)));
    return ~crc;
}

/* 1: *card is filled in (free its bytes with pce_card_free). 0: no card, or out of memory; *why says it for the player. */
static inline int pce_card_read(const uint8_t* file, size_t size, PceCard* card, const char** why)
{
    static const uint32_t super[5] = {0xB486A8ED, 0x1F041166, 0x3B13AF61, 0x4C2126B0, 0x8C4588E2}; /* as MesenCE knows them */
    const int kind = pce_card_kind(file, size) - 1;
    uint32_t i;
    memset(card, 0, sizeof *card);
    if (kind < 0)
    {
        *why = size > (size_t)PCE_LARGEST + PCE_HEADER ? "This file is larger than any HuCard." : "This isn't a TurboGrafx-16 or PC Engine card.";
        return 0;
    }
    card->header = kind & 1;
    card->turned = kind >> 1;
    if (card->header)
        file += PCE_HEADER, size -= PCE_HEADER;
    card->used = (uint32_t)size;
    /* Cards of 384 and 768 KB were made of two chips, and the smaller one is seen again and again: MesenCE's memory map knows
     * both sizes, so they stay as they are (its own reader fills them up, and those banks show nothing). */
    if (size == 0x30 * PCE_BANK || size == 0x60 * PCE_BANK)
        card->size = card->used;
    else
        for (card->size = PCE_BANK; card->size < size;)
            card->size *= 2;
    card->bytes = (uint8_t*)calloc(card->size, 1);
    if (!card->bytes)
    {
        *why = "There isn't enough memory for this game.";
        return 0;
    }
    for (i = 0; i < card->used; i++)
        card->bytes[i] = card->turned ? pce_turn(file[i]) : file[i];
    card->crc = pce_crc(card->bytes, card->used);
    for (i = 0; i < 5; i++)
        card->supergrafx |= card->crc == super[i];
    card->memory = card->crc == 0x083C956A;
    return 1;
}
static inline void pce_card_free(PceCard* card)
{
    free(card->bytes);
    card->bytes = NULL;
}

#endif
