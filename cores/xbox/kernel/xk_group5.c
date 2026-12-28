/* SPDX-License-Identifier: MIT
 * Copyright (c) 2026 RecompArch contributors
 *
 * Video output and the settings of the devices on the console's bus: kernel functions 1, 2, 3, 4 and 46.
 * R1 to R30 are the numbered rules of NOTE.md, those with a letter are from ROUND-2.md. DESIGN.md explains why there is no lock.
 * The licence text for the table of picture modes is in NXDK-MIT.txt. */
#include "xk_group5.h"

#include <stdatomic.h>
#include <stdbool.h>
#include <stddef.h>
#include <string.h>

/* Interrupt code may run on top of a thread that is inside one of these functions, so a hidden lock would hang. */
_Static_assert(ATOMIC_INT_LOCK_FREE == 2, "32-bit atomics must work without a lock");
_Static_assert(ATOMIC_LLONG_LOCK_FREE == 2, "64-bit atomics must work without a lock");

#define COUNT_OF(list) (sizeof(list) / sizeof((list)[0]))

/* ---- The log (R30) ---- */

/* Kinds of lines that have a single place. */
enum {
    KIND_BASE_OPTION,   /* 2: RegisterBase */
    KIND_BASE_MODE,     /* 3: RegisterBase */
    KIND_RESULT,        /* 2: memory of Result missing */
    KIND_MODE,          /* 3: DisplayMode */
    KIND_FORMAT,        /* 3: SourceColorFormat */
    KIND_BUFFER,        /* 46: memory of Buffer missing */
    KIND_LENGTH,        /* 46: Length above 256 */
    KIND_BEYOND,        /* 46: beyond byte 255 */
    KIND_COUNT
};

static const char *const kind_text[KIND_COUNT] = {
    [KIND_BASE_OPTION] = "AvSendTVEncoderOption: other RegisterBase",
    [KIND_BASE_MODE] = "AvSetDisplayMode: other RegisterBase",
    [KIND_RESULT] = "AvSendTVEncoderOption: Result where no memory is",
    [KIND_MODE] = "AvSetDisplayMode: unknown DisplayMode",
    [KIND_FORMAT] = "AvSetDisplayMode: unknown SourceColorFormat",
    [KIND_BUFFER] = "HalReadWritePCISpace: Buffer where no memory is",
    [KIND_LENGTH] = "HalReadWritePCISpace: Length above 256",
    [KIND_BEYOND] = "HalReadWritePCISpace: beyond byte 255",
};

static _Atomic uint64_t kind_seen[KIND_COUNT];

/* Options that games use, though nobody knows what they mean: no line at the call, but always a total (R20a). */
static _Atomic uint64_t option_15_seen;
static _Atomic uint64_t option_16_seen;

/* Counts, and says whether this was the first time. 64 bits: they never come round to 0 again. */
static bool first_time(_Atomic uint64_t *counter)
{
    return atomic_fetch_add(counter, 1) == 0;
}

/* Kinds of lines where each of the first few places counts as a kind of its own. */
typedef struct Place {
    _Atomic uint64_t key; /* 0: free */
    _Atomic uint64_t seen;
} Place;

#define MAX_OPTIONS 32u /* R20 */
#define MAX_MISSING 16u /* R24 */
#define MAX_UNKNOWN 32u /* R26 */

static Place option_place[MAX_OPTIONS];
static Place missing_place[MAX_MISSING];
static Place unknown_place[MAX_UNKNOWN];
static _Atomic uint64_t option_further;
static _Atomic uint64_t missing_further;
static _Atomic uint64_t unknown_further;

#define PLACE_USED (UINT64_C(1) << 63) /* makes every key differ from 0 */

typedef enum Seen { SEEN_BEFORE, SEEN_FIRST, SEEN_FIRST_FURTHER } Seen;

/* A key goes into the first free slot. Slots never become free again, so no key can stand in two of them. */
static Seen count_place(Place *list, size_t size, _Atomic uint64_t *further, uint64_t key)
{
    key |= PLACE_USED;
    for (size_t i = 0; i < size; i++) {
        uint64_t found = atomic_load(&list[i].key);
        if (found == 0 && atomic_compare_exchange_strong(&list[i].key, &found, key)) {
            found = key;
        }
        /* If another thread was faster, `found` is now its key. */
        if (found == key) {
            return first_time(&list[i].seen) ? SEEN_FIRST : SEEN_BEFORE;
        }
    }
    return first_time(further) ? SEEN_FIRST_FURTHER : SEEN_BEFORE;
}

