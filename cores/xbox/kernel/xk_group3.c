/* SPDX-License-Identifier: MIT
 * Copyright (c) 2026 RecompArch contributors
 *
 * What the original Xbox says about itself: nine data exports and ExQueryNonVolatileSetting.
 * The rule numbers (R1 to R28) are those of NOTE.md. Keys and settings are never logged. */
#include "xk_group3.h"

#include <stdatomic.h>
#include <stddef.h>
#include <string.h>

/* ---- Small helpers ---- */

static void put16(uint8_t *to, uint32_t value)
{
    to[0] = (uint8_t)(value & 0xFFu);
    to[1] = (uint8_t)((value >> 8) & 0xFFu);
}

static void put32(uint8_t *to, uint32_t value)
{
    put16(to, value & 0xFFFFu);
    put16(to + 2, value >> 16);
}

/* The place a data export is written to; one log line if it doesn't exist. */
static uint8_t *export_memory(uint32_t address, uint32_t bytes, const char *name)
{
    uint8_t *memory = xk_mem(address, bytes);
    if (memory == NULL)
        xk_note("%s: its memory doesn't exist", name);
    return memory;
}

/* ---- The settings: one table, one row per line of NOTE.md section 5 ---- */

#define BLOCK_BYTES 256u

enum { TYPE_BYTES = 3, TYPE_NUMBER = 4 }; /* what R21 tells the game */

typedef struct Setting {
    uint32_t index;
    uint16_t size;
    uint8_t place;     /* first byte in the block */
    uint8_t type;
    uint32_t number;   /* default of a TYPE_NUMBER row */
    uint8_t bytes[16]; /* default of a TYPE_BYTES row; the rest of the setting is zero */
} Setting;

#define NUMBER(index, place, standard) { index, 4, place, TYPE_NUMBER, standard, { 0 } }
#define BYTES(index, size, place, ...) { index, size, place, TYPE_BYTES, 0, { __VA_ARGS__ } }

static const Setting settings[] = {
    NUMBER(0x0000, 0x64, 0),                      /* time zone: minutes to take away from Greenwich time */
    BYTES (0x0001, 4, 0x68, 'G', 'M', 'T', 0),    /* its name in winter */
    BYTES (0x0002, 4, 0x78, 0),                   /* start of winter time: month, which one, weekday, hour */
    NUMBER(0x0003, 0x88, 0),                      /* further minutes in winter */
    BYTES (0x0004, 4, 0x6C, 'G', 'M', 'T', 0),    /* the same three for summer */
    BYTES (0x0005, 4, 0x7C, 0),
    NUMBER(0x0006, 0x8C, 0),
    NUMBER(0x0007, 0x90, 1),                      /* language: English */
    NUMBER(0x0008, 0x94, 0),                      /* picture */
    NUMBER(0x0009, 0x98, 0),                      /* sound */
    NUMBER(0x000A, 0x9C, 0),                      /* parental control: games */
    NUMBER(0x000B, 0xA0, 0),                      /* parental control: password */
    NUMBER(0x000C, 0xA4, 0),                      /* parental control: films */
    NUMBER(0x000D, 0xA8, 0),                      /* network: own address */
    NUMBER(0x000E, 0xAC, 0),                      /* network: name server */
    NUMBER(0x000F, 0xB0, 0),                      /* network: gateway */
    NUMBER(0x0010, 0xB4, 0),                      /* network: subnet */
    NUMBER(0x0011, 0xB8, 2),                      /* various: no change between summer and winter time */
    NUMBER(0x0012, 0xBC, 0),                      /* DVD region of films */
    BYTES (0x00FF, 96, 0x60, 0),                  /* the user's part */
    BYTES (0x0100, 12, 0x34, '0', '0', '0', '0', '0', '0', '0', '0', '0', '0', '0', '0'), /* serial number */
    BYTES (0x0101, 6, 0x40, 0x02, 0, 0, 0, 0, 1), /* network card: an address no maker owns */
    BYTES (0x0102, 16, 0x48, 0),                  /* online key */
    NUMBER(0x0103, 0x58, 0x00400100),             /* picture standard: NTSC America */
    NUMBER(0x0104, 0x2C, 1),                      /* region of games: North America */
    BYTES (0x01FF, 48, 0x30, 0),                  /* the maker's part */
    BYTES (0xFFFE, 48, 0x00, 0),                  /* the locked part */
    BYTES (0xFFFF, BLOCK_BYTES, 0x00, 0),         /* everything */
};

#define SETTINGS_COUNT (sizeof settings / sizeof settings[0])

static const Setting *find_setting(uint32_t index)
{
    for (size_t i = 0; i < SETTINGS_COUNT; i++)
        if (settings[i].index == index)
            return &settings[i];
    return NULL;
}

