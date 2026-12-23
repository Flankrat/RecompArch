/* SPDX-License-Identifier: GPL-3.0-or-later */
/* test_vita_kernel.py: event flags, condition variables, callbacks, message pipes, dates and power, for the Vita's processor. System functions as in vita_threads.c. */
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
SYSTEM(0x109, sceKernelTryLockMutex)
SYSTEM(0x10A, sceKernelGetProcessTimeLow)
SYSTEM(0x10B, sceKernelCreateEventFlag)
SYSTEM(0x10C, sceKernelSetEventFlag)
SYSTEM(0x10D, sceKernelClearEventFlag)
SYSTEM(0x10E, sceKernelWaitEventFlag)
SYSTEM(0x10F, sceKernelPollEventFlag)
SYSTEM(0x110, sceKernelDeleteEventFlag)
SYSTEM(0x111, sceKernelGetEventFlagInfo)
SYSTEM(0x112, sceKernelCreateCond)
SYSTEM(0x113, sceKernelDeleteCond)
SYSTEM(0x114, sceKernelWaitCond)
SYSTEM(0x115, sceKernelSignalCond)
SYSTEM(0x116, sceKernelSignalCondAll)
SYSTEM(0x117, sceKernelSignalCondTo)
SYSTEM(0x118, sceKernelCreateLwMutex)
SYSTEM(0x119, sceKernelLockLwMutex)
SYSTEM(0x11A, sceKernelUnlockLwMutex)
SYSTEM(0x11B, sceKernelCreateLwCond)
SYSTEM(0x11C, sceKernelWaitLwCond)
SYSTEM(0x11D, sceKernelSignalLwCond)
SYSTEM(0x11E, sceKernelCreateCallback)
SYSTEM(0x11F, sceKernelNotifyCallback)
SYSTEM(0x120, sceKernelCheckCallback)
SYSTEM(0x121, sceKernelGetCallbackCount)
SYSTEM(0x122, sceKernelDelayThreadCB)
SYSTEM(0x123, sceKernelCreateSema)
SYSTEM(0x124, sceKernelWaitSemaCB)
SYSTEM(0x125, sceKernelWaitSema)
SYSTEM(0x126, sceKernelSignalSema)
SYSTEM(0x127, sceKernelExitDeleteThread)
SYSTEM(0x128, sceKernelWaitCondCB)
SYSTEM(0x129, sceRtcGetCurrentTick)
SYSTEM(0x12A, sceRtcGetCurrentClockLocalTime)
SYSTEM(0x12B, sceRtcGetDayOfWeek)
SYSTEM(0x12C, sceRtcGetDaysInMonth)
SYSTEM(0x12D, sceRtcCheckValid)
SYSTEM(0x12E, sceRtcTickAddMonths)
SYSTEM(0x12F, sceRtcTickAddDays)
SYSTEM(0x130, sceRtcFormatRFC2822)
SYSTEM(0x131, sceRtcFormatRFC3339)
SYSTEM(0x132, sceRtcParseDateTime)
SYSTEM(0x133, sceRtcSetTick)
SYSTEM(0x134, sceRtcGetTick)
SYSTEM(0x135, sceRtcGetDosTime)
SYSTEM(0x136, sceRtcSetDosTime)
SYSTEM(0x137, sceRtcGetWin32FileTime)
SYSTEM(0x138, sceRtcSetWin32FileTime, void*, u64)
SYSTEM(0x139, sceRtcGetTime_t)
SYSTEM(0x13A, sceRtcTickAddSeconds, u64*, const u64*, long long)
SYSTEM(0x13B, sceRtcCompareTick)
SYSTEM(0x13C, sceRtcFormatRFC3339LocalTime)
SYSTEM(0x13D, sceRtcParseRFC3339)
SYSTEM(0x13E, scePowerRegisterCallback)
SYSTEM(0x13F, scePowerUnregisterCallback)
SYSTEM(0x140, scePowerSetArmClockFrequency)
SYSTEM(0x141, scePowerGetArmClockFrequency)
SYSTEM(0x142, sceKernelCreateMsgPipe)
SYSTEM(0x143, sceKernelDeleteMsgPipe)
SYSTEM(0x144, sceKernelSendMsgPipe)
SYSTEM(0x145, sceKernelReceiveMsgPipe)
SYSTEM(0x146, sceKernelTrySendMsgPipe)
SYSTEM(0x147, sceKernelTryReceiveMsgPipe)
SYSTEM(0x148, sceKernelCancelMsgPipe)
SYSTEM(0x149, sceKernelGetMsgPipeInfo)
SYSTEM(0x14A, sceKernelReceiveMsgPipeCB)

