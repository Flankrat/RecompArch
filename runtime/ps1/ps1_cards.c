/* SPDX-License-Identifier: GPL-3.0-or-later */
/* ps1_cards.c: the console's calls for memory cards as native code: sectors, files, and the events that say how it went.
 *
 * Written for RecompArch in December 2026 from nocash's public "PlayStation Specifications" (chapters "BIOS Memory Card
 * Functions", "BIOS File Functions", "BIOS Event Functions" and "Memory Card Data Format"); nothing is taken from another
 * program or from the console's own system.
 *
 * The console sends every sector through the card's wires, one a picture. Here the card's memory is read and written
 * directly, and the time passes as if it had been sent: what a program starts is finished at a vertical blank after that time,
 * and a call that waits, waits as long. A program that talks to the card by itself uses the wires as before; both see the
 * same card. */
#include <string.h>

#include "ps1_cards.h"
#include "ps1_join_api.h"
#include "ps1_machine.h"

enum { V0 = 2, A0 = 4, A1, A2, A3, SP = 29, RA = 31 };
#define REG(n) (s->r[n])
enum { SECTOR = 128, BLOCK_SECTORS = 64, BLOCK = SECTOR * BLOCK_SECTORS, BLOCKS = 15, FILES = 16, FIRST_FILE = 2, NAME = 20 };
#define SECTOR_TIME 250000 /* cycles: 140 bytes at the speed the console uses, somewhat less than half a picture */

/* a directory entry's first byte: used or not (high half), and which part of a file */
enum { USED = 0x50, FREE = 0xA0, ONLY = 1, MIDDLE = 2, LAST = 3 };
/* file errors (call B(54)) */
enum { NOT_FOUND = 0x02, BAD_PORT = 0x06, BAD_FILE = 0x09, GENERAL = 0x10, EXISTS = 0x11, OTHER_DEVICE = 0x12, NO_DEVICE = 0x13,
       NOT_ALIGNED = 0x16, NO_HANDLE = 0x18, NO_SPACE = 0x1C };
/* what an event says, and its class for the sector calls and for the calls above them */
enum { DONE = 0x4, NO_ANSWER = 0x100, NEW_CARD = 0x2000, FAILED = 0x8000 };
#define SECTORS_CLASS 0xF0000011u
#define CARD_CLASS 0xF4000001u
/* a slot's state (calls B(5C), B(5D)) */
enum { READY = 0x01, READING = 0x02, WRITING = 0x04, ASKING = 0x08, STATE_NO_ANSWER = 0x11, STATE_FAILED = 0x21 };

static struct
{
    Ps1File file[FILES];
    uint32_t state[2], error, allow_new;
    /* what is under way: when it is done, how it went, whom to tell, and a read's target */
    struct { uint32_t busy, slot, result, low, high, fd, to, first, from, count; int64_t due; } job;
    struct { uint32_t cls, spec; } told[4];
    uint32_t telling;
    struct { uint32_t on, sp, ra, n; } waits; /* the call that waits for the job */
    struct { char pattern[NAME + 1]; uint32_t slot, entry; } search;
    MipsState* s;
} cards;

