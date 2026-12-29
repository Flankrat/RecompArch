// SPDX-License-Identifier: MIT (cores/xbox/LICENSE)
// recomparch_xbox_wait_check: the waits of the toolkit's POSIX layer (patch 0042, win32_compat.c "Waiting") against
// what Microsoft's documentation of these calls promises. No game needed, not built for Windows.
//   recomparch_xbox_wait_check [steps] [seed] [rounds]        (default 3000000 steps, 2000 rounds)
// First a model: one thread begins waits, signals and looks in a random order; a second, plain account of the same
// rules, written without the layer's lists, says after each step which waits must be over and with what. Then threads.
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include "platform/win32_compat.h"

static int s_failed;
static void check(int ok, const char *what)
{
    printf("  %s: %s\n", ok ? "ok" : "FAILED", what);
    fflush(stdout);
    if (!ok) s_failed = 1;
}

static uint32_t rnd(uint64_t *s)    /* splitmix64 (public domain, Vigna) */
{
    uint64_t z = (*s += 0x9E3779B97F4A7C15ull);
    z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ull;
    z = (z ^ (z >> 27)) * 0x94D049BB133111EBull;
    return (uint32_t)((z ^ (z >> 31)) >> 16);
}

#ifdef WAITS_HAVE_A_CLOCK
/* The clock the layer looks at, which can be put forward (the linker sends its calls here) */
static int s_ahead;
int __real_clock_gettime(clockid_t which, struct timespec *t);
int __wrap_clock_gettime(clockid_t which, struct timespec *t)
{
    const int r = __real_clock_gettime(which, t);
    t->tv_sec += __atomic_load_n(&s_ahead, __ATOMIC_ACQUIRE);
    return r;
}
#endif

/* ---- the model */
enum { MANUAL, AUTO, SEM };
#define OBJECTS 5
#define WAITERS 7
#define MOST 4
static struct { int kind, count, most; HANDLE h; } s_obj[OBJECTS];
static struct {
    int used, n, all, alertable, over;
    int on[MOST];
    unsigned long long begun;
    DWORD result;
    Win32CompatWait w;
} s_wait[WAITERS];
static unsigned long long s_begun;
static long s_step, s_steps = 3000000;
static uint64_t s_seed = 1;

static int all_there(const int *on, int n)
{
    int need[OBJECTS] = { 0 }, i;
    for (i = 0; i < n; i++) need[on[i]] = 1;
    for (i = 0; i < OBJECTS; i++) if (need[i] && !s_obj[i].count) return 0;
    return 1;
}
static void take(int o) { if (s_obj[o].kind != MANUAL) s_obj[o].count--; }
/* What a wait would get now: WAIT_TIMEOUT for nothing */
static DWORD would_get(const int *on, int n, int all)
{
    int i;
    if (all) {
        if (!all_there(on, n)) return WAIT_TIMEOUT;
        for (i = 0; i < n; i++) take(on[i]);
        return WAIT_OBJECT_0;
    }
    for (i = 0; i < n; i++)
        if (s_obj[on[i]].count) { take(on[i]); return WAIT_OBJECT_0 + (DWORD)i; }
    return WAIT_TIMEOUT;
}
/* The waits that can end now, the one that began first first, until none can */
static void settle(void)
{
    for (;;) {
        int i, first = -1;
        for (i = 0; i < WAITERS; i++) {
            int k, can;
            if (!s_wait[i].used || s_wait[i].over) continue;
            can = s_wait[i].all ? all_there(s_wait[i].on, s_wait[i].n) : 0;
            for (k = 0; !s_wait[i].all && k < s_wait[i].n; k++) can |= s_obj[s_wait[i].on[k]].count > 0;
            if (can && (first < 0 || s_wait[i].begun < s_wait[first].begun)) first = i;
        }
        if (first < 0) return;
        s_wait[first].result = would_get(s_wait[first].on, s_wait[first].n, s_wait[first].all);
        s_wait[first].over = 1;
    }
}

