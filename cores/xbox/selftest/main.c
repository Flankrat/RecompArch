// SPDX-License-Identifier: MIT (cores/xbox/LICENSE)
/* recomparch_xbox_check: shows that the original Xbox core builds (the pinned compiler and the
   xboxrecomp runtime libraries) without any game, and checks the thread priorities of toolkit
   patch 0011 (guest_priorities below) and, on Windows, when patch 0022 shows a finished picture
   (finished_frames). Prints a line a part and exits: 0 when all is well.

   (Until batch 8 it also read port 1 through the pad bridge when the bridge started it in a
   game's place; the bridge is retired: games get their controllers from the hub child's host,
   host/family.c, which recomparch_xbox_family_compile builds.) */
#include <stdint.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#ifdef _WIN32
#include <windows.h>
#endif

#include "xinput_xbox.h"
#include "kernel/kernel.h"

/* What a game's recompiled code provides (xboxrecomp.h): none here, so nothing is found */
typedef void (*recomp_func_t)(void);
recomp_func_t recomp_lookup(uint32_t xbox_va) { (void)xbox_va; return 0; }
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
    int i, k, came = 0;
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
    for (i = 1; i <= PICTURES; i++) {
        for (k = 0; k < 640 * 480; k++) fb[k] = 0xFF000000u | (uint32_t)i;
        done[i] = ticks();
        xbox_FramebufferWindowPresent((uint32_t)(uintptr_t)fb, 640 * 4);
        Sleep(21);
    }
    Sleep(200);
    for (i = 1; i <= PICTURES; i++)
        if (s_came[i]) late[came++] = 1000.0 * (double)(s_came[i] - done[i]) / (double)hz.QuadPart;
    qsort(late, (size_t)came, sizeof late[0], by_size);
    printf("RecompArch Xbox core: %d of %d finished pictures shown, half of them within %.1f ms\n", came, PICTURES, came ? late[came / 2] : 0.0);
    check(came >= PICTURES - 3, "nearly every finished picture is shown (patch 0022)");
    check(came && late[came / 2] < 5.0, "a finished picture is shown at once (patch 0022)");
}
#endif

int main(void)
{
    /* (the input layer stays linked in: a game's program reads its controllers through it; on
     * Linux the kernel too, with everything it reaches, as a game's boot links it: batch 11) */
    DWORD (*volatile get)(DWORD, XBOX_INPUT_STATE *) = xbox_InputGetState;
#ifndef _WIN32
    void (*volatile kernel)(void) = xbox_kernel_init;
    if (!kernel) return 1;
#endif
    printf("RecompArch Xbox core: xboxrecomp libraries linked%s\n", get ? "" : " (no input layer)");
    guest_priorities();
    printf("RecompArch Xbox core: guest thread priorities %s\n", s_failed ? "FAILED" : "OK");
#ifdef _WIN32
    finished_frames();
#endif
    return s_failed;
}