/* ---- the card ---- */
static int sector(uint32_t slot, uint32_t n, uint8_t* data, int write) { return ps1_machine_card_sector(slot, n, data, write != 0); }
static void check(uint8_t* b) { uint8_t x = 0; int i; for (i = 0; i < SECTOR - 1; i++) x ^= b[i]; b[SECTOR - 1] = x; }
static uint32_t word(const uint8_t* b) { return (uint32_t)b[0] | (uint32_t)b[1] << 8 | (uint32_t)b[2] << 16 | (uint32_t)b[3] << 24; }
static void put_word(uint8_t* b, uint32_t v) { int i; for (i = 0; i < 4; i++) b[i] = (uint8_t)(v >> 8 * i); }
/* 0, or why the card can't be used for files */
static uint32_t unusable(uint32_t slot)
{
    uint8_t b[SECTOR];
    return !sector(slot, 0, b, 0) || b[0] != 'M' || b[1] != 'C' ? GENERAL : 0;
}
/* the card's list of worn out sectors says where such a one's data lies instead */
static uint32_t replaced(uint32_t slot, uint32_t n)
{
    uint8_t b[SECTOR];
    uint32_t i;
    for (i = 0; i < 20; i++) if (sector(slot, 16 + i, b, 0) && word(b) == n) return 36 + i;
    return n;
}
static uint32_t next_entry(uint32_t slot, uint32_t entry) /* 1 to 15; 0: the file ends */
{
    uint8_t b[SECTOR];
    const uint32_t next = entry && sector(slot, entry, b, 0) ? (uint32_t)(b[8] | b[9] << 8) + 1 : 0;
    return next >= 1 && next <= BLOCKS ? next : 0;
}
/* which sector of the card holds a file's byte `pos`; 0: none */
static uint32_t where(uint32_t slot, uint32_t first, uint32_t pos)
{
    uint32_t n = pos / BLOCK;
    if (n >= BLOCKS) return 0;
    while (n-- && first) first = next_entry(slot, first);
    return first ? replaced(slot, first * BLOCK_SECTORS + pos % BLOCK / SECTOR) : 0;
}
/* a file's size as its entry says; on a damaged card that may be anything */
static uint32_t size_of(const uint8_t* entry)
{
    const uint32_t size = word(entry + 4) & ~(SECTOR - 1u);
    return size > BLOCKS * BLOCK ? BLOCKS * BLOCK : size;
}
/* '?' stands for any letter, '*' for all that follow */
static int fits(const char* pattern, const char* name)
{
    for (; *pattern; pattern++, name++)
    {
        if (*pattern == '*') return 1;
        if (*pattern != *name && !(*pattern == '?' && *name)) return 0;
    }
    return !*name;
}
static uint32_t find(uint32_t slot, const char* pattern, uint32_t from, uint32_t state, uint8_t* b)
{
    for (; from <= BLOCKS; from++)
        if (sector(slot, from, b, 0) && b[0] == (state | ONLY))
        {
            b[10 + NAME] = 0;
            if (fits(pattern, (const char*)b + 10)) return from;
        }
    return 0;
}
/* every block of a file: used or free */
static void mark(uint32_t slot, uint32_t entry, uint32_t state)
{
    uint32_t left = BLOCKS;
    uint8_t b[SECTOR];
    while (entry && left-- && sector(slot, entry, b, 0))
    {
        const uint32_t next = next_entry(slot, entry);
        b[0] = (uint8_t)(state | (b[0] & 0xF));
        check(b);
        sector(slot, entry, b, 1);
        entry = next;
    }
}
static int whole(uint32_t slot, uint32_t entry, uint32_t state, uint32_t size) /* every block still says so */
{
    uint32_t n = 0;
    uint8_t b[SECTOR];
    for (; entry && n <= BLOCKS; entry = next_entry(slot, entry), n++) if (!sector(slot, entry, b, 0) || (b[0] & 0xF0u) != state) return 0;
    return n == size / BLOCK;
}
static uint32_t create(uint32_t slot, const char* name, uint32_t blocks)
{
    uint32_t at[BLOCKS], n = 0, i;
    uint8_t b[SECTOR];
    if (blocks < 1 || blocks > BLOCKS) return 0;
    for (i = 1; i <= BLOCKS && n < blocks; i++) if (sector(slot, i, b, 0) && (b[0] & 0xF0) == FREE) at[n++] = i;
    if (n < blocks) return 0;
    for (i = 0; i < n; i++)
    {
        memset(b, 0, sizeof b);
        b[0] = (uint8_t)(USED | (i == 0 ? ONLY : i == n - 1 ? LAST : MIDDLE));
        b[8] = (uint8_t)(i == n - 1 ? 0xFF : at[i + 1] - 1);
        b[9] = i == n - 1 ? 0xFF : 0;
        if (i == 0) { put_word(b + 4, blocks * BLOCK); memcpy(b + 10, name, strlen(name)); }
        check(b);
        sector(slot, at[i], b, 1);
    }
    return at[0];
}
static int format(uint32_t slot)
{
    uint32_t i;
    uint8_t b[SECTOR];
    for (i = 0; i < BLOCK_SECTORS; i++)
    {
        memset(b, i >= 36 && i < 63 ? 0xFF : 0, sizeof b);
        if (i == 0 || i == 63) { b[0] = 'M'; b[1] = 'C'; }
        else if (i <= BLOCKS) { b[0] = FREE; b[8] = b[9] = 0xFF; }
        else if (i < 36) { put_word(b, 0xFFFFFFFFu); b[8] = b[9] = 0xFF; }
        if (i < 36 || i == 63) check(b);
        if (!sector(slot, i, b, 1)) return 0;
    }
    return 1;
}

