// SPDX-License-Identifier: MIT (cores/xbox/LICENSE)
/* recomparch_xbox_check's look at the kernel seam (cores/xbox/kernel/xk_seam.h), without any game:
 *  - the sizes: every export takes off the guest stack what nxdk's list says, and the two of toolkit
 *    patch 0051 do so in a real call;
 *  - RECOMP_XBOX_KERNEL not set: every import goes where xboxrecomp sends it, but for s_expected_ours;
 *  - choosing: RECOMP_XBOX_KERNEL's forms, and that half a set is refused;
 *  - data exports of ours: a place of their own, filled before the game starts, the toolkit's untouched;
 *  - the log: a line that comes again and again stops after sixteen;
 *  - memory: the mirrors and the tiled window are memory, a page the game has forbidden isn't;
 *  - group 2 (clock and floating point state), whose answers can't be those of xboxrecomp's;
 *  - group 5 (picture) beside xboxrecomp's where a game must not see a difference;
 *  - group 4 (ending): the shutdown list, the launch page and a DbgPrint, up to the point where the process would go;
 *  - the twin test: the same call, through the toolkit's own dispatcher, once to xboxrecomp's function
 *    and once to ours. Result, registers, stack and every byte of the console's memory must be the
 *    same. Until a group of ours is there it runs on two stand-ins, functions no group has yet, and on
 *    faulty copies of them, which it must notice.
 * A new group adds its functions to s_group_twins with a maker of inputs each. Where ours follows its
 * note and xboxrecomp's doesn't, the maker says so with the reason (s_known); nothing else may differ. */
#include <setjmp.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef _WIN32
#include <io.h> /* dup, dup2, close (stderr caught in start_line_and_counts) */
#else
#include <unistd.h>
#endif

#include "kernel/kernel.h"
#include "kernel/xbox_memory_layout.h"
#include "platform/host_time.h"
#include "xk_group2.h"
#include "xk_group3.h"
#include "xk_group4.h"
#include "xk_host.h"
#include "xk_seam.h"
#include "kernel_twin.h"

/* stderr's lock (held by a test so that the seam's writer thread stops at its next line, inside fputs, as when a
 * game has suspended it there) and stderr's file descriptor (caught in a file to read what the seam wrote) */
#ifdef _WIN32
#include <io.h>
#define LOG_LOCK() _lock_file(stderr)
#define LOG_UNLOCK() _unlock_file(stderr)
#define fd_of _fileno
#define fd_dup _dup
#define fd_dup2 _dup2
#define fd_close _close
#else
#include <unistd.h>
#define LOG_LOCK() flockfile(stderr)
#define LOG_UNLOCK() funlockfile(stderr)
#define fd_of fileno
#define fd_dup dup
#define fd_dup2 dup2
#define fd_close close
#endif

extern RECOMP_TLS uint32_t g_eax, g_ecx, g_edx, g_esp, g_ebx, g_esi, g_edi;
extern ptrdiff_t g_xbox_mem_offset;
typedef void (*recomp_func_t)(void);
recomp_func_t recomp_lookup_kernel(uint32_t xbox_va);

#define ARENA 4096u   /* the bytes a call may work on; compared after every call */
#define RETURN_TO 0x00012345u

static int s_failed;
static uint32_t s_table, s_arena, s_stack; /* addresses in the console's memory */

static void check(int ok, const char *what)
{
    if (ok) return;
    printf("FAILED: kernel seam: %s\n", what);
    s_failed = 1;
}

static uint8_t *host(uint32_t address) { return (uint8_t *)((uintptr_t)address + g_xbox_mem_offset); }
static void put32(uint32_t address, uint32_t value) { memcpy(host(address), &value, 4); }
static uint32_t get32(uint32_t address) { uint32_t v; memcpy(&v, host(address), 4); return v; }

/* A fixed sequence (xorshift), the same on every system and every run */
static uint32_t s_random = 0x9E3779B9u;
static uint32_t rnd(void)
{
    s_random ^= s_random << 13;
    s_random ^= s_random >> 17;
    s_random ^= s_random << 5;
    return s_random;
}

/* ---- a program's import table of our own ---- */

static void imports(const uint16_t *numbers, unsigned count, xbox_own_import_t ask)
{
    unsigned i;
    memset(host(s_table - 64), 0, 64 + 4 * XBOX_KERNEL_THUNK_TABLE_SIZE);
    for (i = 0; i < count; i++) put32(s_table + 4 * i, 0x80000000u | numbers[i]);
    xbox_kernel_set_thunk_address(s_table, count);
    xbox_kernel_set_own_imports(ask);
    xbox_kernel_bridge_init();
}

typedef struct { uint32_t eax, edx, esp; uint8_t stack[64]; } After;

/* Calls the import in `slot` as a program does: arguments and return address on the stack */
static After call(unsigned slot, const XkNumber *n, const uint32_t *arg, uint32_t eax, uint32_t edx)
{
    After a;
    recomp_func_t f;
    unsigned words = n->arg_bytes / 4, first = n->kind == XK_FASTCALL ? (words < 2 ? words : 2) : 0, i;
    memset(host(s_stack - 64), 0xA5, 128);
    g_esp = s_stack;
    for (i = words; i > first; i--) { g_esp -= 4; put32(g_esp, arg[i - 1]); }
    g_eax = eax;
    g_ecx = first > 0 ? arg[0] : 0xCCCCCCCCu;
    g_edx = first > 1 ? arg[1] : edx;
    g_esp -= 4;
    put32(g_esp, RETURN_TO);
    f = recomp_lookup_kernel(get32(s_table + 4 * slot));
    if (f) f();
    else check(0, "an import has a function behind it");
    a.eax = g_eax;
    a.edx = g_edx;
    a.esp = g_esp;
    memcpy(a.stack, host(s_stack - 64), sizeof(a.stack));
    return a;
}

/* ---- the sizes ---- */

static int s_today[XK_NUMBERS], s_changed[XK_NUMBERS];

static void note_sizes(uint32_t number, uint32_t *data_va, void (**bridge)(void), int *arg_bytes)
{
    int before = arg_bytes ? *arg_bytes : 0;
    xk_seam_import(number, data_va, bridge, arg_bytes);
    if (!arg_bytes || number >= XK_NUMBERS) return;
    s_today[number] = before;
    s_changed[number] = *arg_bytes;
}

static void sizes(void)
{
    static uint16_t all[XK_NUMBERS];
    static const uint16_t two[] = { 201, 208 };
    static const uint32_t args[XK_MAX_ARGS] = { 0 };
    unsigned i, wrong = 0, written, dropped;
    int writer, any = 0;
    char what[120];
    check(xk_numbers_count == 371 && xk_numbers_count <= XBOX_KERNEL_THUNK_TABLE_SIZE, "the list has 371 exports");
    for (i = 0; i < xk_numbers_count; i++) {
        all[i] = xk_numbers[i].number;
        check(i == 0 || all[i] > all[i - 1], "the list is sorted");
        check(xk_numbers[i].arg_bytes <= 4 * XK_MAX_ARGS && xk_numbers[i].arg_bytes % 4 == 0, "whole arguments, ten at most");
    }
    /* the defaults (a game's start with the switch not set): no thread writes our lines unless a default is ours
     * (none are today). (xk_seam_install itself isn't called here: it would add the data exports too early) */
    xk_seam_choose(NULL);
    for (i = 0; i < XK_NUMBERS; i++) any |= xk_seam_is_ours(i);
    xk_seam_ring_counts(&written, &dropped, &writer);
    check(writer == (any ? 1 : 0), "a writer thread for our lines only once something is ours");
    if (!writer) { /* without the writer a line goes to the log directly, and counts as written */
        unsigned was_written = written, was_notes = xk_seam_notes();
        xk_note("self-test: a line before the writer runs");
        xk_seam_ring_counts(&written, &dropped, &writer);
        check(written == was_written + 1 && xk_seam_notes() == was_notes + 1 && writer == 0, "a line before the writer runs is written directly");
    }
    /* "old": exactly what the toolkit does by itself */
    xk_seam_choose("old");
    imports(all, xk_numbers_count, note_sizes);
    for (i = 0; i < xk_numbers_count; i++) check(s_changed[all[i]] == s_today[all[i]], "'old' leaves every size alone");
    for (i = 0; i < 2; i++) {
        After a = call(two[i] == 201 ? 200 : 207, xk_number(two[i]), args, 0, 0);
        snprintf(what, sizeof(what), "%u takes its own arguments off the stack and no more (patch 0051)", two[i]);
        check(get32(s_table + 4 * (two[i] - 1)) != 0 && a.esp == s_stack, what);
    }
    /* otherwise: nxdk's */
    xk_seam_choose(NULL);
    imports(all, xk_numbers_count, note_sizes);
    for (i = 0; i < xk_numbers_count; i++) {
        if (xk_numbers[i].kind == XK_DATA) continue;
        check(s_changed[all[i]] == (int)xk_stack_bytes(&xk_numbers[i]), "every size is nxdk's");
        wrong += s_today[all[i]] != s_changed[all[i]];
    }
    printf("RecompArch Xbox core: %u of the toolkit's argument sizes put right by nxdk's list\n", wrong);
}

/* ---- the switch not set ---- */

/* What a player gets without RECOMP_XBOX_KERNEL, written down here a second time: a group that is only
 * there to be tried must not become everybody's by a slip in xk_seam.c. Ended by 0. */
static const uint16_t s_expected_ours[] = { 0 };

static uint8_t s_moved[XK_NUMBERS]; /* the exports the seam sends somewhere else than the toolkit */
static void note_moves(uint32_t number, uint32_t *data_va, void (**bridge)(void), int *arg_bytes)
{
    uint32_t data = data_va ? *data_va : 0;
    void (*function)(void) = bridge ? *bridge : NULL;
    xk_seam_import(number, data_va, bridge, arg_bytes);
    if (number < XK_NUMBERS) s_moved[number] = (data_va && *data_va != data) || (bridge && *bridge != function);
}

