// SPDX-License-Identifier: GPL-3.0-or-later
// Files and folders, by system call and through the library.
#include "ps3.h"

typedef struct { s32 mode, uid, gid; s64 accessed, modified, changed; u64 size, block; } __attribute__((packed)) Stat;
static u8 data[100000], back[100000];

typedef struct { u8 type, length; char name[256]; } Entry;
static void list(const char* folder)
{
    u32 f;
    u64 n;
    Entry e;
    call(805, folder, &f);
    while (call(806, f, &e, &n) == 0 && n) say(e.type == 1 ? "folder " : "file "), say(e.name), say("\n");
    call(807, f);
}
static void written_anew(void) // everybody sees the new contents of a file that is still open, and nobody another file beside it
{
    u32 f, g, h;
    u64 n;
    Stat s;
    call(811, "/dev_hdd0/two", 0777);
    call(801, "/dev_hdd0/two/save", 01102, &f, 0666, 0, 0);
    call(803, f, "the old one", 11, &n);
    call(804, f);
    say_hex("written anew", call(801, "/dev_hdd0/two/save", 01102, &f, 0666, 0, 0));
    call(808, "/dev_hdd0/two/save", &s);
    say_number("size", s.size);
    call(803, f, "new", 3, &n);
    call(808, "/dev_hdd0/two/save", &s);
    say_number("size", s.size);
    call(809, f, &s);
    say_number("size", s.size);
    say_hex("a second time", call(801, "/dev_hdd0/two/save", 02, &g, 0, 0, 0));
    call(802, g, back, 100, &n);
    say_number("got", n);
    call(803, g, "er", 2, &n);
    call(801, "/dev_hdd0/two/first", 0101, &h, 0666, 0, 0);
    list("/dev_hdd0/two");
    say_hex("is there", call(801, "/dev_hdd0/two/first", 0301, &h, 0666, 0, 0));
    say_hex("rename", call(812, "/dev_hdd0/two/save", "/dev_hdd0/two/other"));
    say_hex("over it", call(812, "/dev_hdd0/two/save", "/dev_hdd0/two/first"));
    say_hex("remove", call(814, "/dev_hdd0/two/first"));
    call(804, f);
    call(808, "/dev_hdd0/two/save", &s);
    say_number("size", s.size);
    say_hex("closed", call(804, g) | call(804, h));
    call(808, "/dev_hdd0/two/save", &s);
    say_number("size", s.size);
    list("/dev_hdd0/two");
    say_hex("gone", call(814, "/dev_hdd0/two/save") | call(814, "/dev_hdd0/two/first"));
    say_hex("folder gone", call(813, "/dev_hdd0/two"));
}

static void changed(void) // in its place, removed and made again: everybody who has the file open sees it, and what is removed is gone
{
    u32 f, g;
    u64 n;
    Stat s;
    call(811, "/dev_hdd0/three", 0777);
    call(801, "/dev_hdd0/three/save", 01102, &f, 0666, 0, 0);
    call(803, f, "abcdefgh", 8, &n);
    call(804, f);
    call(801, "/dev_hdd0/three/save", 0, &g, 0, 0, 0);
    call(802, g, back, 2, &n);
    call(801, "/dev_hdd0/three/save", 02, &f, 0, 0, 0);
    call(818, f, 4, 0, &n);
    say_hex("changed", call(803, f, "XY", 2, &n));
    call(802, g, back, 100, &n);
    back[n] = 0;
    say("read on: "), say((char*)back), say("\n");
    list("/dev_hdd0/three");
    call(804, f);
    call(818, g, 0, 0, &n);
    call(802, g, back, 100, &n);
    back[n] = 0;
    say("all of it: "), say((char*)back), say("\n");
    say_hex("open", call(814, "/dev_hdd0/three/save"));
    call(804, g);
    say_hex("removed", call(814, "/dev_hdd0/three/save"));
    say_hex("twice", call(814, "/dev_hdd0/three/save"));
    say_hex("described", call(808, "/dev_hdd0/three/save", &s));
    say_hex("opened", call(801, "/dev_hdd0/three/save", 0, &f, 0, 0, 0));
    list("/dev_hdd0/three");
    say_hex("its folder", call(813, "/dev_hdd0/three"));
    say_hex("a file in it", call(801, "/dev_hdd0/three/save", 01102, &f, 0666, 0, 0));
    say_hex("made again", call(811, "/dev_hdd0/three", 0777));
    list("/dev_hdd0/three");
    say_hex("a new one", call(801, "/dev_hdd0/three/save", 0302, &f, 0666, 0, 0));
    call(809, f, &s);
    say_number("size", s.size);
    call(803, f, "new", 3, &n);
    call(804, f);
    call(801, "/dev_hdd0/three/other", 0101, &f, 0666, 0, 0);
    call(804, f);
    call(814, "/dev_hdd0/three/save");
    say_hex("takes its place", call(812, "/dev_hdd0/three/other", "/dev_hdd0/three/save"));
    call(808, "/dev_hdd0/three/save", &s);
    say_number("size", s.size);
    call(801, "/dev_hdd0/four", 0101, &f, 0666, 0, 0);
    call(804, f);
    say_hex("folder onto a file", call(812, "/dev_hdd0/three", "/dev_hdd0/four"));
    say_hex("still there", call(808, "/dev_hdd0/four", &s) | call(808, "/dev_hdd0/three/save", &s));
    call(814, "/dev_hdd0/four"); // (gone a moment ago: the name is free)
    say_hex("folder moved", call(812, "/dev_hdd0/three", "/dev_hdd0/four"));
    list("/dev_hdd0/four");
    say_hex("gone", call(814, "/dev_hdd0/four/save") | call(813, "/dev_hdd0/four"));
    say_hex("a file of that name", call(801, "/dev_hdd0/four", 0101, &f, 0666, 0, 0) | call(804, f));
    say_hex("gone", call(814, "/dev_hdd0/four"));
}

