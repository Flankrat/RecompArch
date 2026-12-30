// SPDX-License-Identifier: GPL-3.0-or-later
// Files of the game's own folder that the program changed and then removed or renamed: they have to stay gone, after a while and in the
// next run, although the installed ones are still there on the PC (lv2::Options::behind). With "again" it is the next run. See gone.txt.
#include "ps3.h"

#define DIR "/dev_hdd0/game/TESTOWN01/USRDIR"
static const char* const kFiles[] = { DIR "/level.txt", DIR "/other.txt", DIR "/data/deep.txt", DIR "/data/moved.txt", DIR "/data/extra.txt" };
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
    for (u32 k = 0; k < 5; k++)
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
    if (argc > 1 && argv[1][0] == 'l') // a name of 240 letters: the longest that can be written, with 15 more for the new contents
    {
        static char path[sizeof DIR + 241] = DIR "/";
        memset(path + sizeof DIR, 'n', 240);
        say_hex("a long name, changed", put(path, 2, "LONG"));
        say_hex("removed", call(814, path));
        call(141, 9000000);
        return 0;
    }
    if (argc > 1 && argv[1][0] == 's') // what is there now
    {
        s32 f = -1;
        u64 got = 0;
        const u32 e = call(801, DIR "/other.txt", 0, &f, 0, 0, 0);
        if (e) return say_hex("other.txt", e), 0;
        fs_read(f, text, sizeof text - 1, &got);
        fs_close(f);
        say("other.txt ["), say(text), say("]\n");
        return 0;
    }
    if (argc > 1 && (argv[1][0] == 'b' || argv[1][0] == 'w')) // removes one and begins to write it anew, but never gets done (w: after a long wait)
    {
        s32 f = -1;
        u64 done;
        if (call(814, DIR "/other.txt") || call(801, DIR "/other.txt", 01101, &f, 0, 0, 0) || call(803, f, "ne", 2, &done)) return 1;
        call(141, argv[1][0] == 'w' ? 9000000 : 1000);
        put(DIR "/begun.txt", 0101, "x"); // (whoever ends this one waits for it)
        for (;;) call(141, 100000);
    }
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
    s32 f = -1;
    call(801, DIR "/data/extra.txt", 0, &f, 0, 0, 0);
    say_hex("never changed, open", call(814, DIR "/data/extra.txt"));
    call(804, f);
    say_hex("never changed", call(814, DIR "/data/extra.txt"));
    say_hex("once more", call(814, DIR "/data/extra.txt"));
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
