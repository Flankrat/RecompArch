/* SPDX-License-Identifier: MIT
 * Copyright (c) 2026 RecompArch contributors
 *
 * Tests for xk_group6.c: every rule of NOTE.md, every table of INTERFACE.md, a random run against a second, simple model,
 * and several threads. Build both files with -DXK_GROUP6_CHECK.
 *
 *   xk_group6_test                      rules and tables, 60,000 random calls, threads
 *   xk_group6_test rules
 *   xk_group6_test random [calls] [seed]   that many calls for each of the three units
 *   xk_group6_test threads [calls]         that many calls for each of eight threads
 *   xk_group6_test speed
 * Exit code 0 only if everything passed. */
#ifndef _WIN32
#define _POSIX_C_SOURCE 200809L
#endif
#include "xk_group6.h"

#include <stdarg.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN /* windows.h would define the word small otherwise */
#include <windows.h>
typedef CRITICAL_SECTION Mutex;
static void mutex_make(Mutex *m) { InitializeCriticalSection(m); }
static void mutex_lock(Mutex *m) { EnterCriticalSection(m); }
static void mutex_unlock(Mutex *m) { LeaveCriticalSection(m); }
typedef HANDLE Thread;
typedef struct { void (*run)(void *); void *with; } Begin;
static DWORD WINAPI begin_thread(LPVOID p) { Begin b = *(Begin *)p; free(p); b.run(b.with); return 0; }
static Thread thread_start(void (*run)(void *), void *with)
{
    Begin *b = malloc(sizeof *b);
    if (!b) exit(2);
    b->run = run; b->with = with;
    return CreateThread(NULL, 0, begin_thread, b, 0, NULL);
}
static void thread_join(Thread t) { WaitForSingleObject(t, INFINITE); CloseHandle(t); }
#else
#include <pthread.h>
typedef pthread_mutex_t Mutex;
static void mutex_make(Mutex *m) { pthread_mutex_init(m, NULL); }
static void mutex_lock(Mutex *m) { pthread_mutex_lock(m); }
static void mutex_unlock(Mutex *m) { pthread_mutex_unlock(m); }
typedef pthread_t Thread;
typedef struct { void (*run)(void *); void *with; } Begin;
static void *begin_thread(void *p) { Begin b = *(Begin *)p; free(p); b.run(b.with); return NULL; }
static Thread thread_start(void (*run)(void *), void *with)
{
    Thread t;
    Begin *b = malloc(sizeof *b);
    if (!b) exit(2);
    b->run = run; b->with = with;
    if (pthread_create(&t, NULL, begin_thread, b)) exit(2);
    return t;
}
static void thread_join(Thread t) { pthread_join(t, NULL); }
#endif

#define PAGE 4096u
#define RAM  0x04000000u
#define PAGES 16384u
#define LOW  0x80000u
#define W    0x80000000u

/* ---- Results ---- */

static atomic_uint failures;
static unsigned rule_checks[66], table_checks;
static unsigned unit_now;

static void fail(const char *what, int line, const char *format, ...)
{
    va_list list;
    if (atomic_fetch_add(&failures, 1) >= 25) return;
    printf("FAILED %s (test line %d, unit %u): ", what, line, unit_now);
    va_start(list, format);
    vprintf(format, list);
    va_end(list);
    printf("\n");
    fflush(stdout);
}

