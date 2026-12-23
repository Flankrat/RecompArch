/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Small programs for one question each, written here as machine code: regions, interlaced pictures,
 * saves in the cartridge and headers that lie about them, addresses nobody answers, damaged states,
 * and a Z80 program with interrupts that changes itself and is changed by the 68000. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "sega_console.h"
#include "sega_crc.h"
#include "sega_test_code.h"

static int failures;
static void check(int ok, const char* what)
{
    if (!ok)
        failures++;
    printf("%s %s\n", ok ? "  ok    " : "  FAILED", what);
}

/* ---- a cartridge, written word by word ---- */

static uint8_t rom[0x600000];
static uint32_t rom_size, at; /* 128 KB unless a question needs more */
static char line[200];

static void w(uint32_t v)
{
    rom[at++] = (uint8_t)(v >> 8);
    rom[at++] = (uint8_t)v;
}
static void l(uint32_t v) { w(v >> 16), w(v & 0xFFFF); }
static void put8(uint32_t a, uint32_t v) { w(0x13FC), w(v), l(a); }        /* move.b #v,a     */
static void put16(uint32_t a, uint32_t v) { w(0x33FC), w(v), l(a); }       /* move.w #v,a     */
static void copy8(uint32_t from, uint32_t to) { w(0x13F9), l(from), l(to); } /* move.b from,to  */
static void wait_loops(uint32_t n) { w(0x303C), w(n), w(0x51C8), w(0xFFFE); } /* dbra d0,itself */
static void take_z80_bus(void) { put16(0xA11100, 0x100), put16(0xA11200, 0x100), wait_loops(50); }
static void new_game(const char* regions)
{
    uint32_t i;
    memset(rom, 0, sizeof(rom));
    rom_size = 0x20000;
    at = 0;
    l(0xFFFE00), l(0x300);
    for (i = 2; i < 64; i++)
        l(0x200);
    memcpy(rom + 0x100, "RECOMPARCH PROBE", 16);
    memcpy(rom + 0x1F0, "                ", 16);
    memcpy(rom + 0x1F0, regions, strlen(regions));
    at = 0x200;
    w(0x4E73);
    at = 0x300;
    w(0x46FC), w(0x2700); /* no interrupts */
}
static int begin(char region)
{
    const SegaOptions o = {region, 0};
    char error[256];
    w(0x60FE); /* the program ends in an endless loop */
    sega_test_use_code(0);
    if (sega_open(rom, rom_size, &o, error, sizeof(error)))
        return 1;
    check(0, error);
    return 0;
}
static const uint16_t nothing[SEGA_PADS];
static void run(int pictures)
{
    while (pictures--)
        sega_run(nothing);
}
static uint32_t ram8(uint32_t a)
{
    const uint16_t v = sega_work_ram()[a / 2];
    return a & 1 ? v & 255u : v >> 8;
}

/* ---- the questions ---- */

static void regions(void)
{
    static const struct
    {
        char option;
        const char* header;
        uint32_t version;
        double rate;
    } t[] = {{'U', "JUE", 0xA0, 59.92}, {'J', "JUE", 0x20, 59.92}, {'E', "JUE", 0xE0, 49.70}, {'U', "E", 0xA0, 59.92},
             {0, "JUE", 0xA0, 59.92},   {0, "J", 0x20, 59.92},     {0, "E", 0xE0, 49.70}};
    uint32_t i;
    for (i = 0; i < sizeof(t) / sizeof(t[0]); i++)
    {
        double rate;
        new_game(t[i].header);
        copy8(0xA10001, 0xFF0000);
        if (!begin(t[i].option))
            continue;
        run(3);
        rate = sega_pictures_per_second();
        snprintf(line, sizeof(line), "region %c, game for %s: version %02X, %.2f pictures a second",
                 t[i].option ? t[i].option : '-', t[i].header, ram8(0), rate);
        check((ram8(0) & 0xE0) == t[i].version && rate > t[i].rate - 0.01 && rate < t[i].rate + 0.01, line);
        sega_close();
    }
}

static void vdp(uint32_t v) { put16(0xC00004, v); }

/* Both pads, every button, read the way games do: the select line high and low four times each. By hand, from
 * the published protocol: 0 is pressed; high: C B Right Left Down Up; low: Start A 0 0 Down Up. Only six-button
 * pads: the third low has 0 in the four lower bits, then high: Mode X Y Z there, and low: Start A 1 1 1 1. (Whether
 * C and B answer in the step with X, Y and Z isn't looked at: BlastEm says no, and it isn't confirmed.) */