static int test(int argc, char** argv)
{
    (void)argc;
    (void)argv;
    u32 f;
    u64 n;
    Stat s;
    say_hex("folder", call(811, "/dev_hdd0/new", 0777));
    say_hex("again", call(811, "/dev_hdd0/new", 0777));
    say_hex("not there", call(801, "/dev_hdd0/new/file", 0, &f, 0, 0, 0));
    say_hex("no such device", call(801, "/dev_nothing/file", 0, &f, 0, 0, 0));
    say_hex("made", call(801, "/dev_hdd0/new/file", 01102, &f, 0666, 0, 0));
    for (u32 k = 0; k < sizeof data; k++) data[k] = (u8)(k * 7 + (k >> 8));
    say_hex("written", call(803, f, data, sizeof data, &n));
    say_number("bytes", n);
    say_hex("back to", call(818, f, 1000, 0, &n));
    say_hex("read", call(802, f, back, 5000, &n));
    u32 wrong = 0;
    for (u32 k = 0; k < 5000; k++) wrong += back[k] != data[1000 + k];
    say_number("wrong bytes", wrong);
    call(818, f, -10, 2, &n);
    say_number("ten before the end", n);
    say_hex("read past it", call(802, f, back, 5000, &n));
    say_number("got", n);
    say_hex("closed", call(804, f));
    say_hex("closed twice", call(804, f));
    say_hex("described", call(808, "/dev_hdd0/new/file", &s));
    say_number("size", s.size);
    say_number("a file", (s.mode & 0170000) == 0100000);
    call(808, "/dev_hdd0/new", &s);
    say_number("a folder", (s.mode & 0170000) == 0040000);

    s32 g;
    say_hex("by library", (u32)fs_open("/dev_hdd0//./new/../new/file", 0, &g, 0, 0));
    fs_read(g, back, 16, &n);
    say_number("got", n);
    say_hex("may not write", call(803, g, back, 16, &n));
    say_hex("to nowhere", call(802, g, 0x1000, 16, &n));
    fs_close(g);

    say_hex("out of it", call(801, "/dev_hdd0/../../secret", 0, &f, 0, 0, 0));
    say_hex("out of it too", call(801, "/dev_hdd0/..\\..\\secret", 0, &f, 0, 0, 0));
    say_hex("not empty", call(813, "/dev_hdd0/new"));
    say_hex("renamed", call(812, "/dev_hdd0/new/file", "/dev_hdd0/new/other"));
    call(801, "/dev_hdd0/new/a", 0101, &f, 0666, 0, 0);
    call(804, f);
    say_hex("open folder", call(805, "/dev_hdd0/new", &f));
    struct { u8 type, length; char name[256]; } e;
    while (call(806, f, &e, &n) == 0 && n) say(e.type == 1 ? "folder " : "file "), say(e.name), say("\n");
    say_hex("closed", call(807, f));
    say_hex("gone", call(814, "/dev_hdd0/new/other") | call(814, "/dev_hdd0/new/a"));
    say_hex("folder gone", call(813, "/dev_hdd0/new"));
    say_hex("the disk itself", call(813, "/dev_hdd0"));
    written_anew();
    changed();
    return 0;
}
