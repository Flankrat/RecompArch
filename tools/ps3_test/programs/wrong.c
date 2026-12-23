// SPDX-License-Identifier: GPL-3.0-or-later
// A program that does what it mustn't. With a letter it touches memory that isn't there and is ended for it; without one it
// gives the system places and sizes that can't be, and each time gets an error or nothing.
#include "ps3.h"

#define FUNCTION(library, name, id, ...) s64 name(__VA_ARGS__); WISH(library, name, id)
FUNCTION(cellGcmSys, gcm_at_once, 0xacee8542, u32);
FUNCTION(cellGcmSys, gcm_current, 0x93806525, u32);
FUNCTION(cellSysutil, video_configuration, 0x15b0b0cd, u32, u32, u32);
FUNCTION(cellSysutil, video_state, 0x887572d5, u32, u32, u32);

__attribute__((noinline)) static void deep(u64 n)
{
    volatile u8 room[64];
    room[0] = (u8)n;
    if (n) deep(n - 1);
    room[1] = room[0];
}
static void nowhere(char what)
{
    static volatile u64 place;
    place = what == 'r' ? 0x50000000 : 4;
    if (what == 'r') say_number("read", *(volatile u32*)place);
    if (what == 'w') *(volatile u32*)place = 5;
    if (what == 'j')
    {
        static volatile u64 descriptor[3] = { 0x28000000 };
        void (*volatile f)(void) = (void (*)(void))descriptor;
        f();
    }
    if (what == 'd') deep(200000);
}

static u32 *at;
static void put(u32 method, u32 value)
{
    *at++ = 1 << 18 | method;
    *at++ = value;
}
static void go(const char* what)
{
    u32 offset;
    gcm_offset((u32)(u64)at, &offset);
    gcm_control()[0] = offset;
    const s64 until = system_time() + 1000000;
    while (gcm_control()[1] != offset && system_time() < until) call(141, 100);
    say(gcm_control()[1] == offset ? what : "it never ends");
    say("\n");
}

static int test(int argc, char** argv)
{
    if (argc > 1) nowhere(argv[1][0]);
    static u32 mutex_attributes[10] = { 2, 0x20 };
    static u8 small[64];
    u64 got = 1;
    u32 f, id, context, io;
    s64 s;
    // places that aren't there, for what comes back and for what is read
    say_hex("time", call(145, &s, 0));
    say_hex("mutex", call(100, 0, mutex_attributes));
    say_hex("mutex from nowhere", call(100, &id, 0x50000000));
    say_hex("semaphore's value", call(114, 5, 0));
    say_hex("stack", call(49, 0xFFFFFFFC));
    say_hex("priority", call(48, 1, 0));
    say_hex("memory", call(352, 0x3FFFFFFC));
    say_hex("port", call(134, 0, 1, 5));
    say_hex("number", (u32)thread_get_id(0));
    say_hex("once", (u32)once(0, 0));
    id = 0;
    say_hex("once, no function", (u32)once(&id, 0));
    say_number("and not marked as done", id);
    say_hex("current picture", (u32)gcm_current(0));
    say_hex("video", (u32)video_configuration(0, 0, 0));
    say_hex("video state", (u32)video_state(0, 0, 0));
    // sizes that go around the end of all numbers
    say_hex("open", call(801, "/dev_hdd0/w", 01102, &f, 0666, 0, 0));
    call(803, f, "hello", 5, &got);
    call(818, f, 0, 0, &got);
    say_hex("read far too much", call(802, f, small, ~0ul, &got));
    say_hex("write far too much", call(803, f, small, ~0ul, &got));
    say_hex("print far too much", call(803, 1, small, ~0ul, &got));
    say_hex("told nowhere", call(802, f, small, 5, 0x50000000));
    // a file that is open keeps its name, and so does the folder it is in
    say_hex("folder", call(811, "/dev_hdd0/d", 0777));
    say_hex("renamed while open", call(812, "/dev_hdd0/w", "/dev_hdd0/v"));
    call(804, f);
    say_hex("renamed into the folder", call(812, "/dev_hdd0/w", "/dev_hdd0/d/v"));
    call(801, "/dev_hdd0/d/v", 0, &f, 0, 0, 0);
    say_hex("its folder renamed", call(812, "/dev_hdd0/d", "/dev_hdd0/e"));
    call(804, f);
    say_hex("closed", call(812, "/dev_hdd0/d", "/dev_hdd0/e"));
    say_hex("removed", call(814, "/dev_hdd0/e/v") | call(813, "/dev_hdd0/e"));

    // commands for the graphics processor with numbers that multiply to more than 32 bits, or to work without an end
    call(348, 0x100000, 0x400, &io);
    gcm_init(&context, 0x20000, 0x100000, io);
    at = (u32*)(u64)(io + 0x1000);
    put(0x208, 0x121 | 5), put(0x200, 1024 << 16), put(0x204, 257 << 16), put(0x8C0, 4096u << 16), put(0x8C4, 4096u << 16);
    put(0x194, 0xFEED0000), put(0x210, 0), put(0x20C, 0x01000000), put(0x220, 1), put(0x1D90, 0x11223344), put(0x1D94, 0xF0);
    put(0x198, 0xFEED0000), put(0x214, 0), put(0x22C, 0x01000000), put(0x1D94, 3);
    go("cleared nothing");
    put(0x20C, 0), put(0x22C, 0), put(0x200, 65535u << 16), put(0x204, 65535u << 16), put(0x8C0, 65535u << 16), put(0x8C4, 65535u << 16), put(0x1D94, 0xF3);
    go("nor the same line again and again");
    put(1 << 13 | 0x184, 0xFEED0000), put(1 << 13 | 0x188, 0xFEED0000), put(1 << 13 | 0x30C, 0), put(1 << 13 | 0x310, 4096);
    put(1 << 13 | 0x314, 0), put(1 << 13 | 0x318, 0), put(1 << 13 | 0x31C, 4), put(1 << 13 | 0x320, ~0u), put(1 << 13 | 0x324, 0x101), put(1 << 13 | 0x328, 0);
    go("nor copied for ever");
    gcm_buffer(0, 0, 0, 0x40000000, 1);
    gcm_at_once(0);
    gcm_buffer(0, 0, 0, 4, 0x40000000);
    gcm_at_once(0);
    say("no such picture\n");
    return 0;
}