static void controllers(void)
{
    static const uint16_t high = SEGA_UP | SEGA_DOWN | SEGA_LEFT | SEGA_RIGHT | SEGA_B | SEGA_C;
    static const uint8_t high_bit[12] = {0, 1, 2, 3, 0, 4, 5}, low_bit[12] = {0, 1, 0, 0, 4, 0, 0, 5};
    uint32_t three, p, i, b, loop;
    for (three = 0; three < 2; three++)
    {
        const SegaOptions o = {0, (uint8_t)three};
        char error[256];
        uint32_t wrong = 0;
        new_game("JUE");
        put8(0xA10009, 0x40), put8(0xA1000B, 0x40);
        loop = at;
        for (p = 0; p < 2; p++)
            for (i = 0; i < 8; i++)
                put8(0xA10003 + 2 * p, i & 1 ? 0 : 0x40), w(0x4E71), w(0x4E71), copy8(0xA10003 + 2 * p, 0xFF0000 + p * 8 + i);
        put8(0xA10003, 0x40), put8(0xA10005, 0x40);
        wait_loops(9000); /* longer than a pad remembers where it was */
        w(0x4EF9), l(loop);
        sega_test_use_code(0);
        if (!sega_open(rom, rom_size, &o, error, sizeof(error)))
            continue;
        for (b = 0; b < 25; b++) /* each button of each pad alone, then none */
        {
            uint16_t pads[SEGA_PADS] = {0, 0};
            if (b < 24)
                pads[b / 12] = (uint16_t)(1u << b % 12);
            for (i = 0; i < 4; i++)
                sega_run(pads);
            for (p = 0; p < 2; p++)
                for (i = 0; i < 8; i++)
                {
                    const uint32_t k = b % 12, mine = b / 12 == p && b < 24, bits = !three && i == 6 ? 0x0F : 0x3F;
                    uint32_t want = i & 1 ? 0x33 : 0x3F;
                    if (!three && i >= 5)
                        want = i == 5 ? 0x30 : 0x3F;
                    if (mine && !three && i == 6 && k >= 8)
                        want &= ~(k == 11 ? 8u : 4u >> (k - 8)); /* Mode; X Y Z */
                    else if (mine && k < 8)
                    {
                        if (!(i & 1) ? (high >> k & 1) && (three || i != 6) : k == 4 || k == 7 || (k < 2 && (three || i < 5)))
                            want &= ~(1u << (i & 1 ? low_bit[k] : high_bit[k]));
                    }
                    wrong += ((ram8(p * 8 + i) ^ want) & bits) != 0;
                }
        }
        snprintf(line, sizeof(line), "%s buttons: all of both pads, %u of 400 readings wrong", three ? "three" : "six", wrong);
        check(!wrong, line);
        sega_close();
    }
}

/* TAS reads and writes in one go, which this console's memory doesn't take part in: the flags are right, the
 * byte stays. In a register it works. And the numbers the hub needs to show the picture and play the sound. */
static void small_things(void)
{
    static const struct
    {
        uint32_t mode;
        char region;
        uint32_t width;
        float aspect; /* a pixel is 32 to 35 (320 wide) or 8 to 7 (256 wide) at 60 Hz */
    } t[] = {{0x81, 'U', 320, 320.0f * 32 / 35 / 224}, {0x00, 'U', 256, 256.0f * 8 / 7 / 224}};
    uint32_t i;
    new_game("JUE");
    put8(0xFF0000, 0x01), w(0x4AF9), l(0xFF0000), w(0x7001), w(0x4AC0), w(0x13C0), l(0xFF0001);
    if (begin(0))
    {
        run(2);
        check(ram8(0) == 1 && ram8(1) == 0x81, "TAS writes to a register, not to work RAM");
        sega_close();
    }
    for (i = 0; i < 2; i++)
    {
        SegaPicture p;
        size_t pairs, all = 0;
        uint32_t k;
        double seconds;
        new_game("JUE");
        vdp(0x8004), vdp(0x8144), vdp(0x8C00 | t[i].mode);
        if (!begin(t[i].region))
            continue;
        run(5);
        p = sega_picture();
        for (k = 0; k < 600; k++)
            sega_run(nothing), sega_sound(&pairs), all += pairs;
        seconds = 600 / sega_pictures_per_second();
        snprintf(line, sizeof(line), "%u by %u, shape %.4f, %.1f pairs of sound a second (%.1f)", p.width, p.height, p.aspect,
                 all / seconds, sega_sound_rate());
        check(p.width == t[i].width && p.height == 224 && p.aspect > t[i].aspect * 0.99f && p.aspect < t[i].aspect * 1.01f &&
                  all / seconds > sega_sound_rate() * 0.999 && all / seconds < sega_sound_rate() * 1.001,
              line);
        sega_close();
    }
}

static void video_memory(uint32_t a) { w(0x23FC), l((0x4000 | (a & 0x3FFF)) << 16 | a >> 14), l(0xC00004); }
/* One red tile at the start of the first row and one at the start of the last. */
static void interlaced(void)
{
    static const uint32_t setup[] = {0x8004, 0x8124, 0x8230, 0x8407, 0x8D3F, 0x8F02, 0x8700,
                                     0x9000, 0x8578, 0x8B00, 0x9100, 0x9200};
    uint32_t mode, europe, i, y;
    for (europe = 0; europe < 2; europe++)
        for (mode = 0; mode < 3; mode++) /* not, twice the same lines, twice the detail */
        {
            const uint32_t tall = mode ? 2 : 1, bits = mode == 2 ? 6 : mode * 2;
            uint32_t wrong = 0;
            new_game("JUE");
            for (i = 0; i < sizeof(setup) / sizeof(setup[0]); i++)
                vdp(setup[i]);
            vdp(0x8C81 | bits);
            video_memory(0);
            w(0x303C), w(0x7FFF), put16(0xC00000, 0), w(0x51C8), w(0xFFF6);
            video_memory(mode == 2 ? 64 : 32); /* tile 1 */
            for (i = 0; i < (mode == 2 ? 32u : 16u); i++)
                put16(0xC00000, 0x1111);
            video_memory(0xC000), put16(0xC00000, 1);
            video_memory(0xC000 + 64 * 27), put16(0xC00000, 1);
            w(0x23FC), l(0xC0000000), l(0xC00004), put16(0xC00000, 0x0400), put16(0xC00000, 0x000E);
            vdp(0x8164);
            if (!begin(europe ? 'E' : 'U'))
                continue;
            run(60);
            for (i = 0; i < 2; i++) /* both fields */
            {
                SegaPicture p;
                run(1);
                p = sega_picture();
                wrong += p.height < 224 * tall;
                for (y = 0; y < p.height; y++)
                {
                    /* (a 50 Hz picture shows 240 lines: 8 of the border above a game's 224) */
                    const uint32_t row = y / (8 * tall) - europe;
                    const int red = (p.pixels[y * p.pitch + 3] >> 16) > 128;
                    wrong += red != (row == 0 || row == 27);
                }
            }
            snprintf(line, sizeof(line), "%s, interlace %u: first and last row where they belong", europe ? "50 Hz" : "60 Hz",
                     bits);
            check(!wrong, line);
            sega_close();
        }
}

