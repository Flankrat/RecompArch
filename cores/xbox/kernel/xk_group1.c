/* SPDX-License-Identifier: MIT
 * Copyright (c) 2026 RecompArch contributors
 *
 * Ten functions of the original Xbox's kernel: strings, dates, status codes, SHA-1.
 * Each one first asks for all the memory it needs, then reads, computes, and writes last. So a missing
 * address leaves the console's memory as it was, and arguments may overlap. Only RtlCompareMemoryUlong goes on
 * piece by piece, because it may end before it reaches missing memory. R1 to R28 are the rules of the note this
 * file was written from. */
#include "xk_call.h"

#include <inttypes.h>
#include <stdatomic.h>
#include <stddef.h>
#include <string.h>

extern const XkEntry xk_group1[];
extern const unsigned xk_group1_count;

/* ---- The console's memory: little-endian, any alignment ---- */

static uint32_t read16(const uint8_t *from)
{
    return (uint32_t)from[0] | (uint32_t)from[1] << 8;
}

static uint32_t read32(const uint8_t *from)
{
    return read16(from) | read16(from + 2) << 16;
}

static uint64_t read64(const uint8_t *from)
{
    return (uint64_t)read32(from) | (uint64_t)read32(from + 4) << 32;
}

static void write16(uint8_t *to, uint32_t value)
{
    to[0] = (uint8_t)(value & 0xFF);
    to[1] = (uint8_t)(value >> 8 & 0xFF);
}

static void write32(uint8_t *to, uint32_t value)
{
    write16(to, value & 0xFFFF);
    write16(to + 2, value >> 16);
}

static void write64(uint8_t *to, uint64_t value)
{
    write32(to, (uint32_t)(value & 0xFFFFFFFF));
    write32(to + 4, (uint32_t)(value >> 32));
}

/* xk_mem, with the log line for memory that doesn't exist. */
static uint8_t *reach(const char *function, uint32_t address, uint32_t bytes)
{
    uint8_t *found = xk_mem(address, bytes);
    if (found == NULL)
        xk_note("%s: no memory at 0x%08" PRIX32 " (%" PRIu32 " bytes)", function, address, bytes);
    return found;
}

/* ---- Strings and memory ---- */

#define STRING_BYTES 8u         /* Length 16 bits, MaximumLength 16 bits, Buffer 32 bits */
#define LONGEST_STRING 65534u   /* R3 */

static void init_ansi_string(XkCall *call)
{
    static const char name[] = "RtlInitAnsiString";
    const uint32_t source = call->arg[1];
    uint32_t length = 0, maximum = 0;

    if (source != 0) {
        length = xk_cstr_len(source, LONGEST_STRING);
        /* The scan answers 0 for a missing address too. Asking for what it read, closing zero included, tells them apart. */
        maximum = length + 1;
        if (reach(name, source, length < LONGEST_STRING ? maximum : length) == NULL)
            return;
    }
    uint8_t *string = reach(name, call->arg[0], STRING_BYTES);
    if (string == NULL)
        return;
    write16(string, length);
    write16(string + 2, maximum);
    write32(string + 4, source);
}

/* R5: the capital that belongs to a byte (Latin-1, with the console's answer for 0xFF). */
static uint8_t capital_of(uint8_t byte)
{
    if (byte == 0xFF) {
        return 0x3F;
    }
    if ((byte >= 'a' && byte <= 'z') || (byte >= 0xE0 && byte != 0xF7)) {
        return (uint8_t)(byte - 0x20);
    }
    return byte;
}

/* What the comparison needs of a counted string that lies in the console's memory. */
typedef struct CountedText {
    uint32_t length;
    uint32_t buffer;
} CountedText;

/* Reads the 8 bytes at `address`; 0 if they don't exist. MaximumLength doesn't matter here (R4). */
static int counted_text_read(uint32_t address, CountedText *text)
{
    const uint8_t *raw = xk_mem(address, 8);
    if (raw == NULL) {
        return 0;
    }
    text->length = (uint32_t)raw[0] | (uint32_t)raw[1] << 8;
    text->buffer = (uint32_t)raw[4] | (uint32_t)raw[5] << 8 | (uint32_t)raw[6] << 16 | (uint32_t)raw[7] << 24;
    return 1;
}

