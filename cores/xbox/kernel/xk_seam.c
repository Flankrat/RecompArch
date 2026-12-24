/* SPDX-License-Identifier: MIT
 * Copyright (c) 2026 RecompArch contributors
 *
 * Which kernel function a game's import gets, xboxrecomp's or ours, and how ours is called. See xk_seam.h.
 *
 * The lists below (groups, defaults, sets) are the only things a new group changes
 * here; cores/xbox/kernel/STATUS.md is made from them (tools/tests/test_xbox_kernel.py --write). */
#include "xk_seam.h"
#include "xk_host.h"

#include <stdarg.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "kernel/kernel.h"
#include "kernel/xbox_memory_layout.h"

extern RECOMP_TLS uint32_t g_eax, g_ecx, g_edx, g_esp;
extern ptrdiff_t g_xbox_mem_offset;

/* ---- what there is ---- */

/* Our functions, a table per group (xk_group<n>.c) */
extern const XkEntry xk_group1[], xk_group2[], xk_group3[], xk_group4[], xk_group5[], xk_group6[];
extern const unsigned xk_group1_count, xk_group2_count, xk_group3_count, xk_group4_count, xk_group5_count,
    xk_group6_count;
#define XK_GROUP(name) name, &name##_count
/* waits: NULL, or what the program still lacks for that group; its functions are listed, but can't be chosen */
static const struct { const XkEntry *entries; const unsigned *count; const char *waits; } s_groups[] = {
    { XK_GROUP(xk_group1), NULL },
    { XK_GROUP(xk_group2), NULL },
    { XK_GROUP(xk_group3), NULL },
    { XK_GROUP(xk_group4), NULL },
    { XK_GROUP(xk_group5), NULL },
    /* (xk_pages_show and the rest, xk_host.c: the toolkit keeps RAM in two stores and 28 mirrors) */
    { XK_GROUP(xk_group6), "RAM as one store, shown page by page" },
};
/* and our data exports */
extern const XkData xk_group2_data[], xk_group3_data[], xk_group4_data[];
extern const unsigned xk_group2_data_count, xk_group3_data_count, xk_group4_data_count;
#define XK_GROUP_DATA(name) { name##_data, &name##_data_count }
static const struct { const XkData *exports; const unsigned *count; } s_data_groups[] = {
    XK_GROUP_DATA(xk_group2),
    XK_GROUP_DATA(xk_group3),
    XK_GROUP_DATA(xk_group4),
};

/* The functions and data exports that are ours unless RECOMP_XBOX_KERNEL says otherwise, ended by 0. None
 * yet: groups 1 to 5 are here to be tried (RECOMP_XBOX_KERNEL=ours) until games have run with them. */
static const uint16_t s_default_ours[] = { 0 };

/* Functions that share something and so change over only together, each set ended by 0 */
static const struct { const char *name; uint16_t numbers[40]; } s_sets[] = {
    { "SHA-1 (one context)", { 335, 336, 337, 0 } },
    { "the clock (one starting point)", { 125, 128, 156, 0 } },
    { "floating point state (one store)", { 139, 142, 0 } },
    { "the picture's kept address", { 1, 4, 0 } },
    { "the display mode (the answer decides the mode)", { 2, 3, 0 } },
    { "ending and restarting (one list, one page)", { 47, 49, 164, 360, 0 } },
    { "memory (one book of pages)", { 15, 17, 23, 165, 166, 168, 171, 173, 175, 176, 178, 179, 180, 181, 182,
      184, 199, 217, 0 } },
    { "files (one record per open file)", { 67, 69, 190, 196, 198, 200, 202, 203, 207, 211, 215, 218, 219,
      226, 236, 327, 328, 0 } },
    { "threads and interrupts (one scheduler)", { 44, 97, 98, 99, 100, 107, 109, 113, 119, 124, 129, 137, 143,
      144, 145, 149, 150, 153, 158, 159, 160, 161, 189, 193, 205, 222, 224, 225, 231, 233, 234, 238, 255,
      258, 277, 291, 294, 0 } },
};

/* ---- the state: written before a game starts, only read afterwards ---- */