/* ---- The kept picture (R1, R2) ---- */

static _Atomic uint32_t kept_picture;

void xk_group5_start(uint32_t saved_picture)
{
    atomic_store(&kept_picture, saved_picture);
}

static void av_get_saved_data_address(XkCall *call)
{
    call->ret = atomic_load(&kept_picture);
}

static void av_set_saved_data_address(XkCall *call)
{
    atomic_store(&kept_picture, call->arg[0]);
}

/* ---- Picture modes ---- */

/* R5a: games give the graphics chip's address or 0. Nothing depends on it. */
static bool ordinary_base(uint32_t base)
{
    return base == 0xFD000000u || base == 0;
}

typedef struct Mode {
    uint32_t number;
    uint16_t width;
    uint16_t height;
    uint8_t rate;
    uint8_t interlaced;
} Mode;

/* The mode numbers and their sizes come from nxdk, lib/hal/video.c, MIT licence.
 * Copyright 2005 Robin Mulloy; 2006 Tom Burns, Guillaume Lamonoca, Richard Osborne; 2017-2020 Jannik Vogel;
 * 2019 Lucas Jansson; 2021 Kosmas Raptis, GXTX, Stefan Schmidt; 2022 Ryan Wendland */
static const Mode modes[] = {
    /* standard cable, RF unit, S-Video */
    {0x44030307u, 640, 480, 50, 1},
    {0x44040408u, 720, 480, 50, 1},
    {0x0401010Bu, 640, 480, 60, 1},
    {0x0402020Cu, 720, 480, 60, 1},
    {0x04010101u, 640, 480, 60, 1},
    {0x04020202u, 720, 480, 60, 1},
    {0x04010103u, 640, 480, 60, 1},
    {0x04020204u, 720, 480, 60, 1},
    /* SCART */
    {0x60030307u, 640, 480, 50, 1},
    {0x60040408u, 720, 480, 50, 1},
    {0x2001010Bu, 640, 480, 60, 1},
    {0x2002020Cu, 720, 480, 60, 1},
    {0x20010101u, 640, 480, 60, 1},
    {0x20020202u, 720, 480, 60, 1},
    {0x20010103u, 640, 480, 60, 1},
    {0x20020204u, 720, 480, 60, 1},
    /* HDTV */
    {0x48030314u, 640, 480, 50, 1},
    {0x48040415u, 720, 480, 50, 1},
    {0x08010119u, 640, 480, 60, 1},
    {0x0802021Au, 720, 480, 60, 1},
    {0x0801010Du, 640, 480, 60, 1},
    {0x0802020Eu, 720, 480, 60, 1},
    {0x88070701u, 640, 480, 60, 0},
    {0x88080801u, 720, 480, 60, 0},
    {0x880B0A02u, 1280, 720, 60, 0},
    {0x880E0C03u, 1920, 1080, 60, 1},
    /* VGA */
    {0xC0060601u, 640, 480, 60, 0},
    {0xC0030303u, 800, 600, 60, 0},
    {0xC0040404u, 1024, 768, 60, 0},

    /* Not from nxdk: seen in a game, with 2560 bytes per line in 32 bits. HDTV; 480 lines and half pictures are assumed (R7a). */
    {0x080F0D12u, 640, 480, 60, 1},
};

/* The number's own row, so that each row can be changed by itself. Without one, the first row with the same upper half (R9). */
static const Mode *find_mode(uint32_t number)
{
    const Mode *similar = NULL;
    for (size_t i = 0; i < COUNT_OF(modes); i++) {
        if (modes[i].number == number) {
            return &modes[i];
        }
        if (similar == NULL && modes[i].number >> 16 == number >> 16) {
            similar = &modes[i];
        }
    }
    return similar;
}

