/* SPDX-License-Identifier: GPL-3.0-or-later */
/* test_vita_kernel.py: locks in hard cases, files and folders, and what the outside sends (buttons, touch, sound), for the
 * Vita's processor. System functions as in vita_threads.c. */
typedef unsigned u32;
typedef unsigned long long u64;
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
SYSTEM(0x10B, sceKernelChangeThreadPriority)
SYSTEM(0x10C, sceKernelGetProcessTimeLow)
SYSTEM(0x10D, sceKernelDeleteThread)
SYSTEM(0x10E, sceKernelTryLockMutex)
SYSTEM(0x10F, sceKernelExitDeleteThread)
SYSTEM(0x110, sceIoOpen, const char*, int, int)
SYSTEM(0x111, sceIoClose)
SYSTEM(0x112, sceIoWrite)
SYSTEM(0x113, sceIoRead)
SYSTEM(0x114, sceIoRemove, const char*)
SYSTEM(0x115, sceIoGetstat, const char*, void*)
SYSTEM(0x116, sceIoMkdir, const char*, int)
SYSTEM(0x117, sceIoRmdir, const char*)
SYSTEM(0x118, sceIoRename, const char*, const char*)
SYSTEM(0x119, sceIoDopen, const char*)
SYSTEM(0x11A, sceIoDread, int, void*)
SYSTEM(0x11B, sceIoDclose)
SYSTEM(0x11C, sceCtrlReadBufferPositive)
SYSTEM(0x11D, sceCtrlSetSamplingMode)
SYSTEM(0x11E, sceTouchSetSamplingState)
SYSTEM(0x11F, sceTouchPeek)
SYSTEM(0x120, sceAudioOutOpenPort)
SYSTEM(0x121, sceAudioOutOutput)
SYSTEM(0x122, sceDisplayWaitVblankStart)
SYSTEM(0x123, sceKernelGetThreadInfo)

#define NORMAL 0x10000100
static int g_free, g_lock;
static volatile int g_got[4];

struct wish { int place, count; u32 limit; };
/* waits for its part of g_free and notes how that ended: 1 got it, 2 out of time */
static int waiter(u32 size, void* argument)
{
    struct wish w = *(struct wish*)argument;
    (void)size;
    g_got[w.place] = sceKernelWaitSema(g_free, w.count, w.limit ? &w.limit : 0) == 0 ? 1 : 2;
    return 0;
}
static int owner(u32 size, void* argument) { (void)size; (void)argument; sceKernelLockMutex(g_lock, 1, 0); sceKernelExitDeleteThread(0); return 0; }
static int heir(u32 size, void* argument) { (void)size; (void)argument; g_got[0] = sceKernelTryLockMutex(g_lock, 1); g_got[1] = sceKernelUnlockMutex(g_lock, 1); return 0; }
static int yielder(u32 size, void* argument)
{
    const u32 before = (u32)sceKernelGetProcessTimeLow();
    (void)size; (void)argument;
    for (int i = 0; i < 1000; i++) __asm__ volatile("yield");
    g_got[2] = (int)((u32)sceKernelGetProcessTimeLow() - before);
    return 0;
}
__attribute__((used)) int (*const g_functions[])(u32, void*) = { waiter, owner, heir, yielder };