static const XkNumber *s_number[XK_NUMBERS];
static const XkEntry *s_entry[XK_NUMBERS];
static const char *s_waits[XK_NUMBERS]; /* what the program lacks before this function of ours can be chosen */
static const XkData *s_data[XK_NUMBERS];
static uint16_t s_data_place[XK_NUMBERS]; /* where in our page of data exports */
static uint16_t s_data_room[XK_NUMBERS];  /* and how many bytes are kept for it there; 0: none yet */
static uint32_t s_data_used;
static uint8_t s_filled[XK_NUMBERS];
static uint8_t s_ours[XK_NUMBERS];
static uint8_t s_imported[XK_NUMBERS];
static int s_toolkit_sizes; /* RECOMP_XBOX_KERNEL=old: argument sizes as the toolkit has them */
static int s_ready;

static void ready(void)
{
    unsigned i;
    if (s_ready) return;
    for (i = 0; i < xk_numbers_count; i++)
        if (xk_numbers[i].number < XK_NUMBERS) s_number[xk_numbers[i].number] = &xk_numbers[i];
    s_ready = 1;
}

const XkNumber *xk_number(uint32_t number)
{
    ready();
    return number < XK_NUMBERS ? s_number[number] : NULL;
}

unsigned xk_stack_bytes(const XkNumber *n)
{
    if (n->kind == XK_FASTCALL) return n->arg_bytes > 8 ? n->arg_bytes - 8u : 0;
    return n->kind == XK_STDCALL ? n->arg_bytes : 0; /* (cdecl: the caller removes them) */
}

/* ---- what our functions are given (xk_call.h) ---- */

/* The pages a game has forbidden to be read (MmSetAddressProtect, NtProtectVirtualMemory), one byte for
 * each 4 KB of the 32-bit addresses: a mirror and the memory it shows are protected separately. The host
 * would stop the program there. A page that may only be read stays allowed: a function that writes to it
 * stops as it would on the console. */
enum { FORBIDDEN = 1, BEING_FORBIDDEN = 2 };
static _Atomic uint8_t s_page[1u << 20];
static atomic_int s_any_forbidden; /* 0 in nearly every game: then the pages needn't be looked at */

static void protection_changes(uint32_t address, uint32_t bytes, unsigned long protect, int done)
{
    /* PAGE_NOACCESS, PAGE_GUARD. A guard page is forbidden only until it is first touched (Windows then lifts the
     * guard and lets the touch fault once); it stays forbidden here, so a function of ours refuses it where the
     * console would have let the second touch through. */
    const int forbids = (protect & 0xFF) == 0x01 || (protect & 0x100);
    uint32_t page, last = (uint32_t)(((uint64_t)address + bytes - 1) >> 12);
    if (bytes == 0) return; /* (nothing changes; and at address 0, address + bytes - 1 would wrap round to every page) */
    if (forbids) atomic_store(&s_any_forbidden, 1);
    else if (!atomic_load(&s_any_forbidden)) return;
    for (page = address >> 12; page <= last && page < 1u << 20; page++) {
        if (done > 0) atomic_store(&s_page[page], forbids ? FORBIDDEN : 0);
        else if (forbids && done == 0) atomic_fetch_or(&s_page[page], BEING_FORBIDDEN); /* (said before it is) */
        else if (forbids) atomic_fetch_and(&s_page[page], (uint8_t)~BEING_FORBIDDEN);
    }
}

/* NULL is an ordinary answer here (a function may ask piece by piece where memory ends, or whether an old
 * address still holds what it wrote there), so nothing is logged or counted: the function that needs the
 * memory says so itself. It is called from interrupt code too: no lock, no waiting, no question to the
 * host. Whoever changes how the console's memory is laid out must keep it so.
 *
 * Memory is what the toolkit shows: the RAM from its second page on (nothing of a game's lies in the
 * first), the mirrors of it above, the window of the physical memory at 0x80000000 and the tiled one at
 * 0xF0000000. A piece has to lie in one of them. (Not known here: the pages of RECOMP_EXT_VMA, a
 * developer's switch.) */
void *xk_mem(uint32_t address, uint32_t bytes)
{
    if (!bytes || address < 0x1000 || xbox_GuestViewLeft(address) < bytes) return NULL;
    if (atomic_load(&s_any_forbidden)) {
        uint32_t page = address >> 12, last = (address + (bytes - 1)) >> 12;
        for (; page <= last; page++)
            if (atomic_load(&s_page[page])) return NULL;
    }
    return (void *)((uintptr_t)address + g_xbox_mem_offset);
}

