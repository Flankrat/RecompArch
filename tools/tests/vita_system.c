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
SYSTEM(0x124, sceIoSyncByFd)
SYSTEM(0x125, sceKernelSignalSema)
SYSTEM(0x126, sceTouchRead)
SYSTEM(0x127, sceCtrlPeekBufferNegative)
SYSTEM(0x128, sceCtrlPeekBufferPositive)
SYSTEM(0x129, sceAudioOutSetVolume)
SYSTEM(0x12A, sceDisplaySetFrameBuf)
SYSTEM(0x12B, sceDisplayWaitSetFrameBuf)
SYSTEM(0x12C, sceKernelCreateCallback)
SYSTEM(0x12D, sceKernelNotifyCallback)
SYSTEM(0x12E, sceKernelWaitSemaCB)
SYSTEM(0x12F, sceKernelPollSema)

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
    sceClibPrintf("stacks %s, before one %x\n", low > high || end < high ? "apart" : "touch", sceKernelWaitSema(g_free, 9, (void*)(low - 4)));
}

/* Two threads on two cores whose clocks are a little apart wake a third one again and again, which may go on wherever it is served
 * first. Whoever is woken goes on no earlier than it went to sleep, and no more time is left than it asked for */
static int g_ping[2], g_called, g_backwards, g_too_much, g_unwoken;
static volatile u32 g_last;
static volatile int g_stop;
static int waker(u32 size, void* argument)
{
    const int me = *(int*)argument;
    (void)size;
    for (u32 i = 1; !g_stop; i++)
    {
        for (volatile u32 n = 0; n < 300 + (i * 37 + (u32)me * 13) % 700; n++) {}
        sceKernelSignalSema(g_ping[me], 1);
        if (me && g_called) sceKernelNotifyCallback(g_called, 0);
    }
    return 0;
}
static void look(void)
{
    const u32 now = (u32)sceKernelGetProcessTimeLow();
    g_backwards += (int)(now - g_last) < 0;
    g_last = now;
}
static int called(int by, int count, int argument, void* common) { (void)by; (void)count; (void)argument; (void)common; look(); for (volatile int n = 0; n < 900; n++) {} look(); return 0; }
static int woken(u32 size, void* argument)
{
    (void)size; (void)argument;
    for (int i = 0; i < 4000; i++)          /* (the second half with callbacks that come while it sleeps) */
    {
        u32 limit = 1000;
        for (volatile int n = 0; n < i * 29 % 1700; n++) {}         /* (so its clock is ahead of theirs now and then) */
        if (i == 2000) g_called = sceKernelCreateCallback("called", 0, called, 0);
        sceKernelPollSema(g_ping[i < 2000 ? i & 1 : 0], 1);         /* (what came too early) */
        look();
        g_unwoken += (i < 2000 ? sceKernelWaitSema(g_ping[i & 1], 1, &limit) : sceKernelWaitSemaCB(g_ping[0], 1, &limit)) != 0;
        look();
        g_too_much += limit > 1000;
    }
    g_stop = 1;
    return 0;
}
static int impatient(u32 size, void* argument)
{
    u32 limit = 300;
    const u32 before = (u32)sceKernelGetProcessTimeLow();
    (void)size; (void)argument;
    g_got[0] = sceKernelLockMutex(g_lock, 1, &limit);
    g_got[1] = (u32)sceKernelGetProcessTimeLow() - before >= 300;
    return 0;
}
__attribute__((used)) int (*const g_more[])(u32, void*) = { waker, woken, impatient, (int (*)(u32, void*))called };
static void clocks(void)
{
    int ids[3];
    for (int i = 0; i < 2; i++) g_ping[i] = sceKernelCreateSema("ping", 0, 0, 1, 0);
    for (int i = 0; i < 3; i++) ids[i] = sceKernelCreateThread("c", i < 2 ? waker : woken, NORMAL - i, 0x1000, 0, i < 2 ? 0x10000 << i : 0, 0);
    for (int i = 0; i < 3; i++) sceKernelStartThread(ids[i], sizeof i, &i);
    for (int i = 0; i < 3; i++) sceKernelWaitThreadEnd(ids[i], 0, 0);
    sceClibPrintf("woken: %d before it slept, %d with too much time left, %d not\n", g_backwards, g_too_much, g_unwoken);
    g_lock = sceKernelCreateMutex("held", 2, 2, 0);
    const int id = sceKernelCreateThread("impatient", impatient, NORMAL, 0x1000, 0, 0, 0);
    sceKernelStartThread(id, 0, 0);
    sceKernelDelayThread(1000);
    const int late = g_got[0], three = sceKernelUnlockMutex(g_lock, 3), two = sceKernelUnlockMutex(g_lock, 2);
    sceClibPrintf("held: %x %d, three of two %x, two %x\n", late, g_got[1], three, two);
    /* by priority too, who is as urgent as one who waits comes after it */
    u32 limit = 100;
    g_free = sceKernelCreateSema("equal", 0x2000, 1, 10, 0);
    start_waiter(0, 0, 3, 0);
    sceClibPrintf("behind an equal one %x\n", sceKernelWaitSema(g_free, 1, &limit));
}

