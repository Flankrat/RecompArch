/* SPDX-License-Identifier: MIT
 * Copyright (c) 2026 RecompArch contributors
 *
 * What our kernel functions ask of the PC, beside the console's memory (xk_seam.c) and its settings
 * (xk_console.c): the clock and a thread's floating point state (xk_group2.h), the end of the game and
 * the calls it makes back into it (xk_group4.h), and the picture (xk_group5.h). */
#include "xk_host.h"

#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "kernel/kernel.h"
#include "kernel/xbox_memory_layout.h"
#include "platform/host_time.h"
#include "xk_group2.h"
#include "xk_group3.h"
#include "xk_group5.h"
#include "xk_group6.h"
#include "xk_seam.h"

/* ---- the clock ---- */

static uint64_t s_start_ns; /* the host's counter when the console was "switched on" */

uint64_t xk_clock(void)
{
    return (xbox_HostNowNs() - s_start_ns) / 100u;
}

static uint64_t date_now(void)
{
    FILETIME t;
    GetSystemTimeAsFileTime(&t);
    return (uint64_t)t.dwHighDateTime << 32 | t.dwLowDateTime;
}

/* The distance is measured again once a second, so a change of the PC's date is followed, but only taken
 * over when it is off by more than DATE_SLACK: the two clocks can't be read in the same instant, and the
 * PC's date moves in steps of up to 16 ms, so every measurement gives another number and the date would
 * tremble. No lock: two threads may both measure, and either result is right. */
#define DATE_SLACK 200000 /* 20 ms */
static _Atomic int64_t s_date_distance;
static _Atomic uint64_t s_date_measured;

int64_t xk_clock_to_date(void)
{
    uint64_t now = xk_clock(), measured = atomic_load(&s_date_measured);
    int64_t distance = atomic_load(&s_date_distance);
    if (now - measured >= 10000000u && atomic_compare_exchange_strong(&s_date_measured, &measured, now)) {
        uint64_t before = xk_clock();
        int64_t fresh = (int64_t)(date_now() - before);
        /* (interrupted between the two readings: try again a second later) */
        if (xk_clock() - before < 10000u && (fresh - distance > DATE_SLACK || distance - fresh > DATE_SLACK)) {
            atomic_store(&s_date_distance, fresh);
            distance = fresh;
        }
    }
    return distance;
}

void xk_relax(void)
{
#if defined(__x86_64__) || defined(__i386__)
    __builtin_ia32_pause();
#elif defined(__aarch64__)
    __asm__ volatile("yield");
#endif
}

static DWORD WINAPI clock_thread(LPVOID unused)
{
    (void)unused;
    xbox_HostTimerThreadInit();
    for (;;) {
        xk_group2_clock_step();
        xbox_HostSleepNs(1000000u);
    }
}

/* ---- a thread's floating point state ---- */

extern RECOMP_TLS int g_fp_top, g_fp_cmp;
extern RECOMP_TLS double g_fp_stack[8];
extern RECOMP_TLS uint16_t g_fp_control_word, g_fp_cc;
extern RECOMP_TLS uint32_t g_mxcsr;
extern RECOMP_TLS RecompXmm g_xmm0, g_xmm1, g_xmm2, g_xmm3, g_xmm4, g_xmm5, g_xmm6, g_xmm7;
extern RECOMP_TLS RecompMmx g_mm0, g_mm1, g_mm2, g_mm3, g_mm4, g_mm5, g_mm6, g_mm7;

/* Where things stand in the 512 bytes. The words and the XMM registers lie where FXSAVE puts them. Nobody
 * but xk_fp_write reads the rest, so it is kept as the recompiled code has it, to come back bit for bit:
 * an x87 register as a double (by its place in g_fp_stack), and, in bytes FXSAVE leaves unused, the MMX
 * registers, which are separate here, and the kept result of the last comparison. An image of zeros with
 * its two control words is a fresh state in this layout as well. */
