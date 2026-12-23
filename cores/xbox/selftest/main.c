// SPDX-License-Identifier: MIT (cores/xbox/LICENSE)
/* recomparch_xbox_check: shows that the original Xbox core builds (the pinned compiler and the
   xboxrecomp runtime libraries) without any game, and checks the thread priorities of toolkit
   patch 0011 (guest_priorities below) and the seam to our own kernel functions (kernel_twin.c).
   Prints a line a part and exits: 0 when all is well. With --kernel it prints instead which kernel
   functions are RecompArch's own and which xboxrecomp's (RECOMP_XBOX_KERNEL counts).

   (Until batch 8 it also read port 1 through the pad bridge when the bridge started it in a
   game's place; the bridge is retired: games get their controllers from the hub child's host,
   host/family.c, which recomparch_xbox_family_compile builds.) */
#include <stdint.h>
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

/* What a game's recompiled code provides (xboxrecomp.h): none here, so nothing is found */
typedef void (*recomp_func_t)(void);
recomp_func_t recomp_lookup(uint32_t xbox_va) { return kernel_twin_function(xbox_va); }   /* (but for its own test) */
recomp_func_t recomp_lookup_manual(uint32_t xbox_va) { (void)xbox_va; return 0; }

static int s_failed;

static void check(int ok, const char *what)
{
    if (ok) return;
    printf("FAILED: %s\n", what);
    s_failed = 1;
}

/* A worker that parks itself (NtSuspendThread on the current thread) each time it is told to, twice,
 * as a title's loader threads do, and says when it runs again. */
static HANDLE s_go, s_awake;
static DWORD WINAPI parks_itself(LPVOID unused)
{
    int i;
    (void)unused;
    for (i = 0; i < 2; i++) {
        WaitForSingleObject(s_go, INFINITE);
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
    check(WaitForSingleObject(s_awake, 10000) == WAIT_OBJECT_0, "a wake before a worker's first park is kept");
    if (priority > 0) wake(worker);
    else {
        SetEvent(s_go);   /* (no wake: it must park, whatever came before its first park) */
        check(WaitForSingleObject(s_awake, 200) != WAIT_OBJECT_0, "only one wake before the first park is kept");
        while (WaitForSingleObject(s_awake, 10) != WAIT_OBJECT_0) wake(worker);
        WaitForSingleObject(worker, INFINITE);
        CloseHandle(worker);
        worker = CreateThread(NULL, 0, parks_itself, NULL, CREATE_SUSPENDED, NULL);
        xbox_GuestThreadInit(worker);
        xbox_KeSetBasePriorityThread(worker, priority);
        ResumeThread(worker);
        wake(worker);
        SetEvent(s_go);
        WaitForSingleObject(s_awake, 10000);
        wake(worker);   /* it has parked before and is busy now */
    }
    SetEvent(s_go);
    kept = WaitForSingleObject(s_awake, priority > 0 ? 10000 : 200) == WAIT_OBJECT_0;
    if (!kept) {                         /* parked (or about to): woken until it is through */
        while (WaitForSingleObject(s_awake, 10) != WAIT_OBJECT_0) wake(worker);
    }
    WaitForSingleObject(worker, INFINITE);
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
        while (WaitForSingleObject(s_awake, 10) != WAIT_OBJECT_0) wake(worker);
    }
    WaitForSingleObject(worker, INFINITE);
    CloseHandle(worker);
    /* a lower-priority worker runs when its waker waits, not before; an equal one at once */
    for (i = 0; i < 2; i++) {
        worker = CreateThread(NULL, 0, parks_itself, NULL, CREATE_SUSPENDED, NULL);
        xbox_GuestThreadInit(worker);
        xbox_KeSetBasePriorityThread(worker, i ? 0 : -2);
        ResumeThread(worker);
        SetEvent(s_go);
        Sleep(200);   /* (parked by now) */
        xbox_NtResumeThread(worker, NULL);
        check((WaitForSingleObject(s_awake, i ? 10000 : 200) == WAIT_OBJECT_0) == (i == 1),
              i ? "an equal worker is woken at once" : "a lower worker doesn't run before its waker waits");
        xbox_GuestThreadResumesDue();
        if (!i) check(WaitForSingleObject(s_awake, 10000) == WAIT_OBJECT_0, "a lower worker runs once its waker waits");
        SetEvent(s_go);
        while (WaitForSingleObject(s_awake, 10) != WAIT_OBJECT_0) wake(worker);
        WaitForSingleObject(worker, INFINITE);
        CloseHandle(worker);
    }
    /* patch 0002's rule, by the title's own numbers (a host may not grant them) */
    check(early_wake_is_kept(2), "an early wake of a worker that outranks the waker is kept");
    check(!early_wake_is_kept(-2), "an early wake of a busy worker of lower priority is lost, as on the hardware");
}

static void print_line(const char *text) { puts(text); }

int main(int argc, char **argv)
{
    /* (the input layer stays linked in: a game's program reads its controllers through it; on
     * Linux the kernel too, with everything it reaches, as a game's boot links it: batch 11) */
    DWORD (*volatile get)(DWORD, XBOX_INPUT_STATE *) = xbox_InputGetState;
#ifndef _WIN32
    void (*volatile kernel)(void) = xbox_kernel_init;
    if (!kernel) return 1;
#endif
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
    guest_priorities();
    printf("RecompArch Xbox core: guest thread priorities %s\n", s_failed ? "FAILED" : "OK");
    if (kernel_twin_check()) s_failed = 1;
    printf("RecompArch Xbox core: kernel seam %s\n", s_failed ? "FAILED" : "OK");
    return s_failed;
}