static void equal_string(XkCall *call)
{
    CountedText one, two;
    const uint8_t *bytes_one, *bytes_two;
    int ignore_case = (call->arg[2] & 0xFFu) != 0; /* R6: one byte on the console */

    call->ret = 0;
    if (!counted_text_read(call->arg[0], &one) || !counted_text_read(call->arg[1], &two)) {
        xk_note("RtlEqualString: a string structure isn't in memory (%08X, %08X)", (unsigned)call->arg[0],
                (unsigned)call->arg[1]);
        return;
    }
    if (one.length != two.length) {
        return; /* R4; the bytes aren't needed */
    }
    if (one.length == 0) {
        call->ret = 1; /* R6, whatever the buffers' addresses are */
        return;
    }
    bytes_one = xk_mem(one.buffer, one.length);
    bytes_two = xk_mem(two.buffer, two.length);
    if (bytes_one == NULL || bytes_two == NULL) {
        xk_note("RtlEqualString: %u bytes of a string aren't in memory (%08X, %08X)", (unsigned)one.length,
                (unsigned)one.buffer, (unsigned)two.buffer);
        return;
    }
    if (!ignore_case) {
        call->ret = memcmp(bytes_one, bytes_two, one.length) == 0;
        return;
    }
    for (uint32_t at = 0; at < one.length; at++) {
        if (capital_of(bytes_one[at]) != capital_of(bytes_two[at])) {
            return;
        }
    }
    call->ret = 1;
}

/* R7a: only memory that the comparison reaches has to exist. So a missing range is asked for again in halves, down to
 * a single unit of 4 bytes: that finds either a unit that differs or the first one that isn't there. */
static void compare_memory_ulong(XkCall *call)
{
    const uint32_t source = call->arg[0], pattern = call->arg[2];
    const uint32_t length = call->arg[1] & ~UINT32_C(3); /* R8 */

    if ((source & 3) != 0 || length == 0) /* R9 */
        return;
    /* Memory doesn't go on at address 0 after the last address. */
    const uint32_t to_top = UINT32_C(0) - source; /* 0 for source 0: no limit */
    const uint32_t end = to_top != 0 && to_top < length ? to_top : length;
    uint32_t same = 0, piece = end;

    while (same < end) {
        if (piece > end - same)
            piece = end - same;
        const uint8_t *units = xk_mem(source + same, piece);
        if (units == NULL) {
            if (piece == 4)
                break;
            piece = piece / 2 & ~UINT32_C(3);
            continue;
        }
        for (uint32_t i = 0; i < piece; i += 4, same += 4) {
            if (read32(units + i) != pattern) {
                call->ret = same;
                return;
            }
        }
    }
    if (same < length)
        xk_note("RtlCompareMemoryUlong: no memory %" PRIu32 " bytes after 0x%08" PRIX32 ", all equal up to there", same, source);
    else
        call->ret = same;
}

/* ---- Dates: days are counted from January 1, 1601, the start of a 400-year round of the calendar ---- */

#define TIME_BYTES 8u
#define FIELDS_BYTES 16u
#define FIRST_YEAR 1601u
#define STEPS_PER_MS 10000u
#define MS_PER_DAY 86400000u

enum { YEAR, MONTH, DAY, HOUR, MINUTE, SECOND, MILLISECONDS, WEEKDAY, FIELD_COUNT };

static uint32_t month_days(uint32_t year, uint32_t month)
{
    static const uint8_t days[12] = { 31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31 };
    const int leap = year % 4 == 0 && (year % 100 != 0 || year % 400 == 0);
    return days[month - 1] + (month == 2 && leap ? 1u : 0u);
}

/* Takes as many whole `size`s out of *rest as fit, but at most `most`. */
static uint32_t take(uint32_t *rest, uint32_t size, uint32_t most)
{
    uint32_t count = *rest / size;
    if (count > most)
        count = most;
    *rest -= count * size;
    return count;
}

