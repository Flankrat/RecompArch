// SPDX-License-Identifier: MIT (cores/xbox/LICENSE)
// recomparch_xbox_order_check: the guest CPU given out by priority (toolkit patch 0042,
// RECOMP_GUEST_LOCK=priority: how the title's threads keep the console's order on Linux). No game
// needed. Threads that act as a title's do what titles count on, while every core of the PC is
// kept busy, and each breach of the order counts as a failure:
//   recomparch_xbox_order_check [rounds]        (default 200)
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef _WIN32
#include <process.h>
#include <windows.h>
#else
#include <pthread.h>
#include <signal.h>
#include <time.h>
#include <unistd.h>
#endif
#include "xinput_xbox.h"
#include "kernel/kernel.h"
#include "kernel/xbox_memory_layout.h"
#include "platform/host_time.h"

void xbox_SchedTakenBack(long *all, long *only_slow);   /* patch 0042, src/kernel/guest_sched.h */

#ifndef _WIN32
DWORD XInputGetState(DWORD i, XINPUT_STATE *s) { (void)i; (void)s; return ERROR_DEVICE_NOT_CONNECTED; }
DWORD XInputSetState(DWORD i, XINPUT_VIBRATION *v) { (void)i; (void)v; return ERROR_DEVICE_NOT_CONNECTED; }
#endif

/* What a game's recompiled code provides: none here (as main.c) */
typedef void (*recomp_func_t)(void);
recomp_func_t recomp_lookup(uint32_t xbox_va) { (void)xbox_va; return 0; }
recomp_func_t recomp_lookup_manual(uint32_t xbox_va) { (void)xbox_va; return 0; }

static int s_failed, s_rounds = 200;
static volatile LONG s_stop_load;

static void check(int ok, const char *what)
{
    printf("  %s: %s\n", ok ? "ok" : "FAILED", what);
    if (!ok) s_failed = 1;
}

/* A kernel call as the thunk makes it (kernel_bridge.c kernel_thunk_dispatch) */
#define CALL(ordinal, what)                                                          \
    do {                                                                             \
        if (xbox_OrdinalMayBlock(ordinal)) xbox_GuestThreadResumesDue();             \
        int held_ = xbox_GuestCpuRelease(XBOX_GUEST_CPU_KERNEL, (ordinal));          \
        what;                                                                        \
        if (held_) xbox_GuestCpuAcquire();                                           \
    } while (0)
#define BACK_EDGE()                                                                  \
    do { if (__atomic_load_n(&g_xbox_guest_cpu_preempt, __ATOMIC_RELAXED)) xbox_GuestCpuPreempt(0); } while (0)

static void spin_us(int us)
{
    LARGE_INTEGER f, a, b;
    QueryPerformanceFrequency(&f);
    QueryPerformanceCounter(&a);
    do {
        BACK_EDGE();
        QueryPerformanceCounter(&b);
    } while ((b.QuadPart - a.QuadPart) * 1000000 / f.QuadPart < us);
}

static DWORD WINAPI load(LPVOID unused)
{
    volatile unsigned x = 0;
    (void)unused;
    while (!s_stop_load) x = x * 1664525u + 1013904223u;
    return 0;
}

/* What a case needs is waited for, not timed: a full PC may need seconds for what an empty one does at
 * once. Half a minute without it is a failure, which the case then names. */
#define UNTIL(what) do { int w_; for (w_ = 0; w_ < 3000 && !(what); w_++) Sleep(10); } while (0)

struct guest { DWORD (*run)(void); };
static DWORD WINAPI guest_main(LPVOID p)
{
    DWORD (*run)(void) = ((struct guest *)p)->run;
    free(p);
    xbox_GuestCpuJoin();
    run();
    xbox_GuestThreadDone();
    xbox_GuestCpuPart();
    return 0;
}

static HANDLE guest_from(LPTHREAD_START_ROUTINE start, DWORD (*run)(void), LONG priority)
{
    struct guest *g = malloc(sizeof(*g));
    HANDLE th;
    g->run = run;
    th = CreateThread(NULL, 0, start, g, CREATE_SUSPENDED, NULL);
    xbox_GuestThreadInit(th);
    xbox_GuestThreadHeld(th);           /* (created suspended, as bridge_spawn_thread) */
    xbox_KeSetBasePriorityThread(th, priority);
    return th;
}

static HANDLE guest(DWORD (*run)(void), LONG priority) { return guest_from(guest_main, run, priority); }

static void finish(HANDLE *th, int n)
{
    int i;
    for (i = 0; i < n; i++) xbox_NtResumeThread(th[i], NULL);
    for (i = 0; i < n; i++) {
        if (WaitForSingleObject(th[i], 300000) != WAIT_OBJECT_0) {
            check(0, "every thread comes to its end (one hung)");
            fflush(stdout);
            _exit(1);
        }
        CloseHandle(th[i]);
    }
}

/* A guest thread's sleep of a millisecond, as KeDelayExecutionThread */
static void doze(void)
{
    LARGE_INTEGER t;
    t.QuadPart = -10000;
    CALL(99, xbox_KeDelayExecutionThread(0, FALSE, &t));
}

/* ---- Sonic Riders' loader: the reader (+2) resumes the decompressor (-2) first and writes the job
 * after; the decompressor sets a flag when it is done and parks itself; the reader looks at the flag
 * once a millisecond, so it often comes right between the flag and the park. */
static HANDLE s_worker;
static volatile int s_job, s_flag, s_early, s_lost, s_worker_here;