#define NORMAL 0x10000100
#define FAR __attribute__((noinline)) static
static char g_log[64];
static volatile int g_at;
static void note(char c) { g_log[g_at++] = c; g_log[g_at] = 0; }
static void clear(void) { g_at = 0; g_log[0] = 0; }
static int g_flag, g_lock, g_cond, g_sema, g_callback;
static volatile int g_ready, g_value[8];
static long long g_light[4];
static int g_light_cond[4];
static u32 now(void) { return (u32)sceKernelGetProcessTimeLow(); }

struct wish { int place; u32 bits, mode, limit; };
static int flag_waiter(u32 size, void* argument)
{
    struct wish w = *(struct wish*)argument;
    u32 seen = 0xEEEE;
    (void)size;
    const int r = sceKernelWaitEventFlag(g_flag, w.bits, w.mode, &seen, w.limit ? &w.limit : 0);
    g_value[w.place] = r ? r : (int)seen;
    note((char)('a' + w.place));
    return 0;
}
static int cond_waiter(u32 size, void* argument)
{
    const int me = *(int*)argument;
    (void)size;
    sceKernelLockMutex(g_lock, me == 2 ? 2 : 1, 0);         /* (one has it twice) */
    note((char)('a' + me));
    const int r = sceKernelWaitCond(g_cond, 0);
    g_value[me] = r;
    note((char)('A' + me));
    sceKernelDelayThread(200);                              /* nobody else is in here meanwhile */
    note((char)('A' + me));
    sceKernelUnlockMutex(g_lock, me == 2 ? 2 : 1);
    return 0;
}
static int holder(u32 size, void* argument)                 /* has the lock for so long */
{
    (void)size;
    sceKernelLockMutex(g_lock, 1, 0);
    sceKernelDelayThread(*(int*)argument);
    sceKernelUnlockMutex(g_lock, 1);
    return 0;
}
static int light_waiter(u32 size, void* argument)
{
    (void)size; (void)argument;
    sceKernelLockLwMutex(g_light, 1, 0);
    while (!g_ready) sceKernelWaitLwCond(g_light_cond, 0);
    note('L');
    sceKernelUnlockLwMutex(g_light, 1);
    return 0;
}
static int called(int id, int count, int argument, void* common)
{
    (void)id;
    sceClibPrintf("called: %d times, %d, %s\n", count, argument, (const char*)common);
    if (argument == 5) { sceKernelDelayThread(400); note('c'); }
    return argument == 9;                                   /* 9: never again */
}
static int sleeper(u32 size, void* argument)
{
    (void)size; (void)argument;
    g_callback = sceKernelCreateCallback("called", 0, called, "with this");
    float kept = 1.5f;
    __asm__ volatile("" : "+t"(kept));
    u32 before = now();
    sceKernelDelayThread(500);                              /* not one of those in which it may be called */
    sceClibPrintf("nobody yet, %d waiting\n", sceKernelGetCallbackCount(g_callback));
    const int first = sceKernelCheckCallback(), second = sceKernelCheckCallback();
    sceClibPrintf("check %d %d\n", first, second);
    before = now();
    sceKernelDelayThreadCB(2000);
    const u32 took = now() - before;
    sceClibPrintf("slept %s\n", took >= 2000 && took < 2100 ? "as long as asked" : "another time");
    u32 limit = 3000;
    const int r = sceKernelWaitSemaCB(g_sema, 1, &limit);   /* it comes while the callback is at work */
    note('s');
    sceClibPrintf("semaphore %x, %s\n", r, limit > 2000 && limit < 3000 ? "in time" : "late");
    limit = 300;                                            /* the time runs out while the callback is at work */
    const int late = sceKernelWaitSemaCB(g_sema, 5, &limit);
    sceClibPrintf("late %x, left %u\n", late, limit);
    sceKernelLockMutex(g_lock, 1, 0);
    const int woken = sceKernelWaitCondCB(g_cond, 0);       /* signalled while the callback is at work: it has its mutex again */
    sceClibPrintf("condition %x, mine %x\n", woken, sceKernelUnlockMutex(g_lock, 1));
    sceKernelLockMutex(g_lock, 1, 0);
    limit = 800;                                            /* signalled in time, then waits for its mutex much longer and is called meanwhile */
    const int slow = sceKernelWaitCondCB(g_cond, &limit);
    sceClibPrintf("signalled in time %x, mine %x\n", slow, sceKernelUnlockMutex(g_lock, 1));
    return kept == 1.5f ? 21 : 0;
}
static int taker(u32 size, void* argument) { (void)size; (void)argument; sceKernelWaitSema(g_sema, 1, 0); note('t'); return 0; }
static int gone(u32 size, void* argument) { (void)size; (void)argument; g_value[7] = sceKernelCreateCallback("gone", 0, called, 0); sceKernelExitDeleteThread(0); return 0; }