static int start_waiter(int place, int priority, int count, u32 limit)
{
    struct wish w = { place, count, limit };
    const int id = sceKernelCreateThread("waiter", waiter, NORMAL + priority, 0x1000, 0, 0, 0);
    g_got[place] = 0;
    sceKernelStartThread(id, sizeof w, &w);
    sceKernelDelayThread(50);
    return id;
}
static void queues(void)
{
    /* two are free. The first wants five and gives up; the one behind it wants one */
    g_free = sceKernelCreateSema("free", 0, 2, 10, 0);
    start_waiter(0, 0, 5, 200);
    start_waiter(1, 0, 1, 0);
    const int early = g_got[1];
    sceKernelDelayThread(400);
    sceClibPrintf("behind one that gave up: %d %d %d\n", early, g_got[0], g_got[1]);
    /* the same, first come first served by priority: the more urgent one doesn't wait at all */
    g_free = sceKernelCreateSema("free", 0x2000, 2, 10, 0);
    start_waiter(0, 0, 5, 0);
    start_waiter(1, -5, 1, 0);
    sceClibPrintf("more urgent: %d %d\n", g_got[0], g_got[1]);
    /* one is free. The first in the queue becomes less urgent than the second */
    const int first = start_waiter(2, -10, 3, 0);
    start_waiter(3, -5, 1, 0);
    const int before = g_got[3];
    sceKernelChangeThreadPriority(first, NORMAL + 5);
    sceKernelDelayThread(50);
    sceClibPrintf("other priority: %d %d %d\n", before, g_got[2], g_got[3]);
    /* a lock whose owner is gone isn't the next thread's */
    g_lock = sceKernelCreateMutex("lock", 0, 0, 0);
    sceKernelStartThread(sceKernelCreateThread("owner", owner, NORMAL, 0x1000, 0, 0, 0), 0, 0);
    sceKernelDelayThread(50);
    for (int i = 0; i < 3; i++)
    {
        const int id = sceKernelCreateThread("heir", heir, NORMAL, 0x1000, 0, 0, 0);
        sceKernelStartThread(id, 0, 0);
        sceKernelWaitThreadEnd(id, 0, 0);
        sceKernelDeleteThread(id);
        sceClibPrintf("heir %x %x\n", g_got[0], g_got[1]);
    }
    const int twice = sceKernelCreateMutex("twice", 2, 0, 0);
    sceKernelLockMutex(twice, 0x7FFFFFFF, 0);
    sceClibPrintf("too often %x, no time there %x\n", sceKernelLockMutex(twice, 1, 0), sceKernelWaitSema(g_free, 9, (void*)0x1000));
    const int y = sceKernelCreateThread("yielder", yielder, NORMAL, 0x1000, 0, 0, 0);
    sceKernelStartThread(y, 0, 0);
    sceKernelWaitThreadEnd(y, 0, 0);
    sceClibPrintf("a thousand yields: %s\n", g_got[2] < 200 ? "short" : "long");
    /* the page before a stack stays empty, whoever comes and goes */
    u32 info[3][31];
    int ids[3];
    for (int i = 0; i < 2; i++) ids[i] = sceKernelCreateThread("a", heir, NORMAL, 0x4000, 0, 0, 0);
    sceKernelDeleteThread(ids[0]);
    ids[0] = sceKernelCreateThread("b", heir, NORMAL, 0x5000, 0, 0, 0);
    for (int i = 0; i < 2; i++) info[i][0] = 124, sceKernelGetThreadInfo(ids[i], info[i]);
    const u32 low = info[0][13], high = info[1][13], end = low + info[0][14] + 0x1000;      /* (its own words lie behind a stack) */
    sceClibPrintf("stacks %s\n", low > high || end < high ? "apart" : "touch");
}