static void save_header(uint32_t flags, uint32_t start, uint32_t end)
{
    const uint32_t back = at;
    at = 0x1B0;
    w(0x5241), w(flags << 8 | 0x20), l(start), l(end);
    at = back;
}
static void cartridge_saves(void)
{
    /* what the game writes to 200000 to 200003, and what a .srm file shows of it */
    static const struct
    {
        uint32_t flags, end, size;
        uint8_t file[4];
    } good[] = {{0xF8, 0x203FFF, 0x4000, {0xFF, 0x11, 0xFF, 0x33}},
                {0xF0, 0x203FFE, 0x4000, {0x10, 0xFF, 0x32, 0xFF}},
                {0xE0, 0x20FFFF, 0x10000, {0x10, 0x11, 0x32, 0x33}}};
    static const uint32_t bad[][3] = {{0xE0, 0, 0xFFFFFFFF},          {0xE0, 0x200000, 0x100000}, {0xE8, 0x200001, 0x3FFFFF},
                                      {0xF8, 0x200001, 0xFFFFFFFF},   {0xE0, 0, 0x3FFFFF},        {0xE0, 0x200000, 0x1FFFFF},
                                      {0xE0, 0x7FFFFE, 0xFFFFFFFE}};
    uint32_t i, k;
    for (i = 0; i < 3; i++)
    {
        static uint8_t file[0x10000], again[0x10000];
        uint32_t same = 0;
        new_game("JUE");
        save_header(good[i].flags, good[i].flags == 0xF8 ? 0x200001 : 0x200000, good[i].end);
        put8(0xA130F1, 1);
        if (good[i].flags != 0xF8)
            put8(0x200000, 0x10), put8(0x200002, 0x32);
        if (good[i].flags != 0xF0)
            put8(0x200001, 0x11), put8(0x200003, 0x33);
        wait_loops(60000);
        copy8(0x200000 + (good[i].flags == 0xF8), 0xFF0000);
        if (!begin(0))
            continue;
        run(2);
        if (sega_save_size() == good[i].size)
        {
            sega_save_read(file);
            same = !memcmp(file, good[i].file, 4);
            for (k = 0; k < good[i].size; k++)
                again[k] = file[k] == 0xFF && good[i].flags != 0xE0 ? 0xFF : (uint8_t)(k * 7 + 5);
            sega_save_write(again, good[i].size);
            sega_save_read(file);
            same += !memcmp(file, again, good[i].size);
            run(10); /* the game reads what was written from outside */
            same += ram8(0) == again[good[i].flags == 0xF8];
        }
        snprintf(line, sizeof(line), "save memory of kind %02X: written by the game, read, written back, read by the game",
                 good[i].flags);
        check(same == 3, line);
        sega_close();
    }
    for (i = 0; i < sizeof(bad) / sizeof(bad[0]); i++)
    {
        new_game("JUE");
        save_header(bad[i][0], bad[i][1], bad[i][2]);
        copy8(0x1B0, 0xFF0000), copy8(0x1B1, 0xFF0001);
        put8(0xA130F1, 1);
        put8(0x200001, 0x77), put8(0x20FFFF, 0x77), put8(0x3FFFFF, 0x77), put8(0x7FFFFF, 0x77);
        put8(0xFF0002, 0x99);
        if (!begin(0))
            continue;
        run(3);
        snprintf(line, sizeof(line), "a header with a save of kind %02X from %X to %X: none, and the game runs", bad[i][0],
                 bad[i][1], bad[i][2]);
        check(sega_save_size() == 0 && ram8(0) == 'R' && ram8(1) == 'A' && ram8(2) == 0x99, line);
        sega_close();
    }
}

/* Two cartridges in one file, the second plugged into the first (Sonic & Knuckles with Sonic 3 is kept that way):
 * the save memory belongs to the second half, and BlastEm's list knows both by their numbers. A130F1 shows
 * either the second half's data or the save memory at 200000. */
static void joined_cartridges(void)
{
    static const uint8_t want[4] = {0xFF, 0x5A, 0xFF, 0xC3};
    static uint8_t file[0x10000];
    uint32_t loop, size = 0;
    int right = 0;
    new_game("JUE");
    rom_size = 0x400000;
    memcpy(rom + 0x180, "GM MK-1563 -00", 14);
    memcpy(rom + 0x200180, "GM MK-1079 -00", 14);
    loop = at, at = 0x2001B0, w(0x5241), w(0xF820), l(0x200001), l(0x2003FF), at = loop;
    rom[0x200001] = 0x77, rom[0x3FFFFF] = 0x66;
    copy8(0x200001, 0xFF0000), copy8(0x3FFFFF, 0xFF0001);
    put8(0xA130F1, 1), put8(0x200001, 0x5A), put8(0x200003, 0xC3), copy8(0x200001, 0xFF0002);
    put8(0xA130F1, 0), copy8(0x200001, 0xFF0003);
    wait_loops(60000);
    loop = at;
    put8(0xA130F1, 1), copy8(0x200003, 0xFF0004), put8(0xA130F1, 0), w(0x4EF9), l(loop);
    if (!begin(0))
        return;
    run(3);
    size = sega_save_size();
    if (size && size <= sizeof(file))
    {
        sega_save_read(file);
        right = !memcmp(file, want, 4);
        file[3] = 0x3C;
        sega_save_write(file, size);
        run(3);
        right += ram8(4) == 0x3C;
    }
    snprintf(line, sizeof(line), "two cartridges in one file: %u bytes to save; %02X %02X, saved %02X, back %02X, loaded %02X", size,
             ram8(0), ram8(1), ram8(2), ram8(3), ram8(4));
    check(right == 2 && size >= 0x3FE && size <= 0x400 && ram8(0) == 0x77 && ram8(1) == 0x66 && ram8(2) == 0x5A && ram8(3) == 0x77, line);
    sega_close();
}