static void time_to_time_fields(XkCall *call)
{
    static const char name[] = "RtlTimeToTimeFields";
    const uint8_t *time_memory = reach(name, call->arg[0], TIME_BYTES);
    if (time_memory == NULL)
        return;
    const uint64_t time = read64(time_memory);
    uint8_t *fields_memory = reach(name, call->arg[1], FIELDS_BYTES);
    if (fields_memory == NULL)
        return;

    uint32_t field[FIELD_COUNT] = { 0 };
    if (time >> 63 == 0) { /* R12: a negative time gives zeros, which are no date */
        const uint64_t ms = time / STEPS_PER_MS;
        uint32_t day = (uint32_t)(ms / MS_PER_DAY), clock = (uint32_t)(ms % MS_PER_DAY);

        field[WEEKDAY] = (day + 1) % 7;
        field[HOUR] = clock / 3600000;
        field[MINUTE] = clock / 60000 % 60;
        field[SECOND] = clock / 1000 % 60;
        field[MILLISECONDS] = clock % 1000;

        /* The last century of a round and the last year of four can be a day longer than the others: hence the limits of 3. */
        uint32_t year = FIRST_YEAR + 400 * take(&day, 146097, UINT32_MAX);
        year += 100 * take(&day, 36524, 3);
        year += 4 * take(&day, 1461, UINT32_MAX);
        year += take(&day, 365, 3);
        uint32_t month = 1;
        while (day >= month_days(year, month))
            day -= month_days(year, month++);
        field[YEAR] = year;
        field[MONTH] = month;
        field[DAY] = day + 1;
    }
    for (size_t i = 0; i < FIELD_COUNT; i++)
        write16(fields_memory + 2 * i, field[i]);
}

static void time_fields_to_time(XkCall *call)
{
    static const char name[] = "RtlTimeFieldsToTime";
    const uint8_t *fields_memory = reach(name, call->arg[0], FIELDS_BYTES);
    if (fields_memory == NULL)
        return;

    /* Read without sign: a negative field turns into 32768 or more and fails its upper limit. */
    uint32_t field[FIELD_COUNT];
    for (size_t i = 0; i < FIELD_COUNT; i++)
        field[i] = read16(fields_memory + 2 * i);
    const uint32_t year = field[YEAR], month = field[MONTH];
    if (year < FIRST_YEAR || year > INT16_MAX || month < 1 || month > 12 || field[DAY] < 1
        || field[DAY] > month_days(year, month) || field[HOUR] > 23 || field[MINUTE] > 59 || field[SECOND] > 59
        || field[MILLISECONDS] > 999)
        return;

    const uint32_t past = year - FIRST_YEAR;
    uint32_t day = past * 365 + past / 4 - past / 100 + past / 400 + field[DAY] - 1;
    for (uint32_t m = 1; m < month; m++)
        day += month_days(year, m);
    const uint32_t clock = ((field[HOUR] * 60 + field[MINUTE]) * 60 + field[SECOND]) * 1000 + field[MILLISECONDS];

    uint8_t *time_memory = reach(name, call->arg[1], TIME_BYTES);
    if (time_memory == NULL)
        return;
    /* R15: unsigned, so late years simply end up with the top bit set. Year 32767 still fits in 64 bits. */
    write64(time_memory, ((uint64_t)day * MS_PER_DAY + clock) * STEPS_PER_MS);
    call->ret = 1;
}

/* ---- Status codes ---- */

typedef struct StatusLine {
    uint32_t status, error;
} StatusLine;

/* R16. The only place these numbers stand; searched from the front, so the order is free. Written by
 * make_status_table.py from the table of the note, which has the names too. */