enum { AT_CONTROL = 0, AT_STATUS = 2, AT_IN_USE = 4, AT_MXCSR = 24, AT_X87 = 32, AT_XMM = 160, AT_MMX = 288, AT_COMPARED = 352 };

void xk_fp_read(uint8_t image[512])
{
    const RecompXmm xmm[8] = { g_xmm0, g_xmm1, g_xmm2, g_xmm3, g_xmm4, g_xmm5, g_xmm6, g_xmm7 };
    const RecompMmx mmx[8] = { g_mm0, g_mm1, g_mm2, g_mm3, g_mm4, g_mm5, g_mm6, g_mm7 };
    const uint16_t status = (uint16_t)((g_fp_top & 7) << 11 | (g_fp_cc & 0x4700));
    const int32_t compared = g_fp_cmp;
    unsigned i;
    memset(image, 0, 512);
    memcpy(image + AT_CONTROL, &g_fp_control_word, 2);
    memcpy(image + AT_STATUS, &status, 2);
    image[AT_IN_USE] = 0xFF; /* (which registers are empty isn't kept) */
    memcpy(image + AT_MXCSR, &g_mxcsr, 4);
    for (i = 0; i < 8; i++) memcpy(image + AT_X87 + 16 * i, &g_fp_stack[i], 8);
    memcpy(image + AT_XMM, xmm, 128);
    memcpy(image + AT_MMX, mmx, 64);
    memcpy(image + AT_COMPARED, &compared, 4);
}

void xk_fp_write(const uint8_t image[512])
{
    RecompXmm xmm[8];
    RecompMmx mmx[8];
    uint16_t status;
    int32_t compared;
    unsigned i;
    memcpy(&g_fp_control_word, image + AT_CONTROL, 2);
    memcpy(&status, image + AT_STATUS, 2);
    g_fp_top = status >> 11 & 7;
    g_fp_cc = status & 0x4700;
    memcpy(&g_mxcsr, image + AT_MXCSR, 4);
    for (i = 0; i < 8; i++) memcpy(&g_fp_stack[i], image + AT_X87 + 16 * i, 8);
    memcpy(xmm, image + AT_XMM, 128);
    g_xmm0 = xmm[0]; g_xmm1 = xmm[1]; g_xmm2 = xmm[2]; g_xmm3 = xmm[3];
    g_xmm4 = xmm[4]; g_xmm5 = xmm[5]; g_xmm6 = xmm[6]; g_xmm7 = xmm[7];
    memcpy(mmx, image + AT_MMX, 64);
    g_mm0 = mmx[0]; g_mm1 = mmx[1]; g_mm2 = mmx[2]; g_mm3 = mmx[3];
    g_mm4 = mmx[4]; g_mm5 = mmx[5]; g_mm6 = mmx[6]; g_mm7 = mmx[7];
    memcpy(&compared, image + AT_COMPARED, 4);
    g_fp_cmp = compared;
}

/* ---- the end of the game (xk_group4.h) ---- */

extern RECOMP_TLS uint32_t g_eax, g_ecx, g_edx, g_ebx, g_esi, g_edi, g_esp, g_seh_ebp;
extern ptrdiff_t g_xbox_mem_offset;
typedef void (*recomp_func_t)(void);
recomp_func_t recomp_lookup(uint32_t xbox_va); /* the game's compiled functions */
recomp_func_t recomp_lookup_manual(uint32_t xbox_va);
void xbox_missing_summary(const char *why);

static void (*s_on_end)(void);
static void (*s_test_leave)(const XkEnd *end, int code);
static void (*s_test_text)(const char *text, uint32_t bytes);
static atomic_flag s_left = ATOMIC_FLAG_INIT; /* the process is on its way out */

void xk_host_on_end(void (*last_words)(void)) { s_on_end = last_words; }