/* A cartridge BlastEm knows by its serial number, with a save memory whose size in the list is no power of two.
 * The program is the reviewer's (rev-gen2, 104-gen2-save.c): it fills the save memory to its end and reads it. */
static void save_from_the_list(void)
{
    static uint8_t file[0x8000];
    uint32_t i, right = 0;
    new_game("JUE");
    rom_size = 0x200000;
    memcpy(rom + 0x100, "SEGA GENESIS    ", 16);
    memcpy(rom + 0x180, "GM T-172196-00", 14);
    w(0x41F9), l(0x200001);                                 /* lea 200001,a0 */
    w(0x303C), w(0x3FFF);                                   /* move.w #3FFF,d0 */
    w(0x7401);                                              /* moveq #1,d2 */
    w(0x10BC), w(0xA5), w(0xD410);                          /* loop: move.b #A5,(a0); add.b (a0),d2 */
    w(0x5488), w(0x51C8), w(0xFFF6);                        /* addq.l #2,a0; dbra d0,loop */
    w(0x13C2), l(0xFF0001);                                 /* move.b d2,FF0001: 1 and 16384 times A5, 01 */
    put8(0xFF0000, 0x77);
    if (!begin(0))
        return;
    run(30);
    if (sega_save_size() == sizeof(file))
    {
        sega_save_read(file);
        for (i = 0; i < sizeof(file); i++)
            right += file[i] == (i & 1 ? 0xA5 : 0xFF);
    }
    snprintf(line, sizeof(line), "a save of an odd size in BlastEm's list: %u bytes, %u right", sega_save_size(), right);
    check(right == sizeof(file) && ram8(0) == 0x77 && ram8(1) == 1, line);
    sega_close();
}

/* Files and headers that don't fit the board: the game reads and writes all over the cartridge's addresses, with
 * the save memory switched on and off. Whatever it finds there, the program has to live. */
static void wrong_boards(void)
{
    static const uint32_t place[] = {0,        0x10000,  0x1FFFE,  0x20000,  0xFFFFE,  0x1FFFFE, 0x200000, 0x20FFFE,
                                     0x280000, 0x300000, 0x3FFFFE, 0x400000, 0x5FFFFE, 0x600000, 0x7FFFFE};
    static const uint32_t start[] = {0, 0x100, 0x10000, 0x1FFFFE, 0x200000, 0x300000, 0x400000, 0x600000, 0x7FFFFE};
    static const uint32_t size[] = {0x20000, 0x80000, 0x200000, 0x280000, 0x600000};
    uint32_t f, s, k, i, on, ran = 0, all = 0;
    for (f = 0; f < 5; f++)
        for (s = 0; s < 9; s++)
            for (k = 0; k < 3; k++)
            {
                uint32_t code;
                new_game("JUE");
                rom_size = size[f];
                save_header(0xE0 + 8 * (k ? k + 1 : 0), start[s], start[s] + 0x1FFF);
                code = at;
                at = 0x400; /* (behind the header's own words) */
                for (i = 2; i < 8; i++)
                    put8(0xA130F1 + 2 * i, 0xFF - i); /* banks that don't exist */
                for (on = 2; on--;)
                    for (put8(0xA130F1, on), i = 0; i < 15; i++)
                    {
                        w(0x33F9), l(place[i]), l(0xFF0010); /* move.w place,FF0010 */
                        put16(place[i], 0x1234), put8(place[i] + 1, 0xA5);
                    }
                take_z80_bus(); /* the Z80 reads its window for ever: ld a,(8000); jr */
                put8(0xA00000, 0x3A), put8(0xA00001, 0x00), put8(0xA00002, 0x80), put8(0xA00003, 0x18), put8(0xA00004, 0xFB);
                put16(0xA11200, 0), wait_loops(50), put16(0xA11100, 0), put16(0xA11200, 0x100);
                for (i = 0; i < 0x180; i += 0x3F) /* and the 68000 moves the window everywhere */
                {
                    uint32_t b;
                    take_z80_bus();
                    for (b = 0; b < 9; b++)
                        put8(0xA06000, i >> b & 1);
                    put16(0xA11100, 0), wait_loops(50);
                }
                put8(0xFF0000, 0x99);
                i = at;
                at = code;
                w(0x4EF9), l(0x400);
                at = i;
                if (!begin(0))
                    continue;
                run(4);
                {
                    size_t n;
                    uint8_t* state = sega_save_state(&n);
                    all++;
                    ran += sega_load_state(state, n) && sega_run(nothing) && ram8(0) == 0x99;
                    free(state);
                }
                sega_close();
            }
    snprintf(line, sizeof(line), "headers and sizes that don't fit: %u of %u games run", ran, all);
    check(ran == 135, line);
}

