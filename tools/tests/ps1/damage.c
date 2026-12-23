/* SPDX-License-Identifier: GPL-3.0-or-later */
/* The system's calls (runtime/ps1/ps1_system.c) alone, without the core, on memory a program has damaged: every call must
 * come back, and malloc must hand out nothing that isn't there. Prints "ok". */
#include <stdio.h>
#include <string.h>

#include "ps1_join_api.h"
#include "ps1_machine.h"
#include "ps1_system.h"

#define SIZE 0x200000u
#define HEAP 0x80100000u
static uint8_t ram[SIZE];
static MipsState s;
static uint32_t r[34], cop0[32];
static uint32_t load(MipsState* s, uint32_t a, unsigned size, int left) { (void)s; (void)a; (void)size; (void)left; return 0; }
static void store(MipsState* s, uint32_t a, uint32_t v, unsigned size, int left) { (void)s; (void)a; (void)v; (void)size; (void)left; }
static const Ps1Bus bus = { load, store, 0, 0, 0, 0, 0 };

void ps1_join_written(uint32_t a, uint32_t n) { (void)a; (void)n; }
void ps1_join_flush(void) {}
int64_t ps1_machine_time(void) { return s.cycles; }
static uint8_t card[PS1_CARD_SIZE];
int ps1_machine_card_here(unsigned slot) { return slot == 0; }
int ps1_machine_card_new(unsigned slot) { (void)slot; return 0; }
int ps1_machine_card_sector(unsigned slot, uint32_t n, uint8_t* data, bool write)
{
    if (slot || n >= PS1_CARD_SIZE / 128) return 0;
    if (write) memcpy(card + 128 * n, data, 128); else memcpy(data, card + 128 * n, 128);
    return 1;
}
uint16_t ps1_machine_pad_lines(unsigned port) { (void)port; return 0xFFFF; }

static void word(uint32_t a, uint32_t v) { memcpy(ram + (a & (SIZE - 1)), &v, 4); }
static uint32_t call(uint32_t n, uint32_t a, uint32_t b, uint32_t c)
{
    r[4] = a; r[5] = b; r[6] = c; r[9] = n; r[31] = 0x80010000u;
    s.pc = 0xA0;
    ps1_system(&s);
    return r[2];
}
static int wrong;
#define SAME(what, want) do { const uint32_t got = (what); if (got != (uint32_t)(want)) { printf("line %d: %x\n", __LINE__, (unsigned)got); wrong = 1; } } while (0)
static void heap(void) { memset(ram + (HEAP & (SIZE - 1)), 0, 0x1000); call(0x39, HEAP, 0x1000, 0); }

int main(void)
{
    uint32_t a, b;
    static uint8_t scratchpad[1024];
    s.r = r; s.cop0 = cop0; s.ram = ram; s.scratchpad = scratchpad; s.ram_mask = SIZE - 1; s.bus = &bus;
    ps1_system_start(&s, 0);
    /* a sound heap: all of it, not a word more */
    heap(); SAME(call(0x33, 0xFFC, 0, 0), HEAP + 4); SAME(call(0x33, 4, 0, 0), 0);
    heap(); SAME(call(0x33, 0x1000, 0, 0), 0); SAME(call(0x33, 0xFFFFFFFFu, 0, 0), 0); SAME(call(0x33, 0x200000, 0, 0), 0);
    /* size words that lead back to where they are, or out of the heap: in use, free, and behind a free one */
    heap(); word(HEAP, 0xFFFFFFFCu); SAME(call(0x33, 16, 0, 0), 0);
    heap(); word(HEAP, 0xFFFFFFFDu); SAME(call(0x33, 16, 0, 0), 0);
    heap(); word(HEAP, 0x00001001u); SAME(call(0x33, 16, 0, 0), 0);
    heap(); a = call(0x33, 16, 0, 0); b = call(0x33, 16, 0, 0); call(0x34, a, 0, 0);
    word(b - 4, 0xFFFFFFFDu); SAME(call(0x33, 64, 0, 0), 0);
    word(b - 4, 0xFFFFFFE9u); SAME(call(0x33, 64, 0, 0), 0);
    word(b - 4, 0xFFFFFFFCu); SAME(call(0x33, 64, 0, 0), 0); SAME(call(0x33, 16, 0, 0), a);
    /* lengths beyond all memory, and no zero to stop at */
    memset(ram, 'x', SIZE);
    SAME(call(0x29, HEAP, HEAP, 0xF1000000u), 0); SAME(call(0x2D, HEAP, HEAP + 1, 0xFFFFFFFFu), 0);
    SAME(call(0x2E, HEAP, 'y', 0xF1000000u), 0); SAME(call(0x17, HEAP, HEAP + 1, 0), 0); SAME(call(0x18, HEAP, HEAP, 0xFFFFFFFFu), 0);
    SAME(call(0x1E, HEAP, 'y', 0), 0); SAME(call(0x1F, HEAP, 'y', 0), 0);
    call(0x3E, HEAP, 0, 0); call(0x3F, HEAP, 0, 0); /* (texts too) */
    memset(ram, '7', SIZE); call(0x10, HEAP, 0, 0); memset(ram, ' ', SIZE); call(0x10, HEAP, 0, 0); memset(ram, 'x', SIZE);
    ram[5] = 'y'; /* (still found where memory starts again) */
    SAME(call(0x2E, HEAP, 'y', 0xF1000000u), HEAP + 0x100005u); SAME(call(0x29, HEAP, HEAP + 1, 0xFFFFFFFFu), (uint32_t)('x' - 'y'));
    if (!wrong) printf("ok\n");
    return wrong;
}