static void switch_not_set(void)
{
    static uint16_t all[XK_NUMBERS];
    unsigned i, k, expected = 0, groups = 0;
    int way;
#ifdef _WIN32
    _putenv("RECOMP_XBOX_KERNEL=");
#else
    unsetenv("RECOMP_XBOX_KERNEL");
#endif
    while (s_expected_ours[expected]) expected++;
    for (i = 0; i < xk_numbers_count; i++) all[i] = xk_numbers[i].number;
    for (way = 0; way < 4; way++) { /* not set, set to nothing, nonsense, and once "ours" to see that the look sees */
        unsigned wrong = 0, moved = 0;
        xk_seam_install(); /* as a game's start does */
        if (way == 1) check(xk_seam_choose(""), "RECOMP_XBOX_KERNEL empty");
        if (way == 2) check(!xk_seam_choose("ourselves"), "RECOMP_XBOX_KERNEL with nonsense in it");
        if (way == 3) xk_seam_choose("ours");
        memset(s_moved, 0, sizeof(s_moved));
        imports(all, xk_numbers_count, note_moves);
        for (i = 0; i < XK_NUMBERS; i++) {
            int listed = 0;
            for (k = 0; k < expected; k++) listed |= s_expected_ours[k] == i;
            wrong += xk_seam_is_ours(i) != listed || s_moved[i] != listed;
            moved += s_moved[i];
        }
        if (way == 3) groups = moved;
        else check(wrong == 0, "without the switch every import is xboxrecomp's, but for the defaults");
        check(xk_seam_report() == moved, "the start line counts what is ours");
    }
    check(groups > expected && groups >= 20, "'ours' does move imports");
    printf("RecompArch Xbox core: without RECOMP_XBOX_KERNEL %u of %u exports are ours\n", expected, xk_numbers_count);
}

/* ---- the twin test ---- */

typedef struct {
    uint16_t number;
    /* makes input i: arguments, and what lies in the arena (random already) */
    void (*input)(uint32_t *arg, unsigned i);
    /* or, where only the answers show it: the reason why the two may differ, else NULL */
    const char *(*judge)(const uint32_t *arg, uint32_t today, uint32_t ours);
} Twin;
static const char *s_known; /* an input sets it to the reason why the two may differ */
static unsigned s_explained; /* how many did */

/* Two imports of each number: the first stays the toolkit's, the second goes through the seam */
static uint8_t s_second[XK_NUMBERS];
static void both(uint32_t number, uint32_t *data_va, void (**bridge)(void), int *arg_bytes)
{
    if (number >= XK_NUMBERS || !bridge) return;
    if (s_second[number]++) xk_seam_import(number, data_va, bridge, arg_bytes);
}

/* How many of `count` inputs differ. s_all is a copy of the whole memory, compared now and then: a
 * write outside the arena is found there. */
static uint8_t *s_all;
static uint32_t s_clock; /* KeTickCount, which counts on by itself */
static unsigned twin(const Twin *t, unsigned count, int tell)
{
    static uint8_t before[ARENA], old[ARENA];
    const XkNumber *n = xk_number(t->number);
    const uint16_t numbers[2] = { t->number, t->number };
    size_t size = g_xbox_map_size ? g_xbox_map_size : g_xbox_total_ram;
    unsigned i, k, bad = 0;
    memset(s_second, 0, sizeof(s_second));
    imports(numbers, 2, both);
    check(xk_seam_is_ours(t->number), "the twin test has a function of ours to look at");
    memcpy(s_all + 4096, host(4096), size - 4096);
    for (i = 0; i < count; i++) {
        uint32_t arg[XK_MAX_ARGS] = { 0 }, eax = rnd(), edx = rnd();
        After a, b;
        int same;
        for (k = 0; k < ARENA; k += 4) put32(s_arena + k, rnd());
        s_known = NULL;
        t->input(arg, i);
        memcpy(before, host(s_arena), ARENA);
        a = call(0, n, arg, eax, edx);
        memcpy(old, host(s_arena), ARENA);
        memcpy(host(s_arena), before, ARENA);
        b = call(1, n, arg, eax, edx);
        same = a.eax == b.eax && a.edx == b.edx && a.esp == b.esp && b.esp == s_stack
            && memcmp(a.stack, b.stack, sizeof(a.stack)) == 0 && memcmp(old, host(s_arena), ARENA) == 0;
        if (!same && t->judge && a.edx == b.edx) s_known = t->judge(arg, a.eax, b.eax);
        if (!same && s_known && b.edx == edx && b.esp == s_stack && memcmp(a.stack, b.stack, sizeof(a.stack)) == 0) {
            s_explained++;
            same = 1;
        }
        if (!same && bad++ < 3 && tell)
            printf("  %u %s, input %u (%08X %08X %08X): result %08X and %08X, memory %s\n", t->number, n->name, i,
                   arg[0], arg[1], arg[2], a.eax, b.eax, memcmp(old, host(s_arena), ARENA) ? "differs" : "the same");
        if (i % 5000 == 4999 || i + 1 == count) {
            /* (the arena and the stack are looked at after every call) */
            memcpy(s_all + s_arena, host(s_arena), ARENA);
            memcpy(s_all + s_stack - 64, host(s_stack - 64), 128);
            /* (up to the clock and from after it: it goes on during the comparison) */
            if (memcmp(s_all + 4096, host(4096), s_clock - 4096) != 0
                || memcmp(s_all + s_clock + 4, host(s_clock + 4), size - s_clock - 4) != 0) {
                for (k = 4096; k < size - 1 && ((k >= s_clock && k < s_clock + 4) || s_all[k] == *host(k)); ) k++;
                bad++;
                if (tell) printf("  %u %s: memory it has no business with changed, first at %08X\n", t->number, n->name, k);
                memcpy(s_all + 4096, host(4096), size - 4096);
            }
        }
    }
    return bad;
}

/* The two stand-ins: for this test only, not part of the core */
static void standin_upper_char(XkCall *c)
{
    uint32_t ch = c->arg[0] & 0xFF;
    c->ret = ch >= 'a' && ch <= 'z' ? ch - 32 : ch;
}
static void standin_zero_memory(XkCall *c)
{
    void *p = xk_mem(c->arg[0], c->arg[1]);
    if (p) memset(p, 0, c->arg[1]);
}
/* and with a fault each */
static void fault_last_letter(XkCall *c) { uint32_t ch = c->arg[0] & 0xFF; c->ret = ch >= 'a' && ch < 'z' ? ch - 32 : ch; }
static void fault_whole_register(XkCall *c) { standin_upper_char(c); c->ret |= c->arg[0] & 0xFF00; }
static void fault_edx(XkCall *c) { standin_upper_char(c); c->ret_hi = 0; }
static void fault_one_more(XkCall *c) { void *p = xk_mem(c->arg[0], c->arg[1] + 1); if (p) memset(p, 0, c->arg[1] + 1); }
static void fault_far_away(XkCall *c) { standin_zero_memory(c); if (c->arg[1] == 77) *host(0x00300000u) ^= 1; }

static void input_char(uint32_t *arg, unsigned i) { arg[0] = i < 256 ? i : rnd(); }
static void input_range(uint32_t *arg, unsigned i)
{
    arg[0] = s_arena + (i < 64 ? i : rnd() % (ARENA / 2));
    arg[1] = i < 64 ? i % 9 : rnd() % (ARENA / 2);
}

static const XkEntry s_standins[] = {
    { 316, 4, "RtlUpperChar", standin_upper_char },
    { 320, 8, "RtlZeroMemory", standin_zero_memory },
};
static const Twin s_twins[] = { { 316, input_char, NULL }, { 320, input_range, NULL } };
static const struct { XkEntry entry; const char *what; } s_faults[] = {
    { { 316, 4, "RtlUpperChar", fault_last_letter }, "one letter forgotten" },
    { { 316, 4, "RtlUpperChar", fault_whole_register }, "a second byte in the result" },
    { { 316, 4, "RtlUpperChar", fault_edx }, "a second register changed" },
    { { 320, 8, "RtlZeroMemory", fault_one_more }, "one byte too many" },
    { { 320, 8, "RtlZeroMemory", fault_far_away }, "a write far away" },
};

static void twins(void)
{
    unsigned i;
    char what[120];
    s_all = malloc(g_xbox_map_size ? g_xbox_map_size : g_xbox_total_ram);
    if (!s_all) { check(0, "room for a copy of the memory"); return; }
    {
        static const uint16_t clock[] = { 156 };
        imports(clock, 1, NULL);
        s_clock = get32(s_table);
        check(s_clock >= 4096 && s_clock < 0x03000000u, "KeTickCount has a place in memory");
    }
    xk_seam_add(s_standins, 2);
    xk_seam_choose("ours:316,320");
    for (i = 0; i < sizeof(s_twins) / sizeof(s_twins[0]); i++) {
        snprintf(what, sizeof(what), "%u: ours does what xboxrecomp's does", s_twins[i].number);
        check(twin(&s_twins[i], 100000, 1) == 0, what);
    }
    for (i = 0; i < sizeof(s_faults) / sizeof(s_faults[0]); i++) {
        snprintf(what, sizeof(what), "the twin test notices %s", s_faults[i].what);
        xk_seam_add(&s_faults[i].entry, 1);
        check(twin(&s_twins[s_faults[i].entry.number == 320], 100000, 0) != 0, what);
    }
    xk_seam_add(s_standins, 2);
    free(s_all);
}

/* ---- choosing, and what our functions are given ---- */

static XkCall s_seen;
static void record(XkCall *c) { s_seen = *c; c->ret = 0x11; c->ret_hi = 0x22; }