/* the first beat of the screen: a picture given now is shown from the next one on. One that is refused changes nothing */
static u32 g_picture[2 * 16];
static void picture(void)
{
    u32 frame[6] = { 24, (u32)g_picture, 16, 0, 8, 2 };
    for (int i = 0; i < 32; i++) g_picture[i] = 0xFF000000u + (u32)i;
    const int before = sceDisplayWaitSetFrameBuf(), given = sceDisplaySetFrameBuf(frame, 1);
    const u32 early = (u32)sceKernelGetProcessTimeLow();
    sceDisplayWaitSetFrameBuf();
    const u32 shown = (u32)sceKernelGetProcessTimeLow();
    frame[4] = 2000;
    sceClibPrintf("picture %x %x, %s, refused %x\n", before, given, early < 16683 && shown >= 16683 && shown < 16800 ? "shown at the next beat" : "not at the next beat", sceDisplaySetFrameBuf(frame, 1));
    sceClibPrintf("%hhx %hhd %hu %hd|%.*f|%*d|%n%d\n", -1, 0x1FF, 0x12345, 0x18000, -1, 1.5, -4, 7, (int*)0, 5);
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

/* the game's own folder is only to be read; and a file only for what it was opened for */
static void rights(void)
{
    char text[8] = { 0 };
    int f = sceIoOpen("app0:g.txt", 1, 0);
    const int n = sceIoRead(f, text, 7), wrong = sceIoWrite(f, "x", 1), closed = sceIoClose(f);
    sceClibPrintf("game: %d %s, %x %x, write %x, new %x, remove %x\n", n, text, wrong, closed, sceIoOpen("app0:g.txt", 3, 0), sceIoOpen("app0:n.txt", 0x602, 0777), sceIoRemove("app0:g.txt"));
    put("ux0:data/two", 0x602, "one", 3);
    put("ux0:data/two", 0x102, "two", 3);
    const int out = sceIoRename("app0:g.txt", "ux0:data/g"), over = sceIoRename("ux0:data/two", "app0:g.txt"), in = sceIoRename("ux0:data/two", "app0:n.txt");
    f = sceIoOpen("ux0:data/two", 1, 0);
    text[sceIoRead(f, text, 7)] = 0;
    sceIoClose(f);
    f = sceIoOpen("ux0:data/two", 2, 0);
    const int blind = sceIoRead(f, text + 7, 1), wrote = sceIoWrite(f, "O", 1), synced = sceIoSyncByFd(f);
    sceClibPrintf("moved %x %x %x, %s, blind %x %d %x %x %x\n", out, over, in, text, blind, wrote, synced, sceIoClose(f), sceIoClose(f));
}
/* (only in the run that brings the folder "full": no file can be larger than 40960 bytes) */
static void full(void)
{
    static char block[3900];
    for (int way = 0; way < 2; way++)
    {
        const int f = sceIoOpen("ux0:data/save", 0x602, 0777);
        int all = 0, bad = 0, last = 0;
        for (int i = 0; i < 12; i++) (last = sceIoWrite(f, block, sizeof block)) < 0 ? bad++ : (all += last);
        const int synced = way ? 0 : sceIoSyncByFd(f);
        sceClibPrintf("full: %d written, %d not %x, sync %x, close %x\n", all, bad, last, synced, sceIoClose(f));
    }
    sceKernelExitProcess(0);
}

static void outside(void)
{
    struct { u64 time; u32 buttons; unsigned char sticks[4], rest[16]; } pad;
    struct { u64 time; u32 status, count; struct { unsigned char id, force; short x, y; unsigned char rest[8]; unsigned short more; } report[8]; } touch;
    static short sound[2 * 256];
    u64 last = 0;
    int apart = 0;
    sceCtrlPeekBufferNegative(0, &pad, 1);
    const u32 none = pad.buttons;
    sceTouchPeek(0, &touch, 1);
    sceClibPrintf("at rest: %x, sticks %d %d, off %u touches, ", none, pad.sticks[0], pad.sticks[3], touch.count);
    sceCtrlSetSamplingMode(1);
    sceTouchSetSamplingState(0, 1);
    sceTouchSetSamplingState(1, 1);
    sceCtrlPeekBufferPositive(0, &pad, 1);
    sceTouchPeek(1, &touch, 1);
    sceClibPrintf("on: sticks %d %d, back %u touches\n", pad.sticks[0], pad.sticks[3], touch.count);
    for (int i = 0; i < 6; i++)             /* one look a beat at each surface, however often it is asked */
    {
        const int result = sceTouchRead(i & 1, &touch, 1);
        apart += result != 1 || (i > 1 && touch.time - last != (i & 1 ? 0 : 16683) && touch.time - last != (i & 1 ? 0 : 16684));
        last = touch.time;
    }
    sceClibPrintf("touches %s\n", apart ? "not a beat apart" : "a beat apart");
    last = 0, apart = 0;
    do
    {
        sceCtrlReadBufferPositive(0, &pad, 1);
        apart += last && pad.time - last != 16683 && pad.time - last != 16684;      /* one look a beat, each only once */
        last = pad.time;
    } while (!(pad.buttons & 8));
    sceTouchPeek(0, &touch, 1);
    sceClibPrintf("start with %d %d, %d not a beat apart, %u touches, second at %d %d\n", pad.sticks[0], pad.sticks[3], apart, touch.count, touch.report[1].x, touch.report[1].y);
    for (int i = 0; i < 512; i++) sound[i] = (short)(i * 100);
    const int port = sceAudioOutOpenPort(0, 256, 48000, 1), loud[2] = { 0, 40000 };
    const int volume = sceAudioOutSetVolume(port, 3, loud), nowhere = sceAudioOutSetVolume(port, 3, 0), empty = sceAudioOutOutput(port, 0x1000);
    sceClibPrintf("sound refused: %x %x %x %x %x\n", volume, nowhere, empty, sceAudioOutOpenPort(0, 100, 48000, 1), sceAudioOutOpenPort(0, 65536, 48000, 1));
    u32 before = (u32)sceKernelGetProcessTimeLow();
    for (int i = 0; i < 12; i++) sceAudioOutOutput(port, sound);
    const u32 ten = (u32)sceKernelGetProcessTimeLow() - before;                     /* one plays, one waits: ten blocks are through */
    sceAudioOutOutput(port, 0);
    const u32 all = (u32)sceKernelGetProcessTimeLow() - before;
    sceClibPrintf("sound: ten blocks %s, all %s, bad rate %x\n", ten - 53333 < 100 ? "in time" : "not in time", all - 64000 < 100 ? "in time" : "not in time", sceAudioOutOpenPort(0, 256, 44100, 1));
}

int start(void)
{
    char state[88];
    if (!sceIoGetstat("ux0:data/full", state)) full();
    picture();
    queues();
    clocks();
    rights();
    files();
    outside();
    if (sceIoGetstat("ux0:data/fault", 0) != (int)0x80010002) *(volatile int*)0x12345678 = 1;    /* (only in the run that brings this file) */
    sceKernelExitProcess(0);
    return 0;
}