static VOID CALLBACK nothing(ULONG_PTR p) { (void)p; }

static int wrong(const char *what, int i)
{
    printf("    step %ld, seed %llu: %s (%d)\n", s_step, (unsigned long long)s_seed, what, i);
    return 0;
}

static int pick(uint64_t *s, int *on, HANDLE *h, int apart)
{
    int n = 1 + (int)(rnd(s) % MOST), i, k;
    for (i = 0; i < n; i++) {
        on[i] = (int)(rnd(s) % OBJECTS);
        for (k = 0; apart && k < i; k++) if (on[k] == on[i]) { on[i] = (on[i] + 1) % OBJECTS; k = -1; }
        h[i] = s_obj[on[i]].h;
    }
    return n;
}

static int model(uint64_t s, long *seen)
{
    int i;
    for (s_step = 0; s_step < s_steps; s_step++) {
        const int o = (int)(rnd(&s) % OBJECTS);
        const unsigned what = rnd(&s) % 100;
        HANDLE h[MOST];
        int on[MOST];
        if (what < 45) {                /* a wait begins */
            for (i = 0; i < WAITERS && s_wait[i].used; i++) { }
            if (i < WAITERS) {
                int k, over;
                DWORD r;
                s_wait[i].all = rnd(&s) % 3 == 0;
                s_wait[i].n = pick(&s, s_wait[i].on, h, s_wait[i].all);
                s_wait[i].alertable = rnd(&s) % 4 == 0;
                for (k = 0; k < WAITERS; k++) if (k != i && s_wait[k].used && s_wait[k].alertable) s_wait[i].alertable = 0;
                over = Win32CompatWaitBegin(&s_wait[i].w, (DWORD)s_wait[i].n, h, s_wait[i].all,
                                            rnd(&s) % 2 ? INFINITE : 600000, s_wait[i].alertable);
                r = would_get(s_wait[i].on, s_wait[i].n, s_wait[i].all);
                if (over != (r != WAIT_TIMEOUT)) return wrong("a wait that begins sees another state", i);
                if (over) {
                    if (Win32CompatWaitEnd(&s_wait[i].w) != r) return wrong("a wait over at once: another result", i);
                } else {
                    s_wait[i].used = 1;
                    s_wait[i].over = 0;
                    s_wait[i].begun = ++s_begun;
                }
            }
        } else if (what < 58) {         /* set, or a semaphore's count */
            if (s_obj[o].kind == SEM) {
                const LONG n = 1 + (LONG)(rnd(&s) % 3);
                LONG before = -1;
                ReleaseSemaphore(s_obj[o].h, n, &before);
                if (before != s_obj[o].count) return wrong("another count", o);
                s_obj[o].count = s_obj[o].count + n > s_obj[o].most ? s_obj[o].most : s_obj[o].count + n;
            } else {
                SetEvent(s_obj[o].h);
                s_obj[o].count = 1;
            }
            settle();
        } else if (what < 70) {         /* pulse */
            if (s_obj[o].kind != SEM) {
                PulseEvent(s_obj[o].h);
                s_obj[o].count = 1;
                settle();
                s_obj[o].count = 0;
            }
        } else if (what < 80) {
            if (s_obj[o].kind != SEM) { ResetEvent(s_obj[o].h); s_obj[o].count = 0; }
        } else if (what < 96) {         /* a look, which takes what is there */
            const int all = rnd(&s) % 3 == 0, n = pick(&s, on, h, all);
            const DWORD r = n == 1 ? WaitForSingleObject(h[0], 0) : WaitForMultipleObjects((DWORD)n, h, all, 0);
            if (r != would_get(on, n, all)) return wrong("a look sees another state", n);
        } else if (what < 98) {         /* an APC ends the alertable one, whatever its objects do later */
            for (i = 0; i < WAITERS && !(s_wait[i].used && s_wait[i].alertable && !s_wait[i].over); i++) { }
            if (i < WAITERS) {
                QueueUserAPC(nothing, GetCurrentThread(), 0);
                s_wait[i].over = 1;
                s_wait[i].result = WAIT_IO_COMPLETION;
            }
        } else if (rnd(&s) % 400 == 0) {        /* the time of one runs out (seldom: it takes a millisecond) */
            const int n = pick(&s, on, h, 0);
            DWORD r = would_get(on, n, 0);
            if (WaitForMultipleObjects((DWORD)n, h, FALSE, 1) != r) return wrong("a short wait: another result", n);
            seen[2]++;
        }
        for (i = 0; i < WAITERS; i++) {
            if (!s_wait[i].used) continue;
            if (s_wait[i].w.over != s_wait[i].over) return wrong(s_wait[i].over ? "a wait isn't over that should be" : "a wait is over that shouldn't be", i);
            if ((Win32CompatWaitSatisfied(&s_wait[i].w) != 0) != (s_wait[i].over && s_wait[i].result != WAIT_IO_COMPLETION))
                return wrong("satisfied or not, wrongly", i);
            if (s_wait[i].over && rnd(&s) % 2) {        /* (or its thread gets to it later: nothing may change until then) */
                if (Win32CompatWaitEnd(&s_wait[i].w) != s_wait[i].result) return wrong("another result", i);
                seen[s_wait[i].all]++;
                s_wait[i].used = 0;
            }
        }
    }
    return 1;
}
static DWORD WINAPI run_model(LPVOID p) { return (DWORD)model(s_seed, p); }

