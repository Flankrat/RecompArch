// SPDX-License-Identifier: MIT (cores/xbox/LICENSE)
/* recomparch_xbox_check: shows that the original Xbox core builds (the pinned compiler and the
   xboxrecomp runtime libraries) without any game, and checks the thread priorities of toolkit
   patches 0011 and 0040 (guest_priorities, order_of_threads, time_outs below) and the seam to our
   own kernel functions (kernel_twin.c). Prints a line a part and exits: 0 when all is well. With
   --kernel it prints instead which kernel functions are RecompArch's own and which xboxrecomp's
   (RECOMP_XBOX_KERNEL counts); with --frames it checks, on Windows, when patch 0022 shows a finished
   picture (finished_frames).

   (Until batch 8 it also read port 1 through the pad bridge when the bridge started it in a
   game's place; the bridge is retired: games get their controllers from the hub child's host,
   host/family.c, which recomparch_xbox_family_compile builds.) */
#include <stdint.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef _WIN32
#include <windows.h>
#endif

#include "xinput_xbox.h"
#include "kernel/kernel.h"
#include "kernel_twin.h"
#include "xk_seam.h"
#include "kernel/xbox_memory_layout.h"

/* What a game's recompiled code provides (xboxrecomp.h): none here, so nothing is found */
typedef void (*recomp_func_t)(void);
/* ... but one routine of main's thread test (time_outs) and one of the seam's test (kernel_twin.c) */
#define DPC_ROUTINE 0x1000u
static void late_dpc(void);
recomp_func_t recomp_lookup(uint32_t xbox_va)
{
    return xbox_va == DPC_ROUTINE ? late_dpc : kernel_twin_function(xbox_va);
}
recomp_func_t recomp_lookup_manual(uint32_t xbox_va) { (void)xbox_va; return 0; }

static int s_failed;
int trapped_registers(void);   /* mmio.c */

static void check(int ok, const char *what)
{
    if (ok) return;
    printf("FAILED: %s\n", what);
    s_failed = 1;
}

/* ---- Limits that don't depend on how busy the PC is ----
 * Where the host grants no raised priorities (inside a job object, say), the workers here rank below every ordinary
 * program, and on a full PC such a thread gets no processor time for many seconds. A limit in seconds then fails though
 * nothing is wrong. So a limit counts the turns of a thread that ranks as low as the lowest worker: 3,000 of them are 30
 * seconds on a PC with time to spare, and as long as it takes on a full one. A worker that hasn't run by then never will. */
enum { PATIENCE = 3000 };
static volatile LONG s_turns;
static DWORD WINAPI counts_turns(LPVOID unused)
{
    (void)unused;
    for (;;) { Sleep(10); InterlockedIncrement(&s_turns); }
    return 0;
}

typedef struct { LONG since; ULONGLONG began; int said; } Patience;
static Patience patience(void) { Patience p = { s_turns, GetTickCount64(), 0 }; return p; }

/* Is there still hope? Says once what it waits for, so that a run somebody ends shows where it stood. */
static int patient(Patience *p, const char *what)
{
    LONG turns = s_turns - p->since;
    if (!p->said && GetTickCount64() - p->began > 20000) {
        p->said = 1;
        printf("still waiting after 20 s, in which a thread of low priority got %ld turns: %s\n", (long)turns, what);
    }
    return turns < PATIENCE;
}

/* For something that must come. If it doesn't, the rest can't be tested: a signal sent again before the first was taken is
 * one signal, and the worker would wait for the second one for good. So every wait of the test's main thread ends here. */
static void or_end(Patience *p, const char *what)
{
    if (patient(p, what)) return;
    printf("FAILED: %s\n(it never came: the test ends here)\n", what);
    exit(1);
}
static void must_come(HANDLE h, const char *what)
{
    Patience p = patience();
    while (WaitForSingleObject(h, 10) != WAIT_OBJECT_0) or_end(&p, what);
}

/* Until the thread has suspended itself */
static int stops(HANDLE thread)
{
    static const char what[] = "a worker suspends itself";
    Patience p = patience();
    while (!xbox_GuestThreadParked(thread)) {
        if (!patient(&p, what)) { check(0, what); return 0; }
        Sleep(10);
    }
    return 1;
}

/* A worker that parks itself (NtSuspendThread on the current thread) each time it is told to, twice,
 * as a title's loader threads do, and says when it runs again. */
static HANDLE s_go, s_awake;
static volatile LONG s_parks_now;   /* how often it got to its park */
static DWORD WINAPI parks_itself(LPVOID unused)
{
    int i;
    (void)unused;
    for (i = 0; i < 2; i++) {
        WaitForSingleObject(s_go, INFINITE);
        InterlockedIncrement(&s_parks_now);
        xbox_NtSuspendThread((HANDLE)(LONG_PTR)-2, NULL);
        SetEvent(s_awake);
    }
    return 0;
}

/* A resume, and then what a title's thread does next: it waits (a resume of a lower-priority thread
 * takes effect there) */
static void wake(HANDLE worker)
{
    xbox_NtResumeThread(worker, NULL);
    xbox_GuestThreadResumesDue();
}

/* The same for what a worker does once it is woken: it is woken again and again until then */
static void must_come_woken(HANDLE h, HANDLE worker, const char *what)
{
    Patience p = patience();
    while (WaitForSingleObject(h, 10) != WAIT_OBJECT_0) { wake(worker); or_end(&p, what); }
}