static int g_pipe;
static char g_many[4096];
struct parcel { int place; u32 size, mode, limit; };
static char g_got[8][16];
static int receiver(u32 size, void* argument)
{
    const struct parcel p = *(struct parcel*)argument;
    u32 limit = p.limit, got = 77;
    (void)size;
    const int r = sceKernelReceiveMsgPipe(g_pipe, g_got[p.place], p.size, p.mode, &got, limit ? &limit : 0);
    note((char)('a' + p.place));
    g_value[p.place] = r ? r : (int)got;
    return 0;
}
static int sender(u32 size, void* argument)
{
    const struct parcel p = *(struct parcel*)argument;
    char text[200];
    u32 sent = 77;
    (void)size;
    for (u32 i = 0; i < p.size; i++) text[i] = (char)('a' + p.place);
    const int r = sceKernelSendMsgPipe(g_pipe, text, p.size, p.mode, &sent, 0);
    note((char)('A' + p.place));
    g_value[p.place] = r ? r : (int)sent;
    return 0;
}
__attribute__((used)) int (*const g_functions[])(u32, void*) = { flag_waiter, cond_waiter, light_waiter, sleeper, taker, gone, holder, receiver, sender };
__attribute__((used)) int (*const g_callbacks[])(int, int, int, void*) = { called };

static int start_thread(int (*function)(u32, void*), int priority, u32 size, const void* argument)
{
    const int id = sceKernelCreateThread("thread", function, NORMAL + priority, 0x2000, 0, 0, 0);
    sceKernelStartThread(id, size, argument);
    sceKernelDelayThread(50);
    return id;
}
static void want(int place, u32 bits, u32 mode, u32 limit) { const struct wish w = { place, bits, mode, limit }; g_value[place] = 0; start_thread(flag_waiter, 0, sizeof w, &w); }

FAR void flags(void)
{
    u32 seen = 0, info[14] = { sizeof info };
    g_flag = sceKernelCreateEventFlag("flag", 0x1000, 0x10, 0);
    const int no = sceKernelPollEventFlag(g_flag, 0x11, 0, &seen), any = sceKernelPollEventFlag(g_flag, 0x11, 1, &seen);
    sceClibPrintf("poll %x %x saw %x, nothing asked %x\n", no, any, seen, sceKernelPollEventFlag(g_flag, 0, 1, &seen));
    want(0, 6, 0, 0);           /* both */
    want(1, 6, 1 | 4, 0);       /* either, and takes what it asked for */
    want(2, 2, 1, 0);           /* comes too late: b took it */
    want(3, 0x100, 0, 300);     /* never */
    sceKernelGetEventFlagInfo(g_flag, info);
    sceClibPrintf("info %u %s %x %x %x %u\n", info[0], (const char*)&info[2], info[10], info[11], info[12], info[13]);
    sceKernelSetEventFlag(g_flag, 2);
    sceKernelDelayThread(50);
    sceClibPrintf("two: %s %x\n", g_log, g_value[1]);
    sceKernelSetEventFlag(g_flag, 4);
    sceKernelDelayThread(50);
    sceKernelSetEventFlag(g_flag, 2);
    sceKernelDelayThread(500);
    sceClibPrintf("then: %s %x %x %x\n", g_log, g_value[0], g_value[2], g_value[3]);
    sceKernelClearEventFlag(g_flag, ~4u);
    sceKernelPollEventFlag(g_flag, 0x10, 2, &seen);
    const u32 all = seen;
    sceClibPrintf("cleared %x, all gone %x\n", all, sceKernelPollEventFlag(g_flag, 0xFFFFFFFF, 1, &seen));
    want(4, 1, 0, 0);
    const int removed = sceKernelDeleteEventFlag(g_flag);
    sceKernelDelayThread(50);
    sceClibPrintf("deleted %x %x, again %x\n", removed, g_value[4], sceKernelSetEventFlag(g_flag, 1));
    g_flag = sceKernelCreateEventFlag("one", 0, 0, 0);
    want(5, 1, 0, 0);
    sceClibPrintf("only one %x\n", sceKernelWaitEventFlag(g_flag, 1, 0, 0, 0));
    sceKernelSetEventFlag(g_flag, 1);
    sceKernelDelayThread(50);
}

