// SPDX-License-Identifier: GPL-3.0-or-later
// Ends badly on purpose: two threads that each wait for what the other has, or a trap.
#include "ps3.h"

static const struct { u32 protocol, recursive, shared, adaptive; u64 key; s32 flags; u32 pad; char name[8]; } plain = { 2, 0x20, 0x200, 0x2000, 0, 0, 0, "m" };
static u32 a, b;
static void other(u64 unused)
{
    (void)unused;
    call(102, b, 0);
    call(141, 100);
    call(102, a, 0);
}
static int test(int argc, char** argv)
{
    if (argc > 1 && argv[1][0] == 't') __builtin_trap();
    call(100, &a, &plain);
    call(100, &b, &plain);
    call(102, a, 0);
    const u64 id = start_thread(other, 0, 900);
    call(141, 100);
    say("now\n");
    call(102, b, 0);
    join(id);
    return 0;
}
