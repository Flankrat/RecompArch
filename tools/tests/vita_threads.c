/* SPDX-License-Identifier: GPL-3.0-or-later */
/* test_vita_kernel.py: a small program for the Vita's threads and locks, compiled for its processor. The system functions
 * are called the way tools/vita/recompile.py writes their stubs: a system call with a number, and back. */
typedef unsigned u32;
#define SYSTEM(n, name, ...) __attribute__((naked, target("arm"), noinline)) int name(__VA_ARGS__) { __asm__("svc #" #n "\n bx lr"); }
SYSTEM(0x100, sceKernelExitProcess)
SYSTEM(0x101, sceClibPrintf, const char*, ...)
SYSTEM(0x102, sceKernelCreateThread)
SYSTEM(0x103, sceKernelStartThread)
SYSTEM(0x104, sceKernelWaitThreadEnd)
SYSTEM(0x105, sceKernelDelayThread)
SYSTEM(0x106, sceKernelCreateMutex)
SYSTEM(0x107, sceKernelLockMutex)
SYSTEM(0x108, sceKernelUnlockMutex)
SYSTEM(0x109, sceKernelCreateSema)
SYSTEM(0x10A, sceKernelWaitSema)
SYSTEM(0x10B, sceKernelSignalSema)
SYSTEM(0x10C, sceKernelGetProcessTimeLow)
SYSTEM(0x10D, sceKernelNobodyHasThis)
SYSTEM(0x10E, sceKernelTryLockMutex)
SYSTEM(0x10F, sceKernelExitDeleteThread)

static int g_mutex, g_items, g_shared, g_inside, g_clash, g_atomic;
static volatile int g_seen, g_begun, g_place;
static int g_marked;
static char g_order[8];

__attribute__((noinline)) static u32 work(u32 v, int n) { for (int i = 0; i < n; i++) v = v * 1664525u + 1013904223u + (v >> 7); return v; }

/* adds under a lock, with much to do inside, so that its time is up in the middle again and again */
static int worker(u32 size, void* argument)
{
    const int me = *(int*)argument;
    u32 v = (u32)me;
    for (int i = 0; i < 40; i++)
    {
        sceKernelLockMutex(g_mutex, 1, 0);
        if (g_inside++) g_clash++;
        const int before = g_shared;
        v = work(v, 700 + 90 * me);
        g_shared = before + 1;
        g_inside--;
        sceKernelUnlockMutex(g_mutex, 1);
        __atomic_fetch_add(&g_atomic, me, __ATOMIC_SEQ_CST);
        v = work(v, 300);
    }
    return (int)(v & 0xFFFF) * 10 + me + (int)size;
}
static int consumer(u32 size, void* argument)
{
    int sum = 0;
    (void)size; (void)argument;
    for (int i = 0; i < 10; i++) { sceKernelWaitSema(g_items, 2, 0); sum += i; }
    sceKernelExitDeleteThread(sum);
    return -1;
}
static int spinner(u32 size, void* argument) { (void)size; (void)argument; g_begun = 1; while (!g_seen) {} return 77; }
/* writes its small letter when it begins and its capital when it is done */
static int writer(u32 size, void* argument)
{
    const char letter = *(char*)argument;
    (void)size;
    g_order[g_place++] = letter;
    work(1, 9000);
    g_order[g_place++] = (char)(letter - 32);
    return 0;
}
/* Has the word at `at` marked, sleeps, and only then writes: another thread was there in between, so the mark is gone and nothing is
 * written. (Compiled for ARM: LDREX and STREX with a system call between them, which no compiler writes) */
__attribute__((naked, target("arm"), noinline)) static int late_write(int* at, int value)
{
    __asm__("push {r4-r6, lr}\n mov r4, r0\n mov r5, r1\n ldrex r6, [r4]\n mov r0, #300\n bl sceKernelDelayThread\n strex r0, r5, [r4]\n pop {r4-r6, pc}");
}
static int marker(u32 size, void* argument) { (void)size; (void)argument; return late_write(&g_marked, 1); }
/* (a Vita program has a list of the addresses it holds. This one has none, so its functions are named in a table) */
__attribute__((used)) int (*const g_functions[])(u32, void*) = { worker, consumer, spinner, writer, marker };

