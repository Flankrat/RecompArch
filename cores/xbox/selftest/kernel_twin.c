// SPDX-License-Identifier: MIT (cores/xbox/LICENSE)
/* recomparch_xbox_check's look at the kernel seam (cores/xbox/kernel/xk_seam.h), without any game:
 *  - the sizes: every export takes off the guest stack what nxdk's list says, and the two of toolkit
 *    patch 0051 do so in a real call;
 *  - choosing: RECOMP_XBOX_KERNEL's forms, and that half a set is refused;
 *  - data exports of ours: a place of their own, filled before the game starts, the toolkit's untouched;
 *  - the log: a line that comes again and again stops after sixteen;
 *  - the twin test: the same call, through the toolkit's own dispatcher, once to xboxrecomp's function
 *    and once to ours. Result, registers, stack and every byte of the console's memory must be the
 *    same. Until a group of ours is there it runs on two stand-ins, functions no group has yet, and on
 *    faulty copies of them, which it must notice.
 * A new group adds its functions to s_twins with a maker of inputs each. */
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
#include "xk_seam.h"
#include "kernel_twin.h"

extern RECOMP_TLS uint32_t g_eax, g_ecx, g_edx, g_esp;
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
    unsigned i, wrong = 0;
    char what[120];
    check(xk_numbers_count == 371 && xk_numbers_count <= XBOX_KERNEL_THUNK_TABLE_SIZE, "the list has 371 exports");
    for (i = 0; i < xk_numbers_count; i++) {
        all[i] = xk_numbers[i].number;
        check(i == 0 || all[i] > all[i - 1], "the list is sorted");
        check(xk_numbers[i].arg_bytes <= 4 * XK_MAX_ARGS && xk_numbers[i].arg_bytes % 4 == 0, "whole arguments, ten at most");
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

/* ---- the twin test ---- */

typedef struct {
    uint16_t number;
    /* makes input i: arguments, and what lies in the arena (random already) */
    void (*input)(uint32_t *arg, unsigned i);
} Twin;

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
        t->input(arg, i);
        memcpy(before, host(s_arena), ARENA);
        a = call(0, n, arg, eax, edx);
        memcpy(old, host(s_arena), ARENA);
        memcpy(host(s_arena), before, ARENA);
        b = call(1, n, arg, eax, edx);
        same = a.eax == b.eax && a.edx == b.edx && a.esp == b.esp && b.esp == s_stack
            && memcmp(a.stack, b.stack, sizeof(a.stack)) == 0 && memcmp(old, host(s_arena), ARENA) == 0;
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
static const Twin s_twins[] = { { 316, input_char }, { 320, input_range } };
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

static void log_lines(void)
{
    unsigned i, before = xk_seam_notes();
    for (i = 0; i < 1000; i++) xk_note("self-test: line %u of one that comes 1000 times", i + 1);
    check(xk_seam_notes() == before + 16, "a line that comes again and again stops after sixteen");
    xk_note("self-test: another line");
    check(xk_seam_notes() == before + 17, "another line still comes");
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
    check(text[0] == 0, "no call counts without RECOMP_XBOX_KERNEL_COUNT");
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
    start_line_and_counts();
    xk_seam_choose(NULL);
    return s_failed;
}