/* arg: RegisterBase, Step, DisplayMode, SourceColorFormat, Pitch, FrameBuffer. Step isn't used (R3). */
static void av_set_display_mode(XkCall *call)
{
    const uint32_t base = call->arg[0];
    const uint32_t number = call->arg[2];
    const uint32_t format = call->arg[3];
    const uint32_t pitch = call->arg[4];
    XkVideoMode mode;
    uint32_t bytes_per_point;

    if (!ordinary_base(base) && first_time(&kind_seen[KIND_BASE_MODE])) {
        xk_note("AvSetDisplayMode: RegisterBase is 0x%08X", (unsigned)base);
    }

    memset(&mode, 0, sizeof mode);
    mode.number = number;
    mode.format = format;
    mode.picture = call->arg[5] & 0x7FFFFFFFu; /* R6 */

    const Mode *row = find_mode(number);
    if (row != NULL) {
        mode.known = 1;
        mode.width = row->width;
        mode.height = row->height;
        mode.rate = row->rate;
        mode.interlaced = row->interlaced;
    } else { /* R10 */
        if (first_time(&kind_seen[KIND_MODE])) {
            xk_note("AvSetDisplayMode: DisplayMode 0x%08X isn't known", (unsigned)number);
        }
        mode.known = 0;
        mode.width = 640;
        mode.height = 480;
        mode.rate = 60;
        mode.interlaced = 1;
    }

    switch (format) { /* R11, R11a */
    case 0x10:
    case 0x1C:
        mode.bits = 15;
        bytes_per_point = 2;
        break;
    case 0x11:
        mode.bits = 16;
        bytes_per_point = 2;
        break;
    case 0x12:
    case 0x1E:
        mode.bits = 32;
        bytes_per_point = 4;
        break;
    default: /* R12 */
        if (first_time(&kind_seen[KIND_FORMAT])) {
            xk_note("AvSetDisplayMode: SourceColorFormat 0x%X isn't known", (unsigned)format);
        }
        bytes_per_point = pitch >= 4 * mode.width ? 4 : 2;
        mode.bits = 8 * bytes_per_point;
        break;
    }
    mode.pitch = pitch != 0 ? pitch : mode.width * bytes_per_point; /* R13 */

    xk_show_mode(&mode);
    call->ret = 0; /* R3: no further step */
}

/* ---- Options of the television chip ---- */

enum {
    OPTION_SETTINGS = 6,
    OPTION_PICTURE_OFF = 9,
    OPTION_FLICKER = 11,
    OPTION_SOFT = 14,
    OPTION_15 = 15, /* meaning unknown */
    OPTION_16 = 16  /* meaning unknown */
};

/* R16: from the system chip's counting of the cables to the one that games know. */
static uint32_t cable_for_game(uint32_t cable)
{
    static const uint8_t table[] = {
        3, /* SCART */
        4, /* HDTV */
        5, /* VGA */
        2, /* RF unit */
        6, /* S-Video */
        0, /* not defined */
        1, /* standard */
        0, /* none */
    };
    return cable < COUNT_OF(table) ? table[cable] : 0;
}

static uint32_t video_answer(void)
{
    uint32_t region = 0;
    uint32_t flags = 0;
    uint32_t cable = 0;
    xk_video_settings(&region, &flags, &cable);
    return (region & 0x00C0FF00u) | (flags & 0x005F0000u) | cable_for_game(cable);
}

static void store_u32(uint8_t *to, uint32_t value)
{
    to[0] = (uint8_t)(value & 0xFFu);
    to[1] = (uint8_t)(value >> 8 & 0xFFu);
    to[2] = (uint8_t)(value >> 16 & 0xFFu);
    to[3] = (uint8_t)(value >> 24);
}

static void note_option(uint32_t option, uint32_t param)
{
    switch (count_place(option_place, MAX_OPTIONS, &option_further, option)) {
    case SEEN_FIRST:
        xk_note("AvSendTVEncoderOption: option %u isn't known, Param 0x%X", (unsigned)option, (unsigned)param);
        break;
    case SEEN_FIRST_FURTHER:
        xk_note("AvSendTVEncoderOption: more than %u unknown options; option %u, Param 0x%X, and all further ones "
                "are only counted",
                MAX_OPTIONS, (unsigned)option, (unsigned)param);
        break;
    case SEEN_BEFORE:
        break;
    }
}