static DWORD decompressor(void)
{
    int i;
    s_worker_here = 1;
    for (i = 1; i <= s_rounds; i++) {
        CALL(231, xbox_NtSuspendThread((HANDLE)(LONG_PTR)-2, NULL));
        if (s_job != i) s_early++;
        spin_us(i % 7 * 150);
        s_flag = i;
    }
    return 0;
}

static DWORD reader(void)
{
    int i;
    while (!s_worker_here) doze();
    for (i = 1; i <= s_rounds; i++) {
        int waited = 0;
        CALL(224, xbox_NtResumeThread(s_worker, NULL));
        spin_us(i % 4 ? 200 : 4000);    /* (now and then longer than a host's time slice) */
        s_job = i;
        while (s_flag != i && waited++ < 5000) doze();
        if (s_flag != i) {              /* lost: wake it once more, so the test ends */
            s_lost++;
            CALL(224, xbox_NtResumeThread(s_worker, NULL));
        }
    }
    return 0;
}

/* ---- a lower thread wakes a higher one: that one runs before the lower one's next statement. The one
 * exception is the runtime's own: a woken thread that the PC gives no time for 100 ms loses the CPU
 * again (patch 0042, look), and the waker runs on. Such rounds are counted apart, by the time measured
 * here and not by the runtime's word: it must not take the CPU back any sooner. The next round begins
 * when the answer is there, so one late answer doesn't spoil the rounds after it. */
#define NO_TIME_NS 90000000ull
static HANDLE s_event;
static volatile int s_high_here, s_asked, s_answer, s_late, s_no_time, s_no_answer;

static DWORD high(void)
{
    s_high_here = 1;
    while (s_answer != s_rounds) {
        CALL(233, xbox_NtWaitForSingleObject(s_event, FALSE, NULL));
        s_answer = s_asked;
    }
    return 0;
}

static DWORD low(void)
{
    int i;
    while (!s_high_here) doze();
    for (i = 1; i <= s_rounds; i++) {
        uint64_t since;
        int waited = 0;
        s_asked = i;
        since = xbox_HostNowNs();
        CALL(225, xbox_NtSetEvent(s_event, NULL));
        if (s_answer != i) {
            if (xbox_HostNowNs() - since >= NO_TIME_NS) s_no_time++; else s_late++;
        }
        while (s_answer != i) {
            if (waited++ == 5000) {     /* the wake is lost: once more, so the test ends */
                s_no_answer++;
                waited = 0;
                CALL(225, xbox_NtSetEvent(s_event, NULL));
            }
            doze();
        }
        spin_us(50);
    }
    return 0;
}

#ifndef _WIN32
/* ---- a woken thread that the PC gives no time, made here: a signal handler holds it for 400 ms, longer
 * than the 100 ms after which the runtime doubts that it was woken. Its event is still set, so it must
 * keep the CPU all the same; but when another thread has taken the event, its waker must get it back. */
#define HOLD_MS 400
static pthread_t s_held_thread;
static volatile sig_atomic_t s_held, s_holds;
static volatile int s_slow_here, s_slow_answer, s_slow_asked, s_slow_end, s_slow_late, s_slow_rounds;
static HANDLE s_slow_event;

static void hold(int unused)
{
    struct timespec t = { 0, HOLD_MS * 1000000L };
    (void)unused;
    s_held = 1;
    s_holds++;
    nanosleep(&t, NULL);
    s_held = 0;
}

/* The woken thread stands still from now on (wait: how the caller waits for that) */
#define HOLD(wait) do { int was_ = s_holds; pthread_kill(s_held_thread, SIGUSR1); while (s_holds == was_) wait; } while (0)

static DWORD slow_high(void)
{
    s_held_thread = pthread_self();
    s_slow_here = 1;
    while (!s_slow_end) {
        CALL(233, xbox_NtWaitForSingleObject(s_slow_event, FALSE, NULL));
        s_slow_answer = s_slow_asked;
    }
    return 0;
}

static DWORD wakes_a_slow_one(void)
{
    int i;
    while (!s_slow_here) doze();
    /* (only a round that took the time tests anything: on a full PC this thread may come too late itself) */
    for (i = 1; i <= 100 && s_slow_rounds < 3 && !s_slow_late; i++) {
        uint64_t since;
        HOLD(spin_us(50));
        s_slow_asked = i;
        since = xbox_HostNowNs();
        CALL(225, xbox_NtSetEvent(s_slow_event, NULL));
        if (s_slow_answer != i) s_slow_late++;
        if (xbox_HostNowNs() - since >= NO_TIME_NS) s_slow_rounds++;
        while (s_slow_answer != i) doze();
    }
    return 0;
}

static volatile LONG s_taken;
static DWORD WINAPI takes_it(LPVOID unused)
{
    (void)unused;
    s_taken = 1;
    if (WaitForSingleObject(s_slow_event, INFINITE) == WAIT_OBJECT_0) s_taken = 2;
    return 0;
}