static const StatusLine status_table[] = {
    { 0x00000000, 0u }, { 0x00000080, 128u }, { 0x000000C0, 737u }, { 0x00000101, 739u },
    { 0x00000102, 1460u }, { 0x00000103, 997u }, { 0x40000000, 698u }, { 0x40000024, 721u },
    { 0x40000005, 702u }, { 0x80000001, 2147483649u }, { 0x80000002, 998u }, { 0x80000003, 2147483651u },
    { 0x80000004, 2147483652u }, { 0x80000005, 234u }, { 0x80000006, 18u }, { 0x8000001A, 259u },
    { 0xC0000001, 31u }, { 0xC0000005, 998u }, { 0xC0000006, 999u }, { 0xC0000008, 6u },
    { 0xC000000D, 87u }, { 0xC0000010, 1u }, { 0xC0000011, 38u }, { 0xC0000017, 8u },
    { 0xC000001D, 3221225501u }, { 0xC0000021, 5u }, { 0xC0000022, 5u }, { 0xC0000023, 122u },
    { 0xC0000024, 6u }, { 0xC0000025, 3221225509u }, { 0xC0000026, 3221225510u }, { 0xC0000033, 123u },
    { 0xC0000034, 2u }, { 0xC0000035, 183u }, { 0xC000003A, 3u }, { 0xC0000043, 32u },
    { 0xC0000046, 288u }, { 0xC0000047, 298u }, { 0xC000004A, 156u }, { 0xC000008C, 3221225612u },
    { 0xC000008D, 3221225613u }, { 0xC000008E, 3221225614u }, { 0xC000008F, 3221225615u }, { 0xC0000090, 3221225616u },
    { 0xC0000091, 3221225617u }, { 0xC0000092, 3221225618u }, { 0xC0000093, 3221225619u }, { 0xC0000094, 3221225620u },
    { 0xC0000095, 534u }, { 0xC0000096, 3221225622u }, { 0xC000003C, 1117u }, { 0xC000007B, 193u },
    { 0xC000009A, 1450u }, { 0xC00000BA, 5u }, { 0xC00000EF, 87u }, { 0xC00000F0, 87u },
    { 0xC00000F1, 87u }, { 0xC00000F2, 87u }, { 0xC00000F3, 87u }, { 0xC00000F4, 87u },
    { 0xC00000F5, 87u }, { 0xC00000F6, 87u }, { 0xC00000F7, 87u }, { 0xC00000F8, 87u },
    { 0xC00000F9, 87u }, { 0xC00000FA, 87u }, { 0xC00000FD, 1001u }, { 0xC0000120, 995u },
    { 0xC000013A, 572u }, { 0xC0000156, 1381u }, { 0xC0000235, 6u }, { 0xC0050001, 317u },
    { 0xC0050002, 317u }, { 0x00000104, 741u }, { 0x00000105, 234u }, { 0x8000000A, 676u },
    { 0x8000000D, 299u }, { 0x8000000F, 21u }, { 0x80000010, 21u }, { 0x80000011, 170u },
    { 0x80000016, 1110u }, { 0x80000017, 677u }, { 0x8000001C, 1110u }, { 0x8000001D, 1111u },
    { 0x80000020, 679u }, { 0x80000022, 1104u }, { 0xC0000002, 1u }, { 0xC0000003, 87u },
    { 0xC0000004, 24u }, { 0xC0000009, 1001u }, { 0xC000000A, 193u }, { 0xC000000B, 87u },
    { 0xC000000C, 541u }, { 0xC000000E, 433u }, { 0xC000000F, 2u }, { 0xC0000012, 34u },
    { 0xC0000013, 21u }, { 0xC0000014, 1785u }, { 0xC0000015, 27u }, { 0xC0000018, 487u },
    { 0xC0000019, 487u }, { 0xC000001A, 87u }, { 0xC000001B, 87u }, { 0xC000001C, 1u },
    { 0xC000001E, 5u }, { 0xC000001F, 5u }, { 0xC0000020, 193u }, { 0xC0000028, 543u },
    { 0xC0000029, 544u }, { 0xC000002A, 158u }, { 0xC000002B, 3221225515u }, { 0xC000002C, 487u },
    { 0xC000002D, 487u }, { 0xC0000030, 87u }, { 0xC0000032, 1393u }, { 0xC0000039, 161u },
    { 0xC000003B, 161u }, { 0xC000003D, 1117u }, { 0xC000003E, 23u }, { 0xC000003F, 23u },
    { 0xC0000040, 8u }, { 0xC0000044, 1816u }, { 0xC0000045, 87u }, { 0xC0000049, 87u },
    { 0xC000004B, 5u }, { 0xC000004D, 87u }, { 0xC000004E, 87u }, { 0xC0000054, 33u },
    { 0xC0000055, 33u }, { 0xC0000056, 5u }, { 0xC000007E, 158u }, { 0xC000007F, 112u },
    { 0xC0000087, 14u }, { 0xC0000088, 487u }, { 0xC0000098, 1006u }, { 0xC0000099, 1344u },
    { 0xC000009C, 23u }, { 0xC000009D, 1167u }, { 0xC000009F, 487u }, { 0xC00000A0, 487u },
    { 0xC00000A2, 19u }, { 0xC00000A3, 21u }, { 0xC00000A9, 87u }, { 0xC00000AA, 549u },
    { 0xC00000AF, 1u }, { 0xC00000B5, 121u }, { 0xC00000B6, 38u }, { 0xC00000BB, 50u },
    { 0xC00000C0, 55u }, { 0xC00000C2, 57u }, { 0xC00000D4, 17u }, { 0xC00000D5, 5u },
    { 0xC00000D8, 554u }, { 0xC00000DB, 555u }, { 0xC00000E5, 1359u }, { 0xC00000E8, 1784u },
    { 0xC00000E9, 1117u }, { 0xC00000EA, 556u }, { 0xC00000EB, 557u }, { 0xC00000EC, 558u },
    { 0xC0000101, 145u }, { 0xC0000102, 1392u }, { 0xC0000103, 267u }, { 0xC0000106, 206u },
    { 0xC0000107, 2401u }, { 0xC000010A, 5u }, { 0xC000010E, 1056u }, { 0xC000011E, 1006u },
    { 0xC000011F, 4u }, { 0xC0000121, 5u }, { 0xC0000123, 5u }, { 0xC0000128, 6u },
    { 0xC0000129, 565u }, { 0xC000012A, 566u }, { 0xC000012D, 1455u }, { 0xC0000130, 193u },
    { 0xC0000138, 182u }, { 0xC0000139, 127u }, { 0xC000014F, 1005u }, { 0xC0000169, 1126u },
    { 0xC000016A, 1127u }, { 0xC000016B, 1128u }, { 0xC0000172, 1105u }, { 0xC0000173, 1106u },
    { 0xC0000174, 1107u }, { 0xC0000178, 1112u }, { 0xC0000182, 87u }, { 0xC0000183, 1117u },
    { 0xC0000184, 22u }, { 0xC0000185, 1117u }, { 0xC0000186, 1117u }, { 0xC0000191, 587u },
    { 0xC0000194, 1131u },
};

