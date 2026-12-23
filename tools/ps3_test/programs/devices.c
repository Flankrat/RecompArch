// SPDX-License-Identifier: GPL-3.0-or-later
// A controller, sound, and being asked to end. The controller's moves come from the test's script.
#include "ps3.h"

typedef struct { u64 channels, blocks, attributes; float level; } PortWish;
typedef struct { u32 index, status; u64 channels, blocks; u32 size, data; } PortConfig;
typedef struct { u32 most, connected, info, status[7], setting[7], can_do[7], type[7]; } PadInfo;
typedef struct { s32 length; u16 v[64]; } PadData;

static u32 port, queue;
static PortConfig config;
static volatile u32 blocks_played, stop;
static void player(u64 unused) // fills the block after the one being played, each time an event says that a new one has begun
{
    (void)unused;
    u32 n = 0;
    while (!stop)
    {
        if (call_all(130, queue, 0, 100000, 0, 0, 0).r3) break;
        const u64 now = *(volatile u64*)(u64)config.index;
        float* to = (float*)(u64)config.data + (now + 1) % config.blocks * 512;
        for (u32 k = 0; k < 256; k++, n++) to[2 * k] = (float)(n % 1000) / 1024, to[2 * k + 1] = -(float)(n % 1000) / 1024;
        blocks_played++;
    }
}
static volatile u64 told[3];
static void from_system(u64 what, u64 more, u64 argument)
{
    told[0] = what;
    told[1] = more;
    told[2] = argument;
}

static int test(int argc, char** argv)
{
    (void)argc;
    (void)argv;
    static PadInfo info;
    static PadData d;
    say_hex("before the start", (u32)pad_data(0, &d));
    say_hex("pads", (u32)pad_init(7));
    say_hex("twice", (u32)pad_init(7));
    pad_info2(&info);
    say_number("connected", info.connected);
    say_number("first", info.status[0]);
    say_number("second", info.status[1]);

    static const PortWish wish = { 2, 8, 0, 0 }, wrong = { 3, 8, 0, 0 };
    u64 key;
    say_hex("sound", (u32)audio_init());
    say_hex("three channels", (u32)audio_open(&wrong, &port));
    say_hex("port", (u32)audio_open(&wish, &port));
    audio_config(port, &config);
    say_number("status", config.status);
    say_number("size", config.size);
    say_hex("queue", (u32)audio_queue(&queue, &key) | (u32)audio_set_queue(key));
    const u64 id = start_thread(player, 0, 500);
    say_hex("playing", (u32)audio_start(port));
    audio_config(port, &config);
    say_number("status", config.status);

    const Function f = function_of((void*)from_system);
    util_register(1, f.w, 77);
    u32 news = 0;
    while (!told[0])
    {
        pad_data(0, &d);
        if (d.length)
        {
            news++;
            say_number("length", (u64)d.length);
            say_hex("buttons", (u32)d.v[2] << 8 | d.v[3]);
            say_hex("sticks", (u32)d.v[4] << 24 | (u32)d.v[5] << 16 | (u32)d.v[6] << 8 | d.v[7]);
        }
        util_check();
        call(141, 1000);
    }
    say_number("news", news);
    say_hex("told", (u32)told[0]);
    say_number("argument", told[2]);
    pad_set(0, 6);
    pad_data(0, &d);
    say_number("with everything", (u64)d.length);
    static const u8 motors[8] = { 1, 200 };
    say_hex("rumble", (u32)pad_rumble(0, motors));
    say_hex("ended", (u32)pad_end());

    while (blocks_played < 45) call(141, 5000);
    stop = 1;
    join(id);
    say_hex("quiet", (u32)audio_stop(port) | (u32)audio_remove_queue(key) | (u32)audio_close(port) | call(129, queue, 0) | (u32)audio_quit());

    s32 language;
    util_parameter(0x0111, &language);
    say_number("language", (u64)language);
    say_hex("module", (u32)module_loaded(9));
    say_hex("loaded", (u32)module_load(9) | (u32)module_loaded(9));
    say_hex("unloaded", (u32)module_unload(9));
    say_hex("again", (u32)module_unload(9));
    return 0;
}
