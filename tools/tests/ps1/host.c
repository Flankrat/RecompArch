/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Runs a PlayStation program in the core without a window, until its `break`, and prints the numbers it left at 801F0000,
 * then one line about the run. Every frame other buttons are pressed on both controllers.
 *
 *   host PROGRAM FRAMES compiled|interpreted [DISC.CUE [LETTERS]]   (its region letters; "-": a disc without any) */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "ps1_join_api.h"
#include "ps1_machine.h"
#include "ps1_system.h"

/* the pieces of compiled code: the program, and what PIECES names besides */
#ifndef PIECES
#define PIECES
#endif
#define PIECE(name) extern const MipsPiece mips_piece_##name;
PIECE(main) PIECES
#undef PIECE
#define PIECE(name) &mips_piece_##name,
static const MipsPiece* const pieces[] = { PIECE(main) PIECES };

static int ended;
static long long now, ended_at;

/* what came out while the program had LISTEN at 1, 2, 3: how loud each side was at most, how often it went from below to
 * above 0 in ten frames */
static struct { int peak[2], waves[2], frames; } heard[4];
static void listen(const Ps1Frame* f, uint32_t which)
{
    static int below[2];
    uint32_t i;
    if (which < 1 || which > 3) return;
    heard[which].frames++;
    for (i = 0; i < f->sound_frames * 2; i++)
    {
        const int v = f->sound[i], side = i & 1;
        if (abs(v) > heard[which].peak[side]) heard[which].peak[side] = abs(v);
        if (v < 0) below[side] = 1;
        else if (v > 0 && below[side]) { below[side] = 0; heard[which].waves[side]++; }
    }
}

static void text(char c) { fputc(c, stderr); }
static int on_system(MipsState* s)
{
    if (s->pc == 0x80000080u && (s->cop0[13] >> 2 & 31) == 9)
    {
        if (!ended) { ended = 1; ended_at = now + s->cycles; }
        s->cycles += 2000; /* the console goes on, so that the last picture is shown */
        return 1;
    }
    return ps1_system(s);
}
static uint32_t word(const uint8_t* p) { return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; }

int main(int argc, char** argv)
{
    static uint8_t program[2 << 20];
    Ps1Frame f;
    MipsState* s;
    uint8_t* ram;
    uint32_t n, i, k, picture = 2166136261u;
    int32_t x, y;
    FILE* file;
    if (argc < 4 || !(file = fopen(argv[1], "rb"))) return 2;
    n = (uint32_t)fread(program, 1, sizeof program, file);
    fclose(file);
    if (n < 2048 || !ps1_machine_open(false) || !ps1_join_init(on_system)) return 2;
    if (argc > 4 && !ps1_machine_disc(argv[4], argc < 6 ? "SCEA" : argv[5][0] == '-' ? NULL : argv[5])) { printf("the disc can't be opened\n"); return 2; }
    for (i = 0; argv[3][0] == 'c' && i < sizeof pieces / sizeof *pieces; i++) if (!ps1_join_add(pieces[i])) return 2;
    {
        /* the second card: sector 100 full of 5Ah */
        static uint8_t card[PS1_CARD_SIZE];
        memset(card + 100 * 128, 0x5A, 128);
        ps1_machine_card_put(1, card);
    }
    ram = ps1_machine_ram();
    s = ps1_join_state();
    ps1_system_start(s, text);
    if (argc > 4)
    {
        /* a console shows its logo while the disc comes up to speed */
        s->cop0[13] = 9 << 2;
        ps1_join_start(0x80000080u);
        for (k = 0; k < 600 && !ps1_machine_disc_ready(); k++) ps1_machine_frame(&f);
        if (k == 0 || k == 600) { printf("the drive was ready after %u frames\n", k); return 2; }
        ended = 0;
        s->cop0[13] = 0;
    }
    memcpy(ram + (word(program + 0x18) & 0x1FFFFF), program + 2048, n - 2048);
    ps1_join_written(word(program + 0x18), n - 2048);
    s->r[29] = 0x801FFF00u;
    s->compiled = s->interpreted = 0;
    ps1_join_start(word(program + 0x10));
    for (k = 0; k < (uint32_t)atoi(argv[2]); k++)
    {
        ps1_machine_pad(0, (uint16_t)(k * 0x111));
        ps1_machine_pad(1, (uint16_t)(k * 0x1003));
        const uint32_t listening = word(ram + 0x1EFF00); /* (from a frame's start) */
        ps1_machine_frame(&f);
        listen(&f, listening);
        now += f.cycles;
    }
    n = word(ram + 0x1F0000);
    for (i = 1; i <= n && i < 1000; i++) printf("%x ", word(ram + 0x1F0000 + 4 * i));
    for (y = 0; y < f.height; y++)
        for (x = 0; x < f.width; x++) picture = (picture ^ (f.pixels[(f.y + y) * f.pitch + f.x + x] & 0xFFFFFF)) * 16777619u;
    printf("\nended=%d at=%lld compiled=%llu interpreted=%llu size=%dx%d picture=%x\n", ended, ended_at, (unsigned long long)s->compiled,
           (unsigned long long)s->interpreted, (int)f.width, (int)f.height, picture);
    for (i = 1; i < 4; i++)
        if (heard[i].frames)
            printf("sound%u=%d/%d/%d/%d\n", (unsigned)i, heard[i].peak[0], heard[i].waves[0] * 10 / heard[i].frames, heard[i].peak[1], heard[i].waves[1] * 10 / heard[i].frames);
    for (k = 0; k < 3; k++)
        for (i = 0; i < 256; i++) if (ps1_system_unknown(k, i)) printf("unknown=%c%02x\n", 'A' + (int)k, i);
    for (i = 0; i < 2; i++)
    {
        /* what the program wrote to its cards goes beside the program, where the test looks at it */
        const uint8_t* card = ps1_machine_card_changed(i);
        char name[1024];
        if (!card || snprintf(name, sizeof name, "%s.card%u", argv[1], (unsigned)i) >= (int)sizeof name || !(file = fopen(name, "wb"))) continue;
        printf("card%u=%u\n", (unsigned)i, (unsigned)fwrite(card, 1, PS1_CARD_SIZE, file));
        fclose(file);
    }
    ps1_join_free();
    ps1_machine_close();
    ps1_machine_close(); /* (closed once more does nothing: ps1_play.c does it when opening fails) */
    return 0;
}
