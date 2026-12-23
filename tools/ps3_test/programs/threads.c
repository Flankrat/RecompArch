// SPDX-License-Identifier: GPL-3.0-or-later
// Threads and everything they wait for each other with. What it prints may not depend on whose turn it is when:
// the test runs it with many different slice lengths.
#include "ps3.h"

typedef struct { u32 protocol, recursive, shared, adaptive; u64 key; s32 flags; u32 pad; char name[8]; } MutexAttributes;
typedef struct { u32 shared; s32 flags; u64 key; char name[8]; } CondAttributes;
typedef struct { u32 protocol, shared; u64 key; s32 flags; u32 pad; char name[8]; } SemAttributes;
typedef struct { u32 protocol; s32 type; char name[8]; } QueueAttributes;
static const MutexAttributes plain = { 2, 0x20, 0x200, 0x2000, 0, 0, 0, "m" }, recursive = { 1, 0x10, 0x200, 0x2000, 0, 0, 0, "r" };
static const CondAttributes cond_attributes = { 0x200, 0, 0, "c" };
static const SemAttributes sem_attributes = { 1, 0x200, 0, 0, 0, "s" };
static const QueueAttributes queue_attributes = { 1, 1, "q" };
static const struct { u32 protocol, recursive; char name[8]; } light_attributes = { 2, 0x10, "l" };

static u32 mutex, cond, full, empty, queue, port;
static volatile u32 counter;
static __thread u32 mine = 1234;
static __thread u64 mine_too;

// ---- many threads, one counter
static void count(u64 n)
{
    for (u64 k = 0; k < n; k++)
    {
        call(102, mutex, 0);
        const u32 v = counter;
        for (volatile int wait = 0; wait < 7; wait++) {}
        counter = v + 1;
        call(104, mutex);
        mine++;
    }
    mine_too += mine;
    thread_exit(mine_too);
}
// ---- the same without a mutex, with the processor's own means
static u32 atomic_counter;
static void count_atomic(u64 n)
{
    while (n--) __sync_fetch_and_add(&atomic_counter, 3);
}

// ---- to and fro
static volatile u32 turn;
static void other_side(u64 rounds)
{
    call(102, mutex, 0);
    while (rounds--)
    {
        while (turn != 1) call(107, cond, 0);
        turn = 0;
        counter++;
        call(109, cond);
    }
    call(104, mutex);
}

// ---- a buffer of four places
static u32 places[4];
static void consumer(u64 n)
{
    u64 sum = 0;
    for (u32 k = 0; k < n; k++)
    {
        call(92, full, 0);
        sum = sum * 31 + places[k % 4];
        call(94, empty, 1);
    }
    thread_exit(sum);
}

static void sender(u64 n)
{
    for (u64 k = 1; k <= n; k++)
        while (call(138, port, k, k * k, ~k) == 0x8001000A) call(141, 100); // full: a little later
}

// ---- who comes first: threads of higher priority as soon as they can
static char order[32];
static volatile u32 places_taken;
static void note(u64 letter)
{
    call(92, full, 0);
    call(102, mutex, 0);
    order[places_taken++] = (char)letter;
    call(104, mutex);
}

// ---- as a real game did it (PR 41): the helper's place is filled in after the helper was started
static volatile u64 helper_id;
static void helper(u64 unused)
{
    (void)unused;
    u64 me;
    thread_get_id(&me);
    thread_exit(helper_id == me);
}

static u32 word;
static void first_time(void) { counter += 100; }
static u64 light[3];
static u32 light_cond[2], light_done;
static void light_user(u64 n)
{
    while (n--)
    {
        lw_lock(light, 0);
        lw_lock(light, 0);
        counter++;
        lw_unlock(light);
        lw_unlock(light);
    }
    lw_lock(light, 0);
    light_done++;
    lwcond_signal(light_cond);
    lw_unlock(light);
}