uint32_t xk_cstr_len(uint32_t address, uint32_t most)
{
    uint32_t n = 0;
    while (n < most) {
        const uint8_t *p = xk_mem(address + n, 1);
        if (!p || !*p) break;
        n++;
    }
    return n;
}

/* The seam's own lines: each comes once an import or once a choice, so they need no limit */
static void say(const char *format, ...)
{
    char text[400];
    va_list args;
    va_start(args, format);
    vsnprintf(text, sizeof(text), format, args);
    va_end(args);
    fprintf(stderr, "  [KERNEL] %s\n", text); /* (in one piece: several threads write) */
}

/* The lines of our functions. A game may make the same bad call a million times a second, so each kind of
 * line is written NOTE_TIMES times at most. A kind is the finished line without its numbers: some groups
 * write all their kinds through one format, so the format doesn't tell them apart. Kinds beyond the first
 * NOTE_KINDS share the last place. A format that has been used NOTE_LOOKS times isn't even looked at any
 * more, because making the line costs time (the groups with one format for everything count for themselves
 * and don't get there). No lock: any thread may write. */
#define NOTE_KINDS 1024u
#define NOTE_TIMES 16
#define NOTE_FORMATS 256u
#define NOTE_LOOKS 100000u
static struct { _Atomic uint64_t kind; atomic_uint times; } s_notes[NOTE_KINDS + 1];
static struct { _Atomic(const char *) format; atomic_uint looks; } s_formats[NOTE_FORMATS + 1];
static atomic_uint s_notes_written;

/* A line doesn't go to the log from the thread that made it. Windows stops a thread anywhere when a game
 * asks for it (NtSuspendThread), also inside fprintf, which holds the C library's lock on stderr; every
 * other thread that writes a line would then wait until it is resumed (VERIFY-RESULT-2, doubt 2). So the
 * line is put into a slot of a fixed ring, without a lock and without waiting, and one thread of our own
 * writes the ring out. Ring full: the line is dropped and counted, and xk_seam_flush says how many.
 * Before the writer runs (or if it couldn't be started) lines are written directly, as before. The writer
 * is started only when something is ours (xk_seam_choose), so a game with the defaults gets no new thread. */
#define RING_SLOTS XK_SEAM_RING_SLOTS
enum { SLOT_FREE, SLOT_FILLING, SLOT_FULL, SLOT_WRITING };
static struct { atomic_uint state; char text[448]; } s_ring[RING_SLOTS];
static atomic_uint s_ring_next;    /* where the next line goes (counts on; taken modulo RING_SLOTS) */
static atomic_uint s_ring_dropped; /* lines lost because the ring was full */
static atomic_uint s_ring_written; /* lines that reached the log (from the ring or directly) */
static atomic_int s_writer;        /* 0: not started, 1: running, -1: couldn't be started */

/* Writes out every full slot, oldest first (beginning where the next line will go). The writer and
 * xk_seam_flush may both run it: a slot is taken with compare-and-swap, so each line comes once. */
static unsigned ring_drain(void)
{
    unsigned i, written = 0, from = atomic_load(&s_ring_next);
    for (i = 0; i < RING_SLOTS; i++) {
        unsigned k = (from + i) % RING_SLOTS, full = SLOT_FULL;
        /* (a plain read first: most slots are free, and a compare-and-swap on each would lock the bus 1024 times a pass) */
        if (atomic_load_explicit(&s_ring[k].state, memory_order_relaxed) != SLOT_FULL) continue;
        if (!atomic_compare_exchange_strong(&s_ring[k].state, &full, SLOT_WRITING)) continue;
        fputs(s_ring[k].text, stderr);
        atomic_store(&s_ring[k].state, SLOT_FREE);
        atomic_fetch_add(&s_ring_written, 1);
        written++;
    }
    return written;
}

static DWORD WINAPI ring_writer(LPVOID unused)
{
    (void)unused;
    for (;;)
        if (!ring_drain()) Sleep(2); /* (nothing came: look again in 2 ms) */
}

/* Started once, by xk_seam_choose when it made something ours; xk_seam_choose runs only from xk_seam_install
 * and tests, so no thread is ever made from interrupt code or a game's call */
static void ring_start(void)
{
    int none = 0;
    HANDLE writer;
    if (!atomic_compare_exchange_strong(&s_writer, &none, 2)) return; /* (2: being started) */
    writer = CreateThread(NULL, 0, ring_writer, NULL, 0, NULL);
    atomic_store(&s_writer, writer ? 1 : -1);
    if (writer) CloseHandle(writer);
}