#define NOTED_CODES 16
static _Atomic uint32_t noted_code[NOTED_CODES]; /* R20: 0 is a free place */

/* True once for each of the first 16 different codes, whichever thread comes first. */
static int first_sight(uint32_t code)
{
    for (size_t i = 0; i < NOTED_CODES; i++) {
        uint32_t there = atomic_load(&noted_code[i]);
        if (there == 0 && atomic_compare_exchange_strong(&noted_code[i], &there, code))
            return 1;
        if (there == code) /* also when another thread took the place just now */
            return 0;
    }
    return 0;
}

static void nt_status_to_dos_error(XkCall *call)
{
    const uint32_t status = call->arg[0];
    const uint32_t upper = status >> 16;

    if ((status & UINT32_C(0x20000000)) != 0) { /* R17 */
        call->ret = status;
        return;
    }
    if (upper == 0x8007 || upper == 0xC007) { /* R18 */
        call->ret = status & 0xFFFF;
        return;
    }
    const uint32_t wanted = status >> 28 == 0xD ? status & ~UINT32_C(0x10000000) : status; /* R19 */
    for (size_t i = 0; i < sizeof status_table / sizeof status_table[0]; i++) {
        if (status_table[i].status == wanted) {
            call->ret = status_table[i].error;
            return;
        }
    }
    call->ret = 317;
    if (first_sight(status))
        xk_note("RtlNtStatusToDosError: no error number known for status 0x%08" PRIX32 ", answered 317", status);
}

/* ---- SHA-1 (FIPS 180-4) ---- */

#define BLOCK_BYTES 64u
#define DIGEST_BYTES 20u

typedef struct Sum {
    uint32_t state[5];
    uint64_t count;             /* bytes so far; the lowest 6 bits say how full the block is */
    uint8_t block[BLOCK_BYTES];
} Sum;

/* Where a Sum lies in the 116 bytes the game provides (R21). All of them have to exist; the last 24 stay untouched. */
enum { AT_STATE = 0, AT_COUNT = 20, AT_BLOCK = 28, CONTEXT_BYTES = 116 };