/* ---- the program's memory ---- */
static uint8_t* at(MipsState* s, uint32_t a) { return ps1_memory(s, a); }
static void from_card(MipsState* s, uint32_t to, const uint8_t* b)
{
    uint32_t i;
    for (i = 0; i < SECTOR; i++) *at(s, to + i) = b[i];
    ps1_join_written(to, SECTOR);
}
/* "bu00:NAME": the slot, the name (at most 20 letters); 0 or an error */
static uint32_t read_name(MipsState* s, uint32_t a, uint32_t* slot, char* name)
{
    uint32_t i, port;
    if (*at(s, a) != 'b' || *at(s, a + 1) != 'u') return NO_DEVICE;
    if (*at(s, a + 4) != ':') return NO_DEVICE;
    port = (uint32_t)(*at(s, a + 2) - '0') << 4 | (uint32_t)(*at(s, a + 3) - '0');
    if (port & ~0x10u) return BAD_PORT; /* (cards behind a multitap: none) */
    *slot = port >> 4;
    for (i = 0; i < NAME && *at(s, a + 5 + i); i++) name[i] = (char)*at(s, a + 5 + i);
    name[i] = 0;
    return 0;
}

/* ---- what takes time ---- */
static void tell(uint32_t cls, uint32_t spec)
{
    if (cls && cards.telling < 4) { cards.told[cards.telling].cls = cls; cards.told[cards.telling++].spec = spec; }
}
static void start_job(uint32_t slot, uint32_t state, uint32_t sectors, uint32_t result, uint32_t low, uint32_t high)
{
    memset(&cards.job, 0, sizeof cards.job);
    cards.job.busy = 1;
    cards.job.slot = slot;
    cards.job.result = result;
    cards.job.low = low;
    cards.job.high = high;
    cards.job.due = ps1_machine_time() + (int64_t)sectors * SECTOR_TIME;
    cards.state[slot] = state;
}
/* ends the job if its time is over */
static int job_done(MipsState* s)
{
    uint32_t i;
    uint8_t b[SECTOR];
    if (!cards.job.busy) return 1;
    if (ps1_machine_time() < cards.job.due) return 0;
    cards.job.busy = 0;
    for (i = 0; i < cards.job.count; i++) /* (a file's sectors, or one of the card) */
    {
        const uint32_t n = cards.job.first ? where(cards.job.slot, cards.job.first, cards.job.from + i * SECTOR) : cards.job.from;
        /* (the card may have been changed or taken out meanwhile; sector 0 holds no file's data) */
        if ((cards.job.first && !n) || !sector(cards.job.slot, n, b, 0)) { cards.job.result = FAILED; break; }
        from_card(s, cards.job.to + i * SECTOR, b);
    }
    cards.state[cards.job.slot] = cards.job.result == DONE ? READY : cards.job.result == NO_ANSWER ? STATE_NO_ANSWER : STATE_FAILED;
    tell(cards.job.low, cards.job.result);
    tell(cards.job.high, cards.job.result);
    if (cards.job.fd) tell(cards.job.fd, cards.job.result);
    return 1;
}
int ps1_cards_event(uint32_t* cls, uint32_t* spec)
{
    if (cards.s) job_done(cards.s);
    if (!cards.telling) return 0;
    *cls = cards.told[0].cls;
    *spec = cards.told[0].spec;
    memmove(cards.told, cards.told + 1, sizeof cards.told - sizeof cards.told[0]);
    cards.telling--;
    return 1;
}
/* the program stays in its call until the job is over: 1 then */
static int waited(MipsState* s, uint32_t n)
{
    if (!job_done(s)) { cards.waits.on = 1; cards.waits.sp = REG(SP); cards.waits.ra = REG(RA); cards.waits.n = n; s->cycles += 200; return 0; }
    cards.waits.on = 0;
    return 1;
}
static int waits_here(MipsState* s, uint32_t n) { return cards.waits.on && cards.waits.sp == REG(SP) && cards.waits.ra == REG(RA) && cards.waits.n == n; }