/* A game that only counts, twice in every step, in a loop a function of the test can take over. */
static uint32_t counting_game(void)
{
    uint32_t loop;
    new_game("JUE");
    loop = at;
    w(0x52B9), l(0xFF0000), w(0x5479), l(0xFF0004), w(0x60F2); /* addq.l #1,FF0000; addq.w #2,FF0004; bra */
    return loop;
}
static uint32_t counted(void) { return ram8(0) << 24 | ram8(1) << 16 | ram8(2) << 8 | ram8(3); }
static void stopped_game(void)
{
    char error[256];
    const char* words;
    size_t n, pairs = 1;
    uint8_t* state;
    uint32_t loop = counting_game(), then, i, same = 0;
    static uint32_t want[30];
    sega_test_use_giving_up(rom, loop, 14);
    sega_test_armed = 0;
    if (!sega_open(rom, rom_size, NULL, error, sizeof(error)))
        return;
    run(10);
    state = sega_save_state(&n);
    for (i = 0; i < 30; i++)
        run(1), want[i] = counted();
    sega_reset(); /* and a state loaded before it goes off */
    check(sega_load_state(state, n), "a state is taken while a reset waits");
    for (i = 0; i < 30; i++)
        same += sega_run(nothing) && counted() == want[i];
    check(same == 30, "and the reset is forgotten with it");
    sega_test_armed = 1;
    then = (uint32_t)sega_run(nothing);
    sega_test_armed = 0;
    then += (uint32_t)sega_run(nothing) + (uint32_t)sega_run(nothing);
    sega_sound(&pairs);
    sega_hang_count(&words);
    check(!then && !pairs && !strcmp(words, "made up by the test") && sega_picture().pixels,
          "BlastEm gives up: the game stops, silent, says why, and the program goes on");
    sega_reset();
    state[n / 2] ^= 1;
    check(!sega_load_state(state, n) && !sega_run(nothing), "a reset or a damaged state doesn't wake it");
    state[n / 2] ^= 1;
    check(sega_load_state(state, n), "a whole one does");
    for (i = same = 0; i < 30; i++)
        same += sega_run(nothing) && counted() == want[i];
    check(same == 30, "and the game goes on from there");
    sega_test_armed = 1;
    run(1);
    sega_test_armed = 0;
    sega_close();
    if (sega_open(rom, rom_size, NULL, error, sizeof(error)))
    {
        run(11);
        check(counted() == want[0], "opened again: as the first time");
        sega_close();
    }
    free(state);
}
static void other_kind_of_console(void)
{
    static const char kind[] = "UJE";
    uint32_t a, b, right = 0;
    for (a = 0; a < 3; a++)
        for (b = 0; b < 3; b++)
        {
            size_t n;
            uint8_t* state;
            counting_game();
            if (!begin(kind[a]))
                return;
            run(3);
            state = sega_save_state(&n);
            sega_close();
            counting_game();
            if (!begin(kind[b]))
                return;
            run(2);
            right += sega_load_state(state, n) == ((a == 2) == (b == 2)) && sega_run(nothing);
            free(state);
            sega_close();
        }
    {
        uint32_t first[2][2] = {{0}}, same = 0;
        for (a = 0; a < 4; a++) /* Europe, America, Europe, America: the first picture doesn't know what ran before */
        {
            counting_game();
            if (!begin(a & 1 ? 'U' : 'E'))
                return;
            run(1);
            first[a & 1][a / 2] = counted();
            same += a > 1 && first[a & 1][0] == first[a & 1][1];
            sega_close();
        }
        check(same == 2 && first[0][0] > first[1][0], "a console's first picture doesn't depend on the one before");
    }
    check(right == 9, "states of 50 Hz consoles only in 50 Hz consoles, and the other way");
}

/* The 68000 in every condition a saved state has to hold: user mode with its own stack, trace, STOP waiting for
 * the picture's interrupt, exceptions of three kinds. FF0010 counts traced instructions, 14 interrupts, 18 the
 * waits, 1C calls. Compared: all of the work RAM, stacks included. */