FAR void conditions(void)
{
    int ids[4];
    clear();
    g_lock = sceKernelCreateMutex("lock", 2, 0, 0);
    g_cond = sceKernelCreateCond("cond", 0, g_lock, 0);
    sceClibPrintf("without the lock %x, no lock %x\n", sceKernelWaitCond(g_cond, 0), sceKernelCreateCond("none", 0, 77, 0));
    const int wait = 300;
    u32 soon = 100;
    const int other = start_thread(holder, 0, 4, &wait);
    sceClibPrintf("somebody else's %x, %u\n", sceKernelWaitCond(g_cond, &soon), soon);
    sceKernelWaitThreadEnd(other, 0, 0);
    for (int i = 0; i < 4; i++) ids[i] = start_thread(cond_waiter, 0, 4, &i);
    sceKernelSignalCondTo(g_cond, ids[2]);
    sceKernelDelayThread(500);
    sceKernelSignalCond(g_cond);
    sceKernelDelayThread(500);
    sceKernelLockMutex(g_lock, 1, 0);
    sceKernelSignalCondAll(g_cond);
    sceKernelDelayThread(100);
    note('-');                                              /* they are woken, but the lock is still here */
    sceKernelUnlockMutex(g_lock, 1);
    for (int i = 0; i < 4; i++) sceKernelWaitThreadEnd(ids[i], 0, 0);
    sceClibPrintf("order %s, %d\n", g_log, g_value[0] | g_value[1] | g_value[2] | g_value[3]);
    u32 limit = 200;
    sceKernelLockMutex(g_lock, 3, 0);
    const int late = sceKernelWaitCond(g_cond, &limit);
    sceClibPrintf("late %x, left %u, still mine %x %x\n", late, limit, sceKernelUnlockMutex(g_lock, 3), sceKernelUnlockMutex(g_lock, 1));
    const int zero = 0;
    clear();
    start_thread(cond_waiter, 0, 4, &zero);
    sceKernelDeleteCond(g_cond);
    sceKernelDelayThread(500);
    sceClibPrintf("deleted %x %s, again %x\n", g_value[0], g_log, sceKernelSignalCond(g_cond));
    clear();
    sceKernelCreateLwMutex(g_light, "light", 0, 0, 0);
    sceKernelCreateLwCond(g_light_cond, "light", 0, g_light, 0);
    const int t = start_thread(light_waiter, 0, 0, 0);
    sceKernelSignalLwCond(g_light_cond);                    /* woken for nothing: it looks and sleeps again */
    sceKernelDelayThread(50);
    note('1');
    g_ready = 1;
    sceKernelSignalLwCond(g_light_cond);
    sceKernelWaitThreadEnd(t, 0, 0);
    sceClibPrintf("light %s, unknown %x\n", g_log, sceKernelWaitLwCond(g_light, 0));
}

