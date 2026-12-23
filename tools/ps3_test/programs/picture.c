// SPDX-License-Identifier: GPL-3.0-or-later
// Pictures without 3D: clearing, copying, scaling, showing two buffers in turn, waiting for the graphics processor. The
// commands are written out by hand, as PSL1GHT's librsx (MIT) writes them. The test knows every pixel.
#include "ps3.h"

typedef struct { u32 begin, end, current, callback; } Context;
static Context* c;
static u32 context;
static void room(u32 n) // for a whole command: it can't go on in the next part
{
    if (c->current + 4 * n > c->end) // the part is full: whoever gave us the list knows what to do
    {
        const u32* const d = (const u32*)(u64)c->callback;
        register u64 r3 __asm__("3") = context;
        register u64 r4 __asm__("4") = n;
        register u64 code __asm__("5") = d[0];
        __asm__ volatile("mr 31,2\n stdu 1,-128(1)\n mtctr 5\n bctrl\n addi 1,1,128\n mr 2,31" : "+r"(r3), "+r"(r4), "+r"(code) : : "0", "6", "7", "8", "9", "10", "11", "12", "31", "ctr", "lr", "cr0", "cr1", "cr5", "cr6", "cr7", "xer", "memory");
    }
}
static void put(u32 v)
{
    *(volatile u32*)(u64)c->current = v;
    c->current += 4;
}
static void one(u32 unit, u32 method, u32 v) { room(2); put(1 << 18 | unit << 13 | method); put(v); }
static void many(u32 unit, u32 method, u32 n, const u32* v)
{
    room(n + 1);
    put(n << 18 | unit << 13 | method);
    while (n--) put(*v++);
}
#define MANY(unit, method, ...) do { const u32 v_[] = { __VA_ARGS__ }; many(unit, method, sizeof v_ / 4, v_); } while (0)
static void flush(void)
{
    u32 offset;
    gcm_offset(c->current, &offset);
    __asm__ volatile("sync");
    gcm_control()[0] = offset;
}
static u32 mark = 100;
static void finish(void) // waits until everything has been done
{
    one(0, 0x1D6C, 16 * 255); // the mark goes through the end of the pipe, where red and blue change places
    one(0, 0x1D70, (mark & 0xFF00FF00) | (mark >> 16 & 255) | (mark & 255) << 16);
    flush();
    while (*gcm_label(255) != mark) call(141, 30);
    mark++;
}

enum { W = 1280, H = 720, PITCH = W * 4 };
static void target(u32 offset)
{
    one(0, 0x194, 0xFEED0000);
    one(0, 0x198, 0xFEED0000);
    MANY(0, 0x208, 1 << 8 | 2 << 5 | 5, PITCH, offset, 0x1000000, 0, 64);
    one(0, 0x22C, PITCH);
    one(0, 0x220, 1);
    MANY(0, 0x200, W << 16, H << 16);
}
static void clear(u32 x, u32 y, u32 w, u32 h, u32 colour)
{
    MANY(0, 0x8C0, w << 16 | x, h << 16 | y);
    one(0, 0x1D90, colour);
    one(0, 0x1D8C, 0xFFFFFF00);
    one(0, 0x1D94, 0xF3);
}
static volatile u32 beats, flips;
static void on_beat(u64 head) { beats += (u32)head; }
static void on_flip(u64 head) { flips += (u32)head; }