static volatile int s_wrong_seen, s_stuck, s_next_late;
static DWORD wakes_nobody(void)
{
    int i;
    for (i = 0; i < 50 && !s_wrong_seen; i++) {
        HANDLE th;
        uint64_t since;
        const int was = s_slow_answer;
        s_taken = 0;
        th = CreateThread(NULL, 0, takes_it, NULL, 0, NULL);
        while (!s_taken) spin_us(50);
        spin_us(20000);                 /* (it waits by now, or it takes the event a little later) */
        HOLD(spin_us(50));
        s_slow_asked = 1000 + i;
        since = xbox_HostNowNs();
        CALL(225, xbox_NtSetEvent(s_slow_event, NULL));
        if (xbox_HostNowNs() - since >= 9000000000ull) s_stuck++;
        if (s_taken == 2 && s_slow_answer == was) s_wrong_seen = 1;     /* it was the other thread's */
        if (s_taken != 2) CALL(225, xbox_NtSetEvent(s_slow_event, NULL));
        while (s_taken != 2) doze();
        CloseHandle(th);
        while (s_held) doze();
        if (s_wrong_seen) {             /* the thread waits as before: its next wake counts at once again */
            s_slow_asked = 1500;
            since = xbox_HostNowNs();
            CALL(225, xbox_NtSetEvent(s_slow_event, NULL));
            if (s_slow_answer != 1500 && xbox_HostNowNs() - since < NO_TIME_NS) s_next_late = 1;
            while (s_slow_answer != 1500) doze();
        }
        doze();
    }
    return 0;
}

/* Holds the higher thread when it certainly waits: a lower one only runs then */
static volatile int s_hold_it, s_held_waiting, s_hold_end;
static DWORD holds_it(void)
{
    while (!s_hold_end) {
        if (s_hold_it) {
            s_hold_it = 0;
            HOLD(spin_us(50));
            s_held_waiting = 1;
        }
        doze();
    }
    return 0;
}
#endif

#ifdef ORDER_HOLDS_HOST_CALLS
/* ---- the host's own calls, with a thread held right after them (the linker sends the runtime's here) */
static HANDLE s_hold_set, s_hold_wait;  /* for this event only */
static HANDLE s_steal;                  /* what is signalled here is taken at once, as by another host thread */
static volatile int s_answers;
BOOL __real_SetEvent(HANDLE h);
DWORD __real_WaitForSingleObjectEx(HANDLE h, DWORD ms, BOOL alertable);
BOOL __wrap_SetEvent(HANDLE h)
{
    const int was = s_answers;
    const BOOL ok = __real_SetEvent(h);
    if (h && h == s_steal) __real_WaitForSingleObjectEx(h, 0, FALSE);
    if (h && h == s_hold_set) {         /* a waker stands still between the signal and all that follows */
        int i;
        for (i = 0; i < 20 && s_answers == was; i++) usleep(10000);
        usleep(20000);
    }
    return ok;
}
DWORD __wrap_WaitForSingleObjectEx(HANDLE h, DWORD ms, BOOL alertable)
{
    const DWORD r = __real_WaitForSingleObjectEx(h, ms, alertable);
    if (h && h == s_hold_wait && ms && r == WAIT_OBJECT_0) usleep(40000);   /* a woken thread has its event, no more */
    return r;
}

/* The waker is held between signal and mark: long enough for the woken thread to answer and to wait again. A mark
 * that comes then would be for a wait nobody has ended, and cost the CPU 100 ms each time */
static HANDLE s_step_event;
static long s_step_marks;               /* the CPU taken back in the rounds with the waker held */
static volatile int s_step_here, s_step_dozes, s_step_end, s_step_late, s_step_measured, s_step_stolen, s_step_after_late, s_step_frames;
#define STEP_ROUNDS 10
static DWORD step_high(void)
{
    s_step_here = 1;
    for (;;) {
        CALL(233, xbox_NtWaitForSingleObject(s_step_event, FALSE, NULL));
        if (s_step_end) return 0;
        s_answers++;
        if (s_step_dozes) doze();       /* (it gets the CPU while awake too: that counts for nothing later) */
    }
}
/* A still higher thread that takes the CPU for a moment every few ms, also from one that hasn't got going yet: that
 * one is next all the same, not its waker */
static DWORD step_frames(void)
{
    LARGE_INTEGER t;
    t.QuadPart = -5 * 10000;
    while (!s_step_end) {
        CALL(99, xbox_KeDelayExecutionThread(0, FALSE, &t));
        s_step_frames++;
    }
    return 0;
}
/* One wake with the woken thread held for 40 ms. 1: the waker went on before it, 0: not, -1: the PC took its time */
static int step_held(void)
{
    const int was = s_answers;
    uint64_t since;
    int late;
    s_hold_wait = s_step_event;
    since = xbox_HostNowNs();
    CALL(225, xbox_NtSetEvent(s_step_event, NULL));
    late = xbox_HostNowNs() - since >= NO_TIME_NS ? -1 : s_answers == was;
    s_hold_wait = NULL;
    while (s_answers == was) doze();
    return late;
}
static DWORD step_low(void)
{
    int i;
    long before, slow;
    while (!s_step_here) doze();
    xbox_SchedTakenBack(&before, &slow);
    for (i = 0; i < STEP_ROUNDS; i++) {
        const int was = s_answers;
        s_hold_set = s_step_event;
        CALL(225, xbox_NtSetEvent(s_step_event, NULL));
        s_hold_set = NULL;
        while (s_answers == was) doze();
    }
    xbox_SchedTakenBack(&s_step_marks, &slow);
    s_step_marks -= before;
    /* A woken thread held for 40 ms after it has taken its event: well within the 100 ms it has */
    s_step_dozes = 1;
    for (i = 0; i < 50 && s_step_measured < 20 && !s_step_late; i++) {
        int late;
        doze();
        usleep(120000);
        late = step_held();
        if (late >= 0) { s_step_measured++; s_step_late += late; }
    }
    /* The CPU is taken back after a wrong mark (somebody else had the event). The next wake has its 100 ms again */
    for (i = 0; i < 30 && s_step_stolen < 3 && !s_step_after_late; i++) {
        const int was = s_answers;
        uint64_t since;
        int late;
        doze();
        usleep(120000);                     /* (it waits again) */
        s_steal = s_step_event;
        since = xbox_HostNowNs();
        CALL(225, xbox_NtSetEvent(s_step_event, NULL));
        s_steal = NULL;
        if (s_answers != was || xbox_HostNowNs() - since < NO_TIME_NS) continue;    /* (no wrong mark: it was faster) */
        late = step_held();
        if (late >= 0) { s_step_stolen++; s_step_after_late += late; }
    }
    return 0;
}