FAR void callbacks(void)
{
    int status = 0;
    clear();
    g_sema = sceKernelCreateSema("sema", 0, 0, 10, 0);
    g_cond = sceKernelCreateCond("cond", 0, g_lock, 0);
    const int t = start_thread(sleeper, 0, 0, 0);
    for (int i = 1; i <= 3; i++) sceKernelNotifyCallback(g_callback, i);
    sceKernelDelayThread(1000);
    sceKernelNotifyCallback(g_callback, 4);                 /* in its sleep */
    sceKernelDelayThread(2000);
    const int other = start_thread(taker, 0, 0, 0);         /* waits behind it */
    sceKernelNotifyCallback(g_callback, 5);
    sceKernelDelayThread(100);
    sceKernelSignalSema(g_sema, 1);                         /* the first in the queue gets it, though a callback runs there */
    sceKernelDelayThread(500);
    sceKernelNotifyCallback(g_callback, 5);
    sceKernelDelayThread(700);
    sceKernelNotifyCallback(g_callback, 5);
    sceKernelDelayThread(100);
    sceKernelSignalCond(g_cond);
    sceKernelDelayThread(700);
    const int wait = 2000;                                  /* the lock is free while the sleeper waits for the signal */
    start_thread(holder, 0, 4, &wait);
    sceKernelSignalCond(g_cond);
    sceKernelDelayThread(100);
    sceKernelNotifyCallback(g_callback, 5);
    sceKernelWaitThreadEnd(t, &status, 0);
    sceKernelSignalSema(g_sema, 1);
    sceKernelWaitThreadEnd(other, 0, 0);
    sceClibPrintf("order %s, %d\n", g_log, status);
    const int mine = sceKernelCreateCallback("mine", 0, called, "mine");
    sceKernelNotifyCallback(mine, 9);
    const int once = sceKernelCheckCallback();
    sceClibPrintf("once %d, then %x\n", once, sceKernelNotifyCallback(mine, 1));
    start_thread(gone, 0, 0, 0);
    sceClibPrintf("with its thread %x\n", sceKernelNotifyCallback(g_value[7], 1));
    const int power = sceKernelCreateCallback("power", 0, called, "power");
    const int a = scePowerRegisterCallback(power), b = scePowerRegisterCallback(power), c = scePowerRegisterCallback(1), d = scePowerUnregisterCallback(power);
    sceClibPrintf("power %x %x %x %x %x, %d", a, b, c, d, scePowerUnregisterCallback(power), scePowerGetArmClockFrequency());
    scePowerSetArmClockFrequency(444);
    sceClibPrintf(" %d\n", scePowerGetArmClockFrequency());
}