static void ring_put(const char *text, const char *tail)
{
    unsigned k, free_slot = SLOT_FREE;
    if (atomic_load(&s_writer) != 1) { /* no writer (yet): directly, in one piece */
        fprintf(stderr, "  [KERNEL] %s%s\n", text, tail);
        atomic_fetch_add(&s_ring_written, 1);
        return;
    }
    k = atomic_fetch_add(&s_ring_next, 1) % RING_SLOTS;
    if (!atomic_compare_exchange_strong(&s_ring[k].state, &free_slot, SLOT_FILLING)) {
        atomic_fetch_add(&s_ring_dropped, 1); /* the writer is a whole ring behind: don't wait for it */
        return;
    }
    snprintf(s_ring[k].text, sizeof(s_ring[k].text), "  [KERNEL] %s%s\n", text, tail);
    atomic_store(&s_ring[k].state, SLOT_FULL);
}

/* Writes out what is still in the ring, and how many lines were dropped since the last time. For the end
 * of the game (xk_host_finish) and for tests; may be called often. */
void xk_seam_flush(void)
{
    static atomic_uint told;
    unsigned dropped, before;
    ring_drain();
    dropped = atomic_load(&s_ring_dropped);
    before = atomic_exchange(&told, dropped);
    if (dropped > before)
        fprintf(stderr, "  [KERNEL] %u lines of RecompArch's kernel functions were dropped: they came faster than the log took them\n",
                dropped - before);
    fflush(stderr);
}

void xk_seam_ring_counts(unsigned *written, unsigned *dropped, int *writer)
{
    *written = atomic_load(&s_ring_written);
    *dropped = atomic_load(&s_ring_dropped);
    *writer = atomic_load(&s_writer);
}

unsigned xk_seam_notes_waiting(void)
{
    unsigned i, waiting = 0;
    for (i = 0; i < RING_SLOTS; i++) waiting += atomic_load(&s_ring[i].state) == SLOT_FULL; /* (not yet taken by a writer) */
    return waiting;
}

/* FNV-1a over a line, numbers left out: runs of decimal digits, and hexadecimal ones after "0x". Never 0. */
static uint64_t kind_of(const char *text)
{
    uint64_t h = 0xCBF29CE484222325u;
    const char *hex = "0123456789ABCDEFabcdef";
    while (*text) {
        if (*text >= '0' && *text <= '9') {
            text += text[0] == '0' && text[1] == 'x' ? 2 + strspn(text + 2, hex) : strspn(text, "0123456789");
            h ^= '#';
        } else {
            h ^= (unsigned char)*text++;
        }
        h *= 0x100000001B3u;
    }
    return h ? h : 1;
}

void xk_note(const char *format, ...)
{
    char text[400];
    uint64_t kind;
    unsigned i, k, times;
    va_list args;
    for (i = 0; i < NOTE_FORMATS; i++) {
        const char *there = atomic_load(&s_formats[i].format);
        if (there == NULL && atomic_compare_exchange_strong(&s_formats[i].format, &there, format)) break;
        if (there == format) break; /* (also when another thread took the place just now) */
    }
    if (atomic_load(&s_formats[i].looks) >= NOTE_LOOKS) return; /* (looked at first: the count can't run over) */
    atomic_fetch_add(&s_formats[i].looks, 1);
    va_start(args, format);
    vsnprintf(text, sizeof(text), format, args);
    va_end(args);
    kind = kind_of(text);
    for (i = 0, k = (unsigned)(kind % NOTE_KINDS); i < NOTE_KINDS; i++, k = (k + 1) % NOTE_KINDS) {
        uint64_t there = atomic_load(&s_notes[k].kind);
        if (there == 0 && atomic_compare_exchange_strong(&s_notes[k].kind, &there, kind)) break;
        if (there == kind) break;
    }
    if (i == NOTE_KINDS) k = NOTE_KINDS;
    if (atomic_load(&s_notes[k].times) >= NOTE_TIMES) return;
    times = atomic_fetch_add(&s_notes[k].times, 1);
    if (times >= NOTE_TIMES) return;
    ring_put(text, times + 1 == NOTE_TIMES ? " (the last line of this kind)" : "");
    atomic_fetch_add(&s_notes_written, 1);
}

unsigned xk_seam_notes(void)
{
    return atomic_load(&s_notes_written);
}