static uint32_t rotate_left(uint32_t value, unsigned bits)
{
    return value << bits | value >> (32 - bits);
}

static void sum_block(uint32_t state[5], const uint8_t *bytes)
{
    uint32_t w[80];
    for (size_t t = 0; t < 16; t++, bytes += 4)
        w[t] = (uint32_t)bytes[0] << 24 | (uint32_t)bytes[1] << 16 | (uint32_t)bytes[2] << 8 | bytes[3];
    for (size_t t = 16; t < 80; t++)
        w[t] = rotate_left(w[t - 3] ^ w[t - 8] ^ w[t - 14] ^ w[t - 16], 1);

    uint32_t a = state[0], b = state[1], c = state[2], d = state[3], e = state[4];
    for (size_t t = 0; t < 80; t++) {
        uint32_t mix;
        if (t < 20)
            mix = ((b & c) | (~b & d)) + UINT32_C(0x5A827999);
        else if (t < 40)
            mix = (b ^ c ^ d) + UINT32_C(0x6ED9EBA1);
        else if (t < 60)
            mix = ((b & c) | (b & d) | (c & d)) + UINT32_C(0x8F1BBCDC);
        else
            mix = (b ^ c ^ d) + UINT32_C(0xCA62C1D6);
        const uint32_t next = rotate_left(a, 5) + mix + e + w[t];
        e = d;
        d = c;
        c = rotate_left(b, 30);
        b = a;
        a = next;
    }
    state[0] += a;
    state[1] += b;
    state[2] += c;
    state[3] += d;
    state[4] += e;
}

static void sum_start(Sum *sum)
{
    static const Sum fresh = {
        { 0x67452301, 0xEFCDAB89, 0x98BADCFE, 0x10325476, 0xC3D2E1F0 }, 0, { 0 }
    };
    *sum = fresh;
}

static void sum_add(Sum *sum, const uint8_t *bytes, uint32_t length)
{
    const uint32_t used = (uint32_t)(sum->count % BLOCK_BYTES);
    if (length == 0)
        return;
    sum->count += length;
    if (used != 0) {
        const uint32_t room = BLOCK_BYTES - used, part = length < room ? length : room;
        memcpy(sum->block + used, bytes, part);
        if (part < room)
            return;
        sum_block(sum->state, sum->block);
        bytes += part;
        length -= part;
    }
    for (; length >= BLOCK_BYTES; bytes += BLOCK_BYTES, length -= BLOCK_BYTES)
        sum_block(sum->state, bytes);
    if (length != 0)
        memcpy(sum->block, bytes, length);
}

/* Afterwards the sum has an empty block and goes on from the result, should anyone add to it (R25). */
static void sum_finish(Sum *sum, uint8_t digest[DIGEST_BYTES])
{
    uint32_t used = (uint32_t)(sum->count % BLOCK_BYTES);
    const uint64_t bits = sum->count << 3;

    sum->block[used++] = 0x80;
    memset(sum->block + used, 0, BLOCK_BYTES - used);
    if (used > BLOCK_BYTES - 8) {
        sum_block(sum->state, sum->block);
        memset(sum->block, 0, BLOCK_BYTES);
    }
    for (unsigned i = 0; i < 8; i++)
        sum->block[BLOCK_BYTES - 1 - i] = (uint8_t)(bits >> 8 * i & 0xFF);
    sum_block(sum->state, sum->block);

    for (size_t i = 0; i < DIGEST_BYTES; i++)
        digest[i] = (uint8_t)(sum->state[i / 4] >> (24 - 8 * (i % 4)) & 0xFF);
    sum->count = 0;
    memset(sum->block, 0, BLOCK_BYTES);
}

static void sum_load(Sum *sum, const uint8_t *context)
{
    for (size_t i = 0; i < 5; i++)
        sum->state[i] = read32(context + AT_STATE + 4 * i);
    sum->count = read64(context + AT_COUNT);
    memcpy(sum->block, context + AT_BLOCK, BLOCK_BYTES);
}