static int start_parcel(int (*function)(u32, void*), int priority, int place, u32 size, u32 mode, u32 limit)
{
    const struct parcel p = { place, size, mode, limit };
    g_value[place] = 0;
    return start_thread(function, priority, sizeof p, &p);
}
FAR void pipes(void)
{
    char text[16] = "";
    u32 got = 77, limit = 300, info[15] = { sizeof info };
    int senders = -1, receivers = -1;
    clear();
    const int wrong = sceKernelCreateMsgPipe("wrong", 0x41, 0, 0x1000, 0);
    g_pipe = sceKernelCreateMsgPipe("pipe", 0x40, 12, 100, 0);
    sceClibPrintf("type %x, empty %x", wrong, sceKernelTryReceiveMsgPipe(g_pipe, text, 4, 0, &got));
    sceClibPrintf(" %u, too long %x, nowhere %x, nothing %x", got, sceKernelTrySendMsgPipe(g_pipe, g_many, 4097, 0, 0), sceKernelTrySendMsgPipe(g_pipe, 0, 1, 0, 0), sceKernelTrySendMsgPipe(g_pipe, g_many, 0, 0, &got));
    sceClibPrintf(" %u\n", got);
    start_parcel(receiver, 0, 0, 10, 0, 0);                 /* whatever comes */
    start_parcel(receiver, 0, 1, 10, 1, 0);                 /* ten bytes, not less */
    sceKernelSendMsgPipe(g_pipe, "abc", 3, 0, 0, 0);
    sceKernelSendMsgPipe(g_pipe, "defghi", 6, 0, 0, 0);
    sceKernelDelayThread(50);
    sceClibPrintf("ones %d %s,", g_value[0], g_got[0]);
    sceClibPrintf(" %d %s,", g_value[1], g_got[1]);
    sceKernelSendMsgPipe(g_pipe, "jklmno", 7, 1, &got, 0);
    sceKernelDelayThread(50);
    sceClibPrintf(" %d %s, sent %u\n", g_value[1], g_got[1], got);
    got = 0;
    const int look = sceKernelTryReceiveMsgPipe(g_pipe, text, 16, 0x100, &got), all = sceKernelTryReceiveMsgPipe(g_pipe, text, 4, 1, 0);
    sceClibPrintf("look %x %u, not all %x", look, got, all);
    text[0] = 0;
    got = 77;                                               /* (who doesn't wait isn't told how many) */
    sceKernelReceiveMsgPipe(g_pipe, text, 16, 0x10, &got, 0);
    sceClibPrintf(", %s %u\n", text, got);
    clear();
    sceKernelSendMsgPipe(g_pipe, g_many, 4000, 1, 0, 0);
    start_parcel(sender, 0, 2, 200, 1, 0);                  /* no room for all of it */
    start_parcel(sender, 0, 3, 60, 0, 0);                   /* would have room, but waits behind */
    sceClibPrintf("full %x %x, ", sceKernelTrySendMsgPipe(g_pipe, "x", 1, 0, 0), sceKernelTrySendMsgPipe(g_pipe, g_many, 97, 1, 0));
    sceKernelGetMsgPipeInfo(g_pipe, info);
    sceClibPrintf("info %u %s %x %d %d %u %u, ", info[0], (const char*)&info[2], info[10], info[11], info[12], info[13], info[14]);
    sceKernelReceiveMsgPipe(g_pipe, g_many, 50, 1, 0, 0);
    sceKernelDelayThread(50);
    sceClibPrintf("%d, ", g_at);                            /* still no room for all of it */
    sceKernelReceiveMsgPipe(g_pipe, g_many, 100, 1, 0, 0);
    sceKernelDelayThread(50);
    sceClibPrintf("%s %d %d\n", g_log, g_value[2], g_value[3]);
    sceKernelReceiveMsgPipe(g_pipe, g_many, 3849, 1, &got, 0);
    sceKernelReceiveMsgPipe(g_pipe, text, 2, 0, 0, 0);
    sceClibPrintf("%u, %d%c, ", got, text[0], text[1]);
    got = 0;
    sceKernelReceiveMsgPipe(g_pipe, g_many, 1000, 0, &got, 0);
    sceClibPrintf("rest %u %c %c, ", got, g_many[198], g_many[199]);
    sceKernelSendMsgPipe(g_pipe, "part", 4, 0, 0, 0);
    const int late = sceKernelReceiveMsgPipe(g_pipe, text, 10, 1, &got, &limit);
    sceClibPrintf("late %x %u, left %u\n", late, got, limit);
    sceKernelSendMsgPipe(g_pipe, g_many, 4000, 1, 0, 0);
    start_parcel(sender, 0, 2, 200, 1, 0);
    const int with_his = sceKernelTryReceiveMsgPipe(g_pipe, g_many, 4050, 1, 0), more = sceKernelTryReceiveMsgPipe(g_pipe, g_many, 151, 1, 0), rest = sceKernelTryReceiveMsgPipe(g_pipe, g_many, 150, 1, 0);
    sceClibPrintf("with what waits %x, more %x, the rest %x\n", with_his, more, rest);
    sceKernelDelayThread(50);
    sceKernelSendMsgPipe(g_pipe, "gone", 4, 0, 0, 0);
    const int emptied = sceKernelCancelMsgPipe(g_pipe, 0, 0);
    sceClibPrintf("emptied %x %x\n", emptied, sceKernelTryReceiveMsgPipe(g_pipe, text, 4, 0, 0));
    clear();
    start_parcel(receiver, 0, 4, 8, 0x101, 0);              /* looks, and wants eight */
    start_parcel(receiver, 0, 5, 8, 0, 0);
    sceKernelSendMsgPipe(g_pipe, "1234", 4, 0, 0, 0);
    sceKernelSendMsgPipe(g_pipe, "5678", 5, 0, 0, 0);
    sceKernelDelayThread(50);
    sceClibPrintf("looked %s %d %.8s, ", g_log, g_value[4], g_got[4]);
    sceClibPrintf("%d %.8s\n", g_value[5], g_got[5]);
    sceKernelReceiveMsgPipe(g_pipe, text, 16, 0, &got, 0);
    start_parcel(receiver, 0, 6, 8, 0, 0);
    start_parcel(receiver, 0, 7, 8, 0, 0);
    const int cancelled = sceKernelCancelMsgPipe(g_pipe, &senders, &receivers);
    sceKernelDelayThread(50);
    sceClibPrintf("cancelled %x %d %d, %x, ", cancelled, senders, receivers, g_value[6]);
    start_parcel(receiver, 0, 6, 8, 0, 0);
    const int gone_now = sceKernelDeleteMsgPipe(g_pipe);
    sceKernelDelayThread(50);
    sceClibPrintf("deleted %x, %x, again %x\n", gone_now, g_value[6], sceKernelCancelMsgPipe(g_pipe, 0, 0));
    clear();
    g_pipe = sceKernelCreateMsgPipe("urgent", 0x40, 2, 0x1000, 0);
    start_parcel(receiver, 5, 0, 1, 0, 0);
    start_parcel(receiver, -5, 1, 1, 0, 0);
    start_parcel(receiver, 0, 2, 2, 1, 0);
    sceKernelSendMsgPipe(g_pipe, "123", 3, 0, 0, 0);        /* the third gets two, then the least urgent waits */
    start_parcel(receiver, -9, 3, 1, 0, 0);
    sceKernelSendMsgPipe(g_pipe, "45", 2, 0, 0, 0);
    sceKernelDelayThread(50);
    sceClibPrintf("urgent %s, ", g_log);
    clear();
    start_parcel(receiver, 5, 0, 2, 1, 0);
    sceKernelSendMsgPipe(g_pipe, "6", 1, 0, 0, 0);          /* it has one of its two bytes: now nobody goes before it */
    start_parcel(receiver, -5, 1, 1, 0, 0);
    sceKernelSendMsgPipe(g_pipe, "78", 2, 0, 0, 0);
    sceKernelDelayThread(50);
    sceClibPrintf("begun %d %.2s, %d %.1s\n", g_value[0], g_got[0], g_value[1], g_got[1]);
}