/* A thread resumed for the first time and slow to start: it comes for certain, so it keeps its turn */
static HANDLE s_new_thread;
static volatile int s_new_ran, s_new_late;
static DWORD new_thread(void) { s_new_ran = 1; return 0; }
static DWORD WINAPI slow_start(LPVOID p) { usleep(HOLD_MS * 1000); return guest_main(p); }
static DWORD starts_one(void)
{
    CALL(224, xbox_NtResumeThread(s_new_thread, NULL));
    s_new_late = !s_new_ran;
    return 0;
}
#endif

/* ---- a thread marked ready for an event that is gone again (another thread had it), while a higher one takes a
 * turn every few ms: the lowest one must still get to work. (Windows hands the event to the one that waits.) */
static HANDLE s_brief;
static volatile int s_brief_here, s_brief_set, s_brief_end;
static volatile long long s_work, s_work_then;
static DWORD frame(void)
{
    LARGE_INTEGER t;
    t.QuadPart = -16 * 10000;
    while (!s_brief_end) {
        CALL(99, xbox_KeDelayExecutionThread(0, FALSE, &t));
        if (!s_brief_set && s_brief_here && s_work > s_work_then) {     /* (the lowest ran: the other one waits) */
#ifndef _WIN32
            HOLD(spin_us(50));          /* so that it certainly doesn't see the event */
#endif
#ifdef ORDER_HOLDS_HOST_CALLS
            s_steal = s_brief;
#endif
            CALL(225, xbox_NtSetEvent(s_brief, NULL));
#ifdef ORDER_HOLDS_HOST_CALLS
            s_steal = NULL;
#endif
            s_brief_set = 1;
        }
    }
    CALL(225, xbox_NtSetEvent(s_brief, NULL));
    return 0;
}
static DWORD waits_for_it(void)
{
#ifndef _WIN32
    s_held_thread = pthread_self();
#endif
    s_work_then = s_work;
    s_brief_here = 1;
    while (!s_brief_end) CALL(233, xbox_NtWaitForSingleObject(s_brief, FALSE, NULL));
    return 0;
}
static DWORD works(void)
{
    while (!s_brief_end) { spin_us(1000); s_work++; }
    return 0;
}

/* ---- an event set and cleared at once releases the one that waits for it, as on the console, although it only
 * gets to look when the event is clear again; also one that waits for several objects */
static HANDLE s_flash, s_other;
static volatile int s_flash_here, s_flash_seen, s_flash_end, s_flash_lost, s_flash_multi;
static DWORD waits_for_a_flash(void)
{
    HANDLE both[2];
    both[0] = s_other;
    both[1] = s_flash;
    s_flash_here = 1;
    for (;;) {
        if (s_flash_multi) CALL(235, xbox_NtWaitForMultipleObjectsEx(2, both, 1, FALSE, NULL));
        else CALL(233, xbox_NtWaitForSingleObject(s_flash, FALSE, NULL));
        if (s_flash_end) return 0;
        s_flash_seen++;
    }
}
static DWORD flashes(void)
{
    int i, k;
    while (!s_flash_here) doze();
    for (i = 0; i < 20; i++) {
        const int was = s_flash_seen;
        doze();                         /* (the other one waits again) */
        doze();
        CALL(225, xbox_NtSetEvent(s_flash, NULL));
        CALL(186, xbox_NtClearEvent(s_flash));
        for (k = 0; k < 3000 && s_flash_seen == was; k++) doze();
        if (s_flash_seen == was) {      /* lost for good: no use in looking further */
            s_flash_lost++;
            break;
        }
    }
    s_flash_end = 1;
    CALL(225, xbox_NtSetEvent(s_flash, NULL));
    return 0;
}

/* ---- a thread at DISPATCH_LEVEL holds the gate that interrupts wait for. The CPU isn't taken from it, not even in the
 * kernel call that raises: a higher thread that loops until the next interrupt would wait for ever. Together with
 * pauses, wakes and waits that run out. */
extern RECOMP_TLS uint32_t g_fs_base;
static volatile LONG s_tibs, s_isr, s_raised, s_looped, s_mixed, s_ran_out, s_gate_end;
static HANDLE s_irq_event, s_mixed_event, s_never;