static void choosing(void)
{
    static const XkEntry some[] = {
        { 21, 12, "ExInterlockedCompareExchange64", record },   /* fastcall: ECX, EDX, one on the stack */
        { 8, 0, "DbgPrint", record },
        { 335, 4, "XcSHAInit", record }, { 336, 12, "XcSHAUpdate", record }, { 337, 8, "XcSHAFinal", record },
    };
    static const XkEntry wrong[] = {
        { 1000, 0, "Nothing", record }, { 335, 8, "XcSHAInit", record }, { 335, 4, "XcSHAinit", record },
        { 156, 0, "KeTickCount", record }, { 335, 4, "XcSHAInit", NULL },
    };
    static const uint16_t numbers[] = { 21, 8 };
    static const uint32_t args[XK_MAX_ARGS] = { 0x101, 0x202, 0x303 };
    unsigned i;
    After a;
    check(xk_seam_add(wrong, 5) == 0, "a function that doesn't match nxdk's list is refused");
    check(xk_seam_add(some, 5) == 5, "functions that match are taken");
    check(xk_seam_choose("ours:21,335-337") && xk_seam_is_ours(21) && xk_seam_is_ours(336) && !xk_seam_is_ours(8),
          "numbers and ranges");
    check(!xk_seam_choose("ours:21,335-336") && xk_seam_is_ours(21) && !xk_seam_is_ours(335) && !xk_seam_is_ours(336),
          "half a set is refused, the rest is taken");
    check(!xk_seam_choose("ours:21,300") && xk_seam_is_ours(21) && !xk_seam_is_ours(300), "a function we don't have");
    check(!xk_seam_choose("ours:21x") && !xk_seam_choose("ours:9-3") && !xk_seam_choose("ours:9999")
          && !xk_seam_choose("ours:-1") && !xk_seam_choose("ours:4294967295") && !xk_seam_choose("new"),
          "nonsense is refused");
    check(xk_seam_choose("ours") && xk_seam_is_ours(8) && xk_seam_is_ours(337) && !xk_seam_is_ours(300), "all of ours");
    imports(numbers, 2, xk_seam_import);
    a = call(0, xk_number(21), args, 0, 0);
    check(s_seen.arg[0] == 0x101 && s_seen.arg[1] == 0x202 && s_seen.arg[2] == 0x303 && s_seen.arg[3] == 0,
          "a fastcall function gets ECX, EDX and the stack");
    check(a.eax == 0x11 && a.edx == 0x22 && a.esp == s_stack, "its result and its stack");
    a = call(1, xk_number(8), args, 0, 0);
    check(s_seen.arg[0] == 0xA5A5A5A5u && s_seen.arg[1] == s_stack + 4 && s_seen.arg[2] == 0 && a.esp == s_stack,
          "a variable list: its first argument, and where the others start; the caller removes them");
    check(xbox_kernel_calls(8) > 0 && xbox_kernel_calls(5000) == 0, "calls are counted");
    check(xk_seam_choose("old") && !xk_seam_is_ours(21), "old: none of ours");
    /* memory */
    {
        uint32_t size = (uint32_t)(g_xbox_map_size ? g_xbox_map_size : g_xbox_total_ram);
        check(xk_mem(s_arena, 4) == host(s_arena) && !xk_mem(s_arena, 0) && !xk_mem(0, 4) && !xk_mem(0xFFC, 8),
              "xk_mem: memory, no bytes, the first page");
        check(xk_mem(size - 4, 4) && !xk_mem(size - 4, 5) && !xk_mem(0xFFFFFFFCu, 8) && !xk_mem(0x7FFFFFFCu, 8),
              "xk_mem: up to the end");
        /* (the toolkit maps the window at a fixed host address and only warns when that fails: then xk_mem must
         * refuse it, and this test must not pass without a window) */
        check(xbox_ContigWindowMapped(), "the physical window at 0x80000000 is mapped (patch 0053)");
        check(xk_mem(0x80000000u, 4) == host(0x80000000u) && !xk_mem(0x80000000u + XBOX_CONTIG_SIZE - 4, 5),
              "xk_mem: the physical window");
        memcpy(host(s_arena), "abc", 4);
        check(xk_cstr_len(s_arena, 100) == 3 && xk_cstr_len(s_arena, 2) == 2 && xk_cstr_len(0, 9) == 0, "xk_cstr_len");
        i = size - 2;
        memcpy(host(i), "xy", 2);
        check(xk_cstr_len(i, 100) == 2, "xk_cstr_len stops where memory does");
    }
}

/* ---- data exports of ours, on stand-ins ---- */

static unsigned s_fills;
static void fill_seven(uint32_t address) { s_fills++; put32(address, 7); }
static void fill_all(uint32_t address) { s_fills++; memset(xk_mem(address, 520), 0x5B, 520); }

static void data_exports(void)
{
    static const XkData some[] = { { 164, 4, "LaunchDataPage", fill_seven }, { 326, 520, "XeImageFileName", fill_all } };
    static const XkData wrong[] = {
        { 1000, 4, "Nothing", fill_seven }, { 164, 4, "LaunchDatapage", fill_seven }, { 164, 4, "LaunchDataPage", NULL },
        { 164, 0, "LaunchDataPage", fill_seven }, { 49, 4, "HalReturnToFirmware", fill_seven },
        { 354, 4097, "XboxAlternateSignatureKeys", fill_seven }, { 354, 3600, "XboxAlternateSignatureKeys", fill_seven },
    };
    static const XkEntry ending[] = { { 47, 8, "HalRegisterShutdownNotification", record },
                                      { 49, 4, "HalReturnToFirmware", record }, { 360, 0, "HalInitiateShutdown", record } };
    static const uint16_t numbers[] = { 164, 326, 40, 164 };
    static uint8_t page[4096];
    uint32_t toolkits[4], own, i;
    imports(numbers, 4, NULL);
    for (i = 0; i < 4; i++) toolkits[i] = get32(s_table + 4 * i);
    memcpy(page, host(XBOX_KERNEL_DATA_BASE), sizeof(page));
    check(xk_seam_data_address(164) == 0, "no data export of ours yet");
    check(xk_seam_add_data(some, 2) == 2, "data exports that match are taken");
    check(xk_seam_add_data(wrong, 7) == 0, "one that doesn't match, or has no room, is refused");
    own = xk_seam_data_address(164);
    check(own && xk_seam_data_address(326) >= own + 4 && xk_seam_data_address(354) == 0, "each has a place of its own");
    check(xk_seam_add_data(some, 2) == 2 && xk_seam_data_address(164) == own, "and keeps it");
    for (i = 0; i < 4096; i++) if (*host(own + i)) break;
    check(i == 4096 && own >= XBOX_KERNEL_DATA_BASE + XBOX_KERNEL_DATA_SIZE, "nothing else lies there");
    check(!xk_seam_choose("ours:326,164") && xk_seam_is_ours(326) && !xk_seam_is_ours(164),
          "a data export alone out of a set is refused");
    check(xk_seam_add(ending, 3) == 3, "the functions that go with it");
    check(!xk_seam_choose("ours:49,164,326") && !xk_seam_is_ours(49) && !xk_seam_is_ours(164), "all four of the ending or none");
    check(xk_seam_choose("ours:47,49,164,326,360") && xk_seam_is_ours(49) && xk_seam_is_ours(164), "functions and their data export");
    imports(numbers, 4, xk_seam_import);
    check(get32(s_table) == own && get32(s_table + 12) == own && get32(s_table + 4) == xk_seam_data_address(326)
          && get32(s_table + 8) == toolkits[2], "the game gets the address of the one chosen");
    check(s_fills == 2 && get32(own) == 7 && *host(xk_seam_data_address(326) + 519) == 0x5B, "each is filled once");
    for (i = 0; i < 4096; i++) /* (but for the clock, which goes on) */
        if (page[i] != *host(XBOX_KERNEL_DATA_BASE + i) && (i < 0x20 || i > 0x23)) break;
    check(i == 4096, "the toolkit's data exports stay as they were");
    check(xk_seam_choose("old"), "old");
    imports(numbers, 4, xk_seam_import);
    check(get32(s_table) == toolkits[0] && get32(s_table + 4) == toolkits[1] && s_fills == 2, "old: the toolkit's");
    memset(host(own), 0, 4096);
}

/* Every line handed in is written or dropped, none lost on the way: waits up to a second for the writer
 * thread to finish the line it may be writing. Returns the lines dropped since the counts in *was. */
static unsigned ring_accounts(const unsigned was[3], const char *what)
{
    unsigned i, written = 0, dropped = 0;
    int writer;
    xk_seam_flush();
    for (i = 0; i < 500; i++) {
        xk_seam_ring_counts(&written, &dropped, &writer);
        if ((written - was[1]) + (dropped - was[2]) == xk_seam_notes() - was[0]) break;
        xbox_HostSleepNs(2000000u);
    }
    check(writer == 1, "a writer thread runs once something is ours");
    check((written - was[1]) + (dropped - was[2]) == xk_seam_notes() - was[0] && written > was[1], what);
    return dropped - was[2];
}

/* Every line handed in since the start is written or dropped (waits up to a second for the writer): then every
 * slot of the ring is free and the writer has nothing in hand */
static int ring_settled(void)
{
    unsigned i, written, dropped;
    int writer;
    for (i = 0; i < 500; i++) {
        xk_seam_flush();
        xk_seam_ring_counts(&written, &dropped, &writer);
        if (written + dropped == xk_seam_notes()) return 1;
        xbox_HostSleepNs(2000000u);
    }
    return 0;
}

static void ring_mark(unsigned was[3])
{
    int writer;
    was[0] = xk_seam_notes();
    xk_seam_ring_counts(&was[1], &was[2], &writer);
}

static void log_lines(void)
{
    unsigned i, before = xk_seam_notes(), was[3];
    ring_mark(was);
    for (i = 0; i < 1000; i++) xk_note("self-test: line %u of one that comes 1000 times", i + 1);
    check(xk_seam_notes() == before + 16, "a line that comes again and again stops after sixteen");
    xk_note("self-test: another line");
    check(xk_seam_notes() == before + 17, "another line still comes");
    /* groups 6 and 7 write every kind of line through one format */
    {
        static const char *const where[3] = { "NtClose", "ObReferenceObjectByHandle", "MmFreeContiguousMemory" };
        static const char *const why[2] = { "no such handle", "given back while it was locked" };
        before = xk_seam_notes();
        for (i = 0; i < 6 * 40; i++) xk_note("%s: %s (0x%08X), %u times", where[i % 3], why[i / 3 % 2], rnd(), i);
        check(xk_seam_notes() == before + 6 * 16, "sixteen of each kind, also when all kinds have one format");
    }
    /* the lines go through a ring that a thread of the seam writes out (xk_seam.c, ring_put): it empties by itself */
    for (i = 0; i < 500 && xk_seam_notes_waiting(); i++) xbox_HostSleepNs(2000000u);
    check(xk_seam_notes_waiting() == 0, "the seam's own thread writes our lines out within a second");
    /* (113 lines in a ring of 1024 with its writer running: none may be dropped) */
    check(ring_accounts(was, "every line of ours handed in is written") == 0, "and none is dropped");
}

/* The ring filled while its writer is stuck at stderr's lock: each of its free slots takes one line, every line
 * beyond them is counted as dropped, and once the writer goes on all are written, each once, and xk_seam_flush
 * says how many were dropped. 68 new kinds of line, 16 lines each: 1088 lines for the 1024 slots. */