/* ---- a call ---- */

static void call_ours(unsigned number)
{
    const XkNumber *n = s_number[number];
    XkCall call;
    unsigned words = n->arg_bytes / 4, i = 0;
    memset(&call, 0, sizeof(call));
    if (n->kind == XK_FASTCALL) {
        if (words > 0) call.arg[i++] = g_ecx;
        if (words > 1) call.arg[i++] = g_edx;
    }
    if (words > i) /* (the toolkit has taken the return address off already) */
        memcpy(&call.arg[i], (const void *)((uintptr_t)g_esp + g_xbox_mem_offset), (words - i) * 4u);
    if (n->kind == XK_CDECL) { /* a variable list, which the caller takes off again; nxdk's list has no size for it */
        memcpy(&call.arg[0], (const void *)((uintptr_t)g_esp + g_xbox_mem_offset), 4); /* the first argument */
        call.arg[1] = g_esp + 4; /* where the others start */
    }
    call.ret_hi = g_edx; /* a function that leaves ret_hi alone leaves EDX alone */
    s_entry[number]->function(&call);
    g_eax = call.ret;
    g_edx = call.ret_hi;
}

/* The toolkit calls a function without telling it which one it is, so each number gets a small one of
 * its own: call_0 to call_379 */
#define TEN(X, t) X(t##0) X(t##1) X(t##2) X(t##3) X(t##4) X(t##5) X(t##6) X(t##7) X(t##8) X(t##9)
#define ALL(X) \
    X(0) X(1) X(2) X(3) X(4) X(5) X(6) X(7) X(8) X(9) \
    TEN(X, 1) TEN(X, 2) TEN(X, 3) TEN(X, 4) TEN(X, 5) TEN(X, 6) TEN(X, 7) TEN(X, 8) TEN(X, 9) \
    TEN(X, 10) TEN(X, 11) TEN(X, 12) TEN(X, 13) TEN(X, 14) TEN(X, 15) TEN(X, 16) TEN(X, 17) TEN(X, 18) \
    TEN(X, 19) TEN(X, 20) TEN(X, 21) TEN(X, 22) TEN(X, 23) TEN(X, 24) TEN(X, 25) TEN(X, 26) TEN(X, 27) \
    TEN(X, 28) TEN(X, 29) TEN(X, 30) TEN(X, 31) TEN(X, 32) TEN(X, 33) TEN(X, 34) TEN(X, 35) TEN(X, 36) \
    TEN(X, 37)
#define DEFINE(n) static void call_##n(void) { call_ours(n); }
#define NAME(n) call_##n,
ALL(DEFINE)
static void (*const s_calls[])(void) = { ALL(NAME) };

/* ---- choosing ---- */

unsigned xk_seam_add(const XkEntry *entries, unsigned count)
{
    unsigned i, taken = 0;
    for (i = 0; i < count; i++) {
        const XkEntry *e = &entries[i];
        const XkNumber *n = xk_number(e->number);
        if (!n || n->kind == XK_DATA || !e->function || strcmp(n->name, e->name) != 0
            || n->arg_bytes != e->arg_bytes || n->arg_bytes > 4 * XK_MAX_ARGS) {
            say("our function %u %s doesn't match the list of exports (%s, %u bytes): not used", e->number,
                    e->name, n ? n->name : "no such number", n ? n->arg_bytes : 0u);
            continue;
        }
        s_entry[e->number] = e;
        taken++;
    }
    return taken;
}

/* Data exports of ours lie in a page of their own, right behind the toolkit's page of them: both are in
 * the piece of memory the toolkit keeps free of the game's image and of the heap, so no address the game
 * is given moves. In the toolkit's own places ours don't fit: XeImageFileName has 16 bytes there. */
#define DATA_PAGE (XBOX_KERNEL_DATA_BASE + XBOX_KERNEL_DATA_SIZE)
#define DATA_ROOM 4096u

unsigned xk_seam_add_data(const XkData *exports, unsigned count)
{
    unsigned i, taken = 0;
    for (i = 0; i < count; i++) {
        const XkData *e = &exports[i];
        const XkNumber *n = xk_number(e->number);
        uint32_t room = (e->bytes + 15u) & ~15u;
        if (!n || n->kind != XK_DATA || !e->fill || !e->bytes || strcmp(n->name, e->name) != 0) {
            say("our data export %u %s doesn't match the list of exports (%s): not used", e->number, e->name,
                n ? n->name : "no such number");
            continue;
        }
        if (s_data_room[e->number] < room) {
            if (room > DATA_ROOM - s_data_used) {
                say("no room for our data export %u %s (%u bytes): not used", e->number, e->name, e->bytes);
                continue;
            }
            s_data_place[e->number] = (uint16_t)s_data_used;
            s_data_room[e->number] = (uint16_t)room;
            s_data_used += room;
        }
        s_data[e->number] = e;
        taken++;
    }
    return taken;
}