/* arg: RegisterBase, Option, Param, Result. */
static void av_send_tv_encoder_option(XkCall *call)
{
    const uint32_t base = call->arg[0];
    const uint32_t option = call->arg[1];
    const uint32_t param = call->arg[2];
    const uint32_t result = call->arg[3];

    if (!ordinary_base(base) && first_time(&kind_seen[KIND_BASE_OPTION])) {
        xk_note("AvSendTVEncoderOption: RegisterBase is 0x%08X", (unsigned)base);
    }

    switch (option) { /* all 32 bits count (R20b) */
    case OPTION_PICTURE_OFF: /* R17 */
        xk_show_picture(param == 0);
        return;
    case OPTION_FLICKER: /* R18 */
        xk_show_filter(option, param & 7u);
        return;
    case OPTION_SOFT:
        xk_show_filter(option, param);
        return;
    default:
        break;
    }

    /* The settings, or an option nobody described: both answer with 4 bytes, if there is somewhere to put them. */
    uint8_t *answer = NULL;
    if (result != 0) {
        answer = xk_mem(result, 4);
        if (answer == NULL) {
            if (first_time(&kind_seen[KIND_RESULT])) {
                xk_note("AvSendTVEncoderOption: no memory at Result 0x%08X, option %u", (unsigned)result,
                        (unsigned)option);
            }
            return;
        }
    }
    switch (option) {
    case OPTION_SETTINGS:
        break;
    case OPTION_15: /* R20a */
        atomic_fetch_add(&option_15_seen, 1);
        break;
    case OPTION_16:
        atomic_fetch_add(&option_16_seen, 1);
        break;
    default:
        note_option(option, param); /* R20 */
        break;
    }
    if (answer != NULL) {
        store_u32(answer, option == OPTION_SETTINGS ? video_answer() : 0);
    }
}

/* ---- Settings of the devices on the bus ---- */

#define SPACE_BYTES 256u
#define SPACE_WORDS (SPACE_BYTES / 4u)

typedef struct Setting {
    uint8_t at; /* byte; a multiple of 4 */
    bool fixed; /* a write doesn't change it */
    uint32_t value;
} Setting;

#define RO(at, value) {at, true, value}  /* can only be read (R25, R25a) */
#define RW(at, value) {at, false, value} /* can be written */

typedef struct Device {
    uint8_t bus;
    uint8_t device;
    uint8_t function;
    Setting set[14]; /* the first is always the one at 0; a later one at 0 ends the list */
} Device;