static int put(const char* name, int flags, const char* text, int size)
{
    const int f = sceIoOpen(name, flags, 0777);
    if (f < 0) return f;
    const int n = sceIoWrite(f, text, size);
    sceIoClose(f);
    return n;
}
static void files(void)
{
    struct { u32 mode, attributes; long long size; u32 rest[18]; } state;
    struct { u32 state[22]; char name[256]; u32 rest[2]; } entry;
    char text[8] = { 0 };
    const int plain = put("ux0:data/save", 0x602, "first", 5), again = put("ux0:data/save", 0xE02, "x", 1);
    const int f = sceIoOpen("ux0:data/save", 1, 0), n = sceIoRead(f, text, 7);
    sceIoClose(f);
    sceClibPrintf("new %d, only new %x, still %d %s\n", plain, again, n, text);
    const int found = sceIoGetstat("ux0:data", &state);
    sceClibPrintf("folder: state %x %x %x %d, open %x, remove %x %x\n", found, state.mode & 0xF000, state.attributes, (int)state.size, sceIoOpen("ux0:data", 1, 0), sceIoRemove("ux0:data"), sceIoRemove("ux0:"));
    sceIoGetstat("ux0:data/save", &state);
    sceClibPrintf("file: %x %x %d\n", state.mode & 0xF000, state.attributes, (int)state.size);
    const int made = sceIoMkdir("ux0:data/b", 0777), twice = sceIoMkdir("ux0:data/b", 0777), full = put("ux0:data/b/c", 0x202, "c", 1) == 1 ? sceIoRmdir("ux0:data/b") : 0;
    const int moved = sceIoRename("ux0:data/b/c", "ux0:data/a"), empty = sceIoRmdir("ux0:data/b"), root = sceIoRmdir("ux0:");
    sceClibPrintf("folders %x %x %x %x %x %x\n", made, twice, full, moved, empty, root);
    sceIoMkdir("ux0:data/z", 0777);
    const int d = sceIoDopen("ux0:data");
    while (sceIoDread(d, &entry) > 0) sceClibPrintf("[%s %x] ", entry.name, entry.state[0] & 0xF000);
    sceClibPrintf("%x\n", sceIoDclose(d));
    static const char* const bad[] = { "ux0:data/NUL", "ux0:data/con.txt", "ux0:Lpt1", "ux0:data/COM\xC2\xB9", "ux0:data/x ", "ux0:../x", "ux0:data/.. /x", "ux0:a:b", "nowhere" };
    static const char* const good[] = { "ux0:data/NULL", "ux0:data/console", "ux0:data/./com", "ux0:data/lpt10" };
    int refused = 0, taken = 0;
    for (int i = 0; i < 9; i++) refused += put(bad[i], 0x202, "x", 1) == (int)0x80010002;
    for (int i = 0; i < 4; i++) taken += put(good[i], 0x202, "x", 1) == 1;
    sceClibPrintf("names: %d refused, %d taken, %99999999999d|\n", refused, taken, 1);
    sceClibPrintf("\n");
}

static void outside(void)
{
    struct { u64 time; u32 buttons; unsigned char sticks[4], rest[16]; } pad;
    struct { u64 time; u32 status, count; struct { unsigned char id, force; short x, y; unsigned char rest[8]; unsigned short more; } report[8]; } touch;
    static short sound[2 * 256];
    u64 last = 0;
    int apart = 0;
    sceCtrlSetSamplingMode(1);
    sceTouchSetSamplingState(0, 1);
    do
    {
        sceCtrlReadBufferPositive(0, &pad, 1);
        apart += last && pad.time - last != 16683 && pad.time - last != 16684;      /* one look a beat, each only once */
        last = pad.time;
    } while (!(pad.buttons & 8));
    sceTouchPeek(0, &touch, 1);
    sceClibPrintf("start with %d %d, %d not a beat apart, %u touches, second at %d %d\n", pad.sticks[0], pad.sticks[3], apart, touch.count, touch.report[1].x, touch.report[1].y);
    for (int i = 0; i < 512; i++) sound[i] = (short)(i * 100);
    const int port = sceAudioOutOpenPort(0, 256, 48000, 1);
    u32 before = (u32)sceKernelGetProcessTimeLow();
    for (int i = 0; i < 12; i++) sceAudioOutOutput(port, sound);
    const u32 ten = (u32)sceKernelGetProcessTimeLow() - before;                     /* one plays, one waits: ten blocks are through */
    sceAudioOutOutput(port, 0);
    const u32 all = (u32)sceKernelGetProcessTimeLow() - before;
    sceClibPrintf("sound: ten blocks %s, all %s, bad rate %x\n", ten - 53333 < 100 ? "in time" : "not in time", all - 64000 < 100 ? "in time" : "not in time", sceAudioOutOpenPort(0, 256, 44100, 1));
}

int start(void)
{
    queues();
    files();
    outside();
    if (sceIoGetstat("ux0:data/fault", 0) != (int)0x80010002) *(volatile int*)0x12345678 = 1;    /* (only in the run that brings this file) */
    sceKernelExitProcess(0);
    return 0;
}