#define STUCK_KINDS 68u
static void log_stuck(void)
{
    char line[512], expect[120];
    unsigned i, was[3], written, dropped, out = 0, told = 0;
    int writer, saved = -1;
    FILE *capture;
    check(ring_settled(), "the ring is empty before it is filled");
    fflush(stderr);
    capture = tmpfile();
    if (capture) saved = fd_dup(fd_of(stderr));
    if (saved < 0 || fd_dup2(fd_of(capture), fd_of(stderr)) < 0) {
        check(0, "stderr can be caught in a file");
        if (saved >= 0) fd_close(saved); /* (the copy was made, only the redirect failed) */
        if (capture) fclose(capture);
        return;
    }
    LOG_LOCK();
    ring_mark(was);
    for (i = 0; i < STUCK_KINDS * 16; i++)
        xk_note("self-test: stuck %c%c, line %u", 'a' + i % STUCK_KINDS % 26, 'a' + i % STUCK_KINDS / 26, i);
    xk_seam_ring_counts(&written, &dropped, &writer);
    check(xk_seam_notes() - was[0] == STUCK_KINDS * 16, "1088 lines are handed in");
    check(written == was[1], "nothing is written while the writer is stuck");
    check(dropped - was[2] == STUCK_KINDS * 16 - XK_SEAM_RING_SLOTS, "a full ring drops what its free slots can't take, and counts it");
    /* still under stderr's lock, which is recursive for this thread: the writer stays stuck, so this one pass of
     * xk_seam_flush alone must take every waiting line, the oldest slot included (after the unlock the writer's
     * pass would hide a slot this pass skipped) */
    xk_seam_flush();
    check(xk_seam_notes_waiting() == 0, "one pass of xk_seam_flush takes every waiting line while the writer is stuck");
    LOG_UNLOCK();
    ring_accounts(was, "every line of a full ring is written or counted as dropped");
    check(xk_seam_notes_waiting() == 0, "and nothing of it waits in the ring");
    fflush(stderr);
    check(fd_dup2(saved, fd_of(stderr)) >= 0, "stderr comes back from the file");
    fd_close(saved);
    snprintf(expect, sizeof(expect), "  [KERNEL] %u lines of RecompArch's kernel functions were dropped",
             STUCK_KINDS * 16 - XK_SEAM_RING_SLOTS);
    rewind(capture);
    while (fgets(line, sizeof(line), capture)) {
        out += strncmp(line, "  [KERNEL] self-test: stuck ", 28) == 0;
        told += strncmp(line, expect, strlen(expect)) == 0;
    }
    fclose(capture);
    check(out == XK_SEAM_RING_SLOTS, "each slot's line reaches the log once");
    check(told == 1, "xk_seam_flush says once how many lines were dropped");
}

/* Afterwards no new kind of line can be noted any more (the table of kinds is full), so only tests that need no
 * new kind of line may come after it (start_line_and_counts is one) */
static void log_flood(void)
{
    unsigned i, before = xk_seam_notes(), was[3];
    ring_mark(was);
    for (i = 0; i < 3000; i++) xk_note("%s %c%c%c", "self-test: a name", 'a' + i % 26, 'a' + i / 26 % 26, 'a' + i / 676);
    check(xk_seam_notes() - before > 800 && /* (some 100 kinds came before; 68 of them from log_stuck) */ xk_seam_notes() - before <= 1024 + 16, "endlessly many kinds come to an end as well");
    xk_seam_flush(); /* (may say that lines were dropped: a thousand came at once) */
    check(xk_seam_notes_waiting() == 0, "after xk_seam_flush nothing of ours waits in the ring");
    ring_accounts(was, "every line of a flood is written or counted as dropped");
}

/* ---- groups 1 and 3 ---- */

#ifdef _WIN32
#define ON_LINUX NULL
#else /* xboxrecomp's date functions use Windows' own there; what it has for Linux is weaker */
#define ON_LINUX "xboxrecomp's date functions on Linux: no time before 1970, no check of the fields"
#endif

static void put_low(uint32_t address, uint32_t value, unsigned bytes)
{
    while (bytes--) { *host(address++) = (uint8_t)value; value >>= 8; }
}

static void input_compare(uint32_t *arg, unsigned i)
{
    uint32_t pattern = rnd(), stop = rnd() % 90, at = s_arena + 4 * (rnd() % 64), k;
    if (i % 10 == 0) pattern = (pattern & 0xFF) * 0x01010101u; /* (the same from any byte on) */
    for (k = 0; k < 80; k++) put32(at + 4 * k, k == stop ? ~pattern : pattern);
    if (i % 10 == 0) {
        at += rnd() % 4;
        if (at & 3) s_known = "269: a Source between two units is answered with 0";
    }
    arg[0] = at;
    arg[1] = rnd() % 300;
    arg[2] = pattern;
}

static void input_equal(uint32_t *arg, unsigned i)
{
    static const uint8_t set[14] = { 'a', 'A', 'z', 'Z', '[', '{', '@', '`', '1', '_', 0xE4, 0xC4, 0xFF, 0 };
    static const uint32_t flags[5] = { 0, 1, 1, 0xFF, 0x100 };
    uint32_t one = s_arena + 64 + rnd() % 8, two = s_arena + 128 + rnd() % 8;
    unsigned n = i == 0 ? 0 : rnd() % 8, m = rnd() % 8 ? n : rnd() % 8, kinds = i % 3 == 0 ? 10 : 9 + i % 6, k;
    int zero = 0, high = 0;
    for (k = 0; k < 8; k++) {
        uint8_t c = set[rnd() % kinds], d = c;
        if (rnd() % 3 == 0 && (c | 32) >= 'a' && (c | 32) <= 'z') d = c ^ 32;
        else if (rnd() % 12 == 0) d = set[rnd() % kinds];
        *host(one + k) = c;
        *host(two + k) = d;
        if (k < n) { zero |= !c || !d; high |= c > 127 || d > 127; }
    }
    put_low(s_arena, n, 2); put_low(s_arena + 2, 8, 2); put32(s_arena + 4, one);
    put_low(s_arena + 8, m, 2); put_low(s_arena + 10, 8, 2); put32(s_arena + 12, two);
    arg[0] = s_arena;
    arg[1] = s_arena + 8;
    arg[2] = flags[rnd() % 5];
    if (n == m && zero) s_known = "279: a zero byte doesn't end a counted string";
    else if (n == m && high && (arg[2] & 0xFF)) s_known = "279: letters above 127 have capitals too";
}

static void input_init(uint32_t *arg, unsigned i)
{
    *host(s_arena + ARENA - 1) = 0;
    arg[0] = s_arena + rnd() % 32;
    arg[1] = i == 0 ? 0 : s_arena + 64 + rnd() % (ARENA - 64);
}

static void input_status(uint32_t *arg, unsigned i)
{
    static const uint16_t upper[8] = { 0, 0x4000, 0x8000, 0xC000, 0xC005, 0x8007, 0xD000, 0x2000 };
    arg[0] = i < 0x1000 ? 0xC0000000u | i : (uint32_t)upper[i % 8] << 16 | (rnd() & (i & 8 ? 0x3FF : 0xFFFF));
}
static const char *judge_status(const uint32_t *arg, uint32_t today, uint32_t ours)
{
    if (today == 317 && ours != 317) return "301: ours knows more codes";
    return arg[0] == 0x104 && today == 0 && ours == 741 ? "301: status 0x104 has a number of its own" : NULL;
}

static void put_fields(uint32_t address, const int *field)
{
    unsigned k;
    for (k = 0; k < 8; k++) put_low(address + 2 * k, (uint32_t)field[k], 2);
}

static void input_fields(uint32_t *arg, unsigned i)
{
    int f[8] = { 1601 + (int)(rnd() % (i & 1 ? 700 : 29226)), 1 + (int)(rnd() % 12), 1 + (int)(rnd() % 28), (int)(rnd() % 24),
                 (int)(rnd() % 60), (int)(rnd() % 60), (int)(rnd() % 1000), (int)(rnd() % 7) };
    if (i % 4 == 3) { /* a field out of range */
        static const int wrong[10][2] = { { 0, 1600 }, { 1, 0 }, { 1, 13 }, { 2, 0 }, { 2, 32 }, { 3, 24 }, { 4, 60 },
                                          { 5, 60 }, { 6, 1000 }, { 3, -1 } };
        unsigned k = rnd() % 11;
        if (k < 10) f[wrong[k][0]] = wrong[k][1];
        else { f[1] = 2; f[2] = 30; }
        s_known = ON_LINUX;
    } else if (i % 40 == 2) {
        f[0] = 30828 + (int)(rnd() % 1900);
        s_known = "304: years above 30827 are dates too";
    } else if (i % 40 == 6) {
        f[7] = 7 + (int)(rnd() % 30000); /* the day of the week isn't looked at */
    }
    put_fields(s_arena, f);
    arg[0] = s_arena;
    arg[1] = s_arena + 32;
}

static void input_time(uint32_t *arg, unsigned i)
{
    uint64_t time = ((uint64_t)rnd() << 32 | rnd()) >> 1;
    if (i % 4 == 0) time %= 2650467743999990000u; /* (up to the year 10000) */
    if (i % 8 == 1) time %= 116444736000000000u;  /* (before 1970) */
    if (i == 2) time = INT64_MAX;
    if (i % 50 == 3) time |= (uint64_t)1 << 63;
    if (time >> 63 || time < 116444736000000000u) s_known = ON_LINUX;
    put32(s_arena, (uint32_t)time);
    put32(s_arena + 4, (uint32_t)(time >> 32));
    arg[0] = s_arena;
    arg[1] = s_arena + 32;
}

static void input_hmac(uint32_t *arg, unsigned i)
{
    arg[0] = s_arena + 1024;
    arg[1] = i % 3 ? rnd() % 65 : rnd() % 200;
    arg[2] = s_arena + 1300 + rnd() % 64;
    arg[3] = rnd() % 200;
    arg[4] = s_arena + 1300 + rnd() % 300;
    arg[5] = rnd() % 200;
    arg[6] = s_arena + (rnd() % 4 ? 8 : 1024 + rnd() % 500); /* (now and then over the key or the text) */
    if (i % 20 == 1) arg[2] = arg[3] = 0;
    if (i % 20 == 2) arg[4] = arg[5] = 0;
    if (arg[1] > 64) s_known = "340: of a longer key the first 64 bytes count";
}