static void tib(void) { g_fs_base = 0x00300000u + 0x1000u * (uint32_t)InterlockedIncrement(&s_tibs); }
static void isr(void)
{
    InterlockedIncrement(&s_isr);
    xbox_NtSetEvent(s_irq_event, NULL);
}
static DWORD WINAPI interrupts(LPVOID line)
{
    tib();
    while (!s_gate_end) {
        int r;
        xbox_DeviceWorkBegin();
        r = xbox_IrqPost((int)(uintptr_t)line);
        if (r != XBOX_IRQ_POSTED) {
            isr();
            if (r == XBOX_IRQ_GATED) xbox_DispatchGateLeave();
        }
        xbox_DeviceWorkEnd();
        Sleep(1 + (int)(uintptr_t)line);
    }
    return 0;
}
static DWORD raises(void)
{
    tib();
    xbox_DpcMarkGuestThread();
    while (!s_gate_end) {
        KIRQL irql;
        CALL(160, irql = xbox_KfRaiseIrql(2));
        spin_us((int)(s_raised % 5) * 40);
        CALL(161, xbox_KfLowerIrql(irql));
        InterlockedIncrement(&s_raised);
        if (s_raised % 64 == 0) doze();
        BACK_EDGE();
    }
    return 0;
}
static DWORD loops_for_an_interrupt(void)
{
    tib();
    xbox_DpcMarkGuestThread();
    while (!s_gate_end) {
        LONG was;
        CALL(233, xbox_NtWaitForSingleObject(s_irq_event, FALSE, NULL));
        was = s_isr;
        while (s_isr == was && !s_gate_end) BACK_EDGE();
        InterlockedIncrement(&s_looped);
        doze();
        doze();
        CALL(186, xbox_NtClearEvent(s_irq_event));
    }
    return 0;
}
static DWORD raises_and_wakes(void)
{
    LARGE_INTEGER t;
    tib();
    xbox_DpcMarkGuestThread();
    while (!s_gate_end) {
        KIRQL irql;
        t.QuadPart = -(10000 + s_mixed % 3 * 7000);
        CALL(233, xbox_NtWaitForSingleObject(s_never, FALSE, &t));
        CALL(129, irql = xbox_KeRaiseIrqlToDpcLevel());
        CALL(225, xbox_NtSetEvent(s_mixed_event, NULL));
        CALL(161, xbox_KfLowerIrql(irql));
        InterlockedIncrement(&s_mixed);
    }
    return 0;
}
static DWORD runs_out(void)
{
    LARGE_INTEGER t;
    tib();
    xbox_DpcMarkGuestThread();
    t.QuadPart = -20000;
    while (!s_gate_end) {
        CALL(233, xbox_NtWaitForSingleObject(s_mixed_event, FALSE, &t));
        InterlockedIncrement(&s_ran_out);
    }
    return 0;
}
static int gate_moves(void)     /* each of them gets on, within half a minute */
{
    const LONG a = s_isr, b = s_raised, c = s_looped, d = s_mixed, e = s_ran_out;
    UNTIL(s_isr != a && s_raised != b && s_looped > c + 1 && s_mixed != d && s_ran_out != e);
    return s_isr != a && s_raised != b && s_looped > c + 1 && s_mixed != d && s_ran_out != e;
}
static int memory_up(void)      /* a program header without a section, made here: no game */
{
    static uint8_t xbe[0x1000];
    uint32_t v;
    memcpy(xbe, "XBEH", 4);
    v = 0x10000u; memcpy(xbe + 0x104, &v, 4);       /* base address */
    v = 0x1000u;  memcpy(xbe + 0x108, &v, 4);       /* size of the headers */
    v = 0x10400u; memcpy(xbe + 0x118, &v, 4);       /* certificate: zeroes */
    v = 0x10800u; memcpy(xbe + 0x120, &v, 4);       /* section headers: none */
    return xbox_MemoryLayoutInit(xbe, sizeof(xbe));
}

/* ---- equals take turns; two threads never run at once; a pause stops them all */
static volatile LONG s_inside, s_together;
static volatile long long s_turns[3];
static volatile LONG s_stop;

static void busy(int me)
{
    while (!s_stop) {
        if (InterlockedIncrement(&s_inside) != 1) InterlockedIncrement(&s_together);
        s_turns[me]++;
        InterlockedDecrement(&s_inside);
        BACK_EDGE();
    }
}
static DWORD busy0(void) { busy(0); return 0; }
static DWORD busy1(void) { busy(1); return 0; }
static DWORD busy2(void) { busy(2); return 0; }

/* ---- an asynchronous read is over at once here. On the console the disc needs its time, so the
 * wait for it really waits, and a lower thread that was resumed before gets its turn; the title may
 * never wait again, but poll for that thread's work. */
static HANDLE s_read_done, s_lower;
static volatile int s_lower_runs, s_enough, s_too_soon, s_starved, s_lower_here;

static DWORD lower_worker(void)
{
    s_lower_here = 1;
    for (;;) {
        CALL(231, xbox_NtSuspendThread((HANDLE)(LONG_PTR)-2, NULL));
        if (s_enough) return 0;
        s_lower_runs++;
    }
}

static DWORD reads_and_polls(void)
{
    int i, n;
    while (!s_lower_here) doze();
    for (i = 0; i < 20; i++) {
        int before = s_lower_runs;
        CALL(224, xbox_NtResumeThread(s_lower, NULL));
        CALL(233, xbox_NtWaitForSingleObject(s_read_done, FALSE, NULL));
        spin_us(300);
        if (s_lower_runs != before) s_too_soon++;     /* (nothing was read: that wait switches nobody) */
        for (n = 0; n < 50 && s_lower_runs == before; n++) {
            xbox_GuestIoStarted();                    /* NtReadFile on an asynchronous handle, as the thunk */
            {
                int held = xbox_GuestCpuRelease(XBOX_GUEST_CPU_KERNEL, 219);
                spin_us(20);
                if (held) xbox_GuestCpuAcquire();
            }
            if (s_lower_runs != before) s_too_soon++; /* (it is only queued: the reader goes on) */
            CALL(233, xbox_NtWaitForSingleObject(s_read_done, FALSE, NULL));
            spin_us(200);
        }
        if (s_lower_runs == before) s_starved++;
    }
    s_enough = 1;
    CALL(224, xbox_NtResumeThread(s_lower, NULL));
    return 0;
}

