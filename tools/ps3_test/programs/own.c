// SPDX-License-Identifier: GPL-3.0-or-later
// A game's own folder: its files as they were installed, and what it writes there itself. On the PC these are two folders
// (lv2::Options::behind), which the program must not notice; the installed one must stay as it is. What it should print is in own.txt.
#include "ps3.h"

#define DIR "/dev_hdd0/game/TESTOWN01"
static char text[256];
static void show(const char* path)
{
    s32 f = -1;
    u64 got = 0;
    const s32 e = fs_open(path, 0, &f, 0, 0);
    say(path);
    if (e) return say_hex("", (u32)e);
    memset(text, 0, sizeof text);
    fs_read(f, text, sizeof text - 1, &got);
    fs_close(f);
    say(" [");
    say(text);
    say("]\n");
}
static void put(const char* path, s32 flags, const char* what)
{
    s32 f = -1;
    u32 n = 0;
    u64 done;
    const u32 e = call(801, path, flags, &f, 0, 0, 0);
    say("write ");
    say(path);
    if (e) return say_hex("", e);
    while (what[n]) n++;
    call(803, f, what, n, &done);
    say_hex("", call(804, f));
}
static void list(const char* path)
{
    s32 f = -1;
    static u8 entry[258];
    u64 got = 1;
    say(path);
    const u32 e = call(805, path, &f);
    if (e) return say_hex("", e);
    while (!call(806, f, entry, &got) && got)
    {
        say(entry[0] == 1 ? " folder:" : " ");
        say((const char*)entry + 2);
    }
    say("\n");
    call(807, f);
}
static int test(int argc, char** argv)
{
    u32 stat[13];
    if (argc < 1) return 1;
    say(argv[0]);
    say("\n");
    show(DIR "/USRDIR/level.txt");
    show("/app_home/level.txt");
    list(DIR "/USRDIR");
    say_hex("stat", call(808, DIR "/USRDIR/data", stat));
    say_hex("a folder", stat[0] >> 12);
    // what it changes
    put(DIR "/USRDIR/level.txt", 2, "LE");             // the first two letters
    show(DIR "/USRDIR/level.txt");
    put(DIR "/USRDIR/score.txt", 0101 | 01000, "100"); // a new one
    show(DIR "/USRDIR/score.txt");
    put(DIR "/USRDIR/data/deep.txt", 01001, "anew");   // cut to nothing, in a folder that is only the game's so far
    show(DIR "/USRDIR/data/deep.txt");
    put(DIR "/USRDIR/data/own.txt", 0101, "own");
    list(DIR "/USRDIR/data");
    list(DIR "/USRDIR");
    put(DIR "/USRDIR/data/deep.txt", 0301, "x");       // only if there is none
    put(DIR "/USRDIR/other.txt", 0301, "x");           // (one of the game's)
    // folders, removing, renaming
    say_hex("folder there", call(811, DIR "/USRDIR/data", 0777));
    say_hex("folder in it", call(811, DIR "/USRDIR/more/new", 0777));
    list(DIR "/USRDIR/more");
    say_hex("rename the game's", call(812, DIR "/USRDIR/other.txt", DIR "/USRDIR/x.txt"));
    say_hex("rename over it", call(812, DIR "/USRDIR/score.txt", DIR "/USRDIR/other.txt"));
    say_hex("remove the game's", call(814, DIR "/USRDIR/other.txt")); // (its own folder stays as it is: the PC's side looks)
    show(DIR "/USRDIR/other.txt");
    say_hex("rename its own", call(812, DIR "/USRDIR/score.txt", DIR "/USRDIR/more/score.txt"));
    show(DIR "/USRDIR/more/score.txt");
    say_hex("remove its own", call(814, DIR "/USRDIR/more/score.txt"));
    say_hex("remove the game's folder", call(813, DIR "/USRDIR/more"));
    show(DIR "/USRDIR/nothing.txt");
    // a disc
    show("/dev_bdvd/disc.txt");
    put("/dev_bdvd/disc.txt", 2, "x");
    put("/dev_bdvd/new.txt", 0101, "x");
    say_hex("folder on the disc", call(811, "/dev_bdvd/new", 0777));
    say_hex("remove from the disc", call(814, "/dev_bdvd/disc.txt"));
    say_hex("rename on the disc", call(812, "/dev_bdvd/disc.txt", "/dev_bdvd/x.txt"));
    return 0;
}