static const struct { uint32_t index, bytes, place; } s_settings[] = { /* (place: in the block of 256 bytes) */
    { 0, 4, 0x64 }, { 1, 4, 0x68 }, { 2, 4, 0x78 }, { 3, 4, 0x88 }, { 4, 4, 0x6C }, { 5, 4, 0x7C }, { 6, 4, 0x8C },
    { 7, 4, 0x90 }, { 8, 4, 0x94 }, { 9, 4, 0x98 }, { 10, 4, 0x9C }, { 11, 4, 0xA0 }, { 12, 4, 0xA4 }, { 13, 4, 0xA8 },
    { 14, 4, 0xAC }, { 15, 4, 0xB0 }, { 16, 4, 0xB4 }, { 17, 4, 0xB8 }, { 18, 4, 0xBC }, { 0xFF, 96, 0x60 },
    { 0x103, 4, 0x58 }, { 0x104, 4, 0x2C }, { 0x100, 12, 0x34 }, { 0x101, 6, 0x40 }, { 0x102, 16, 0x48 },
    { 0x1FF, 48, 0x30 }, { 0xFFFE, 48, 0 }, { 0xFFFF, 256, 0 },
};
#define SETTINGS (sizeof(s_settings) / sizeof(s_settings[0]))

static void input_setting(uint32_t *arg, unsigned i)
{
    unsigned k = rnd() % (SETTINGS + 1);
    arg[0] = k < SETTINGS ? s_settings[k].index : 0x13 + rnd() % 0xE0;
    arg[1] = i % 16 == 1 ? 0 : s_arena + 16;
    arg[2] = s_arena + 64;
    arg[3] = k < SETTINGS ? s_settings[k].bytes : 4;
    arg[4] = i % 16 == 2 ? 0 : s_arena + 32;
    if (arg[0] >= 2 && arg[0] <= 5) s_known = "24: numbers 2 to 5 in nxdk's order";
    if (arg[0] > 18 && arg[0] != 0xFF) s_known = "24: the maker's part and unknown numbers aren't zeros of any length";
    if (i % 4 == 3) {
        arg[3] = i % 8 == 3 ? arg[3] - 1 : arg[3] + rnd() % 100;
        s_known = "24: a wrong length: told when too short, nothing cleared behind when too long";
    }
}

static const Twin s_group_twins[] = {
    { 269, input_compare, NULL }, { 279, input_equal, NULL }, { 289, input_init, NULL }, { 301, input_status, judge_status },
    { 304, input_fields, NULL }, { 305, input_time, NULL }, { 340, input_hmac, NULL }, { 24, input_setting, NULL },
};

/* The two kinds side by side: import 2k goes to the toolkit's function, 2k + 1 to ours */
static const uint16_t s_eleven[] = { 24, 269, 279, 289, 301, 304, 305, 335, 336, 337, 340 };
#define ELEVEN (sizeof(s_eleven) / sizeof(s_eleven[0]))
static void both_kinds(void)
{
    uint16_t numbers[2 * ELEVEN];
    unsigned k;
    for (k = 0; k < 2 * ELEVEN; k++) numbers[k] = s_eleven[k / 2];
    memset(s_second, 0, sizeof(s_second));
    imports(numbers, 2 * ELEVEN, both);
}
static uint32_t ask(int ours, uint32_t number, uint32_t a, uint32_t b, uint32_t c, uint32_t d, uint32_t e, uint32_t f, uint32_t g)
{
    const uint32_t arg[XK_MAX_ARGS] = { a, b, c, d, e, f, g };
    unsigned k = 0;
    After after;
    while (s_eleven[k] != number) k++;
    after = call(2 * k + (unsigned)ours, xk_number(number), arg, 0x5AFE5AFEu, 0x0DD0DD0Du);
    check(after.esp == s_stack && after.edx == 0x0DD0DD0Du, "stack and EDX after a call of a group's function");
    return after.eax;
}

/* SHA-1: the contexts differ inside, so whole sums are compared */
static void sums(void)
{
    unsigned i, bad = 0;
    for (i = 0; i < 20000; i++) {
        uint32_t length = rnd() % 700, cut[12], k, at, side;
        uint8_t digest[2][20];
        for (k = 0; k < 700; k += 4) put32(s_arena + 1024 + k, rnd());
        for (k = 0; k < 12; k++) cut[k] = k ? rnd() % 130 : 64;
        for (side = 0; side < 2; side++) {
            uint32_t context = s_arena + 256 + 128 * side;
            ask((int)side, 335, context, 0, 0, 0, 0, 0, 0);
            for (at = 0, k = 0; at < length; k++) {
                uint32_t part = cut[k % 12] < length - at ? cut[k % 12] : length - at;
                ask((int)side, 336, context, s_arena + 1024 + at, part, 0, 0, 0, 0);
                at += part;
            }
            ask((int)side, 337, context, s_arena + 700, 0, 0, 0, 0, 0);
            memcpy(digest[side], host(s_arena + 700), 20);
        }
        bad += memcmp(digest[0], digest[1], 20) != 0;
    }
    check(bad == 0, "335-337: ours makes the sums xboxrecomp's makes");
}

static int fields_are(uint32_t address, const int *field)
{
    unsigned k;
    for (k = 0; k < 8; k++)
        if (*host(address + 2 * k) != (uint8_t)field[k] || *host(address + 2 * k + 1) != (uint8_t)(field[k] >> 8)) return 0;
    return 1;
}

/* Where the two may differ the twin test says nothing about ours, so here are answers from outside: the
 * calendar, FIPS 180-4 and RFC 2202, the status table of the note */
static void answers(void)
{
    static const uint32_t status[][2] = {
        { 0, 0 }, { 0x104, 741 }, { 0xC0000018u, 487 }, { 0xC0000034u, 2 }, { 0xC000007Fu, 112 }, { 0xC00000BBu, 50 },
        { 0x80070005u, 5 }, { 0xC0070002u, 2 }, { 0xD0000034u, 2 }, { 0xA0000001u, 0xA0000001u }, { 0xC0FFFFFFu, 317 },
    };
    static const uint8_t abc[20] = { 0xA9, 0x99, 0x3E, 0x36, 0x47, 0x06, 0x81, 0x6A, 0xBA, 0x3E, 0x25, 0x71, 0x78, 0x50, 0xC2,
                                     0x6C, 0x9C, 0xD0, 0xD8, 0x9D };
    static const uint8_t jefe[20] = { 0xEF, 0xFC, 0xDF, 0x6A, 0xE5, 0xEB, 0x2F, 0xA2, 0xD2, 0x74, 0x16, 0xD5, 0xF1, 0x84, 0xDF,
                                      0x9C, 0x25, 0x9A, 0x7C, 0x79 };
    static const int first[8] = { 1601, 1, 1, 0, 0, 0, 0, 1 }, leap[8] = { 2000, 2, 29, 23, 59, 58, 999, 2 };
    static const int none[8] = { 2001, 2, 29, 0, 0, 0, 0, 0 }, last[8] = { 32767, 12, 31, 23, 59, 59, 999, 0 };
    static const int over[12][2] = { { 0, 1600 }, { 0, -1 }, { 1, 0 }, { 1, 13 }, { 2, 0 }, { 2, 32 }, { 3, 24 }, { 3, -1 },
                                     { 4, 60 }, { 5, 60 }, { 6, 1000 }, { 6, -1 } };
    static const uint8_t pairs[5][3] = { { 0xFF, 0x3F, 1 }, { 0xFF, 0xDF, 0 }, { 0xF7, 0xD7, 0 }, { 0xE0, 0xC0, 1 }, { 0xFE, 0xDE, 1 } };
    static const uint32_t upper[5] = { 0, 0x40000000u, 0x80000000u, 0xC0000000u, 0xC0050000u };
    const uint32_t A = s_arena;
    uint8_t block[256];
    uint32_t sum = 0x811C9DC5u;
    unsigned k;
    memset(host(A), 0x77, 64);
    check(ask(1, 269, A, 35, 0x77777777u, 0, 0, 0, 0) == 32 && ask(1, 269, A + 1, 32, 0x77777777u, 0, 0, 0, 0) == 0, "269: whole units");
    memset(host(A), 0, 16);
    check(ask(1, 279, A, A + 8, 0, 0, 0, 0, 0) == 1, "279: two empty strings are equal, wherever they are");
    memcpy(host(A + 32), "a\0\xE4" "A\0\xC4", 6);
    put_low(A, 3, 2); put32(A + 4, A + 32); put_low(A + 8, 3, 2); put32(A + 12, A + 35);
    check(ask(1, 279, A, A + 8, 1, 0, 0, 0, 0) == 1 && ask(1, 279, A, A + 8, 0, 0, 0, 0, 0) == 0, "279: capitals");
    *host(A + 37) = 0xC5;
    check(ask(1, 279, A, A + 8, 1, 0, 0, 0, 0) == 0, "279: a difference behind a zero byte");
    for (k = 0; k < 5; k++) { /* the capitals beyond ASCII, with 0xFF's odd one */
        put_low(A, 1, 2); put_low(A + 8, 1, 2);
        *host(A + 32) = pairs[k][0];
        *host(A + 35) = pairs[k][1];
        check(ask(1, 279, A, A + 8, 1, 0, 0, 0, 0) == pairs[k][2], "279: capitals above 127");
    }
    for (k = 0; k < sizeof(status) / sizeof(status[0]); k++)
        check(ask(1, 301, status[k][0], 0, 0, 0, 0, 0, 0) == status[k][1], "301: known codes");
    /* the whole table: FNV-1a over the answers, computed from the note's table and not from ours. A changed
     * row changes it: compute it anew from the note then. */
    for (k = 0; k < 5 * 0x400; k++)
        sum = (sum ^ ask(1, 301, upper[k / 0x400] | (k % 0x400), 0, 0, 0, 0, 0, 0)) * 0x01000193u;
    check(sum == 0x5049FA56u, "301: every row of the note's table");
    memset(host(A), 0, 8);
    ask(1, 305, A, A + 32, 0, 0, 0, 0, 0);
    check(fields_are(A + 32, first), "305: time 0 is Monday, January 1, 1601");
    put_fields(A, leap);
    check(ask(1, 304, A, A + 16, 0, 0, 0, 0, 0) == 1, "304: February 29, 2000");
    ask(1, 305, A + 16, A + 32, 0, 0, 0, 0, 0);
    check(fields_are(A + 32, leap), "305: and back, a Tuesday");
    put_fields(A, none);
    check(ask(1, 304, A, A + 16, 0, 0, 0, 0, 0) == 0, "304: no February 29 in 2001");
    put_fields(A, last);
    check(ask(1, 304, A, A + 16, 0, 0, 0, 0, 0) == 1, "304: each field at its highest");
    for (k = 0; k < 12; k++) {
        int field[8] = { 2001, 3, 4, 5, 6, 7, 8, 0 };
        field[over[k][0]] = over[k][1];
        put_fields(A, field);
        check(ask(1, 304, A, A + 16, 0, 0, 0, 0, 0) == 0, "304: no field may be out of range");
    }
    memcpy(host(A), "abcJefewhat do ya want for nothing?", 35);
    ask(1, 335, A + 256, 0, 0, 0, 0, 0, 0);
    ask(1, 336, A + 256, A, 3, 0, 0, 0, 0);
    ask(1, 337, A + 256, A + 512, 0, 0, 0, 0, 0);
    check(memcmp(host(A + 512), abc, 20) == 0, "335-337: FIPS 180-4's example");
    ask(1, 340, A + 3, 4, A + 7, 28, 0, 0, A + 512);
    check(memcmp(host(A + 512), jefe, 20) == 0, "340: RFC 2202's second example");
    /* the settings: each number its own bytes of the block, and the values a game was told before */
    xk_settings_read(block);
    for (k = 0; k < SETTINGS; k++) {
        const uint32_t n = s_settings[k].bytes;
        memset(host(A), 0xEE, 600);
        check(ask(1, 24, s_settings[k].index, A, A + 16, n, A + 8, 0, 0) == 0 && get32(A + 8) == n
              && (get32(A) == 3 || get32(A) == 4) && *host(A + 16 + n) == 0xEE
              && memcmp(host(A + 16), block + s_settings[k].place, n) == 0, "24: every setting, in its size and from its place");
        check(ask(1, 24, s_settings[k].index, A, A + 16, n - 1, A + 8, 0, 0) == 0xC0000023u && get32(A + 8) == n, "24: too short");
    }
    check(ask(1, 24, 0x13, A, A + 16, 4, A + 8, 0, 0) == 0xC0000034u, "24: an unknown setting");
    check(!memcmp(block + 0xB8, "\0\0\0", 4) && !memcmp(block + 0x58, "\0\0\0", 4) && !memcmp(block + 0x2C, "\0\0\0", 4)
          && block[0xBC] == 1 && block[0x90] == 1, "24: summer time counts, no region set, DVD region 1, English");
    check(block[0x34] == '0' && block[0x3F] == '0' && block[0x40] == 2 && block[0x45] == 1, "24: a serial number of zeros, a made-up network address");
    /* xk_console.c's two ways: xboxrecomp gives its 96 bytes of the user part (copied whole), or doesn't (group 3's own
     * values, but "various" 0 as xboxrecomp says it: group 3's own 2 would shift every date in summer) */
    {
        uint8_t mine[256], user[96];
        xk_group3_default_settings(mine);
        check(mine[0xB8] != 0, "group 3's own 'various' isn't 0 (so the next check can see the change)");
        xk_console_install_from(NULL);
        xk_settings_read(block);
        check(!memcmp(block + 0xB8, "\0\0\0", 4) && !memcmp(block + 0x60, mine + 0x60, 0xB8 - 0x60)
              && !memcmp(block + 0xBC, mine + 0xBC, 4) && !memcmp(block + 0x2C, "\0\0\0", 4) && !memcmp(block + 0x58, "\0\0\0", 4),
              "settings without xboxrecomp's user part: group 3's own, 'various', region and picture standard 0");
        memset(user, 0x5A, sizeof(user));
        xk_console_install_from(user);
        xk_settings_read(block);
        check(block[0x60] == 0x5A && block[0x60 + 95] == 0x5A && block[0xB8] == 0x5A && !memcmp(block + 0x2C, "\0\0\0", 4),
              "settings with xboxrecomp's user part: all 96 bytes of it");
        xk_console_install(); /* (back to what the game gets) */
    }
}