/* one sector, or none (only asking): what comes of it */
static int sector_call(MipsState* s, uint32_t state, uint32_t port, uint32_t n, uint32_t memory, uint32_t high)
{
    const uint32_t slot = port >> 4 & 1;
    uint32_t i, result = DONE;
    uint8_t b[SECTOR];
    if (cards.job.busy || n > 0x3FF) { REG(V0) = 0; return 1; }
    if ((port & 0xF) || !ps1_machine_card_here(slot)) result = NO_ANSWER;
    else if (ps1_machine_card_new(slot) && !cards.allow_new) result = NEW_CARD;
    cards.allow_new = 0;
    if (result == DONE && state == WRITING)
    {
        for (i = 0; i < SECTOR; i++) b[i] = *at(s, memory + i);
        sector(slot, n, b, 1);
    }
    start_job(slot, state, 1, result, SECTORS_CLASS, high);
    if (result == DONE && state == READING) { cards.job.count = 1; cards.job.from = n; cards.job.to = memory; }
    REG(V0) = 1;
    return 1;
}

/* ---- files ---- */
Ps1File* ps1_file(uint32_t fd) { return fd < FILES && cards.file[fd].used ? &cards.file[fd] : NULL; }
uint32_t ps1_file_new(uint32_t slot, uint32_t first, uint32_t size, uint32_t mode)
{
    uint32_t fd;
    for (fd = FIRST_FILE; fd < FILES && cards.file[fd].used; fd++) {}
    if (fd == FILES) return 0;
    memset(&cards.file[fd], 0, sizeof cards.file[fd]);
    cards.file[fd].used = 1;
    cards.file[fd].slot = slot;
    cards.file[fd].first = first;
    cards.file[fd].size = size;
    cards.file[fd].mode = mode;
    return fd;
}
void ps1_file_error(uint32_t error) { cards.error = error; }
static int fail(MipsState* s, uint32_t error, uint32_t value) { cards.error = error; REG(V0) = value; return 1; }
static int open_file(MipsState* s, uint32_t a, uint32_t mode)
{
    uint32_t slot = 0, fd, entry, error;
    char name[NAME + 1];
    uint8_t b[SECTOR];
    if ((error = read_name(s, a, &slot, name)) != 0 || (error = unusable(slot)) != 0) return fail(s, error, 0xFFFFFFFFu);
    for (fd = FIRST_FILE; fd < FILES && cards.file[fd].used; fd++) {}
    if (fd == FILES) return fail(s, NO_HANDLE, 0xFFFFFFFFu);
    entry = find(slot, name, 1, USED, b);
    if (mode & 0x200)
    {
        if (entry) return fail(s, EXISTS, 0xFFFFFFFFu);
        if (!(entry = create(slot, name, mode >> 16))) return fail(s, NO_SPACE, 0xFFFFFFFFu);
        sector(slot, entry, b, 0);
    }
    if (!entry) return fail(s, NOT_FOUND, 0xFFFFFFFFu);
    REG(V0) = ps1_file_new(slot, entry, size_of(b), mode);
    return 1;
}
static int file_fail(MipsState* s, uint32_t fd, uint32_t error) { cards.file[fd].error = error; return fail(s, error, 0xFFFFFFFFu); }
static int transfer(MipsState* s, uint32_t n, uint32_t fd, uint32_t memory, uint32_t bytes, int write)
{
    uint32_t i, k, to;
    uint8_t b[SECTOR];
    if (waits_here(s, n))
    {
        if (!waited(s, n)) return 2;
        if (cards.job.result != DONE) return file_fail(s, fd < FILES ? fd : 0, GENERAL);
        REG(V0) = bytes;
        return 1;
    }
    if (fd >= FILES || !cards.file[fd].used) return fail(s, BAD_FILE, 0xFFFFFFFFu);
    if (cards.job.busy) { s->cycles += 200; job_done(s); return 2; } /* (the one before goes first) */
    if (bytes % SECTOR || cards.file[fd].pos % SECTOR || cards.file[fd].pos >= cards.file[fd].size) return file_fail(s, fd, NOT_ALIGNED);
    if (bytes > cards.file[fd].size - cards.file[fd].pos) bytes = REG(A2) = cards.file[fd].size - cards.file[fd].pos;
    if (!ps1_machine_card_here(cards.file[fd].slot)) return file_fail(s, fd, GENERAL);
    /* a file whose blocks end before its size does, on a damaged card: nothing is read or written */
    for (i = 0; i < bytes; i += SECTOR)
        if (!where(cards.file[fd].slot, cards.file[fd].first, cards.file[fd].pos + i)) return file_fail(s, fd, GENERAL);
    if (write)
        for (i = 0; i < bytes; i += SECTOR)
        {
            to = where(cards.file[fd].slot, cards.file[fd].first, cards.file[fd].pos + i);
            for (k = 0; k < SECTOR; k++) b[k] = *at(s, memory + i + k);
            sector(cards.file[fd].slot, to, b, 1);
        }
    start_job(cards.file[fd].slot, write ? WRITING : READING, bytes / SECTOR, DONE, 0, cards.file[fd].mode & 0x8000 ? CARD_CLASS : 0);
    if (!write) { cards.job.count = bytes / SECTOR; cards.job.first = cards.file[fd].first; cards.job.from = cards.file[fd].pos; cards.job.to = memory; }
    cards.file[fd].pos += bytes;
    if (cards.file[fd].mode & 0x8000) { cards.job.fd = fd; REG(V0) = 0; return 1; }
    if (!waited(s, n)) return 2;
    REG(V0) = bytes;
    return 1;
}
/* the next file that fits the search, described at `to` */
static int describe(MipsState* s, uint32_t to)
{
    uint8_t b[SECTOR], d[40];
    uint32_t i;
    REG(V0) = 0;
    if (cards.search.entry > BLOCKS || !(cards.search.entry = find(cards.search.slot, cards.search.pattern, cards.search.entry, USED, b)))
    {
        cards.search.entry = BLOCKS + 1;
        return 1;
    }
    memset(d, 0, sizeof d);
    memcpy(d, b + 10, NAME);
    put_word(d + 20, USED);
    put_word(d + 24, word(b + 4));
    put_word(d + 32, cards.search.entry * BLOCK_SECTORS);
    for (i = 0; i < sizeof d; i++) *at(s, to + i) = d[i];
    ps1_join_written(to, sizeof d);
    cards.search.entry++;
    REG(V0) = to;
    return 1;
}
/* delete, undelete, rename, format: `n` is the call's number in table B */
static int change(MipsState* s, uint32_t n, uint32_t a, uint32_t b)
{
    uint32_t slot = 0, other = 0, entry, error;
    char name[NAME + 1], to[NAME + 1];
    uint8_t d[SECTOR];
    if ((error = read_name(s, a, &slot, name)) != 0) return fail(s, error, 0);
    if (n == 0x41) { if (!format(slot)) return fail(s, GENERAL, 0); REG(V0) = 1; return 1; }
    if ((error = unusable(slot)) != 0) return fail(s, error, 0);
    if (!(entry = find(slot, name, 1, n == 0x46 ? FREE : USED, d))) return fail(s, NOT_FOUND, 0);
    if (n == 0x45) mark(slot, entry, FREE);
    else if (n == 0x46)
    {
        char old[NAME + 1];
        uint8_t e[SECTOR];
        memcpy(old, d + 10, sizeof old);
        if (find(slot, old, 1, USED, e)) return fail(s, EXISTS, 0);
        if (!whole(slot, entry, FREE, word(d + 4))) return fail(s, NOT_FOUND, 0); /* (part of it is another file's now) */
        mark(slot, entry, USED);
    }
    else
    {
        if ((error = read_name(s, b, &other, to)) != 0) return fail(s, error, 0);
        if (other != slot) return fail(s, OTHER_DEVICE, 0);
        { uint8_t e[SECTOR]; if (find(slot, to, 1, USED, e)) return fail(s, EXISTS, 0); }
        memset(d + 10, 0, NAME + 1);
        memcpy(d + 10, to, strlen(to));
        check(d);
        sector(slot, entry, d, 1);
    }
    REG(V0) = 1;
    return 1;
}