/* ---- threads. Nothing here depends on how fast the machine is */
static int s_rounds = 2000;

/* One begins a wait in every way there is, another signals for an instant as soon as it has begun */
static HANDLE s_e, s_no, s_yes;
static int s_begun_no, s_signalled, s_missed;
static DWORD WINAPI begins(LPVOID p)
{
    uint64_t s = s_seed + 77;
    int i;
    (void)p;
    for (i = 1; i <= s_rounds; i++) {
        Win32CompatWait w;
        HANDLE h[2];
        const int way = (int)(rnd(&s) % 4);
        h[0] = way == 3 ? s_yes : s_no;
        h[1] = s_e;
        if (Win32CompatWaitBegin(&w, way ? 2 : 1, way ? h : &s_e, way == 3, way == 1 ? 600000 : INFINITE, way == 2)) s_missed++;
        __atomic_store_n(&s_begun_no, i, __ATOMIC_RELEASE);
        if (rnd(&s) % 2) while (__atomic_load_n(&s_signalled, __ATOMIC_ACQUIRE) != i) sched_yield();   /* it sleeps later */
        if (Win32CompatWaitEnd(&w) != WAIT_OBJECT_0 + (way == 1 || way == 2)) s_missed++;
        while (__atomic_load_n(&s_signalled, __ATOMIC_ACQUIRE) != i) sched_yield();
    }
    return 0;
}
static DWORD WINAPI signals(LPVOID p)
{
    int i;
    for (i = 1; i <= s_rounds; i++) {
        while (__atomic_load_n(&s_begun_no, __ATOMIC_ACQUIRE) != i) sched_yield();
        if (p) { SetEvent(s_e); ResetEvent(s_e); } else PulseEvent(s_e);
        __atomic_store_n(&s_signalled, i, __ATOMIC_RELEASE);
    }
    return 0;
}

/* Counts given out and taken in every way at the same time, with waits that run out and APCs between: none is lost
 * and none is taken twice */