/* The nine data exports: today's values at our own address */
static void group_data(void)
{
    static const uint16_t nine[9] = { 40, 322, 323, 324, 325, 326, 354, 356, 357 };
    uint32_t today[9], ours[9];
    char what[80];
    unsigned i, k;
    imports(nine, 9, NULL);
    for (i = 0; i < 9; i++) today[i] = get32(s_table + 4 * i);
    check(xk_seam_choose("ours:40,322-326,354,356,357"), "nine data exports can be chosen");
    imports(nine, 9, xk_seam_import);
    for (i = 0; i < 9; i++) ours[i] = get32(s_table + 4 * i);
    for (i = 0; i < 9; i++) {
        unsigned bytes = 0;
        for (k = 0; k < xk_group3_data_count; k++) if (xk_group3_data[k].number == nine[i]) bytes = xk_group3_data[k].bytes;
        snprintf(what, sizeof(what), "%u: today's values at an address of our own", nine[i]);
        if (nine[i] == 326) { /* a string: lengths, address, text */
            uint32_t a = get32(today[i] + 4), b = get32(ours[i] + 4);
            check(ours[i] != today[i] && get32(ours[i]) == get32(today[i]) && b == ours[i] + 8
                  && !strcmp((char *)host(a), (char *)host(b)) && strlen((char *)host(b)) == (get32(ours[i]) & 0xFFFF), what);
            continue;
        }
        if (nine[i] == 357) { /* an empty list that points to itself */
            check(get32(ours[i] + 40) == ours[i] + 40 && get32(ours[i] + 44) == ours[i] + 40, what);
            put32(ours[i] + 40, today[i] + 40);
            put32(ours[i] + 44, today[i] + 40);
        }
        check(bytes && ours[i] != today[i] && memcmp(host(today[i]), host(ours[i]), bytes) == 0, what);
    }
}

/* ---- group 2, and which memory our functions may touch ---- */

extern RECOMP_TLS int g_fp_top, g_fp_cmp;
extern RECOMP_TLS double g_fp_stack[8];
extern RECOMP_TLS uint16_t g_fp_control_word, g_fp_cc;
extern RECOMP_TLS uint32_t g_mxcsr;
extern RECOMP_TLS RecompXmm g_xmm0, g_xmm1, g_xmm2, g_xmm3, g_xmm4, g_xmm5, g_xmm6, g_xmm7;
extern RECOMP_TLS RecompMmx g_mm0, g_mm1, g_mm2, g_mm3, g_mm4, g_mm5, g_mm6, g_mm7;

/* All a thread's floating point state, read from the recompiled code's variables and not through xk_fp_read */
typedef struct { uint64_t x87[8]; RecompXmm xmm[8]; RecompMmx mmx[8]; int32_t top, compared; uint32_t cw, cc, mxcsr; } Floats;
static Floats floats(void)
{
    Floats f;
    memset(&f, 0, sizeof(f));
    memcpy(f.x87, g_fp_stack, 64);
    f.xmm[0] = g_xmm0; f.xmm[1] = g_xmm1; f.xmm[2] = g_xmm2; f.xmm[3] = g_xmm3;
    f.xmm[4] = g_xmm4; f.xmm[5] = g_xmm5; f.xmm[6] = g_xmm6; f.xmm[7] = g_xmm7;
    f.mmx[0] = g_mm0; f.mmx[1] = g_mm1; f.mmx[2] = g_mm2; f.mmx[3] = g_mm3;
    f.mmx[4] = g_mm4; f.mmx[5] = g_mm5; f.mmx[6] = g_mm6; f.mmx[7] = g_mm7;
    f.top = g_fp_top; f.compared = g_fp_cmp; f.cw = g_fp_control_word; f.cc = g_fp_cc; f.mxcsr = g_mxcsr;
    return f;
}
static void random_floats(void)
{
    uint32_t w[8 * 2 + 8 * 4 + 8 * 2];
    unsigned i;
    for (i = 0; i < sizeof(w) / 4; i++) w[i] = rnd();
    memcpy(g_fp_stack, w, 64);
    memcpy(&g_xmm0, w + 16, 16); memcpy(&g_xmm1, w + 20, 16); memcpy(&g_xmm2, w + 24, 16); memcpy(&g_xmm3, w + 28, 16);
    memcpy(&g_xmm4, w + 32, 16); memcpy(&g_xmm5, w + 36, 16); memcpy(&g_xmm6, w + 40, 16); memcpy(&g_xmm7, w + 44, 16);
    memcpy(&g_mm0, w + 48, 8); memcpy(&g_mm1, w + 50, 8); memcpy(&g_mm2, w + 52, 8); memcpy(&g_mm3, w + 54, 8);
    memcpy(&g_mm4, w + 56, 8); memcpy(&g_mm5, w + 58, 8); memcpy(&g_mm6, w + 60, 8); memcpy(&g_mm7, w + 62, 8);
    g_fp_top = (int)(rnd() % 8);
    g_fp_cmp = (int)(rnd() % 4) - 1;
    g_fp_control_word = (uint16_t)rnd();
    g_fp_cc = (uint16_t)(rnd() & 0x4700);
    g_mxcsr = rnd();
}

/* One of the imports `group_two` has set up */
static const uint16_t s_two[] = { 125, 128, 139, 142, 151, 156, 182, 204, 269 };
static After two(uint32_t number, uint32_t a, uint32_t b, uint32_t c, uint32_t d)
{
    const uint32_t arg[XK_MAX_ARGS] = { a, b, c, d };
    unsigned k = 0;
    while (s_two[k] != number) k++;
    return call(k, xk_number(number), arg, 0x5AFE5AFEu, 0);
}
static uint64_t since_start(void)
{
    After a = two(125, 0, 0, 0, 0);
    return (uint64_t)a.edx << 32 | a.eax;
}

