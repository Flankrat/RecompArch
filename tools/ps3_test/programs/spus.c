// SPDX-License-Identifier: GPL-3.0-or-later
// The console's helper processors (SPUs), as a program uses them: groups of threads, transfers, lines that several change at once,
// mailboxes, signals, events. What runs on them is spus_code.c. What this should print is in spus.txt.
#include "ps3.h"
#include "spus_code.h"

s32 image_import(void* image, const void* elf, u32 type);
s32 image_close(void* image);
WISH(sysPrxForUser, image_import, 0xebe5f72f);
WISH(sysPrxForUser, image_close, 0xe0da8efd);

static u32 image[4];
static volatile u32 shared[64] __attribute__((aligned(128)));
static volatile u32 line[32] __attribute__((aligned(128)));
static u32 data[0x5000 / 4] __attribute__((aligned(128)));
static const struct { u32 size, name, type, container; } group_attributes = { 1, 0, 0, 0 };
static const struct { u32 name, size, option; } attributes = { 0, 0, 0 };

static u32 group(u32 count, u32 what, u32 at, u32 more, u32* threads)
{
    u32 g = 0;
    u32 e = call(170, &g, count, 100, &group_attributes);
    if (e) say_hex("group", e);
    for (u32 k = 0; k < count; k++)
    {
        const u64 arguments[4] = { what, at, more, k };
        e = call(172, threads + k, g, k, image, &attributes, arguments);
        if (e) say_hex("thread", e);
    }
    return g;
}
static void join_group(const char* what, u32 g)
{
    u32 cause = 0, status = 0;
    const u32 e = call(178, g, &cause, &status);
    if (e) return say_hex(what, e);
    say(what);
    say_number(" ended, why and with what", cause * 1000 + status);
}
static u32 status_of(u32 thread)
{
    u32 v = 0;
    const u32 e = call(165, thread, &v);
    return e ? e : v;
}

