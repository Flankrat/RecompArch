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

static uint8_t rom[0x20000];
static uint32_t at;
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
    if (sega_open(rom, sizeof(rom), &o, error, sizeof(error)))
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
        if (!sega_open(rom, sizeof(rom), &o, error, sizeof(error)))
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

/* BlastEm gives up in the middle of a picture. No program is known that makes it (its reasons left are all
 * about opening and loading), so the test asks for it from inside: code that isn't recompiled is reported. */
void blastem_fatal_error(char* format, ...);
static int give_up;
static void in_the_middle(void* user, int z80, uint32_t address)
{
    (void)user, (void)z80, (void)address;
    if (give_up)
        blastem_fatal_error("made up by the test");
}
static void console_gives_up(void)
{
    size_t n, pairs = 1;
    const char* words;
    uint8_t* state;
    uint32_t loop, before;
    int first, second, after;
    new_game("JUE");
    loop = at;
    w(0x52B9), l(0xFF0000), w(0x41F9), l(loop), w(0x4ED0); /* addq.l #1,FF0000; again, by a jump that is reported */
    if (!begin(0))
        return;
    sega_cpu_on_missed(in_the_middle, NULL);
    run(5);
    state = sega_save_state(&n);
    before = ram8(2) << 8 | ram8(3);
    give_up = 1;
    first = sega_run(nothing);
    give_up = 0;
    second = sega_run(nothing);
    sega_sound(&pairs);
    sega_hang_count(&words);
    check(!first && !second && !pairs && !strcmp(words, "made up by the test"),
          "BlastEm gives up: the game stops, says why, and the program goes on");
    after = sega_load_state(state, n) && sega_run(nothing) && (ram8(2) << 8 | ram8(3)) != before;
    check(after, "a saved state gets it going again");
    free(state);
    give_up = 1;
    sega_run(nothing);
    give_up = 0;
    sega_cpu_on_missed(NULL, NULL);
    sega_close();
    new_game("JUE");
    if (begin(0))
    {
        check(sega_run(nothing), "and so does opening a game again");
        sega_close();
    }
}

/* own_z80 (make_code.py). The 68000 takes the bus now and then, copies its ten bytes of results, and at
 * the 100th time changes one of its instructions (ld a,n becomes ld b,n). */
static void z80_program(void)
{
    enum
    {
        PICTURES = 150
    };
    static const char* const how[] = {"interpreted", "recompiled", "interpreted, saved and loaded after every picture",
                                      "recompiled, saved and loaded after every picture",
                                      "recompiled, into a new console every 25 pictures"};
    static uint8_t want[PICTURES][10];
    uint32_t mode, i, k, loop;
    for (mode = 0; mode < 5; mode++)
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
        w(0x0C42), w(100), w(0x6608), put8(0xA00090, 0x06); /* cmpi.w #100,d2; bne over the next one */
        put16(0xA11100, 0), w(0x4EF9), l(loop);
        sega_test_use_own_z80(recompiled);
        memset(&sega_cpu_counts, 0, sizeof(sega_cpu_counts));
        if (!sega_open(rom, sizeof(rom), NULL, error, sizeof(error)))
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
                    if (!sega_open(rom, sizeof(rom), NULL, error, sizeof(error)))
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
                      (uint8_t)(want[149][2] - want[139][2]) == 20 && (uint8_t)(e[0] - e[2]) < 3,
                  line);
        }
        check(recompiled ? sega_cpu_counts.z80_blocks > 100 : !sega_cpu_counts.z80_blocks,
              recompiled ? "  recompiled code ran" : "  only interpreted");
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
    printf("addresses without a chip\n");
    nobody_there();
    printf("damaged states\n");
    damaged_states(game, size);
    printf("giving up\n");
    console_gives_up();
    printf("a Z80 program of its own\n");
    z80_program();
    return failures;
}