/* Is a wake that comes before the worker has parked kept for its park? Asked twice of one worker:
 * before its first park, which must always keep it (one wake, though three come), and then of a
 * worker that has parked before and is busy. (1 yes, 0 no) */
static int early_wake_is_kept(LONG priority)
{
    HANDLE worker = CreateThread(NULL, 0, parks_itself, NULL, CREATE_SUSPENDED, NULL);
    int kept, i;
    xbox_GuestThreadInit(worker);
    xbox_KeSetBasePriorityThread(worker, priority);
    ResumeThread(worker);
    for (i = 0; i < (priority > 0 ? 1 : 3); i++) wake(worker);   /* early: it still waits for s_go */
    SetEvent(s_go);
    must_come(s_awake, "a wake before a worker's first park is kept");
    if (priority > 0) wake(worker);
    else {
        SetEvent(s_go);   /* (no wake: it must park, whatever came before its first park) */
        check(WaitForSingleObject(s_awake, 200) != WAIT_OBJECT_0, "only one wake before the first park is kept");
        must_come_woken(s_awake, worker, "a worker woken early goes on from its second park");
        must_come(worker, "... and ends");
        CloseHandle(worker);
        worker = CreateThread(NULL, 0, parks_itself, NULL, CREATE_SUSPENDED, NULL);
        xbox_GuestThreadInit(worker);
        xbox_KeSetBasePriorityThread(worker, priority);
        ResumeThread(worker);
        wake(worker);
        SetEvent(s_go);
        must_come(s_awake, "a second worker's early wake is kept too");
        wake(worker);   /* it has parked before and is busy now */
    }
    SetEvent(s_go);
    if (priority > 0) { must_come(s_awake, "an early wake of a worker that outranks the waker is kept"); kept = 1; }
    else kept = WaitForSingleObject(s_awake, 200) == WAIT_OBJECT_0;
    if (!kept)                           /* parked (or about to): woken until it is through */
        must_come_woken(s_awake, worker, "a worker whose early wake was lost goes on once it is woken");
    must_come(worker, "a worker woken early ends");
    CloseHandle(worker);
    return kept;
}

/* Patch 0011: the title reads back the priority it set, whatever the host made of it; the host's
 * order is the title's; and none of its threads ranks below an ordinary thread of the host, where
 * the host grants raises (Sonic Riders' decompressor, at -2, got next to no processor time on a
 * busy PC, and "Now Loading" stayed up). */
static void guest_priorities(void)
{
    static const LONG levels[] = { -16, -2, -1, 0, 1, 2, 16 };
    HANDLE worker;
    LONG before = 0;
    int host = -100, granted;
    unsigned i;
    xbox_GuestThreadInit(GetCurrentThread());
    granted = GetThreadPriority(GetCurrentThread()) > THREAD_PRIORITY_NORMAL;
    printf("RecompArch Xbox core: the host %s\n", granted ? "grants raised priorities: tested with them"
                                                          : "grants no raised priorities: they are NOT tested here");
    s_go = CreateEventA(NULL, FALSE, FALSE, NULL);
    s_awake = CreateEventA(NULL, FALSE, FALSE, NULL);
    worker = CreateThread(NULL, 0, parks_itself, NULL, CREATE_SUSPENDED, NULL);
    xbox_GuestThreadInit(worker);
    check(xbox_KeQueryBasePriorityThread(worker) == 0, "a new guest thread has priority 0");
    for (i = 0; i < sizeof(levels) / sizeof(levels[0]); i++) {
        check(xbox_KeSetBasePriorityThread(worker, levels[i]) == before, "setting a priority returns the one before");
        check(xbox_KeQueryBasePriorityThread(worker) == levels[i], "the priority reads back as it was set");
        check(GetThreadPriority(worker) >= host, "the host's order is the title's");
        host = GetThreadPriority(worker);
        check(!granted || host >= THREAD_PRIORITY_NORMAL, "no guest thread ranks below the host's ordinary ones");
        if (levels[i] == -2) check(!granted || host > THREAD_PRIORITY_NORMAL, "a title's worker ranks above them");
        before = levels[i];
    }
    ResumeThread(worker);
    for (i = 0; i < 2; i++) {
        SetEvent(s_go);
        must_come_woken(s_awake, worker, "a worker of the highest priority goes on once it is woken");
    }
    must_come(worker, "a worker of the highest priority ends");
    CloseHandle(worker);
    /* a lower-priority worker runs when its waker waits, not before; an equal one at once */
    for (i = 0; i < 2; i++) {
        worker = CreateThread(NULL, 0, parks_itself, NULL, CREATE_SUSPENDED, NULL);
        xbox_GuestThreadInit(worker);
        xbox_KeSetBasePriorityThread(worker, i ? 0 : -2);
        s_parks_now = 0;
        ResumeThread(worker);
        SetEvent(s_go);
        { Patience p = patience(); while (!s_parks_now) { Sleep(10); or_end(&p, i ? "an equal worker starts" : "a lower worker starts"); } }
        stops(worker);
        xbox_NtResumeThread(worker, NULL);
        if (i) must_come(s_awake, "an equal worker is woken at once");
        else check(WaitForSingleObject(s_awake, 200) != WAIT_OBJECT_0, "a lower worker doesn't run before its waker waits");
        xbox_GuestThreadResumesDue();
        if (!i) must_come(s_awake, "a lower worker runs once its waker waits");
        SetEvent(s_go);
        must_come_woken(s_awake, worker, i ? "an equal worker goes on from its second park" : "a lower worker goes on from its second park");
        must_come(worker, i ? "an equal worker ends" : "a lower worker ends");
        CloseHandle(worker);
    }
    /* patch 0002's rule, by the title's own numbers (a host may not grant them) */
    check(early_wake_is_kept(2), "an early wake of a worker that outranks the waker is kept");
    check(!early_wake_is_kept(-2), "an early wake of a busy worker of lower priority is lost, as on the hardware");
}