int start(void)
{
    int ids[4], status = 0, total = 0;
    g_mutex = sceKernelCreateMutex("lock", 0, 0, 0);
    g_items = sceKernelCreateSema("items", 0, 0, 100, 0);
    for (int i = 0; i < 4; i++)
    {
        const int number = i + 1;           /* (each gets its own copy) */
        ids[i] = sceKernelCreateThread("worker", worker, 0x10000100 + i, 0x4000, 0, 0, 0);
        sceKernelStartThread(ids[i], 4, &number);
    }
    for (int i = 0; i < 4; i++) { sceKernelWaitThreadEnd(ids[i], &status, 0); sceClibPrintf("worker %d: %d\n", i + 1, status); }
    sceClibPrintf("shared %d, clashes %d, atomic %d\n", g_shared, g_clash, g_atomic);

    const int c = sceKernelCreateThread("consumer", consumer, 0x10000100, 0x4000, 0, 0, 0);
    sceKernelStartThread(c, 0, 0);
    for (int i = 0; i < 20; i++) { sceKernelSignalSema(g_items, 1); if (i % 3 == 0) sceKernelDelayThread(50); }
    sceKernelWaitThreadEnd(c, &status, 0);
    sceClibPrintf("consumer %d, twice %x\n", status, sceKernelWaitThreadEnd(c, &status, 0));

    u32 time = 200;                         /* nobody gives anything: 200 microseconds, and an error */
    const u32 before = (u32)sceKernelGetProcessTimeLow();
    const int late = sceKernelWaitSema(g_items, 1, &time);
    const u32 took = (u32)sceKernelGetProcessTimeLow() - before;
    sceClibPrintf("late %x, left %u, took %s\n", late, time, took >= 200 && took < 260 ? "as long as asked" : "another time");

    /* a more urgent thread that never waits, on another core: it must not keep this one from going on */
    const int s = sceKernelCreateThread("spinner", spinner, 0x10000100 - 20, 0x1000, 0, 0, 0);
    sceKernelStartThread(s, 0, 0);
    while (!g_begun) {}                     /* (only if both get their turns) */
    for (int i = 0; i < 5; i++) total += (int)(work((u32)i, 5000) & 1);
    g_seen = 1;
    sceKernelWaitThreadEnd(s, &status, 0);
    sceClibPrintf("spinner %d, try %x, %s\n", status, sceKernelTryLockMutex(12345, 1), sceKernelNobodyHasThis() < 0 ? "not there" : "there");
    sceClibPrintf("%5.2f %s %c %08x %lld %-4d|\n", 2.5, "text", 'x', 0xABCu, 0x123456789ALL, 7);
    /* three on one core. b is more urgent: it goes in between a, and then a goes on before c, which is a's equal */
    for (int i = 0; i < 3; i++)
    {
        const char letter = "acb"[i];
        ids[i] = sceKernelCreateThread("writer", writer, 0x10000100 + (i == 2 ? -5 : 5), 0x1000, 0, 0x10000, 0);
        sceKernelStartThread(ids[i], 1, &letter);
        sceKernelDelayThread(20);
    }
    for (int i = 0; i < 3; i++) sceKernelWaitThreadEnd(ids[i], 0, 0);
    sceClibPrintf("order %s\n", g_order);
    const int m = sceKernelCreateThread("marker", marker, 0x10000100, 0x1000, 0, 0, 0);
    sceKernelStartThread(m, 0, 0);
    sceKernelDelayThread(100);
    *(volatile int*)&g_marked = 7;
    sceKernelWaitThreadEnd(m, &status, 0);
    sceClibPrintf("mark refused %d, left %d\n", status, g_marked);
    sceKernelExitProcess(total >= 0 ? 5 : 6);
    return 0;
}
