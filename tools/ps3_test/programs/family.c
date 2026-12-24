// SPDX-License-Identifier: GPL-3.0-or-later
// A small "game" for tools/tests/test_ps3_family.py: it shows a picture (blue; red while the cross is held), plays a
// tone, says which buttons it is given, keeps a save, and leaves when it is asked to. Files in /app_home that the
// test puts there make it behave badly: saver (writes a save again and again and never
// listens), saver_inside (the same into the file that is there), stubborn (never listens), fault (uses memory that isn't there), ends (leaves by itself).
#include "commands.h"

typedef struct { u64 channels, blocks, attributes; float level; } PortWish;
typedef struct { u32 index, status; u64 channels, blocks; u32 size, data; } PortConfig;
typedef struct { s32 length; u16 v[64]; } PadData;
enum { W = 1280, H = 720, PITCH = W * 4 };

static u32 port, queue;
static PortConfig config;
static void player(u64 unused)
{
    (void)unused;
    u32 n = 0;
    while (!call_all(130, queue, 0, 0, 0, 0, 0).r3)
    {
        const u64 now = *(volatile u64*)(u64)config.index;
        float* const to = (float*)(u64)config.data + (now + 1) % config.blocks * 512;
        for (u32 k = 0; k < 256; k++, n++) to[2 * k] = n % 96 < 48 ? 0.5f : -0.5f, to[2 * k + 1] = 0.25f; // 500 Hz on the left
    }
}
static volatile u32 leave, nowhere = 0x40;
static void from_system(u64 what, u64 more, u64 argument)
{
    (void)more;
    (void)argument;
    if (what == 0x101) leave = 1;
}
static u32 there(const char* path)
{
    s32 f;
    if (fs_open(path, 0, &f, 0, 0)) return 0;
    fs_close(f);
    return 1;
}
static void save(u32 count)
{
    s32 f;
    u64 done;
    call(811, "/dev_hdd0/game/FAMILY001", 0777);
    say_hex("save", call(801, "/dev_hdd0/game/FAMILY001/save", 01102, &f, 0666, 0, 0));
    call(803, f, &count, 4, &done);
    call(804, f);
}

static void save_for_ever(s32 flags) // 64 pieces of 1 KiB, all with the number of the save
{
    static u32 piece[256];
    call(811, "/dev_hdd0/game/FAMILY001", 0777);
    for (u32 n = 1;; n++)
    {
        s32 f;
        u64 done;
        for (u32 k = 0; k < 256; k++) piece[k] = n;
        if (call(801, "/dev_hdd0/game/FAMILY001/big", flags, &f, 0666, 0, 0)) continue;
        for (u32 k = 0; k < 64; k++) call(803, f, piece, 1024, &done);
        call(804, f);
        if (n == 1) say("the first is written\n");
    }
}

static int test(int argc, char** argv)
{
    (void)argc;
    say(argv[0]);
    say("\n");
    s32 f;
    u64 got;
    u32 count = 0;
    if (!fs_open("/dev_hdd0/game/FAMILY001/save", 0, &f, 0, 0))
    {
        fs_read(f, &count, 4, &got);
        fs_close(f);
    }
    say_number("played before", count);
    const u32 stubborn = there("/app_home/stubborn"), fault = there("/app_home/fault"), ends = there("/app_home/ends");
    if (there("/app_home/saver")) save_for_ever(01102);
    if (there("/app_home/saver_inside")) save_for_ever(0102);

    u32 io;
    call(348, 0x100000, 0x400, &io);
    gcm_init(&context, 0x20000, 0x100000, io);
    c = (Context*)(u64)context;
    for (u32 k = 0; k < 2; k++) gcm_buffer(k, k * 0x400000, PITCH, W, H);
    pad_init(1);
    static const PortWish wish = { 2, 8, 0, 0 };
    u64 key;
    audio_init();
    audio_open(&wish, &port);
    audio_config(port, &config);
    audio_queue(&queue, &key);
    audio_set_queue(key);
    start_thread(player, 0, 500);
    audio_start(port);
    const Function told = function_of((void*)from_system);
    util_register(0, told.w, 0);

    static PadData d;
    u32 buttons = 0, sticks = 0x80808080;
    s64 last = system_time();
    for (u32 n = 0; !leave && !(ends && n == 30); n++)
    {
        const s64 now = system_time();
        if (now - last > 400000) say("the clock jumped\n");
        last = now;
        pad_data(0, &d);
        if (d.length)
        {
            const u32 b = (u32)d.v[2] << 8 | d.v[3], s = (u32)d.v[4] << 24 | (u32)d.v[5] << 16 | (u32)d.v[6] << 8 | d.v[7];
            if (b != buttons) say_hex("buttons", b);
            if (s != sticks) say_hex("sticks", s);
            if ((b ^ buttons) & 0x20)
            {
                const u8 motors[8] = { b >> 5 & 1, b & 0x20 ? 200 : 0 };
                pad_rumble(0, motors);
            }
            buttons = b, sticks = s;
        }
        one(0, 0x194, 0xFEED0000);
        MANY(0, 0x208, 1 << 8 | 2 << 5 | 5, PITCH, (n & 1) * 0x400000);
        one(0, 0x220, 1);
        MANY(0, 0x200, W << 16, H << 16);
        MANY(0, 0x8C0, W << 16, H << 16);
        one(0, 0x324, 0x01010101);
        one(0, 0x1D90, buttons & 0x40 ? 0xFFC01020 : 0xFF1020C0);
        one(0, 0x1D94, 0xF0);
        gcm_reset_status();
        gcm_flip(context, n & 1);
        flush();
        gcm_wait_flip(context);
        while (gcm_status()) call(141, 200);
        if (fault && n == 10) *(volatile u32*)(u64)nowhere = 1;
        if (!stubborn) util_check();
    }
    save(count + 1);
    say(leave ? "asked to leave\n" : "leaves by itself\n");
    process_exit(5);
}