#ifdef _WIN32
/* Patch 0022: the window's thread shows a picture when it is finished, not at the next look of its own
 * 16 ms clock. 60 pictures, 21 ms apart (no multiple of 16), each a colour of its own; the window stays
 * hidden, and the hook that a host gets the pictures through says when each came. */
extern int nv2a_console_fixes;
void xbox_FramebufferSetPresentHook(int (*hook)(const uint32_t *, uint32_t, uint32_t), int hide_window);
void xbox_FramebufferWindowSet(uint32_t va, uint32_t pitch);
void xbox_FramebufferWindowStart(void);
void xbox_FramebufferWindowPresent(uint32_t va, uint32_t pitch);
ptrdiff_t xbox_GetMemoryOffset(void);
#define PICTURES 60
static volatile LONG64 s_came[PICTURES + 1];
static LONG64 ticks(void) { LARGE_INTEGER t; QueryPerformanceCounter(&t); return t.QuadPart; }
static int picture_came(const uint32_t *argb, uint32_t w, uint32_t h)
{
    const uint32_t n = argb[(size_t)w * h - 1] & 0xFF;
    if (n <= PICTURES) InterlockedCompareExchange64(&s_came[n], ticks(), 0);
    return 0;
}
static int by_size(const void *a, const void *b) { const double x = *(const double *)a, y = *(const double *)b; return (x > y) - (x < y); }