struct date { unsigned short year, month, day, hour, minute, second; u32 microsecond; };
static void show(const char* what, const struct date* d) { sceClibPrintf("%s %d-%d-%d %d:%d:%d.%06d\n", what, d->year, d->month, d->day, d->hour, d->minute, d->second, d->microsecond); }
FAR void dates(void)
{
    static const char* const texts[] = { "2002-10-02T10:00:00-05:00", "2002-10-02T15:00:00.05Z", "Wed, 02 Oct 2002 10:00:00 -0500", "2 Oct 2002 15:00 GMT", "2002-13-02T10:00:00Z", "2002-10-02T10:00:00", "soon" };
    static const int ends[][3] = { { 1, 1, 1 }, { 1900, 2, 28 }, { 2000, 2, 29 }, { 2024, 12, 31 }, { 9999, 12, 31 } };
    struct date d;
    u64 tick, other;
    u32 small = 0;
    char text[64];
    sceRtcGetCurrentTick(&tick);
    sceRtcGetCurrentClockLocalTime(&d);
    sceClibPrintf("tick %llu\n", tick);
    show("local", &d);
    for (int i = 0; i < 5; i++) sceClibPrintf("%d:%d/%d ", ends[i][0], sceRtcGetDayOfWeek(ends[i][0], ends[i][1], ends[i][2]), sceRtcGetDaysInMonth(ends[i][0], ends[i][1]));
    sceClibPrintf("%x %x\n", sceRtcGetDayOfWeek(1900, 2, 29), sceRtcGetDaysInMonth(2000, 13));
    for (int i = 0; i < 7; i++) { other = 0; const int r = sceRtcParseDateTime(&other, texts[i]); sceClibPrintf("%x %llu\n", r, other); }
    sceClibPrintf("strictly %x\n", sceRtcParseRFC3339(&other, texts[2]));
    const struct date leap = { 2024, 1, 31, 23, 59, 58, 123456 };
    sceRtcGetTick(&leap, &tick);
    sceRtcTickAddMonths(&other, &tick, 1);
    sceRtcSetTick(&d, &other);
    show("a month later", &d);
    sceRtcTickAddMonths(&other, &tick, -11);
    sceRtcSetTick(&d, &other);
    show("eleven earlier", &d);
    sceRtcTickAddSeconds(&other, &tick, -86400 * 400ll);
    sceClibPrintf("before %x, ", sceRtcCompareTick(&other, &tick));
    sceRtcTickAddDays(&other, &other, 400);
    sceClibPrintf("same %d, too far %x\n", sceRtcCompareTick(&other, &tick), sceRtcTickAddDays(&other, &tick, -800000));
    sceRtcFormatRFC2822(text, &tick, -90);
    sceClibPrintf("%s | ", text);
    sceRtcFormatRFC3339(text, &tick, 330);
    sceClibPrintf("%s | ", text);
    sceRtcFormatRFC3339(text, &tick, 0);
    sceClibPrintf("%s | ", text);
    sceRtcFormatRFC3339LocalTime(text, &tick);
    sceClibPrintf("%s\n", text);
    sceRtcGetDosTime(&leap, &small);
    sceRtcSetDosTime(&d, small);
    sceClibPrintf("dos %x ", small);
    show("is", &d);
    sceRtcGetWin32FileTime(&leap, &other);
    sceRtcSetWin32FileTime(&d, other);
    sceClibPrintf("windows %llu ", other);
    show("is", &d);
    sceRtcGetTime_t(&leap, &small);
    d.day = 32;
    sceClibPrintf("unix %u, not valid %x, nowhere %x\n", small, sceRtcCheckValid(&d), sceRtcGetCurrentTick(0));
}