static void group_two(void)
{
    const uint32_t size = (uint32_t)(g_xbox_map_size ? g_xbox_map_size : g_xbox_total_ram);
    const uint32_t pages = xbox_HeapAlloc(3 * 4096, 4096), ticks = xk_seam_data_address(156);
    uint64_t t0, t1, date, today, host_ns;
    unsigned i, bad = 0, lines, count = 0, mapped = 0, wrong = 0;
    uint32_t mirror = 0;
    Floats before, fresh, zero;
    FILETIME t;
    check(!xk_seam_choose("ours:125,128") && !xk_seam_choose("ours:125,156") && !xk_seam_choose("ours:142"),
          "the clock changes over whole, and so does the floating point store");
    check(xk_seam_choose("ours:125,128,139,142,151,156,269"), "group 2 can be chosen");
    imports(s_two, sizeof(s_two) / sizeof(s_two[0]), xk_seam_import);
    check(get32(s_table + 4 * 5) == ticks, "KeTickCount is ours");

    /* the clock */
    t0 = since_start();
    host_ns = xbox_HostNowNs();
    for (i = 0; i < 20; i++) two(151, 1000, 0, 0, 0);
    t1 = since_start();
    host_ns = xbox_HostNowNs() - host_ns;
    check(host_ns >= 20000000 && t1 - t0 >= 190000 && t1 - t0 < host_ns / 25 && t1 - t0 > host_ns / 400, "20 stalls of a millisecond last 20 milliseconds");
    check(t0 < 36000000000u, "and the clock started with the console, not with the PC");
    check(get32(ticks) == (uint32_t)(t1 / 10000), "KeTickCount goes with the clock");
    two(151, 3000, 0, 0, 0);
    xk_group2_clock_step();
    check(get32(ticks) - (uint32_t)(t1 / 10000) >= 3, "and with the step");
    two(128, s_arena, 0, 0, 0);
    date = (uint64_t)get32(s_arena + 4) << 32 | get32(s_arena);
    GetSystemTimeAsFileTime(&t);
    today = (uint64_t)t.dwHighDateTime << 32 | t.dwLowDateTime;
    check(date < today + 1000000 && today < date + 100000000, "the date is the PC's");

    /* floating point: everything comes back, and in between it is a fresh state */
    memset(&zero, 0, sizeof(zero));
    zero.cw = 0x037F;
    zero.mxcsr = 0x1F80;
    for (i = 0; i < 1000; i++) {
        Floats after;
        random_floats();
        before = floats();
        bad += two(142, s_arena + 64, 0, 0, 0).eax != 0;
        fresh = floats();
        bad += memcmp(&fresh, &zero, sizeof(zero)) != 0;
        random_floats();
        bad += two(139, s_arena + 64, 0, 0, 0).eax != 0;
        after = floats();
        bad += memcmp(&after, &before, sizeof(after)) != 0;
    }
    check(bad == 0, "139 and 142: the whole floating point state, there and back");

    /* which memory there is. The toolkit maps the RAM's mirrors one by one at fixed host addresses and only
     * warns when one can't be mapped: under ASan another thread's mapping now and then lands in the gap first
     * ("Mirror 5: FAILED ... (error 8)", "RAM mirror: 27/28 views mapped"). So each mirror is judged by what
     * the toolkit reports for it (patch 0052): a mapped one must be memory and show the RAM's bytes, one that
     * isn't must be refused, and no more may be missing than the toolkit's own comment expects (3 of 28) */
    memcpy(host(s_arena), "mirrored", 8);
    for (i = 1; i <= XBOX_NUM_MIRRORS && (uint64_t)(i + 1) * size <= 0x80000000u; i++) {
        const uint32_t view = i * size;
        count++;
        if (xbox_GuestViewLeft(view) == size) {
            mapped++;
            wrong += !xk_mem(s_arena + view, 8) || memcmp(xk_mem(s_arena + view, 8), "mirrored", 8) != 0;
            if (!mirror) mirror = view; /* (the first mapped one, for the checks below) */
        } else {
            wrong += xbox_GuestViewLeft(view) != 0 || xk_mem(s_arena + view, 8) != NULL;
        }
    }
    if (mapped < count) printf("  (%u of %u RAM mirrors mapped by the toolkit; the others are refused)\n", mapped, count);
    check(wrong == 0 && mirror && mapped + 3 >= count, "the mirrors of the RAM the toolkit mapped are memory, the others aren't");
    check(!xk_mem(mirror + size - 4, 5) && xk_mem(mirror + size - 4, 4) && !xk_mem(0x7F000000u, 4) && !xk_mem(0xFD000000u, 4),
          "up to their end, and nothing above them");
    /* The physical window is mapped at a fixed host address. When that failed at start (patch 0053 tells, and the
     * "physical window ... is mapped" check earlier has FAILED already), writing through it would crash the test
     * instead of failing it. Patch 0054 reserves the window together with the RAM, so it should no longer happen */
    if (xbox_ContigWindowMapped()) {
        for (i = 0; i < 16; i++) put32(0x80001000u + 4 * i, 0x71717171u);
        check(xk_mem(0xF0001000u, 64) && !memcmp(xk_mem(0xF0001000u, 64), xk_mem(0x80001000u, 64), 64),
              "the tiled window is memory, the same as at 0x80000000");
        check(two(269, 0xF0001000u, 64, 0x71717171u, 0).eax == 64 && two(269, s_arena + mirror, 8, get32(s_arena), 0).eax == 4,
              "269 looks at both");
        memset(host(0x80001000u), 0, 64);
    } else {
        check(0, "the physical window at 0x80000000 is there for the tiled-window checks (left out)");
    }

    /* forbidden pages, and the store looking for lost states in them */
    for (i = 0; i < 256; i++) bad += two(142, pages + 32 * i, 0, 0, 0).eax != 0;
    check(bad == 0 && two(142, s_arena + 64, 0, 0, 0).eax == 0xC000009Au, "256 states are kept, the next is refused");
    two(182, pages + 4096, 4096, 1, 0); /* PAGE_NOACCESS */
    check(!xk_mem(pages + 4096, 1) && !xk_mem(pages + 8191, 1) && !xk_mem(pages + 4000, 200) && !xk_mem(pages + 4096, 8192),
          "a forbidden page isn't memory for us");
    check(xk_mem(pages + 4095, 1) && xk_mem(pages + 8192, 4096) && xk_mem(pages + 4096 + mirror, 4), "its neighbours and its mirror are");
    check(two(142, s_arena + 64, 0, 0, 0).eax == 0, "a search for lost states passes over a forbidden page");
    put32(s_arena, pages + 4096);
    put32(s_arena + 4, 4096);
    check(two(204, s_arena, s_arena + 4, 4, s_arena + 8).eax == 0 && xk_mem(pages + 4096, 4096), "allowed again");
    check(two(204, s_arena, s_arena + 4, 0x104, s_arena + 8).eax == 0 && !xk_mem(pages + 4096, 4), "a guard page isn't touched");
    two(182, pages + 4096, 4096, 2, 0); /* PAGE_READONLY */
    check(xk_mem(pages + 4096, 4096) != NULL, "a page that may only be read is memory");
    two(182, pages + 4096, 4096, 4, 0);

    /* the end */
    for (i = 0; i < 3; i++) two(128, 0, 0, 0, 0);
    lines = xk_seam_notes();
    xk_host_finish();
    check(xk_seam_notes() > lines, "the totals come at the end");
    lines = xk_seam_notes();
    xk_host_finish();
    check(xk_seam_notes() == lines, "and once");
}

/* ---- group 5: the picture ---- */

static const uint16_t s_five[] = { 1, 1, 2, 2, 3, 3, 4, 4, 46, 46 };
static After five(int ours, uint32_t number, uint32_t a, uint32_t b, uint32_t c, uint32_t d, uint32_t e, uint32_t f)
{
    const uint32_t arg[XK_MAX_ARGS] = { a, b, c, d, e, f };
    unsigned k = 0;
    After after;
    while (s_five[k] != number) k++;
    after = call(k + (unsigned)ours, xk_number(number), arg, 0, 0x0DD0DD0Du);
    check(after.esp == s_stack && after.edx == 0x0DD0DD0Du, "stack and EDX after a call of group 5");
    return after;
}

static void group_five(void)
{
    static const uint32_t pictures[] = { 0x00BF4000u, 0x83C00000u, 0x03C00000u, 0x00001000u };
    static const uint32_t modes[] = { 0x080F0D12u, 0x12345678u }; /* one the table knows, one it doesn't */
    const uint32_t result = s_arena + 16;
    unsigned i, k, bad = 0;
    check(!xk_seam_choose("ours:1") && !xk_seam_choose("ours:3,46") && xk_seam_is_ours(46) && !xk_seam_is_ours(3),
          "1 and 4 change over together, 2 and 3 too, 46 by itself");
    check(xk_seam_choose("ours:1-4,46"), "group 5 can be chosen");
    memset(s_second, 0, sizeof(s_second));
    imports(s_five, sizeof(s_five) / sizeof(s_five[0]), both);
    for (i = 0; i < 2; i++) {
        five((int)i, 4, 0x81234000u + i, 0, 0, 0, 0, 0);
        check(five((int)i, 1, 0, 0, 0, 0, 0, 0).eax == 0x81234000u + i, "1 gives back what 4 was given");
        five((int)i, 4, 0, 0, 0, 0, 0, 0);
    }
    /* the questions games ask: the same answer. 1, 8, 9, 11 and 14 with a Result differ on purpose (no game
     * seen does that); without one nothing is written */
    for (i = 0; i < 40 * 8; i++) {
        const uint32_t option = i % 40, param = i / 40 * 3, base = i & 1 ? 0xFD000000u : 0;
        uint32_t answer[2];
        const int with = option != 1 && option != 8 && option != 9 && option != 11 && option != 14;
        for (k = 0; k < 2; k++) {
            memset(host(s_arena), 0xEE, 64);
            five((int)k, 2, base, option, param, with ? result : 0, 0, 0);
            answer[k] = get32(result);
            for (unsigned at = 0; at < 64; at++) bad += (at < 16 || at > 19) && *host(s_arena + at) != 0xEE;
        }
        bad += answer[0] != answer[1] || (option == 6 && answer[1] != 0x00400104u);
    }
    check(bad == 0, "2: what a game is told about the picture is what it was told before");
    for (i = 0; i < 8; i++) {
        uint32_t shown[2], pitch[2];
        for (k = 0; k < 2; k++) {
            xbox_SetDisplayFramebuffer(0, 0);
            bad += five((int)k, 3, 0xFD000000u, 0, modes[i / 4], 0x1E, 2560, pictures[i % 4]).eax != 0;
            shown[k] = xbox_GetDisplayFramebuffer(&pitch[k]);
        }
        bad += shown[0] != shown[1] || !shown[1] || pitch[0] != pitch[1] || pitch[1] != 2560;
    }
    check(bad == 0, "3: the picture is looked for in the same place, for unknown modes too");
    five(1, 46, 1, 0, 76, s_arena, 4, 0);
    check(get32(s_arena) == 0x1F000114u, "46: the graphics chip's bytes 76 to 79");
    put32(s_arena, 0x1F00011Fu);
    five(1, 46, 1, 0, 76, s_arena, 4, 1);
    put32(s_arena, 0);
    five(1, 46, 1, 0, 76, s_arena, 4, 0);
    check(get32(s_arena) == 0x1F00011Fu, "46: and what is written there stays");
}

/* ---- group 4: the end ---- */

#define A_FUNCTION 0x00012340u /* the address of our stand-in for a function of a game */
static uint32_t s_called[4], s_calls;
static char s_text[64];
static XkEnd s_end;
static char s_path[64];
static int s_code = -1;
static jmp_buf s_gone;