static void finished_frames(void)
{
    double late[PICTURES];
    LARGE_INTEGER hz;
    LONG64 done[PICTURES + 1];
    int i, k, round, came = 0, good = 0;
    /* (guest addresses have 32 bits: a piece of memory below 4 GB; the toolkit's guest memory isn't set up) */
    uint32_t *fb = NULL;
    uintptr_t at;
    for (at = 0x20000000u; at < 0xF0000000u && !fb; at += 0x01000000u)
        fb = (uint32_t *)VirtualAlloc((void *)at, 640 * 480 * 4, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
    if (!fb || xbox_GetMemoryOffset() != 0) { check(0, "memory for a picture"); return; }
    QueryPerformanceFrequency(&hz);
    _putenv_s("RECOMP_FB_WINDOW", "1");
    nv2a_console_fixes = 1;
    xbox_FramebufferSetPresentHook(picture_came, 1);
    xbox_FramebufferWindowSet((uint32_t)(uintptr_t)fb, 640 * 4);
    xbox_FramebufferWindowStart();
    Sleep(1000);                                /* (the window opens) */
    /* On a busy PC a round can come late for no fault of the patch, so one good round of up to eight is enough. Without
     * the patch no round is good: half of the pictures then come after about 8 ms (the 16 ms clock). */
    for (round = 0; round < 8 && !good; round++) {
        memset((void *)s_came, 0, sizeof s_came);
        for (i = 1; i <= PICTURES; i++) {
            for (k = 0; k < 640 * 480; k++) fb[k] = 0xFF000000u | (uint32_t)i;
            done[i] = ticks();
            xbox_FramebufferWindowPresent((uint32_t)(uintptr_t)fb, 640 * 4);
            Sleep(21);
        }
        Sleep(200);
        for (i = 1, came = 0; i <= PICTURES; i++)
            if (s_came[i]) late[came++] = 1000.0 * (double)(s_came[i] - done[i]) / (double)hz.QuadPart;
        qsort(late, (size_t)came, sizeof late[0], by_size);
        printf("RecompArch Xbox core: %d of %d finished pictures shown, half of them within %.1f ms\n", came, PICTURES, came ? late[came / 2] : 0.0);
        good = came >= PICTURES - 3 && late[came / 2] < 5.0;
    }
    check(good, "nearly every finished picture is shown, and at once (patch 0022)");
}
#endif

/* ---- patch 0040: the same rules in the cases patch 0011 left out ---- */

/* A worker that suspends itself for its next job, over and over, and counts its runs. */
typedef struct { volatile LONG runs, stop, stops_now; HANDLE thread; LONG seen; } Worker;

static DWORD WINAPI counts_its_runs(LPVOID param)
{
    Worker *w = (Worker *)param;
    for (;;) {
        InterlockedIncrement(&w->stops_now);
        xbox_NtSuspendThread((HANDLE)(LONG_PTR)-2, NULL);
        if (w->stop) break;
        InterlockedIncrement(&w->runs);
    }
    xbox_GuestThreadDone();
    return 0;
}

/* Until it has suspended itself for the first time. Not a fixed time: on a busy PC a thread of low priority may need
 * longer to start, and a resume that comes before counts otherwise (it is kept for that suspend). */
static void worker_stops(Worker *w)
{
    Patience p = patience();
    while (!w->stops_now && patient(&p, "a worker starts")) Sleep(10);
    stops(w->thread);
}

static void worker_start(Worker *w, LONG priority)
{
    memset(w, 0, sizeof *w);
    w->thread = CreateThread(NULL, 0, counts_its_runs, w, CREATE_SUSPENDED, NULL);
    xbox_GuestThreadInit(w->thread);
    xbox_KeSetBasePriorityThread(w->thread, priority);
    ResumeThread(w->thread);
    worker_stops(w);
}

static void worker_end(Worker *w)
{
    w->stop = 1;
    must_come_woken(w->thread, w->thread, "a worker that is told to end does");
    CloseHandle(w->thread);
}

/* Did it run n times? Gives it time to, and to run once too often. When it ran, it must have suspended itself again
 * before the caller goes on: a resume before that is lost. (Not asked when it didn't run: its resume may be held back.) */
static int ran(Worker *w, LONG n)
{
    Patience p = patience();
    while (w->runs < n && patient(&p, "a resumed worker runs")) Sleep(10);
    if (w->runs != w->seen) { stops(w->thread); w->seen = w->runs; }
    Sleep(150);
    return w->runs == n;
}

/* A title's wait, as the kernel thunk calls it (kernel_thunk_dispatch) */
static NTSTATUS title_waits(HANDLE h, int ms)
{
    LARGE_INTEGER t;
    t.QuadPart = ms * -10000ll;
    if (xbox_OrdinalMayBlock(233)) xbox_GuestThreadResumesDue();
    return xbox_NtWaitForSingleObject(h, FALSE, &t);
}

/* A second title thread, at the main one's priority: it resumes the worker too, and waits */
static DWORD WINAPI resumes_too(LPVOID param)
{
    xbox_NtResumeThread(((Worker *)param)->thread, NULL);
    xbox_GuestThreadDone();   /* (its end gives up the CPU, as a wait does) */
    return 0;
}

/* ... and one that suspends itself instead */
static DWORD WINAPI resumes_and_stops(LPVOID param)
{
    xbox_NtResumeThread(((Worker *)param)->thread, NULL);
    xbox_NtSuspendThread((HANDLE)(LONG_PTR)-2, NULL);
    xbox_GuestThreadDone();
    return 0;
}

static DWORD WINAPI ends_at_once(LPVOID unused)
{
    (void)unused;
    xbox_GuestThreadDone();
    return 0;
}

static void order_of_threads(void)
{
    enum { MANY = 300 };
    static HANDLE many[MANY];
    Worker w;
    HANDLE set = CreateEventA(NULL, TRUE, TRUE, NULL), never = CreateEventA(NULL, TRUE, FALSE, NULL), other;
    ULONG count;
    int i;

    /* the resumer raises the resumed thread above itself, or lowers itself below it, and polls */
    worker_start(&w, -1);
    xbox_NtResumeThread(w.thread, NULL);
    check(ran(&w, 0), "a lower worker doesn't run before its waker waits (0040)");
    xbox_KeSetBasePriorityThread(w.thread, 2);
    check(ran(&w, 1), "a resumed worker runs once it is raised above its waker");
    xbox_KeSetBasePriorityThread(w.thread, -1);
    xbox_NtResumeThread(w.thread, NULL);
    xbox_KeSetBasePriorityThread(GetCurrentThread(), -2);
    check(ran(&w, 2), "a resumed worker runs once its waker ranks below it");
    xbox_KeSetBasePriorityThread(GetCurrentThread(), 0);
    worker_end(&w);

    /* two threads resume it before either waits: that is one wake */
    worker_start(&w, -2);
    xbox_NtResumeThread(w.thread, NULL);
    other = CreateThread(NULL, 0, resumes_too, &w, CREATE_SUSPENDED, NULL);
    xbox_GuestThreadInit(other);
    ResumeThread(other);
    must_come(other, "a second waker ends");
    CloseHandle(other);
    check(ran(&w, 0), "a worker resumed twice still waits for its first waker");
    xbox_GuestThreadResumesDue();
    check(ran(&w, 1), "a worker resumed by two threads runs once");

    /* the count before a resume is the console's */
    count = 9; xbox_NtResumeThread(w.thread, &count);
    check(count == 1, "resuming a suspended thread reports 1");
    count = 9; xbox_NtResumeThread(w.thread, &count);
    check(count == 0, "resuming it again before it ran reports 0");
    count = 9; xbox_NtSuspendThread(w.thread, &count);
    check(count == 0, "suspending a thread that was just resumed reports 0");
    xbox_GuestThreadResumesDue();
    check(ran(&w, 1), "a thread suspended again before it ran doesn't run");
    count = 9; xbox_NtSuspendThread(w.thread, &count);
    check(count == 1, "suspending a suspended thread reports 1");
    count = 9; xbox_NtResumeThread(w.thread, &count);
    check(count == 2, "resuming a thread suspended twice reports 2");
    xbox_GuestThreadResumesDue();
    check(ran(&w, 1), "a thread suspended twice needs two resumes");
    wake(w.thread);
    check(ran(&w, 2), "... and runs after the second");

    /* only a wait that really waits lets the lower thread run */
    xbox_NtResumeThread(w.thread, NULL);
    check(title_waits(set, 1000) == STATUS_SUCCESS && ran(&w, 2), "a wait that is satisfied at once switches nobody");
    check(title_waits(never, 0) == STATUS_TIMEOUT && ran(&w, 2), "a poll switches nobody");
    check(title_waits(never, 20) == STATUS_TIMEOUT && ran(&w, 3), "a wait that waits gives the lower thread its turn");
    worker_end(&w);

    /* created suspended, of lower priority */
    memset(&w, 0, sizeof w);
    w.thread = CreateThread(NULL, 0, counts_its_runs, &w, CREATE_SUSPENDED, NULL);
    xbox_GuestThreadInit(w.thread);
    xbox_GuestThreadHeld(w.thread);
    xbox_KeSetBasePriorityThread(w.thread, -2);
    count = 9; xbox_NtResumeThread(w.thread, &count);
    check(count == 1, "resuming a thread created suspended reports 1");
    count = 9; xbox_NtResumeThread(w.thread, &count);
    check(count == 0, "... and a second time 0");
    xbox_GuestThreadResumesDue();
    worker_stops(&w);
    check(ran(&w, 0), "... and the second one doesn't count as a wake for later");
    count = 9; xbox_NtResumeThread(w.thread, &count);
    check(count == 1, "a thread created suspended runs once its creator waits");
    xbox_GuestThreadResumesDue();
    worker_end(&w);

    /* a title that starts a thread for every load (the handles stay open, so that no id comes twice) */
    for (i = 0; i < MANY; i++) {
        many[i] = CreateThread(NULL, 0, ends_at_once, NULL, CREATE_SUSPENDED, NULL);
        xbox_GuestThreadInit(many[i]);
        xbox_KeSetBasePriorityThread(many[i], 1);
        ResumeThread(many[i]);
        must_come(many[i], "each of 300 threads ends");
        xbox_KeSetBasePriorityThread(many[i], 2);   /* (an ended thread takes no place either) */
    }
    worker_start(&w, -2);
    check(xbox_KeQueryBasePriorityThread(w.thread) == -2, "thread 301 still has a priority");
    xbox_NtResumeThread(w.thread, NULL);
    check(ran(&w, 0), "... and still runs only when its waker waits");
    xbox_GuestThreadResumesDue();
    check(ran(&w, 1), "... and does then");
    worker_end(&w);
    for (i = 0; i < MANY; i++) CloseHandle(many[i]);
    CloseHandle(set);
    CloseHandle(never);
}

/* Many resumes at once, a handle the title closes early, an id the host uses again */
static DWORD WINAPI says_it_ran(LPVOID param)
{
    InterlockedIncrement((volatile LONG *)param);
    xbox_GuestThreadDone();
    return 0;
}

static void more_order_of_threads(void)
{
    enum { MANY = 20 };
    static Worker w[MANY];
    volatile LONG started = 0;
    HANDLE t;
    int i, all = 1;

    for (i = 0; i < MANY; i++) worker_start(&w[i], i % 2 ? -1 : -2);
    for (i = 0; i < MANY; i++) xbox_NtResumeThread(w[i].thread, NULL);
    for (i = 0; i < MANY; i++) all = all && w[i].runs == 0;
    check(all, "twenty resumed workers wait for their waker");
    xbox_GuestThreadResumesDue();
    for (i = 0; i < MANY; i++) all = all && ran(&w[i], 1);
    check(all, "... and then each runs once");
    for (i = 0; i < MANY; i++) worker_end(&w[i]);

    /* a thread that resumes a lower one and ends without another wait */
    worker_start(&w[0], -2);
    t = CreateThread(NULL, 0, resumes_too, &w[0], CREATE_SUSPENDED, NULL);
    xbox_GuestThreadInit(t);
    ResumeThread(t);
    must_come(t, "a thread that resumes a lower one ends");
    CloseHandle(t);
    check(ran(&w[0], 1), "what a thread resumed last runs when it ends");
    worker_end(&w[0]);
    /* ... or suspends itself */
    worker_start(&w[0], -2);
    t = CreateThread(NULL, 0, resumes_and_stops, &w[0], CREATE_SUSPENDED, NULL);
    xbox_GuestThreadInit(t);
    ResumeThread(t);
    check(ran(&w[0], 1), "what a thread resumed last runs when it suspends itself");
    must_come_woken(t, t, "a thread that suspended itself ends once it is woken");
    CloseHandle(t);
    worker_end(&w[0]);

    /* it is the two threads' order that counts, not their numbers: 0 is lower than 2 */
    worker_start(&w[0], 0);
    xbox_KeSetBasePriorityThread(GetCurrentThread(), 2);
    xbox_NtResumeThread(w[0].thread, NULL);
    check(ran(&w[0], 0), "a worker of priority 0 waits for a waker of priority 2");
    xbox_GuestThreadResumesDue();
    check(ran(&w[0], 1), "... and runs then");
    xbox_KeSetBasePriorityThread(GetCurrentThread(), 0);
    worker_end(&w[0]);

    /* the title closes the handle between the resume and its next wait */
    t = CreateThread(NULL, 0, says_it_ran, (LPVOID)&started, CREATE_SUSPENDED, NULL);
    xbox_GuestThreadInit(t);
    xbox_GuestThreadHeld(t);
    xbox_KeSetBasePriorityThread(t, -2);
    xbox_NtResumeThread(t, NULL);
    CloseHandle(t);
    Sleep(150);
    check(started == 0, "a thread created suspended and resumed waits for its waker");
    xbox_GuestThreadResumesDue();
    { Patience p = patience(); while (!started && patient(&p, "a thread whose handle is closed runs")) Sleep(10); }
    check(started == 1, "it runs though the title closed its handle");

    /* the host gives a new thread the id of an old one: nothing of the old one is left */
    started = 0;
    t = CreateThread(NULL, 0, counts_its_runs, &w[0], CREATE_SUSPENDED, NULL);
    memset(&w[0], 0, sizeof w[0]);
    w[0].thread = t;
    xbox_GuestThreadInit(t);
    xbox_KeSetBasePriorityThread(t, 2);
    xbox_NtResumeThread(t, NULL);   /* (an early wake, kept for the old thread) */
    xbox_GuestThreadInit(t);
    check(xbox_KeQueryBasePriorityThread(t) == 0, "a used id starts with priority 0");
    ResumeThread(t);
    check(ran(&w[0], 0), "... and with no wake kept from before");
    worker_end(&w[0]);

    /* a thread's own suspend and its sleep give the CPU up, a time that has passed doesn't */
    worker_start(&w[0], -2);
    xbox_NtResumeThread(w[0].thread, NULL);
    {
        LARGE_INTEGER past, soon;
        past.QuadPart = 1;              /* (absolute: long ago) */
        soon.QuadPart = -10000;         /* (relative: 1 ms) */
        xbox_KeDelayExecutionThread(0, FALSE, &past);
        check(ran(&w[0], 0), "a sleep until a time that has passed switches nobody");
        xbox_KeDelayExecutionThread(0, FALSE, &soon);
        check(ran(&w[0], 1), "a sleep gives the lower thread its turn");
    }
    worker_end(&w[0]);
    for (i = 0; i < 400; i++)
        if (xbox_OrdinalMayBlock((uint32_t)i) != (i == 190 || i == 196 || i == 198 || i == 200 || i == 202 || i == 207
                || i == 219 || i == 220 || i == 223 || i == 236 || i == 237 || i == 238 || i == 258))
            check(0, "the kernel calls that give up the CPU: file calls, the yield and the thread's end");
}

/* A thread that says it is over (its place is free) and takes a while to go, as on a busy PC */
static HANDLE s_go_now;
static DWORD WINAPI ends_slowly(LPVOID param)
{
    xbox_GuestThreadDone();
    SetEvent((HANDLE)param);
    WaitForSingleObject(s_go_now, INFINITE);
    return 0;
}

/* A waker that never waits: it resumes the worker and computes */
static volatile LONG s_stop_computing;
static DWORD WINAPI resumes_and_computes(LPVOID param)
{
    Worker *w = (Worker *)param;
    xbox_NtResumeThread(w->thread, NULL);
    SetEvent(s_awake);
    while (!s_stop_computing) Sleep(1);   /* (Sleep: the host's, no wait of the title's) */
    xbox_GuestThreadDone();
    return 0;
}

static HANDLE title_thread(LPTHREAD_START_ROUTINE routine, void *param, LONG priority)
{
    HANDLE t = CreateThread(NULL, 0, routine, param, CREATE_SUSPENDED, NULL);
    xbox_GuestThreadInit(t);
    xbox_KeSetBasePriorityThread(t, priority);
    return t;
}

static void places_and_wakers(void)
{
    enum { PLACES = 128, SLOW = 150 };
    static HANDLE full[PLACES], slow[SLOW];
    static volatile LONG ran_it[PLACES];
    volatile LONG started = 0;
    HANDLE set = CreateEventA(NULL, TRUE, TRUE, NULL), over = CreateEventA(NULL, FALSE, FALSE, NULL), t;
    Worker w;
    ULONG count = 9;
    int i;

    /* an asynchronous read is over at once here, but not on the console: the wait for it is a real one */
    worker_start(&w, -2);
    xbox_NtResumeThread(w.thread, NULL);
    xbox_GuestIoStarted();
    check(ran(&w, 0), "starting an asynchronous read switches nobody");
    check(title_waits(set, 0) == STATUS_SUCCESS && ran(&w, 0), "a poll after it neither");
    check(title_waits(set, 1000) == STATUS_SUCCESS && ran(&w, 1), "the wait for it gives the lower thread its turn");
    xbox_NtResumeThread(w.thread, NULL);
    check(title_waits(set, 1000) == STATUS_SUCCESS && ran(&w, 1), "... and only that one wait");
    xbox_GuestThreadResumesDue();
    check(ran(&w, 2), "... the next real one does again");

    /* a higher thread suspends the waker, which holds a resume back */
    s_stop_computing = 0;
    xbox_KeSetBasePriorityThread(GetCurrentThread(), 2);
    t = title_thread(resumes_and_computes, &w, 0);
    ResumeThread(t);
    must_come(s_awake, "a waker that computes starts");
    check(ran(&w, 2), "a computing waker holds its worker back");
    xbox_NtSuspendThread(t, NULL);
    check(ran(&w, 2), "suspended by a higher thread, that one holds it back");
    xbox_GuestThreadResumesDue();
    check(ran(&w, 3), "... until it waits, not until the waker goes on");
    xbox_NtResumeThread(t, NULL);
    xbox_GuestThreadResumesDue();
    s_stop_computing = 1;
    must_come(t, "a waker that computed ends");
    CloseHandle(t);
    xbox_KeSetBasePriorityThread(GetCurrentThread(), 0);
    worker_end(&w);

    /* threads that are over but not gone yet, and the title still sets their priority */
    s_go_now = CreateEventA(NULL, TRUE, FALSE, NULL);
    for (i = 0; i < SLOW; i++) {
        slow[i] = title_thread(ends_slowly, over, 1);
        ResumeThread(slow[i]);
        must_come(over, "each of 150 threads says that it is over");
        xbox_KeSetBasePriorityThread(slow[i], 2);
        xbox_NtResumeThread(slow[i], NULL);
    }
    worker_start(&w, -2);
    check(xbox_KeQueryBasePriorityThread(w.thread) == -2, "threads that are ending take no place");
    worker_end(&w);
    SetEvent(s_go_now);
    for (i = 0; i < SLOW; i++) {
        must_come(slow[i], "each of 150 threads that end slowly ends");
        CloseHandle(slow[i]);
    }
    CloseHandle(s_go_now);

    /* a thread created suspended while every place is taken, resumed when one is free again */
    for (i = 0; i < PLACES; i++) {
        full[i] = title_thread(says_it_ran, (void *)&ran_it[i], 0);
        xbox_GuestThreadHeld(full[i]);
    }
    t = title_thread(says_it_ran, (void *)&started, 0);
    xbox_GuestThreadHeld(t);
    xbox_NtResumeThread(full[0], NULL);
    must_come(full[0], "the first of the threads created suspended ends");
    xbox_NtResumeThread(t, &count);
    check(count == 1, "resuming a thread created without a place reports 1");
    must_come(t, "a thread created without a place starts");
    check(started == 1, "... and runs once");
    CloseHandle(t);
    for (i = 0; i < PLACES; i++) {
        if (i) {
            /* (the last ones had no place either: this test's own thread has one) */
            xbox_NtResumeThread(full[i], NULL);
            must_come(full[i], "every thread created suspended starts");
        }
        CloseHandle(full[i]);
    }
    CloseHandle(set);
    CloseHandle(over);
}

/* A device whose own thread is late: it has made no pass since the title began to wait, so the pass, and
 * the interrupt that says the request is done, come from the title's wait itself, before it may time out. */
static HANDLE s_done;
static unsigned s_passes;
static int s_pass_made, s_line;
static int s_pass_seen;   /* the late thread has made one pass since the wait began */
static unsigned late_mark(void)
{
    if (s_pass_seen) { s_pass_seen = 0; return s_passes - 1; }
    return s_passes;
}
static int late_catch_up(unsigned mark)
{
    if (mark == s_passes) { s_passes++; s_pass_made++; s_line = 1; }
    return s_line;
}
static void late_isr(void) { s_line = 0; SetEvent(s_done); }
/* (where the kernel mirrors the interrupt level into the title's memory; 0: nowhere, there is none here) */
extern __thread uint32_t g_fs_base;
extern ptrdiff_t g_xbox_mem_offset;
extern __thread uint32_t g_esp;

/* The same with a driver behind it: the interrupt only queues a DPC, as every driver's does, and the DPC
 * says that the request is done, or queues its next stage, for which the device must make another pass. */
#define DPC_OBJECT (XBOX_WORKER_STACK_BASE + 64)
#define TITLE_MEM32(va) (*(uint32_t *)((uintptr_t)g_xbox_mem_offset + (va)))
static int s_stage, s_stages, s_queued;
static int stage_catch_up(unsigned mark)
{
    if (mark == s_passes) {
        s_passes++; s_pass_made++;
        if (s_queued) { s_queued = 0; s_line = 1; }
    }
    return s_line;
}
static void stage_isr(void) { s_line = 0; xbox_DpcQueue(DPC_OBJECT, 0, 0); }
static void late_dpc(void)
{
    g_esp += 20;   /* (its return address and four arguments) */
    if (++s_stage < s_stages) s_queued = 1;
    else SetEvent(s_done);
}

static int request(int stages, int queued)
{
    s_stage = 0; s_stages = stages; s_queued = queued; s_pass_made = 0;
    return title_waits(s_done, 50) == STATUS_SUCCESS;
}

/* A thread is suspended while it lets the device catch up */
static HANDLE s_in_isr, s_never, s_frozen;
static volatile LONG s_slow, s_got_through, s_may_end;
static void slow_isr(void)
{
    s_line = 0;
    if (InterlockedExchange(&s_slow, 0)) { SetEvent(s_in_isr); Sleep(400); }
}
static DWORD WINAPI times_out(LPVOID unused)
{
    (void)unused;
    g_fs_base = 0;   /* (each thread has its own) */
    xbox_DpcMarkGuestThread();
    title_waits(s_never, 20);
    /* (it stays: a host thread that is stopped while it ends keeps the host's lock for ending) */
    while (!s_may_end) Sleep(1);
    xbox_GuestThreadDone();
    return 0;
}
static DWORD WINAPI suspends_it(LPVOID unused)
{
    (void)unused;
    g_fs_base = 0;   /* (each thread has its own) */
    xbox_DpcMarkGuestThread();
    WaitForSingleObject(s_in_isr, INFINITE);
    xbox_NtSuspendThread(s_frozen, NULL);
    title_waits(s_never, 20);
    s_got_through = 1;
    xbox_GuestThreadDone();
    return 0;
}

static void time_outs(void)
{
#ifdef _WIN32
    _putenv_s("RECOMP_DISPATCH_GATE", "1");
#else
    setenv("RECOMP_DISPATCH_GATE", "1", 1);
#endif
    g_fs_base = 0;
    /* (the title's memory, but only where the interrupt's stack is) */
    g_xbox_mem_offset = (ptrdiff_t)(uintptr_t)calloc(XBOX_WORKER_STACK_COUNT, XBOX_WORKER_STACK_SIZE)
                        - (ptrdiff_t)XBOX_WORKER_STACK_BASE;
    xbox_IrqReloadConfig();
    xbox_DpcMarkGuestThread();
    s_done = CreateEventA(NULL, FALSE, FALSE, NULL);
    xbox_IrqSetHandler(XBOX_IRQ_OHCI, late_isr);
    xbox_SetDeviceCatchUp(XBOX_IRQ_OHCI, late_mark, late_catch_up);
    check(title_waits(s_done, 50) == STATUS_SUCCESS && s_pass_made == 1,
          "a wait doesn't time out before the device's answer that was due");
    check(title_waits(s_done, 0) == STATUS_TIMEOUT && s_pass_made == 1, "a poll asks no device");
    s_pass_made = 0;
    s_line = 1;   /* the device is done, only its interrupt is late */
    check(title_waits(s_done, 50) == STATUS_SUCCESS, "nor before an interrupt that was due");

    /* the answer comes from a DPC */
    TITLE_MEM32(DPC_OBJECT + 12) = DPC_ROUTINE;
    g_esp = XBOX_WORKER_STACK_TOP(XBOX_WORKER_STACK_COUNT - 1);
    xbox_IrqSetHandler(XBOX_IRQ_OHCI, stage_isr);
    xbox_SetDeviceCatchUp(XBOX_IRQ_OHCI, late_mark, stage_catch_up);
    check(request(1, 1), "a wait doesn't time out before a DPC that was due");
    check(request(2, 1), "nor before the second stage of a request, which the first one's DPC queues");
    stage_isr();
    s_pass_seen = 1;
    check(request(2, 0), "... also when the device made the first pass in time");
    check(!request(1000, 1) && s_pass_made <= 4, "a driver that always queues more doesn't keep a wait from ending");
    while (s_queued || s_line) request(1, s_queued);   /* (nothing left over) */
    ResetEvent(s_done);

    /* (Linux can't stop another thread: there this one can't fail) */
    s_in_isr = CreateEventA(NULL, FALSE, FALSE, NULL);
    s_never = CreateEventA(NULL, TRUE, FALSE, NULL);
    xbox_IrqSetHandler(XBOX_IRQ_OHCI, slow_isr);
    xbox_SetDeviceCatchUp(XBOX_IRQ_OHCI, late_mark, late_catch_up);
    {
        HANDLE high = title_thread(suspends_it, NULL, 2);
        s_slow = 1;
        s_frozen = title_thread(times_out, NULL, 0);
        ResumeThread(high);
        ResumeThread(s_frozen);
        must_come(high, "a thread suspended while the device catches up doesn't block the others");
        check(s_got_through, "... they get through their wait");
        xbox_KeSetBasePriorityThread(GetCurrentThread(), -2);   /* (so that this resume takes effect at once) */
        xbox_NtResumeThread(s_frozen, NULL);
        xbox_KeSetBasePriorityThread(GetCurrentThread(), 0);
        s_may_end = 1;
        must_come(s_frozen, "... and goes on when it is resumed");
        CloseHandle(high);
        CloseHandle(s_frozen);
    }
    xbox_SetDeviceCatchUp(XBOX_IRQ_OHCI, late_mark, NULL);
    check(title_waits(s_done, 20) == STATUS_TIMEOUT, "a wait for nothing still times out");
    CloseHandle(s_done);
}

#ifndef _WIN32
/* (the program that hosts the runtime defines these: patch 0012; a game's library does in
 * host/family_posix.c) */
DWORD XInputGetState(DWORD i, XINPUT_STATE *s) { (void)i; (void)s; return ERROR_DEVICE_NOT_CONNECTED; }
DWORD XInputSetState(DWORD i, XINPUT_VIBRATION *v) { (void)i; (void)v; return ERROR_DEVICE_NOT_CONNECTED; }
#endif

static void print_line(const char *text) { puts(text); }

int main(int argc, char **argv)
{
    /* (the input layer stays linked in: a game's program reads its controllers through it; on
     * Linux the kernel too, with everything it reaches, as a game's boot links it: batch 11) */
    DWORD (*volatile get)(DWORD, XBOX_INPUT_STATE *) = xbox_InputGetState;
    int seam_failed;
    setvbuf(stdout, NULL, _IONBF, 0);
#ifndef _WIN32
    void (*volatile kernel)(void) = xbox_kernel_init;
    if (!kernel) return 1;
#endif
    if (argc > 1 && strcmp(argv[1], "--frames") == 0) {   /* (a run of its own: it wants no console memory set up) */
#ifdef _WIN32
        finished_frames();
#else
        puts("RecompArch Xbox core: finished pictures: only on Windows");
#endif
        return s_failed;
    }
    if (argc > 1 && strcmp(argv[1], "--kernel") == 0) {
        xk_seam_install();
        xk_seam_table(print_line);
        return 0;
    }
#ifdef _WIN32
    _putenv("RECOMP_KERNEL_LOG_BUDGET=0");   /* (200,000 calls: no line for each) */
#else
    setenv("RECOMP_KERNEL_LOG_BUDGET", "0", 1);
#endif
    printf("RecompArch Xbox core: xboxrecomp libraries linked%s\n", get ? "" : " (no input layer)");
    {
        HANDLE turns = CreateThread(NULL, 0, counts_turns, NULL, 0, NULL);
        SetThreadPriority(turns, THREAD_PRIORITY_LOWEST);
        CloseHandle(turns);
    }
    guest_priorities();
    /* The seam's test before patch 0040's: it sets the console's memory up (kernel_twin.c, console_memory), as a game's
     * boot does before its threads, and checks the windows at 0x80000000 and 0xF0000000. After order_of_threads (300
     * host threads) those windows aren't where they belong, on Windows and Linux alike; time_outs also points
     * g_xbox_mem_offset at memory of its own. */
    seam_failed = kernel_twin_check();
    order_of_threads();
    more_order_of_threads();
    places_and_wakers();
    time_outs();
    printf("RecompArch Xbox core: guest thread priorities %s\n", s_failed ? "FAILED" : "OK");
    if (seam_failed) s_failed = 1;
    printf("RecompArch Xbox core: kernel seam %s\n", s_failed ? "FAILED" : "OK");
    return trapped_registers() | s_failed;
}