#define R(rule, condition) do { rule_checks[rule]++; if (!(condition)) fail("R" #rule, __LINE__, "%s", #condition); } while (0)
#define T(table, condition) do { table_checks++; if (!(condition)) fail(table, __LINE__, "%s", #condition); } while (0)
#define SAME(what, got, want) do { const uint32_t got_ = (got), want_ = (want); \
    if (got_ != want_) fail(what, __LINE__, "%s: 0x%08X, wanted 0x%08X", #got, (unsigned)got_, (unsigned)want_); } while (0)

/* ---- The program's side ---- */

#define GUARD 65536u
static unsigned char *ram_block, *ram;
static _Atomic uint32_t shown[LOW];         /* RAM page + 1 */
static _Atomic uint16_t low_rights[LOW], window_rights[PAGES];
static uint32_t shown_at[PAGES], shown_total;
static uint32_t host_unit = 1, shown_unit = 1; /* a new start may bring another unit; what is shown goes away in the old one */
static Mutex memory_mutex, note_mutex;
static _Thread_local int in_lock;
static atomic_uint lock_count;
static unsigned show_calls, hide_calls, rights_calls;
static int fail_show = -1, show_failed;     /* fail_show: so many more work, then one fails */
static char note_last[512], *note_all;
static size_t note_length;
static unsigned note_lines;

/* Round 2: every stretch of the short lock is timed and its calls of show, hide and rights counted; the longest is kept
 * (written only by the thread that holds the lock). The second lock (R63) has its own checks. */
static Mutex work_mutex;
static _Thread_local int in_work;
static double stretch_from, stretch_longest;
static unsigned stretch_calls, stretch_calls_most;
/* Round 2, third writer. between: a function of the test that the stand-in calls on the same thread each time the short lock
 * was given back, like interrupt code would (only on the thread that set between_here). fail_show_stretch: armed with k, the
 * first show in the k-th stretch from now on fails. stretches: lock takes, counted for that. */
static void (*between)(void);
static _Thread_local int between_here, in_between;
static unsigned stretches, fail_show_stretch;
#define STRETCH_CALLS_MOST 16u /* R60 */
static int starting; /* start and restart are not bound by R60 */
/* Round 3 (R60). notes_most: the most page notes one stretch looked at or wrote (xk_group6_notes()). zero_watch: while it is on,
 * every stretch counts the RAM pages that became all zeros during it; more than 16 (65536 bytes) fail R60. in_quick: set by run()
 * around 15, 17, 23, 173, 175 and 176, which must never take the second lock (R63). */
#define STRETCH_NOTES_MOST 16384u
static uint32_t notes_most;
static uint32_t notes_last; /* round 4: the page notes of the stretch that was given back last */
static int zero_watch;
static uint32_t zero_at;
static unsigned zero_most;
static _Thread_local int in_quick;
static unsigned char all_zero[4096];
static uint32_t zero_pages(void)
{
    uint32_t count = 0;
    for (uint32_t page = 0; page < PAGES; page++) count += memcmp(ram + (size_t)page * 4096u, all_zero, 4096u) == 0;
    return count;
}
static void stretch_call(const char *what)
{
    stretch_calls++;
    if (stretch_calls > STRETCH_CALLS_MOST && !starting) fail("R60", __LINE__, "%u calls of show, hide and rights in one stretch (%s)", stretch_calls, what);
}
/* R61: below the window one call of hide or rights covers only RAM that are neighbours. */
static void neighbours_only(const char *what, uint32_t address, uint32_t bytes)
{
    for (uint32_t page = address / PAGE + 1u; page < address / PAGE + bytes / PAGE && page < LOW; page++)
        if (shown[page] && shown[page - 1u] && shown[page] != shown[page - 1u] + 1u)
            fail("R61", __LINE__, "%s(0x%X, 0x%X) reaches over RAM that isn't neighbouring at 0x%X", what, (unsigned)address, (unsigned)bytes, (unsigned)(page * PAGE));
}
static double clock_now(void)
{
    struct timespec t;
    timespec_get(&t, TIME_UTC);
    return (double)t.tv_sec + (double)t.tv_nsec / 1e9;
}

void xk_memory_work_begin(void)
{
    if (in_quick) fail("R63", __LINE__, "second lock taken inside 15, 17, 23, 173, 175 or 176");
    if (in_work) { fail("R63", __LINE__, "second lock taken twice by one thread"); exit(1); }
    if (in_lock) fail("R63", __LINE__, "second lock taken inside the short one");
    mutex_lock(&work_mutex);
    in_work = 1;
}

void xk_memory_work_end(void)
{
    if (!in_work) fail("R63", __LINE__, "second lock given back without having it");
    if (in_lock) fail("R63", __LINE__, "second lock given back inside the short one");
    in_work = 0;
    mutex_unlock(&work_mutex);
}

void xk_memory_lock(void)
{
    if (in_lock) { fail("Lock", __LINE__, "taken twice by one thread"); exit(1); }
    mutex_lock(&memory_mutex);
    in_lock = 1;
    atomic_fetch_add(&lock_count, 1);
    stretch_from = clock_now();
    stretch_calls = 0;
    if (between_here) stretches++;
    if (zero_watch) zero_at = zero_pages();
    (void)xk_group6_notes(); /* what the checks of the test touched outside the lock doesn't count */
}

void xk_memory_unlock(void)
{
    const double held = clock_now() - stretch_from;
    if (!in_lock) fail("Lock", __LINE__, "given back without having it");
    if (held > stretch_longest) stretch_longest = held;
    if (stretch_calls > stretch_calls_most) stretch_calls_most = stretch_calls;
    {
        const uint32_t notes = xk_group6_notes();
        if (notes > notes_most) notes_most = notes;
        notes_last = notes;
        if (notes > STRETCH_NOTES_MOST && !starting) { fail("R60", __LINE__, "%u page notes in one stretch", (unsigned)notes); if (getenv("XK_ABORT_R60")) abort(); }
    }
    if (zero_watch) {
        const uint32_t now = zero_pages(), made = now > zero_at ? now - zero_at : 0u;
        if (made > zero_most) zero_most = made;
        if (made > 16u && !starting) fail("R60", __LINE__, "%u pages of zeros written in one stretch", (unsigned)made);
    }
    in_lock = 0;
    mutex_unlock(&memory_mutex);
    if (between && between_here && !in_between) {
        in_between = 1;
        between();
        in_between = 0;
    }
}

void xk_note(const char *format, ...)
{
    va_list list;
    if (in_lock) fail("Lock", __LINE__, "xk_note inside the lock");
    mutex_lock(&note_mutex);
    va_start(list, format);
    vsnprintf(note_last, sizeof note_last, format, list);
    va_end(list);
    note_lines++;
    if (note_all && note_length + strlen(note_last) + 2 < 1000000) {
        strcpy(note_all + note_length, note_last);
        note_length += strlen(note_last);
        note_all[note_length++] = '\n';
        note_all[note_length] = 0;
    }
    mutex_unlock(&note_mutex);
}

void *xk_ram(uint32_t physical, uint32_t bytes)
{
    if (!in_lock) fail("Host", __LINE__, "xk_ram outside the lock");
    if (!bytes || physical >= RAM || bytes > RAM - physical) {
        fail("Host", __LINE__, "xk_ram(0x%X, 0x%X)", (unsigned)physical, (unsigned)bytes);
        return NULL;
    }
    return ram + physical;
}

static int whole(uint32_t address, uint32_t bytes, uint32_t unit)
{
    return bytes && address % (unit * PAGE) == 0 && bytes % (unit * PAGE) == 0 && (uint64_t)address + bytes <= 0x100000000u;
}

int xk_pages_show(uint32_t address, uint32_t physical, uint32_t bytes)
{
    show_calls++;
    stretch_call("show");
    if (!in_lock || !whole(address, bytes, host_unit) || !whole(physical, bytes, host_unit) || (uint64_t)address + bytes > W ||
        (uint64_t)physical + bytes > RAM) {
        fail("R4", __LINE__, "show(0x%X, 0x%X, 0x%X)", (unsigned)address, (unsigned)physical, (unsigned)bytes);
        return 0;
    }
    if (fail_show_stretch && between_here && stretches >= fail_show_stretch) {
        fail_show_stretch = 0;
        show_failed = 1;
        return 0;
    }
    if (fail_show == 0) {
        fail_show = -1;
        show_failed = 1;
        return 0;
    }
    if (fail_show > 0) fail_show--;
    for (uint32_t i = 0; i < bytes / PAGE; i++) {
        const uint32_t page = address / PAGE + i, behind = physical / PAGE + i;
        if (shown[page]) fail("R4", __LINE__, "0x%X shown twice", (unsigned)(page * PAGE));
        if (shown_at[behind]) fail("R1", __LINE__, "RAM 0x%X behind two addresses", (unsigned)(behind * PAGE));
        if (window_rights[behind]) fail("R1", __LINE__, "RAM 0x%X shown and in the window", (unsigned)(behind * PAGE));
        shown[page] = behind + 1;
        shown_at[behind] = page + 1;
    }
    shown_total += bytes / PAGE;
    shown_unit = host_unit;
    return 1;
}

void xk_pages_hide(uint32_t address, uint32_t bytes)
{
    hide_calls++;
    stretch_call("hide");
    neighbours_only("hide", address, bytes);
    if (!in_lock || !whole(address, bytes, shown_unit) || (uint64_t)address + bytes > W) {
        fail("R4", __LINE__, "hide(0x%X, 0x%X)", (unsigned)address, (unsigned)bytes);
        return;
    }
    for (uint32_t page = address / PAGE; page < address / PAGE + bytes / PAGE; page++) {
        if (!shown[page]) { fail("R4", __LINE__, "0x%X hidden but not shown", (unsigned)(page * PAGE)); continue; }
        if (low_rights[page]) fail("R4", __LINE__, "0x%X hidden with rights", (unsigned)(page * PAGE));
        shown_at[shown[page] - 1] = 0;
        shown[page] = 0;
        shown_total--;
    }
}

void xk_pages_rights(uint32_t address, uint32_t bytes, uint32_t rights)
{
    rights_calls++;
    stretch_call("rights");
    if (address / PAGE < LOW) neighbours_only("rights", address, bytes);
    if (!in_lock || !whole(address, bytes, 1) || rights > 0x777) {
        fail("R4", __LINE__, "rights(0x%X, 0x%X, 0x%X)", (unsigned)address, (unsigned)bytes, (unsigned)rights);
        return;
    }
    for (uint32_t page = address / PAGE; page < address / PAGE + bytes / PAGE; page++) {
        if (page < LOW) {
            if (!shown[page]) fail("R4", __LINE__, "rights for 0x%X, where nothing is", (unsigned)(page * PAGE));
            low_rights[page] = (uint16_t)rights;
        } else if (page < LOW + PAGES) {
            if (shown_at[page - LOW]) fail("R1", __LINE__, "window rights for 0x%X, which stands behind an address", (unsigned)(page * PAGE));
            window_rights[page - LOW] = (uint16_t)rights;
        } else {
            fail("R4", __LINE__, "rights for 0x%X", (unsigned)(page * PAGE));
        }
    }
}

static unsigned char *host(uint32_t address) /* NULL: nothing there */
{
    const uint32_t page = address / PAGE;
    if (page < LOW) return shown[page] && low_rights[page] ? ram + (shown[page] - 1) * PAGE + address % PAGE : NULL;
    return page < LOW + PAGES && window_rights[page - LOW] ? ram + (address - W) : NULL;
}

void *xk_mem(uint32_t address, uint32_t bytes)
{
    unsigned char *first = host(address);
    if (in_lock) fail("Lock", __LINE__, "xk_mem inside the lock");
    if (!bytes || !first || (uint64_t)address + bytes > 0x100000000u) return NULL;
    for (uint32_t at = PAGE - address % PAGE; at < bytes; at += PAGE)
        if (host(address + at) != first + at) return NULL;
    if (host(address + bytes - 1) != first + bytes - 1) return NULL;
    return first;
}

uint32_t xk_cstr_len(uint32_t address, uint32_t most) { (void)address; (void)most; return 0; }

static int start_exempt(const XkMemorySetup *setup) { int r; starting = 1; r = xk_group6_start(setup); starting = 0; return r; }
static int restart_exempt(const XkMemorySetup *setup) { int r; starting = 1; r = xk_group6_restart(setup); starting = 0; return r; }

/* ---- Calls ---- */

static unsigned check_every = 1, check_at;

static void check_all(void)
{
    const char *wrong = xk_group6_sound();
    if (wrong) fail("R54 (soundness)", __LINE__, "%s", wrong);
    for (uint32_t i = 0; i < GUARD; i += 8)
        if (ram_block[i] != 0xA5 || ram[RAM + i] != 0xA5) { fail("Guard", __LINE__, "written outside of RAM"); ram_block[i] = ram[RAM + i] = 0xA5; }
}

static int gives_nothing(unsigned number) { return number == 17 || number == 171 || number == 175 || number == 176 || number == 178 || number == 182; }

static uint32_t run(unsigned number, const uint32_t arg[5])
{
    XkCall call;
    memset(&call, 0, sizeof call);
    memcpy(call.arg, arg, 5 * sizeof arg[0]);
    if (gives_nothing(number)) call.ret = 0x5AFEC0DE;
    call.ret_hi = 0x12345678;
    for (unsigned i = 0; i < xk_group6_count; i++) {
        if (xk_group6[i].number != number) continue;
        const int quick = number == 15 || number == 17 || number == 23 || number == 173 || number == 175 || number == 176;
        if (quick) in_quick = 1;
        xk_group6[i].function(&call);
        if (quick) in_quick = 0;
        if (gives_nothing(number) && call.ret != 0x5AFEC0DE) fail("Call", __LINE__, "%u has written a result", number);
        if (call.ret_hi != 0x12345678) fail("Call", __LINE__, "%u has written ret_hi", number);
        if (check_every && ++check_at >= check_every) { check_at = 0; check_all(); }
        return call.ret;
    }
    fail("Call", __LINE__, "no function %u", number);
    return 0;
}
#define K(number, ...) run(number, (const uint32_t[5]){ __VA_ARGS__ })

static uint32_t get(const void *from) { const unsigned char *p = from; return p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; }
static void put(void *to, uint32_t v) { unsigned char *p = to; for (int i = 0; i < 4; i++) p[i] = (unsigned char)(v >> (8 * i)); }

/* Variables of the "game", at an odd address: a page from xk_memory_take. */
typedef struct { uint32_t page, base, size, info[7], stat[9]; } Vars;
static Vars v;

static void vars_make(Vars *x) { x->page = xk_memory_take(PAGE, XK_USE_STACK); if (!x->page) { fail("R58", __LINE__, "no page for variables"); exit(1); } }

static uint32_t take_with(Vars *x, uint32_t base, uint32_t zero, uint32_t size, uint32_t type, uint32_t rights)
{
    unsigned char *const p = ram + (x->page - W);
    uint32_t status;
    put(p + 5, base); put(p + 9, size);
    status = K(184, x->page + 5, zero, x->page + 9, type, rights);
    x->base = get(p + 5); x->size = get(p + 9);
    if (status && (x->base != base || x->size != size)) fail("R9", __LINE__, "184 failed with 0x%X and has written its variables", (unsigned)status);
    return status;
}
static uint32_t give_with(Vars *x, uint32_t base, uint32_t size, uint32_t type)
{
    unsigned char *const p = ram + (x->page - W);
    uint32_t status;
    put(p + 5, base); put(p + 9, size);
    status = K(199, x->page + 5, x->page + 9, type);
    x->base = get(p + 5); x->size = get(p + 9);
    if (status && (x->base != base || x->size != size)) fail("R9", __LINE__, "199 failed with 0x%X and has written its variables", (unsigned)status);
    return status;
}
static uint32_t ask_with(Vars *x, uint32_t address)
{
    unsigned char *const p = ram + (x->page - W) + 101;
    uint32_t status;
    memset(p - 1, 0xEE, 30);
    status = K(217, address, x->page + 101);
    for (unsigned i = 0; i < 7; i++) x->info[i] = get(p + 4 * i);
    if (p[-1] != 0xEE || p[28] != 0xEE) fail("R44", __LINE__, "written beside the 28 bytes");
    if (status && x->info[0] != 0xEEEEEEEE) fail("R45", __LINE__, "written in spite of an error");
    return status;
}
static uint32_t stat_with(Vars *x)
{
    unsigned char *const p = ram + (x->page - W) + 201;
    uint32_t status;
    memset(p, 0xEE, 37);
    put(p, 36);
    status = K(181, x->page + 201);
    for (unsigned i = 0; i < 9; i++) x->stat[i] = get(p + 4 * i);
    if (p[36] != 0xEE || x->stat[0] != 36) fail("R52", __LINE__, "written beside the 36 bytes");
    return status;
}
static uint32_t take(uint32_t base, uint32_t zero, uint32_t size, uint32_t type, uint32_t rights) { return take_with(&v, base, zero, size, type, rights); }
static uint32_t give(uint32_t base, uint32_t size, uint32_t type) { return give_with(&v, base, size, type); }
static uint32_t ask(uint32_t address) { return ask_with(&v, address); }
static uint32_t available(void) { stat_with(&v); return v.stat[2]; }
static int asked(uint32_t start, uint32_t from, uint32_t first_rights, uint32_t size, uint32_t state, uint32_t rights, uint32_t kind)
{
    return v.info[0] == start && v.info[1] == from && v.info[2] == first_rights && v.info[3] == size && v.info[4] == state && v.info[5] == rights && v.info[6] == kind;
}

/* Bytes of console memory, page by page: value, or -1 if they differ or aren't there. */
static int filled(uint32_t address, uint32_t bytes)
{
    int value = -1;
    for (uint32_t i = 0; i < bytes; i++) {
        const unsigned char *p = host(address + i);
        if (!p || (value >= 0 && *p != value)) return -1;
        value = *p;
    }
    return value;
}
static void fill(uint32_t address, uint32_t bytes, int value)
{
    for (uint32_t i = 0; i < bytes; i++) {
        unsigned char *p = host(address + i);
        if (!p) { fail("Fill", __LINE__, "nothing at 0x%X", (unsigned)(address + i)); return; }
        *p = (unsigned char)value;
    }
}

/* How often a line was counted, from the text of xk_group6_note_counts. */
static unsigned counted(const char *function, const char *words)
{
    unsigned times = 0;
    char start[80];
    note_length = 0;
    note_all[0] = 0;
    xk_group6_note_counts();
    snprintf(start, sizeof start, "%s: ", function);
    for (char *line = strtok(note_all, "\n"); line; line = strtok(NULL, "\n")) {
        const char *last = strrchr(line, ':');
        if (!strncmp(line, start, strlen(start)) && strstr(line, words) && strstr(line, " times") && last) times += (unsigned)strtoul(last + 1, NULL, 10);
    }
    return times;
}
static unsigned lines_before;
#define LINES_FROM_HERE() (lines_before = note_lines)
#define LINES() (note_lines - lines_before)

static const XkMemoryPiece image_piece = { 0x10000, 0x200000, XK_CHOOSE, 0x04, XK_USE_IMAGE };

static void start_with(uint32_t last, const XkMemoryPiece *pieces, uint32_t count)
{
    const XkMemorySetup setup = { 0x10000, last, unit_now, pieces, count };
    host_unit = unit_now / PAGE;
    if (!start_exempt(&setup)) { fail("R56", __LINE__, "start gives 0: %s", note_last); exit(1); }
    vars_make(&v);
    check_all();
}
static void fresh(void) { start_with(0x7FFEFFFF, &image_piece, 1); }
static int restart(const XkMemoryPiece *pieces, uint32_t count)
{
    const XkMemorySetup setup = { 0x10000, 0x7FFEFFFF, unit_now, pieces, count };
    const int fine = restart_exempt(&setup);
    if (fine) vars_make(&v);
    check_all();
    return fine;
}

/* ---- Tables of INTERFACE.md ---- */

#define COMMIT 0x1000u
#define RESERVE 0x2000u
#define BOTH 0x3000u
#define DECOMMIT 0x4000u
#define RELEASE 0x8000u

static uint32_t table_steps_1_to_4(void)
{
    uint32_t B;
    T("Asking 1", take(0, 0, 0x30001, RESERVE, 4) == 0 && v.base % 65536 == 0 && v.size == 0x31000);
    B = v.base;
    T("Asking 1", B == 0x210000);
    T("Asking 2", take(B + 0x1234, 0, 2, COMMIT, 4) == 0 && v.base == B + 0x1000 && v.size == 0x1000);
    T("Asking 3", take(B + 0x1FFF, 0, 2, COMMIT, 4) == 0 && v.base == B + 0x1000 && v.size == 0x2000);
    fill(B + 0x1000, 1, 77);
    T("Asking 4", take(B + 0x1000, 0, 0x1000, COMMIT, 2) == 0 && v.base == B + 0x1000 && v.size == 0x1000 && *host(B + 0x1000) == 77);
    return B;
}

static void table_asking(void)
{
    static const uint32_t bad_types[] = { 0, 1, 0x4000, 0x6000, 0x81000, 0x100000 };
    static const uint32_t bad_rights[] = { 0, 6, 8, 0x14, 0x80, 0x101, 0x201, 0x401, 0x604, 0x804 };
    static const uint32_t good_rights[] = { 1, 2, 4, 0x10, 0x20, 0x40, 0x104, 0x204, 0x404 };
    uint32_t B, other;
    fresh();
    B = table_steps_1_to_4();
    T("Asking 5", take(B + 0x30000, 0, 0x2000, COMMIT, 4) == 0xC0000018);
    T("Asking 6", take(B + 0x10000, 0, 0x1000, RESERVE, 4) == 0xC0000018 && take(B + 0x10000, 0, 0x1000, BOTH, 4) == 0xC0000018);
    T("Asking 7", take(0, 0, 0x1000, COMMIT, 4) == 0 && v.base == B + 0x40000 && v.size == 0x1000 && host(v.base));
    other = v.base;
    T("Asking 8", take(0, 0, 0, RESERVE, 4) == 0xC000000D);
    for (unsigned i = 0; i < sizeof bad_types / 4; i++) {
        T("Asking 9", take(0, 0, 0x1000, bad_types[i], 4) == 0xC000000D);
        T("Asking 9", take(0, 0, 0x1000, bad_types[i], 0) == 0xC000000D);
    }
    for (unsigned i = 0; i < sizeof bad_rights / 4; i++) T("Asking 10", take(0, 0, 0x1000, BOTH, bad_rights[i]) == 0xC0000045);
    for (unsigned i = 0; i < sizeof good_rights / 4; i++) {
        T("Asking 11", take(0, 0, 0x1000, BOTH, good_rights[i]) == 0);
        T("Asking 11", ask(v.base) == 0 && v.info[2] == good_rights[i] && v.info[5] == good_rights[i]);
        T("Asking 11", K(179, v.base) == good_rights[i] && low_rights[v.base / PAGE] == good_rights[i]);
        T("Asking 11", give(v.base, 0, RELEASE) == 0);
    }
    T("Asking 12", take(1, 0, 0x1000, RESERVE, 4) == 0xC0000018);
    T("Asking 13", take(0x80000000, 0, 0x1000, RESERVE, 4) == 0xC000000D);
    T("Asking 14", take(0, 0, 0x7FFFF000, RESERVE, 4) == 0xC000000D);
    T("Asking 14b", take(0, 0, 0x7FE00000, RESERVE, 4) == 0xC0000017);
    T("Asking 15", take(0, 0, 0x05000000, RESERVE, 4) == 0);
    T("Asking 15", give(v.base, 0, RELEASE) == 0 && take(0, 0, 0x05000000, BOTH, 4) == 0xC0000017);
    T("Asking 16", take(0, 0, 0x10000, 0x102000, 4) == 0 && v.base == 0x7FFE0000);
    T("Asking 7", give(other, 0, RELEASE) == 0);
}

static void table_giving(void)
{
    static const uint32_t bad[] = { 0, 1, 0x1000, 0xC000 };
    uint32_t B, all;
    fresh();
    all = available();
    B = table_steps_1_to_4();
    T("Giving 1", give(B + 0x1FFF, 2, DECOMMIT) == 0 && v.base == B + 0x1000 && v.size == 0x2000 && available() == all);
    T("Giving 2", give(B + 0x8000, 0x1000, DECOMMIT) == 0 && v.base == B + 0x8000 && v.size == 0x1000);
    T("Giving 3", give(B + 0x30000, 0x2000, DECOMMIT) == 0xC000001A);
    T("Giving 4", give(B + 0x1000, 0, DECOMMIT) == 0xC000009F && give(B + 0x1000, 0, RELEASE) == 0xC000009F);
    T("Giving 5", give(B, 0, DECOMMIT) == 0 && v.base == B && v.size == 0x31000);
    T("Giving 6", give(B, 0x32000, RELEASE) == 0xC000001A);
    for (unsigned i = 0; i < 4; i++) T("Giving 7", give(B, 0, bad[i]) == 0xC00000F1);
    T("Giving 8", give(B + 0x10, 0, RELEASE) == 0 && v.base == B && v.size == 0x31000);
    T("Giving 9", give(B, 0, RELEASE) == 0xC00000A0 && give(0, 0, RELEASE) == 0xC00000A0);
    T("Giving 10", take(0, 0, 0x30000, BOTH, 4) == 0 && v.base == B && give(B, 0x30000, RELEASE) == 0 && available() == all);
    T("Giving 10", ask(B) == 0 && v.info[4] == 0x10000);
    T("Giving 11", take(0, 0, 0x30000, BOTH, 4) == 0 && v.base == B);
    fill(B + 0x1000, 0xF000, 5);
    fill(B + 0x11000, 0x1E000, 6);
    T("Giving 11", give(B, PAGE, RELEASE) == 0 && give(B + 0x2F000, PAGE, RELEASE) == 0 && give(B + 0x10000, PAGE, RELEASE) == 0);
    T("Giving 11", ask(B + 0x1000) == 0 && asked(B + 0x1000, B + 0x1000, 4, 0xF000, 0x1000, 4, 0x20000));
    T("Giving 11", ask(B + 0x11000) == 0 && asked(B + 0x11000, B + 0x11000, 4, 0x1E000, 0x1000, 4, 0x20000));
    T("Giving 11", filled(B + 0x1000, 0xF000) == 5 && filled(B + 0x11000, 0x1E000) == 6);
    T("Giving 12", give(B + 0x1000, 0, RELEASE) == 0 && v.size == 0xF000);
    T("Giving 12", give(B + 0x11000, 0, RELEASE) == 0 && v.size == 0x1E000 && available() == all);
}

static void table_contiguous(void)
{
    uint32_t a, before, *list = malloc(PAGES * sizeof *list), count = 0, out;
    if (!list) exit(2);
    fresh();
    out = v.page + 301;
    T("Contiguous 1", (a = K(165, 1)) == 0x83FEA000 && K(180, a) == 0x1000 && K(173, a) == 0x03FEA000);
    T("Contiguous 2", (a = K(166, 0x4000, 0, 0xFFFFFFFF, 0x4000, 0x404)) == 0x83FE4000);
    for (uint32_t i = 0; i < 4; i++) T("Contiguous 2", K(179, a + i * PAGE) == 0x404);
    T("Contiguous 3", (a = K(166, 0x1001, 0, 0x00FFFFFF, 0, 4)) == 0x80FFE000 && K(180, a) == 0x2000);
    T("Contiguous 4", K(166, 0x1000, 0x00800000, 0x00800FFF, 0, 4) == 0x80800000 && K(166, 0x1000, 0x00800000, 0x00800FFF, 0, 4) == 0);
    K(171, 0x80800000);
    T("Contiguous 5", K(166, 0x1000, 0x00800000, 0x00800FFE, 0, 4) == 0);
    T("Contiguous 6", K(166, 0, 0, 0xFFFFFFFF, 0, 4) == 0 && K(166, 0xFFFFFFFF, 0, 0xFFFFFFFF, 0, 4) == 0 && K(166, 0x04000000, 0, 0xFFFFFFFF, 0, 4) == 0);
    T("Contiguous 6", K(166, 0x1000, 0x2000, 0x1000, 0, 4) == 0 && K(166, 0x1000, 0, 0xFFFFFFFF, 0x08000000, 4) == 0 && K(166, 0x1000, 0, 0xFFFFFFFF, 0, 0x604) == 0);
    before = available();
    K(171, a + 0x1000);
    K(171, 0);
    T("Contiguous 7", available() == before && K(180, a) == 0x2000);
    K(171, a);
    T("Contiguous 7", available() == before + 2 && K(180, a) == 0);
    K(171, a);
    T("Contiguous 7", available() == before + 2);

    fresh();
    out = v.page + 301;
    before = available();
    T("Contiguous 8", K(168, 0xFFFFFFFF, out) == 0x83FF0000 && get(ram + (out - W)) == 0x10000 && available() == before);
    T("Contiguous 9", K(168, 0x4000, out) == 0x83FF0000 && available() == before + 1);
    T("Contiguous 9", K(168, 0x5000, out) == 0x83FF0000 && available() == before);

    before = available();
    check_every = 256;
    while ((a = K(165, PAGE)) != 0) {
        if (count == PAGES) break;
        list[count++] = a;
    }
    T("Contiguous 10", count == before && available() == 0);
    for (uint32_t i = 0; i < count; i++) K(171, list[(i * 7919u) % count]); /* 7919 is prime, count is smaller than twice that */
    for (uint32_t i = 0; i < count; i++) if (host(list[i])) K(171, list[i]);
    check_every = 1;
    T("Contiguous 10", available() == before);
    T("Contiguous 10", (a = K(165, before * PAGE)) != 0 && available() == 0);
    K(171, a);
    free(list);
}

static uint32_t seed = 1;
static uint32_t rnd(void) { seed ^= seed << 13; seed ^= seed >> 17; seed ^= seed << 5; return seed; }

static void table_pool(void)
{
    static const uint32_t sizes[] = { 0, 1, 7, 8, 9, 4080, 4081, 4095, 4096, 4097, 0x10000, 0xFFFFFFF8, 0xFFFFFFFF };
    static uint32_t at[2000], size[2000];
    uint32_t before, a;
    fresh();
    before = available();
    for (unsigned i = 0; i < sizeof sizes / 4; i++) {
        const uint32_t want = sizes[i] <= 4080 ? (sizes[i] ? (sizes[i] + 7) / 8 * 8 : 8) : (uint32_t)(((uint64_t)sizes[i] + 4095) / 4096 * 4096);
        a = K(15, sizes[i], 0x31323334);
        if (sizes[i] > RAM) { T("Pool sizes", a == 0); R(22, a == 0); continue; }
        T("Pool sizes", a >= W && a % (sizes[i] >= 4081 ? 4096 : 8) == 0 && (want >= 4096 || a % 4096 + want <= 4096));
        T("Pool sizes", K(23, a) == want && K(23, a) >= sizes[i]);
        R(21, sizes[i] < 4096 ? a % 8 == 0 && a / 4096 == (a + (want > 4096 ? 4096 : want) - 1) / 4096 : a % 4096 == 0);
        R(23, K(23, a) == want);
        T("Pool sizes", filled(a, want) == 0);
        fill(a, want, 0xCD);
        K(17, a);
    }
    R(22, (a = K(15, 0, 0)) != 0 && K(23, a) == 8);
    K(17, a);
    T("Pool sizes", before - available() <= 1);

    seed = 12345;
    check_every = 101;
    for (unsigned i = 0; i < 100000; i++) {
        const uint32_t k = rnd() % 2000;
        if (at[k]) {
            if (filled(at[k], size[k] < 64 ? size[k] : 64) != (int)(k & 255) || filled(at[k] + size[k] - 1, 1) != (int)(k & 255)) fail("Pool random", __LINE__, "contents changed");
            K(17, at[k]);
            at[k] = 0;
        } else {
            const uint32_t kind = rnd() % 100;
            size[k] = kind < 70 ? 1 + rnd() % 200 : kind < 95 ? 1 + rnd() % 4100 : 1 + rnd() % 20000;
            at[k] = K(15, size[k], k % 40);
            if (!at[k]) { T("Pool random", at[k] != 0); continue; }
            size[k] = K(23, at[k]);
            memset(ram + (at[k] - W), (int)(k & 255), size[k]);
        }
    }
    for (unsigned k = 0; k < 2000; k++) if (at[k]) { K(17, at[k]); at[k] = 0; }
    check_every = 1;
    T("Pool random", before - available() <= 1);
    R(27, before - available() <= 1);

    a = K(15, 100, 0);
    LINES_FROM_HERE();
    K(17, a + 8);
    T("Pool faults", LINES() == 1 && K(23, a) == 104);
    K(17, a);
    LINES_FROM_HERE();
    K(17, a);
    T("Pool faults", LINES() == 1 && counted("ExFreePool", "nothing that can be given back") == 2);
}

static void table_rights(void)
{
    uint32_t B, p;
    fresh();
    T("Rights 1", take(0, 0, 0x8000, BOTH, 4) == 0);
    B = v.base;
    K(182, B + 0x3000, 0x1000, 2);
    T("Rights 1", ask(B) == 0 && asked(B, B, 4, 0x3000, 0x1000, 4, 0x20000));
    T("Rights 1", ask(B + 0x3000) == 0 && asked(B + 0x3000, B, 4, 0x1000, 0x1000, 2, 0x20000));
    T("Rights 1", ask(B + 0x4000) == 0 && asked(B + 0x4000, B, 4, 0x4000, 0x1000, 4, 0x20000));
    K(175, B + 0xFFF, 0x1002, 0);
    for (uint32_t i = 0; i < 4; i++) {
        p = K(173, B + i * PAGE);
        T("Locks 1", xk_group6_locks(p) == (i < 3));
        R(48, xk_group6_locks(p) == (i < 3));
    }
    K(175, B, 1, 0x100); /* the lowest 8 bits are 0: a lock */
    T("Locks 2", xk_group6_locks(K(173, B)) == 2);
    LINES_FROM_HERE();
    K(175, B, 1, 1);
    K(175, B, 1, 1);
    T("Locks 2", LINES() == 0 && xk_group6_locks(K(173, B)) == 0);
    K(175, B, 1, 1);
    T("Locks 2", LINES() == 1 && xk_group6_locks(K(173, B)) == 0);
    p = K(173, B + 0x1000);
    LINES_FROM_HERE();
    T("Locks 3", give(B, 0, RELEASE) == 0 && LINES() == 1 && xk_group6_locks(p) == 0);
    R(49, strstr(note_last, "locked") != NULL);
}

static void table_restart(void)
{
    uint32_t a, b, c, first = 0;
    fresh();
    a = K(166, 0x5000, 0, 0xFFFFFFFF, 0, 0x404);
    b = K(165, 0x3000);
    c = K(166, 0x2000, 0, 0x01FFFFFF, 0, 4);
    fill(a, 0x5000, 0x3C);
    K(178, a + 0x2345, 1, 1);
    K(176, a - W, 0);
    T("Restart 1", take(0, 0, 0x40000, BOTH, 4) == 0 && K(15, 100, 5) != 0);
    T("Restart 1", restart(&image_piece, 1));
    T("Restart 1", filled(a, 0x5000) == 0x3C && K(180, a) == 0x5000 && K(179, a) == 0x404 && !host(b) && !host(c) && K(180, b) == 0);
    R(57, xk_group6_locks(a - W) == 0 && K(180, a + 0x1000) == 0x4000);
    T("Restart 1", available() == 16384 - 21 - 512 - 1 - 5);
    T("Restart 2", restart(&image_piece, 1) && filled(a, 0x5000) == 0x3C); /* the mark is still there */
    K(178, a + 0x2000, 0x1000, 0);
    K(171, a);
    T("Restart 1", available() == 16384 - 21 - 512 - 1);
    a = K(165, 0x3000);
    K(178, a, 0x3000, 1);
    K(178, a, 0x3000, 0x100); /* "no" */
    T("Restart 1", restart(&image_piece, 1) && !host(a));
    R(20, !host(a));
    for (unsigned i = 0; i < 20; i++) {
        T("Restart 20", restart(&image_piece, 1));
        if (!i) first = available();
        T("Restart 20", available() == first);
        T("Restart 20", take(0, 0, 0x100000 + i * 0x7000, BOTH, 4) == 0 && K(15, i * 300, 1) && K(165, i * 5000 + 1) && xk_memory_take(9000, XK_USE_CACHE));
        K(175, 0x10000, 0x5000, 0);
    }
    /* a marked piece where a listed one wants to be */
    fresh();
    a = K(166, 0x2000, 0x01000000, 0x01001FFF, 0, 4);
    K(178, a, 1, 1);
    {
        const XkMemoryPiece in_the_way = { 0x81001000, 0x1000, 0, 4, XK_USE_CACHE };
        const XkMemoryPiece low = { 0x10000, 0x10000, 0x01000000, 4, XK_USE_IMAGE };
        R(57, !restart(&in_the_way, 1) && K(165, 1) == 0);
        R(57, !restart(&low, 1));
        R(57, restart(&image_piece, 1) && K(180, a) == 0x2000); /* the mark has outlived the two refusals */
    }
    fresh();
    R(57, !host(a)); /* a second start forgets marks */
    /* a marked piece at the place of the chip */
    K(168, 0x3000, v.page);
    a = K(165, PAGE);
    R(51, a == 0x83FEC000);
    K(178, a, 1, 1);
    R(57, restart(&image_piece, 1) && host(a) && available() == 16384 - 16 - 3 - 1 - 512 - 1);
    R(51, K(168, 0x5000, v.page) == 0);
}

static void table_variables(void)
{
    static const unsigned numbers[] = { 184, 184, 199, 199, 168, 181, 217 };
    static const unsigned places[] = { 0, 2, 0, 1, 1, 0, 1 };
    static const uint32_t bytes[] = { 4, 4, 4, 4, 4, 36, 28 };
    uint32_t last, before;
    fresh();
    for (uint32_t size = 35; size <= 37; size++) {
        memset(ram + (v.page - W) + 501, 0xEE, 40);
        put(ram + (v.page - W) + 501, size);
        R(53, K(181, v.page + 501) == (size == 36 ? 0 : 0xC000000D));
        R(53, size == 36 || get(ram + (v.page - W) + 505) == 0xEEEEEEEE);
    }
    last = v.page + PAGE; /* the page behind is free */
    T("Variables", !host(last));
    before = available();
    for (unsigned i = 0; i < 7; i++) {
        const uint32_t bad[] = { 0, last - bytes[i] + 1, last, 0xFFFFFFFE, 0x84000000 };
        for (unsigned k = 0; k <= 5; k++) {
            uint32_t arg[5] = { 0 }, status;
            const uint32_t address = k < 5 ? bad[k] : last - bytes[i];
            memset(ram + (v.page - W), 0, PAGE);
            put(ram + (v.page - W) + 8, 0x1000);
            put(ram + (v.page - W) + 8 + 4, 0x3FE00000); /* nothing is there */
            if (numbers[i] == 184) { arg[0] = v.page; arg[2] = v.page + 8; arg[3] = RESERVE; arg[4] = 4; }
            if (numbers[i] == 199) { arg[0] = v.page + 12; arg[1] = v.page + 8; arg[2] = RELEASE; }
            if (numbers[i] == 168) arg[0] = 0x1000;
            if (numbers[i] == 217) arg[0] = 0x10000;
            arg[places[i]] = address;
            if ((k == 5 || k == 1) && numbers[i] == 181) put(ram + (address - W), 36);
            if (k == 5 && numbers[i] == 184 && places[i] == 2) put(ram + (address - W), 0x1000);
            LINES_FROM_HERE();
            status = run(numbers[i], arg);
            if (k < 5) {
                T("Variables", status == (numbers[i] == 168 ? 0 : 0xC0000005));
                T("Variables", counted(numbers[i] == 184 ? "NtAllocateVirtualMemory" : numbers[i] == 199 ? "NtFreeVirtualMemory" : numbers[i] == 168 ? "MmClaimGpu" : numbers[i] == 181 ? "MmQueryStatistics" : "NtQueryVirtualMemory", "a variable isn't in memory") > 0 || numbers[i] == 168);
                T("Variables", available() == before);
            } else {
                T("Variables", status == (numbers[i] == 168 ? 0x83FF0000 : numbers[i] == 199 ? 0xC00000A0 : 0));
                before = available(); /* 168 has given pages back */
            }
        }
    }
}

/* ---- Rules that the tables don't cover ---- */

static uint64_t host_state(void)
{
    uint64_t h = 1469598103934665603u;
    for (uint32_t i = 0; i < PAGES; i++) h = (h ^ window_rights[i] ^ (uint64_t)shown_at[i] << 20) * 1099511628211u;
    for (uint32_t i = 0; i < 0x1000; i++) h = (h ^ low_rights[i] ^ (uint64_t)shown[i] << 20) * 1099511628211u;
    return h;
}

static void rules_shape(void)
{
    static const uint16_t number[] = { 15, 17, 23, 165, 166, 168, 171, 173, 175, 176, 178, 179, 180, 181, 182, 184, 199, 217 };
    static const uint8_t bytes[] = { 8, 4, 4, 4, 20, 8, 4, 4, 12, 8, 12, 4, 4, 4, 12, 20, 12, 8 };
    T("List", xk_group6_count == 18);
    for (unsigned i = 0; i < 18; i++) {
        T("List", xk_group6[i].number == number[i] && xk_group6[i].arg_bytes == bytes[i] && xk_group6[i].name && xk_group6[i].function);
    }
}

static void rules_before_start(void)
{
    for (unsigned i = 0; i < 18; i++) {
        const unsigned number = xk_group6[i].number;
        LINES_FROM_HERE();
        R(56, K(number, 0, 0, 0, 0, 0) == (gives_nothing(number) ? 0x5AFEC0DE : number == 181 || number == 184 || number == 199 || number == 217 ? 0xC0000017 : 0));
        R(56, LINES() == 1);
    }
    R(58, xk_memory_take(100, XK_USE_POOL) == 0 && !xk_memory_give(0x80000000));
}

static void rules_setup(void)
{
    XkMemorySetup s = { 0x10000, 0x7FFEFFFF, unit_now, &image_piece, 1 };
    XkMemoryPiece p[3] = { { 0x10000, 0x20000, XK_CHOOSE, 0x20, XK_USE_IMAGE }, { 0x81000000, 0x3000, 0x123, 0x204, XK_USE_CACHE }, { 0x50000, 0x10000, 0x00100000, 4, XK_USE_STACK } };
    host_unit = unit_now / PAGE;
#define BAD(field, value) do { const XkMemorySetup old = s; s.field = (value); R(56, !start_exempt(&s) && K(165, 1) == 0); s = old; } while (0)
    BAD(user_first, 0x11000);
    BAD(user_last, 0x7FFFF000);
    BAD(user_last, 0x8000FFFF);
    BAD(user_last, 0x7FFEEFFF);
    BAD(user_last, 0xFFFF);
    BAD(unit, 8192);
    BAD(unit, 0);
    BAD(pieces, NULL);
    R(56, !start_exempt(NULL));
    s.pieces = p;
    s.piece_count = 3;
    R(56, start_exempt(&s));
    vars_make(&v);
    R(56, K(173, 0x50000) == 0x100000 && K(173, 0x81000000) == 0x01000000 && filled(0x10000, 0x20000) == 0 && filled(0x81000000, 0x3000) == 0 && filled(0x50000, 0x10000) == 0);
    R(56, stat_with(&v) == 0 && v.stat[5] == 3 && v.stat[7] == 16 + 1 && v.stat[8] == 32 && v.stat[2] == 16384 - 21 - 3 - 17 - 32 && v.stat[3] == 0 && v.stat[4] == 0);
    R(46, ask(0x11000) == 0 && asked(0x11000, 0x10000, 0x20, 0x1F000, 0x1000, 0x20, 0x20000));
    LINES_FROM_HERE();
    R(46, give(0x10000, 0, RELEASE) == 0xC00000A0 && LINES() == 1 && give(0x11000, 0x1000, DECOMMIT) == 0xC00000A0);
    fill(0x12000, 1, 9);
    R(46, take(0x12000, 0, 1, COMMIT, 4) == 0 && *host(0x12000) == 9 && K(179, 0x12000) == 4 && K(179, 0x13000) == 0x20);
    R(18, K(180, 0x81000000) == 0x3000);
    LINES_FROM_HERE();
    K(171, 0x81000000);
    R(17, LINES() == 1 && host(0x81000000));
    R(58, !xk_memory_give(0x81000000));
#define BADP(i, field, value) do { const XkMemoryPiece old = p[i]; p[i].field = (value); LINES_FROM_HERE(); R(56, !start_exempt(&s) && LINES() == 1); p[i] = old; } while (0)
    BADP(0, address, 0x10800);
    BADP(0, bytes, 0x1800);
    BADP(0, bytes, 0);
    BADP(0, bytes, 0x50000);          /* runs into the third */
    BADP(0, address, 0x0);
    BADP(0, address, 0x7FFE0000);     /* past the end */
    BADP(0, rights, 0x604);
    BADP(0, use, 0);
    BADP(0, use, 6);
    BADP(1, address, 0x83FEB000);     /* the chip's */
    BADP(1, address, 0x83FFF000);
    BADP(1, address, 0x84000000);
    BADP(1, bytes, 0xFFFFF000);
    BADP(1, address, 0x80100000);     /* the RAM of the third */
    BADP(2, physical, 0x04000000);
    BADP(2, physical, 0x03FF8000);
    BADP(2, physical, 0x00100800);
    if (unit_now > PAGE) BADP(2, physical, 0x00101000); /* another place in the unit than the address */
    p[0].physical = 0x00200000;       /* two pieces, one RAM */
    BADP(2, physical, 0x00210000);
    R(56, start_exempt(&s));
    check_all();
    /* two pieces that share a unit share its RAM */
    p[0].bytes = 0x1000; p[0].physical = XK_CHOOSE;
    p[2].address = 0x11000; p[2].bytes = 0x1000; p[2].physical = 0x00201000;
    R(5, start_exempt(&s));
    vars_make(&v);
    R(5, unit_now == PAGE || K(173, 0x10000) == 0x00200000);
    /* user_first 0: address 0 is never handed out */
    s.user_first = 0; s.piece_count = 0;
    R(32, start_exempt(&s));
    vars_make(&v);
    R(32, take(0, 0, 1, RESERVE, 4) == 0 && v.base == 0x10000);
}

static void rules_virtual(void)
{
    const uint32_t U = unit_now / PAGE;
    uint32_t B, C, p, q, before, limit;
    fresh();
    before = available();
    R(1, before == 16384 - 21 - 512 - 1 && v.stat[1] == 16384);
    R(3, take(0, 0, 0x40000, RESERVE, 4) == 0 && v.base >= 0x10000 && v.base < W);
    B = v.base;
    R(40, shown[B / PAGE] == 0 && ask(B) == 0 && asked(B, B, 4, 0x40000, 0x2000, 0, 0x20000));
    R(3, take(B, 0, 1, COMMIT, 4) == 0 && take(B + 0x20000, 0, 1, COMMIT, 4) == 0 && take(B + 0x10000, 0, 0x10000, COMMIT, 4) == 0);
    p = K(173, B + 0x123);
    R(4, shown[B / PAGE] - 1 == p / PAGE && p % PAGE == 0x123);
    R(5, p / PAGE % U == B / PAGE % U);
    R(7, p / PAGE < 1024);
    if (U > 1) { /* the unit is shown, the pages beside have no rights and nobody else gets them */
        R(5, shown[B / PAGE + 1] == shown[B / PAGE] + 1 && low_rights[B / PAGE + 1] == 0 && !host(B + PAGE));
        q = K(173, B) + PAGE;
        R(5, K(166, PAGE, q, q + PAGE - 1, 0, 4) == 0);
        R(6, available() == before - 18);
        R(5, take(B + PAGE, 0, 1, COMMIT, 4) == 0 && K(173, B + PAGE) == q);
        R(5, give(B, 1, DECOMMIT) == 0 && shown[B / PAGE] != 0 && host(B + PAGE));
        R(5, give(B + PAGE, 1, DECOMMIT) == 0 && shown[B / PAGE] == 0 && K(166, PAGE, q, q + PAGE - 1, 0, 4) == W + q);
        K(171, W + q);
    } else {
        R(5, give(B, 1, DECOMMIT) == 0 && !shown[B / PAGE]);
    }
    /* R31 */
    C = 0x1000000;
    R(31, take(C + 0x1234, 0, 0x10000, RESERVE, 4) == 0 && v.base == C && v.size == 0x12000 && give(C, 0, RELEASE) == 0);
    R(31, take(C + 0x1234, 0, 0x1000, BOTH, 4) == 0 && v.base == C && v.size == 0x3000 && host(C) && host(C + 0x2FFF));
    R(31, take(C - 0x10000, 0, 0x10001, RESERVE, 4) == 0xC0000018 && take(C + 0x2FFF, 0, 1, RESERVE, 4) == 0xC0000018);
    R(31, take(C + 0x10000, 0, 1, RESERVE, 4) == 0 && take(C - 0x10000, 0, 0x10000, RESERVE, 4) == 0);
    R(31, take(0xFFFF, 0, 2, RESERVE, 4) == 0xC0000018 && take(0x7FFE0000, 0, 0x10000, RESERVE, 4) == 0 && give(0x7FFE0000, 0, RELEASE) == 0);
    /* R35: one reservation only, though the neighbour touches it */
    R(35, take(C, 0, 0x10000, RESERVE, 4) == 0xC0000018 && take(C - 0x1000, 0, 0x2000, COMMIT, 4) == 0xC0000018 && take(C + 0x5000, 0, 1, COMMIT, 4) == 0xC0000018);
    R(35, take(C - 0xF001, 0, 2, COMMIT, 4) == 0 && v.base == C - 0x10000 && v.size == 0x2000);
    /* R36, R38 */
    fill(C, 0x3000, 0x11);
    R(36, give(C + 0x1000, 1, DECOMMIT) == 0 && take(C, 0, 0x3000, COMMIT | 0x800000, 0x20) == 0);
    R(36, filled(C, 0x1000) == 0x11 && filled(C + 0x1000, 0x1000) == 0 && filled(C + 0x2000, 0x1000) == 0x11 && K(179, C) == 0x20 && K(179, C + 0x1000) == 0x20);
    R(38, filled(C + 0x1000, 0x1000) == 0);
    R(44, ask(C + 0x1ABC) == 0 && asked(C + 0x1000, C, 4, 0x2000, 0x1000, 0x20, 0x20000)); /* the rights at first stay */
    /* R39 */
    R(39, take(C + 0xFFF, 0, 2, 0x80000, 2) == 0 && v.base == C && v.size == 0x2000 && K(179, C) == 0x20 && filled(C, 0x1000) == 0x11);
    R(39, take(C - 0x2000, 0, 0x3000, 0x80000, 4) == 0xC0000018 && take(0, 0, 0x1000, 0x80000, 4) == 0xC0000018 && take(C, 0, 0x4000, 0x80000, 4) == 0xC0000018);
    /* R30 */
    R(30, take(0, 0, 1, 0x82000, 4) == 0xC000000D && take(0, 0, 1, 0x2001, 4) == 0xC000000D && take(0, 0, 1, 0x180000, 4) == 0xC000000D && take(0, 0, 1, 0x7000, 4) == 0xC000000D);
    LINES_FROM_HERE();
    R(30, take(0, 0, 1, 0x20003000, 4) == 0xC000000D && LINES() == 1 && take(0, 0, 1, 0x80003000, 4) == 0xC000000D && LINES() == 2);
    /* R29: which mistake comes first */
    R(29, take(0, 0, 0, 0, 0) == 0xC000000D && take(0, 0, 0, RESERVE, 0) == 0xC0000045 && take(0x90000000, 0, 1, RESERVE, 0) == 0xC0000045);
    R(29, take(0x10000, 22, 1, RESERVE, 4) == 0xC000000D && take(0x10000, 21, 1, RESERVE, 4) == 0xC0000018 && take(0, 22, 1, RESERVE, 4) == 0xC000000D);
    R(29, take(0xFFFFF000, 0, 0x1001, RESERVE, 4) == 0xC000000D && take(C, 0, 0xFFFFFFFF, COMMIT, 4) == 0xC000000D && take(0x7FFEFFFF, 0, 2, COMMIT, 4) == 0xC000000D);
    R(29, take(0x7FFEFFFF, 0, 1, COMMIT, 4) == 0xC0000018 && take(C, 0, 0, 0x80000, 4) == 0xC000000D);
    /* R33 */
    fresh();
    for (uint32_t z = 1; z <= 21; z++) {
        limit = (uint32_t)(0x100000000u >> z);
        const uint32_t status = take(0, z, 0x1000, 0x102000, 4);
        if (limit <= 0x210000) { R(33, status == 0xC0000017); continue; }
        R(33, status == 0 && v.base + v.size <= limit && v.base == (z == 1 ? 0x7FFE0000 : limit - 0x10000));
        R(33, give(v.base, 0, RELEASE) == 0);
    }
    R(33, take(0, 10, 0x1F0000, RESERVE, 4) == 0 && v.base == 0x210000 && take(0, 10, 0x1F0000, RESERVE, 4) == 0xC0000017);
    /* R32, R34: the first gap, the last gap */
    fresh();
    R(32, take(0, 0, 0x18000, RESERVE, 4) == 0 && v.base == 0x210000 && take(0, 0, 0x8000, RESERVE, 4) == 0 && v.base == 0x230000 && take(0, 0, 0x8000, RESERVE, 4) == 0 && v.base == 0x240000);
    R(32, give(0x230000, 0, RELEASE) == 0 && take(0, 0, 0x10001, RESERVE, 4) == 0 && v.base == 0x250000 && take(0, 0, 0x10000, RESERVE, 4) == 0 && v.base == 0x230000);
    R(32, take(0, 0, 0x18000, 0x102000, 4) == 0 && v.base == 0x7FFD0000 && take(0, 0, 0x10000, 0x102000, 4) == 0 && v.base == 0x7FFC0000);
    R(32, give(0x7FFD0000, 0, RELEASE) == 0 && take(0, 0, 0x20000, 0x102000, 4) == 0 && v.base == 0x7FFD0000);
    R(34, take(0, 0, 0x1001, COMMIT, 0x40) == 0 && v.base % 65536 == 0 && v.size == 0x2000 && ask(v.base) == 0 && asked(v.base, v.base, 0x40, 0x2000, 0x1000, 0x40, 0x20000));
    R(34, take(0, 0, 0x1000, COMMIT | 0x100000, 4) == 0 && v.base == 0x7FFB0000);
    /* R37: neither RAM nor a reservation */
    {
        const uint32_t held = available(), reserved = v.stat[4];
        uint64_t state = host_state();
        LINES_FROM_HERE();
        R(37, take(0, 0, (held + 1) * PAGE, BOTH, 4) == 0xC0000017 && available() == held && v.stat[4] == reserved && host_state() == state);
        R(37, take(0, 0, 0x05000000, RESERVE, 4) == 0);
        B = v.base;
        state = host_state();
        R(37, take(B, 0, (held + 1) * PAGE, COMMIT, 4) == 0xC0000017 && available() == held && host_state() == state && ask(B) == 0 && v.info[3] == 0x05000000);
    }
    /* R41 to R43 */
    R(41, give(0, 0, 0) == 0xC00000F1 && give(B, 0, 0xC000) == 0xC00000F1 && give(B, 0, 0x4001) == 0xC00000F1);
    R(42, give(B - 1, 1, RELEASE) == 0xC00000A0 && give(0xFFFFFFFF, 0, RELEASE) == 0xC00000A0 && give(B + 0x1000, 0xFFFFFFFF, RELEASE) == 0xC000001A && give(B, 0x05000001, RELEASE) == 0xC000001A);
    R(43, take(B + 0x8000, 0, 0x8000, COMMIT, 4) == 0);
    fill(B + 0x8000, 0x8000, 0x99);
    R(43, give(B + 0xA000, 0x1000, DECOMMIT) == 0 && ask(B + 0xA000) == 0 && asked(B + 0xA000, B, 4, 0x1000, 0x2000, 0, 0x20000) && filled(B + 0x9000, 0x1000) == 0x99);
    R(43, take(B + 0xA000, 0, 1, COMMIT, 4) == 0 && filled(B + 0xA000, 0x1000) == 0);
    p = available(); q = v.stat[4];
    R(43, give(B + 0x9FFF, 2, RELEASE) == 0 && v.base == B + 0x9000 && v.size == 0x2000 && available() == p + 2 && v.stat[4] == q - 0x2000);
    R(43, ask(B + 0xB000) == 0 && v.info[1] == B + 0xB000 && v.info[2] == 4 && v.info[3] == 0x5000 && ask(B + 0x9000) == 0 && v.info[4] == 0x10000 && v.info[3] == 0x2000);
    R(43, give(B, 0, RELEASE) == 0 && v.size == 0x9000 && give(B + 0xB000, 0, RELEASE) == 0 && v.size == 0x05000000 - 0xB000 && available() == p + 7 + 1);
    /* R44, R45 */
    fresh();
    R(45, ask(0) == 0 && asked(0, 0, 0, 0x10000, 0x10000, 1, 0) && ask(0x210123) == 0 && asked(0x210000, 0, 0, 0x7FFF0000 - 0x210000, 0x10000, 1, 0));
    R(45, ask(0x7FFEFFFF) == 0 && v.info[3] == 0x1000 && ask(0x7FFF0000) == 0xC000000D && ask(0x80000000) == 0xC000000D && ask(0xFFFFFFFF) == 0xC000000D);
    R(44, take(0x300000, 0, 0x10000, RESERVE, 2) == 0 && take(0x310000, 0, 0x10000, RESERVE, 2) == 0 && ask(0x300000) == 0 && v.info[3] == 0x10000 && ask(0x2F0000) == 0 && v.info[3] == 0x10000);
    R(44, take(0x305000, 0, 0x2000, COMMIT, 4) == 0 && ask(0x301000) == 0 && asked(0x301000, 0x300000, 2, 0x4000, 0x2000, 0, 0x20000) && ask(0x305000) == 0 && asked(0x305000, 0x300000, 2, 0x2000, 0x1000, 4, 0x20000));
    /* same variable for both: the size is written last */
    put(ram + (v.page - W) + 16, 0x400000);
    T("Same variable", K(184, v.page + 16, 0, v.page + 16, RESERVE, 4) == 0 && get(ram + (v.page - W) + 16) == 0x400000);
    /* the variables lie in the memory that goes back */
    R(43, take(0, 0, 0x2000, BOTH, 4) == 0);
    B = v.base;
    put(host(B + 8), B);
    put(host(B + 12), 0);
    LINES_FROM_HERE();
    T("Own memory", K(199, B + 8, B + 12, RELEASE) == 0 && !host(B) && LINES() == 0);
}

static void rules_undo(void) /* xk_pages_show fails at different places */
{
    const uint32_t U = unit_now / PAGE;
    uint32_t B, held, a[4];
    uint64_t state;
    fresh();
    /* neighbouring addresses, RAM with holes: one call for each unit, and the last one fails */
    R(9, take(0, 0, 0x100000, RESERVE, 4) == 0);
    B = v.base;
    for (uint32_t i = 0; i < 6; i++) R(9, take(B + i * U * PAGE, 0, U * PAGE, COMMIT, 4) == 0);
    for (uint32_t i = 0; i < 6; i += 2) R(9, give(B + i * U * PAGE, U * PAGE, DECOMMIT) == 0);
    held = available();
    state = host_state();
    for (int k = 0; k < 3; k++) {
        fail_show = k;
        show_failed = 0;
        R(9, take(0, 0, 3 * U * PAGE, BOTH, 4) == 0xC0000017 && show_failed && host_state() == state && available() == held);
    }
    fresh();
    R(9, take(0, 0, 0x100000, RESERVE, 4) == 0);
    B = v.base;
    /* every second unit has RAM, so that three calls are needed */
    for (uint32_t i = 0; i < 3; i++) R(9, take(B + (2 * i + 1) * U * PAGE, 0, U * PAGE, COMMIT, 4) == 0);
    fill(B + U * PAGE, U * PAGE, 0x42);
    held = available();
    state = host_state();
    for (int k = 0; k < 4; k++) {
        fail_show = k;
        show_failed = 0;
        LINES_FROM_HERE();
        R(9, take(B, 0, 7 * U * PAGE, COMMIT, 2) == 0xC0000017 && show_failed && LINES() == 1 && host_state() == state && available() == held);
    }
    fail_show = 0;
    R(9, take(0, 0, 0x5000, BOTH, 4) == 0xC0000017 && host_state() == state && ask(B + 0x100000) == 0 && v.info[4] == 0x10000);
    fail_show = -1;
    R(36, take(B, 0, 7 * U * PAGE, COMMIT, 2) == 0 && filled(B + U * PAGE, U * PAGE) == 0x42 && filled(B, U * PAGE) == 0 && K(179, B + U * PAGE) == 2);
    /* what the game may do wrong */
    a[0] = K(165, 0x3000);
    a[1] = K(15, 100, 1);
    held = available();
    state = host_state();
#define NOTHING(call) do { (void)(call); R(9, host_state() == state && available() == held); } while (0)
    NOTHING(K(17, 0)); NOTHING(K(17, a[0])); NOTHING(K(17, a[1] + 4)); NOTHING(K(17, 0xFFFFFFFF)); NOTHING(K(171, a[1])); NOTHING(K(171, a[0] + 8));
    NOTHING(K(171, a[0] + PAGE)); NOTHING(K(171, 0x83FF0000)); NOTHING(K(171, 0x83FEB000)); NOTHING(K(171, B)); NOTHING(K(171, v.page)); NOTHING(K(17, v.page));
    NOTHING(K(182, a[0], 0x3000, 0x604)); NOTHING(K(182, a[0], 0, 2)); NOTHING(K(182, a[0], 0x1000, 0)); NOTHING(K(168, 0x3FF0001, v.page)); NOTHING(K(168, 0xFFFFFFFE, v.page));
    NOTHING(K(168, 0x10000, v.page)); NOTHING(K(168, 0, 0)); NOTHING(K(165, 0)); NOTHING(K(15, 0x04000001, 0)); NOTHING(xk_memory_give(a[0])); NOTHING(xk_memory_give(a[1]));
    NOTHING(xk_memory_give(0)); NOTHING(xk_memory_take(0, XK_USE_STACK)); NOTHING(xk_memory_take(0xFFFFFFFF, XK_USE_CACHE)); NOTHING(xk_memory_take(PAGE, XK_USE_IMAGE)); NOTHING(xk_memory_take(PAGE, 77));
}

static void rules_contiguous(void)
{
    uint32_t a, b, c, before;
    fresh();
    before = available();
    a = K(165, 0x2800);
    R(16, a == 0x83FE8000 && K(180, a) == 0x3000 && K(179, a) == 4);
    R(2, K(173, a + 0x1234) == a + 0x1234 - W);
    R(11, K(166, 0x04000001, 0, 0xFFFFFFFF, 0, 4) == 0 && available() == before - 3);
    b = K(165, PAGE); c = K(165, PAGE);
    K(171, b);
    R(12, c == b - PAGE && K(165, 0x2000) == c - 0x2000 && K(165, PAGE) == b);
    R(13, K(166, 0x2000, 0x00700000, 0x00701FFF, 0, 4) == 0x80700000 && K(166, 0x1000, 0x00701001, 0x00703FFF, 0, 4) == 0x80703000 && K(166, 0x2000, 0x00800001, 0x00801FFF, 0, 4) == 0);
    LINES_FROM_HERE();
    R(13, K(166, PAGE, 0x80900000, 0x00900FFF, 0, 4) == 0x80900000 && LINES() == 1);
    R(13, K(166, PAGE, 0, 0x7FFFFFFF, 0, 4) > 0x83000000 && K(166, PAGE, 0x7FFFF000, 0xFFFFFFFF, 0, 4) == 0 && K(166, PAGE, 0, 0, 0, 4) == 0 && K(166, PAGE, 0xFFFFFFFF, 0, 0, 4) == 0);
    R(14, K(166, PAGE, 0, 0x00BFFFFF, 0x100000, 4) == 0x80B00000 && K(166, PAGE, 0, 0x00BFFFFF, 1, 4) == 0x80BFF000 && K(166, PAGE, 0, 0x00BFFFFF, 0xFFF, 4) == 0x80BFE000);
    LINES_FROM_HERE();
    R(14, K(166, PAGE, 0, 0x00BFFFFF, 0x5000, 4) == 0x80BF8000 && LINES() == 1);
    R(14, K(166, PAGE, 0, 0xFFFFFFFF, 0x04000001, 4) == 0 && K(166, PAGE, 0, 0xFFFFFFFF, 0x02000000, 4) == 0x82000000 && K(166, PAGE, 0, 0xFFFFFFFF, 0xFFFFFFFF, 4) == 0);
    LINES_FROM_HERE();
    R(15, K(166, PAGE, 0, 0xFFFFFFFF, 0, 0) == 0 && LINES() == 1 && K(166, PAGE, 0, 0xFFFFFFFF, 0, 0x804) == 0);
    for (uint32_t r = 0; r < 0x1000; r++) { /* R10, all numbers */
        const uint32_t base = r & 0xFF, extra = r & ~0xFFu;
        const int one = base == 1 || base == 2 || base == 4 || base == 0x10 || base == 0x20 || base == 0x40;
        const int want = one && !(extra & 0x800) && (extra & 0x600) != 0x600 && !(base == 1 && extra);
        c = K(166, PAGE, 0, 0xFFFFFFFF, 0, r);
        R(10, (c != 0) == want);
        if (c) {
            R(10, K(179, c) == r && window_rights[(c - W) / PAGE] == r);
            K(171, c);
        }
    }
    LINES_FROM_HERE();
    R(17, K(171, a + 1) && K(180, a) == 0x3000);
    K(175, a, 1, 0);
    K(171, a);
    R(17, K(180, a) == 0 && K(179, a) == 0 && xk_group6_locks(a - W) == 0);
    a = K(165, 0x5000);
    R(18, K(180, a + 0x1ABC) == 0x4000 && K(180, a + 0x4FFF) == 0x1000 && K(180, 0) == 0 && K(180, 0x10000) == 0 && K(180, 0xFFFFFFFF) == 0);
    b = K(15, 0x3000, 0);
    c = K(15, 24, 0);
    R(18, K(180, b) == 0x3000 && K(180, b + 0x1000) == 0x2000 && K(180, c) == 0x1000);
    K(17, c);
    R(18, K(180, c) == 0);
    /* R20 */
    LINES_FROM_HERE();
    K(178, a, 0, 1);
    R(20, LINES() == 0);
    fill(a, 0x5000, 0x5A);
    K(178, a + 0x4FFF, 2, 1); /* one page of ours and one of somebody or nobody */
    K(178, 0x10000, 0x1000, 1);
    R(20, LINES() >= 1 && LINES() <= 2);
    K(178, 0xFFFFFFFF, 0xFFFFFFFF, 1);
    R(20, filled(a, 0x5000) == 0x5A && K(180, a) == 0x5000 && restart(&image_piece, 1) && filled(a, 0x5000) == 0x5A);
    /* the same calls after a new start give the same addresses (R12) */
    {
        uint32_t first = 0;
        for (int round = 0; round < 2; round++) {
            static uint32_t held[64];
            uint32_t sum = 0;
            fresh();
            memset(held, 0, sizeof held);
            seed = 777;
            check_every = 97;
            for (unsigned i = 0; i < 10000; i++) {
                const uint32_t k = rnd() % 64, how = rnd() % 4, size = rnd() % 60000;
                if (held[k]) {
                    if (held[k] < W) give(held[k], 0, RELEASE);
                    else if (k % 2) K(17, held[k]);
                    else K(171, held[k]);
                    held[k] = 0;
                } else if (k % 2) held[k] = K(15, size % 5000, 1);
                else if (how) held[k] = K(166, size, 0, 0xFFFFFFFF, 4096u << how, 4);
                else if (take(0, 0, size + 1, BOTH, 4) == 0) held[k] = v.base;
                sum = sum * 31 + held[k];
                if (held[k] && held[k] < W) sum = sum * 31 + K(173, held[k]);
            }
            check_every = 1;
            if (round) { R(12, sum == first); T("Order", sum == first); }
            first = sum;
        }
    }
}

static void rules_pool(void)
{
    uint32_t a, b, c, before;
    static uint32_t many[5000];
    fresh();
    before = available();
    a = K(15, 24, 0x64636261);
    R(19, a >= W && a < W + RAM && K(179, a) == 4 && K(173, a) == a - W);
    R(7, (a - W) / PAGE < 1024);
    R(8, filled(a, 24) == 0);
    fill(a, 24, 0xFF);
    K(17, a);
    b = K(15, 24, 0);
    R(8, b == a && filled(b, 24) == 0);
    K(17, b);
    /* R24, R59: what the tags hold */
    a = K(15, 1000, 0x64636261); b = K(15, 5000, 0x64636261); c = K(15, 10, 0x01020304);
    note_length = 0;
    xk_group6_note_counts();
    R(24, strstr(note_all, "abcd (0x64636261) holds 9192 bytes in 2 blocks") && strstr(note_all, ".... (0x01020304) holds 16 bytes in 1 blocks"));
    R(59, strstr(note_all, "0x64636261") < strstr(note_all, "0x01020304"));
    K(17, a); K(17, b);
    LINES_FROM_HERE();
    R(25, (K(17, 0), LINES() == 1) && (K(17, c + 8), LINES() == 2) && K(23, c) == 16 && K(23, c + 8) == 0 && K(23, 0) == 0 && K(23, 0x10000) == 0);
    a = K(165, PAGE);
    R(25, (K(17, a), K(180, a)) == PAGE && K(23, a) == 0);
    /* R26: one time in the lock for each call, no line inside (the stand-ins see to that) */
    {
        const unsigned locks = lock_count;
        check_every = 0;
        b = K(15, 100, 0);
        K(23, b);
        K(17, b);
        check_every = 1;
        R(26, lock_count - locks == 3);
    }
    /* R27: blocks keep 8 bytes behind them, and writing past the end breaks nothing of ours */
    a = K(15, 4080, 0);
    R(27, a % PAGE <= 8);
    b = K(15, 4072, 0);
    R(27, b / PAGE != a / PAGE && b % PAGE + 4072 + 8 <= PAGE);
    memset(ram + (a - W) / PAGE * PAGE, 0xFF, PAGE);
    K(17, a); K(17, b); K(17, c);
    a = K(15, 40, 0); b = K(15, 40, 0);
    R(27, a / PAGE == b / PAGE && (a > b ? a - b : b - a) >= 48);
    K(17, a); K(17, b);
    /* 5000 different tags, and more pages with blocks than there are sheets */
    check_every = 211;
    for (uint32_t i = 0; i < 5000; i++) {
        many[i] = K(15, 4000 + i % 80, i + 1);
        if (!many[i] || K(23, many[i]) != (4000 + i % 80 + 7) / 8 * 8) { R(23, 0 && "block of its own page"); break; }
        if (i % 97 == 0) fill(many[i], K(23, many[i]), 1);
    }
    R(24, available() >= 1 && counted("ExAllocatePoolWithTag", "") == 0);
    note_length = 0;
    note_lines = 0;
    xk_group6_note_counts();
    R(59, strstr(note_all, "(all others)") && note_lines >= 33 && note_lines <= 33 + 10);
    R(18, K(180, many[4999]) == PAGE);
    R(47, K(179, many[4999]) == 4);
    for (uint32_t i = 0; i < 5000; i++) K(17, many[(i * 7) % 5000]);
    check_every = 1;
    check_all();
    R(27, before - 1 - available() <= 1); /* one page is a's, from 165 */
    /* a kept page is given up when it is needed */
    K(17, K(15, 8, 0));
    b = available();
    R(27, (c = K(165, 0x1000)) != 0);
    K(171, c);
    R(37, take(0, 0, 0x04000000, RESERVE, 4) == 0);
    a = v.base;
    {
        const uint64_t state = host_state(); /* the kept page doesn't help here, so it isn't given up */
        R(9, take(a, 0, (b + 2) * PAGE, COMMIT, 4) == 0xC0000017 && K(166, 0x03000000, 0x00200000, 0x02FFFFFF, 0, 4) == 0 && host_state() == state && available() == b);
    }
    if (unit_now == PAGE) R(27, take(a, 0, (b + 1) * PAGE, COMMIT, 4) == 0 && available() == 0 && K(15, 8, 0) == 0 && K(165, 1) == 0 && xk_memory_take(1, XK_USE_STACK) == 0);
    /* R28: as fast with many blocks as with few */
    fresh();
    check_every = 0;
    {
        double time[2] = { 0, 0 };
        uint32_t link = 0;
        for (int round = 0; round < 2; round++) {
            double best = 1e9;
            for (int again = 0; again < 5; again++) {
                const clock_t from = clock();
                for (int i = 0; i < 20000; i++) K(17, K(15, 40, 0));
                const double used = (double)(clock() - from) / CLOCKS_PER_SEC;
                if (used < best) best = used;
            }
            time[round] = best;
            for (int i = 0; !round && i < 200000; i++) if (!(link = K(15, 40, 0))) { R(28, link != 0); break; }
        }
        R(28, time[1] < 5 * time[0] + 0.05);
    }
    check_every = 1;
    check_all();
}

static void rules_questions(void)
{
    uint32_t a, B, p, before;
    fresh();
    a = K(166, 0x3000, 0, 0xFFFFFFFF, 0, 0x404);
    R(47, take(0, 0, 0x4000, RESERVE, 4) == 0 && take(v.base + PAGE, 0, 0x2000, COMMIT, 4) == 0);
    B = v.base - PAGE;
    R(47, K(179, a + 0x2FFF) == 0x404 && K(179, B + PAGE) == 4 && K(179, B) == 0 && K(179, B + 0x3000) == 0 && K(179, 0x10000) == 4 && K(179, 0) == 0 && K(179, 0xFFFFFFFF) == 0);
    R(47, K(179, 0x83FF0000) == 0 && K(179, 0x83FEB000) == 0 && K(179, 0x83000000) == 0 && K(179, W + K(173, B + PAGE)) == 0);
    LINES_FROM_HERE();
    K(182, a + 0xFFF, 2, 2);
    R(47, LINES() == 0 && K(179, a) == 2 && K(179, a + 0x1000) == 2 && K(179, a + 0x2000) == 0x404);
    K(182, B, 0x4000, 0x20);
    R(47, LINES() == 1 && K(179, B) == 0 && K(179, B + PAGE) == 0x20 && K(179, B + 0x2000) == 0x20 && low_rights[B / PAGE + 1] == 0x20);
    K(182, B + PAGE, 1, 6);
    R(47, LINES() == 2 && K(179, B + PAGE) == 0x20);
    K(182, B + PAGE, 0, 4);
    R(47, LINES() == 2 && K(179, B + PAGE) == 0x20);
    K(182, 0xFFFFF000, 0xFFFFFFFF, 4);
    R(47, K(179, B + PAGE) == 0x20);
    {
        const unsigned calls = rights_calls;
        K(182, a, 0x3000, 4);
        T("One call for neighbours", rights_calls == calls + 1);
    }
    /* R50 */
    p = K(173, B + PAGE);
    R(50, p < RAM && K(173, B + PAGE + 0xABC) == p + 0xABC && shown[B / PAGE + 1] == p / PAGE + 1);
    R(50, K(173, 0xF0000000) == 0xF0000000 && K(173, 0xFFFFFFFF) == 0xFFFFFFFF && K(173, 0x80000000) == 0 && K(173, 0x83FFFFFF) == 0x03FFFFFF);
    LINES_FROM_HERE();
    R(50, K(173, B) == 0 && LINES() == 1 && K(173, 0) == 0 && K(173, 0x84000000) == 0 && K(173, 0xEFFFFFFF) == 0);
    /* R48 */
    fresh();
    a = K(165, 0x2000);
    check_every = 0;
    for (unsigned i = 0; i < 65535; i++) K(176, a - W + 5, 0);
    check_every = 1;
    LINES_FROM_HERE();
    R(48, xk_group6_locks(a - W) == 65535 && (K(176, a - W, 0), LINES() == 1) && xk_group6_locks(a - W) == 65535 && xk_group6_locks(a - W + PAGE) == 0);
    K(176, a - W, 1);
    R(48, xk_group6_locks(a - W) == 65534);
    LINES_FROM_HERE();
    K(176, RAM, 0); K(176, 0xFFFFFFFF, 1); K(175, a, 0, 0); K(175, 0, 0, 1);
    R(48, LINES() == 0);
    K(176, 0x02000000, 0);
    R(48, LINES() == 1 && xk_group6_locks(0x02000000) == 0);
    K(175, 0x82000000, 0x1000, 0);
    R(48, LINES() == 2 && xk_group6_locks(0x02000000) == 0);
    K(175, 0x83FF0000, 0xFFFFFFFF, 1);
    K(171, a);
    R(49, xk_group6_locks(a - W) == 0 && strstr(note_last, "while it was locked"));
    p = K(15, 20, 0);
    K(175, p, 20, 0);
    LINES_FROM_HERE();
    K(17, p);
    R(49, LINES() == 1 && xk_group6_locks(p - W) == 0);
    /* R51 */
    fresh();
    before = available();
    put(ram + (v.page - W), 7);
    LINES_FROM_HERE();
    R(51, K(168, 0, v.page) == 0x83FF0000 && available() == before + 5 && K(165, 1) == 0x83FEF000);
    put(ram + (v.page - W), 7);
    R(51, K(168, 0x1000, v.page) == 0 && LINES() == 1 && get(ram + (v.page - W)) == 7);
    K(171, 0x83FEF000);
    fill(0x10000, 1, 1);
    R(51, K(168, 0x9001, v.page) == 0x83FF0000 && available() == before - 5 && K(165, 1) == 0x83FE5000 && host(0x83FE6000));
    R(51, K(168, 0xFFFFFFFF, v.page) == 0x83FF0000 && get(ram + (v.page - W)) == 0x10000 && available() == before - 6);
    /* R52, R58 */
    fresh();
    stat_with(&v);
    {
        uint32_t s[9], x[4];
        memcpy(s, v.stat, sizeof s);
        x[0] = xk_memory_take(1, XK_USE_CACHE); x[1] = xk_memory_take(0x2001, XK_USE_STACK); x[2] = xk_memory_take(0x5000, XK_USE_SYSTEM); x[3] = xk_memory_take(0x3000, XK_USE_POOL);
        R(58, x[0] && x[1] && x[2] && x[3] && filled(x[1], 0x3000) == 0 && K(179, x[1]) == 4 && (x[1] - W) / PAGE < 1024);
        a = K(165, 0x4000);
        R(52, take(0, 0, 0x10000, RESERVE, 4) == 0 && take(v.base, 0, 0x3000, COMMIT, 4) == 0);
        B = v.base;
        R(52, stat_with(&v) == 0 && v.stat[1] == 16384 && v.stat[2] == s[2] - 1 - 3 - 5 - 3 - 4 - 3 && v.stat[3] == 0x3000 && v.stat[4] == 0x10000);
        R(52, v.stat[5] == 1 && v.stat[6] == 3 && v.stat[7] == s[7] + 3 && v.stat[8] == 512);
        R(54, v.stat[2] + 4 + v.stat[6] + v.stat[7] + v.stat[5] + v.stat[8] + v.stat[3] / PAGE + 5 + 16 + 5 == 16384);
        LINES_FROM_HERE();
        K(17, x[3]); K(171, x[1]); K(171, x[0]);
        R(58, LINES() == 3 && host(x[3]) && host(x[1]) && host(x[0]) && K(23, x[3]) == 0x3000);
        R(58, !xk_memory_give(a) && !xk_memory_give(x[1] + PAGE) && !xk_memory_give(B) && !xk_memory_give(v.stat[2]));
        for (unsigned i = 0; i < 4; i++) R(58, xk_memory_give(x[i]) && !xk_memory_give(x[i]) && !host(x[i]));
        p = xk_memory_take(20, XK_USE_POOL);
        B = K(15, 20, 0);
        R(58, p && K(23, p) == 24 && (K(17, p), K(23, p) == 24) && !xk_memory_give(B) && xk_memory_give(p) && K(23, p) == 0 && K(23, B) == 24);
        K(171, a);
    }
    /* R6 */
    if (unit_now > PAGE) {
        uint32_t count = 0;
        fresh();
        check_every = 501;
        while (K(165, PAGE)) count++;
        for (uint32_t i = 0; i < 8; i++) K(171, 0x82000000 + i * 0x31000);
        check_every = 1;
        LINES_FROM_HERE();
        R(6, count > 1000 && available() == 8 && take(0, 0, PAGE, BOTH, 4) == 0xC0000017 && LINES() == 1 && strstr(note_last, "available"));
    }
    /* R59 */
    fresh();
    LINES_FROM_HERE();
    check_every = 5003;
    for (unsigned i = 0; i < 100000; i++) K(171, 0x12345000);
    check_every = 1;
    R(59, LINES() == 4 && counted("MmFreeContiguousMemory", "nothing") == 100000);
    T("Same faults", counted("MmFreeContiguousMemory", "nothing") == 100000);
    a = K(165, 0x100000);
    p = available();
    K(171, a);
    note_length = 0;
    xk_group6_note_counts();
    {
        char text[64];
        snprintf(text, sizeof text, "fewest available pages so far: %u\n", (unsigned)p);
        R(59, strstr(note_all, text) != NULL);
    }
}

static void rules_zeros(void) /* R8: whatever was there */
{
    uint32_t a;
    fresh();
    a = K(165, 0x03000000);
    R(8, a && filled(a, 0x03000000) == 0);
    memset(ram + (a - W), 0xDD, 0x03000000);
    K(171, a);
    a = K(165, 0x03000000);
    R(8, a && filled(a, 0x100000) == 0);
    memset(ram + (a - W), 0xDD, 0x03000000);
    K(171, a);
    a = K(15, 0x01800000, 0);
    R(8, a && filled(a, 0x01800000) == 0);
    memset(ram + (a - W), 0xDD, 0x01800000);
    K(17, a);
    R(8, take(0, 0, 0x01800000, BOTH, 4) == 0 && filled(v.base, 0x01800000) == 0);
    {
        const uint32_t base = v.base;
        for (uint32_t i = 0; i < 0x1800; i++) memset(host(base + i * PAGE), 0xDD, PAGE);
        R(8, give(base, 0, DECOMMIT) == 0);
    }
    a = xk_memory_take(0x01000000, XK_USE_CACHE);
    R(8, a && filled(a, 0x01000000) == 0);
    a = K(168, 0, v.page);
    K(166, 0x5000, 0x03FEB000, 0x03FEFFFF, 0, 4);
    memset(ram + 0x03FEB000, 0xDD, 0x5000);
    K(171, 0x83FEB000);
    R(8, K(168, 0x5000, v.page) == a && ram[0x03FEB000] == 0 && ram[0x03FEFFFF] == 0);
}

static void rules_neighbours(void) /* one call for neighbouring pages; scattered RAM works too */
{
    uint32_t B, C;
    unsigned shows, rights;
    fresh();
    R(3, take(0, 0, 0x400000, RESERVE, 4) == 0);
    B = v.base;
    shows = show_calls; rights = rights_calls;
    R(3, take(B, 0, 0x400000, COMMIT, 4) == 0);
    T("One call for neighbours", show_calls == shows + 1 && rights_calls == rights + 1);
    shows = hide_calls; rights = rights_calls;
    R(3, give(B, 0, DECOMMIT) == 0);
    T("One call for neighbours", hide_calls == shows + 1 && rights_calls == rights + 1);
    /* leave RAM with holes, then ask for one range */
    for (uint32_t i = 0; i < 0x400000; i += 0x10000) R(3, take(B + i, 0, 0x10000, COMMIT, 4) == 0);
    for (uint32_t i = 0; i < 0x400000; i += 0x20000) R(3, give(B + i, 0x10000, DECOMMIT) == 0);
    R(3, take(0, 0, 0x200000, BOTH, 4) == 0);
    C = v.base;
    R(3, K(173, C + 0x10000) != K(173, C) + 0x10000);
    for (uint32_t i = 0; i < 0x200000; i += PAGE) fill(C + i, 1, (int)(i / PAGE % 251));
    for (uint32_t i = 0; i < 0x200000; i += PAGE) if (*host(C + i) != i / PAGE % 251) { R(3, 0 && "contents of scattered pages"); break; }
}

/* ---- The second, simple model ----
 * One record for each page, every search from end to end, everything counted afresh. It is written from the rules, not from xk_group6.c. */

enum { M_FREE, M_CONTIGUOUS, M_POOL, M_STACK, M_CACHE, M_SYSTEM, M_IMAGE, M_VIRTUAL, M_CHIP, M_TOP, KINDS };
#define MLOW 4096u /* the random run uses addresses below 0x01000000 only */
typedef struct { uint8_t kind, mark, program, small_block, behind; uint16_t rights, locks; uint32_t head, count, blocks; uint8_t stamp; } ModelRam;
typedef struct { uint32_t start; uint8_t placed, here; uint16_t at_first, rights; uint32_t ram; } ModelPage; /* start: first page of the reservation, 0 if free */
typedef struct { uint32_t address, bytes; uint8_t program, stamp; } ModelBlock;
#define MBLOCKS 3000u
static ModelRam mr[PAGES];
static ModelPage mp[MLOW];
static ModelBlock mb[MBLOCKS];
static uint32_t m_spare, m_chip, mu; /* m_spare: the empty pool page that is kept, or PAGES */
static uint32_t gap_up[PAGES + 1];
static unsigned long done_calls;
static struct { unsigned long taken, no_ram, refused, no_piece, restarts; } seen;
#define WRONG(...) fail("Model", __LINE__, __VA_ARGS__)

static int m_usable(uint32_t p, int spare)
{
    if (spare && p == m_spare) return 1;
    if (mr[p].kind != M_FREE) return 0;
    if (mu > 1) for (uint32_t k = p / mu * mu; k < p / mu * mu + mu; k++) if (mr[k].behind) return 0;
    return 1;
}
static void m_gaps(int spare)
{
    gap_up[PAGES] = 0;
    for (uint32_t p = PAGES; p-- > 0;) gap_up[p] = m_usable(p, spare) ? gap_up[p + 1] + 1 : 0;
}
static void m_free_page(uint32_t p) { memset(&mr[p], 0, sizeof mr[p]); }
static void m_give_spare(void) { if (m_spare < PAGES) m_free_page(m_spare); m_spare = PAGES; }

static uint32_t m_lowest(uint32_t count) /* PAGES: none; gives up the kept page if it takes that */
{
    for (int spare = 0; spare < 2; spare++) {
        m_gaps(spare);
        for (uint32_t p = 0; p < PAGES; p++)
            if (gap_up[p] >= count) { if (spare) m_give_spare(); return p; }
    }
    return PAGES;
}
static uint32_t m_highest(uint64_t bytes, uint32_t lowest, uint32_t highest, uint32_t align)
{
    const uint32_t count = (uint32_t)((bytes + 4095) / 4096);
    uint32_t power = 4096;
    if (!count || bytes > RAM || align > RAM) return PAGES;
    while (power < align) power *= 2;
    lowest &= 0x7FFFFFFF;
    if (lowest > highest) return PAGES;
    for (int spare = 0; spare < 2; spare++) {
        m_gaps(spare);
        for (uint32_t p = PAGES; p-- > 0;) {
            const uint64_t from = (uint64_t)p * 4096, last = from + (uint64_t)count * 4096 - 1;
            if (gap_up[p] >= count && from % power == 0 && from >= lowest && last <= highest) { if (spare) m_give_spare(); return p; }
        }
    }
    return PAGES;
}
static void m_piece(uint32_t first, uint32_t count, int kind, int program, uint32_t rights)
{
    for (uint32_t p = first; p < first + count; p++) {
        m_free_page(p);
        mr[p].kind = (uint8_t)kind; mr[p].program = (uint8_t)program; mr[p].rights = (uint16_t)rights; mr[p].head = first; mr[p].count = count;
    }
}
static int zero_page(uint32_t p)
{
    static const unsigned char zeros[PAGE];
    return !memcmp(ram + p * PAGE, zeros, PAGE);
}
static void m_stamp(uint32_t p) /* new memory: zeros, then our own mark */
{
    if (!zero_page(p)) WRONG("R8: RAM 0x%X isn't zero", (unsigned)(p * PAGE));
    mr[p].stamp = (uint8_t)(1 + rnd() % 255);
    memset(ram + p * PAGE, mr[p].stamp, PAGE);
}
static void m_look(uint32_t p)
{
    for (uint32_t i = 0; i < PAGE; i += 455) if (ram[p * PAGE + i] != mr[p].stamp) { WRONG("contents of RAM 0x%X changed", (unsigned)(p * PAGE)); return; }
}

/* 1 done, 0 not enough. `fixed` as in R56. */
static int m_commit(uint32_t first, uint32_t end, uint32_t rights, int kind, int refused)
{
    uint32_t wanted = 0, unit_of[MLOW / 1];
    int spare;
    for (uint32_t u = first / mu; u <= (end - 1) / mu; u++) {
        unit_of[u] = PAGES;
        for (uint32_t k = u * mu; k < u * mu + mu; k++) if (mp[k].here) unit_of[u] = mp[k].ram / mu;
        if (unit_of[u] == PAGES) wanted++;
    }
    for (spare = 0; spare < 2; spare++) {
        uint32_t found = 0;
        m_gaps(spare);
        for (uint32_t u = 0; u < PAGES / mu; u++) found += gap_up[u * mu] >= mu;
        if (found >= wanted) break;
    }
    if (spare == 2) return 0;
    if (refused) return 0;
    if (spare) m_give_spare();
    for (uint32_t u = first / mu; u <= (end - 1) / mu; u++) {
        if (unit_of[u] == PAGES) {
            uint32_t r = 0;
            while (gap_up[r * mu] < mu) r++;
            for (uint32_t k = r * mu; k < r * mu + mu; k++) gap_up[k] = 0;
            unit_of[u] = r;
        }
        for (uint32_t k = u * mu; k < u * mu + mu; k++) {
            if (k < first || k >= end) continue;
            mp[k].rights = (uint16_t)rights;
            if (mp[k].here) continue;
            mp[k].here = 1;
            mp[k].ram = unit_of[u] * mu + k % mu;
            m_free_page(mp[k].ram);
            mr[mp[k].ram].kind = (uint8_t)kind;
            mr[mp[k].ram].behind = 1;
            m_stamp(mp[k].ram);
        }
    }
    return 1;
}

static void m_setup(uint32_t unit)
{
    /* the image: 0x40000 bytes at 0x10000; 57 MB of cache in the window, so that memory runs out often */
    m_chip = 0;
    while (m_chip < 5 && mr[0x3FEF - m_chip].kind == M_FREE) m_chip++;
    m_piece(0x3FF0 - m_chip, m_chip, M_CHIP, 0, 4);
    m_piece(0x3FF0, 16, M_TOP, 0, 4);
    m_spare = PAGES;
    mu = unit / PAGE;
    memset(mp, 0, sizeof mp);
    memset(mb, 0, sizeof mb);
    m_piece(0x300, 0x3900, M_CACHE, 0, 4);
    for (uint32_t p = 0x10; p < 0x50; p++) { mp[p].start = 0x10; mp[p].placed = 1; mp[p].at_first = 0x20; }
    if (!m_commit(0x10, 0x50, 0x20, M_IMAGE, 0)) WRONG("no room for the image");
}
static int real_setup(uint32_t unit, int again)
{
    const XkMemoryPiece pieces[2] = { { 0x10000, 0x40000, XK_CHOOSE, 0x20, XK_USE_IMAGE }, { 0x80300000, 0x3900000, 0, 4, XK_USE_CACHE } };
    const XkMemorySetup setup = { 0x10000, 0x00FFFFFF, unit, pieces, 2 };
    host_unit = unit / PAGE;
    return again ? restart_exempt(&setup) : start_exempt(&setup);
}

static void m_compare(void)
{
    uint32_t count[KINDS] = { 0 }, reserved = 0, units = 0;
    const char *wrong = xk_group6_sound();
    if (wrong) WRONG("soundness: %s", wrong);
    for (uint32_t p = 0; p < PAGES; p++) {
        const int window = mr[p].kind != M_FREE && !mr[p].behind;
        count[mr[p].kind]++;
        if (window_rights[p] != (window ? mr[p].rights : 0)) WRONG("window rights of 0x%X are 0x%X, model kind %u rights 0x%X", (unsigned)(p * PAGE), window_rights[p], mr[p].kind, mr[p].rights);
        if (xk_group6_locks(p * PAGE) != mr[p].locks) WRONG("locks of 0x%X are %u, model %u", (unsigned)(p * PAGE), (unsigned)xk_group6_locks(p * PAGE), mr[p].locks);
    }
    for (uint32_t u = 0; u < MLOW / mu; u++) {
        uint32_t behind = PAGES;
        for (uint32_t k = u * mu; k < u * mu + mu; k++) {
            if (mp[k].here) behind = mp[k].ram / mu;
            reserved += mp[k].start && !mp[k].placed;
        }
        units += behind != PAGES;
        for (uint32_t k = u * mu; k < u * mu + mu; k++) {
            if (shown[k] != (behind == PAGES ? 0 : behind * mu + k % mu + 1)) WRONG("0x%X shows RAM page 0x%X, model unit 0x%X", (unsigned)(k * PAGE), (unsigned)shown[k], (unsigned)behind);
            if (low_rights[k] != (mp[k].here ? mp[k].rights : 0)) WRONG("rights at 0x%X are 0x%X", (unsigned)(k * PAGE), low_rights[k]);
        }
    }
    if (units * mu != shown_total) WRONG("%u pages shown, model %u", (unsigned)shown_total, (unsigned)(units * mu));
    if (stat_with(&v)) WRONG("181 failed");
    SAME("Model 181", v.stat[1], PAGES);
    SAME("Model 181", v.stat[2], count[M_FREE]);
    SAME("Model 181", v.stat[3], count[M_VIRTUAL] * PAGE);
    SAME("Model 181", v.stat[4], reserved * PAGE);
    SAME("Model 181", v.stat[5], count[M_CACHE]);
    SAME("Model 181", v.stat[6], count[M_POOL]);
    SAME("Model 181", v.stat[7], count[M_STACK]);
    SAME("Model 181", v.stat[8], count[M_IMAGE]);
}

static void m_vars(void)
{
    const uint32_t p = m_lowest(1);
    vars_make(&v);
    if (v.page != W + p * PAGE) WRONG("the page for variables");
    m_piece(p, 1, M_STACK, 1, 4);
}

static uint32_t some_address(void)
{
    static const uint32_t ends[] = { 0, 1, 0xFFFF, 0x10000, 0x00FFFFFF, 0x01000000, 0x7FFFFFFF, 0x80000000, 0x83FEAFFF, 0x83FF0000, 0x83FFFFFF, 0x84000000, 0xEFFFFFFF, 0xF0000000, 0xFFFFF000, 0xFFFFFFFF };
    uint32_t a;
    switch (rnd() % 8) {
    case 0: return ends[rnd() % 16];
    case 1: case 2: a = 0x10000 + rnd() % 0xFF0000; if (mp[a / PAGE].start && rnd() % 2) a = mp[a / PAGE].start * PAGE; return a - (rnd() % 8 == 0);
    case 3: return 0x10000 * (rnd() % 256);
    case 4: a = rnd() % MBLOCKS; return mb[a].address ? mb[a].address + (rnd() % 8 ? 0 : 8) : 0x80001000;
    case 5: a = rnd() % PAGES; return W + (rnd() % 4 && mr[a].kind != M_FREE && !mr[a].behind ? mr[a].head * PAGE : a * PAGE + rnd() % PAGE);
    case 6: for (uint32_t i = 0, p = rnd() % PAGES; i < PAGES; i++, p = (p + 1) % PAGES) if (mr[p].kind == M_CONTIGUOUS) return W + (rnd() % 8 ? mr[p].head : p) * PAGE + (rnd() % 8 ? 0 : rnd() % PAGE); return W;
    default: return rnd();
    }
}
static uint32_t some_rights(void)
{
    static const uint32_t r[] = { 4, 4, 4, 4, 2, 0x20, 0x40, 0x10, 1, 0x404, 0x204, 0x104, 0x604, 0, 6, 0x804 };
    return r[rnd() % 16];
}
static int m_rights(uint32_t r)
{
    static const uint16_t base[] = { 2, 4, 0x10, 0x20, 0x40 }, extra[] = { 0, 0x100, 0x200, 0x300, 0x400, 0x500 };
    if (r == 1) return 1;
    for (unsigned i = 0; i < 5; i++) for (unsigned k = 0; k < 6; k++) if (r == (uint32_t)(base[i] | extra[k])) return 1;
    return 0;
}
/* RAM page behind an address page, or PAGES */
static uint32_t m_behind(uint32_t page)
{
    if (page < MLOW) return mp[page].here ? mp[page].ram : PAGES;
    return page >= LOW && page < LOW + PAGES ? page - LOW : PAGES;
}
static int m_in_window(uint32_t p) { return mr[p].kind != M_FREE && mr[p].kind != M_CHIP && mr[p].kind != M_TOP && !mr[p].behind; }

static void step_virtual_take(void)
{
    static const uint32_t types[] = { COMMIT, COMMIT, COMMIT, RESERVE, RESERVE, BOTH, BOTH, 0x102000, 0x103000, 0x803000, 0x80000, 0x801000, 0, 0x4000, 0x81000, 0x20003000, 0x101000 };
    const uint32_t base = rnd() % 3 ? some_address() : 0, type = types[rnd() % 17], rights = some_rights();
    const uint32_t zero = rnd() % 8 ? 0 : rnd() % 24;
    const uint32_t kind = rnd() % 64;
    const uint32_t size = kind < 40 ? 1 + rnd() % 0x8000 : kind < 60 ? 1 + rnd() % 0x80000 : kind < 62 ? rnd() % 0x02000000 : kind == 62 ? 0 : rnd();
    uint32_t status, want = 0, first = 0, end = 0;
    const uint64_t past = (uint64_t)base + size;
    int refused;
    show_failed = 0;
    fail_show = rnd() % 16 ? -1 : (int)(rnd() % 3);
    status = take(base, zero, size, type, rights);
    refused = show_failed;
    fail_show = -1;
    seen.taken += status == 0;
    seen.refused += (unsigned long)refused;
    seen.no_ram += status == 0xC0000017 && !refused;
    if (type == 0 || type == 0x4000 || type == 0x81000 || type == 0x20003000) want = 0xC000000D;
    else if (!m_rights(rights)) want = 0xC0000045;
    else if (!size || past > 0x01000000 || zero > 21) want = 0xC000000D;
    else if (type & RESERVE || (!base && type & COMMIT)) {
        if (base) {
            first = base / 65536 * 16;
            end = (uint32_t)((past + 4095) / 4096);
            if (first < 16) want = 0xC0000018;
            for (uint32_t k = first; k < end; k++) if (mp[k].start) want = 0xC0000018;
        } else {
            const uint32_t count = (size + 4095) / 4096;
            uint32_t limit = MLOW;
            while (zero && limit && (uint64_t)limit * 4096 > (0x100000000u >> zero)) limit--;
            want = 0xC0000017;
            for (uint32_t i = 1; i < 256 && want; i++) { /* places in the order of R32 */
                uint32_t k;
                first = (type & 0x100000 ? 256 - i : i) * 16;
                end = first + count;
                if (end > limit) continue;
                for (k = first; k < end && !mp[k].start; k++) {}
                if (k == end) want = 0;
            }
        }
        if (!want) {
            if (type & COMMIT || !(type & RESERVE)) {
                if (!m_commit(first, end, rights, M_VIRTUAL, refused)) want = 0xC0000017;
            }
            if (!want) for (uint32_t k = first; k < end; k++) { mp[k].start = first; mp[k].placed = 0; mp[k].at_first = (uint16_t)rights; }
        }
    } else if (!base) want = 0xC0000018;
    else {
        first = base / 4096;
        end = (uint32_t)((past + 4095) / 4096);
        for (uint32_t k = first; k < end; k++) if (type == 0x80000 ? !mp[k].here : !mp[k].start || mp[k].start != mp[first].start) want = 0xC0000018;
        if (!want && type != 0x80000 && !m_commit(first, end, rights, M_VIRTUAL, refused)) want = 0xC0000017;
    }
    if (m_spare < PAGES && refused && !window_rights[m_spare]) m_give_spare();
    if (status != want) WRONG("184(0x%X, %u, 0x%X, 0x%X, 0x%X) gives 0x%X, model 0x%X", (unsigned)base, (unsigned)zero, (unsigned)size, (unsigned)type, (unsigned)rights, (unsigned)status, (unsigned)want);
    if (!want && (v.base != first * PAGE || v.size != (end - first) * PAGE)) WRONG("184: 0x%X, 0x%X; model 0x%X, 0x%X", (unsigned)v.base, (unsigned)v.size, (unsigned)(first * PAGE), (unsigned)((end - first) * PAGE));
}

static void step_virtual_give(void)
{
    const uint32_t base = some_address(), type = rnd() % 16 ? (rnd() % 2 ? DECOMMIT : RELEASE) : rnd() % 0x10000;
    const uint32_t size = rnd() % 2 ? 0 : rnd() % 32 ? 1 + rnd() % 0x20000 : rnd();
    uint32_t first = base / PAGE, end = first, want = 0, last;
    if (type != DECOMMIT && type != RELEASE) want = 0xC00000F1;
    else if (first >= MLOW || !mp[first].start || mp[first].placed) want = 0xC00000A0;
    else {
        for (last = first; last < MLOW && mp[last].start == mp[first].start; last++) {}
        if (!size) {
            end = last;
            if (mp[first].start != first) want = 0xC000009F;
        } else {
            const uint64_t stop = ((uint64_t)base + size + 4095) / 4096;
            if (stop > last) want = 0xC000001A;
            else end = (uint32_t)stop;
        }
        if (!want) {
            for (uint32_t k = first; k < end; k++) {
                if (mp[k].here) { m_look(mp[k].ram); m_free_page(mp[k].ram); }
                mp[k].here = 0;
                mp[k].rights = 0;
                if (type == RELEASE) memset(&mp[k], 0, sizeof mp[k]);
            }
            if (type == RELEASE) for (uint32_t k = end; k < last; k++) mp[k].start = end;
        }
    }
    {
        const uint32_t status = give(base, size, type);
        if (status != want) WRONG("199(0x%X, 0x%X, 0x%X) gives 0x%X, model 0x%X", (unsigned)base, (unsigned)size, (unsigned)type, (unsigned)status, (unsigned)want);
        if (!want && (v.base != first * PAGE || v.size != (end - first) * PAGE)) WRONG("199: 0x%X, 0x%X", (unsigned)v.base, (unsigned)v.size);
    }
}

static void step_contiguous(void)
{
    static const uint32_t aligns[] = { 0, 0, 0, 1, 4096, 0x4000, 0x10000, 0x3000, 0x100000, 0x04000000, 0x04000001, 0xFFFFFFFF };
    const uint32_t size = rnd() % 32 ? 1 + rnd() % 0x30000 : rnd() % 2 ? rnd() : rnd() % 0x400000;
    uint32_t lowest = 0, highest = 0xFFFFFFFF, align = 0, rights = 4, a, p;
    if (rnd() % 2) {
        align = aligns[rnd() % 12];
        rights = some_rights();
        if (rnd() % 2) lowest = rnd() % (RAM + 0x1000);
        if (rnd() % 2) highest = rnd() % (RAM + 0x1000);
        if (rnd() % 32 == 0) lowest |= W;
        a = K(166, size, lowest, highest, align, rights);
    } else {
        a = K(165, size);
    }
    p = m_rights(rights) ? m_highest(size, lowest, highest, align) : PAGES;
    if (a != (p == PAGES ? 0 : W + p * PAGE)) { WRONG("166(0x%X, 0x%X, 0x%X, 0x%X, 0x%X) gives 0x%X, model page 0x%X", (unsigned)size, (unsigned)lowest, (unsigned)highest, (unsigned)align, (unsigned)rights, (unsigned)a, (unsigned)p); return; }
    if (!a) { seen.no_piece++; return; }
    m_piece(p, (size + 4095) / 4096, M_CONTIGUOUS, 0, rights);
    for (uint32_t k = p; k < p + (size + 4095) / 4096; k++) m_stamp(k);
}

static void m_look_block(const ModelBlock *b)
{
    for (uint32_t i = 0; i < b->bytes; i += i < 64 || i + 64 > b->bytes ? 1 : 32)
        if (ram[b->address - W + i] != b->stamp) { WRONG("contents of the block at 0x%X changed", (unsigned)b->address); return; }
}

static void step_pool_take(int program)
{
    const uint32_t kind = rnd() % 64, size = kind < 40 ? rnd() % 300 : kind < 56 ? rnd() % 4200 : kind < 63 ? rnd() % 0x20000 : rnd();
    const uint32_t bytes = size > 4080 ? (uint32_t)(((uint64_t)size + 4095) / 4096 * 4096) : size ? (size + 7) / 8 * 8 : 8;
    const uint32_t a = program ? xk_memory_take(size, XK_USE_POOL) : K(15, size, rnd() % 50);
    uint32_t p, slot = 0;
    while (slot < MBLOCKS && mb[slot].address) slot++;
    if (size > RAM) { if (a) WRONG("15(0x%X) gives 0x%X", (unsigned)size, (unsigned)a); return; }
    if (size > 4080) {
        p = m_lowest(bytes / PAGE);
        if (a != (p == PAGES ? 0 : W + p * PAGE)) { WRONG("15(0x%X) gives 0x%X, model page 0x%X", (unsigned)size, (unsigned)a, (unsigned)p); return; }
        if (!a) return;
        m_piece(p, bytes / PAGE, M_POOL, program, 4);
    } else {
        if (!a) { if (m_lowest(1) != PAGES) WRONG("15(0x%X) gives 0 though a page is free", (unsigned)size); return; }
        p = (a - W) / PAGE;
        if (a < W || p >= PAGES || a % 8 || a % PAGE + bytes + 8 > PAGE) { WRONG("15(0x%X) gives 0x%X", (unsigned)size, (unsigned)a); return; }
        if (mr[p].kind != M_POOL) {
            const uint32_t q = m_lowest(1);
            if (p != q) { WRONG("a new pool page at 0x%X, model 0x%X", (unsigned)p, (unsigned)q); return; }
            m_piece(p, 1, M_POOL, 0, 4);
            mr[p].small_block = 1;
        }
        if (!mr[p].small_block) { WRONG("a small block inside a large one"); return; }
        if (!mr[p].blocks) mr[p].rights = 4;
        if (p == m_spare) m_spare = PAGES;
        mr[p].blocks++;
    }
    for (uint32_t i = 0; i < bytes; i++) if (ram[a - W + i]) { WRONG("R8: a block that isn't zero, or that overlaps another"); break; }
    if (slot == MBLOCKS) { WRONG("the test has no room for blocks"); return; }
    mb[slot].address = a; mb[slot].bytes = bytes; mb[slot].program = (uint8_t)program; mb[slot].stamp = (uint8_t)(1 + rnd() % 255);
    memset(ram + (a - W), mb[slot].stamp, bytes);
}

static void step_pool_give(uint32_t address, int program)
{
    uint32_t i = 0, p;
    while (i < MBLOCKS && (mb[i].address != address || !address)) i++;
    if (i < MBLOCKS && mb[i].program == program) {
        m_look_block(&mb[i]);
        p = (address - W) / PAGE;
        if (!mr[p].small_block) for (uint32_t k = p + mb[i].bytes / PAGE; k-- > p;) m_free_page(k);
        else if (!--mr[p].blocks) mr[p].locks = 0;
        mb[i].address = 0;
    } else {
        i = MBLOCKS;
        p = PAGES;
    }
    if (program) {
        uint32_t q = address / PAGE - LOW;
        const int piece = address >= W && q < PAGES && address % PAGE == 0 && mr[q].program && mr[q].kind != M_POOL && mr[q].head == q;
        if (address == v.page) return; /* the test needs that page itself */
        if (xk_memory_give(address) != (i < MBLOCKS || piece)) WRONG("give(0x%X)", (unsigned)address);
        if (piece) for (uint32_t k = q + mr[q].count; k-- > q;) m_free_page(k);
    } else {
        K(17, address);
    }
    if (p < PAGES && mr[p].kind == M_POOL && mr[p].small_block && !mr[p].blocks) { /* one empty page may stay */
        const int stays = window_rights[p] != 0;
        if (stays) {
            if (m_spare < PAGES && window_rights[m_spare]) WRONG("R27: two empty pool pages");
            m_give_spare();
            m_spare = p;
        } else m_free_page(p);
    }
}

static void step_piece(void)
{
    static const int kind[] = { 0, 0, M_STACK, 0, M_CACHE, M_SYSTEM };
    const uint32_t use = rnd() % 7, size = rnd() % 32 ? rnd() % 0x10000 : rnd();
    uint32_t a, p;
    if (use == XK_USE_POOL) { step_pool_take(1); return; }
    a = xk_memory_take(size, use);
    if (use < 2 || use > 5 || !size || size > RAM) { if (a) WRONG("take(0x%X, %u)", (unsigned)size, (unsigned)use); return; }
    p = m_lowest((size + 4095) / 4096);
    if (a != (p == PAGES ? 0 : W + p * PAGE)) { WRONG("take gives 0x%X, model page 0x%X", (unsigned)a, (unsigned)p); return; }
    if (!a) return;
    m_piece(p, (size + 4095) / 4096, kind[use], 1, 4);
    for (uint32_t k = p; k < p + (size + 4095) / 4096; k++) if (!zero_page(k)) WRONG("R8: a piece that isn't zero");
    memset(ram + p * PAGE, 0xBB, (size_t)((size + 4095) / 4096) * PAGE);
}

static void step_ranges(void)
{
    const uint32_t a = some_address(), size = rnd() % 16 ? rnd() % 0x6000 : rnd() % 2 ? 0 : rnd(), what = rnd() % 4, value = what == 0 ? some_rights() : rnd() % 3 * 0x80;
    const uint64_t past = (uint64_t)a + size;
    const int is_yes = (value & 255) != 0;
    K(what == 0 ? 182 : what == 1 ? 178 : 175, a, size, value);
    if (!size || (what == 0 && !m_rights(value))) return;
    for (uint32_t i = 0; i < MLOW + PAGES; i++) {
        const uint32_t page = i < MLOW ? i : LOW + i - MLOW, p = m_behind(page);
        if ((uint64_t)(page + 1) * PAGE <= a || (uint64_t)page * PAGE >= past || p == PAGES) continue;
        if (what == 0) {
            if (i < MLOW) mp[i].rights = (uint16_t)value;
            else if (m_in_window(p)) mr[p].rights = (uint16_t)value;
        } else if (what == 1) {
            if (i >= MLOW && mr[p].kind == M_CONTIGUOUS) mr[p].mark = (uint8_t)is_yes;
        } else if (mr[p].kind != M_FREE) {
            if (is_yes && mr[p].locks) mr[p].locks--;
            else if (!is_yes && mr[p].locks < 65535) mr[p].locks++;
        }
    }
}

static void step_questions(void)
{
    const uint32_t a = some_address(), page = a / PAGE, p = m_behind(page);
    uint32_t want = 0, i = 0;
    /* 173 */
    if (a >= 0xF0000000) want = a;
    else if (p < PAGES) want = p * PAGE + a % PAGE;
    SAME("Model 173", K(173, a), want);
    /* 179 */
    want = 0;
    if (page < MLOW && mp[page].here) want = mp[page].rights;
    if (page >= LOW && p < PAGES && m_in_window(p)) want = mr[p].rights;
    SAME("Model 179", K(179, a), want);
    /* 23 */
    while (i < MBLOCKS && (!mb[i].address || mb[i].address != a)) i++;
    SAME("Model 23", K(23, a), i < MBLOCKS ? mb[i].bytes : 0);
    /* 180 */
    want = 0;
    if (page >= LOW && p < PAGES && m_in_window(p)) {
        if (!mr[p].small_block) want = (mr[p].head + mr[p].count - p) * PAGE;
        else for (i = 0; i < MBLOCKS; i++) if (mb[i].address && a >= mb[i].address && a < mb[i].address + mb[i].bytes + 8) want = PAGE;
    }
    SAME("Model 180", K(180, a), want);
    /* 217 */
    if (page >= MLOW) { SAME("Model 217", ask(a), 0xC000000D); return; }
    SAME("Model 217", ask(a), 0);
    {
        const ModelPage *const m = &mp[page];
        uint32_t end = page + 1;
        while (end < MLOW && mp[end].start == m->start && mp[end].here == m->here && mp[end].rights == m->rights) end++;
        if (!asked(page * PAGE, m->start * PAGE, m->at_first, (end - page) * PAGE, m->here ? 0x1000 : m->start ? 0x2000 : 0x10000, m->here ? m->rights : m->start ? 0 : 1, m->start ? 0x20000 : 0))
            WRONG("217(0x%X): 0x%X 0x%X 0x%X 0x%X 0x%X 0x%X 0x%X", (unsigned)a, (unsigned)v.info[0], (unsigned)v.info[1], (unsigned)v.info[2], (unsigned)v.info[3], (unsigned)v.info[4], (unsigned)v.info[5], (unsigned)v.info[6]);
    }
}

static void step_chip(void)
{
    const uint32_t bytes = rnd() % 4 ? rnd() % 0xA000 : rnd() % 2 ? 0xFFFFFFFF : rnd();
    const uint32_t pages = (uint32_t)(((uint64_t)bytes + 4095) / 4096);
    int fine = 1;
    if (bytes != 0xFFFFFFFF) {
        if (pages > 0x3FF0) fine = 0;
        else {
            for (uint32_t p = 0x3FF0 - pages; p < 0x3FF0 - m_chip && fine; p++) fine = m_usable(p, 1);
            if (fine) {
                if (m_spare < PAGES && m_spare >= 0x3FF0 - pages) m_give_spare();
                for (uint32_t p = 0x3FF0 - m_chip; p < 0x3FF0 - pages; p++) m_free_page(p);
                if (pages > m_chip) m_piece(0x3FF0 - pages, pages - m_chip, M_CHIP, 0, 4);
                m_chip = pages;
            }
        }
    }
    put(ram + (v.page - W) + 40, 1);
    SAME("Model 168", K(168, bytes, v.page + 40), fine ? 0x83FF0000 : 0);
    SAME("Model 168", get(ram + (v.page - W) + 40), fine ? 0x10000 : 1);
}

static void step_restart(uint32_t unit)
{
    int fine;
    for (uint32_t p = 0; p < PAGES; p++) { /* keep only a few */
        const int one = rnd() % 4 == 0 && p < 0x4000;
        if (mr[p].kind != M_CONTIGUOUS || mr[p].head != p) continue;
        if (!one) { K(178, W + p * PAGE, mr[p].count * PAGE, 0); for (uint32_t k = p; k < p + mr[p].count; k++) mr[k].mark = 0; }
    }
    for (uint32_t p = 0; p < PAGES;) {
        int stays = 0;
        uint32_t count = 1;
        if (mr[p].kind == M_CONTIGUOUS) {
            count = mr[p].count;
            for (uint32_t k = p; k < p + count; k++) stays |= mr[k].mark;
        }
        for (uint32_t k = p; k < p + count; k++) {
            if (stays) { mr[k].locks = 0; m_look(k); }
            else m_free_page(k);
        }
        p += count;
    }
    fine = real_setup(unit, 1);
    if (!fine) { /* only if the pieces that stay leave no room for the image */
        uint32_t units = 0;
        m_spare = PAGES;
        mu = unit / PAGE;
        m_piece(0x300, 0x3900, M_CACHE, 0, 4);
        m_gaps(0);
        for (uint32_t u = 0; u < PAGES / mu; u++) units += gap_up[u * mu] >= mu;
        if (units * mu >= 0x40) WRONG("restart: %s", note_last);
        memset(mr, 0, sizeof mr);
        if (!real_setup(unit, 0)) { WRONG("start: %s", note_last); exit(1); }
    }
    m_setup(unit);
    m_vars();
}

static void random_run(uint32_t unit, unsigned long calls, uint32_t from_seed)
{
    const unsigned long goal = done_calls + calls;
    unsigned steps = 0;
    unit_now = unit;
    seed = from_seed ? from_seed : 1;
    check_every = 0;
    memset(mr, 0, sizeof mr);
    if (!real_setup(unit, 0)) { WRONG("start: %s", note_last); exit(1); }
    m_setup(unit);
    m_vars();
    while (done_calls < goal && failures < 25) {
        const uint32_t what = rnd() % 100;
        unsigned asked_now = 2; /* with the 181 of the comparison */
        if (what < 22) step_virtual_take();
        else if (what < 36) step_virtual_give();
        else if (what < 45) step_contiguous();
        else if (what < 53) K(171, W), done_calls++;
        else if (what < 65) step_pool_take(0);
        else if (what < 78) step_pool_give(some_address(), 0);
        else if (what < 81) step_piece();
        else if (what < 84) step_pool_give(some_address(), 1);
        else if (what < 90) step_ranges();
        else if (what < 98) { step_questions(); asked_now = 6; }
        else if (what < 99) step_chip();
        else {
            const uint32_t a = some_address(), p = a / PAGE - LOW, bytes = rnd() % 2 ? a : a - W, unlock = rnd() % 2;
            K(176, bytes, unlock);
            if (bytes < RAM && mr[bytes / PAGE].kind != M_FREE) {
                if (unlock && mr[bytes / PAGE].locks) mr[bytes / PAGE].locks--;
                else if (!unlock) mr[bytes / PAGE].locks++;
            }
            (void)p;
        }
        if (what >= 45 && what < 53) { /* 171 */
            const uint32_t a = some_address(), p = a / PAGE - LOW;
            const int fine = a >= W && p < PAGES && a % PAGE == 0 && mr[p].kind == M_CONTIGUOUS && mr[p].head == p;
            if (fine) for (uint32_t k = p + mr[p].count; k-- > p;) { m_look(k); m_free_page(k); }
            K(171, a);
        }
        done_calls += asked_now;
        m_compare();
        if (++steps % 6000 == 0) { step_restart(unit); seen.restarts++; }
        if (steps % 3000 == 0) { /* everything still as written? */
            for (uint32_t p = 0; p < PAGES; p++) if (mr[p].stamp) m_look(p);
            for (uint32_t i = 0; i < MBLOCKS; i++) if (mb[i].address) m_look_block(&mb[i]);
            check_all();
        }
    }
    check_every = 1;
    printf("random, unit %u, seed %u: %lu calls in %u steps, compared with the model after every step\n", (unsigned)unit, (unsigned)from_seed, calls, steps);
    printf("    184: %lu worked, %lu had no memory or addresses, %lu times xk_pages_show failed; 165 and 166: %lu gave 0; %lu restarts\n",
           seen.taken, seen.no_ram, seen.refused, seen.no_piece, seen.restarts);
    memset(&seen, 0, sizeof seen);
    fflush(stdout);
}

/* ---- Threads ---- */

typedef struct { uint32_t number, seed; unsigned long calls; } Worker;
static uint32_t next_of(uint32_t *s) { *s ^= *s << 13; *s ^= *s >> 17; *s ^= *s << 5; return *s; }

static void worker(void *with)
{
    Worker *const w = with;
    struct { uint32_t address, bytes; int kind; unsigned char stamp; } held[40];
    uint32_t s = w->seed;
    Vars x;
    memset(held, 0, sizeof held);
    memset(&x, 0, sizeof x);
    vars_make(&x);
    for (unsigned long i = 0; i < w->calls || i % 40; i++) {
        const uint32_t k = i < w->calls ? next_of(&s) % 40 : (uint32_t)(i % 40);
        uint32_t bytes = 1 + next_of(&s) % 0x5000;
        const unsigned char stamp = (unsigned char)(1 + next_of(&s) % 255);
        if (held[k].address) {
            for (uint32_t at = 0; at < held[k].bytes; at += 61) {
                const unsigned char *p = host(held[k].address + at);
                if (!p || *p != held[k].stamp) { fail("Threads", __LINE__, "memory of thread %u changed", (unsigned)w->number); break; }
            }
            if (next_of(&s) % 3 == 0) {
                const uint32_t physical = K(173, held[k].address);
                if (ram + physical != host(held[k].address)) fail("Threads", __LINE__, "173");
                K(175, held[k].address, held[k].bytes, 0);
                K(175, held[k].address, held[k].bytes, 1);
                K(179, held[k].address);
            }
            if (held[k].kind == 0) K(17, held[k].address);
            else if (held[k].kind == 1) K(171, held[k].address);
            else if (held[k].kind == 2) { if (give_with(&x, held[k].address, 0, RELEASE)) fail("Threads", __LINE__, "199"); }
            else if (!xk_memory_give(held[k].address)) fail("Threads", __LINE__, "give");
            held[k].address = 0;
        } else {
            uint32_t a = 0;
            const int kind = (int)(next_of(&s) % 4);
            if (kind == 0) a = K(15, bytes % 6000, w->number);
            else if (kind == 1) a = K(166, bytes, 0, 0xFFFFFFFF, 0x4000, 0x404);
            else if (kind == 2) a = take_with(&x, 0, 0, bytes, BOTH, 4) ? 0 : x.base;
            else a = xk_memory_take(bytes, XK_USE_CACHE);
            if (!a) continue;
            if (kind == 0) bytes = K(23, a);
            for (uint32_t at = 0; at < bytes; at++) {
                unsigned char *p = host(a + at);
                if (!p || *p) { fail("Threads", __LINE__, "new memory isn't zero or isn't there"); break; }
                *p = stamp;
            }
            held[k].address = a; held[k].bytes = bytes; held[k].kind = kind; held[k].stamp = stamp;
            if (kind == 2 && (ask_with(&x, a) || x.info[3] != (bytes + 4095) / 4096 * 4096 || x.info[1] != a)) fail("Threads", __LINE__, "217");
        }
    }
    for (uint32_t k = 0; k < 40; k++) {
        if (!held[k].address) continue;
        if (held[k].kind == 0) K(17, held[k].address);
        else if (held[k].kind == 1) K(171, held[k].address);
        else if (held[k].kind == 2) give_with(&x, held[k].address, 0, RELEASE);
        else xk_memory_give(held[k].address);
    }
    xk_memory_give(x.page);
}

static atomic_int stop_asking;
static uint32_t shared_base;

static void changer(void *with) /* commits, decommits and changes rights in one reservation */
{
    Worker *const w = with;
    uint32_t s = w->seed;
    Vars x;
    vars_make(&x);
    for (unsigned long i = 0; i < w->calls; i++) {
        const uint32_t at = shared_base + next_of(&s) % 64 * PAGE, bytes = 1 + next_of(&s) % 0x8000;
        if (next_of(&s) % 2) take_with(&x, at, 0, bytes, COMMIT, next_of(&s) % 2 ? 4 : 2);
        else give_with(&x, at, bytes, DECOMMIT);
    }
    xk_memory_give(x.page);
}
static void asker(void *with) /* R55 */
{
    Worker *const w = with;
    uint32_t sum = 0;
    Vars x;
    vars_make(&x);
    while (!stop_asking) {
        if (stat_with(&x)) fail("R55", __LINE__, "181");
        if (sum && x.stat[2] + x.stat[3] / PAGE + x.stat[7] != sum) fail("R55", __LINE__, "the nine numbers belong to different moments");
        sum = x.stat[2] + x.stat[3] / PAGE + x.stat[7];
        if (ask_with(&x, shared_base + 5 * PAGE)) fail("R55", __LINE__, "217");
        if ((x.info[4] == 0x1000) != (x.info[5] != 0) || x.info[3] > 0x40000 - 5 * PAGE || !x.info[3]) fail("R55", __LINE__, "the seven numbers belong to different moments");
    }
    (void)w;
    xk_memory_give(x.page);
}

static void threads(unsigned long calls)
{
    static const uint32_t units[] = { 4096, 16384, 65536 };
    for (unsigned u = 0; u < 3 && !failures; u++) {
        Worker w[8];
        Thread t[8];
        uint32_t before;
        unit_now = units[u];
        fresh();
        before = available();
        check_every = 0;
        for (uint32_t i = 0; i < 8; i++) {
            w[i].number = i; w[i].seed = 1000 + 77 * i + u; w[i].calls = calls;
            t[i] = thread_start(worker, &w[i]);
        }
        for (uint32_t i = 0; i < 8; i++) thread_join(t[i]);
        check_all();
        T("Threads", before - available() <= 1);
        R(54, before - available() <= 1);
        /* R55 */
        R(55, take(0, 0, 0x40000, RESERVE, 4) == 0);
        shared_base = v.base;
        stop_asking = 0;
        for (uint32_t i = 0; i < 2; i++) t[i] = thread_start(asker, &w[i]);
        for (uint32_t i = 2; i < 5; i++) { w[i].calls = calls / 2; t[i] = thread_start(changer, &w[i]); }
        for (uint32_t i = 2; i < 5; i++) thread_join(t[i]);
        stop_asking = 1;
        for (uint32_t i = 0; i < 2; i++) thread_join(t[i]);
        R(55, give(shared_base, 0, RELEASE) == 0);
        T("Threads", before - available() <= 1);
        check_all();
        check_every = 1;
        printf("threads, unit %u: 8 with %lu steps each, then 5\n", (unsigned)unit_now, calls);
        fflush(stdout);
    }
}

/* ---- Speed ---- */

static double now(void)
{
#ifdef _WIN32
    return (double)clock() / CLOCKS_PER_SEC;
#else
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (double)t.tv_sec + (double)t.tv_nsec / 1e9;
#endif
}
static void speed(void)
{
    static uint32_t held[1000];
    double from;
    unit_now = PAGE;
    fresh();
    check_every = 0;
    from = now();
    for (uint32_t i = 0; i < 1000000; i++) {
        const uint32_t k = i % 1000;
        if (held[k]) K(17, held[k]);
        held[k] = K(15, 8 + (i * 37) % 500, 0);
    }
    printf("speed: 1,000,000 small pool takes and as many frees, 1000 blocks alive: %.3f s\n", now() - from);
    from = now();
    for (uint32_t i = 0; i < 1000000; i++) K(173, 0x10000 + i % 0x200000);
    printf("speed: 1,000,000 times 173: %.3f s\n", now() - from);
    from = now();
    for (uint32_t i = 0; i < 1000000; i++) K(175, 0x10000 + i % 0x100000, 0x3000, i & 1);
    printf("speed: 1,000,000 times 175 over 3 or 4 pages: %.3f s\n", now() - from);
    from = now();
    for (uint32_t i = 0; i < 100000; i++) { take(0, 0, PAGE, BOTH, 4); give(v.base, 0, RELEASE); }
    printf("speed: 100,000 times 184 and 199 for one page (without the cost of showing): %.3f s\n", now() - from);
    from = now();
    for (uint32_t i = 0; i < 100; i++) { take(0, 0, 0x03000000, BOTH, 4); give(v.base, 0, RELEASE); }
    printf("speed: 184 and 199 for 48 MB: %.2f ms (the lock is held meanwhile)\n", (now() - from) * 10);
    check_every = 1;
}

/* ---- Round 2 (ROUND-2.md) ---- */

static void stretch_reset(void) { stretch_longest = 0; stretch_calls_most = 0; }
static void stretch_print(const char *what) /* single thread: nobody else writes the two numbers now */
{
    printf("round 2, longest stretch of the lock: %-52s %7.3f ms, %u calls of show/hide/rights\n", what, stretch_longest * 1e3, stretch_calls_most);
}

/* The calls of ROUND-2.md part 1, with the stand-ins (arrays). */
static void round2_stretches(void)
{
    uint32_t a;
    unit_now = PAGE;
    fresh();
    check_every = 0;
    stretch_reset(); SAME("R60", take(0, 0, 0x03000000, BOTH, 4), 0); stretch_print("184, 48 MB in one piece");
    a = v.base;
    stretch_reset(); SAME("R60", give(a, 0, RELEASE), 0); stretch_print("199, the same 48 MB");
    { /* 28 MB on scattered RAM: every second page of 56 MB held by 165 first */
        static uint32_t held[7168];
        for (uint32_t i = 0; i < 7168; i++) held[i] = K(165, PAGE);
        for (uint32_t i = 0; i < 7168; i += 2) if (held[i]) K(171, held[i]);
        stretch_reset(); a = take(0, 0, 0x01C00000, BOTH, 4) ? 0 : v.base; stretch_print("184, 28 MB on scattered RAM (if there is room)");
        if (a) { stretch_reset(); give(a, 0, RELEASE); stretch_print("199, the same 28 MB"); }
        for (uint32_t i = 1; i < 7168; i += 2) if (held[i]) K(171, held[i]);
    }
    stretch_reset(); SAME("R60", take(0, 0, 0x7FF00000 - 0x7FE00000 + 0x40000000, RESERVE, 4), 0); a = v.base;
    take(a, 0, PAGE, COMMIT, 4);
    stretch_reset(); give(a, 0, RELEASE); stretch_print("199, a reservation of 1 GB with one page of RAM");
    stretch_reset(); a = K(165, 0x02800000); stretch_print("165, 40 MB");
    if (a) K(171, a);
    stretch_reset(); SAME("R60", take(0, 0, 0x10000, BOTH, 4), 0); stretch_print("184, 64 KB");
    give(v.base, 0, RELEASE);
    stretch_reset(); a = K(15, 100, 1); K(17, a); stretch_print("15 and 17, a small block");
    check_all();
    check_every = 1;
}

/* ROUND-2.md part 2: the tests that were missing. */
static void round2_missing(void)
{
    static const uint32_t bad[] = { 0x1004, 0x10004, 0x80000004 };
    unit_now = PAGE;
    fresh();
    for (unsigned i = 0; i < 3; i++) R(10, take(0, 0, PAGE, BOTH, bad[i]) == 0xC0000045);
    R(13, K(166, PAGE, 0, 0x83FFFFFF, 0, 4) == 0x83FEA000); /* bit 31 of Highest stays: the whole RAM is allowed */
    R(13, K(166, PAGE, 0x00800000, 0x80800000, 0, 4) == 0x83FE9000); /* the highest free page below the system's pages */
}

/* Eight threads lock and unlock ONE page: the count must come out exact (number 61 of round 1). */
static uint32_t one_page;
static void one_page_locker(void *with)
{
    (void)with;
    for (unsigned i = 0; i < 20000; i++) { K(175, one_page, 1, 0); K(175, one_page, 1, 1); K(176, one_page - W, 0); K(176, one_page - W, 1); }
}

/* 173, 175 and 17 on a thread's own memory while another commits and releases 48 MB: right answers, longest wait. */
static atomic_int big_done;
static void big_committer(void *with)
{
    Vars x;
    (void)with;
    vars_make(&x);
    for (unsigned i = 0; i < 6; i++) {
        if (!take_with(&x, 0, 0, 0x03000000, BOTH, 4)) give_with(&x, x.base, 0, RELEASE);
        if (!take_with(&x, 0, 0, 0x01000000, RESERVE, 4)) { /* scattered: 64 pieces of 128 KB, every second */
            const uint32_t b = x.base;
            for (uint32_t k = 0; k < 64; k += 2) take_with(&x, b + k * 0x40000, 0, 0x20000, COMMIT, 4);
            give_with(&x, b, 0, RELEASE);
        }
    }
    xk_memory_give(x.page);
    big_done = 1;
}
static double asker_longest;
static void small_asker(void *with)
{
    const uint32_t mine = K(165, 3 * PAGE);
    (void)with;
    if (!mine) { fail("R64", __LINE__, "no memory for the asker"); return; }
    while (!big_done) {
        const double from = clock_now();
        uint32_t b;
        if (K(173, mine + PAGE) != mine + PAGE - W) fail("R62", __LINE__, "173 on its own memory");
        K(175, mine, 3 * PAGE, 0); K(175, mine, 3 * PAGE, 1);
        b = K(15, 64, 7);
        if (b) K(17, b);
        if (clock_now() - from > asker_longest) asker_longest = clock_now() - from;
    }
    K(171, mine);
}

static void round2_threads(void)
{
    Thread t[8];
    unit_now = PAGE;
    fresh();
    check_every = 0;
    one_page = K(165, PAGE);
    for (int i = 0; i < 8; i++) t[i] = thread_start(one_page_locker, NULL);
    for (int i = 0; i < 8; i++) thread_join(t[i]);
    R(48, xk_group6_locks(one_page - W) == 0);
    K(171, one_page);
    big_done = 0;
    asker_longest = 0;
    t[0] = thread_start(big_committer, NULL);
    t[1] = thread_start(small_asker, NULL);
    thread_join(t[0]);
    thread_join(t[1]);
    printf("round 2: longest single 173+175+175+15+17 beside commits of 48 MB: %.3f ms\n", asker_longest * 1e3);
    check_all();
    check_every = 1;
}

/* ---- Round 2, third writer: the "between" call, show failing in the k-th stretch, scattered RAM, R14, R59, R60 to R65 ---- */

/* Every free page is taken by 165, one at a time; then every second one is given back until `free_pages` are free, so that the
 * RAM that is free lies in single pages ("RAM in single pages" of ROUND-2.md). */
static uint32_t scatter_held[PAGES], scatter_freed[PAGES];
static unsigned scatter_count, scatter_freed_count;
static void scatter(unsigned free_pages)
{
    unsigned freed = 0;
    scatter_count = 0;
    scatter_freed_count = 0;
    for (uint32_t a; scatter_count < PAGES && (a = K(165, PAGE)) != 0;) scatter_held[scatter_count++] = a;
    for (unsigned i = 0; i < scatter_count && freed < free_pages; i += 2, freed++) {
        K(171, scatter_held[i]);
        scatter_freed[scatter_freed_count++] = scatter_held[i];
        scatter_held[i] = 0;
    }
}
static void unscatter(void)
{
    for (unsigned i = 0; i < scatter_count; i++)
        if (scatter_held[i]) K(171, scatter_held[i]);
    scatter_count = 0;
}

static Vars bv; /* the variables of the "between" call: another page than those of the call at work */
static uint32_t between_target, between_old, between_before, between_new, between_shows; /* between_shows: show calls before the call */
static int between_kind, between_low, between_went;
static uint32_t between_last;
static unsigned between_calls;
static void between_check(void)
{
    const char *wrong = xk_group6_sound();
    uint32_t got;
    between_calls++;
    if (wrong) fail("R62 (soundness between two stretches)", __LINE__, "%s", wrong);
    got = K(173, between_target);
    K(175, between_target, PAGE, 0); /* locks and unlocks: the count must come out as before (R48, R62) */
    K(175, between_target, PAGE, 1);
    stat_with(&bv);
    R(54, bv.stat[1] == PAGES && bv.stat[2] <= PAGES && bv.stat[3] / PAGE + bv.stat[2] + bv.stat[5] + bv.stat[6] + bv.stat[7] + bv.stat[8] <= PAGES);
    if (between_kind == 1) { /* a commit into a reservation: nothing there until the call is done; the RAM counts as given out at once */
        /* All new pages come at once in one stretch (then only the call's own marks are taken off): before it 173 and 179 answer
         * nothing, after it the RAM and the rights, and never again nothing. */
        const uint32_t rights = K(179, between_target);
        R(62, K(180, between_target) == 0 && (got == 0) == (rights == 0));
        if (got && show_calls - between_shows != between_new) fail("R62", __LINE__, "173 answers before every page of the commit is shown");
        if (!got) /* 176 on RAM that the commit has chosen: held by nobody until it is there */
            for (unsigned k = 0; k < scatter_freed_count; k += 97) {
                const uint32_t physical = scatter_freed[k] - W;
                K(176, physical, 0);
                if (xk_group6_locks(physical)) {
                    fail("R62", __LINE__, "176 locked RAM 0x%X of the commit at work", (unsigned)physical);
                    K(176, physical, 1);
                }
            }
        if (got) between_went = 1;
        else if (between_went) fail("R62", __LINE__, "a page of the commit at work was there and then not again");
        /* round 3: the commit chooses its RAM unit by unit (R60), each counted as given out at once (R62): available goes down
         * step by step to before - new, never up again in the middle */
        R(62, bv.stat[2] <= between_before && bv.stat[2] >= between_before - between_new);
        if (between_low && bv.stat[2] > between_last && !show_failed) fail("R62", __LINE__, "available pages went up again in the middle of a commit");
        if (bv.stat[2] < between_before) between_low = 1;
        between_last = bv.stat[2];
    } else if (between_kind == 2) { /* a release: the old answer, then nothing for good */
        R(62, got == between_old || got == 0);
        if (got == 0) between_went = 1;
        else if (between_went) fail("R62", __LINE__, "173 answers again after it had answered nothing");
    }
}

static void round3_between(void)
{
    uint32_t b, calls;
    unit_now = PAGE;
    fresh();
    check_every = 0;
    vars_make(&bv);
    SAME("R62", take(0, 0, 0x00800000, RESERVE, 4), 0);
    b = v.base;
    scatter(2048);
    /* a commit of 8 MB on RAM in single pages: 2048 calls of show */
    between_kind = 1;
    between_target = b + 0x00400000;
    between_before = available();
    between_new = 2048;
    between_low = 0;
    between_last = between_before;
    between_went = 0;
    between_calls = 0;
    calls = show_calls;
    between_shows = show_calls;
    between = between_check;
    between_here = 1;
    SAME("R62", take(b, 0, 0x00800000, COMMIT, 4), 0);
    between_here = 0;
    between = NULL;
    R(62, between_low && between_calls > 100 && K(173, between_target) != 0 && available() == between_before - between_new);
    R(60, show_calls - calls == 2048);
    R(61, K(179, between_target) == 4);
    printf("round 3: commit of 8 MB on single pages: %u gaps of the lock, each checked\n", between_calls);
    /* its release; its first page is locked, the line of R49 must come although the release spans many stretches */
    K(175, b, PAGE, 0);
    note_length = 0;
    note_all[0] = 0;
    between_kind = 2;
    between_old = K(173, between_target);
    between_went = 0;
    between_calls = 0;
    between = between_check;
    between_here = 1;
    SAME("R62", give(b, 0, RELEASE), 0);
    between_here = 0;
    between = NULL;
    R(62, between_went && between_calls > 100 && K(173, between_target) == 0 && available() == between_before);
    R(49, strstr(note_all, "NtFreeVirtualMemory: memory given back while it was locked") != NULL);
    printf("round 3: its release: %u gaps of the lock, each checked\n", between_calls);
    unscatter();
    check_all();
    xk_memory_give(bv.page);
    check_every = 1;
}

/* xk_pages_show fails in the k-th stretch of a commit: everything is as before (R9, R62). */
static void round3_fifth(void)
{
    static const unsigned at[] = { 5, 9, 40, 300 };
    unit_now = PAGE;
    fresh();
    check_every = 0;
    vars_make(&bv);
    scatter(4096);
    for (unsigned i = 0; i < sizeof at / sizeof at[0]; i++) {
        uint32_t before[9];
        uint64_t state;
        stat_with(&bv);
        memcpy(before, bv.stat, sizeof before);
        state = host_state();
        between_kind = 0;
        between_target = 0x00010000;
        between = between_check; /* soundness at every gap, also while it is taken back */
        between_here = 1;
        stretches = 0;
        fail_show_stretch = at[i];
        show_failed = 0;
        R(9, take(0, 0, 0x01000000, BOTH, 4) == 0xC0000017 && show_failed);
        between_here = 0;
        between = NULL;
        fail_show_stretch = 0;
        stat_with(&bv);
        R(62, !memcmp(before, bv.stat, sizeof before) && host_state() == state);
        check_all();
    }
    R(60, take(0, 0, 0x01000000, BOTH, 4) == 0); /* and afterwards it works */
    give(v.base, 0, RELEASE);
    unscatter();
    xk_memory_give(bv.page);
    check_all();
    check_every = 1;
}

/* ROUND-2.md part 2: R14 and R59. */
static void round3_missing(void)
{
    uint32_t a[5];
    const char *at;
    unsigned lines = 0;
    unit_now = PAGE;
    { /* round 3: the image at physical 0x01000000, so physical page 0 is free; an alignment of exactly 64 MB fits only there */
        const XkMemoryPiece image_high = { image_piece.address, image_piece.bytes, 0x01000000u, image_piece.rights, image_piece.use };
        const XkMemorySetup setup = { 0x10000, 0x7FFEFFFF, unit_now, &image_high, 1 };
        host_unit = unit_now / PAGE;
        R(14, start_exempt(&setup) == 1); /* before the test's own variables, which would take page 0 */
        SAME("R14", K(166, PAGE, 0, 0xFFFFFFFF, 0x04000000, 4), W);
        SAME("R14", K(173, W), 0);
        K(171, W);
    }
    fresh();
    a[0] = K(15, 104, 0x54534554); a[1] = K(15, 48, 0x61616161); a[2] = K(15, 304, 0x54534554); a[3] = K(15, 72, 0x62626262);
    a[4] = K(15, 504, 0x54534554);
    note_length = 0;
    note_all[0] = 0;
    xk_group6_note_counts();
    for (at = note_all; (at = strstr(at, "(0x54534554)")) != NULL; at++) lines++;
    R(59, lines == 1 && strstr(note_all, "TEST (0x54534554) holds 912 bytes in 3 blocks"));
    for (unsigned i = 0; i < 5; i++) K(17, a[i]);
}

/* ROUND-2.md part 1 with RAM in single pages: 28 MB, 7168 calls of show; each stretch at most 16 calls (the stand-ins). */
static void round3_scattered(void)
{
    uint32_t calls;
    unit_now = PAGE;
    fresh();
    check_every = 0;
    scatter(7168);
    stretch_reset();
    calls = show_calls;
    R(60, take(0, 0, 0x01C00000, BOTH, 4) == 0 && show_calls - calls == 7168);
    stretch_print("184, 28 MB on RAM in single pages (7168 calls of show)");
    stretch_reset();
    calls = hide_calls;
    R(61, give(v.base, 0, RELEASE) == 0 && hide_calls - calls == 7168);
    stretch_print("199, the same 28 MB");
    R(60, stretch_calls_most <= STRETCH_CALLS_MOST);
    /* 182 over the same kind of memory: rights cut where RAM isn't neighbouring (R61), stretches (R60) */
    SAME("R61", take(0, 0, 0x00400000, BOTH, 4), 0);
    stretch_reset();
    K(182, v.base, 0x00400000, 2);
    stretch_print("182, 4 MB on RAM in single pages");
    R(61, K(179, v.base + 0x3FF000) == 2);
    stretch_reset();
    SAME("R65", ask(v.base), 0);
    stretch_print("217, the same 4 MB");
    give(v.base, 0, RELEASE);
    unscatter();
    check_all();
    check_every = 1;
}

/* ---- Round 3: zeros and notes of one stretch (R60), the second lock never in 15, 17, 23, 173, 175, 176 (R63, R64) ---- */
static void rubbish_free_ram(void) /* RAM that nobody holds (no window rights, not shown) gets rubbish, so new zeros can be counted */
{
    for (uint32_t page = 0; page < PAGES; page++)
        if (!window_rights[page] && !shown_at[page]) memset(ram + (size_t)page * 4096u, 0x5A, 4096u);
}
static void round3_zeros(void)
{
    uint32_t a;
    unit_now = PAGE;
    fresh();
    check_every = 0;
    rubbish_free_ram();
    zero_most = 0;
    notes_most = 0;
    zero_watch = 1;
    a = K(165, 0x02800000);                       /* 40 MB */
    R(60, a != 0);
    if (a) K(171, a);
    a = K(15, 0x00100000, 0x5A45524F);             /* 1 MB of pool */
    R(60, a != 0);
    if (a) K(17, a);
    SAME("R60", take(0, 0, 0x03000000, BOTH, 4), 0); /* 48 MB in one piece */
    SAME("R60", give(v.base, 0, RELEASE), 0);
    { /* 8 MB on scattered RAM: every second page held by 165 */
        static uint32_t held[4096];
        zero_watch = 0; /* the watch scans all RAM at every lock: not for these 6000 small calls */
        for (uint32_t i = 0; i < 4096; i++) held[i] = K(165, PAGE);
        for (uint32_t i = 0; i < 4096; i += 2) if (held[i]) K(171, held[i]);
        rubbish_free_ram();
        zero_watch = 1;
        SAME("R60", take(0, 0, 0x00800000, BOTH, 4), 0);
        SAME("R60", give(v.base, 0, RELEASE), 0);
        zero_watch = 0;
        for (uint32_t i = 1; i < 4096; i += 2) if (held[i]) K(171, held[i]);
    }
    R(60, zero_most <= 16u);
    printf("round 3: most zero pages written in one stretch %u, most page notes in one stretch %u\n", zero_most, (unsigned)notes_most);
    /* notes: 217 over a reservation of 1 GB, 182 and 175 over 64 MB of contiguous memory, 168 growing the chip's piece */
    notes_most = 0;
    SAME("R60", take(0, 0, 0x40000000, RESERVE, 4), 0);
    a = v.base;
    SAME("R60", ask(a + 0x20000000), 0);
    SAME("R60", give(a, 0, RELEASE), 0);
    a = K(165, 0x02000000);
    R(60, a != 0);
    if (a) {
        K(182, a, 0x02000000, 0x404); K(175, a, 0x02000000, 0); K(175, a, 0x02000000, 1); K(171, a);
    }
    R(60, notes_most <= STRETCH_NOTES_MOST);
    printf("round 3: most page notes in one stretch, 217/182/175 over long ranges %u\n", (unsigned)notes_most);
    check_every = 1;
    check_all();
}

static atomic_int holder_has, quick_done;
static void second_lock_holder(void *unused)
{
    (void)unused;
    xk_memory_work_begin();
    atomic_store(&holder_has, 1);
    {
        const double until = clock_now() + 2.0;
        while (!atomic_load(&quick_done) && clock_now() < until) { }
    }
    if (!atomic_load(&quick_done)) fail("R64", __LINE__, "15, 17, 23, 173, 175, 176 waited for a call that holds the second lock");
    xk_memory_work_end();
}
static void round3_quick(void)
{
    Thread t;
    uint32_t small, large;
    unit_now = PAGE;
    fresh();
    check_every = 0;
    atomic_store(&holder_has, 0);
    atomic_store(&quick_done, 0);
    t = thread_start(second_lock_holder, NULL);
    while (!atomic_load(&holder_has)) { }
    small = K(15, 64, 0x4B434951);
    large = K(15, 0x00020000, 0x4B434951);
    R(64, small && large);
    R(64, K(23, small) == 64);
    K(175, small, 64, 0); K(175, small, 64, 1);
    K(176, small - W, 0); K(176, small - W, 1);
    R(64, K(173, large) == large - W);
    K(17, small); K(17, large);
    atomic_store(&quick_done, 1);
    thread_join(t);
    check_every = 1;
    check_all();
}

static void round3(void)
{
    round3_zeros();
    round3_quick();
    round3_missing();
    round3_scattered();
    round3_between();
    round3_fifth();
}

/* Threads: one commits and releases at ONE reservation, a second commits and releases other parts of it, a third asks 173 for
 * its addresses (answers must be 0 or RAM with the same offset in the page), a fourth calls 181 (R54, R65). */
static uint32_t shared_base;
static atomic_int shared_done;
static void shared_worker(void *with)
{
    Vars x;
    const uint32_t part = (uint32_t)(uintptr_t)with;
    vars_make(&x);
    for (unsigned i = 0; i < 40; i++) {
        if (!take_with(&x, shared_base + part * 0x00400000, 0, 0x00400000, COMMIT, 4))
            give_with(&x, shared_base + part * 0x00400000, 0x00400000, DECOMMIT);
    }
    xk_memory_give(x.page);
    atomic_fetch_add(&shared_done, 1);
}
static void shared_asker(void *with)
{
    (void)with;
    while (shared_done < 2) {
        for (uint32_t k = 0; k < 0x00800000; k += 0x00100000 + 0x123) {
            const uint32_t got = K(173, shared_base + k);
            if (got && (got >= RAM || got % PAGE != (shared_base + k) % PAGE)) fail("R62", __LINE__, "173 gave 0x%X", (unsigned)got);
        }
    }
}
static void shared_counter(void *with)
{
    Vars x;
    (void)with;
    vars_make(&x);
    while (shared_done < 2) {
        stat_with(&x);
        if (!(x.stat[1] == PAGES && x.stat[2] <= PAGES && x.stat[3] / PAGE + x.stat[2] + x.stat[5] + x.stat[6] + x.stat[7] + x.stat[8] <= PAGES))
            fail("R65", __LINE__, "181 numbers don't add up");
    }
    xk_memory_give(x.page);
}
static void round3_threads(void)
{
    Thread t[4];
    unit_now = PAGE;
    fresh();
    check_every = 0;
    SAME("R63", take(0, 0, 0x00800000, RESERVE, 4), 0);
    shared_base = v.base;
    shared_done = 0;
    t[0] = thread_start(shared_worker, (void *)(uintptr_t)0);
    t[1] = thread_start(shared_worker, (void *)(uintptr_t)1);
    t[2] = thread_start(shared_asker, NULL);
    t[3] = thread_start(shared_counter, NULL);
    for (int i = 0; i < 4; i++) thread_join(t[i]);
    R(63, ask(shared_base) == 0 && v.info[4] == 0x2000); /* both parts given back: reserved only */
    R(64, available() > 0);
    R(65, stat_with(&v) == 0);
    give(shared_base, 0, RELEASE);
    check_all();
    check_every = 1;
}

/* ---- Round 4: what round 3's tests could not see (verifier's findings 1 to 4) ---- */

/* Finding 1 (fault 73): the choose step of a commit at units above one page, right after the usual start, and with RAM scattered
 * by unit: every stretch at most 16384 page notes (the stand-in's check at every unlock). */
static void round4_choose(void)
{
    static const uint32_t units[] = { 4096, 16384, 65536 };
    static const uint32_t sizes[] = { 0x02000000, 0x03000000 };
    static uint32_t held[PAGES];
    for (unsigned u = 0; u < 3; u++) {
        for (unsigned s = 0; s < 2; s++) {
            unit_now = units[u];
            fresh();
            check_every = 0;
            notes_most = 0;
            SAME("R60", take(0, 0, sizes[s], BOTH, 4), 0);
            R(60, notes_most <= STRETCH_NOTES_MOST);
            printf("round 4: unit %u, commit of %u MB after the start: most page notes in one stretch %u\n", (unsigned)units[u], (unsigned)(sizes[s] >> 20), (unsigned)notes_most);
            SAME("R60", give(v.base, 0, RELEASE), 0);
            check_all();
        }
        if (units[u] == 4096) continue;
        { /* every second RAM unit held by single pages: the choose step looks at twice as many units */
            const uint32_t per = units[u] / PAGE;
            uint32_t count = 0, a;
            unit_now = units[u];
            fresh();
            check_every = 0;
            while (count < PAGES && (a = K(165, PAGE)) != 0) held[count++] = a;
            for (uint32_t i = 0; i < count; i++)
                if (((held[i] - W) / PAGE / per) % 2u == 0) { K(171, held[i]); held[i] = 0; }
            for (unsigned s = 0; s < 2; s++) {
                notes_most = 0;
                SAME("R60", take(0, 0, sizes[s] / 2u, BOTH, 4), 0);
                R(60, notes_most <= STRETCH_NOTES_MOST);
                printf("round 4: unit %u, commit of %u MB on every second RAM unit: most page notes in one stretch %u\n", (unsigned)units[u], (unsigned)(sizes[s] >> 21), (unsigned)notes_most);
                SAME("R60", give(v.base, 0, RELEASE), 0);
            }
            for (uint32_t i = 0; i < count; i++) if (held[i]) K(171, held[i]);
            check_all();
        }
    }
    check_every = 1;
}

/* Finding 2 (fault V1): zeros of mid-sized pieces (128 KB, 1 MB, 2 MB) are written outside the lock too: at most 16 new pages of
 * zeros in one stretch. Free RAM gets rubbish before each piece, so pages that were zeros already don't hide anything. */
static void round4_zeros(void)
{
    static const uint32_t sizes[] = { 0x00020000, 0x00100000, 0x00200000 };
    unit_now = PAGE;
    fresh();
    check_every = 0;
    zero_most = 0;
    for (unsigned s = 0; s < 3; s++) {
        uint32_t a;
        rubbish_free_ram();
        zero_watch = 1;
        SAME("R60", take(0, 0, sizes[s], BOTH, 4), 0);
        R(8, filled(v.base, sizes[s]) == 0);
        zero_watch = 0;
        SAME("R60", give(v.base, 0, RELEASE), 0);
        rubbish_free_ram();
        zero_watch = 1;
        a = K(165, sizes[s]);
        R(60, a != 0);
        zero_watch = 0;
        if (a) { R(8, filled(a, sizes[s]) == 0); K(171, a); }
        rubbish_free_ram();
        zero_watch = 1;
        a = K(166, sizes[s], 0, 0xFFFFFFFF, 0, 0x404);
        R(60, a != 0);
        zero_watch = 0;
        if (a) { R(8, filled(a, sizes[s]) == 0); K(171, a); }
    }
    R(60, zero_most <= 16u);
    printf("round 4: pieces of 128 KB, 1 MB, 2 MB (184, 165, 166): most zero pages written in one stretch %u\n", zero_most);
    check_every = 1;
    check_all();
}

/* Finding 3 (fault V4): 175, 178 and 182 over long ranges, counted by what they must read: a page below the window with RAM is
 * two notes (address and RAM), a reserved page without RAM one, a window page two (its RAM note read and written). The call must
 * take the lock at least ceil(notes / 16384) times. */
static unsigned takes_of(unsigned number, uint32_t a0, uint32_t a1, uint32_t a2)
{
    const unsigned before = atomic_load(&lock_count);
    K(number, a0, a1, a2);
    return atomic_load(&lock_count) - before;
}
#define AT_LEAST(notes) (((notes) + STRETCH_NOTES_MOST - 1u) / STRETCH_NOTES_MOST)
static void round4_ranges(void)
{
    const uint32_t size = 0x03000000, pages = 0x03000000 / PAGE;
    unsigned t[4];
    uint32_t b, a;
    unit_now = PAGE;
    fresh();
    check_every = 0;
    /* committed virtual memory: 48 MB, 12288 pages, 24576 notes */
    SAME("R60", take(0, 0, size, BOTH, 4), 0);
    b = v.base;
    t[0] = takes_of(175, b, size, 0);
    t[1] = takes_of(175, b, size, 1);
    t[2] = takes_of(182, b, size, 2);
    R(60, t[0] >= AT_LEAST(2u * pages) && t[1] >= AT_LEAST(2u * pages) && t[2] >= AT_LEAST(2u * pages));
    R(48, xk_group6_locks(K(173, b)) == 0 && xk_group6_locks(K(173, b + size - PAGE)) == 0);
    R(47, K(179, b) == 2 && K(179, b + size - PAGE) == 2);
    printf("round 4: 175, 175, 182 over 48 MB committed: %u, %u, %u lock takes (at least %u)\n", t[0], t[1], t[2], AT_LEAST(2u * pages));
    SAME("R60", give(b, 0, RELEASE), 0);
    /* a reservation of 1 GB with nothing committed: 262144 address notes */
    SAME("R60", take(0, 0, 0x40000000, RESERVE, 4), 0);
    b = v.base;
    t[0] = takes_of(175, b, 0x40000000, 0);
    t[1] = takes_of(182, b, 0x40000000, 2);
    R(60, t[0] >= AT_LEAST(0x40000u) && t[1] >= AT_LEAST(0x40000u));
    printf("round 4: 175, 182 over 1 GB reserved only: %u, %u lock takes (at least %u)\n", t[0], t[1], AT_LEAST(0x40000u));
    SAME("R60", give(b, 0, RELEASE), 0);
    /* 48 MB of contiguous memory: 178 on and off, 175 lock and unlock */
    a = K(165, size);
    R(60, a != 0);
    if (a) {
        t[0] = takes_of(178, a, size, 1);
        t[1] = takes_of(178, a, size, 0);
        t[2] = takes_of(175, a, size, 0);
        t[3] = takes_of(175, a, size, 1);
        R(60, t[0] >= AT_LEAST(2u * pages) && t[1] >= AT_LEAST(2u * pages) && t[2] >= AT_LEAST(2u * pages) && t[3] >= AT_LEAST(2u * pages));
        R(48, xk_group6_locks(a - W) == 0 && xk_group6_locks(a - W + size - PAGE) == 0);
        printf("round 4: 178, 178, 175, 175 over 48 MB contiguous: %u, %u, %u, %u lock takes (at least %u)\n", t[0], t[1], t[2], t[3], AT_LEAST(2u * pages));
        K(171, a);
        R(18, K(180, a) == 0);
    }
    check_every = 1;
    check_all();
}

/* Finding 4 (faults V3 and 1c): the "taken meanwhile" paths, with the same-thread hook. */
static uint32_t grab_before, grab_piece[64], grab_count, grab_notes;
static int grab_mode, grab_done;
static unsigned grab_calls;
static void between_grab(void)
{
    const uint32_t notes = notes_last; /* before the hook's own calls change it */
    const char *wrong = xk_group6_sound();
    grab_calls++;
    if (wrong) fail("R62 (soundness between two stretches)", __LINE__, "%s", wrong);
    stat_with(&bv);
    R(54, bv.stat[1] == PAGES && bv.stat[2] <= PAGES && bv.stat[3] / PAGE + bv.stat[2] + bv.stat[5] + bv.stat[6] + bv.stat[7] + bv.stat[8] <= PAGES);
    if (grab_done) return;
    if (grab_mode == 1) { /* the first gap of a window piece: one page, the highest free one */
        grab_notes = notes;
        grab_piece[grab_count++] = K(165, PAGE);
        grab_done = 1;
    } else if (grab_mode == 2 && bv.stat[2] < grab_before) { /* the commit has begun to choose: take all RAM that is left */
        uint32_t size = bv.stat[2] * PAGE;
        while (size >= PAGE && grab_count < 64) {
            const uint32_t a = K(165, size);
            if (a) grab_piece[grab_count++] = a;
            else size /= 2u;
        }
        grab_done = 1;
    }
}
static void round4_claim(void)
{
    const uint32_t size = 0x02000000;
    for (unsigned which = 0; which < 2; which++) {
        uint32_t alone, got, before[9];
        unit_now = PAGE;
        fresh();
        check_every = 0;
        vars_make(&bv);
        stat_with(&bv);
        memcpy(before, bv.stat, sizeof before);
#define TAKE_IT() (which ? K(166, size, 0, 0x03FFFFFF, 0, 0x404) : K(165, size))
        alone = TAKE_IT(); /* the place alone */
        R(62, alone != 0);
        K(171, alone);
        grab_mode = 1; grab_done = 0; grab_count = 0; grab_calls = 0; grab_notes = 0;
        between = between_grab;
        between_here = 1;
        got = TAKE_IT();
        between_here = 0;
        between = NULL;
#undef TAKE_IT
        /* the hook came after the search (8192 notes), took a page inside the place found, and the call found another place */
        R(62, grab_done && grab_count == 1 && grab_notes >= size / PAGE);
        R(62, grab_piece[0] >= alone && grab_piece[0] < alone + size);
        R(62, got != 0 && got + size <= grab_piece[0]);
        R(18, K(180, grab_piece[0]) == PAGE && K(173, grab_piece[0]) == grab_piece[0] - W);
        R(15, K(179, got) == (which ? 0x404u : 4u) && K(180, got) == size);
        printf("round 4: %s of 32 MB, a page taken at the gap after its search (%u notes): 0x%X alone, 0x%X now, the hook's page 0x%X, %u gaps\n",
               which ? "166" : "165", (unsigned)grab_notes, (unsigned)alone, (unsigned)got, (unsigned)grab_piece[0], grab_calls);
        check_all();
        if (got) K(171, got);
        K(171, grab_piece[0]);
        stat_with(&bv);
        R(54, !memcmp(before, bv.stat, sizeof before));
        xk_memory_give(bv.page);
        check_all();
    }
    check_every = 1;
}
static void round4_one_c(void)
{
    static const uint32_t units[] = { 4096, 16384 };
    const uint32_t size = 0x03000000;
    for (unsigned u = 0; u < 2; u++) {
        uint32_t b, before[9], status;
        uint64_t state;
        unit_now = units[u];
        fresh();
        check_every = 0;
        vars_make(&bv);
        SAME("R62", take(0, 0, size, RESERVE, 4), 0);
        b = v.base;
        stat_with(&bv);
        memcpy(before, bv.stat, sizeof before);
        state = host_state();
        grab_before = before[2];
        grab_mode = 2; grab_done = 0; grab_count = 0; grab_calls = 0;
        between = between_grab;
        between_here = 1;
        status = take(b, 0, size, COMMIT, 4);
        between_here = 0;
        between = NULL;
        R(9, grab_done && status == 0xC0000017);
        printf("round 4: unit %u, all RAM taken during the choose step of a 48 MB commit: 0x%X, %u pieces taken, %u gaps\n",
               (unsigned)units[u], (unsigned)status, (unsigned)grab_count, grab_calls);
        check_all();
        for (uint32_t i = 0; i < grab_count; i++) K(171, grab_piece[i]);
        stat_with(&bv);
        R(62, !memcmp(before, bv.stat, sizeof before) && host_state() == state);
        R(37, ask(b) == 0 && asked(b, b, 4, size, 0x2000, 0, 0x20000));
        check_all();
        SAME("R9", take(b, 0, size, COMMIT, 4), 0); /* afterwards it works */
        SAME("R9", give(b, 0, RELEASE), 0);
        xk_memory_give(bv.page);
        check_all();
    }
    check_every = 1;
}

static void round4(void)
{
    round4_choose();
    round4_zeros();
    round4_ranges();
    round4_claim();
    round4_one_c();
}

static void rules(void)
{
    static const uint32_t units[] = { 4096, 16384, 65536 };
    rules_shape();
    rules_before_start();
    for (unsigned u = 0; u < 3 && !failures; u++) {
        unit_now = units[u];
        rules_setup();
        table_asking();
        table_giving();
        table_contiguous();
        table_pool();
        table_rights();
        table_restart();
        table_variables();
        rules_virtual();
        rules_undo();
        rules_contiguous();
        rules_pool();
        rules_questions();
        rules_zeros();
        rules_neighbours();
        printf("rules and tables, unit %u: done\n", (unsigned)unit_now);
        fflush(stdout);
    }
}

int main(int count, char **word)
{
    static const uint32_t units[] = { 4096, 16384, 65536 };
    const char *what = count > 1 ? word[1] : "all";
    const unsigned long calls = count > 2 ? strtoul(word[2], NULL, 10) : 20000;
    const uint32_t from_seed = count > 3 ? (uint32_t)strtoul(word[3], NULL, 10) : 1;
    const int all = !strcmp(what, "all");
    ram_block = malloc(RAM + 2 * GUARD);
    note_all = malloc(1000000);
    if (!ram_block || !note_all) return 2;
    ram = ram_block + GUARD;
    note_all[0] = 0;
    memset(ram_block, 0xA5, RAM + 2 * GUARD);
    mutex_make(&memory_mutex);
    mutex_make(&note_mutex);
    mutex_make(&work_mutex);
    if (all || !strcmp(what, "rules")) rules();
    if (all || !strcmp(what, "round2")) { round2_missing(); round2_stretches(); }
    if (all || !strcmp(what, "round2") || !strcmp(what, "threads")) round2_threads();
    if (all || !strcmp(what, "round2") || !strcmp(what, "round3")) round3();
    if (all || !strcmp(what, "round2") || !strcmp(what, "threads") || !strcmp(what, "round3")) round3_threads();
    if (all || !strcmp(what, "round4")) round4();
    if (all || !strcmp(what, "random")) for (unsigned u = 0; u < 3 && !failures; u++) random_run(units[u], calls, from_seed + u);
    if (all || !strcmp(what, "threads")) threads(all ? 4000 : calls);
    if (!strcmp(what, "speed")) speed();
    if (all) {
        for (unsigned i = 1; i < 66; i++) {
            printf("R%u: %u checks%s", i, rule_checks[i], i % 6 ? "   " : "\n");
            if (!rule_checks[i]) fail("Coverage", __LINE__, "no check for R%u", i);
        }
        printf("\ntables: %u checks\n", table_checks);
    }
    if (!failures) printf("ALL PASSED\n");
    else printf("%u FAILED\n", (unsigned)failures);
    free(ram_block);
    free(note_all);
    return failures ? 1 : 0;
}