void xk_host_test(void (*leave)(const XkEnd *end, int code), void (*text)(const char *text, uint32_t bytes))
{
    s_test_leave = leave;
    s_test_text = text;
}

/* The process ends here and at once, as with xboxrecomp's HalReturnToFirmware: threads of the game are
 * still running, so nothing is cleaned up that they may be using. On Linux that means _Exit: exit would
 * run every library's clean-up beside them. */
static _Noreturn void leave(const XkEnd *end, int code)
{
    xk_host_finish();
    xk_seam_flush(); /* (also when xk_host_finish had been called before) */
    xbox_missing_summary("firmware");
    fflush(stderr);
    if (s_on_end) s_on_end();
    if (s_test_leave) s_test_leave(end, code);
#ifdef _WIN32
    ExitProcess((UINT)code);
#endif
    _Exit(code);
}

_Noreturn void xk_end(const XkEnd *end)
{
    static const char *const kinds[] = { "stops", "wants to be started again", "wants to start another program of its disc",
                                         "goes to the console's menu", "switches the console off", "stopped itself after a fault" };
    if (atomic_flag_test_and_set(&s_left)) xk_wait_for_end();
    /* (starting again and starting another program need the hub and aren't there yet: both end the game, as
     * xboxrecomp's function does) */
    xk_seam_flush(); /* (our lines from before the end come before it in the log) */
    fprintf(stderr, "[EXIT] the game %s (kind %u, code 0x%08X)%s%s\n", end->kind < 6 ? kinds[end->kind] : "ends",
            (unsigned)end->kind, (unsigned)end->code, end->path[0] ? ": " : "", end->path);
    if (end->page)
        fprintf(stderr, "[EXIT] launch page: type %u, title 0x%08X\n", (unsigned)end->page_kind, (unsigned)end->page_program);
    leave(end, end->kind == XK_END_FAULT ? 1 : 0);
}

_Noreturn void xk_wait_for_end(void)
{
    /* what this thread holds would keep the ending one waiting */
    if (xbox_IrqlCurrent() > 0) xbox_KfLowerIrql(0);
    xbox_GuestCpuRelease(XBOX_GUEST_CPU_EXIT, 0);
    for (;;) Sleep(1000);
}

/* The functions a game wants called before the end are mostly its libraries', and wait for chips that are
 * only imitated here */
#define END_WITHIN_MS 5000
static DWORD WINAPI end_limit(LPVOID kind)
{
    static XkEnd end = { .path = "" };
    Sleep(END_WITHIN_MS);
    if (atomic_flag_test_and_set(&s_left)) return 0;
    end.kind = (uint32_t)(uintptr_t)kind;
    fprintf(stderr, "[EXIT] the game's own shutdown functions didn't come back within %d seconds\n", END_WITHIN_MS / 1000);
    leave(&end, 0);
}

void xk_ending(uint32_t kind)
{
    HANDLE limit = CreateThread(NULL, 0, end_limit, (LPVOID)(uintptr_t)kind, 0, NULL);
    if (limit) CloseHandle(limit);
}

/* (xboxrecomp runs interrupt code on threads of its own, so those have numbers of their own as well) */
uint32_t xk_this_thread(void)
{
    return (uint32_t)GetCurrentThreadId();
}

void xk_call_game(uint32_t function, uint32_t argument)
{
    const uint32_t eax = g_eax, ecx = g_ecx, edx = g_edx, ebx = g_ebx, esi = g_esi, edi = g_edi, esp = g_esp, ebp = g_seh_ebp;
    recomp_func_t f = recomp_lookup(function);
    int took;
    if (!f) f = recomp_lookup_manual(function);
    if (!f) {
        xk_note("the game's function 0x%08X, to be called at the end, isn't compiled code", (unsigned)function);
        return;
    }
    memcpy((void *)((uintptr_t)(g_esp - 4) + g_xbox_mem_offset), &argument, 4);
    g_esp -= 8;
    memset((void *)((uintptr_t)g_esp + g_xbox_mem_offset), 0, 4); /* (the return address) */
    took = xbox_GuestCpuEnterCallback(); /* a kernel call has let go of the console's processor */
    f();
    xbox_GuestCpuLeaveCallback(took);
    g_eax = eax; g_ecx = ecx; g_edx = edx; g_ebx = ebx; g_esi = esi; g_edi = edi; g_esp = esp; g_seh_ebp = ebp;
}