#define TAKERS 5
static HANDLE s_sem[2], s_mutex, s_taker[TAKERS], s_enough;
static long s_given[2], s_taken[2], s_inside, s_collided;
static DWORD WINAPI takes(LPVOID p)
{
    uint64_t s = s_seed + 1000 + (uintptr_t)p;
    long got[2] = { 0, 0 };
    for (;;) {
        HANDLE h[3];
        const int way = (int)(rnd(&s) % 5), k = (int)(rnd(&s) % 2);
        const DWORD ms = rnd(&s) % 3 ? 50 : 1;
        DWORD r;
        h[0] = s_enough; h[1] = s_sem[k]; h[2] = s_sem[!k];
        if (way == 0) { if (WaitForSingleObjectEx(h[1], ms, rnd(&s) % 2) == WAIT_OBJECT_0) got[k]++; }
        else if (way == 1) { if (WaitForMultipleObjects(2, h + 1, TRUE, ms) == WAIT_OBJECT_0) { got[0]++; got[1]++; } }
        else if (way == 2) {            /* the mutex and a count together */
            h[2] = s_mutex;
            if (WaitForMultipleObjects(2, h + 1, TRUE, ms) == WAIT_OBJECT_0) {
                got[k]++;
                if (__atomic_add_fetch(&s_inside, 1, __ATOMIC_RELAXED) != 1) __atomic_add_fetch(&s_collided, 1, __ATOMIC_RELAXED);
                __atomic_sub_fetch(&s_inside, 1, __ATOMIC_RELAXED);
                ReleaseMutex(s_mutex);
            }
        } else {
            r = WaitForMultipleObjectsEx(3, h, FALSE, ms, way == 4);
            if (r == WAIT_OBJECT_0) break;
            if (r == WAIT_OBJECT_0 + 1) got[k]++;
            if (r == WAIT_OBJECT_0 + 2) got[!k]++;
        }
    }
    __atomic_add_fetch(&s_taken[0], got[0], __ATOMIC_RELAXED);
    __atomic_add_fetch(&s_taken[1], got[1], __ATOMIC_RELAXED);
    return 0;
}
static DWORD WINAPI gives(LPVOID p)
{
    uint64_t s = s_seed + 2000 + (uintptr_t)p;
    int i;
    for (i = 0; i < s_rounds * 4; i++) {
        const int k = (int)(rnd(&s) % 2);
        const LONG n = 1 + (LONG)(rnd(&s) % 2);
        __atomic_add_fetch(&s_given[k], n, __ATOMIC_RELAXED);
        ReleaseSemaphore(s_sem[k], n, NULL);
        if (rnd(&s) % 8 == 0) QueueUserAPC(nothing, s_taker[rnd(&s) % TAKERS], 0);
        if (rnd(&s) % 16 == 0) sched_yield();
    }
    return 0;
}

static DWORD WINAPI ends(LPVOID p) { return (DWORD)WaitForSingleObject((HANDLE)p, INFINITE) + 7; }
static DWORD WINAPI wants_mutex(LPVOID p)
{
    Win32CompatWait w;
    DWORD r;
    Win32CompatWaitBegin(&w, 1, &s_mutex, FALSE, INFINITE, FALSE);
    __atomic_store_n((int *)p, 1, __ATOMIC_RELEASE);        /* (it waits) */
    r = Win32CompatWaitEnd(&w);
    __atomic_store_n((int *)p, 2, __ATOMIC_RELEASE);        /* (it has it) */
    ReleaseMutex(s_mutex);
    return r;
}
static DWORD WINAPI ends_with(LPVOID p) { return (DWORD)(uintptr_t)p; }
static DWORD WINAPI leaves_with(LPVOID p) { ExitThread((DWORD)(uintptr_t)p); return 0; }
static long mapped_kb(void)     /* all memory this program has mapped, or -1 */
{
    char line[256];
    long kb = -1;
    FILE *f = fopen("/proc/self/status", "r");
    while (f && fgets(line, sizeof line, f)) if (sscanf(line, "VmSize: %ld", &kb) == 1) break;
    if (f) fclose(f);
    return kb;
}
static DWORD WINAPI waits_for(LPVOID p) { return WaitForSingleObject((HANDLE)p, 60000); }
static DWORD WINAPI waits_for_two(LPVOID p)
{
    HANDLE h[2];
    h[0] = s_no;
    h[1] = (HANDLE)p;
    return WaitForMultipleObjects(2, h, FALSE, 60000);
}
static DWORD WINAPI sleeps(LPVOID p) { __atomic_store_n((int *)p, 1, __ATOMIC_RELEASE); return SleepEx(60000, TRUE); }
static DWORD WINAPI waits_alertable(LPVOID p) { __atomic_store_n((int *)p, 1, __ATOMIC_RELEASE); return WaitForSingleObjectEx(s_no, 60000, TRUE); }
static DWORD code(HANDLE th)
{
    DWORD c = 99;
    if (WaitForSingleObject(th, 120000) != WAIT_OBJECT_0) return 98;
    GetExitCodeThread(th, &c);
    CloseHandle(th);
    return c;
}
static HANDLE start(LPTHREAD_START_ROUTINE f, void *p) { return CreateThread(NULL, 0, f, p, 0, NULL); }