/* ---- a wait that runs out makes the pass a late device owes, on the waiting thread (patch 0040):
 * a pause holds that too, and doesn't wait in vain for the CPU such a thread has just got */
static volatile LONG s_passes, s_enough_waits;
static unsigned pass_mark(void) { return 0; }
static int slow_pass(unsigned mark)
{
    (void)mark;
    InterlockedIncrement(&s_passes);
    Sleep(1);
    InterlockedIncrement(&s_passes);
    return 0;
}

static DWORD waits_run_out(void)
{
    LARGE_INTEGER t;
    t.QuadPart = -10000;
    xbox_DpcMarkGuestThread();
    while (!s_enough_waits) CALL(233, xbox_NtWaitForSingleObject(s_never, FALSE, &t));
    return 0;
}

/* ---- a running thread learns at its next loop that a higher one is ready, also while interrupts and
 * DPCs run on other host threads, whose loops look at the same flag */
static volatile LONG s_wakes, s_beside, s_enough_wakes, s_loops_here;

static DWORD wakes_often(void)
{
    while (!s_enough_wakes) {
        doze();
        InterlockedIncrement(&s_wakes);
    }
    return 0;
}

static DWORD only_loops(void)
{
    s_loops_here = 1;
    while (!s_enough_wakes) BACK_EDGE();
    return 0;
}

static DWORD WINAPI runs_dpcs(LPVOID unused)
{
    (void)unused;
    while (!s_enough_wakes)
        if (s_beside) BACK_EDGE(); else Sleep(1);
    return 0;
}

static LONG wakes_in(int ms)
{
    LONG before = s_wakes;
    Sleep(ms);
    return s_wakes - before;
}

static void set_env(const char *name, const char *value)
{
#ifdef _WIN32
    _putenv_s(name, value);
#else
    setenv(name, value, 1);
#endif
}