/* Nothing is carried over from the program before yet. RECOMP_CMDLINE, a developer's switch, has the
 * toolkit make a page: that one counts. */
int xk_launch_kept(uint8_t page[4096])
{
    const uint8_t *place = xk_mem(XBOX_KERNEL_DATA_BASE + KDATA_LAUNCH_DATA_PAGE, 4), *kept;
    uint32_t address = 0;
    if (place) memcpy(&address, place, 4);
    kept = address ? xk_mem(address, 4096) : NULL;
    if (kept) memcpy(page, kept, 4096);
    return kept != NULL;
}

uint32_t xk_launch_new_page(void)
{
    return xbox_ContiguousAlloc(4096, 4096);
}

/* RECOMP_XBOX_KERNEL_TEXT=1: a program's DbgPrint texts go into the log. For our own test programs; a
 * game's texts may hold anything. */
int xk_debug_text_wanted(void)
{
    static atomic_int wanted; /* 0: not asked yet, 1 no, 2 yes */
    if (!atomic_load(&wanted)) {
        const char *text = getenv("RECOMP_XBOX_KERNEL_TEXT");
        atomic_store(&wanted, text && *text == '1' ? 2 : 1);
    }
    return atomic_load(&wanted) == 2 || s_test_text;
}

void xk_debug_text(const char *text, uint32_t bytes)
{
    if (s_test_text) s_test_text(text, bytes);
    else fprintf(stderr, "[TEXT] %.*s\n", (int)bytes, text);
}

/* ---- the picture (xk_group5.h) ---- */

void xbox_FramebufferWindowSet(uint32_t address, uint32_t pitch);
void xbox_FramebufferWindowStart(void);

/* What xboxrecomp does with a display mode, known to our table or not: a picture has to appear for every
 * game. The address comes as the graphics chip has it; the memory games draw in shows at 0x80000000. */
void xk_show_mode(const XkVideoMode *mode)
{
    uint32_t picture = mode->picture;
    if (picture && picture < XBOX_CONTIG_SIZE) picture += XBOX_CONTIG_BASE;
    fprintf(stderr, "  [AV] SetDisplayMode mode=0x%08X format=0x%08X pitch=%u fb=0x%08X\n", (unsigned)mode->number,
            (unsigned)mode->format, (unsigned)mode->pitch, (unsigned)mode->picture);
    xbox_FramebufferWindowSet(picture, mode->pitch);
    xbox_FramebufferWindowStart();
    xbox_SetDisplayFramebuffer(picture, mode->pitch);
    xbox_AvSetDisplayMode(NULL, 0, mode->number, mode->format, mode->pitch, mode->picture); /* (it keeps the mode) */
}

/* Not acted on yet, as before: a dark picture and the television's soft filter would be new to players */
void xk_show_picture(int on) { (void)on; }
void xk_show_filter(uint32_t option, uint32_t value) { (void)option; (void)value; }
void xk_pci_written(uint32_t bus, uint32_t device, uint32_t function, uint32_t first, uint32_t bytes)
{
    (void)bus; (void)device; (void)function; (void)first; (void)bytes;
}

/* What a game was told before: North America, the HDTV cable, 60 pictures a second. Of the player's video
 * settings only the 60 Hz one goes in: with the wide one a game may choose modes our table hasn't got. The
 * two exports that say region and cable by themselves (24, 356) keep their 0 for now, see xk_console.c. */