/* R25 to R29. A 0 that stands here is known to be 0; what doesn't stand here is 0 too, but nobody knows whether it should be (R26). */
static const Device devices[] = {
    /* bridge to the processor */
    {0, 0, 0,
     {RO(0, 0x02A510DEu), RW(4, 0x00100006u), RO(8, 0x060000A1u), RW(12, 0x00800000u), RW(16, 0x40000008u), RW(60, 0)}},
    /* memory; at 108 the processor's speed (R28) */
    {0, 0, 3,
     {RO(0, 0x02A610DEu), RW(4, 0x00200000u), RO(8, 0x050000A1u), RW(12, 0x00800000u), RW(60, 0), RW(108, 0x01230801u)}},
    /* bridge to old devices */
    {0, 1, 0,
     {RO(0, 0x01B210DEu), RW(4, 0x00B0000Fu), RO(8, 0x060100B2u), RW(12, 0x00800000u), RW(16, 0x00008001u), RW(60, 0)}},
    /* system bus */
    {0, 1, 1,
     {RO(0, 0x01B410DEu), RW(4, 0x00B00001u), RO(8, 0x0C0500B1u), RW(12, 0x00800000u), RW(16, 0x00000001u),
      RW(20, 0x0000C001u), RW(24, 0x0000C201u), RW(60, 0x01030100u)}},
    /* USB */
    {0, 2, 0, {RO(0, 0x01C210DEu), RW(4, 0x00B00006u), RO(8, 0x0C0310B1u), RW(12, 0), RW(16, 0xFED00000u), RW(60, 0x01030101u)}},
    /* USB */
    {0, 3, 0, {RO(0, 0x01C210DEu), RW(4, 0x00B00006u), RO(8, 0x0C0310B1u), RW(12, 0), RW(16, 0xFED08000u), RW(60, 0x01030109u)}},
    /* network */
    {0, 4, 0,
     {RO(0, 0x01C310DEu), RW(4, 0x00B00007u), RO(8, 0x020000B1u), RW(12, 0), RW(16, 0xFEF00000u), RW(20, 0x0000E001u),
      RW(60, 0x14010104u)}},
    /* sound chip */
    {0, 5, 0, {RO(0, 0x01B010DEu), RW(4, 0x00B00006u), RO(8, 0x040100B1u), RW(12, 0), RW(16, 0xFE800000u), RW(60, 0x0C010105u)}},
    /* sound output */
    {0, 6, 0,
     {RO(0, 0x01B110DEu), RW(4, 0x00B00007u), RO(8, 0x040100B1u), RW(12, 0x00800000u), RW(16, 0x0000D001u),
      RW(20, 0x0000D201u), RW(24, 0xFEC00000u), RW(60, 0x05020106u)}},
    /* bridge */
    {0, 8, 0,
     {RO(0, 0x01B810DEu), RW(4, 0x00A00000u), RO(8, 0x060400B1u), RW(12, 0x00010000u), RW(28, 0x02800000u), RW(60, 0)}},
    /* disk and DVD */
    {0, 9, 0, {RO(0, 0x01BC10DEu), RW(4, 0x00B00005u), RO(8, 0x01018AB1u), RW(12, 0), RW(32, 0x0000FF61u), RW(60, 0x01030000u)}},
    /* bridge to the graphics chip; nothing else of it is known */
    {0, 30, 0, {RO(0, 0x01B710DEu), RW(4, 0x02200007u), RO(8, 0x060400A1u)}},
    /* graphics chip; 52 to 100: its lists of abilities, for the fast bus (AGP) and for saving power (R25a) */
    {1, 0, 0,
     {RO(0, 0x02A010DEu), RW(4, 0x02B00007u), RO(8, 0x030000A1u), RW(12, 0x0000F800u), RW(16, 0xFD000000u),
      RW(20, 0xF0000008u), RW(24, 0x00000008u), RO(52, 0x00000060u), RW(60, 0x01050103u),
      RO(68, 0x00200002u), RO(72, 0x1F000017u), RW(76, 0x1F000114u), RO(96, 0x00024401u), RW(100, 0)}},
};

/* What was written, as the difference (exclusive or) from the table. So all zeros is the start, without any setting up. */
static _Atomic uint32_t space_change[COUNT_OF(devices)][SPACE_WORDS];
static _Atomic uint32_t space_written[COUNT_OF(devices)][SPACE_WORDS]; /* 1: a write covered a byte of it */

/* The table's entry for four bytes, or NULL: then they are 0 at the start and can be written. */
static const Setting *find_setting(const Device *device, uint32_t word)
{
    for (size_t i = 0; i < COUNT_OF(device->set); i++) {
        if (i > 0 && device->set[i].at == 0) {
            break;
        }
        if (device->set[i].at == word * 4) {
            return &device->set[i];
        }
    }
    return NULL;
}

/* The place in the table, or COUNT_OF(devices). R21: 5 bits of device, 3 bits of function. */
static size_t find_device(uint32_t bus, uint32_t slot)
{
    size_t i = 0;
    while (i < COUNT_OF(devices) &&
           !(devices[i].bus == bus && devices[i].device == (slot & 31u) && devices[i].function == (slot >> 5 & 7u))) {
        i++;
    }
    return i;
}

static void note_unknown(const Device *device, uint32_t word)
{
    const uint64_t key = (uint64_t)device->bus << 24 | (uint64_t)device->device << 16 |
                         (uint64_t)device->function << 8 | word;
    switch (count_place(unknown_place, MAX_UNKNOWN, &unknown_further, key)) {
    case SEEN_FIRST:
        xk_note("HalReadWritePCISpace: read of bytes nobody described: bus %u, device %u, function %u, at %u",
                (unsigned)device->bus, (unsigned)device->device, (unsigned)device->function, (unsigned)(word * 4));
        break;
    case SEEN_FIRST_FURTHER:
        xk_note("HalReadWritePCISpace: more than %u places nobody described were read; bus %u, device %u, "
                "function %u, at %u, and all further ones are only counted",
                MAX_UNKNOWN, (unsigned)device->bus, (unsigned)device->device, (unsigned)device->function,
                (unsigned)(word * 4));
        break;
    case SEEN_BEFORE:
        break;
    }
}