int main(int argc, char **argv)
{
    HANDLE th[4];
    long seen[3] = { 0, 0, 0 };
    int i;
    if (argc > 1) s_steps = atol(argv[1]);
    if (argc > 2) s_seed = strtoull(argv[2], NULL, 0);
    if (argc > 3) s_rounds = atoi(argv[3]);
    printf("RecompArch Xbox core: waits of the POSIX layer, %ld steps, seed %llu\n", s_steps, (unsigned long long)s_seed);

    for (i = 0; i < OBJECTS; i++) {
        s_obj[i].kind = i < 2 ? MANUAL : i < 4 ? AUTO : SEM;
        s_obj[i].most = 3;
        s_obj[i].h = s_obj[i].kind == SEM ? CreateSemaphoreA(NULL, 0, 3, NULL) : CreateEventA(NULL, s_obj[i].kind == MANUAL, FALSE, NULL);
    }
    i = (int)code(start(run_model, seen));
    printf("    (%ld waits for one of several, %ld for all, %ld short ones)\n", seen[0], seen[1], seen[2]);
    check(i == 1 && seen[0] && seen[1], "every wait ends when it should and with the right object, in any order of events");

    s_no = CreateEventA(NULL, TRUE, FALSE, NULL);
    s_yes = CreateEventA(NULL, TRUE, TRUE, NULL);
    for (i = 0; i < 4; i++) {
        s_e = CreateEventA(NULL, i & 1, FALSE, NULL);
        s_begun_no = s_signalled = 0;
        th[0] = start(begins, NULL);
        th[1] = start(signals, i & 2 ? th : NULL);
        code(th[0]);
        code(th[1]);
        CloseHandle(s_e);
    }
    check(!s_missed, "a signal of an instant reaches a wait that has begun, asleep or not yet");

    for (i = 0; i < 2; i++) s_sem[i] = CreateSemaphoreA(NULL, 0, 0x7FFFFFFF, NULL);
    s_mutex = CreateMutexA(NULL, FALSE, NULL);
    s_enough = CreateEventA(NULL, TRUE, FALSE, NULL);
    for (i = 0; i < TAKERS; i++) s_taker[i] = CreateThread(NULL, 0, takes, (LPVOID)(uintptr_t)i, CREATE_SUSPENDED, NULL);
    for (i = 0; i < TAKERS; i++) ResumeThread(s_taker[i]);
    for (i = 0; i < 2; i++) th[i] = start(gives, (LPVOID)(uintptr_t)i);
    for (i = 0; i < 2; i++) code(th[i]);
    SetEvent(s_enough);
    for (i = 0; i < TAKERS; i++) code(s_taker[i]);
    for (i = 0; i < 2; i++) while (WaitForSingleObject(s_sem[i], 0) == WAIT_OBJECT_0) s_taken[i]++;
    printf("    (%ld and %ld given, %ld and %ld taken)\n", s_given[0], s_given[1], s_taken[0], s_taken[1]);
    check(s_given[0] == s_taken[0] && s_given[1] == s_taken[1] && !s_collided, "nothing is lost or taken twice between waits that run out, APCs and signals");

    {   /* a mutex released while another waits is that one's, though its thread hasn't run yet */
        int bad = 0, k;
        for (k = 0; k < 50; k++) {
            int has = 0;
            Win32CompatWait w;
            WaitForSingleObject(s_mutex, INFINITE);
            th[0] = start(wants_mutex, &has);
            while (!__atomic_load_n(&has, __ATOMIC_ACQUIRE)) Sleep(1);
            ReleaseMutex(s_mutex);
            if (!Win32CompatWaitBegin(&w, 1, &s_mutex, FALSE, INFINITE, FALSE)) { /* it waits behind the other one */ }
            else if (__atomic_load_n(&has, __ATOMIC_ACQUIRE) != 2) bad++;
            Win32CompatWaitEnd(&w);
            ReleaseMutex(s_mutex);
            if (code(th[0]) != WAIT_OBJECT_0) bad++;
        }
        check(!bad, "a mutex goes to the one that waits for it");
    }
    {   /* a thread's end wakes all that wait for it; the handles are closed while they do */
        HANDLE go = CreateEventA(NULL, TRUE, FALSE, NULL), e = start(ends, go);
        DWORD a, b;
        th[0] = start(waits_for, e);
        th[1] = start(waits_for_two, e);
        Sleep(20);
        CloseHandle(e);
        SetEvent(go);
        CloseHandle(go);
        a = code(th[0]);
        b = code(th[1]);
        check((a == WAIT_OBJECT_0 || a == WAIT_FAILED) && (b == WAIT_OBJECT_0 + 1 || b == WAIT_FAILED), "a thread's end wakes all that wait for it, also when its handle is closed");
    }
    {   /* what is left of an ended thread: its end and its exit code, for as long as there is a handle, and no stack */
        enum { MANY = 200 };
        int bad = 0, k, n;
        long before = 0, after;
        for (n = 0; n < 2; n++) {       /* (the first round brings what is only needed once) */
            HANDLE many[MANY];
            before = mapped_kb();
            for (k = 0; k < MANY; k++) {
                many[k] = start(k & 1 ? leaves_with : ends_with, (void *)(uintptr_t)(1000 + k));
                if (WaitForSingleObject(many[k], 60000) != WAIT_OBJECT_0) bad++;
            }
            for (k = 0; k < MANY; k++) {
                DWORD c = 0;
                if (WaitForSingleObject(many[k], 0) != WAIT_OBJECT_0 || !GetExitCodeThread(many[k], &c) || c != (DWORD)(1000 + k)) bad++;
                if (!SetThreadAffinityMask(many[k], 1) || !TerminateThread(many[k], 5)) bad++;     /* (harmless by now) */
                if (!GetExitCodeThread(many[k], &c) || c != (DWORD)(1000 + k)) bad++;
            }
            after = mapped_kb();
            for (k = 0; k < MANY; k++) CloseHandle(many[k]);
        }
        check(!bad, "an ended thread can still be waited for, and its exit code read");
        printf("    (%ld KB more mapped after %d threads)\n", after - before, MANY);
        check(before < 0 || after - before < MANY * 1024L, "and its stack isn't kept");      /* (a stack is 8 MB as a rule) */
    }
    {   /* a thread that is ended from outside while it waits */
        DWORD c = 0;
        th[0] = start(waits_for, s_no);
        Sleep(20);
        check(TerminateThread(th[0], 77) && WaitForSingleObject(th[0], 60000) == WAIT_OBJECT_0 && GetExitCodeThread(th[0], &c) && c == 77
              && WaitForSingleObject(s_no, 0) == WAIT_TIMEOUT, "a thread ended from outside has the exit code it was given, and leaves the waits in order");
        CloseHandle(th[0]);
    }
#ifdef WAITS_HAVE_A_CLOCK
    {   /* the thread wakes when its time has long run out, but the signal came first */
        int late = 0, k;
        for (k = 0; k < 10; k++) {
            s_e = CreateEventA(NULL, k & 1, FALSE, NULL);
            th[0] = start(k & 2 ? waits_for_two : waits_for, s_e);
            Sleep(20);                                      /* (it sleeps) */
            __atomic_store_n(&s_ahead, 3600, __ATOMIC_RELEASE);
            SetEvent(s_e);
            if (code(th[0]) != WAIT_OBJECT_0 + (k & 2 ? 1 : 0)) late++;
            __atomic_store_n(&s_ahead, 0, __ATOMIC_RELEASE);
            CloseHandle(s_e);
        }
        printf("    (%d of 10 wakes taken for a time that ran out)\n", late);
        check(!late, "a wake that came before the time ran out counts, however late the thread sees it");
    }
#endif
    {   /* timers */
        HANDLE t = CreateWaitableTimerW(NULL, FALSE, NULL);
        LARGE_INTEGER due;
        DWORD a, b;
        due.QuadPart = -600ll * 10000000;
        SetWaitableTimer(t, &due, 0, NULL, NULL, FALSE);
        th[0] = start(waits_for, t);
        th[1] = start(waits_for_two, t);
        Sleep(20);
        due.QuadPart = -10 * 10000;         /* sooner than the two sleep for: both get one expiry each */
        SetWaitableTimer(t, &due, 5, NULL, NULL, FALSE);
        a = code(th[0]);
        b = code(th[1]);
        check(a == WAIT_OBJECT_0 && b == WAIT_OBJECT_0 + 1, "a timer that is set anew wakes those that wait, one for each time it is due");
        CancelWaitableTimer(t);
        check(WaitForSingleObject(t, 20) == WAIT_TIMEOUT, "and no more when it is cancelled");
        due.QuadPart = -1;
        SetWaitableTimer(t, &due, 0, NULL, NULL, FALSE);
        a = WaitForSingleObject(t, 60000);
        b = WaitForSingleObject(t, 0);
        check(a == WAIT_OBJECT_0 && b == WAIT_TIMEOUT, "one expiry is one wait's");
        CloseHandle(t);
    }
    {   /* an APC ends an alertable wait or sleep that goes on already */
        int here[2] = { 0, 0 };
        DWORD a, b;
        th[0] = start(sleeps, &here[0]);
        th[1] = start(waits_alertable, &here[1]);
        while (!__atomic_load_n(&here[0], __ATOMIC_ACQUIRE) || !__atomic_load_n(&here[1], __ATOMIC_ACQUIRE)) Sleep(1);
        Sleep(20);
        QueueUserAPC(nothing, th[0], 0);
        QueueUserAPC(nothing, th[1], 0);
        a = code(th[0]);
        b = code(th[1]);
        check(a == WAIT_IO_COMPLETION && b == WAIT_IO_COMPLETION, "an APC ends an alertable wait and an alertable sleep");
    }
    {
        HANDLE h[2];
        h[0] = s_yes; h[1] = NULL;
        check(WaitForMultipleObjects(2, h, FALSE, 0) == WAIT_FAILED && WaitForMultipleObjects(0, h, FALSE, 0) == WAIT_FAILED
              && WaitForSingleObject((HANDLE)(uintptr_t)0x5AFFFFF0u, 0) == WAIT_FAILED && WaitForSingleObject(NULL, 0) == WAIT_OBJECT_0,
              "what is no handle is refused");
    }
    printf("RecompArch Xbox core: waits %s\n", s_failed ? "FAILED" : "OK");
    return s_failed;
}