/* The program of point A in the review of #131 (rev-vita3 saw it not end once; rev-vita4 could not repeat that): two waiters with every kind of timed
   wait, two wakers that never sleep. It must end, and every kind of wait must have been answered in time at least once */
static int g_storm_lock, g_storm_inner, g_storm_cond, g_storm_sema, g_storm_flag, g_storm_pipe;
static volatile int g_storm_done;
static u32 g_storm_count[2][5];                             /* per waiter: semaphore, event flag, pipe, mutex, condition answered in time */
static int storm_waiter(u32 size, void* argument)
{
    const int me = *(int*)argument;
    u32 seed = 12345u + (u32)me;
    (void)size;
    for (int round = 0; round < 200; round++)
    {
        u32 limit = 60, seen = 0, got = 0;
        char c;
        g_storm_count[me][0] += !sceKernelWaitSema(g_storm_sema, 1, &limit);
        limit = 60;
        g_storm_count[me][1] += !sceKernelWaitEventFlag(g_storm_flag, 1, 3, &seen, &limit);
        limit = 60;
        g_storm_count[me][2] += !sceKernelReceiveMsgPipe(g_storm_pipe, &c, 1, 1, &got, &limit);
        limit = 60;
        if (!sceKernelLockMutex(g_storm_lock, 1, &limit))
        {
            g_storm_count[me][3]++;
            sceKernelUnlockMutex(g_storm_lock, 1);
        }
        limit = 60;
        sceKernelLockMutex(g_storm_inner, 1, 0);
        g_storm_count[me][4] += !sceKernelWaitCond(g_storm_cond, &limit);
        sceKernelUnlockMutex(g_storm_inner, 1);
        seed = seed * 1664525u + 1013904223u;
        sceKernelDelayThread(seed >> 25);                   /* 0 to 127 us */
    }
    g_storm_done++;
    return 0;
}
static int storm_waker(u32 size, void* argument)
{
    const int me = *(int*)argument;
    volatile u32 work = 0;
    (void)size;
    while (g_storm_done < 2)
    {
        for (int i = 0; i < 3000 + 2000 * me; i++) work += (u32)i;
        sceKernelSignalSema(g_storm_sema, 1);
        sceKernelSetEventFlag(g_storm_flag, 1);
        u32 limit = 100;
        sceKernelSendMsgPipe(g_storm_pipe, "x", 1, 1, 0, &limit);
        sceKernelLockMutex(g_storm_lock, 1, 0);
        for (int i = 0; i < 500; i++) work += (u32)i;
        sceKernelUnlockMutex(g_storm_lock, 1);
        sceKernelSignalCondAll(g_storm_cond);
    }
    return 0;
}
__attribute__((used)) int (*const g_storm_functions[])(u32, void*) = { storm_waiter, storm_waker };

FAR void storm(void)
{
    static const int who[2] = { 0, 1 };
    int threads[4], ended[4];
    g_storm_lock = sceKernelCreateMutex("storm", 0, 0, 0);
    g_storm_inner = sceKernelCreateMutex("inner", 0, 0, 0);
    g_storm_cond = sceKernelCreateCond("storm", 0, g_storm_inner, 0);
    g_storm_sema = sceKernelCreateSema("storm", 0, 0, 10, 0);
    g_storm_flag = sceKernelCreateEventFlag("storm", 0x1000, 0, 0);
    g_storm_pipe = sceKernelCreateMsgPipe("storm", 0x40, 12, 16, 0);
    for (int i = 0; i < 4; i++) threads[i] = start_thread(i < 2 ? storm_waiter : storm_waker, i & 1, sizeof(int), &who[i & 1]);
    for (int i = 0; i < 4; i++)
    {
        u32 limit = 20000000;                               /* 20 s of the program's time: far more than it needs */
        ended[i] = sceKernelWaitThreadEnd(threads[i], 0, &limit);
    }
    int every = 1;
    for (int i = 0; i < 10; i++) every &= g_storm_count[i / 5][i % 5] > 0;
    sceClibPrintf("storm: ended %x %x %x %x, every kind of wait answered %d\n", ended[0], ended[1], ended[2], ended[3], every);
}

int start(void)
{
    flags();
    conditions();
    callbacks();
    pipes();
    dates();
    storm();
    sceKernelExitProcess(0);
    return 0;
}