static void processor_states(void)
{
    static uint32_t want[60];
    uint32_t mode, i, k, sub, loop, wrong;
    char error[256];
    for (mode = 0; mode < 3; mode++) /* undisturbed; saved and loaded after every picture; new consoles */
    {
        new_game("JUE");
        i = at;
        at = 4 * 9, l(0x220);   /* trace */
        at = 4 * 30, l(0x240);  /* the picture's interrupt */
        at = 4 * 32, l(0x260), l(0x280), l(0x2A0); /* TRAP 0 to 2 */
        at = 0x220, w(0x52B9), l(0xFF0010), w(0x4E73);
        at = 0x240, w(0x52B9), l(0xFF0014), w(0x4E73);
        at = 0x260, w(0x52B9), l(0xFF0018), w(0x4E72), w(0x2000), w(0x4E73);                  /* stop #$2000 */
        at = 0x280, w(0x0057), w(0x8000), w(0x4E73);                                          /* trace on    */
        at = 0x2A0, w(0x0257), w(0x7FFF), w(0x4E73);                                          /* and off     */
        at = i;
        vdp(0x8004), vdp(0x8164), vdp(0x8C81);
        w(0x207C), l(0x00FFF000), w(0x4E60);        /* the user's stack */
        w(0x4E70);                                  /* RESET            */
        w(0x46FC), w(0x0000);                       /* user mode        */
        sub = at + 2;
        w(0x600A), w(0x52B9), l(0xFF001C), w(0x4E71), w(0x4E75); /* over: addq.l #1,FF001C; nop; rts */
        loop = at;
        w(0x4E41), w(0x323C), w(1999);              /* TRAP 1; 2000 times: */
        k = at;
        w(0x6100), w((sub - at) & 0xFFFF), w(0x51C9), w((k - at) & 0xFFFF);
        w(0x4E42), w(0x4E40), w(0x4EF9), l(loop);   /* TRAP 2; TRAP 0; again */
        sega_test_use_code(0);
        if (!sega_open(rom, rom_size, NULL, error, sizeof(error)))
            return;
        for (i = wrong = 0; i < 60; i++)
        {
            uint32_t crc = SEGA_CRC_START;
            run(1);
            for (k = 0; k < 0x10000; k++)
                crc = sega_crc_byte(crc, ram8(k));
            if (!mode)
                want[i] = crc;
            wrong += crc != want[i];
            if (mode)
            {
                size_t n;
                uint8_t* state = sega_save_state(&n);
                if (mode == 2)
                {
                    sega_close();
                    if (!sega_open(rom, rom_size, NULL, error, sizeof(error)))
                        return;
                }
                wrong += !sega_load_state(state, n);
                free(state);
            }
        }
        if (!mode)
        {
            const uint32_t traced = ram8(0x11) << 16 | ram8(0x12) << 8 | ram8(0x13), waits = ram8(0x1B), calls = ram8(0x1E) << 8 | ram8(0x1F);
            /* by hand: BSR, ADDQ, NOP, RTS and DBRA for each call, all traced */
            snprintf(line, sizeof(line), "68000: %u calls, %u instructions traced, %u interrupts, %u waits", calls, traced, ram8(0x17), waits);
            check(calls > 6000 && traced >= 5 * calls && traced < 5 * calls + 8 * (waits + 1) && ram8(0x17) > 56 && waits > 2, line);
        }
        else
        {
            snprintf(line, sizeof(line), "%s: %u of 60 pictures differ", mode == 1 ? "  saved and loaded after each picture" : "  each picture in a new console", wrong);
            check(!wrong, line);
        }
        sega_close();
    }
}

static void nobody_there(void)
{
    static const uint32_t a[] = {0xA06001, 0xA06100, 0xA07F01, 0xA07F11, 0xA07FFF};
    uint32_t i, went_on = 0;
    for (i = 0; i < 5; i++)
    {
        const char* words;
        new_game("JUE");
        take_z80_bus();
        put8(a[i], 0x12);
        put8(0xFF0000, 0x99);
        if (!begin(0))
            continue;
        run(3);
        went_on += ram8(0) == 0x99 && sega_run(nothing) && (sega_hang_count(&words) == 1 || a[i] == 0xA07F01);
        sega_close();
    }
    check(went_on == 5, "writes to the Z80's half where no chip is: counted, and the game goes on");
}

static void damaged_states(const unsigned char* game, unsigned size)
{
    char error[256];
    size_t n, k;
    uint8_t *state, *bad;
    uint16_t before[0x8000], after[0x8000];
    uint32_t taken = 0, i;
    sega_test_use_code(0);
    if (!sega_open(game, size, NULL, error, sizeof(error)))
        return;
    run(30);
    state = sega_save_state(&n);
    run(10);
    memcpy(before, sega_work_ram(), sizeof(before));
    bad = malloc(n);
    for (i = 0; i < 100; i++)
    {
        memcpy(bad, state, n);
        if (i < 50)
            taken += sega_load_state(bad, n * i / 50); /* cut short */
        else
        {
            bad[n * (i - 50) / 50 + i] ^= (uint8_t)(1 << i % 8);
            taken += sega_load_state(bad, n);
        }
    }
    /* Checksums right, contents not (as from another version): sections that end too early or too late */
    for (i = 0, k = 0; i < 12 && k + 6 < n - 12; i++)
    {
        const size_t section = (size_t)state[k + 2] << 24 | state[k + 3] << 16 | state[k + 4] << 8 | state[k + 5];
        const size_t end = n - 4;
        uint32_t crc = SEGA_CRC_START;
        size_t j;
        memcpy(bad, state, n);
        bad[k + 3] ^= 0x40; /* 4 MB too long */
        for (j = 0; j < end; j++)
            crc = sega_crc_byte(crc, bad[j]);
        crc = sega_crc_end(crc);
        for (j = 0; j < 2; j++) /* (with and without the last step: the format may use either) */
        {
            const uint32_t v = j ? crc : ~crc;
            bad[end] = (uint8_t)(v >> 24), bad[end + 1] = (uint8_t)(v >> 16), bad[end + 2] = (uint8_t)(v >> 8);
            bad[end + 3] = (uint8_t)v;
            taken += sega_load_state(bad, n);
        }
        k += 6 + section;
    }
    memcpy(after, sega_work_ram(), sizeof(after));
    snprintf(line, sizeof(line), "%u of %u damaged states taken; the running game isn't touched", taken, 100 + 2 * i);
    check(!taken && i > 8 && !memcmp(before, after, sizeof(before)), line);
    run(5);
    memcpy(before, sega_work_ram(), sizeof(before));
    check(sega_load_state(state, n), "the whole one is taken");
    run(15);
    check(!memcmp(before, sega_work_ram(), sizeof(before)), "and both ways lead to the same memory");
    sega_close();
    new_game("JUE");
    if (begin(0))
    {
        run(2);
        check(!sega_load_state(state, n), "another game's state is refused");
        sega_close();
    }
    free(bad);
    free(state);
}

/* The way most games start: a small program keeps the Z80 busy, then the 68000 puts the real one in its place and
 * starts it anew. Both are told of, each once, or the next build wouldn't have the second. */
