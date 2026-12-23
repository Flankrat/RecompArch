// SPDX-License-Identifier: GPL-3.0-or-later
// Hands the graphics processor what stands in a file, and writes back what comes of it. The lists are made by
// tools/tests/ps3_drawings.py, which also knows what has to come out: so hundreds of small cases need no program of their own.
// The file /dev_hdd0/list holds words: 1, a place in the graphics memory, a number, so many words for that place; 2, a number (up to 256),
// so many words of commands; 3, a place, a number: that many words from there go to /dev_hdd0/result, once everything before is done; 0: the end.
#include "commands.h"

static u32 words[0x8000];
static u32 file, back;
static int take(u32* to, u32 count)
{
    u64 n;
    return call(802, file, to, 4 * count, &n) == 0 && n == 4 * count;
}
static int test(int argc, char** argv)
{
    (void)argc;
    (void)argv;
    u32 io, what, done = 0;
    u64 n;
    call(348, 0x200000, 0x400, &io);
    gcm_init(&context, 0x20000, 0x100000, io);
    c = (Context*)(u64)context;
    struct { u32 local, main, local_size, main_size, a, b; } config;
    gcm_configuration(&config);
    if (call(801, "/dev_hdd0/list", 0, &file, 0, 0, 0) || call(801, "/dev_hdd0/result", 01102, &back, 0666, 0, 0)) return 1;
    say_hex("graphics memory", config.local_size);
    for (; take(&what, 1) && what; done++)
    {
        u32 place = 0, count;
        if (what != 2 && !take(&place, 1)) return 2;
        if (!take(&count, 1)) return 2;
        if (what == 2)
        {
            if (count > 256 || !take(words, count)) return 3;
            room(count);
            for (u32 k = 0; k < count; k++) put(words[k]);
            continue;
        }
        finish(); // (what is drawn may still read there, or write)
        for (volatile u32* at = (volatile u32*)(u64)(config.local + place); count;)
        {
            const u32 part = count < 0x8000 ? count : 0x8000;
            if (what == 1 && !take(words, part)) return 4;
            for (u32 k = 0; k < part; k++, at++)
                if (what == 1) *at = words[k];
                else words[k] = *at;
            if (what == 3 && call(803, back, words, 4 * part, &n)) return 5;
            count -= part;
        }
    }
    say_number("parts", done);
    call(804, back);
    return 0;
}