uint32_t xk_seam_data_address(uint32_t number)
{
    return number < XK_NUMBERS && s_data[number] ? DATA_PAGE + s_data_place[number] : 0;
}

int xk_seam_is_ours(uint32_t number)
{
    return number < XK_NUMBERS && s_ours[number];
}

static int want(uint32_t number)
{
    if (number < XK_NUMBERS && s_entry[number] && s_waits[number]) {
        say("RECOMP_XBOX_KERNEL: %u %s of ours waits for %s, xboxrecomp's stays", (unsigned)number,
            s_entry[number]->name, s_waits[number]);
        return 0;
    }
    if (number < XK_NUMBERS && (s_entry[number] || s_data[number])) {
        s_ours[number] = 1;
        return 1;
    }
    say("RECOMP_XBOX_KERNEL: there is no export %u of ours, xboxrecomp's stays", (unsigned)number);
    return 0;
}

/* "289,335-337" */
static int want_list(const char *text)
{
    int ok = 1;
    while (*text) {
        char *end;
        unsigned long a = strtoul(text, &end, 10), b = a;
        if (end != text && *end == '-') {
            text = end + 1;
            b = strtoul(text, &end, 10);
        }
        if (end == text || a > b || b >= XK_NUMBERS || (*end && *end != ',')) {
            say("RECOMP_XBOX_KERNEL: '%.40s' is not a list of numbers", text);
            return 0;
        }
        for (; a <= b; a++) ok &= want((uint32_t)a);
        text = *end ? end + 1 : end;
    }
    return ok;
}

int xk_seam_choose(const char *text)
{
    unsigned i, k;
    int ok = 1;
    ready();
    memset(s_ours, 0, sizeof(s_ours));
    memset(s_filled, 0, sizeof(s_filled));
    s_toolkit_sizes = 0;
    if (text && strcmp(text, "old") == 0) {
        s_toolkit_sizes = 1;
        return 1;
    }
    if (text && strcmp(text, "ours") == 0) {
        for (i = 0; i < XK_NUMBERS; i++) s_ours[i] = (s_entry[i] && !s_waits[i]) || s_data[i]; /* (all that can be) */
    } else if (text && strncmp(text, "ours:", 5) == 0) {
        ok = want_list(text + 5);
    } else {
        if (text && *text) {
            say("RECOMP_XBOX_KERNEL='%.40s' is not old, ours or ours:<numbers>: the defaults stay", text);
            ok = 0;
        }
        for (i = 0; s_default_ours[i]; i++) ok &= want(s_default_ours[i]);
    }
    /* half a set would leave the two kinds with half a record each */
    for (k = 0; k < sizeof(s_sets) / sizeof(s_sets[0]); k++) {
        unsigned all = 0, ours = 0;
        for (i = 0; s_sets[k].numbers[i]; i++, all++) ours += s_ours[s_sets[k].numbers[i]];
        if (!ours || ours == all) continue;
        say("only %u of the %u exports for %s are chosen to be ours; they go together, so xboxrecomp's stay",
                ours, all, s_sets[k].name);
        for (i = 0; s_sets[k].numbers[i]; i++) s_ours[s_sets[k].numbers[i]] = 0;
        ok = 0;
    }
    /* the thread that writes our functions' lines, only when there are functions of ours to write them */
    for (i = 0; i < XK_NUMBERS && !s_ours[i]; i++) {}
    if (i < XK_NUMBERS) ring_start();
    return ok;
}

