// SPDX-License-Identifier: GPL-3.0-or-later
// Pictures a graphics card may still hold when their memory changes hands: given back, given back and taken anew; and a clear that
// means only the stencil, where the depth has 16 bits and no stencil. The card must come to the same as the processor (CardTest).
#include "commands.h"

enum { W = 320, H = 200, PITCH = W * 4, SIZE = 0x100000 };
static u32 io, local;
static void surface(u32 place, u32 offset, u32 format, u32 depth_offset, u32 targets)
{
    one(0, 0x194, place);
    one(0, 0x198, 0xFEED0000);
    MANY(0, 0x208, format, PITCH, offset, depth_offset, 0, 64);
    one(0, 0x22C, PITCH);
    one(0, 0x220, targets);
    MANY(0, 0x200, W << 16, H << 16);
    MANY(0, 0x8C0, W << 16, H << 16);
    one(0, 0x324, 0x01010101);
}
static void caught_up(void) // without a mark: nothing makes the card's picture come back
{
    flush();
    volatile u32* const control = gcm_control();
    while (control[0] != control[1]) call(141, 100);
}
static u32 take(u32* offset)
{
    u32 at = 0;
    const u32 e = call(348, SIZE, 0x400, &at);
    if (e) say_hex("memory", e);
    if (gcm_map(at, SIZE, offset)) say("not mapped\n");
    return at;
}

static int test(int argc, char** argv)
{
    (void)argc;
    (void)argv;
    call(348, SIZE, 0x400, &io);
    gcm_init(&context, 0x20000, SIZE, io);
    c = (Context*)(u64)context;
    struct { u32 local, main, local_size, main_size, a, b; } config;
    gcm_configuration(&config);
    local = config.local;

    // the program's own memory: cleared, looked at after a mark
    u32 offset, at = take(&offset);
    surface(0xFEED0001, offset, 1 << 8 | 2 << 5 | 8, 0x100000, 1);
    one(0, 0x1D90, 0xFF102030);
    one(0, 0x1D94, 0xF0);
    finish();
    say_hex("cleared", *(volatile u32*)(u64)(at + 40 * PITCH + 80));
    // cleared again, given back, taken anew and written: the new numbers stay
    one(0, 0x1D90, 0xFF405060);
    one(0, 0x1D94, 0xF0);
    caught_up();
    say_hex("given back", call(349, at));
    u32 again;
    call(348, SIZE, 0x400, &again);
    say(again == at ? "the same place\n" : "another place\n");
    volatile u32* const mine = (volatile u32*)(u64)again;
    for (u32 k = 0; k < SIZE / 4; k++) mine[k] = 0x12345678;
    finish();
    u32 other = 0;
    for (u32 k = 0; k < SIZE / 4; k++) other += mine[k] != 0x12345678;
    say_number("changed by somebody else", other);
    // the same, and nobody takes it
    surface(0xFEED0001, offset, 1 << 8 | 2 << 5 | 8, 0x100000, 1);
    one(0, 0x1D94, 0xF0);
    caught_up();
    say_hex("given back", call(349, again));
    finish();
    say("still here\n");

    // 16 bits of depth, written by the program; a clear of the stencil alone
    volatile u16* const depth = (volatile u16*)(u64)(local + 0x200000);
    for (u32 k = 0; k < H * PITCH / 2; k++) depth[k] = 0x5678;
    __asm__ volatile("sync");
    surface(0xFEED0000, 0x300000, 1 << 8 | 1 << 5 | 8, 0x200000, 0);
    one(0, 0x1D8C, 0);
    one(0, 0x1D94, 2);
    finish();
    say_hex("depth", depth[50 * PITCH / 2 + 100]);
    one(0, 0x1D8C, 0x1234);
    one(0, 0x1D94, 3);
    finish();
    say_hex("depth", depth[50 * PITCH / 2 + 100]);
    return 0;
}
