// SPDX-License-Identifier: GPL-3.0-or-later
// Threads that were woken but haven't run yet, while others go on and clear away what they stand on. Both of the
// processor's threads are kept busy by better threads, so that "not yet" lasts as long as the test wants.
#include "ps3.h"

static const struct { u32 protocol, recursive, shared, adaptive; u64 key; s32 flags; u32 pad; char name[8]; } plain = { 2, 0x20, 0x200, 0x2000, 0, 0, 0, "m" };
static const struct { u32 shared; s32 flags; u64 key; char name[8]; } cond_attributes = { 0x200, 0, 0, "c" };
static const struct { u32 protocol, recursive; char name[8]; } light_attributes = { 2, 0x20, "l" };
static volatile u32 stop, spinning, flag;
static u32 told[2]; // what the other threads got: only the first one prints, or their lines would mix
static u32 mutex, cond;
static u64 light[3];

static void spins(u64 unused)
{
    (void)unused;
    spinning = 1;
    while (!stop) {}
}
static u64 keep_busy(s32 priority) // one of the processor's two threads, from now on
{
    stop = spinning = 0;
    const u64 id = start_thread(spins, 0, priority);
    while (!spinning) {}
    return id;
}
static void ends(u64 value)
{
    call(141, 2000);
    thread_exit(value);
}
static void joins(u64 other) { told[0] = (u32)join(other); }
static void waits(u64 unused)
{
    (void)unused;
    call(102, mutex, 0);
    told[0] = call(107, cond, 0);
    told[1] = call(104, mutex);
}
static void tries(u64 microseconds) { told[0] = (u32)lw_lock(light, microseconds); }
static void make_others(void) // what comes to lie where the destroyed one was
{
    u32 id;
    for (u32 k = 0; k < 40; k++) call(100, &id, &plain);
}

static void slow_start(void)
{
    call(141, 2000);
    flag = 1;
}
static u32 word;
static void starts(u64 n)
{
    const Function f = function_of((void*)slow_start);
    once(&word, f.w);
    told[n] = flag;
}

static char trail[16];
static volatile u32 marks;
static void takes_turns(u64 letter)
{
    for (u32 k = 0; k < 4; k++)
    {
        trail[marks++] = (char)letter;
        call(43);
    }
}

static void show_trail(const char* what)
{
    trail[marks] = 0;
    say(what);
    say(" ");
    say(trail);
    say("\n");
    marks = 0;
}
static void burn(u32 n)
{
    for (volatile u32 k = 0; k < n; k++) {}
}
static void works(u64 letter)
{
    for (u32 k = 0; k < 3; k++)
    {
        trail[marks++] = (char)letter;
        burn(20000);
    }
}
static void interrupts(u64 letter)
{
    call(141, 100);
    trail[marks++] = (char)letter;
}
static u32 semaphore;
static void in_vain_then_not(u64 unused)
{
    (void)unused;
    told[0] = call(92, semaphore, 100);
    told[1] = call(92, semaphore, 0);
}

static int test(int argc, char** argv)
{
    (void)argc;
    (void)argv;
    call(47, 1, 1000); // (the first thread's number is 1)
    // a thread that has been joined, but the one that joins it hasn't fetched the value yet
    u64 value, target = start_thread(ends, 77, 500), first = start_thread(joins, target, 1500), busy;
    call(141, 500);
    say_hex("somebody joins it", call(44, target, &value));
    busy = keep_busy(900);
    const s64 until = system_time() + 4000;
    while (system_time() < until) {}
    say_hex("still its", call(44, target, &value));
    say_hex("nor left alone", call(45, target));
    stop = 1;
    join(busy);
    join(first);
    say_number("the first to join gets", told[0]);
    say_hex("now it is gone", call(45, target));

    // a condition and its mutex, destroyed before the thread woken there has the mutex back
    call(100, &mutex, &plain);
    call(105, &cond, mutex, &cond_attributes);
    first = start_thread(waits, 0, 1500);
    call(141, 500);
    busy = keep_busy(900);
    call(102, mutex, 0);
    call(108, cond);
    call(104, mutex);
    say_hex("condition gone", call(106, cond));
    say_hex("mutex still wanted", call(101, mutex));
    make_others();
    stop = 1;
    join(busy);
    join(first);
    say_hex("woken", told[0]);
    say_hex("its mutex", told[1]);
    say_hex("mutex gone", call(101, mutex));

    // a light mutex, destroyed after a thread gave up waiting for it and before that one ran
    lw_create(light, &light_attributes);
    lw_lock(light, 0);
    first = start_thread(tries, 1000, 1500);
    call(141, 500);
    busy = keep_busy(900);
    const s64 later = system_time() + 3000;
    while (system_time() < later) {}
    lw_unlock(light);
    say_hex("light one gone", (u32)lw_destroy(light));
    light[0] = 5ul << 32; // where the owner's number stood
    stop = 1;
    join(busy);
    join(first);
    say_hex("in vain", told[0]);
    say_number("nobody wrote there", light[0] >> 32);

    // a function that is to run once: the second waits for its end
    first = start_thread(starts, 0, 1100);
    call(141, 500);
    starts(1);
    join(first);
    say_number("set up for both", told[0] + told[1]);

    // equals that yield take turns, with one processor thread between them
    busy = keep_busy(100);
    first = start_thread(takes_turns, 'a', 1100);
    target = start_thread(takes_turns, 'b', 1100);
    join(first);
    join(target);
    show_trail("equals that yield");
    // equals that don't: one after the other, in the order in which they came
    first = start_thread(works, 'a', 1100);
    target = start_thread(works, 'b', 1100);
    join(first);
    join(target);
    show_trail("equals that work");
    // a better one is ready while a worse one works, without a system call in between
    first = start_thread(works, 'w', 1500);
    target = start_thread(interrupts, 'B', 1100);
    join(first);
    join(target);
    show_trail("a better one comes");
    // what a thread is told when it is woken has nothing to do with the time before
    static const struct { u32 protocol, shared; u64 key; s32 flags; u32 pad; char name[8]; } attributes = { 2, 0x200, 0, 0, 0, "s" };
    call(90, &semaphore, &attributes, 0, 1);
    first = start_thread(in_vain_then_not, 0, 1100);
    call(141, 1000);
    call(94, semaphore, 1);
    join(first);
    say_hex("too late", told[0]);
    say_hex("in time", told[1]);
    stop = 1;
    join(busy);

    const s64 before = system_time();
    call(142, 4295); // more microseconds than 32 bits hold
    say_number("slept", (u64)(system_time() - before) / 1000000);
    return 0;
}