static void note_missing(uint32_t bus, uint32_t slot)
{
    const unsigned device = (unsigned)(slot & 31u);
    const unsigned function = (unsigned)(slot >> 5 & 7u);
    switch (count_place(missing_place, MAX_MISSING, &missing_further, (uint64_t)bus << 8 | (slot & 0xFFu))) {
    case SEEN_FIRST:
        xk_note("HalReadWritePCISpace: nothing at bus %u, device %u, function %u", (unsigned)bus, device, function);
        break;
    case SEEN_FIRST_FURTHER:
        xk_note("HalReadWritePCISpace: more than %u places without a device; bus %u, device %u, function %u, "
                "and all further ones are only counted",
                MAX_MISSING, (unsigned)bus, device, function);
        break;
    case SEEN_BEFORE:
        break;
    }
}

/* Bytes `first` to `end` - 1 of a device, `first` below `end`, `end` at most 256. */
static void read_space(size_t index, uint32_t first, uint32_t end, uint8_t *to)
{
    const Device *device = &devices[index];
    for (uint32_t word = first / 4; word * 4 < end; word++) {
        const Setting *entry = find_setting(device, word);
        const uint32_t start = entry != NULL ? entry->value : 0;
        const uint32_t value = start ^ atomic_load(&space_change[index][word]); /* R27: once, in one piece */
        if (entry == NULL && atomic_load(&space_written[index][word]) == 0) {
            note_unknown(device, word);
        }
        for (uint32_t i = 0; i < 4; i++) {
            const uint32_t at = word * 4 + i;
            if (at >= first && at < end) {
                to[at - first] = (uint8_t)(value >> 8 * i & 0xFFu);
            }
        }
    }
}

/* The same range. Says whether it covered a byte that can change. */
static bool write_space(size_t index, uint32_t first, uint32_t end, const uint8_t *from)
{
    bool changed = false;
    for (uint32_t word = first / 4; word * 4 < end; word++) {
        const Setting *entry = find_setting(&devices[index], word);
        if (entry != NULL && entry->fixed) {
            continue;
        }
        const uint32_t start = entry != NULL ? entry->value : 0;
        uint32_t mask = 0;
        uint32_t value = 0;
        for (uint32_t i = 0; i < 4; i++) {
            const uint32_t at = word * 4 + i;
            if (at >= first && at < end) {
                mask |= UINT32_C(0xFF) << 8 * i;
                value |= (uint32_t)from[at - first] << 8 * i;
            }
        }
        const uint32_t change = (value ^ start) & mask;
        _Atomic uint32_t *cell = &space_change[index][word];
        uint32_t old = atomic_load(cell);

        atomic_store(&space_written[index][word], 1); /* before the value: what can be seen never counts as unwritten */
        while (!atomic_compare_exchange_weak(cell, &old, (old & ~mask) | change)) {
            /* `old` is the present value now; bytes beside ours keep what another thread wrote. */
        }
        changed = true;
    }
    return changed;
}

/* arg: BusNumber, SlotNumber, RegisterNumber, Buffer, Length, Write. */
static void hal_read_write_pci_space(XkCall *call)
{
    const uint32_t bus = call->arg[0];
    const uint32_t slot = call->arg[1];
    const uint32_t first = call->arg[2];
    const uint32_t buffer = call->arg[3];
    const uint32_t length = call->arg[4];
    const bool write = (call->arg[5] & 0xFFu) != 0; /* R22: only the lowest 8 bits */
    uint8_t bytes[SPACE_BYTES];

    if (length == 0) {
        return;
    }
    if (length > SPACE_BYTES) { /* R23 */
        if (first_time(&kind_seen[KIND_LENGTH])) {
            xk_note("HalReadWritePCISpace: Length %u is more than 256", (unsigned)length);
        }
        return;
    }
    uint8_t *memory = xk_mem(buffer, length);
    if (memory == NULL) {
        if (first_time(&kind_seen[KIND_BUFFER])) {
            xk_note("HalReadWritePCISpace: no memory at Buffer 0x%08X, %u bytes", (unsigned)buffer, (unsigned)length);
        }
        return;
    }

    /* How many of the bytes lie within the 256. RegisterNumber + Length could wrap round, so it is never worked out. */
    uint32_t inside = first < SPACE_BYTES ? SPACE_BYTES - first : 0;
    if (inside > length) {
        inside = length;
    }
    if (inside < length && first_time(&kind_seen[KIND_BEYOND])) {
        xk_note("HalReadWritePCISpace: %u bytes from %u on go beyond byte 255", (unsigned)length, (unsigned)first);
    }

    const size_t index = find_device(bus, slot);
    const bool exists = index < COUNT_OF(devices);
    if (!exists) {
        note_missing(bus, slot); /* R24 */
    }

    if (!write) {
        memset(bytes, 0xFF, sizeof bytes);
        if (exists && inside > 0) {
            read_space(index, first, first + inside, bytes);
        }
        memcpy(memory, bytes, length);
    } else if (exists && inside > 0) {
        memcpy(bytes, memory, length);
        if (write_space(index, first, first + inside, bytes)) {
            xk_pci_written(devices[index].bus, devices[index].device, devices[index].function, first, inside);
        }
    }
}

