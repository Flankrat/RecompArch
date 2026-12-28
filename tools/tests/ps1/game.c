/* SPDX-License-Identifier: GPL-3.0-or-later */
/* A small game that uses the console's parts together, as real programs do: stars fall, a basket is moved by both controllers
 * (left and right), every star caught or missed makes a tone and counts, and the score goes to a file on the memory card and is
 * read back. Two pictures take turns, drawn from a list by DMA; the console's calls bring blanks, controllers and files.
 * -DROUNDS says how many blanks it lasts; it works out by itself what must be on the card and the screen. */
#include "console.h"
#include "calls.h"
__asm__(".section .start,\"ax\",@progbits\n.globl _start\n_start:\nj main\nnop\n.text\n");
void on_interrupt(void) {}
CALL(sys_open, 0xB0, 0x08); CALL(sys_wait, 0xB0, 0x0A); CALL(sys_enable, 0xB0, 0x0C); CALL(sys_initpad, 0xB0, 0x12); CALL(sys_startpad, 0xB0, 0x13);
CALL(file_open, 0xB0, 0x32); CALL(file_read, 0xB0, 0x34); CALL(file_write, 0xB0, 0x35); CALL(file_close, 0xB0, 0x36); CALL(file_delete, 0xB0, 0x45);
CALL(init_card, 0xB0, 0x4A); CALL(start_card, 0xB0, 0x4B); CALL(bu_init, 0xA0, 0x55);
#ifndef ROUNDS
#define ROUNDS 600
#endif
enum { STARS = 12, WIDE = 320, HIGH = 240, FLOOR = 216, RIGHT_KEY = 0x20, LEFT_KEY = 0x80, SAVE_EVERY = 150 };
#define SPU(n) R16(0x1F801C00 + (n))
static const char NAME[] = "bu00:BATEST-GAME0001";
typedef struct { u32 magic, saves, caught, missed, moves, sum, spare[25], check; } Save; /* 128 bytes */
static Save now, back;
static u8 pads[2][34];
static u32 list[2][512];
static u32 *at, *tail; /* where the next words go; the packet before, whose head points on */
static struct { s32 x, y, speed; u32 color; } star[STARS];
static u32 seed;
static u32 chance(u32 n) { seed = seed * 1664525u + 1013904223u; return (seed >> 16) % n; }

static void packet(const u32* words, u32 n)
{
    u32 k;
    *tail = (*tail & 0xFF000000u) | ((u32)at & 0xFFFFFFu);
    tail = at; *at++ = n << 24 | 0xFFFFFF;
    for (k = 0; k < n; k++) *at++ = words[k];
}
static void box(u32 color, s32 x, s32 y, u32 w, u32 h) { const u32 p[3] = { 0x60000000u | color, (u32)y << 16 | ((u32)x & 0xFFFF), h << 16 | w }; packet(p, 3); }
static void sprite(u32 color, s32 x, s32 y) { const u32 p[4] = { 0xE100050Au, 0x7D000000u | color, (u32)y << 16 | ((u32)x & 0xFFFF), 0 }; packet(p, 4); }
static void shaded(s32 x, s32 y)
{
    const u32 p[8] = { 0x380000FF, (u32)y << 16 | (u32)x, 0x0000FFFF, (u32)y << 16 | (u32)(x + 40), 0x00000040, (u32)(y + 12) << 16 | (u32)(x + 6), 0x00004040, (u32)(y + 12) << 16 | (u32)(x + 34) };
    packet(p, 8);
}
static void area(u32 top) /* draw into the picture that isn't shown */
{
    const u32 p[3] = { 0xE3000000u | top << 10, 0xE4000000u | (WIDE - 1) | (top + HIGH - 1) << 10, 0xE5000000u | top << 11 };
    packet(p, 3);
}

static void settle(u16 want) { while ((SPU(0x1AE) & 0x3F) != (want & 0x3F)) {} }
static void sound_start(void)
{
    u32 n;
    SPU(0x1AA) = 0xC000; settle(0);
    R32(0x1F801D80) = 0; R32(0x1F801D8C) = 0xFFFFFF; R32(0x1F801D90) = 0; R32(0x1F801D94) = 0; R32(0x1F801D98) = 0;
    SPU(0x1AC) = 4; SPU(0x1A6) = 0x2000 / 8; SPU(0x1A8) = 0x0700; /* one block, round and round: seven bytes up, seven down */
    for (n = 0; n < 7; n++) SPU(0x1A8) = n < 3 ? 0x5555 : n == 3 ? 0xBB55 : 0xBBBB;
    SPU(0x1AA) = 0xC010; while (SPU(0x1AE) & 0x400) {}
    SPU(0x1AA) = 0xC000; settle(0);
    for (n = 0; n < 2; n++) { SPU(16 * n) = n ? 0 : 0x1800; SPU(16 * n + 2) = n ? 0x1800 : 0; SPU(16 * n + 6) = 0x2000 / 8; SPU(16 * n + 8) = 0x000F; SPU(16 * n + 10) = 0x0009; }
    SPU(0x180) = 0x3FFF; SPU(0x182) = 0x3FFF;
}
/* caught: left and high; missed: right and low. When let go it dies away */
static void pitch(u32 voice) { SPU(16 * voice + 4) = voice ? 0x0600 : 0x1400; }