void xk_seam_import(uint32_t number, uint32_t *data_va, void (**bridge)(void), int *arg_bytes)
{
    const XkNumber *n = xk_number(number);
    if (!n) return;
    s_imported[number] = 1;
    if (n->kind == XK_DATA) {
        /* (without data_va the toolkit takes the export for a function: nothing to put right here) */
        if (!data_va || !s_ours[number]) return;
        *data_va = xk_seam_data_address(number);
        if (!s_filled[number]) s_data[number]->fill(*data_va); /* (before the game's first instruction) */
        s_filled[number] = 1;
        return;
    }
    if (!bridge) return;
    if (s_ours[number]) *bridge = s_calls[number];
    /* The console's functions take their arguments off the stack, so a wrong size shifts everything the
     * caller keeps there. nxdk's sizes are the ones homebrew is linked with. */
    if (!s_toolkit_sizes || s_ours[number]) {
        int right = (int)xk_stack_bytes(n);
        if (*arg_bytes != right && *arg_bytes >= 0)
            say("%u %s takes %d bytes off the stack, not %d", (unsigned)number, n->name, right, *arg_bytes);
        *arg_bytes = right;
    }
}

/* ---- telling ---- */

void xk_seam_install(void)
{
    unsigned i;
    xk_console_install();
    xk_host_install();
    xbox_SetProtectWatch(protection_changes);
    for (i = 0; i < sizeof(s_groups) / sizeof(s_groups[0]); i++) {
        unsigned k;
        xk_seam_add(s_groups[i].entries, *s_groups[i].count);
        for (k = 0; k < *s_groups[i].count; k++)
            if (s_groups[i].entries[k].number < XK_NUMBERS) s_waits[s_groups[i].entries[k].number] = s_groups[i].waits;
    }
    for (i = 0; i < sizeof(s_data_groups) / sizeof(s_data_groups[0]); i++)
        xk_seam_add_data(s_data_groups[i].exports, *s_data_groups[i].count);
    memset(s_imported, 0, sizeof(s_imported));
    xk_seam_choose(getenv("RECOMP_XBOX_KERNEL"));
    xbox_kernel_set_own_imports(xk_seam_import);
}

unsigned xk_seam_report(void)
{
    char list[XK_NUMBERS * 4 + 4] = "";
    unsigned i, all = 0, ours = 0;
    size_t used = 0;
    const char *count = getenv("RECOMP_XBOX_KERNEL_COUNT");
    for (i = 0; i < XK_NUMBERS; i++) {
        if (!s_imported[i]) continue;
        all++;
        if (!s_ours[i]) continue;
        ours++;
        used += (size_t)snprintf(list + used, sizeof(list) - used, "%s%u", used ? " " : " (", i);
    }
    if (ours) snprintf(list + used, sizeof(list) - used, ")");
    fprintf(stderr, "[KERNEL] %u of %u functions are RecompArch's own%s, %u xboxrecomp's\n", ours, all, list,
            all - ours);
    if (count && *count == '1') atexit(xk_seam_calls);
    return ours;
}

void xk_seam_calls(void)
{
    const char *count = getenv("RECOMP_XBOX_KERNEL_COUNT");
    static const char *const who[] = { "xboxrecomp's", "RecompArch's own" };
    int ours;
    if (!count || *count != '1') return;
    for (ours = 1; ours >= 0; ours--) {
        char list[XK_NUMBERS * 28];
        size_t used = 0;
        unsigned i;
        list[0] = 0;
        for (i = 0; i < XK_NUMBERS; i++) {
            unsigned long long calls = xbox_kernel_calls(i);
            if (calls && s_ours[i] == ours && used + 28 < sizeof(list))
                used += (size_t)snprintf(list + used, sizeof(list) - used, " %u:%llu", i, calls);
        }
        fprintf(stderr, "[KERNEL] calls so far, %s:%s\n", who[ours], used ? list : " none");
    }
    fflush(stderr);
}

void xk_seam_table(void (*line)(const char *text))
{
    static const char *const kinds[] = { "stdcall", "fastcall", "cdecl", "data" };
    char text[160];
    unsigned i;
    line("number  whose        bytes  kind      name");
    for (i = 0; i < xk_numbers_count; i++) {
        const XkNumber *n = &xk_numbers[i];
        char bytes[8];
        if (n->kind == XK_STDCALL || n->kind == XK_FASTCALL) snprintf(bytes, sizeof(bytes), "%u", n->arg_bytes);
        else snprintf(bytes, sizeof(bytes), "%s", n->kind == XK_DATA ? "-" : "list");
        snprintf(text, sizeof(text), "%6u  %-11s  %5s  %-8s  %s", n->number,
                 xk_seam_is_ours(n->number) ? "ours" : "xboxrecomp", bytes, kinds[n->kind], n->name);
        line(text);
    }
}