/* ---- The totals (R30) ---- */

/* R20a: from the first time on. */
static void note_quiet_option(unsigned option, uint64_t total)
{
    if (total > 0) {
        xk_note("AvSendTVEncoderOption: option %u, meaning unknown: %llu times", option, (unsigned long long)total);
    }
}

static void note_total(const char *what, uint64_t total)
{
    if (total > 1) {
        xk_note("%s: %llu times", what, (unsigned long long)total);
    }
}

void xk_group5_note_counts(void)
{
    for (size_t i = 0; i < KIND_COUNT; i++) {
        note_total(kind_text[i], atomic_load(&kind_seen[i]));
    }
    note_quiet_option(OPTION_15, atomic_load(&option_15_seen));
    note_quiet_option(OPTION_16, atomic_load(&option_16_seen));

    for (size_t i = 0; i < MAX_OPTIONS; i++) {
        const uint64_t total = atomic_load(&option_place[i].seen);
        if (total > 1) {
            const uint64_t key = atomic_load(&option_place[i].key);
            xk_note("AvSendTVEncoderOption: unknown option %u: %llu times", (unsigned)(key & 0xFFFFFFFFu),
                    (unsigned long long)total);
        }
    }
    note_total("AvSendTVEncoderOption: further unknown options", atomic_load(&option_further));

    for (size_t i = 0; i < MAX_MISSING; i++) {
        const uint64_t total = atomic_load(&missing_place[i].seen);
        if (total > 1) {
            const uint64_t key = atomic_load(&missing_place[i].key);
            xk_note("HalReadWritePCISpace: nothing at bus %u, device %u, function %u: %llu times",
                    (unsigned)(key >> 8 & 0xFFFFFFFFu), (unsigned)(key & 31u), (unsigned)(key >> 5 & 7u),
                    (unsigned long long)total);
        }
    }
    note_total("HalReadWritePCISpace: further places without a device", atomic_load(&missing_further));

    for (size_t i = 0; i < MAX_UNKNOWN; i++) {
        const uint64_t total = atomic_load(&unknown_place[i].seen);
        if (total > 1) {
            const uint64_t key = atomic_load(&unknown_place[i].key);
            xk_note("HalReadWritePCISpace: read of bytes nobody described: bus %u, device %u, function %u, at %u: "
                    "%llu times",
                    (unsigned)(key >> 24 & 0xFFu), (unsigned)(key >> 16 & 0xFFu), (unsigned)(key >> 8 & 0xFFu),
                    (unsigned)(key & 0xFFu) * 4, (unsigned long long)total);
        }
    }
    note_total("HalReadWritePCISpace: further places nobody described", atomic_load(&unknown_further));
}

/* ---- The list ---- */

const XkEntry xk_group5[] = {
    {1, 0, "AvGetSavedDataAddress", av_get_saved_data_address},
    {2, 16, "AvSendTVEncoderOption", av_send_tv_encoder_option},
    {3, 24, "AvSetDisplayMode", av_set_display_mode},
    {4, 4, "AvSetSavedDataAddress", av_set_saved_data_address},
    {46, 24, "HalReadWritePCISpace", hal_read_write_pci_space},
};

const unsigned xk_group5_count = (unsigned)COUNT_OF(xk_group5);