static u32 sum_of(const Save* s) { const u32* w = (const u32*)s; u32 n, x = 0x5A5A; for (n = 0; n < 31; n++) x = x * 31 + w[n]; return x; }
static u32 save(void)
{
    int fd = file_open(NAME, 2), n;
    if (fd < 0) { file_close(file_open(NAME, 1 << 16 | 0x200)); fd = file_open(NAME, 2); }
    now.saves++; now.check = sum_of(&now);
    n = file_write(fd, &now, 128); file_close(fd);
    return n == 128;
}
static u32 load(void)
{
    int fd = file_open(NAME, 1), n;
    if (fd < 0) return 0;
    n = file_read(fd, &back, 128); file_close(fd);
    return n == 128 && back.magic == 0x47414D45 && back.check == sum_of(&back);
}
int main(void)
{
    u32 frame, n, turn = 0, good = 0, bad = 0, playing[2] = { 0, 0 };
    s32 basket = 140;
    int blank;
    RESULTS[0] = 0; LISTEN = 0;
    seed = 12345;
    gpu_start(); GP1 = 0x03000001; fill(0, 0, 0, WIDE, 480); GP1 = 0x03000000;
    /* a star, 16 by 16, 15 bits a point; what is 0 stays open */
    gpu_ready(); GP0 = 0x01000000; GP0 = 0xA0000000; GP0 = 640; GP0 = 16u << 16 | 16;
    for (n = 0; n < 128; n++)
    {
        const s32 y = (s32)(n / 8) - 8, x = (s32)(n % 8) * 2 - 8;
        const u32 a = (u32)((x < 0 ? -x : x) * (y < 0 ? -y : y)) < 10, b = (u32)((x + 1 < 0 ? -x - 1 : x + 1) * (y < 0 ? -y : y)) < 10;
        GP0 = (a ? 0xFFFFu : 0) | (b ? 0xFFFF0000u : 0);
    }
    gpu_ready(); GP1 = 0x04000002; R32(0x1F8010F0) |= 0x800;
    sound_start();
    sys_initpad(pads[0], 34, pads[1], 34); init_card(1); sys_startpad(); start_card(); bu_init();
    blank = sys_open(0xF2000003, 2, 0x2000, 0); sys_enable(blank); unlock();
    now.magic = 0x47414D45; now.saves = now.caught = now.missed = now.moves = now.sum = 0;
    put(load()); /* a new card: nothing there */
    for (n = 0; n < STARS; n++) { star[n].x = (s32)chance(WIDE - 16); star[n].y = -(s32)chance(200) - 16; star[n].speed = 1 + (s32)chance(3); star[n].color = 0x404040 + chance(0xC0) * 0x10201; }
    for (frame = 0; frame < ROUNDS; frame++)
    {
        const u32 keys = ~(u32)((pads[0][2] | pads[0][3] << 8) & (pads[1][2] | pads[1][3] << 8)) & 0xFFFF; /* (either player) */
        const s32 before = basket;
        u32 tones = 0, end = 0;
        if (keys & LEFT_KEY) basket -= 5;
        if (keys & RIGHT_KEY) basket += 5;
        if (basket < 0) basket = 0;
        if (basket > WIDE - 40) basket = WIDE - 40;
        now.moves += basket != before;
        at = list[turn]; tail = at; *at++ = 0x00FFFFFF;
        area(turn ? HIGH : 0);
        box(0x301000, 0, 0, WIDE, HIGH); box(0x205020, 0, FLOOR + 12, WIDE, HIGH - FLOOR - 12);
        for (n = 0; n < STARS; n++)
        {
            star[n].y += star[n].speed;
            if (star[n].y >= FLOOR - 12)
            {
                if (star[n].x + 16 > basket && star[n].x < basket + 40) { now.caught++; tones |= 1; } else { now.missed++; tones |= 2; }
                star[n].x = (s32)chance(WIDE - 16); star[n].y = -(s32)chance(60) - 16; star[n].speed = 1 + (s32)chance(3);
            }
            if (star[n].y > -16) sprite(star[n].color, star[n].x, star[n].y);
        }
        shaded(basket, FLOOR);
        box(0x00FFFF, 4, 4, 1 + now.caught % 300, 3); box(0x0000FF, 4, 10, 1 + now.missed % 300, 3);
        for (n = 0; n < 2; n++)
        {
            if (tones >> n & 1) { pitch(n); playing[n] = 6; }
            else if (playing[n] && !--playing[n]) end |= 1u << n;
        }
        /* one write for both voices: of two within a sample's time (768 cycles) only the second counts */
        if (tones) R32(0x1F801D88) = tones;
        if (end) R32(0x1F801D8C) = end;
        now.sum = now.sum * 33 + (u32)basket + now.caught * 7 + now.missed;
        while (R32(0x1F8010A8) & 1u << 24) {}
        gpu_ready();
        sys_wait(blank);
        GP1 = 0x05000000u | (turn ? 0 : HIGH) << 10; /* shows the picture drawn last time */
        R32(0x1F8010A0) = (u32)list[turn] & 0xFFFFFF; R32(0x1F8010A4) = 0; R32(0x1F8010A8) = 0x01000401;
        turn ^= 1;
        LISTEN = frame > 60 && frame % SAVE_EVERY > 30 && frame % SAVE_EVERY < 130 ? 1 : 0;
        if (frame % SAVE_EVERY == SAVE_EVERY - 1)
        {
            if (save() && load() && back.caught == now.caught && back.sum == now.sum && back.saves == now.saves) good++; else bad++;
        }
    }
    LISTEN = 0; R32(0x1F801D8C) = 3;
    while (R32(0x1F8010A8) & 1u << 24) {}
    lock();
    put(good); put(bad); put(now.caught > 0); put(now.missed > 0); put(now.moves > 20); put(now.caught); put(now.missed); put(now.moves); put(now.sum); put(basket);
    end();
}