/* ---- the calls ---- */
int ps1_cards_call(MipsState* s, uint32_t table, uint32_t n)
{
    const uint32_t a = REG(A0), b = REG(A1), c = REG(A2);
    cards.s = s;
    if (table == 0 && n <= 4) { table = 1; n += 0x32; } /* (the file calls are in both tables) */
    if (table == 0)
        switch (n)
        {
        case 0x55: case 0x70: return 1; /* _bu_init: the card's directory is read when it is needed */
        case 0xAB: return sector_call(s, ASKING, a, 0, 0, CARD_CLASS);
        case 0xAC: /* the directory: 26 sectors; a card that isn't formatted is told as a new one is */
        {
            const uint32_t slot = a >> 4 & 1, here = !(a & 0xF) && ps1_machine_card_here(slot);
            if (cards.job.busy) { REG(V0) = 0; return 1; }
            start_job(slot, READING, here ? 26 : 1, !here ? NO_ANSWER : unusable(slot) ? NEW_CARD : DONE, 0, CARD_CLASS);
            REG(V0) = 1;
            return 1;
        }
        case 0xAD: return 1; /* format by itself what can't be read: never done, a player's card is too easily lost */
        case 0xAF: /* a write to the sector kept for it: the card stops saying that it is new */
        {
            const uint32_t slot = a >> 4 & 1;
            uint8_t test[SECTOR];
            if (cards.job.busy) { REG(V0) = 0; return 1; }
            if (!(a & 0xF) && sector(slot, 63, test, 0)) sector(slot, 63, test, 1);
            start_job(slot, WRITING, 1, !(a & 0xF) && ps1_machine_card_here(slot) ? DONE : NO_ANSWER, SECTORS_CLASS, 0);
            REG(V0) = 1;
            return 1;
        }
        default: return 0;
        }
    if (table != 1) return 0;
    switch (n)
    {
    case 0x32: return open_file(s, a, b);
    case 0x33:
        if (a >= FILES || !cards.file[a].used) return fail(s, BAD_FILE, 0xFFFFFFFFu);
        if (c > 1) return file_fail(s, a, NOT_ALIGNED);
        cards.file[a].pos = c ? cards.file[a].pos + b : b;
        REG(V0) = cards.file[a].pos;
        return 1;
    case 0x34: case 0x35: return transfer(s, n, a, b, c, n == 0x35);
    case 0x36:
        if (a >= FILES || !cards.file[a].used) return fail(s, BAD_FILE, 0xFFFFFFFFu);
        cards.file[a].used = 0;
        REG(V0) = a;
        return 1;
    case 0x41: case 0x44: case 0x45: case 0x46: return change(s, n, a, b);
    case 0x42:
    {
        uint32_t slot = 0, error;
        char name[NAME + 1];
        if ((error = read_name(s, a, &slot, name)) != 0 || (error = unusable(slot)) != 0) return fail(s, error, 0);
        memcpy(cards.search.pattern, name[0] ? name : "*", name[0] ? sizeof name : 2);
        cards.search.slot = slot;
        cards.search.entry = 1;
        return describe(s, b);
    }
    case 0x43: return describe(s, a);
    case 0x4D: return sector_call(s, ASKING, a, 0, 0, 0);
    case 0x4E: return sector_call(s, WRITING, a, b, c, 0);
    case 0x4F: return sector_call(s, READING, a, b, c, 0);
    case 0x50: cards.allow_new = 1; return 1;
    case 0x54: REG(V0) = cards.error; return 1;
    case 0x55: REG(V0) = a < FILES && cards.file[a].used ? cards.file[a].error : 0xFFFFFFFFu; return 1;
    case 0x5C: REG(V0) = cards.state[a & 1]; return 1;
    case 0x5D:
        if (cards.job.busy && cards.job.slot == (a & 1) && !waited(s, n)) return 2;
        REG(V0) = cards.state[a & 1];
        return 1;
    default: return 0;
    }
}
void ps1_cards_start(void)
{
    memset(&cards, 0, sizeof cards);
    cards.state[0] = cards.state[1] = READY;
    cards.search.entry = BLOCKS + 1;
}