void xk_video_settings(uint32_t *region, uint32_t *flags, uint32_t *cable)
{
    enum { NORTH_AMERICA = 0x00400100, SIXTY = 0x00400000, VIDEO_FLAGS = 0x94 };
    uint8_t settings[256];
    xk_settings_read(settings);
    memcpy(flags, settings + VIDEO_FLAGS, 4);
    *flags &= SIXTY;
    *region = NORTH_AMERICA;
    *cable = 1;
}

/* ---- the console's memory (xk_group6.h): not there yet ----
 * Group 6 shows pages of RAM below 0x80000000 one by one. The toolkit keeps the low 64 MB and the window at
 * 0x80000000 as two separate stores, with 28 mirrors of the first above it, so nothing can be shown page by
 * page yet. Until that layout is there (one store; lanes' FITTER-MEMORY.md), xk_seam.c lists group 6 as
 * waiting, nobody calls xk_group6_start, and showing answers "can't be done". xk_ram already gives the RAM as
 * the window at 0x80000000 shows it, and the two locks are real. */
extern ptrdiff_t g_xbox_mem_offset;
#define RAM_BYTES (64u << 20)

void *xk_ram(uint32_t physical, uint32_t bytes)
{
    if (!bytes || physical >= RAM_BYTES || bytes > RAM_BYTES - physical || !xbox_ContigWindowMapped()) return NULL;
    return (void *)((uintptr_t)(0x80000000u + physical) + g_xbox_mem_offset);
}

int xk_pages_show(uint32_t address, uint32_t physical, uint32_t bytes)
{
    (void)address, (void)physical, (void)bytes;
    return 0; /* (the group undoes and answers "not enough memory") */
}

void xk_pages_hide(uint32_t address, uint32_t bytes) { (void)address, (void)bytes; }
void xk_pages_rights(uint32_t address, uint32_t bytes, uint32_t rights) { (void)address, (void)bytes, (void)rights; }

/* Held briefly and never twice by one thread (xk_group6.h). Plain spin locks for now, unused until group 6
 * can be started. Open for then: xk_group6.h asks the program to see that interrupt code can't get stuck in
 * the first lock; if the toolkit runs interrupt code on top of a thread that holds it, this must change. */
static atomic_flag s_memory_lock = ATOMIC_FLAG_INIT, s_memory_work = ATOMIC_FLAG_INIT;
void xk_memory_lock(void) { while (atomic_flag_test_and_set_explicit(&s_memory_lock, memory_order_acquire)) xk_relax(); }
void xk_memory_unlock(void) { atomic_flag_clear_explicit(&s_memory_lock, memory_order_release); }
void xk_memory_work_begin(void) { while (atomic_flag_test_and_set_explicit(&s_memory_work, memory_order_acquire)) xk_relax(); }
void xk_memory_work_end(void) { atomic_flag_clear_explicit(&s_memory_work, memory_order_release); }

/* ---- start and end ---- */

void xk_host_install(void)
{
    if (s_start_ns) return;
    s_start_ns = xbox_HostNowNs() - 1; /* (0 means: not yet) */
    atomic_store(&s_date_distance, (int64_t)(date_now() - xk_clock()));
    xk_group5_start(0);
}

void xk_host_start(void)
{
    static int started;
    if (started++) return;
    if (xk_seam_is_ours(156)) {
        HANDLE clock = CreateThread(NULL, 0, clock_thread, NULL, 0, NULL);
        if (clock) CloseHandle(clock);
        else xk_note("KeTickCount: no thread for it; it only moves when a clock function is called");
    }
}

void xk_host_finish(void)
{
    static atomic_flag finished = ATOMIC_FLAG_INIT;
    if (atomic_flag_test_and_set(&finished)) return;
    xk_group2_note_counts();
    xk_group4_note_counts();
    xk_group5_note_counts();
    xk_seam_calls();
    xk_seam_flush(); /* (the lines still waiting in the ring) */
}