static void a_function(void) /* one argument, taken off the stack by the function itself */
{
    if (s_calls < 4) s_called[s_calls] = get32(g_esp + 4);
    s_calls++;
    g_ebx = g_esi = g_edi = 0xBADBAD00u;
    g_esp += 8;
}
void (*kernel_twin_function(uint32_t xbox_va))(void) { return xbox_va == A_FUNCTION ? a_function : NULL; }

static unsigned s_left_waiting = ~0u, s_left_short = ~0u;
static void would_leave(const XkEnd *end, int code)
{
    unsigned written, dropped;
    int writer;
    xk_seam_ring_counts(&written, &dropped, &writer); /* (before the program would end: every line of ours out) */
    s_left_waiting = xk_seam_notes_waiting();
    s_left_short = xk_seam_notes() - (written + dropped);
    s_end = *end;
    snprintf(s_path, sizeof(s_path), "%s", end->path);
    s_code = code;
    longjmp(s_gone, 1);
}
static void take_text(const char *text, uint32_t bytes)
{
    snprintf(s_text, sizeof(s_text), "%.*s", (int)bytes, text);
}

/* Once: afterwards the program counts as ended */
static void group_four(void)
{
    static const uint16_t numbers[] = { 8, 47, 49, 164 };
    static const XkNumber print = { 8, XK_STDCALL, 16, "DbgPrint" }; /* (its arguments on the stack for once) */
    static const char path[] = "\\Device\\CdRom0;another.xbe";
    const uint32_t page = xbox_HeapAlloc(4096, 4096), record = s_arena + 256;
    uint32_t arg[XK_MAX_ARGS] = { 0 }, launch;
    unsigned i;
    After a;
    check(!xk_seam_choose("ours:49"), "the ending changes over whole");
    check(xk_seam_choose("ours:8,47,49,95,164,360"), "group 4 can be chosen");
    imports(numbers, 4, xk_seam_import);
    launch = get32(s_table + 12);
    check(launch == xk_seam_data_address(164) && get32(launch) == 0, "no launch page at the start");
    xk_host_test(would_leave, take_text);

    memcpy(host(s_arena), "%s: %d of %04X", 15);
    memcpy(host(s_arena + 32), "lap", 4);
    arg[0] = s_arena; arg[1] = s_arena + 32; arg[2] = (uint32_t)-3; arg[3] = 0xBEE;
    a = call(0, &print, arg, 1, 2);
    check(!strcmp(s_text, "lap: -3 of 0BEE") && a.eax == 0 && a.esp == s_stack - 16, "8: text and arguments from the game's stack");

    for (i = 0; i < 3; i++) { /* priorities 1, 9 and 5; the last is taken out again */
        put32(record + 16 * i, A_FUNCTION);
        put32(record + 16 * i + 4, i == 0 ? 1 : i == 1 ? 9 : 5);
        arg[0] = record + 16 * i; arg[1] = 1;
        call(1, xk_number(47), arg, 0, 0);
    }
    arg[1] = 0;
    call(1, xk_number(47), arg, 0, 0);

    memset(host(page), 0, 4096);
    memcpy(host(page + 8), path, sizeof(path));
    put32(page + 4, 0x12345678u);
    put32(launch, page);
    arg[0] = 2; /* a quick restart */
    /* our lines must be out when the game leaves, though the writer thread is stuck (at stderr's lock, holding the
     * first line); the second, written just before, waits in the ring */
    check(ring_settled(), "the ring is empty before the end");
    LOG_LOCK();
    xk_note("self-test: a line the stuck writer holds");
    for (i = 0; i < 500 && xk_seam_notes_waiting(); i++) xbox_HostSleepNs(2000000u);
    check(xk_seam_notes_waiting() == 0, "the writer takes the line and stops at stderr's lock");
    xk_note("self-test: the last line before the end");
    g_ebx = 0x11; g_esi = 0x22; g_edi = 0x33;
    if (!setjmp(s_gone)) call(2, xk_number(49), arg, 0, 0);
    LOG_UNLOCK();
    check(s_left_waiting == 0 && s_left_short == 1, "49: every line of ours is out when the game leaves (but the stuck writer's)");
    check(s_calls == 2 && s_called[0] == record + 16 && s_called[1] == record, "49: the shutdown list, the higher priority first");
    check(g_ebx == 0x11 && g_esi == 0x22 && g_edi == 0x33, "and the registers stay as they were");
    check(s_code == 0 && s_end.kind == XK_END_LAUNCH && s_end.page_program == 0x12345678u && !strcmp(s_path, path)
          && s_end.folder_length == 14, "and the launch page says which program is to come");
    xk_host_test(NULL, NULL);
}

static void groups(void)
{
    unsigned i, calls;
    char what[120];
    s_all = malloc(g_xbox_map_size ? g_xbox_map_size : g_xbox_total_ram);
    if (!s_all) { check(0, "room for a copy of the memory"); return; }
    xk_seam_install(); /* (the other tests put functions of their own in some places) */
    /* group 6 (memory) is listed, but waits for RAM as one store: neither by number nor with "ours" */
    check(xk_seam_is_ours(15) == 0 && !xk_seam_choose("ours:15,17,23,165,166,168,171,173,175,176,178-182,184,199,217")
          && !xk_seam_is_ours(15) && !xk_seam_is_ours(217), "group 6 can't be chosen yet");
    check(xk_seam_choose("ours") && xk_seam_is_ours(24) && xk_seam_is_ours(125) && !xk_seam_is_ours(15) && !xk_seam_is_ours(184),
          "ours: everything of ours but group 6");
    check(xk_seam_choose("ours:24,269,279,289,301,304,305,335-337,340"), "groups 1 and 3 can be chosen");
    for (i = 0; i < sizeof(s_group_twins) / sizeof(s_group_twins[0]); i++) {
        snprintf(what, sizeof(what), "%u: ours differs from xboxrecomp's only where its note says so", s_group_twins[i].number);
        s_explained = 0;
        calls = s_group_twins[i].number == 24 ? 4000 : 100000; /* (xboxrecomp's logs every unknown setting) */
        check(twin(&s_group_twins[i], calls, 1) == 0, what);
        printf("RecompArch Xbox core: kernel function %u: %u calls, %u differ as they should\n",
               s_group_twins[i].number, calls, s_explained);
    }
    both_kinds();
    sums();
    answers();
    group_data();
    group_two();
    group_five();
    group_four(); /* (last: it ends the "program") */
    free(s_all);
}

/* ---- the start line and the call counts (xk_seam_report, xk_seam_install, xk_seam_calls) ---- */

/* What a function writes to stderr: fd 2 goes into a temporary file meanwhile */
static void caught(void (*what)(void), char *text, size_t room)
{
    FILE *f = tmpfile();
    int saved;
    size_t got = 0;
    text[0] = 0;
    if (!f) { check(0, "a temporary file for stderr"); return; }
    fflush(stderr);
    saved = dup(2);
    if (saved < 0 || dup2(fileno(f), 2) < 0) { check(0, "stderr can be caught"); fclose(f); return; }
    what();
    fflush(stderr);
    dup2(saved, 2);
    close(saved);
    rewind(f);
    got = fread(text, 1, room - 1, f);
    text[got] = 0;
    fclose(f);
}

static void set_count(const char *value)
{
#ifdef _WIN32
    _putenv_s("RECOMP_XBOX_KERNEL_COUNT", value);
#else
    if (*value) setenv("RECOMP_XBOX_KERNEL_COUNT", value, 1); else unsetenv("RECOMP_XBOX_KERNEL_COUNT");
#endif
}

static void start_line_and_counts(void)
{
    static const uint16_t numbers[] = { 316, 320, 21 };
    static const uint32_t args[XK_MAX_ARGS] = { 'a' };
    static char text[8192];
    /* the start line counts the imports that are ours, not the functions there are */
    xk_seam_add(s_standins, 2);
    check(xk_seam_choose("ours:316"), "ours:316");
    imports(numbers, 3, xk_seam_import);
    call(0, xk_number(316), args, 0, 0);
    check(xk_seam_report() == 1, "the start line counts one of three imports as ours");
    check(xk_seam_choose("ours:316,320") && xk_seam_report() == 2, "... and two when two are chosen");
    /* the call counts: nothing without RECOMP_XBOX_KERNEL_COUNT=1, ours and the toolkit's apart with it */
    set_count("");
    caught(xk_seam_calls, text, sizeof(text));
    check(strstr(text, "calls so far") == NULL, "no call counts without RECOMP_XBOX_KERNEL_COUNT"); /* (the ring's writer may add lines) */
    set_count("1");
    caught(xk_seam_calls, text, sizeof(text));
    check(strstr(text, "calls so far, RecompArch's own: 316:") != NULL && strstr(text, "calls so far, xboxrecomp's:") != NULL,
          "RECOMP_XBOX_KERNEL_COUNT=1: ours (316) and xboxrecomp's are counted apart");
    set_count("");
    /* a new start forgets the last program's imports */
    xk_seam_install();
    check(xk_seam_choose("ours:316,320") && xk_seam_report() == 0, "xk_seam_install forgets what was imported before");
}

/* A program without anything in it, for the toolkit to set the console's memory up around */
static int console_memory(void)
{
    static uint8_t xbe[4096];
    static const struct { unsigned at; uint32_t value; } fields[] = {
        { 0, 0x48454258u /* "XBEH" */ }, { 0x104, 0x00010000u }, { 0x108, 0x1000 }, { 0x10C, 0x1000 },
        { 0x110, 0x178 }, { 0x118, 0x00010178u }, { 0x120, 0x00010200u },
    };
    unsigned i;
    for (i = 0; i < sizeof(fields) / sizeof(fields[0]); i++) memcpy(xbe + fields[i].at, &fields[i].value, 4);
    if (!xbox_MemoryLayoutInit(xbe, sizeof(xbe))) return 0;
    g_xbox_mem_offset = xbox_GetMemoryOffset();
    s_table = xbox_HeapAlloc(64 + 4 * XBOX_KERNEL_THUNK_TABLE_SIZE, 4096) + 64;
    s_arena = xbox_HeapAlloc(ARENA, 4096);
    s_stack = xbox_HeapAlloc(4096, 4096) + 2048;
    return s_table > 64 && s_arena && s_stack > 2048;
}

int kernel_twin_check(void)
{
    if (!console_memory()) { check(0, "the console's memory can be set up"); return s_failed; }
    sizes();
    choosing();
    data_exports();
    log_lines();
    twins();
    switch_not_set();
    groups();
    log_stuck();
    log_flood();
    start_line_and_counts();
    xk_seam_choose(NULL);
    return s_failed;
}