int main(int argc, char **argv)
{
    HANDLE th[3], loads[64];
    int i, n_load;
    if (argc > 1) s_rounds = atoi(argv[1]) > 0 ? atoi(argv[1]) : s_rounds;
#ifdef _WIN32
    _putenv_s("RECOMP_GUEST_LOCK", "priority");
    {
        SYSTEM_INFO si;
        GetSystemInfo(&si);
        n_load = (int)si.dwNumberOfProcessors;
    }
#else
    setenv("RECOMP_GUEST_LOCK", "priority", 1);
    n_load = (int)sysconf(_SC_NPROCESSORS_ONLN);
#endif
    n_load = n_load * 3 / 2 > 64 ? 64 : n_load * 3 / 2;
    if (!xbox_GuestCpuOn()) {
        printf("RecompArch Xbox core: the guest CPU by priority isn't on\n");
        return 1;
    }
    for (i = 0; i < n_load; i++) loads[i] = CreateThread(NULL, 0, load, NULL, 0, NULL);
    printf("RecompArch Xbox core: thread order, %d rounds, %d busy threads beside it\n", s_rounds, n_load);

    s_worker = th[0] = guest(decompressor, -2);
    th[1] = guest(reader, 2);
    DuplicateHandle(GetCurrentProcess(), th[0], GetCurrentProcess(), &s_worker, 0, FALSE, DUPLICATE_SAME_ACCESS);
    finish(th, 2);
    printf("    (%d jobs taken early, %d lost)\n", s_early, s_lost);
    check(s_early == 0 && s_lost == 0, "a resumed lower thread runs when its waker waits, and then it does");

    s_event = CreateEventA(NULL, FALSE, FALSE, NULL);
    th[0] = guest(high, 1);
    th[1] = guest(low, -1);
    finish(th, 2);
    {
        long all, slow;
        xbox_SchedTakenBack(&all, &slow);
        printf("    (%d of %d late; %d more in which the PC gave the woken thread no time for 100 ms)\n", s_late, s_rounds, s_no_time);
        printf("    (the CPU taken back from a woken thread %ld times, %ld of them it was only slow)\n", all, slow);
    }
    check(s_late == 0 && s_no_time < s_rounds, "a woken higher thread runs before the waker goes on");
    check(s_no_answer == 0, "and no wake is lost");

#ifndef _WIN32
    {
        struct sigaction sa;
        int soon = 0, k;
        memset(&sa, 0, sizeof(sa));
        sa.sa_handler = hold;
        sigaction(SIGUSR1, &sa, NULL);
        s_slow_event = CreateEventA(NULL, FALSE, FALSE, NULL);
        th[1] = guest(slow_high, 1);
        th[0] = guest(wakes_a_slow_one, -1);
        xbox_NtResumeThread(th[1], NULL);
        finish(th, 1);
        printf("    (%d rounds in which the woken thread was held, %d late)\n", s_slow_rounds, s_slow_late);
        check(s_slow_rounds > 0 && !s_slow_late, "a woken thread keeps the CPU however slow the PC is");
        th[0] = guest(wakes_nobody, -1);
        finish(th, 1);
        check(s_wrong_seen && !s_stuck, "but not when another thread has taken its event");
        check(!s_next_late, "and that thread's next wake is handed over as ever");
        /* a pause needn't wait for a thread that hasn't begun with the CPU it was given */
        th[0] = guest(holds_it, -1);
        xbox_NtResumeThread(th[0], NULL);
        /* (three times: the pause can also come just before that thread is given the CPU) */
        for (k = 0; k < 20 && soon < 3; k++) {
            s_held_waiting = 0;
            s_hold_it = 1;
            UNTIL(s_held_waiting);
            s_slow_asked = 2000 + k;
            xbox_NtSetEvent(s_slow_event, NULL);
            if (xbox_GuestPause(1, 10000) >= 0 && s_held) soon++;
            xbox_GuestPause(0, 0);
            UNTIL(s_slow_answer == 2000 + k);
        }
        check(soon == 3 && s_slow_answer == 1999 + k, "a pause doesn't wait for one, and it goes on after it");
        s_hold_end = 1;
        finish(th, 1);
        s_slow_end = 1;
        xbox_NtSetEvent(s_slow_event, NULL);
        finish(&th[1], 1);
    }
#endif

#ifdef ORDER_HOLDS_HOST_CALLS
    {
        s_step_event = CreateEventA(NULL, FALSE, FALSE, NULL);
        th[1] = guest(step_high, 1);
        th[0] = guest(step_low, -1);
        xbox_NtResumeThread(th[1], NULL);
        th[2] = guest(step_frames, 2);
        xbox_NtResumeThread(th[2], NULL);
        finish(th, 1);
        printf("    (%d signals with the waker held after each: the CPU taken back %ld times; %d late of %d within the 100 ms)\n",
               STEP_ROUNDS, s_step_marks, s_step_late, s_step_measured);
        check(s_step_marks < STEP_ROUNDS / 2, "a waker held up after its signal marks nobody wrongly");
        check(s_step_measured > 0 && s_step_frames > 0 && !s_step_late, "a woken thread has its 100 ms to get going, and its turn after a higher one");
        printf("    (%d wakes right after a wrong mark, %d late)\n", s_step_stolen, s_step_after_late);
        check(s_step_stolen > 0 && !s_step_after_late, "and again after a mark that was wrong");
        s_step_end = 1;
        xbox_NtSetEvent(s_step_event, NULL);
        finish(&th[1], 2);
        s_new_thread = guest_from(slow_start, new_thread, 1);
        th[1] = s_new_thread;
        th[0] = guest(starts_one, -1);
        finish(th, 1);
        check(!s_new_late, "a thread that is slow to start keeps its turn");
        if (WaitForSingleObject(th[1], 60000) != WAIT_OBJECT_0) check(0, "and it ends");
        CloseHandle(th[1]);
    }
#endif
    {
        long long was;
        s_brief = CreateEventA(NULL, FALSE, FALSE, NULL);
        th[0] = guest(waits_for_it, 0);
        th[1] = guest(frame, 1);
        th[2] = guest(works, -2);
        for (i = 0; i < 3; i++) xbox_NtResumeThread(th[i], NULL);
        UNTIL(s_brief_set);
        was = s_work;
        UNTIL(s_work > was + 20);
        check(s_brief_set && s_work > was + 20, "a thread marked for an event that is gone keeps no lower one from working");
        s_brief_end = 1;
        for (i = 0; i < 3; i++) {
            if (WaitForSingleObject(th[i], 60000) != WAIT_OBJECT_0) check(0, "and all three end");
            CloseHandle(th[i]);
        }
    }

    s_other = CreateEventA(NULL, TRUE, FALSE, NULL);
    for (i = 0; i < 3; i++) {
        s_flash = CreateEventA(NULL, i != 1, FALSE, NULL);
        s_flash_here = s_flash_seen = s_flash_end = 0;
        s_flash_multi = i == 2;
        th[0] = guest(waits_for_a_flash, 0);
        th[1] = guest(flashes, 1);
        finish(th, 2);
        CloseHandle(s_flash);
    }
    check(!s_flash_lost, "an event set and cleared at once wakes the one that waits for it");

    th[0] = guest(busy0, 0);
    th[1] = guest(busy1, 0);
    th[2] = guest(busy2, -1);
    for (i = 0; i < 3; i++) xbox_NtResumeThread(th[i], NULL);
    Sleep(1500);
    UNTIL(s_turns[0] > 0 && s_turns[1] > 0);
    check(s_turns[0] > 0 && s_turns[1] > 0, "equal threads take turns");
    check(s_turns[2] == 0, "a lower one gets nothing while they run");
    {
        int k, bad = 0, held = 0;
        for (k = 0; k < 20; k++) {
            long long a, b;
            held = xbox_GuestPause(1, 10000);
            a = s_turns[0] + s_turns[1] + s_turns[2];
            Sleep(20);
            b = s_turns[0] + s_turns[1] + s_turns[2];
            if (held != 3 || a != b) bad++;
            xbox_GuestPause(0, 0);
            UNTIL(s_turns[0] + s_turns[1] + s_turns[2] != b);
            if (s_turns[0] + s_turns[1] + s_turns[2] == b) bad++;
        }
        printf("    (%d threads held)\n", held);
        check(!bad, "a pause stops all of them, and they go on after it");
    }
    s_stop = 1;
    for (i = 0; i < 3; i++) WaitForSingleObject(th[i], 60000);
    check(s_together == 0, "never two at once");

    s_read_done = CreateEventA(NULL, TRUE, TRUE, NULL);
    th[0] = guest(lower_worker, -1);
    th[1] = guest(reads_and_polls, 1);
    DuplicateHandle(GetCurrentProcess(), th[0], GetCurrentProcess(), &s_lower, 0, FALSE, DUPLICATE_SAME_ACCESS);
    finish(th, 2);
    printf("    (%d runs too soon, %d times none)\n", s_too_soon, s_starved);
    check(s_too_soon == 0, "a wait that is over at once, or a queued read, switches nobody");
    check(s_starved == 0, "the wait for a queued read gives a lower thread its turn");

    {
        HANDLE dpcs = CreateThread(NULL, 0, runs_dpcs, NULL, 0, NULL);
        LONG alone, beside;
        int told = 0, hidden = 0;
        th[0] = guest(only_loops, -1);
        th[1] = guest(wakes_often, 1);
        xbox_NtResumeThread(th[0], NULL);
        UNTIL(s_loops_here);
        /* A pause asks the looping thread for the CPU with that flag, and it stays up until somebody is
         * given the CPU. This thread is none of the title's, as the ones DPCs run on: its look at the
         * flag must leave it up. */
        for (i = 0; i < 20; i++) {
            if (xbox_GuestPause(1, 10000) < 0) continue;
            if (g_xbox_guest_cpu_preempt) {
                told++;
                BACK_EDGE();
                if (!g_xbox_guest_cpu_preempt) hidden++;
            }
            xbox_GuestPause(0, 0);
            Sleep(1);
        }
        xbox_NtResumeThread(th[1], NULL);
        UNTIL(s_wakes > 0);
        alone = wakes_in(700);
        s_beside = 1;
        beside = wakes_in(700);
        {
            LONG before = s_wakes;
            UNTIL(s_wakes != before);
            check(s_wakes != before, "a higher thread gets its turn from a looping one, also beside a DPC");
        }
        s_enough_wakes = 1;
        finish(th, 2);
        WaitForSingleObject(dpcs, INFINITE);
        CloseHandle(dpcs);
        printf("    (%ld turns alone, %ld beside a DPC; the flag looked at %d times, %d times gone)\n", (long)alone, (long)beside, told, hidden);
        check(told > 0 && !hidden, "a DPC's loops don't hide a ready higher thread from the running one");
    }

    set_env("RECOMP_DISPATCH_GATE", "1");
    xbox_IrqReloadConfig();
    xbox_SetDeviceCatchUp(XBOX_IRQ_OHCI, pass_mark, slow_pass);
    s_never = CreateEventA(NULL, TRUE, FALSE, NULL);
    for (i = 0; i < 3; i++) th[i] = guest(waits_run_out, i - 1);
    for (i = 0; i < 3; i++) xbox_NtResumeThread(th[i], NULL);
    UNTIL(s_passes > 0);
    {
        int k, refused = 0, moved = 0;
        LONG before = s_passes;
        check(before > 0, "a wait that runs out asks the late device");
        for (k = 0; k < 100; k++) {
            LONG a;
            if (xbox_GuestPause(1, 10000) < 0) { refused++; continue; }
            a = s_passes;
            Sleep(5);
            if (s_passes != a || (a & 1)) moved++;
            xbox_GuestPause(0, 0);
            Sleep(k % 5);   /* (0: the next pause begins before a thread held by this one has woken up) */
        }
        printf("    (%d pauses refused, %d with a pass inside, of 100)\n", refused, moved);
        check(!refused && !moved, "a pause holds the passes that timed waits make, and is never refused for one");
        before = s_passes;
        UNTIL(s_passes != before);
        check(s_passes != before, "and they go on after it");
    }
    s_enough_waits = 1;
    finish(th, 3);
    xbox_SetDeviceCatchUp(XBOX_IRQ_OHCI, pass_mark, NULL);

    if (!memory_up()) check(0, "memory for the console");
    else {
        static const char *const what = "nobody stands still when interrupts, raised threads, wakes and pauses come together";
        HANDLE g[5], d[3];
        int k, refused = 0, moves = 1;
        s_irq_event = CreateEventA(NULL, FALSE, FALSE, NULL);
        s_mixed_event = CreateEventA(NULL, FALSE, FALSE, NULL);
        for (i = 0; i < 3; i++) xbox_IrqSetHandler(i, isr);
        g[0] = guest(raises, -2);
        g[1] = guest(raises, -2);
        g[2] = guest(raises_and_wakes, 0);
        g[3] = guest(runs_out, 1);
        g[4] = guest(loops_for_an_interrupt, 2);
        for (i = 0; i < 5; i++) xbox_NtResumeThread(g[i], NULL);
        for (i = 0; i < 3; i++) d[i] = CreateThread(NULL, 0, interrupts, (LPVOID)(uintptr_t)i, 0, NULL);
        for (k = 0; k < 150 && moves; k++) {
            moves = gate_moves();
            if (moves && k % 3 == 0) {
                if (xbox_GuestPause(1, 10000) < 0) refused++;
                else xbox_GuestPause(0, 0);
            }
        }
        printf("    (%ld interrupts, %ld raises, %ld loops for one, %ld wakes, %ld waits; %d pauses refused)\n",
               (long)s_isr, (long)s_raised, (long)s_looped, (long)s_mixed, (long)s_ran_out, refused);
        check(moves && !refused, what);
        if (!moves) {                   /* (they can't be ended either) */
            printf("RecompArch Xbox core: thread order FAILED\n");
            fflush(stdout);
            _exit(1);
        }
        s_gate_end = 1;
        for (i = 0; i < 3; i++) WaitForSingleObject(d[i], INFINITE);
        xbox_NtSetEvent(s_irq_event, NULL);
        for (i = 0; i < 5; i++) {
            if (WaitForSingleObject(g[i], 60000) != WAIT_OBJECT_0) check(0, "and all of them end");
            CloseHandle(g[i]);
        }
    }

    s_stop_load = 1;
    for (i = 0; i < n_load; i++) WaitForSingleObject(loads[i], INFINITE);
    printf("RecompArch Xbox core: thread order %s\n", s_failed ? "FAILED" : "OK");
    return s_failed;
}