/* R28. Rows for whole parts lie over other rows, so a zero byte never overwrites anything here. */
void xk_group3_default_settings(uint8_t block[256])
{
    memset(block, 0, BLOCK_BYTES);
    for (size_t i = 0; i < SETTINGS_COUNT; i++) {
        const Setting *row = &settings[i];
        uint8_t *to = block + row->place;
        if (row->type == TYPE_NUMBER) {
            put32(to, row->number);
            continue;
        }
        for (size_t k = 0; k < sizeof row->bytes && k < row->size; k++)
            if (row->bytes[k] != 0)
                to[k] = row->bytes[k];
    }
}

/* ---- 24: ExQueryNonVolatileSetting ---- */

#define STATUS_DONE       0x00000000u
#define STATUS_TOO_SMALL  0xC0000023u /* R23 */
#define STATUS_NO_SETTING 0xC0000034u /* R22 */

/* R22: a log line for each of the first 16 different unknown indexes. A place holds index + TAKEN, 0 means free. The places
 * fill in order and never change again, so threads with the same index meet at the same place. */
#define UNKNOWN_KEPT 16u
#define TAKEN ((uint_least64_t)1 << 32)

static atomic_uint_least64_t unknown_noted[UNKNOWN_KEPT];

static void note_unknown_once(uint32_t index)
{
    const uint_least64_t mine = TAKEN + index;
    for (size_t i = 0; i < UNKNOWN_KEPT; i++) {
        uint_least64_t there = 0;
        if (atomic_compare_exchange_strong(&unknown_noted[i], &there, mine)) {
            xk_note("ExQueryNonVolatileSetting: unknown setting 0x%04X", (unsigned)index);
            return;
        }
        if (there == mine)
            return;
    }
}

static void note_missing(const char *argument, uint32_t index)
{
    xk_note("ExQueryNonVolatileSetting: the memory for %s doesn't exist (setting 0x%04X)", argument, (unsigned)index);
}

static void query_setting(XkCall *call)
{
    const uint32_t index = call->arg[0];
    const uint32_t type_address = call->arg[1];
    const uint32_t value_address = call->arg[2];
    const uint32_t value_length = call->arg[3];
    const uint32_t length_address = call->arg[4];

    const Setting *setting = find_setting(index);
    if (setting == NULL) {
        note_unknown_once(index);
        call->ret = STATUS_NO_SETTING;
        return;
    }

    /* Every address this call will write to is checked before the first write. */
    const uint32_t size = setting->size;
    const int fits = value_length >= size;
    uint8_t *type = NULL;
    uint8_t *value = NULL;
    uint8_t *length = NULL;
    if (type_address != 0 && (type = xk_mem(type_address, 4)) == NULL) {
        note_missing("Type", index);
        return;
    }
    if (fits && (value_address == 0 || (value = xk_mem(value_address, size)) == NULL)) {
        note_missing("Value", index);
        return;
    }
    if (length_address != 0 && (length = xk_mem(length_address, 4)) == NULL) {
        note_missing("ResultLength", index);
        return;
    }

    if (value != NULL) {
        uint8_t block[BLOCK_BYTES];
        xk_settings_read(block); /* R26: once per call */
        memcpy(value, block + setting->place, size);
    }
    if (type != NULL)
        put32(type, setting->type);
    if (length != NULL)
        put32(length, size);
    call->ret = fits ? STATUS_DONE : STATUS_TOO_SMALL;
}

/* ---- The data exports ---- */

/* An export that is one 32-bit number. */
static void fill_number(uint32_t address, uint32_t number, const char *name)
{
    uint8_t *to = export_memory(address, 4, name);
    if (to != NULL)
        put32(to, number);
}

/* An export that is keys, one behind the other (R8). */
static void fill_keys(uint32_t address, const uint8_t *keys, uint32_t bytes, const char *name)
{
    uint8_t *to = export_memory(address, bytes, name);
    if (to != NULL)
        memcpy(to, keys, bytes);
}

/* 40, R5 */
static void fill_cache_partitions(uint32_t address)
{
    fill_number(address, xk_console()->cache_partitions, "HalDiskCachePartitionCount");
}

/* 322, R6 and R7 */
static void fill_hardware_info(uint32_t address)
{
    const XkConsole *console = xk_console();
    const int developer = (console->hardware_flags & 0x2u) != 0;
    const int arcade = (console->hardware_flags & 0x8u) != 0;
    uint8_t *to = export_memory(address, 8, "XboxHardwareInfo");
    if (to == NULL)
        return;
    if (developer || arcade)
        xk_note("XboxHardwareInfo: flags no console from the shop has:%s%s",
                developer ? " 0x2 (developer's kernel)" : "", arcade ? " 0x8 (arcade machine)" : "");
    put32(to, console->hardware_flags);
    to[4] = console->graphics_revision;
    to[5] = console->media_revision;
    put16(to + 6, 0);
}

