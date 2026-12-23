/* SPDX-License-Identifier: GPL-3.0-or-later */
/* recomparch_sega_test: the Genesis (runtime/retro_sega) with its own test program (genesis.s,
 * z80prog.s), which works most of the console's parts at once.
 *
 *  1. Interpreted: numbers the program works out, and those of its Z80, against what BlastEm with
 *     its own processors got (expected.inc), and pictures against kept ones.
 *  2. Recompiled code, for both processors: picture, sound and memory of every frame as before.
 *  3. The same with the whole console saved and loaded after every picture.
 *  4. A saved state loaded into a new console goes on as the old one did.
 *  5. Memory that changes under recompiled code; reset; opening what isn't a game.
 *  6. probes.c: small programs with one question each. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "sega_console.h"
#include "sega_test_code.h"

typedef struct Expected
{
    uint32_t frame;
    uint32_t sum; /* of the 68000's arithmetic, FF0004 */
    uint32_t z80; /* of what the Z80 read, FF0020 */
} Expected;
#include "expected.inc"
#include "genesis_rom.inc"

#define FRAMES 300
typedef struct Frame
{
    uint64_t picture, sound, memory;
} Frame;

static int failures;
static void check(int ok, const char* what)
{
    if (!ok)
        failures++;
    printf("%s %s\n", ok ? "  ok    " : "  FAILED", what);
}
static uint64_t mix(uint64_t h, const void* data, size_t n)
{
    const uint8_t* p = data;
    while (n--)
        h = (h ^ *p++) * 1099511628211ull;
    return h;
}
static uint64_t picture_hash(void)
{
    const SegaPicture p = sega_picture();
    uint64_t h = mix(14695981039346656037ull, &p.width, 4);
    uint32_t y;
    h = mix(h, &p.height, 4);
    for (y = 0; y < p.height; y++)
        h = mix(h, p.pixels + y * p.pitch, 4 * p.width);
    return h;
}
static uint32_t ram32(uint32_t at)
{
    const uint16_t* w = sega_work_ram() + at / 2;
    return (uint32_t)w[0] << 16 | w[1];
}
static uint16_t* pads_at(uint32_t frame)
{
    static uint16_t pads[SEGA_PADS];
    pads[0] = (uint16_t)(1u << (frame / 20 % 12));
    pads[1] = 0;
    return pads;
}
static void step(uint32_t frame, Frame* out)
{
    size_t pairs;
    const int16_t* s;
    sega_run(pads_at(frame));
    s = sega_sound(&pairs);
    out->picture = picture_hash();
    out->sound = mix(1, s, pairs * 4);
    out->memory = mix(1, sega_work_ram(), 0x10000);
}
static int start(int recompiled)
{
    char error[256];
    sega_test_use_code(recompiled);
    if (sega_open(genesis_rom, sizeof(genesis_rom), NULL, error, sizeof(error)))
        return 1;
    printf("  FAILED opening: %s\n", error);
    failures++;
    return 0;
}
static void write_picture(const char* path)
{
    const SegaPicture p = sega_picture();
    FILE* f = fopen(path, "wb");
    uint32_t x, y;
    if (!f)
        return;
    fprintf(f, "P6 %u %u 255\n", p.width, p.height);
    for (y = 0; y < p.height; y++)
        for (x = 0; x < p.width; x++)
        {
            const uint32_t v = p.pixels[y * p.pitch + x];
            fputc(v >> 16 & 255, f), fputc(v >> 8 & 255, f), fputc(v & 255, f);
        }
    fclose(f);
}

static Frame first[FRAMES];

static void same_as_first(const char* what, int save_every_frame)
{
    uint32_t i, wrong = 0, where = 0;
    char line[160];
    memset(&sega_cpu_counts, 0, sizeof(sega_cpu_counts));
    if (!start(1))
        return;
    for (i = 0; i < FRAMES; i++)
    {
        Frame f;
        step(i, &f);
        if (memcmp(&f, &first[i], sizeof(f)) && !wrong++)
            where = i;
        if (save_every_frame)
        {
            size_t size;
            uint8_t* state = sega_save_state(&size);
            memset(sega_work_ram(), 0xA5, 0x10000);
            sega_load_state(state, size);
            free(state);
        }
    }
    sega_close();
    snprintf(line, sizeof(line), "%s: %u of %u frames differ%s%u", what, wrong, FRAMES, wrong ? ", first " : " ", where);
    check(!wrong, line);
    check(sega_cpu_counts.m68k_blocks > 1000 && sega_cpu_counts.z80_blocks > 1000, "  the recompiled code ran");
}