static uint32_t told, told_at;
static void tell(void* user, int z80, uint32_t address)
{
    (void)user;
    if (z80)
        told++, told_at = address;
}
static void sound_programs_are_noted(void)
{
    uint32_t first;
    new_game("JUE");
    take_z80_bus();
    put8(0xA00000, 0x18), put8(0xA00001, 0xFE); /* jr to itself */
    put16(0xA11200, 0), wait_loops(50), put16(0xA11100, 0), put16(0xA11200, 0x100);
    wait_loops(60000);
    put16(0xA11100, 0x100), put16(0xA11200, 0), wait_loops(50), put16(0xA11200, 0x100); /* as games do */
    put8(0xA00000, 0x00), put8(0xA00001, 0x3C), put8(0xA00002, 0x18), put8(0xA00003, 0xFD); /* nop; inc a; jr back */
    put16(0xA11200, 0), wait_loops(50), put16(0xA11100, 0), put16(0xA11200, 0x100);
    if (!begin(0))
        return;
    told = 0, told_at = 1;
    sega_cpu_on_missed(tell, NULL);
    run(2);
    first = told;
    run(20);
    sega_cpu_on_missed(NULL, NULL);
    snprintf(line, sizeof(line), "a sound program is told of (%u), and the one loaded after it (%u in all)", first, told);
    check(first == 1 && told == 2 && !told_at, line);
    sega_close();
}

/* 68000 code in RAM that calls a cartridge routine by its plain address: the builder doesn't follow code in RAM, so
 * nothing else would ever lead the next build to that routine. It has to be told of. */
static uint32_t told_rom_routine;
static void tell68(void* user, int z80, uint32_t address)
{
    (void)user;
    if (!z80 && address == 0x1000)
        told_rom_routine++;
}
static void ram_code_calls_are_noted(void)
{
    new_game("JUE");
    put16(0xFF0000, 0x4EB9), put16(0xFF0002, 0x0000), put16(0xFF0004, 0x1000); /* jsr $1000.l */
    put16(0xFF0006, 0x60FE);                                                    /* bra itself  */
    w(0x4EF9), l(0xFF0000);                                                     /* jmp $FF0000 */
    rom[0x1000] = 0x4E, rom[0x1001] = 0x75;                                     /* $1000: rts  */
    if (!begin(0))
        return;
    told_rom_routine = 0;
    sega_cpu_on_missed(tell68, NULL);
    run(2);
    sega_cpu_on_missed(NULL, NULL);
    snprintf(line, sizeof(line), "a cartridge routine that only code in RAM calls is told of (%u times)", told_rom_routine);
    check(told_rom_routine == 1, line);
    sega_close();
}

/* busy_z80 (make_code.py) never halts, and its loop goes through an instruction the library leaves out. When an
 * interrupt is due the step only takes it, whatever pc stands on; on that instruction it is not missed either
 * (sega_z80.c, `|| z80_irq_ready(c)`). The 68000 copies the interrupts' count now and then. */
static void interrupts_on_left_out_code(void)
{
    uint32_t i, loop, interrupts;
    char error[256];
    new_game("JUE");
    take_z80_bus();
    for (i = 0; i < 256; i++)
        put8(0xA00000 + i, busy_z80[i]);
    put16(0xA11200, 0), wait_loops(50), put16(0xA11100, 0), put16(0xA11200, 0x100);
    loop = at;
    wait_loops(9000), put16(0xA11100, 0x100), wait_loops(20);
    copy8(0xA01E01, 0xFF0000), copy8(0xA01E00, 0xFF0001); /* (the Z80's low byte first in memory) */
    put16(0xA11100, 0), w(0x4EF9), l(loop);
    sega_test_use_own_z80(3);
    told = 0;
    sega_cpu_on_missed(tell, NULL);
    memset(&sega_cpu_counts, 0, sizeof(sega_cpu_counts));
    if (!sega_open(rom, rom_size, NULL, error, sizeof(error)))
    {
        check(0, error);
        return;
    }
    run(60);
    sega_cpu_on_missed(NULL, NULL);
    interrupts = ram8(0) << 8 | ram8(1);
    snprintf(line, sizeof(line), "interrupts while the Z80 is on a left-out instruction: %u interrupts, %u instructions missed, told of %u times",
             interrupts, (uint32_t)sega_cpu_counts.z80_missed, told);
    check(interrupts > 80 && sega_cpu_counts.z80_blocks > 100 && !sega_cpu_counts.z80_missed && !told, line);
    sega_close();
}

/* Two 68000 functions with one start, the second longer: the map of what is compiled (sega_m68k.c) has the longer
 * one's whole length, so the interpreter running its far part (here: after a jump into it) doesn't count it as missed. */
static void two_functions_one_start(void)
{
    char error[256];
    new_game("JUE");
    w(0x4EF9), l(0x1006);                                         /* jmp $1006: past the shorter one's end */
    at = 0x1000;
    w(0x4E71), w(0x4E71), w(0x4E71), w(0x4E71), w(0x4E71), w(0x60FE); /* nop x5; $100A: bra itself */
    sega_test_use_two_starts(0x1000, 4, 0x10);
    memset(&sega_cpu_counts, 0, sizeof(sega_cpu_counts));
    if (!sega_open(rom, rom_size, NULL, error, sizeof(error)))
    {
        check(0, error);
        return;
    }
    run(2);
    snprintf(line, sizeof(line), "two functions with one start: the longer one's far part isn't missed (%u of %u instructions missed)",
             (uint32_t)sega_cpu_counts.m68k_missed_rom, (uint32_t)sega_cpu_counts.m68k_interpreted);
    /* (missed: only move to sr and the jmp at the start, once each) */
    check(sega_cpu_counts.m68k_missed_rom == 2 && sega_cpu_counts.m68k_interpreted > 1000, line);
    sega_close();
}

