// SPDX-License-Identifier: GPL-3.0-or-later
// Files of the game's own folder that the program changed and then removed or renamed: they have to stay gone, after a while and in the
// next run, although the installed ones are still there on the PC (lv2::Options::behind). With "again" it is the next run. See gone.txt.
#include "ps3.h"

#define DIR "/dev_hdd0/game/TESTOWN01/USRDIR"
static const char* const kFiles[] = { DIR "/level.txt", DIR "/other.txt", DIR "/data/deep.txt", DIR "/data/moved.txt" };
static char text[64];
static u32 put(const char* path, s32 flags, const char* what)
{
    s32 f = -1;
    u32 n = 0;
    u64 done;
    const u32 e = call(801, path, flags, &f, 0, 0, 0);
    if (e) return e;
    while (what[n]) n++;
    call(803, f, what, n, &done);
    return call(804, f);
}
static void look(const char* when)
{
    static u8 entry[258];
    u32 stat[13];
    say(when);
    say("\n");
    for (u32 k = 0; k < 4; k++)
    {
        s32 f = -1;
        u64 got = 0;
        say(kFiles[k] + sizeof DIR);
        if (call(801, kFiles[k], 0, &f, 0, 0, 0)) say_hex(" stat", call(808, kFiles[k], stat));
        else
        {
            memset(text, 0, sizeof text);
            fs_read(f, text, sizeof text - 1, &got);
            fs_close(f);
            say(" [");
            say(text);
            say("]\n");
        }
    }
    static const char* const kFolders[] = { DIR, DIR "/data" };
    for (u32 k = 0; k < 2; k++)
    {
        s32 f = -1;
        u64 got = 1;
        say("in it:");
        call(805, kFolders[k], &f);
        while (!call(806, f, entry, &got) && got) say(" "), say((const char*)entry + 2);
        say("\n");
        call(807, f);
    }
}
static int test(int argc, char** argv)
{
    (void)argv;
    if (argc > 1)
    {
        look("the next run");
        say_hex("not made if there is one", put(DIR "/level.txt", 0301, "new"));
        look("a new one");
        say_hex("removed", call(814, DIR "/level.txt"));
        call(141, 9000000);
        look("gone again");
        return 0;
    }
    say_hex("changed", put(DIR "/level.txt", 2, "LE"));
    say_hex("changed", put(DIR "/other.txt", 2, "OT"));
    say_hex("changed again", put(DIR "/other.txt", 2, "ot"));
    say_hex("changed", put(DIR "/data/deep.txt", 01001, "anew"));
    say_hex("removed", call(814, DIR "/level.txt"));
    say_hex("renamed", call(812, DIR "/data/deep.txt", DIR "/data/moved.txt"));
    look("at once");
    call(141, 9000000);
    look("after nine seconds");
    say_hex("the game's folder", call(812, DIR "/data", DIR "/away"));
    say_hex("removed", call(814, DIR "/other.txt"));
    return 0;
}