/* 323 */
static void fill_hd_key(uint32_t address)
{
    fill_keys(address, xk_console()->hd_key, 16, "XboxHDKey");
}

/* 324, R9 */
static void fill_kernel_version(uint32_t address)
{
    const XkConsole *console = xk_console();
    uint8_t *to = export_memory(address, 8, "XboxKrnlVersion");
    if (to == NULL)
        return;
    for (size_t i = 0; i < 4; i++)
        put16(to + 2 * i, console->kernel_version[i]);
}

/* 325 */
static void fill_signature_key(uint32_t address)
{
    fill_keys(address, xk_console()->signature_key, 16, "XboxSignatureKey");
}

/* 326, R10 to R13 */
#define PATH_MOST 511u
#define STRING_HEAD 8u /* Length, MaximumLength, Buffer */

/* What is wrong with the path, NULL if nothing. *length is its length if nothing is wrong. */
static const char *path_fault(const char *path, uint32_t *length)
{
    static const char start[] = "\\Device\\";
    const uint32_t start_length = (uint32_t)(sizeof start - 1);
    uint32_t count = 0;

    if (path == NULL)
        return "there is none";
    while (count <= PATH_MOST && path[count] != 0)
        count++;
    if (count == 0)
        return "it is empty";
    if (count > PATH_MOST)
        return "it is longer than 511 characters";
    if (count < start_length || memcmp(path, start, start_length) != 0)
        return "it doesn't begin with \\Device\\";
    if (count == start_length || path[start_length] == '\\')
        return "the device has no name";
    /* From here on a last backslash inside `start` means that none follows the device's name. */
    const char *last = strrchr(path, '\\');
    if (last < path + start_length || last[1] == 0)
        return "there is no file name";
    *length = count;
    return NULL;
}

static void fill_image_file_name(uint32_t address)
{
    static const char replacement[] = "\\Device\\CdRom0\\default.xbe";
    const char *path = xk_console()->program_path;
    uint32_t length = 0;
    const char *fault = path_fault(path, &length);
    if (fault != NULL) {
        path = replacement;
        length = (uint32_t)(sizeof replacement - 1);
    }

    uint8_t *to = export_memory(address, STRING_HEAD + length + 1, "XeImageFileName");
    if (to == NULL)
        return;
    if (fault != NULL)
        xk_note("XeImageFileName: the program's path can't be used, %s; %s instead", fault, replacement);
    put16(to, length);
    put16(to + 2, length + 1);
    put32(to + 4, address + STRING_HEAD);
    memcpy(to + STRING_HEAD, path, length + 1);
}

/* 354 */
static void fill_alternate_keys(uint32_t address)
{
    const XkConsole *console = xk_console();
    fill_keys(address, &console->alternate_keys[0][0], sizeof console->alternate_keys, "XboxAlternateSignatureKeys");
}

/* 356, R14. The video functions number the cables differently; this is the system management chip's number (R15). */
static void fill_video_cable(uint32_t address)
{
    fill_number(address, xk_console()->video_cable, "HalBootSMCVideoMode");
}

/* 357, R16 and R17 */
#define CHANNEL_BYTES 264u
#define CHANNEL_QUEUE 40u /* the two links of the waiting line */

static void fill_channel(uint32_t address)
{
    uint8_t *to = export_memory(address, CHANNEL_BYTES, "IdexChannelObject");
    if (to == NULL)
        return;
    memset(to, 0, CHANNEL_BYTES);
    put32(to + CHANNEL_QUEUE, address + CHANNEL_QUEUE);
    put32(to + CHANNEL_QUEUE + 4, address + CHANNEL_QUEUE);
}

/* ---- The two lists, sorted by number ---- */

const XkEntry xk_group3[] = {
    { 24, 20, "ExQueryNonVolatileSetting", query_setting },
};
const unsigned xk_group3_count = (unsigned)(sizeof xk_group3 / sizeof xk_group3[0]);

const XkData xk_group3_data[] = {
    { 40, 4, "HalDiskCachePartitionCount", fill_cache_partitions },
    { 322, 8, "XboxHardwareInfo", fill_hardware_info },
    { 323, 16, "XboxHDKey", fill_hd_key },
    { 324, 8, "XboxKrnlVersion", fill_kernel_version },
    { 325, 16, "XboxSignatureKey", fill_signature_key },
    { 326, STRING_HEAD + PATH_MOST + 1, "XeImageFileName", fill_image_file_name },
    { 354, 256, "XboxAlternateSignatureKeys", fill_alternate_keys },
    { 356, 4, "HalBootSMCVideoMode", fill_video_cable },
    { 357, CHANNEL_BYTES, "IdexChannelObject", fill_channel },
};
const unsigned xk_group3_data_count = (unsigned)(sizeof xk_group3_data / sizeof xk_group3_data[0]);
