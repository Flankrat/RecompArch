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
#include "kernel/guest_sched.h"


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

/* A thread that has ended for the title, but not yet for the host. Whoever waits for its end is marked ready when the
 * title's part is over, and doesn't come: the one mark that can be wrong on every system */
static volatile int s_ender_parted, s_ender_go;
static DWORD ends_now(void) { return 0; }
static DWORD WINAPI ends_late(LPVOID p)
{
    guest_main(p);
    s_ender_parted = 1;
    while (!s_ender_go) Sleep(1);
    return 0;
}
static HANDLE ender(LONG priority)
{
    s_ender_parted = s_ender_go = 0;
    return guest_from(ends_late, ends_now, priority);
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
 * keep the CPU all the same. */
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
static HANDLE s_hold_set;               /* for this event only */
static volatile DWORD s_hold_after, s_hold_before;  /* and for this thread's waits */
static volatile int s_answers;
BOOL __real_SetEvent(HANDLE h);
DWORD __real_Win32CompatWaitEnd(Win32CompatWait *w);
BOOL __wrap_SetEvent(HANDLE h)
{
    const int was = s_answers;
    const BOOL ok = __real_SetEvent(h);
    if (h && h == s_hold_set) {         /* a waker stands still between the signal and all that follows */
        int i;
        for (i = 0; i < 20 && s_answers == was; i++) usleep(10000);
        usleep(20000);
    }
    return ok;
}
/* The first half of a wait: counted for one thread when it has to wait, and one is held just before it. Whoever has the
 * CPU by then signals for nobody: the CPU may only be given up after this half */
static volatile DWORD s_count_waits;
static volatile int s_waits_begun;
int __real_Win32CompatWaitBegin(Win32CompatWait *w, DWORD n, const HANDLE *h, BOOL all, DWORD ms, BOOL alertable);
int __wrap_Win32CompatWaitBegin(Win32CompatWait *w, DWORD n, const HANDLE *h, BOOL all, DWORD ms, BOOL alertable)
{
    int over;
    if (GetCurrentThreadId() == s_hold_before) usleep(3000);
    over = __real_Win32CompatWaitBegin(w, n, h, all, ms, alertable);
    if (!over && GetCurrentThreadId() == s_count_waits) s_waits_begun++;
    return over;
}
/* The second half of a wait: the thread has given the CPU up, but doesn't sleep yet */
DWORD __wrap_Win32CompatWaitEnd(Win32CompatWait *w)
{
    DWORD r;
    const DWORD me = GetCurrentThreadId();
    if (me == s_hold_before) usleep(3000);
    r = __real_Win32CompatWaitEnd(w);
    if (me == s_hold_after && r == WAIT_OBJECT_0) usleep(40000);    /* a woken thread knows that it is, no more */
    return r;
}

/* The waker is held between signal and mark: long enough for the woken thread to answer and to wait again. A mark
 * that comes then would be for a wait nobody has ended, and cost the CPU 100 ms each time */
static HANDLE s_step_event;
static HANDLE volatile s_step_ender;    /* waited for beside the event when there is one */
static DWORD s_step_tid;
static long s_step_marks;               /* the CPU taken back in the rounds with the waker held */
static volatile int s_step_here, s_step_dozes, s_step_end, s_step_late, s_step_measured, s_step_stolen, s_step_after_late, s_step_frames;
#define STEP_ROUNDS 10
static DWORD step_high(void)
{
    s_step_tid = GetCurrentThreadId();
    s_step_here = 1;
    for (;;) {
        HANDLE both[2];
        both[0] = s_step_event;
        both[1] = s_step_ender;
        if (both[1]) CALL(235, xbox_NtWaitForMultipleObjectsEx(2, both, 1, FALSE, NULL));
        else CALL(233, xbox_NtWaitForSingleObject(s_step_event, FALSE, NULL));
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
    s_hold_after = s_step_tid;
    since = xbox_HostNowNs();
    CALL(225, xbox_NtSetEvent(s_step_event, NULL));
    late = xbox_HostNowNs() - since >= NO_TIME_NS ? -1 : s_answers == was;
    s_hold_after = 0;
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
    /* The CPU is taken back after a wrong mark (the thread it also waits for has ended for the title only). The next
     * wake has its 100 ms again */
    s_step_dozes = 0;
    for (i = 0; i < 30 && s_step_stolen < 3 && !s_step_after_late; i++) {
        const HANDLE e = ender(-1);
        int late, k, was = s_answers;
        long all;
        s_step_ender = e;
        CALL(225, xbox_NtSetEvent(s_step_event, NULL));
        while (s_answers == was) doze();
        doze();                             /* (it waits for both) */
        xbox_SchedTakenBack(&before, &slow);
        CALL(224, xbox_NtResumeThread(e, NULL));
        for (k = 0, all = before; k < 10000 && all == before; k++) { doze(); xbox_SchedTakenBack(&all, &slow); }
        s_step_ender = NULL;
        late = step_held();
        if (all != before && late >= 0) { s_step_stolen++; s_step_after_late += late; }
        s_ender_go = 1;
        WaitForSingleObject(e, INFINITE);
        CloseHandle(e);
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

/* ---- a thread marked ready that doesn't come (it waits for the end of one that has ended for the title, and not yet for
 * the host), while a higher one takes a turn every few ms: the lowest one must still get to work. */
static HANDLE s_brief, s_brief_ender;
static volatile int s_brief_here, s_brief_set, s_brief_end;
static volatile long long s_work, s_work_then;
static DWORD frame(void)
{
    LARGE_INTEGER t;
    t.QuadPart = -16 * 10000;
    while (!s_brief_end) {
        CALL(99, xbox_KeDelayExecutionThread(0, FALSE, &t));
        if (!s_brief_set && s_brief_here && s_work > s_work_then) {     /* (the lowest ran: the other one waits) */
            CALL(224, xbox_NtResumeThread(s_brief_ender, NULL));
            s_brief_set = 1;
        }
    }
    CALL(225, xbox_NtSetEvent(s_brief, NULL));
    return 0;
}
static DWORD waits_for_it(void)
{
    HANDLE both[2];
    both[0] = s_brief;
    both[1] = s_brief_ender;
    s_work_then = s_work;
    s_brief_here = 1;
    CALL(235, xbox_NtWaitForMultipleObjectsEx(2, both, 1, FALSE, NULL));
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

#ifdef ORDER_HOLDS_HOST_CALLS
/* ---- the same without a moment between: a higher thread waits, and the lower one, which gets the CPU by that, signals
 * for an instant only (NtPulseEvent is one kernel call) or takes back at once what it gave. On the console the wait is
 * complete before the lower thread runs. Every kind of object, each way to wait for it. (Not on Windows: there the
 * host's wait can't begin before the CPU is given up, and the title's threads don't run this way.) */
enum { A_PULSE, A_PULSE_AUTO, A_SET_CLEAR, A_SET_TAKE, A_SEMAPHORE, A_MUTANT, A_KINDS };
enum { BY_ONE, BY_ONE_ALERTABLE, BY_ONE_IN_TIME, BY_ANY, BY_ANY_ALERTABLE, BY_ANY_IN_TIME, BY_ALL, BY_WAYS };
static const char *const s_at_once_kind[A_KINDS] = { "a pulse", "a pulse, auto-reset", "set and clear",
    "set and taken back, auto-reset", "a semaphore, taken back", "a mutant, taken back" };
static HANDLE s_once, s_not_set, s_always_set;
static int s_once_kind, s_once_way, s_once_rounds;
static volatile int s_once_here, s_once_owned;   /* for the mutant: the waker has it (again), the other one not yet */
static volatile uint64_t s_once_at;             /* when the higher thread last came to its wait */
static volatile int s_once_seen, s_once_end, s_once_lost, s_once_wrong, s_once_twice;
static DWORD waits_at_once(void)
{
    for (;;) {
        LARGE_INTEGER t;
        HANDLE both[2];
        const int way = s_once_way, any = way >= BY_ANY && way < BY_ALL;
        const BOOLEAN alertable = way == BY_ONE_ALERTABLE || way == BY_ANY_ALERTABLE;
        const PLARGE_INTEGER limit = way == BY_ONE_IN_TIME || way == BY_ANY_IN_TIME ? &t : NULL;
        NTSTATUS r;
        t.QuadPart = -600ll * 10000000;
        s_once_at = xbox_HostNowNs();
        s_once_here++;
        both[0] = any ? s_not_set : s_always_set;
        both[1] = s_once;
        if (way < BY_ANY) CALL(233, r = xbox_NtWaitForSingleObject(s_once, alertable, limit));
        else CALL(235, r = xbox_NtWaitForMultipleObjectsEx(2, both, any, alertable, limit));
        if (r != (any ? 1 : 0)) s_once_wrong++;
        if (s_once_kind == A_MUTANT) {
            s_once_owned = 0;
            CALL(221, xbox_NtReleaseMutant(s_once, NULL));
        }
        if (s_once_end) return 0;
        s_once_seen++;
        while (s_once_kind == A_MUTANT && !s_once_owned) doze();
    }
}
/* One kernel call for all of it: no switch comes between, as at DISPATCH_LEVEL */
static void at_once(void)
{
    switch (s_once_kind) {
    case A_PULSE: case A_PULSE_AUTO: {
        const int begun = xbox_SchedSignalBegin();
        PulseEvent(s_once);
        xbox_SchedSignalled(s_once, 1);
        xbox_SchedSignalEnd(begun);
        break;
    }
    case A_SET_CLEAR:
        xbox_NtSetEvent(s_once, NULL);
        xbox_NtClearEvent(s_once);
        break;
    case A_SET_TAKE:
        xbox_NtSetEvent(s_once, NULL);
        if (WaitForSingleObject(s_once, 0) != WAIT_TIMEOUT) s_once_wrong++;     /* (it was the waiter's) */
        break;
    case A_SEMAPHORE:
        xbox_NtReleaseSemaphore(s_once, 1, NULL);
        if (WaitForSingleObject(s_once, 0) != WAIT_TIMEOUT) s_once_wrong++;
        break;
    default:
        xbox_NtReleaseMutant(s_once, NULL);
        /* (the higher one runs beside the rest of this call: it may have had the mutant and given it back by now) */
        if (WaitForSingleObject(s_once, 0) != WAIT_TIMEOUT) { if (s_once_owned) s_once_wrong++; ReleaseMutex(s_once); }
        break;
    }
}
static DWORD signals_at_once(void)
{
    int i, k;
    if (s_once_kind == A_MUTANT) CALL(233, xbox_NtWaitForSingleObject(s_once, FALSE, NULL));
    s_once_owned = 1;
    CALL(224, xbox_NtResumeThread(s_worker, NULL));     /* (from here on it waits whenever this one runs) */
    for (i = 0; i < s_once_rounds && !s_once_lost; i++) {
        const int was = s_once_seen;
        /* (A kernel call that keeps the CPU for 200 ms loses it. When the PC gave the higher thread no time for so long
         * on its way into the wait, it isn't waiting yet, by that rule and not by a fault: such a round waits for it.) */
        if (xbox_HostNowNs() - s_once_at > 150000000ull) while (s_waits_begun <= i) doze();
        CALL(205, at_once());
        for (k = 0; k < 2000 && s_once_seen == was; k++) doze();
        if (s_once_seen == was) s_once_lost++;          /* (for good: no use in looking further) */
        /* (Set and clear in one call: the higher one runs beside the rest of it, and may come round again before the
         * event is clear. Then it is still set, and answering twice is right.) */
        if (s_once_seen > was + 1 && s_once_kind != A_SET_CLEAR) s_once_twice++;
        if (s_once_kind == A_MUTANT && !s_once_lost) {
            const int here = s_once_here;
            CALL(233, xbox_NtWaitForSingleObject(s_once, FALSE, NULL));
            s_once_owned = 1;
            while (s_once_here == here) BACK_EDGE();
        }
    }
    s_once_end = 1;
    CALL(225, {
        if (s_once_kind == A_SEMAPHORE) xbox_NtReleaseSemaphore(s_once, 1, NULL);
        else if (s_once_kind == A_MUTANT) xbox_NtReleaseMutant(s_once, NULL);
        else xbox_NtSetEvent(s_once, NULL);
    });
    return 0;
}

/* ---- two wait for one event, one of them for several objects: each gets its own wake, and one only. A higher one signals */
static HANDLE s_shared;
static int s_shared_auto;
static volatile int s_by_several, s_by_one, s_shared_end, s_shared_lost, s_shared_twice;
static DWORD waits_for_several(void)
{
    HANDLE both[2];
    both[0] = s_not_set;
    both[1] = s_shared;
    for (;;) {
        CALL(235, xbox_NtWaitForMultipleObjectsEx(2, both, 1, FALSE, NULL));
        if (s_shared_end) return 0;
        s_by_several++;
    }
}
static DWORD waits_for_one(void)
{
    for (;;) {
        CALL(233, xbox_NtWaitForSingleObject(s_shared, FALSE, NULL));
        if (s_shared_end) return 0;
        s_by_one++;
    }
}
static DWORD wakes_both(void)
{
    int i, k;
    for (i = 0; i < 20; i++) doze();
    for (i = 0; i < s_rounds && !s_shared_lost; i++) {
        const int a = s_by_several, b = s_by_one;
        if (s_shared_auto) {            /* (two signals, two wakes, though the first isn't seen before the second) */
            CALL(225, xbox_NtSetEvent(s_shared, NULL));
            CALL(225, xbox_NtSetEvent(s_shared, NULL));
        } else {
            CALL(225, xbox_NtSetEvent(s_shared, NULL));
            CALL(186, xbox_NtClearEvent(s_shared));
        }
        for (k = 0; k < 2000 && (s_by_several == a || s_by_one == b); k++) doze();
        if (s_by_several == a || s_by_one == b) s_shared_lost++;
        if (s_by_several > a + 1 || s_by_one > b + 1) s_shared_twice++;
        doze();
    }
    s_shared_end = 1;
    CALL(225, xbox_NtSetEvent(s_shared, NULL));
    CALL(225, xbox_NtSetEvent(s_shared, NULL));
    return 0;
}

/* ---- one signal wakes two higher threads: both run before the waker goes on, also when the PC is late with the second */
static HANDLE s_pair;
static volatile int s_pair_runs, s_pair_end, s_pair_late, s_pair_measured;
static volatile DWORD s_pair_second;
static DWORD one_of_two(void)
{
    for (;;) {
        CALL(233, xbox_NtWaitForSingleObject(s_pair, FALSE, NULL));
        if (s_pair_end) return 0;
        s_pair_runs++;
    }
}
static DWORD second_of_two(void) { s_pair_second = GetCurrentThreadId(); return one_of_two(); }
static DWORD wakes_two(void)
{
    int i;
    for (i = 0; i < 5; i++) doze();
    for (i = 0; i < 50 && s_pair_measured < 10 && !s_pair_late; i++) {
        const int was = s_pair_runs;
        uint64_t since;
        doze();                         /* (both wait) */
        s_hold_after = s_pair_second;
        since = xbox_HostNowNs();
        CALL(222, xbox_NtReleaseSemaphore(s_pair, 2, NULL));
        if (xbox_HostNowNs() - since < NO_TIME_NS) { s_pair_measured++; s_pair_late += s_pair_runs != was + 2; }
        s_hold_after = 0;
        while (s_pair_runs < was + 2) doze();
    }
    s_pair_end = 1;
    CALL(222, xbox_NtReleaseSemaphore(s_pair, 2, NULL));
    return 0;
}

/* ---- a thread that another one holds (NtSuspendThread) stands still, keeps a wake that comes meanwhile, and goes on when
 * it is let go */
static HANDLE s_held_one, s_held_event;
static volatile long long s_held_work;
static volatile int s_held_wakes, s_held_end, s_held_moved, s_held_stuck, s_held_early, s_held_lost;
static DWORD is_held(void)
{
    while (!s_held_end) { spin_us(20); s_held_work++; }
    s_held_end = 2;
    while (s_held_end != 3) {
        CALL(233, xbox_NtWaitForSingleObject(s_held_event, FALSE, NULL));
        s_held_wakes++;
    }
    return 0;
}
static DWORD holds(void)
{
    int i, k;
    for (i = 0; i < 20 && !s_held_stuck; i++) {
        long long was;
        ULONG count = 9;
        CALL(231, xbox_NtSuspendThread(s_held_one, &count));
        was = s_held_work;
        for (k = 0; k < 5; k++) doze();
        if (s_held_work != was || count != 0) s_held_moved++;
        CALL(224, xbox_NtResumeThread(s_held_one, &count));
        if (count != 1) s_held_moved++;
        for (k = 0; k < 10000 && s_held_work == was; k++) doze();
        if (s_held_work == was) s_held_stuck++;
    }
    s_held_end = 1;
    for (k = 0; k < 10000 && s_held_end != 2; k++) doze();
    for (i = 0; i < 20 && !s_held_lost && !s_held_stuck; i++) {
        const int was = s_held_wakes;
        for (k = 0; k < 3; k++) doze();                 /* (it waits) */
        CALL(231, xbox_NtSuspendThread(s_held_one, NULL));
        CALL(225, xbox_NtSetEvent(s_held_event, NULL));
        CALL(186, xbox_NtClearEvent(s_held_event));
        for (k = 0; k < 3; k++) doze();
        if (s_held_wakes != was) s_held_early++;
        CALL(224, xbox_NtResumeThread(s_held_one, NULL));
        for (k = 0; k < 10000 && s_held_wakes == was; k++) doze();
        if (s_held_wakes == was) s_held_lost++;
    }
    s_held_end = 3;
    CALL(225, xbox_NtSetEvent(s_held_event, NULL));
    return 0;
}

/* ---- a thread that sleeps isn't waiting for anything any more: what satisfied its last wait doesn't wake it again when
 * a lower one signals something else */
static HANDLE s_done_with, s_unrelated;
static volatile int s_naps, s_nap_over, s_nap_rounds, s_nap_kept, s_nap_end;
static DWORD naps_after_a_wait(void)
{
    LARGE_INTEGER t;
    t.QuadPart = -300 * 10000;
    for (;;) {
        CALL(233, xbox_NtWaitForSingleObject(s_done_with, FALSE, NULL));
        if (s_nap_end) return 0;
        s_naps++;
        CALL(99, xbox_KeDelayExecutionThread(0, FALSE, &t));
        s_nap_over++;
    }
}
static DWORD signals_something_else(void)
{
    int i;
    for (i = 0; i < 20 && s_nap_rounds < 3; i++) {
        const int over = s_nap_over;
        const uint64_t since = xbox_HostNowNs();
        CALL(225, xbox_NtSetEvent(s_done_with, NULL));      /* (it wakes, and naps for 300 ms) */
        CALL(225, xbox_NtSetEvent(s_unrelated, NULL));
        if (s_nap_over != over) s_nap_kept++;               /* the CPU came back only when the nap was over */
        if (xbox_HostNowNs() - since < 200000000ull) s_nap_rounds++;    /* (or the PC was that slow) */
        while (s_nap_over == over) doze();
        if (s_nap_kept == i + 1 && i >= 4) break;           /* (every time: no use in going on) */
    }
    s_nap_end = 1;
    CALL(225, xbox_NtSetEvent(s_done_with, NULL));
    return 0;
}

/* ---- an interrupt routine, on a host thread beside the title's, holds the running thread: that one stops at its next
 * loop or kernel call, not at its next wait, and goes on when it is let go; a lower one runs meanwhile */
static HANDLE s_runner;
static volatile long long s_run_loops, s_run_below;
static volatile int s_run_calls, s_run_end;
static DWORD runs_on(void)
{
    LARGE_INTEGER now;
    while (!s_run_end) {
        if (s_run_calls) CALL(128, QueryPerformanceCounter(&now)); else BACK_EDGE();
        s_run_loops++;
    }
    return 0;
}
static DWORD runs_below(void)
{
    while (!s_run_end) { BACK_EDGE(); s_run_below++; }
    return 0;
}
/* Rounds in which it ran on although it was held (the caller is no guest thread) */
static int held_from_outside(int rounds, int below)
{
    int i, k, ran_on = 0;
    for (i = 0; i < rounds && !ran_on; i++) {
        long long at, was;
        ULONG count = 9;
        s_run_calls = i & 1;
        xbox_DeviceWorkBegin();
        xbox_NtSuspendThread(s_runner, &count);
        xbox_DeviceWorkEnd();
        /* It stands still once two looks 50 ms apart find the same. On a full PC the first ones may just find it without time,
         * so it has to stay so; and it is given ten seconds to stop */
        for (k = 0, at = -1; k < 200 && s_run_loops != at; k++) { at = s_run_loops; Sleep(50); }
        was = s_run_below;
        Sleep(100);
        if (s_run_loops != at || count != 0) ran_on++;
        if (below) UNTIL(s_run_below != was);
        if (below && s_run_below == was) ran_on++;
        xbox_DeviceWorkBegin();
        xbox_NtResumeThread(s_runner, NULL);
        xbox_DeviceWorkEnd();
        UNTIL(s_run_loops != at);
        if (s_run_loops == at) ran_on++;
    }
    return ran_on;
}

/* ---- a thread whose time has run out has the CPU from then on, not only when it is back in the title's code: the pass for
 * a late device, which it makes first, isn't run beside a lower thread */
static volatile long long s_lower_loops;
static volatile int s_over_end, s_over_passes, s_over_beside;
static int long_pass(unsigned mark)
{
    long long was = s_lower_loops;
    (void)mark;
    Sleep(50);
    if (s_lower_loops > was + 2) s_over_beside++;       /* (it may be past its last look when this one begins) */
    s_over_passes++;
    return 0;
}
static DWORD loops_below(void)
{
    while (!s_over_end) { BACK_EDGE(); s_lower_loops++; }
    return 0;
}
static DWORD times_out(void)
{
    LARGE_INTEGER t;
    t.QuadPart = -20000;
    xbox_DpcMarkGuestThread();
    while (s_over_passes < 20) {
        CALL(233, xbox_NtWaitForSingleObject(s_not_set, FALSE, &t));
        doze();
    }
    s_over_end = 1;
    return 0;
}
#endif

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
        printf("    (%d wakes after a mark that came too early, %d late)\n", s_step_stolen, s_step_after_late);
        check(s_step_stolen > 0 && !s_step_after_late, "and again after a mark that came too early");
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
        s_brief_ender = ender(1);
        th[0] = guest(waits_for_it, 0);
        th[1] = guest(frame, 1);
        th[2] = guest(works, -2);
        for (i = 0; i < 3; i++) xbox_NtResumeThread(th[i], NULL);
        UNTIL(s_brief_set && s_ender_parted);
        was = s_work;
        UNTIL(s_work > was + 20);
        check(s_brief_set && s_work > was + 20, "a thread marked too early keeps no lower one from working");
        s_brief_end = 1;
        for (i = 0; i < 3; i++) {
            if (WaitForSingleObject(th[i], 60000) != WAIT_OBJECT_0) check(0, "and all three end");
            CloseHandle(th[i]);
        }
        s_ender_go = 1;
        WaitForSingleObject(s_brief_ender, 60000);
        CloseHandle(s_brief_ender);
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

#ifdef ORDER_HOLDS_HOST_CALLS
    s_not_set = CreateEventA(NULL, TRUE, FALSE, NULL);
    s_always_set = CreateEventA(NULL, TRUE, TRUE, NULL);
    {
        int k, w, held, lost = 0, twice = 0, wrong = 0;
        for (k = 0; k < A_KINDS; k++)
            for (w = 0; w < BY_WAYS; w++)
                for (held = 0; held < 2; held++) {      /* 1: the waiter is held before each half of its wait */
                    s_once = k == A_SEMAPHORE ? CreateSemaphoreA(NULL, 0, 4, NULL) : k == A_MUTANT ? CreateMutexA(NULL, FALSE, NULL)
                           : CreateEventA(NULL, k == A_PULSE || k == A_SET_CLEAR, FALSE, NULL);
                    s_once_kind = k;
                    s_once_way = w;
                    s_once_rounds = held ? 10 : s_rounds;
                    s_once_seen = s_once_end = s_once_lost = s_once_wrong = s_once_twice = 0;
                    th[0] = guest(waits_at_once, 1);
                    th[1] = guest(signals_at_once, 0);
                    s_worker = th[0];
                    s_waits_begun = 0;
                    s_count_waits = GetThreadId(th[0]);
                    s_hold_before = held ? GetThreadId(th[0]) : 0;
                    xbox_NtResumeThread(th[1], NULL);
                    for (i = 1; i >= 0; i--) {
                        if (WaitForSingleObject(th[i], 300000) != WAIT_OBJECT_0) { check(0, "every thread comes to its end (one hung)"); fflush(stdout); _exit(1); }
                        CloseHandle(th[i]);
                    }
                    s_hold_before = 0;
                    if (s_once_lost || s_once_wrong || s_once_twice)
                        printf("    (%s, way %d%s: %d lost, %d answered twice, %d wrong)\n", s_at_once_kind[k], w, held ? ", held" : "", s_once_lost, s_once_twice, s_once_wrong);
                    lost += s_once_lost;
                    twice += s_once_twice;
                    wrong += s_once_wrong;
                    CloseHandle(s_once);
                }
        check(!lost, "a signal of an instant, right after a thread began to wait, is that thread's");
        check(!twice && !wrong, "once, and for the object it was");
    }
    for (i = 0; i < 2; i++) {
        s_shared_auto = i;
        s_shared = CreateEventA(NULL, !i, FALSE, NULL);
        s_shared_end = 0;
        th[0] = guest(waits_for_several, 0);
        th[1] = guest(waits_for_one, 0);
        th[2] = guest(wakes_both, 1);
        finish(th, 3);
        CloseHandle(s_shared);
    }
    printf("    (%d wakes for the one with several objects, %d for the other; %d lost, %d twice)\n", s_by_several, s_by_one, s_shared_lost, s_shared_twice);
    check(!s_shared_lost && !s_shared_twice, "of two that wait for one event each gets its own wake");

    s_pair = CreateSemaphoreA(NULL, 0, 4, NULL);
    th[0] = guest(one_of_two, 2);
    th[1] = guest(second_of_two, 1);
    th[2] = guest(wakes_two, 0);
    finish(th, 3);
    printf("    (%d signals for two, %d times the waker went on too early)\n", s_pair_measured, s_pair_late);
    check(s_pair_measured > 0 && !s_pair_late, "all that a signal wakes run before the waker goes on");

    s_done_with = CreateEventA(NULL, FALSE, FALSE, NULL);
    s_unrelated = CreateEventA(NULL, FALSE, FALSE, NULL);
    th[0] = guest(naps_after_a_wait, 1);
    th[1] = guest(signals_something_else, -1);
    finish(th, 2);
    printf("    (%d signals beside a sleeping thread, %d that gave it the CPU)\n", s_nap_rounds, s_nap_kept);
    check(s_nap_rounds > 0, "a signal doesn't wake a thread that sleeps, for its last wait's sake");

    for (i = 0; i < 2; i++) {           /* 0: the only one there is, 1: with a lower one beside it */
        int bad;
        s_run_end = 0;
        th[0] = guest(runs_on, 0);
        th[1] = guest(runs_below, -1);
        DuplicateHandle(GetCurrentProcess(), th[0], GetCurrentProcess(), &s_runner, 0, FALSE, DUPLICATE_SAME_ACCESS);
        xbox_NtResumeThread(th[0], NULL);
        if (i) xbox_NtResumeThread(th[1], NULL);
        { const long long at = s_run_loops; UNTIL(s_run_loops != at); }
        bad = held_from_outside(10, i);
        s_run_end = 1;
        finish(th, 2);
        check(!bad, i ? "and a lower one runs meanwhile" : "a running thread that an interrupt routine holds stops at its next loop or call");
    }

    s_held_event = CreateEventA(NULL, TRUE, FALSE, NULL);
    th[0] = guest(is_held, -1);
    th[1] = guest(holds, 1);
    DuplicateHandle(GetCurrentProcess(), th[0], GetCurrentProcess(), &s_held_one, 0, FALSE, DUPLICATE_SAME_ACCESS);
    finish(th, 2);
    printf("    (%d times on the move while held, %d never let go; %d woken while held, %d wakes lost)\n", s_held_moved, s_held_stuck, s_held_early, s_held_lost);
    check(!s_held_moved && !s_held_stuck, "a thread that another one holds stands still until it is let go");
    check(!s_held_early && !s_held_lost, "and keeps the wake that came meanwhile");
#endif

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

#ifdef ORDER_HOLDS_HOST_CALLS
    xbox_SetDeviceCatchUp(XBOX_IRQ_OHCI, pass_mark, long_pass);
    th[0] = guest(loops_below, -1);
    th[1] = guest(times_out, 1);
    finish(th, 2);
    printf("    (%d passes, %d beside a lower thread)\n", s_over_passes, s_over_beside);
    check(!s_over_beside, "a thread whose time ran out has the CPU before it asks the late device");
    xbox_SetDeviceCatchUp(XBOX_IRQ_OHCI, pass_mark, NULL);
#endif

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