int main(int argc, char** argv)
{
    uint32_t i, k;
    char error[256], line[160];
    size_t size = 0;
    uint8_t* state = NULL;

    printf("interpreted\n");
    if (!start(0))
        return 1;
    for (i = k = 0; i < FRAMES; i++)
    {
        step(i, &first[i]);
        if (k < sizeof(expected) / sizeof(expected[0]) && expected[k].frame == i)
        {
            snprintf(line, sizeof(line), "frame %u: sum %08X, Z80 %04X (BlastEm: %08X, %04X)", i, ram32(4),
                     ram32(0x20) >> 16, expected[k].sum, expected[k].z80);
            check(ram32(4) == expected[k].sum && ram32(0x20) >> 16 == expected[k].z80, line);
            snprintf(line, sizeof(line), "          picture %016llx", (unsigned long long)first[i].picture);
            check(first[i].picture == expected_pictures[k], line);
            k++;
        }
        if (argc > 2 && atoi(argv[1]) == (int)i)
            write_picture(argv[2]);
        if (i == 99)
            state = sega_save_state(&size);
    }
    check(sega_hang_count(NULL) == 0, "nothing a real console hangs at");
    check(sega_cpu_counts.m68k_blocks == 0 && sega_cpu_counts.z80_blocks == 0, "only interpreted");
    check(sega_save_size() == 0, "no memory in the cartridge");
    sega_close();

    printf("recompiled\n");
    same_as_first("as interpreted", 0);
    same_as_first("saved and loaded after every picture", 1);

    printf("saved states\n");
    if (start(1))
    {
        uint32_t wrong = 0;
        sega_load_state(state, size);
        for (i = 100; i < FRAMES; i++)
        {
            Frame f;
            step(i, &f);
            /* the first picture and the sound's filters hold a little of what was before */
            wrong += f.memory != first[i].memory || (i > 101 && f.picture != first[i].picture);
        }
        snprintf(line, sizeof(line), "interpreted, loaded into a new console, recompiled: %u of 200 frames differ", wrong);
        check(!wrong, line);
        sega_close();
    }
    free(state);

    printf("changed code\n");
    if (start(1))
    {
        /* Recompiled code only runs while its bytes are in memory: a game file with one instruction
         * changed has to do what the changed file says. */
        static uint8_t other[sizeof(genesis_rom)];
        uint32_t plain, changed;
        Frame f;
        for (i = 0; i < 40; i++)
            step(i, &f);
        plain = ram32(4);
        sega_close();
        memcpy(other, genesis_rom, sizeof(other));
        for (i = 0x200; i < 0x1000; i += 2) /* mulu #$C34F,d0 -> mulu #$C34E,d0 */
            if (other[i] == 0xC0 && other[i + 1] == 0xFC && other[i + 2] == 0xC3 && other[i + 3] == 0x4F)
                other[i + 3] = 0x4E;
        for (k = 0; k < 2; k++)
        {
            sega_test_use_code(k == 1);
            if (!sega_open(other, sizeof(other), NULL, error, sizeof(error)))
                break;
            for (i = 0; i < 40; i++)
                step(i, &f);
            if (k == 0)
                changed = ram32(4);
            else
                check(ram32(4) == changed && changed != plain, "a changed instruction in the cartridge counts");
            sega_close();
        }
    }

    printf("the rest\n");
    {
        Frame a[2], f;
        for (k = 0; k < 2; k++)
        {
            if (!start(1))
                return 1;
            for (i = 0; i < 50; i++)
                step(i, &f);
            sega_reset();
            for (; i < 60; i++)
                step(i, &a[k]);
            if (k)
                check(ram32(0) < 20 && !memcmp(&a[0], &a[1], sizeof(a[0])), "reset starts the game anew, the same way twice");
            sega_close();
        }
    }
    check(!sega_open(genesis_rom, 100, NULL, error, sizeof(error)), "a file that is too small is refused");
    {
        static uint8_t other[sizeof(genesis_rom)];
        memcpy(other, genesis_rom, sizeof(other));
        memcpy(other + 0x100, "SEGA 32X        ", 16);
        check(!sega_open(other, sizeof(other), NULL, error, sizeof(error)), "a 32X game is refused");
    }
    {
        const SegaOptions europe = {'E', 1};
        if (sega_open(genesis_rom, sizeof(genesis_rom), &europe, error, sizeof(error)))
        {
            check(sega_pictures_per_second() > 49 && sega_pictures_per_second() < 50, "a European console: 50 pictures a second");
            sega_close();
        }
        else
            check(0, error);
    }
    failures += sega_test_probes(genesis_rom, sizeof(genesis_rom));
    printf(failures ? "%d FAILED\n" : "all passed\n", failures);
    return failures != 0;
}