static void transfers(void)
{
    u32 t;
    for (u32 k = 0; k < 0x4000 / 4; k++) data[k] = k * 0x01010101 + 0x12345678;
    const u32 g = group(1, 1, (u32)(u64)shared, (u32)(u64)data, &t);
    say_hex("still running", status_of(t) == 0 ? 0 : 1); // (not started: nothing yet)
    say_hex("start", call(173, g));
    join_group("transfers", g);
    u32 sum = 0;
    for (u32 k = 0; k < 0x4000 / 4; k++) sum += k * 0x01010101 + 0x12345678;
    say_number("memory that wasn't in the program is empty", shared[0] == 0);
    say_number("sum", shared[1] == sum);
    const u8* const small = (const u8*)data + 0x4000;
    say_hex("1 byte", (u32)small[16] << 24 | (u32)small[17] << 16 | (u32)small[18] << 8);
    say_hex("2 bytes", *(const u32*)(small + 32));
    say_hex("4 bytes", *(const u32*)(small + 68));
    say_hex("8 bytes", *(const u32*)(small + 140));
    say_number("the list waits", shared[2]);
    say_number("what is done", shared[3]);
    say_hex("not there yet", shared[4]);
    say_number("goes on", shared[5]);
    say_hex("the second", shared[6]);
    say_hex("the third, changed", shared[7]);
    say_number("status", status_of(t));
    say_hex("destroyed", call(171, g));
    say_hex("no such group", call(173, g));
}
static void counting(void)
{
    u32 t[6], again = 0;
    line[0] = 0, line[31] = 60000;
    const u32 g = group(6, 2, (u32)(u64)line, 500, t);
    say_hex("start", call(173, g));
    join_group("six count", g);
    for (u32 k = 0; k < 6; k++) again += status_of(t[k]);
    say_number("counted", line[0]);
    say_number("down", line[31]);
    say_number("they got in each other's way", again > 0);
    // the same group once more
    line[0] = 0;
    say_hex("again", call(173, g));
    say_hex("not twice", call(173, g) != 0 ? 1 : 0);
    say_hex("in use", call(171, g));
    join_group("six count", g);
    say_number("counted", line[0]);
    call(171, g);
}
static void talking(void)
{
    static const struct { u32 protocol; s32 type; char name[8]; } queue_attributes = { 1, 1, "q" };
    u32 t, from, to, port;
    call(128, &from, &queue_attributes, 0, 16);
    call(128, &to, &queue_attributes, 0, 16);
    call(134, &port, 1, 0x77);
    call(136, port, to);
    shared[0] = 9;
    const u32 g = group(1, 3, (u32)(u64)shared, 0, &t);
    say_hex("signals count together", call(187, t, 1));
    u64 how = 0;
    call(188, t, &how);
    say_number("so it is", how);
    say_hex("listen", call(191, t, from, 1, 7));
    say_hex("not twice", call(191, t, from, 1, 7));
    say_hex("bind", call(193, t, to, 99));
    call(173, g);
    while (shared[0]) call(141, 100);
    say_hex("signal", call(184, t, 0, 0x10) | call(184, t, 0, 0x03) | call(184, t, 1, 5) | call(184, t, 1, 6));
    say_hex("mail", call(190, t, 4242));
    const Answer e = call_all(130, from, 0, 0, 0, 0, 0);
    say_hex("event from it", (u32)(e.r4 & 0xFFFFFFFF));
    say_hex("the port and 24 bits", (u32)(e.r6 >> 32) << 28 | (u32)(e.r6 & 0xFFFFFFFF));
    say_hex("and the rest", (u32)e.r7);
    call(138, port, 0x111, 0x222, 0x333);
    join_group("talk", g);
    static const char* const names[10] = { "mail read", "signal 1", "signal 2", "sent", "nobody there", "an event", "first", "second", "third", "no other" };
    for (u32 k = 0; k < 10; k++) say_hex(names[k], shared[k + 1]);
    say_hex("cut", call(192, t, 1, 7) | call(194, t, 99));
    say_hex("cut already", call(192, t, 1, 7));
    call(171, g);
    // a port for a whole group
    u8 number = 0;
    const u32 two = group(2, 6, 0, 0, data);
    say_hex("for all", call(251, two, from, 0xFFFFFF00ul, &number));
    say_number("port", number);
    say_hex("away", call(252, two, number));
    say_hex("when it runs", call(185, two, from, 1));
    call(173, two);
    const Answer runs = call_all(130, from, 0, 0, 0, 0, 0);
    say_hex("it does", (u32)(runs.r4 & 0xFFFFFFFF));
    say_number("which", runs.r5 == two);
    join_group("one ends all", two);
    say_hex("no more", call(186, two, 1));
    call(171, two);
}
static void watching(void)
{
    u32 t;
    shared[31] = 0;
    line[0] = 1;
    const u32 g = group(1, 4, (u32)(u64)shared, (u32)(u64)line, &t);
    call(173, g);
    while (!shared[31]) call(141, 100);
    call(141, 1000);
    say_number("nothing yet", shared[31]);
    line[5] = 6;
    join_group("watch", g);
    static const char* const names[7] = { "the clock runs down", "it is below zero", "really", "told once", "somebody wrote there", "so ours doesn't count", "but this does" };
    for (u32 k = 0; k < 7; k++) say_number(names[k], shared[k]);
    say_number("line", line[0] * 10 + line[5]);
    call(171, g);
}
static void stopping(void)
{
    u32 t, before;
    shared[0] = 0;
    const u32 g = group(1, 5, (u32)(u64)shared, 0, &t);
    call(173, g);
    while (shared[0] < 3) call(141, 100);
    say_hex("stand still", call(174, g));
    call(141, 1000);
    before = shared[0];
    call(141, 5000);
    say_number("it does", shared[0] == before);
    say_hex("go on", call(175, g));
    call(141, 5000);
    say_number("it does", shared[0] > before);
    say_hex("priority", call(179, g, 50));
    s32 p = 0;
    call(180, g, &p);
    say_number("is", (u64)p);
    say_hex("too low", call(179, g, 300));
    say_hex("let others", call(176, g));
    u64 v = 0;
    say_hex("into its memory", call(181, t, 0x3000, 0x1122334455667788ul, 8));
    call(182, t, 0x3002, &v, 2);
    say_hex("and out", (u32)v);
    say_hex("odd place", call(182, t, 0x3001, &v, 2));
    say_hex("ended", call(177, g, 5));
    join_group("forever", g);
    // other arguments for the same thread
    const u64 other[4] = { 7, (u64)shared, 0, 0 };
    say_hex("something else", call(166, t, other));
    call(173, g);
    join_group("estimates", g);
    // each is a multiplication back to 1: a few of the last bits may be off
    say_number("at most 8 steps below 1", shared[0] >= 0x3F800000 - 8);
    say_number("at most 4 above", shared[1] <= 0x3F800000 + 4);
    const u64 third[4] = { 10, (u64)shared, 0, 0 };
    call(166, t, third);
    call(173, g);
    join_group("waste in the other half", g);
    say_hex("product", shared[0]);
    say_hex("and", shared[1]);
    say_hex("not a number", shared[2]);
    say_hex("said on the left", shared[3]);
    say_hex("on the right", shared[4]);
    say_hex("too small twice", shared[5]);
    say_hex("said then", shared[6]);
    say_hex("one by nothing", shared[7]);
    say_hex("said of all four", shared[8]);
    say_hex("no special register", shared[9]);
    call(171, g);
}
static int test(int argc, char** argv)
{
    if (argc > 1 && (argv[1][0] == 'm' || argv[1][0] == 'n')) // a transfer that begins well and runs over the end: of a piece of memory, of a neighbour's
    {
        u32 t, at = 0xF003F000;
        call(169, 6, 0);
        image_import(image, spus_code, 0);
        if (argv[1][0] == 'm')
        {
            if (call(348, 0x100000, 0x400, &at)) return 2;
            at += 0x100000 - 0x2000;
        }
        call(173, group(1, 1, (u32)(u64)shared, at, &t));
        call(141, 1000000);
        return 1;
    }
    if (argc > 1) // something it may not do: the program ends
    {
        // (d: a stopd whose registers' numbers look like the call "this thread ends")
        const u32 bad[4] = { argv[1][0] == 'd' ? 0x28000102 : 0x02000000, 0, 0, 0 };
        u32 t;
        const u32 part[4] = { 1, 0, 16, (u32)(u64)bad };
        const u32 wrong[4] = { 0, argv[1][0] == 'e' ? 0x100 : 0, (u32)(u64)part, 1 };
        memcpy(image, wrong, 16);
        call(173, group(1, 0, 0, 0, &t));
        call(141, 1000000);
        return 1;
    }
    call(169, 6, 0);
    say_hex("import", (u32)image_import(image, spus_code, 0));
    say_hex("not a program", (u32)image_import((void*)line, data, 0));
    transfers();
    counting();
    talking();
    watching();
    stopping();
    u32 t[2];
    const u32 g = group(2, 8, 0, 0, t);
    call(173, g);
    join_group("neighbours", g);
    say_number("bytes that came over", status_of(t[1]));
    say_hex("closed", (u32)image_close(image));
    // from a file
    u64 n;
    s32 f;
    call(801, "/dev_hdd0/spu.elf", 01101, &f, 0777, 0, 0);
    call(803, f, spus_code, sizeof spus_code, &n);
    call(804, f);
    say_hex("open", call(156, image, "/dev_hdd0/spu.elf"));
    say_hex("no such file", call(156, line, "/dev_hdd0/none.elf"));
    const u32 last = group(1, 9, 0, 0, t);
    call(173, last);
    join_group("from a file", last);
    say_number("status", status_of(t[0]));
    call(814, "/dev_hdd0/spu.elf");
    return 0;
}