static int test(int argc, char** argv)
{
    say_number("arguments", (u64)argc);
    for (int k = 1; k < argc; k++) say(argv[k]), say("\n");
    say_hex("mutex", call(100, &mutex, &plain));
    say_hex("cond", call(105, &cond, mutex, &cond_attributes));

    u64 id[8];
    for (u32 k = 0; k < 8; k++) id[k] = start_thread(count, 200 + k, 900 + (s32)k % 3);
    for (u32 k = 0; k < 8; k++) say_number("returned", join(id[k]));
    say_number("counter", counter);
    say_number("mine", mine);

    for (u32 k = 0; k < 4; k++) id[k] = start_thread(count_atomic, 5000, 1000);
    for (u32 k = 0; k < 4; k++) join(id[k]);
    say_number("atomic", atomic_counter);

    counter = 0;
    id[0] = start_thread(other_side, 300, 1100);
    call(102, mutex, 0);
    for (u32 k = 0; k < 300; k++)
    {
        while (turn != 0) call(107, cond, 0);
        turn = 1;
        call(109, cond);
    }
    call(104, mutex);
    join(id[0]);
    say_number("rounds", counter);

    call(90, &full, &sem_attributes, 0, 4);
    call(90, &empty, &sem_attributes, 4, 4);
    id[0] = start_thread(consumer, 1000, 1000);
    for (u32 k = 0; k < 1000; k++)
    {
        call(92, empty, 0);
        places[k % 4] = k * k;
        call(94, full, 1);
    }
    say_number("consumed", join(id[0]));

    say_hex("queue", call(128, &queue, &queue_attributes, 0, 8));
    call(134, &port, 1, 0x4E414D45);
    say_hex("not connected", call(138, port, 1, 2, 3));
    call(136, port, queue);
    id[0] = start_thread(sender, 100, 800);
    u64 sum = 0;
    for (u32 k = 1; k <= 100; k++)
    {
        const Answer a = call_all(130, queue, 0, 0, 0, 0, 0);
        if (a.r3 || a.r4 != 0x4E414D45 || a.r5 != k || a.r6 != a.r5 * a.r5 || a.r7 != ~a.r5) say_number("wrong event", k);
        sum += a.r5;
    }
    join(id[0]);
    say_number("events", sum);

    // three wait; whoever lets them go lets the most important one go first
    static const SemAttributes by_priority = { 2, 0x200, 0, 0, 0, "p" };
    call(91, full);
    call(90, &full, &by_priority, 0, 4);
    id[0] = start_thread(note, 'c', 1003);
    id[1] = start_thread(note, 'a', 1001);
    id[2] = start_thread(note, 'b', 1002);
    call(141, 1000); // time for all of them to get there
    for (u32 k = 0; k < 3; k++) call(94, full, 1), call(141, 1000);
    for (u32 k = 0; k < 3; k++) join(id[k]);
    say("order ");
    say(order);
    say("\n");

    u32 good = 0;
    for (u32 k = 0; k < 50; k++)
    {
        const u64 made = start_thread(helper, 0, 900);
        helper_id = made;
        good += (u32)join(made);
    }
    say_number("helpers that found their place", good);

    // times
    const s64 before = system_time();
    say_hex("semaphore in vain", call(92, full, 2000));
    call(102, mutex, 0);
    say_hex("condition in vain", call(107, cond, 3000));
    say_hex("still ours", call(104, mutex));
    call(141, 5000);
    const s64 took = system_time() - before;
    say(took >= 10000 && took < 11000 ? "ten milliseconds\n" : "wrong time\n");
    u64 t0, t1;
    __asm__ volatile("mftb %0" : "=r"(t0));
    call(142, 1);
    __asm__ volatile("mftb %0" : "=r"(t1));
    say(t1 - t0 >= call_all(147, 0, 0, 0, 0, 0, 0).r3 && t1 - t0 < 80000000 ? "one second\n" : "wrong second\n");

    // what goes wrong has to go wrong with the right number
    u32 r;
    say_hex("lock twice", (call(102, mutex, 0), call(102, mutex, 0)));
    say_hex("destroy a locked one", call(101, mutex));
    call(104, mutex);
    say_hex("unlock somebody's", call(104, mutex));
    call(100, &r, &recursive);
    say_hex("recursive", call(102, r, 0) | call(102, r, 0) | call(104, r) | call(104, r));
    say_hex("not so often", call(104, r));
    say_hex("no such mutex", call(102, 0x77777, 0));
    say_hex("a semaphore as a mutex", call(102, full, 0));
    say_hex("too many", call(94, full, 5));
    say_hex("none there", call(93, full));
    say_hex("join oneself", (thread_get_id(id), call(44, id[0], 0)));
    say_hex("no such call", call(999));
    say_hex("no such function", (u32)not_there());

    counter = 0;
    const Function f = function_of((void*)first_time);
    once(&word, f.w);
    once(&word, f.w);
    say_number("once", counter);

    lw_create(light, &light_attributes);
    lwcond_create(light_cond, light, 0);
    lw_lock(light, 0);
    id[0] = start_thread(light_user, 500, 900);
    id[1] = start_thread(light_user, 500, 1000);
    while (light_done < 2) lwcond_wait(light_cond, 0);
    say_hex("in vain", (u32)lwcond_wait(light_cond, 1000));
    lw_unlock(light);
    join(id[0]);
    join(id[1]);
    say_number("light counter", counter - 100);
    say_hex("light destroyed", (u32)lw_destroy(light));

    // memory
    u32 a, d;
    say_hex("memory", call(348, 0x200000, 0x400, &a) | call(348, 0x10000, 0x200, &d));
    *(u32*)(u64)(a + 0x1FFFFC) = 5;
    say_number("fresh", *(u32*)(u64)a);
    say_hex("odd size", call(348, 0x12345, 0x400, &d));
    say_hex("far too much", call(348, 0x40000000, 0x400, &d));
    say_hex("freed", call(349, a));
    say_hex("freed twice", call(349, a));
    return 7;
}