/* own_z80 (make_code.py). The 68000 takes the bus now and then, copies its ten bytes of results, and at
 * the 100th time changes two of its instructions: ld a,n becomes ld b,n, and in the interrupt's answer, which
 * runs recompiled until then, inc a becomes dec a. */
static void z80_program(void)
{
    enum
    {
        PICTURES = 150
    };
    static const char* const how[] = {"interpreted", "recompiled", "interpreted, saved and loaded after every picture",
                                      "recompiled, saved and loaded after every picture",
                                      "recompiled, into a new console every 25 pictures",
                                      "recompiled, what changes left to the interpreter"};
    static uint8_t want[PICTURES][10];
    uint32_t mode, i, k, loop, missed = 0;
    for (mode = 0; mode < 6; mode++)
    {
        const int recompiled = mode == 1 || mode >= 3;
        uint32_t wrong = 0;
        char error[256];
        new_game("JUE");
        take_z80_bus();
        for (i = 0; i < 256; i++)
            put8(0xA00000 + i, own_z80[i]);
        for (i = 0; i < 10; i++)
            put8(0xA01E00 + i, 0);
        put16(0xA11200, 0), wait_loops(50), put16(0xA11100, 0), put16(0xA11200, 0x100);
        loop = at;
        w(0x5242), wait_loops(9000), put16(0xA11100, 0x100), wait_loops(20); /* addq.w #1,d2 ... */
        for (i = 0; i < 10; i++)
            copy8(0xA01E00 + i, 0xFF0000 + i);
        w(0x0C42), w(100), w(0x6610), put8(0xA00090, 0x06), put8(0xA00045, 0x3D); /* cmpi.w #100,d2; bne over both */
        put16(0xA11100, 0), w(0x4EF9), l(loop);
        sega_test_use_own_z80(mode == 5 ? 2 : recompiled);
        told = 0;
        sega_cpu_on_missed(tell, NULL);
        memset(&sega_cpu_counts, 0, sizeof(sega_cpu_counts));
        if (!sega_open(rom, rom_size, NULL, error, sizeof(error)))
            return;
        for (i = 0; i < PICTURES; i++)
        {
            uint8_t now[10];
            run(1);
            for (k = 0; k < 10; k++)
                now[k] = (uint8_t)ram8(k);
            if (!mode)
                memcpy(want[i], now, 10);
            wrong += memcmp(want[i], now, 10) != 0;
            if (mode == 2 || mode == 3 || (mode == 4 && i % 25 == 24))
            {
                size_t n;
                uint8_t* state = sega_save_state(&n);
                if (mode == 4)
                {
                    sega_close();
                    if (!sega_open(rom, rom_size, NULL, error, sizeof(error)))
                        return;
                }
                else
                    memset(sega_work_ram(), 0x55, 0x10000);
                wrong += !sega_load_state(state, n);
                free(state);
            }
        }
        snprintf(line, sizeof(line), "%s: %u of %u differ", how[mode], wrong, PICTURES);
        check(!wrong, line);
        if (!mode)
        {
            /* By hand: the interrupt line is held for one line of the picture, 228 of the Z80's clocks, and
             * the answer takes 150 with the interrupt itself: two a picture, but the program behind HALT
             * runs once. BC' and A' count interrupts. Changed, the program shows 1E00 where it counted. */
            const uint8_t* e = want[PICTURES - 1];
            const uint32_t interrupts = e[0] | e[1] << 8, bc = e[4] | e[5] << 8;
            snprintf(line, sizeof(line), "%u interrupts in %u pictures, BC' %04X, A' %02X, changed instructions %02X",
                     interrupts, PICTURES, bc, e[6], e[2]);
            check(interrupts >= 2 * PICTURES - 8 && interrupts <= 2 * PICTURES && bc - 0x1234 - interrupts < 3 &&
                      want[60][2] - want[40][2] == 20 && (uint8_t)(want[60][6] - want[40][6]) == 40 &&
                      (uint8_t)(want[149][2] - want[139][2]) == 20 && (uint8_t)(e[0] - e[2]) < 3 &&
                      (uint8_t)(want[139][6] - want[149][6]) == 20,
                  line);
        }
        check(recompiled ? sega_cpu_counts.z80_blocks > 100 : !sega_cpu_counts.z80_blocks,
              recompiled ? "  recompiled code ran" : "  only interpreted");
        if (mode == 1)
            missed = (uint32_t)sega_cpu_counts.z80_missed;
        if (mode == 5)
        {
            snprintf(line, sizeof(line), "  and nothing is missed: %u instructions, told of %u times (%u with the whole code)",
                     (uint32_t)sega_cpu_counts.z80_missed, told, missed);
            check(!sega_cpu_counts.z80_missed && !told && missed > 100, line);
        }
        sega_cpu_on_missed(NULL, NULL);
        sega_close();
    }
}

int sega_test_probes(const unsigned char* game, unsigned size)
{
    printf("regions\n");
    regions();
    printf("controllers, picture, sound\n");
    controllers();
    small_things();
    printf("interlaced pictures\n");
    interlaced();
    printf("saves in the cartridge\n");
    cartridge_saves();
    joined_cartridges();
    save_from_the_list();
    printf("addresses without a chip, files that don't fit\n");
    nobody_there();
    wrong_boards();
    printf("a game that stops\n");
    stopped_game();
    printf("the 68000's state\n");
    processor_states();
    printf("damaged states\n");
    damaged_states(game, size);
    other_kind_of_console();
    printf("a Z80 program of its own\n");
    z80_program();
    sound_programs_are_noted();
    ram_code_calls_are_noted();
    interrupts_on_left_out_code();
    two_functions_one_start();
    return failures;
}