static int test(int argc, char** argv)
{
    (void)argc;
    (void)argv;
    u32 io;
    call(348, 0x200000, 0x400, &io);
    say_hex("start", (u32)gcm_init(&context, 0x20000, 0x100000, io));
    c = (Context*)(u64)context;
    say_hex("again", (u32)gcm_init(&context, 0x20000, 0x100000, io));
    struct { u32 local, main, local_size, main_size, a, b; } config;
    gcm_configuration(&config);
    say_number("own memory", config.local_size >= 200u << 20);
    u16 size[2];
    say_number("720p", (u64)video_available(0, 2, 0, 0));
    video_resolution(2, size);
    say_number("wide", size[0]);
    const struct { u8 mode, format, aspect, pad[9]; u32 pitch; } video = { 2, 0, 0, { 0 }, PITCH };
    say_hex("video", (u32)video_configure(0, &video, 0, 0));
    const Function beat = function_of((void*)on_beat), flip = function_of((void*)on_flip);
    gcm_beat_handler(beat.w);
    gcm_flip_handler(flip.w);
    finish();

    // two buffers, 4 MiB apart; pictures in the second MiB of our memory, which has to be opened first
    u32 offset, back;
    say_hex("not open yet", (u32)gcm_offset(io + 0x100000, &offset));
    say_hex("opened", (u32)gcm_map(io + 0x100000, 0x100000, &offset));
    say_number("at", offset);
    gcm_address(offset + 5, &back);
    say_number("and back", back - io);
    for (u32 k = 0; k < 2; k++) gcm_buffer(k, k * 0x400000, PITCH, W, H);
    u32* const picture = (u32*)(u64)(io + 0x100000);
    for (u32 y = 0; y < 64; y++)
        for (u32 x = 0; x < 64; x++) picture[y * 64 + x] = 0xFF000000 | x * 4 << 16 | y * 4 << 8 | (x ^ y);
    u16* const small = (u16*)(u64)(io + 0x110000); // 5, 6 and 5 bits
    for (u32 y = 0; y < 16; y++)
        for (u32 x = 0; x < 16; x++) small[y * 16 + x] = (u16)(x * 2 << 11 | y * 4 << 5 | 7);

    for (u32 n = 0; n < 4; n++)
    {
        const u32 to = (n & 1) * 0x400000;
        target(to);
        clear(0, 0, W, H, 0xFF102030 + n);
        clear(100, 50, 200, 100, 0xFFC00000);
        one(0, 0x324, 0x00010000); // red only
        clear(200, 100, 200, 100, 0xFF55AAFF);
        one(0, 0x324, 0x01010101);
        // the picture as it is, line by line
        MANY(1, 0x184, 0xFEED0001, 0xFEED0000);
        MANY(1, 0x30C, offset, to + 300 * PITCH + 400 * 4, 256, PITCH, 256, 64, 1 << 8 | 1, 0);
        // three times as large
        one(6, 0x184, 0xFEED0001);
        one(3, 0x188, 0xFEED0000);
        one(6, 0x198, 0x313371C3);
        MANY(3, 0x300, 0xA, PITCH << 16 | 64, 0, to);
        MANY(6, 0x2FC, 1, 3, 3, 0, H << 16 | W, 300 << 16 | 600, 192 << 16 | 192, (1 << 20) / 3, (1 << 20) / 3);
        MANY(6, 0x400, 64 << 16 | 64, 2 << 16 | 256, offset, 0);
        // from 16 to 32 bits, twice as large, cut off on the right
        MANY(6, 0x2FC, 1, 7, 3, 0, H << 16 | 920, 300 << 16 | 900, 32 << 16 | 32, 1 << 19, 1 << 19);
        MANY(6, 0x400, 16 << 16 | 16, 2 << 16 | 32, offset + 0x10000, 0);
        // eight pixels that stand among the commands
        MANY(3, 0x300, 0xB, 0x1000 << 16 | 0x1000);
        one(3, 0x30C, to + 10 * PITCH);
        MANY(5, 0x304, 4, 1 << 16 | 8, 1 << 16 | 8);
        MANY(5, 0x400, 0xFF000001, 0xFF000002, 0xFF000003, 0xFF000004, 0xFF000005, 0xFF000006, 0xFF000007, 0xFF000008);
        gcm_reset_status();
        if (gcm_flip(context, n & 1)) say("flip failed\n");
        flush();
        gcm_wait_flip(context);
        while (gcm_status()) call(141, 200);
    }
    finish();
    // enough to need every part of the list, several times over
    for (u32 k = 0; k < 40000; k++) one(0, 0x100, k);
    one(0, 0x50, 4711);
    flush();
    while (gcm_control()[2] != 4711) call(141, 30);
    say_number("depth", *(u32*)(u64)(config.local + 0x1000000 + 60 * PITCH + 800));
    say_number("a pixel read back", *(u32*)(u64)(config.local + 0x400000) & 0xFFFFFF);
    call(141, 20000);
    say_number("flips", flips);
    say(beats >= 5 && beats < 60 ? "beats\n" : "wrong number of beats\n");
    return 0;
}