static void sum_store(const Sum *sum, uint8_t *context)
{
    for (size_t i = 0; i < 5; i++)
        write32(context + AT_STATE + 4 * i, sum->state[i]);
    write64(context + AT_COUNT, sum->count);
    memcpy(context + AT_BLOCK, sum->block, BLOCK_BYTES);
}

static void sha_init(XkCall *call)
{
    Sum sum;
    uint8_t *context = reach("XcSHAInit", call->arg[0], CONTEXT_BYTES);
    if (context == NULL)
        return;
    sum_start(&sum);
    sum_store(&sum, context);
}

static void sha_update(XkCall *call)
{
    static const char name[] = "XcSHAUpdate";
    const uint32_t length = call->arg[2];
    Sum sum;

    if (length == 0) /* R23: nothing to read, nothing to change */
        return;
    uint8_t *context = reach(name, call->arg[0], CONTEXT_BYTES);
    if (context == NULL)
        return;
    const uint8_t *input = reach(name, call->arg[1], length);
    if (input == NULL)
        return;
    sum_load(&sum, context);
    sum_add(&sum, input, length);
    sum_store(&sum, context);
}

static void sha_final(XkCall *call)
{
    static const char name[] = "XcSHAFinal";
    Sum sum;
    uint8_t result[DIGEST_BYTES];

    uint8_t *context = reach(name, call->arg[0], CONTEXT_BYTES);
    if (context == NULL)
        return;
    uint8_t *digest = reach(name, call->arg[1], DIGEST_BYTES);
    if (digest == NULL)
        return;
    sum_load(&sum, context);
    sum_finish(&sum, result);
    sum_store(&sum, context);
    memcpy(digest, result, DIGEST_BYTES);
}

static void hmac(XkCall *call)
{
    static const char name[] = "XcHMAC";
    const uint32_t key_length = call->arg[1] < BLOCK_BYTES ? call->arg[1] : BLOCK_BYTES; /* R27 */
    const uint32_t length = call->arg[3], length2 = call->arg[5];
    const uint8_t *key = NULL, *input = NULL, *input2 = NULL;

    /* R28: a part of length 0 has no memory. */
    if (key_length != 0 && (key = reach(name, call->arg[0], key_length)) == NULL)
        return;
    if (length != 0 && (input = reach(name, call->arg[2], length)) == NULL)
        return;
    if (length2 != 0 && (input2 = reach(name, call->arg[4], length2)) == NULL)
        return;
    uint8_t *digest = reach(name, call->arg[6], DIGEST_BYTES);
    if (digest == NULL)
        return;

    uint8_t inner_key[BLOCK_BYTES], outer_key[BLOCK_BYTES], result[DIGEST_BYTES];
    for (uint32_t i = 0; i < BLOCK_BYTES; i++) {
        const uint8_t k = i < key_length ? key[i] : 0;
        inner_key[i] = k ^ 0x36;
        outer_key[i] = k ^ 0x5C;
    }
    Sum sum;
    sum_start(&sum);
    sum_add(&sum, inner_key, BLOCK_BYTES);
    sum_add(&sum, input, length);
    sum_add(&sum, input2, length2);
    sum_finish(&sum, result);
    sum_start(&sum);
    sum_add(&sum, outer_key, BLOCK_BYTES);
    sum_add(&sum, result, DIGEST_BYTES);
    sum_finish(&sum, result);
    memcpy(digest, result, DIGEST_BYTES);
}

/* ---- What the program sees, sorted by number ---- */

const XkEntry xk_group1[] = {
    { 269, 12, "RtlCompareMemoryUlong", compare_memory_ulong },
    { 279, 12, "RtlEqualString", equal_string },
    { 289, 8, "RtlInitAnsiString", init_ansi_string },
    { 301, 4, "RtlNtStatusToDosError", nt_status_to_dos_error },
    { 304, 8, "RtlTimeFieldsToTime", time_fields_to_time },
    { 305, 8, "RtlTimeToTimeFields", time_to_time_fields },
    { 335, 4, "XcSHAInit", sha_init },
    { 336, 12, "XcSHAUpdate", sha_update },
    { 337, 8, "XcSHAFinal", sha_final },
    { 340, 28, "XcHMAC", hmac },
};
const unsigned xk_group1_count = sizeof xk_group1 / sizeof xk_group1[0];
