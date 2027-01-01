/* SPDX-License-Identifier: GPL-2.0-or-later */
/* ps1_system.c: the console's own system (what its ROM would do) as native code: events, threads, interrupts,
 * the heap, controllers, drawing calls and text. No system file is used or needed.
 *
 * Taken from PCSX-ReARMed, libpcsxcore/psxbios.c as of October 2022 (commit a94ccc7), and changed for RecompArch in December
 * 2026: works on ps1_bus.h's state; handlers the program registered are not run inside a system call but
 * one after the other, with a note of what is still to do, so that a frame may end, a thread change or a
 * state be saved at any moment; events, the handlers' chains and the way through an interrupt are written new after
 * nocash's public description ("PlayStation Specifications", kernel chapter); so are the plain C library functions;
 * drawing calls as they were before October 2021. Not taken: the rework of 2023 and later, machine code that imitates the ROM, the fonts'
 * place in the ROM. Its notice:
 *
 *   Copyright (C) 2019 Ryan Schultz, PCSX-df Team, PCSX team, gameblabla,
 *   dmitrysmagin, senquack
 *
 *   This program is free software; you can redistribute it and/or modify
 *   it under the terms of the GNU General Public License as published by
 *   the Free Software Foundation; either version 2 of the License, or
 *   (at your option) any later version.
 *
 *   This program is distributed in the hope that it will be useful,
 *   but WITHOUT ANY WARRANTY; without even the implied warranty of
 *   MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 *   GNU General Public License for more details.
 *
 *   You should have received a copy of the GNU General Public License
 *   along with this program; if not, write to the
 *   Free Software Foundation, Inc.,
 *   51 Franklin Street, Fifth Floor, Boston, MA 02111-1307 USA.
 */
#include <stdio.h>
#include <string.h>

#include "ps1_cards.h"
#include "ps1_disc.h"
#include "ps1_join_api.h"
#include "ps1_machine.h"
#include "ps1_system.h"

enum { V0 = 2, A0 = 4, A1, A2, A3, S0 = 16, K0 = 26, GP = 28, SP, FP, RA };
enum { STATUS = 12, CAUSE = 13, EPC = 14 };
#define REG(n) (s->r[n])
#define BACK 0x80001000u        /* where an event's function returns to when the program set the event off */
#define BACK_INTERRUPT 0x80001010u /* where a handler returns to that we called for an interrupt */
/* The stack handlers run on: just under the end of the 64 KB that belong to the system. Our own choice, as is
 * the first random number below; neither is a value of the console's ROM. */
#define INTERRUPT_STACK 0x8000FF00u
/* What lies at the system's entries: a branch to itself. The interpreter hands over after every instruction, so nothing
 * there runs while the system is asked first (ps1_join.h); and where it isn't, nobody runs past an entry. */
/* The lists of the system's functions, for programs that look into them (nocash's document, "BIOS Patches": B(56h) and B(57h) give the
 * addresses of two; the one for A lies at 200h on every console). Each entry leads to three instructions that make the call. What a
 * program puts into a list itself is called in our function's place. Games also write over the console's own code, counted from
 * C(06h) and B(5Bh): those two have room behind them, where nothing runs and nothing of ours lies. Bit 8 of a call's number: it comes
 * from our entry, so the list isn't asked again (a program's own function may go on to the one it replaced). */
#define TABLE_A 0x80000200u
#define TABLE_B 0x80000600u
#define TABLE_C 0x80000800u
#define ENTRIES_AT 0x80002000u
#define EXCEPTION_HANDLER 0x80003800u /* C(06h) */
#define EARLY_CARD 0x80003900u        /* what its instructions at +70h name: a handler that games write to at +28h */
#define PAD_FUNCTION 0x80004000u      /* B(5Bh): written to up to +1988h */
enum { CALLS_A = 0xC0, CALLS_B = 0x5E, CALLS_C = 0x1D, FROM_ENTRY = 0x100 };
#define STAY 0x1000FFFFu
#define NOT_SAID 2u

/* events */
enum { UNUSED = 0, WAITING = 0x1000, ACTIVE = 0x2000, HAPPENED = 0x4000, CALLS_BACK = 0x1000, EVENTS = 64, EVENT_HANDLE = 0xF1000000 };
typedef struct { uint32_t status, class, spec, mode, handler; } Event;
typedef struct { uint32_t status, reg[34], pc; } Thread; /* status 0 free, 1 waiting, 2 running */

static struct
{
    Event events[EVENTS];
    Thread threads[8];
    uint32_t thread;
    /* the interrupted program, and how far its interrupt has got: one at a time, as in the console */
    uint32_t saved[34], saved_pc, saved_status;
    struct { uint32_t stage, element, second, source, next, left, handled, blank, cls, spec; } irq;
    uint32_t chain[4], exit_jump;
    uint32_t heap, heap_end;
    uint32_t pad_word, pad_buffer[2], pad_length[2], pads_on, cards_on;
    uint32_t random;
    /* 1: the system takes that interrupt back (3: the vertical blank), 0: the program does. NOT_SAID, until the program says
     * something: the system does if it had an event for it, or if the program has no way out of its own that could */
    uint32_t clear_timer[4], clear_pad, clear_others; /* (others: a bit for each interrupt, C(0D)) */
} sys;

static void (*text_out)(char);
static uint32_t unknown_calls[3][8]; /* a bit per call nobody has written yet */
static Ps1UnknownCall unknown_list[64];
static unsigned unknown_count;
static void note_unknown(MipsState* s, uint32_t table, uint32_t n)
{
    unsigned i, k;
    for (i = 0; i < unknown_count; i++)
        if (unknown_list[i].table == table && unknown_list[i].n == n) { unknown_list[i].times++; return; }
    unknown_calls[table][n >> 5] |= 1u << (n & 31);
    if (unknown_count == sizeof unknown_list / sizeof *unknown_list) return;
    unknown_list[unknown_count].table = table;
    unknown_list[unknown_count].n = n;
    for (k = 0; k < 4; k++) unknown_list[unknown_count].a[k] = REG(A0 + k);
    unknown_list[unknown_count].from = REG(RA);
    unknown_list[unknown_count++].times = 1;
}

/* ---- memory ---- */
static inline uint8_t* at(MipsState* s, uint32_t a) { return ps1_memory(s, a); }
static inline uint32_t get32(MipsState* s, uint32_t a) { uint32_t v; memcpy(&v, at(s, a & ~3u), 4); return v; }
static inline void put32(MipsState* s, uint32_t a, uint32_t v)
{
    memcpy(at(s, a & ~3u), &v, 4);
    ps1_join_written(a & ~3u, 4);
}
static inline uint8_t get8(MipsState* s, uint32_t a) { return *at(s, a); }
static inline void put8(MipsState* s, uint32_t a, uint8_t v) { *at(s, a) = v; ps1_join_written(a, 1); }
static uint32_t io_read(MipsState* s, uint32_t a, unsigned size) { return s->bus->load(s, a, size, 0); }
static void io_write(MipsState* s, uint32_t a, uint32_t v, unsigned size) { s->bus->store(s, a, v, size, 0); }

/* ---- events ----
 * Setting one off goes through all of them; one that calls back is called when it is met, so the search goes on
 * afterwards from where it was (*next). */
static uint32_t next_handler(uint32_t cls, uint32_t spec, uint32_t* next)
{
    while (*next < EVENTS)
    {
        Event* e = &sys.events[(*next)++];
        if (e->status != ACTIVE || e->class != cls || e->spec != spec) continue;
        sys.irq.handled = 1;
        if (e->mode != CALLS_BACK) e->status = HAPPENED;
        else if (e->handler) return e->handler;
    }
    return 0;
}
static Event* by_handle(uint32_t h) /* (a wrong one gets an event that is never used) */
{
    static Event none;
    memset(&none, 0, sizeof none);
    return (h & ~0xFFFFu) == EVENT_HANDLE && (h & 0xFFFF) < EVENTS ? &sys.events[h & 0xFFFF] : &none;
}
/* The program sets an event off itself. What is still to do lies on its own stack, as a function's variables do: so calls
 * within calls, other threads, and functions that leave by a jump and never come back are all right. The first 16 bytes
 * belong to the function that is called. */
enum { NOTE = 32, NOTE_RA = 16, NOTE_CLASS = 20, NOTE_SPEC = 24, NOTE_NEXT = 28 };
static void go_on(MipsState* s)
{
    const uint32_t note = REG(SP);
    uint32_t next = get32(s, note + NOTE_NEXT);
    const uint32_t handler = next_handler(get32(s, note + NOTE_CLASS), get32(s, note + NOTE_SPEC), &next);
    put32(s, note + NOTE_NEXT, next);
    REG(RA) = handler ? BACK : get32(s, note + NOTE_RA);
    s->pc = handler ? handler : REG(RA);
    if (!handler) REG(SP) += NOTE;
}
static void deliver(MipsState* s, uint32_t cls, uint32_t spec)
{
    REG(SP) -= NOTE;
    put32(s, REG(SP) + NOTE_RA, REG(RA));
    put32(s, REG(SP) + NOTE_CLASS, cls);
    put32(s, REG(SP) + NOTE_SPEC, spec);
    put32(s, REG(SP) + NOTE_NEXT, 0);
    go_on(s);
}

/* ---- controllers: read once a vertical blank ---- */
static void read_pads(MipsState* s)
{
    unsigned p;
    if (sys.pad_word)
    {
        const uint16_t a = ps1_machine_pad_lines(0), b = ps1_machine_pad_lines(1);
        put32(s, sys.pad_word, (uint32_t)(uint16_t)(a << 8 | a >> 8) | (uint32_t)(uint16_t)(b << 8 | b >> 8) << 16);
    }
    for (p = 0; p < 2; p++)
        if (sys.pads_on && sys.pad_buffer[p])
        {
            const uint16_t lines = ps1_machine_pad_lines(p);
            put8(s, sys.pad_buffer[p], 0);
            put8(s, sys.pad_buffer[p] + 1, 0x41);
            put8(s, sys.pad_buffer[p] + 2, (uint8_t)lines);
            put8(s, sys.pad_buffer[p] + 3, (uint8_t)(lines >> 8));
        }
}

/* ---- text ---- */
static void out(char c) { if (text_out) text_out(c); }
static void print(MipsState* s, uint32_t format)
{
    char c, spec[16];
    uint32_t n = 1;
    const uint32_t end = format + s->ram_mask; /* (a text without an end is all of memory, once) */
#define ARGUMENT (n < 4 ? REG(A0 + n) : get32(s, REG(SP) + 4 * n))
    while (end - format <= s->ram_mask && (c = (char)get8(s, format++)) != 0)
    {
        char text[80];
        unsigned k = 0, i;
        if (c != '%') { out(c); continue; }
        spec[k++] = '%';
        while ((c = (char)get8(s, format++)) != 0 && strchr("-+ #0123456789.*lh", c) && k < 12)
        {
            if (c == '*') { k += (unsigned)snprintf(spec + k, 5, "%d", (int)(ARGUMENT % 100)); n++; }
            else if (c == '-') { memmove(spec + 2, spec + 1, k - 1); spec[1] = c; k++; } /* (the console takes it after the width, too: "%2-d") */
            else if (c != 'l' && c != 'h') spec[k++] = c;
        }
        if (!c) break;
        if (c == 'D') c = 'd';
        if (c == 'p') c = 'x';
        spec[k] = c; spec[k + 1] = 0;
        if (c == 's')
        {
            const char* point = strchr(spec, '.');
            const int left = strchr(spec, '-') != NULL;
            uint32_t a = ARGUMENT, wide = 0, most = 0, len = 0;
            n++;
            if (!a) continue;
            for (i = 1; i < k && strchr("-+ #0", spec[i]); i++) {}
            for (; i < k && spec[i] >= '0' && spec[i] <= '9'; i++) wide = wide * 10 + (uint32_t)(spec[i] - '0');
            if (wide > 1000) wide = 1000;
            if (point) for (i = (unsigned)(point - spec) + 1; i < k && spec[i] >= '0' && spec[i] <= '9'; i++) most = most * 10 + (uint32_t)(spec[i] - '0');
            while ((!point || len < most) && len <= s->ram_mask && get8(s, a + len)) len++;
            if (!left) for (i = len; i < wide; i++) out(' ');
            for (i = 0; i < len; i++) out((char)get8(s, a + i));
            if (left) for (i = len; i < wide; i++) out(' ');
            continue;
        }
        if (!strchr("diuoxXc", c)) { out(c); continue; }
        snprintf(text, sizeof text, spec, ARGUMENT); /* (only the six conversions above get here) */
        n++;
        for (i = 0; text[i]; i++) out(text[i]);
    }
}

/* ---- the heap: chunks of a size word (bit 0: free) and the memory ---- */
static uint32_t heap_take(MipsState* s, uint32_t size)
{
    uint32_t c = sys.heap, want = (size + 3) & ~3u;
    if (!size || !sys.heap || size > s->ram_mask) return 0;
    while (c < sys.heap_end)
    {
        const uint32_t most = sys.heap_end - c - 4; /* a chunk that says it has more is damaged: there is no way on */
        uint32_t head = get32(s, c), room = head & ~3u;
        if (!head) { room = most; head = 1; } /* never used yet */
        if (room > most) return 0;
        while ((head & 1) && room < most) /* free ones next to each other are one */
        {
            const uint32_t after = get32(s, c + 4 + room);
            if (!after) { room = most; break; }
            if (!(after & 1)) break;
            if ((after & ~3u) > most - room - 4) return 0;
            room += 4 + (after & ~3u);
        }
        if ((head & 1) && room >= want)
        {
            if (room >= want + 4) put32(s, c + 4 + want, (room - want - 4) | 1);
            else want = room;
            put32(s, c, want);
            return c + 4;
        }
        if (head & 1) put32(s, c, room | 1);
        c += 4 + room;
    }
    return 0;
}

/* ---- the C library, written new ----
 * Main memory repeats itself, so whoever has looked at all of it once finds nothing new: no search goes on longer. */
static uint32_t once(MipsState* s, uint32_t n) { return n <= s->ram_mask ? n : s->ram_mask + 1; }
static int compare(MipsState* s, uint32_t a, uint32_t b, uint32_t most)
{
    for (most = once(s, most); most; most--)
    {
        const int x = get8(s, a++), y = get8(s, b++);
        if (x != y) return x - y;
        if (!x) return 0;
    }
    return 0;
}
static uint32_t length(MipsState* s, uint32_t a) { uint32_t n = 0; while (get8(s, a + n) && n < 0x200000) n++; return n; }
static void copy(MipsState* s, uint32_t to, uint32_t from, uint32_t n)
{
    uint32_t i;
    if (n > 0x200000) return;
    if (to <= from) for (i = 0; i < n; i++) *at(s, to + i) = *at(s, from + i);
    else for (i = n; i > 0; i--) *at(s, to + i - 1) = *at(s, from + i - 1);
    ps1_join_written(to, n);
}
static void set(MipsState* s, uint32_t to, uint8_t v, uint32_t n)
{
    uint32_t i;
    if (n > 0x200000) return;
    for (i = 0; i < n; i++) *at(s, to + i) = v;
    ps1_join_written(to, n);
}
static uint32_t find(MipsState* s, uint32_t a, uint32_t c, int last)
{
    uint32_t hit = 0, left;
    for (left = s->ram_mask + 1; left; left--, a++)
    {
        const uint8_t b = get8(s, a);
        if (b == (uint8_t)c) { hit = a; if (!last) return hit; }
        if (!b) break;
    }
    return hit;
}
static uint32_t to_number(MipsState* s, uint32_t a)
{
    uint32_t n = 0;
    int minus = 0;
    const uint32_t end = a + s->ram_mask;
    while (a != end && (get8(s, a) == ' ' || get8(s, a) == '\t')) a++;
    if (get8(s, a) == '-') { minus = 1; a++; }
    else if (get8(s, a) == '+') a++;
    while (a != end && get8(s, a) >= '0' && get8(s, a) <= '9') n = n * 10 + get8(s, a++) - '0';
    return minus ? 0u - n : n;
}
static uint32_t next_random(void) { sys.random = sys.random * 1103515245u + 12345u; return sys.random >> 16 & 0x7FFF; }

/* ---- the calls: 1 when done (goes back to the caller), 2 when it set s->pc itself, 0 unknown ---- */
static int call_a(MipsState* s, uint32_t n)
{
    uint32_t i, a = REG(A0), b = REG(A1), c = REG(A2), v;
    switch (n)
    {
    case 0x03: if (a != 1) return 0; for (i = 0, c = once(s, c); i < c; i++) out((char)get8(s, b + i)); REG(V0) = c; return 1; /* write: handle 1 is the text */
    case 0x09: if (b != 1) return 0; out((char)a); REG(V0) = 1; return 1; /* putc */
    case 0x0E: case 0x0F: REG(V0) = (int32_t)a < 0 ? 0u - a : a; return 1;
    case 0x10: case 0x11: REG(V0) = to_number(s, a); return 1;
    case 0x13: /* setjmp */
        put32(s, a, REG(RA)); put32(s, a + 4, REG(SP)); put32(s, a + 8, REG(FP));
        for (i = 0; i < 8; i++) put32(s, a + 12 + 4 * i, REG(S0 + i));
        put32(s, a + 44, REG(GP));
        REG(V0) = 0;
        return 1;
    case 0x14: /* longjmp */
        REG(RA) = get32(s, a); REG(SP) = get32(s, a + 4); REG(FP) = get32(s, a + 8);
        for (i = 0; i < 8; i++) REG(S0 + i) = get32(s, a + 12 + 4 * i);
        REG(GP) = get32(s, a + 44);
        REG(V0) = b;
        return 1;
    case 0x15: copy(s, a + length(s, a), b, length(s, b) + 1); REG(V0) = a; return 1;
    case 0x16: v = length(s, b); if (v > c) v = c; i = a + length(s, a); copy(s, i, b, v); put8(s, i + v, 0); REG(V0) = a; return 1;
    case 0x17: REG(V0) = (uint32_t)compare(s, a, b, 0xFFFFFFFFu); return 1;
    case 0x18: REG(V0) = (uint32_t)compare(s, a, b, c); return 1;
    case 0x19: copy(s, a, b, length(s, b) + 1); REG(V0) = a; return 1;
    case 0x1A: v = length(s, b); if (v > c) v = c; copy(s, a, b, v); set(s, a + v, 0, c - v); REG(V0) = a; return 1;
    case 0x1B: REG(V0) = a ? length(s, a) : 0; return 1;
    case 0x1C: case 0x1E: REG(V0) = a ? find(s, a, b, 0) : 0; return 1;
    case 0x1D: case 0x1F: REG(V0) = a ? find(s, a, b, 1) : 0; return 1;
    case 0x25: REG(V0) = a >= 'a' && a <= 'z' ? a - 32 : a; return 1;
    case 0x26: REG(V0) = a >= 'A' && a <= 'Z' ? a + 32 : a; return 1;
    case 0x27: copy(s, b, a, c); REG(V0) = a; return 1;
    case 0x28: set(s, a, 0, b); REG(V0) = a; return 1;
    case 0x29: case 0x2D: c = once(s, c); for (i = 0, v = 0; i < c && !v; i++) v = (uint32_t)(get8(s, a + i) - get8(s, b + i)); REG(V0) = v; return 1;
    case 0x2A: case 0x2C: copy(s, a, b, c); REG(V0) = a; return 1;
    case 0x2B: set(s, a, (uint8_t)b, c); REG(V0) = a; return 1;
    case 0x2E: c = once(s, c); for (i = 0; i < c && get8(s, a + i) != (uint8_t)b; i++) {} REG(V0) = i < c ? a + i : 0; return 1;
    case 0x2F: REG(V0) = next_random(); return 1;
    case 0x30: sys.random = a; return 1;
    case 0x33: REG(V0) = heap_take(s, a); return 1;
    case 0x34: if (a) put32(s, a - 4, get32(s, a - 4) | 1); return 1;
    case 0x37: v = heap_take(s, a * b); if (v) set(s, v, 0, a * b); REG(V0) = v; return 1;
    case 0x38:
        if (!b) { if (a) put32(s, a - 4, get32(s, a - 4) | 1); REG(V0) = 0; return 1; }
        v = heap_take(s, b);
        if (a && v) { i = get32(s, a - 4) & ~3u; copy(s, v, a, i < b ? i : b); put32(s, a - 4, get32(s, a - 4) | 1); }
        REG(V0) = v;
        return 1;
    case 0x39:
        v = a & s->ram_mask;
        if (b > s->ram_mask - v) b = s->ram_mask + 1 - v - 4;
        sys.heap = a & ~3u; sys.heap_end = sys.heap + (b & ~3u);
        put32(s, sys.heap, 0);
        return 1;
    case 0x3C: out((char)a); REG(V0) = a; return 1;
    case 0x3E: for (i = 0; i <= s->ram_mask && (v = get8(s, a++)) != 0; i++) out((char)v); out('\n'); return 1;
    case 0x3F: print(s, a); return 1;
    case 0x44: ps1_join_flush(); return 1; /* FlushCache */
    case 0x46: /* a picture into video memory */
        io_write(s, 0x1F801810, 0xA0000000u, 4);
        io_write(s, 0x1F801810, b << 16 | (a & 0xFFFF), 4);
        io_write(s, 0x1F801810, REG(A3) << 16 | (c & 0xFFFF), 4);
        v = get32(s, REG(SP) + 16);
        for (i = (c * REG(A3) + 1) / 2; i && i < 0x80000; i--, v += 4) io_write(s, 0x1F801810, get32(s, v), 4);
        return 1;
    case 0x47: /* the same by DMA */
        io_write(s, 0x1F801810, 0xA0000000u, 4);
        io_write(s, 0x1F801810, b << 16 | (a & 0xFFFF), 4);
        io_write(s, 0x1F801810, REG(A3) << 16 | (c & 0xFFFF), 4);
        io_write(s, 0x1F801814, 0x04000002, 4);
        io_write(s, 0x1F8010F4, 0, 4);
        io_write(s, 0x1F8010F0, io_read(s, 0x1F8010F0, 4) | 0x800, 4);
        io_write(s, 0x1F8010A0, get32(s, REG(SP) + 16), 4);
        io_write(s, 0x1F8010A4, (c * REG(A3) + 1) / 2 / 16 << 16 | 16, 4);
        io_write(s, 0x1F8010A8, 0x01000201, 4);
        return 1;
    case 0x48: io_write(s, 0x1F801814, a, 4); return 1;
    case 0x49: io_write(s, 0x1F801810, a, 4); return 1;
    case 0x4A: for (i = 0; i < b && i < 0x80000; i++) io_write(s, 0x1F801810, get32(s, a + 4 * i), 4); return 1;
    case 0x4B: /* a list of drawing commands by DMA */
        io_write(s, 0x1F801814, 0x04000002, 4);
        io_write(s, 0x1F8010F4, 0, 4);
        io_write(s, 0x1F8010F0, io_read(s, 0x1F8010F0, 4) | 0x800, 4);
        io_write(s, 0x1F8010A0, a, 4);
        io_write(s, 0x1F8010A4, 0, 4);
        io_write(s, 0x1F8010A8, 0x01000401, 4);
        return 1;
    case 0x4D: REG(V0) = io_read(s, 0x1F801814, 4); return 1;
    case 0x71: case 0x72: return 1;
    }
    return 0;
}
static int call_b(MipsState* s, uint32_t n)
{
    static const uint32_t TIMER = 0x1F801100;
    const uint32_t a = REG(A0), b = REG(A1), c = REG(A2), t = a & 3;
    uint32_t i;
    switch (n)
    {
    case 0x02: /* a timer: its target and how it counts */
        if (t != 3)
        {
            io_write(s, TIMER + 16 * t + 8, b, 2);
            io_write(s, TIMER + 16 * t + 4, (c & 0x1000 ? 0x50u : 0) | (c & 0x100 ? 8u : 0) | (c & 0x10 ? 1u : 0) | (c & 1 ? (t == 2 ? 0x200u : 0x100u) : 0), 2);
        }
        REG(V0) = t != 3;
        return 1;
    case 0x03: REG(V0) = t != 3 ? io_read(s, TIMER + 16 * t, 2) : 0; return 1;
    case 0x04: io_write(s, 0x1F801074, io_read(s, 0x1F801074, 4) | (t != 3 ? 16u << t : 1u), 4); REG(V0) = 1; return 1;
    case 0x05: io_write(s, 0x1F801074, io_read(s, 0x1F801074, 4) & ~(t != 3 ? 16u << t : 1u), 4); REG(V0) = 1; return 1;
    case 0x06: if (t != 3) { io_write(s, TIMER + 16 * t + 4, 0, 2); io_write(s, TIMER + 16 * t + 8, 0, 2); io_write(s, TIMER + 16 * t, 0, 2); } return 1;
    case 0x07: deliver(s, a, b); return 2;
    case 0x08:
        for (i = 0; i < EVENTS && sys.events[i].status; i++) {}
        if (i == EVENTS) { REG(V0) = 0xFFFFFFFFu; return 1; }
        sys.events[i].status = WAITING;
        sys.events[i].class = a;
        sys.events[i].spec = b;
        sys.events[i].mode = c;
        sys.events[i].handler = REG(A3);
        REG(V0) = EVENT_HANDLE | i;
        return 1;
    case 0x09: by_handle(a)->status = UNUSED; REG(V0) = 1; return 1;
    case 0x0A: /* waits: the program stays in this call until the event has happened */
        if (by_handle(a)->status == ACTIVE) { s->cycles += 200; return 2; }
        REG(V0) = by_handle(a)->status == HAPPENED;
        if (REG(V0)) by_handle(a)->status = ACTIVE;
        return 1;
    case 0x0B:
        REG(V0) = by_handle(a)->status == HAPPENED;
        if (REG(V0)) by_handle(a)->status = ACTIVE;
        return 1;
    case 0x0C: if (by_handle(a)->status != UNUSED) by_handle(a)->status = ACTIVE; REG(V0) = 1; return 1;
    case 0x0D: if (by_handle(a)->status != UNUSED) by_handle(a)->status = WAITING; REG(V0) = 1; return 1;
    case 0x0E: /* a new thread, not running yet */
        for (i = 1; i < 8 && sys.threads[i].status; i++) {}
        if (i == 8) { REG(V0) = 0xFFFFFFFFu; return 1; }
        memset(&sys.threads[i], 0, sizeof sys.threads[i]);
        sys.threads[i].status = 1; sys.threads[i].pc = a;
        sys.threads[i].reg[SP] = sys.threads[i].reg[FP] = b; sys.threads[i].reg[GP] = c;
        REG(V0) = 0xFF000000u | i;
        return 1;
    case 0x0F: sys.threads[a & 7].status = 0; REG(V0) = 1; return 1;
    case 0x10: /* another thread's turn */
        i = a & 7;
        REG(V0) = 1;
        if (!sys.threads[i].status || i == sys.thread) return 1;
        if (sys.threads[sys.thread].status == 2)
        {
            sys.threads[sys.thread].status = 1;
            sys.threads[sys.thread].pc = REG(RA);
            memcpy(sys.threads[sys.thread].reg, s->r, 34 * 4);
        }
        memcpy(s->r, sys.threads[i].reg, 34 * 4);
        s->pc = sys.threads[i].pc;
        sys.threads[i].status = 2;
        sys.thread = i;
        return 2;
    case 0x12: sys.pad_buffer[0] = a; sys.pad_length[0] = b; sys.pad_buffer[1] = c; sys.pad_length[1] = REG(A3); REG(V0) = 1; return 1;
    case 0x13:
        sys.pads_on = 1;
        io_write(s, 0x1F801074, io_read(s, 0x1F801074, 4) | 1, 4);
        s->cop0[STATUS] |= 0x401;
        return 1;
    case 0x14: sys.pads_on = 0; return 1;
    case 0x15:
        if (a != 0x20000000u && a != 0x20000001u) { REG(V0) = 0; return 1; }
        io_write(s, 0x1F801074, io_read(s, 0x1F801074, 4) | 1, 4);
        sys.pad_word = b;
        put32(s, b, 0xFFFFFFFFu);
        s->cop0[STATUS] |= 0x401;
        REG(V0) = 2;
        return 1;
    case 0x16: REG(V0) = sys.pad_word ? get32(s, sys.pad_word) : 0xFFFFFFFFu; return 1;
    case 0x17: ps1_system_resume(s); return 2;
    case 0x18: sys.exit_jump = 0; return 1;
    case 0x19: sys.exit_jump = a; return 1;
    case 0x20:
        for (i = 0; i < EVENTS; i++)
            if (sys.events[i].status == HAPPENED && sys.events[i].class == a && sys.events[i].spec == b) sys.events[i].status = ACTIVE;
        return 1;
    case 0x4A: sys.pads_on = a != 0 && sys.pad_buffer[0]; return 1; /* InitCard: whether the controllers are read along with the cards */
    case 0x4B:
        sys.cards_on = 1;
        io_write(s, 0x1F801074, io_read(s, 0x1F801074, 4) | 1, 4);
        s->cop0[STATUS] |= 0x401;
        REG(V0) = 1;
        return 1;
    case 0x4C: sys.cards_on = 0; return 1;
    case 0x35: return call_a(s, 0x03);
    case 0x3B: return call_a(s, 0x09);
    case 0x3D: return call_a(s, 0x3C);
    case 0x3F: return call_a(s, 0x3E);
    case 0x56: REG(V0) = TABLE_C; return 1;
    case 0x57: REG(V0) = TABLE_B; return 1;
    case 0x5B: REG(V0) = sys.clear_pad; sys.clear_pad = a != 0; return 1;
    }
    return 0;
}
static const uint32_t TABLES[3] = { TABLE_A, TABLE_B, TABLE_C }, CALLS[3] = { CALLS_A, CALLS_B, CALLS_C };
static uint32_t entry_of(uint32_t table, uint32_t n)
{
    if (table == 1 && n == 0x5B) return PAD_FUNCTION;
    if (table == 2 && n == 0x06) return EXCEPTION_HANDLER;
    return ENTRIES_AT + 16 * (n + (table > 0 ? CALLS_A : 0) + (table > 1 ? CALLS_B : 0));
}
static void make_tables(MipsState* s)
{
    static const uint32_t CALLED[] = { 0x7A0, 0x884, 0x894 }; /* (SetPadOutput and the two for the pads' flag: games call them there) */
    uint32_t table, n, at;
    for (table = 0; table < 3; table++)
        for (n = 0; n < CALLS[table]; n++)
        {
            at = entry_of(table, n);
            put32(s, TABLES[table] + 4 * n, at);
            put32(s, at, 0x240A0000u | (0xA0 + 0x10 * table)); /* li t2,A0h; jr t2; li t1,n */
            put32(s, at + 4, 0x01400008u);
            put32(s, at + 8, 0x24090000u | FROM_ENTRY | n);
        }
    for (n = 0; n < 3; n++) put32(s, PAD_FUNCTION + CALLED[n], 0x03E00008u); /* jr ra */
    put32(s, EXCEPTION_HANDLER + 0x70, 0x3C020000u | (EARLY_CARD >> 16)); /* lui v0; addiu v0: the address in their lower halves */
    put32(s, EXCEPTION_HANDLER + 0x74, 0x24420000u | (EARLY_CARD & 0xFFFF));
}
static int call_c(MipsState* s, uint32_t n)
{
    const uint32_t a = REG(A0) & 3, b = REG(A1);
    uint32_t e, before, left;
    switch (n)
    {
    case 0x00: case 0x01: case 0x0C: REG(V0) = 0; return 1; /* the system's own handlers into their chains: they always are there */
    case 0x0D: if (REG(A0) < 11) sys.clear_others = (sys.clear_others & ~(1u << REG(A0))) | (b != 0) << REG(A0); return 1;
    case 0x02: /* a new element goes first in its chain: { the next one, second function, first function } */
        put32(s, b, sys.chain[a]);
        sys.chain[a] = b;
        REG(V0) = 0;
        return 1;
    case 0x03:
        for (before = 0, e = sys.chain[a], left = 64; e && e != b && left; left--) { before = e; e = get32(s, e); }
        REG(V0) = e == b ? b : 0;
        if (!e || e != b) return 1;
        if (before) put32(s, before, get32(s, e)); else sys.chain[a] = get32(s, e);
        return 1;
    case 0x0A: REG(V0) = sys.clear_timer[a] != 0; sys.clear_timer[a] = b != 0; return 1;
    }
    return 0;
}

/* ---- interrupts ----
 * In the order of the public description: the program's handlers in chains 0 and 1, our own (blank and timers), chains 2 and
 * 3, an event for whatever is left (the default handler), then the program's own way out if it has set one. Everybody looks at the interrupt register himself and takes back what he
 * has handled, so an interrupt that nobody took back, or that came meanwhile, is still there when the program goes on:
 * the processor comes here again at once. */
static void take_back(MipsState* s, uint32_t bit) { io_write(s, 0x1F801070, ~bit, 4); }
static void call_for_interrupt(MipsState* s, uint32_t handler, uint32_t argument)
{
    REG(SP) = INTERRUPT_STACK;
    REG(A0) = argument;
    REG(RA) = BACK_INTERRUPT;
    s->pc = handler;
}
static void enter_stage(uint32_t stage)
{
    static const uint8_t CHAIN[5] = { 0, 1, 0xFF, 2, 3 };
    sys.irq.stage = stage; /* (5: the default handler, 6: done) */
    sys.irq.element = stage < 5 && CHAIN[stage] != 0xFF ? sys.chain[CHAIN[stage]] : 0;
    sys.irq.source = sys.irq.next = 0;
    sys.irq.left = 64; /* (a chain the program has damaged may lead in circles) */
}
static void interrupt_goes_on(MipsState* s)
{
    if (sys.irq.second)
    {
        /* a chain element's first function has answered: with something other than 0 the second gets that answer */
        const uint32_t second = sys.irq.second;
        sys.irq.second = 0;
        if (REG(V0)) { call_for_interrupt(s, second, REG(V0)); return; }
    }
    while (sys.irq.stage < 6)
    {
        if (sys.irq.stage == 5)
        {
            /* an event for each interrupt that is still there, 1000h: "it happened" */
            static const uint8_t CLASS[11] = { 1, 2, 3, 4, 5, 6, 6, 8, 11, 9, 10 }; /* F0000001 and up */
            uint32_t handler;
            if (sys.irq.source == 11) { sys.irq.stage = 6; continue; }
            if (!sys.irq.next && !(io_read(s, 0x1F801070, 4) & io_read(s, 0x1F801074, 4) & 1u << sys.irq.source)) { sys.irq.source++; continue; }
            if ((handler = next_handler(0xF0000000u | CLASS[sys.irq.source], 0x1000, &sys.irq.next)) != 0) { call_for_interrupt(s, handler, 0); return; }
            if (sys.clear_others >> sys.irq.source & 1) take_back(s, 1u << sys.irq.source);
            sys.irq.source++;
            sys.irq.next = 0;
            continue;
        }
        if (sys.irq.stage == 2)
        {
            static const uint32_t TIMER[4] = { 3, 2, 1, 0 }; /* 3: the blank */
            const uint32_t n = sys.irq.source < 4 ? TIMER[sys.irq.source] : 0, bit = n == 3 ? 1u : 16u << n;
            uint32_t handler;
            if (sys.irq.source == 5) { enter_stage(3); continue; }
            if (sys.irq.source == 4)
            {
                /* at a blank: what the memory cards have finished meanwhile, one event after the other */
                if (!sys.irq.next && (!sys.irq.blank || !ps1_cards_event(&sys.irq.cls, &sys.irq.spec))) { sys.irq.source++; continue; }
                if ((handler = next_handler(sys.irq.cls, sys.irq.spec, &sys.irq.next)) != 0) { call_for_interrupt(s, handler, 0); return; }
                sys.irq.next = 0;
                continue;
            }
            if (!sys.irq.next)
            {
                if (!(io_read(s, 0x1F801070, 4) & io_read(s, 0x1F801074, 4) & bit)) { sys.irq.source++; continue; }
                sys.irq.handled = 0;
                if (n == 3) { read_pads(s); sys.irq.blank = 1; }
            }
            if ((handler = next_handler(0xF2000000u | n, 2, &sys.irq.next)) != 0) { call_for_interrupt(s, handler, 0); return; }
            if (n == 3 && sys.clear_pad && (sys.pads_on || sys.pad_word || sys.cards_on)) sys.irq.handled = 2;
            if (sys.irq.handled == 2 || sys.clear_timer[n] == 1 || (sys.clear_timer[n] == NOT_SAID && (sys.irq.handled || !sys.exit_jump))) take_back(s, bit);
            sys.irq.source++;
            sys.irq.next = 0;
        }
        else
        {
            const uint32_t e = sys.irq.element;
            uint32_t first, second;
            if (!e || !sys.irq.left--) { enter_stage(sys.irq.stage + 1); continue; }
            sys.irq.element = get32(s, e);
            second = get32(s, e + 4);
            first = get32(s, e + 8);
            if (first) sys.irq.second = second;
            else first = second; /* (nobody to ask) */
            if (first) { call_for_interrupt(s, first, 0); return; }
        }
    }
    if (sys.exit_jump)
    {
        /* the program wants to come back at a place of its own (setjmp's buffer) */
        uint32_t i, b = sys.exit_jump;
        REG(RA) = get32(s, b); REG(SP) = get32(s, b + 4); REG(FP) = get32(s, b + 8);
        for (i = 0; i < 8; i++) REG(S0 + i) = get32(s, b + 12 + 4 * i);
        REG(GP) = get32(s, b + 44);
        REG(V0) = 1;
        s->pc = REG(RA);
        return;
    }
    ps1_system_resume(s);
}
static void interrupt(MipsState* s)
{
    memcpy(sys.saved, s->r, 34 * 4);
    sys.saved_pc = s->cop0[EPC];
    sys.saved_status = s->cop0[STATUS];
    REG(FP) = INTERRUPT_STACK;
    sys.irq.second = sys.irq.blank = 0;
    enter_stage(0);
    interrupt_goes_on(s);
}
/* ReturnFromException: the program as it was */
void ps1_system_resume(MipsState* s)
{
    memcpy(s->r, sys.saved, 34 * 4);
    s->pc = sys.saved_pc; /* (in a delay slot that is the branch: it runs again) */
    REG(K0) = sys.saved_pc;
    s->cop0[STATUS] = (sys.saved_status & ~0xFu) | (sys.saved_status >> 2 & 0xFu);
}
static void system_call(MipsState* s)
{
    const uint32_t n = REG(A0);
    if (n == 1) { REG(V0) = (s->cop0[STATUS] & 0x404) == 0x404; s->cop0[STATUS] &= ~0x404u; }
    else if (n == 2) s->cop0[STATUS] |= 0x404;
    s->pc = s->cop0[EPC] + 4;
    s->cop0[STATUS] = (s->cop0[STATUS] & ~0xFu) | (s->cop0[STATUS] >> 2 & 0xFu);
}

int ps1_system_has_handler(MipsState* s) { return get32(s, 0x80) == STAY; }
int ps1_system(MipsState* s)
{
    uint32_t n, table;
    int done;
    switch (s->pc & 0x1FFFFFFF)
    {
    case 0xA0: table = 0; break;
    case 0xB0: table = 1; break;
    case 0xC0: table = 2; break;
    case BACK & 0x1FFFFFFF:
        go_on(s);
        s->cycles += 20;
        return 1;
    case BACK_INTERRUPT & 0x1FFFFFFF:
        interrupt_goes_on(s);
        s->cycles += 20;
        return 1;
    case PS1_DISC_BACK & 0x1FFFFFFF:
        ps1_disc_program_ended(s);
        s->cycles += 20;
        return 1;
    case PS1_DISC_STOP & 0x1FFFFFFF:
        s->cycles += 2000; /* nothing is left to run; interrupts go on */
        return 1;
    case 0x80:
        if (!ps1_system_has_handler(s)) return 0; /* the program has put a handler of its own there */
        n = s->cop0[CAUSE] >> 2 & 31;
        if (n == 0) interrupt(s);
        else if (n == 8) system_call(s);
        else return 0; /* a fault of the program: whoever runs the machine decides */
        s->cycles += 60;
        return 1;
    default: return 0;
    }
    n = REG(9) & 0xFF;
    if (!(REG(9) & FROM_ENTRY) && n < CALLS[table])
    {
        const uint32_t to = get32(s, TABLES[table] + 4 * n);
        /* the program's own (a list that it has only written over leads nowhere: then it's ours) */
        if (to != entry_of(table, n) && to && !(to & 3) && PS1_IS_RAM(to)) { s->pc = to; s->cycles += 10; return 1; }
    }
    done = table == 0 ? call_a(s, n) : table == 1 ? call_b(s, n) : call_c(s, n);
    if (!done) done = ps1_disc_call(s, table, n);
    if (!done) done = ps1_cards_call(s, table, n);
    if (!done) note_unknown(s, table, n);
    if (done != 2) s->pc = REG(RA);
    s->cycles += 40;
    return 1;
}
void ps1_system_start(MipsState* s, void (*text)(char))
{
    static const uint32_t ENTRIES[8] = { 0x80, 0xA0, 0xB0, 0xC0, BACK, BACK_INTERRUPT, PS1_DISC_BACK, PS1_DISC_STOP };
    unsigned i;
    memset(&sys, 0, sizeof sys);
    memset(unknown_calls, 0, sizeof unknown_calls);
    unknown_count = 0;
    ps1_cards_start();
    ps1_disc_start();
    for (i = 0; i < 8; i++) { put32(s, ENTRIES[i], STAY); put32(s, ENTRIES[i] + 4, 0); }
    make_tables(s);
    sys.threads[0].status = 2;
    sys.random = 1;
    sys.irq.stage = 6;
    for (i = 0; i < 4; i++) sys.clear_timer[i] = NOT_SAID;
    sys.clear_pad = 1;
    text_out = text;
    s->cop0[STATUS] = 0x40000000u;
    io_write(s, 0xFFFE0130u, 0x1E988u, 4); /* instruction cache on */
    io_write(s, 0x1F801060, 0x0B88, 4);
    /* the drive's answers set their flags from the start, as after a console's own start from a disc: games wait for them without
     * ever enabling them (Crash Team Racing gave up after 16 seconds of black, then started the drive anew) */
    io_write(s, 0x1F801800, 1, 1); io_write(s, 0x1F801802, 0x1F, 1); io_write(s, 0x1F801800, 0, 1);
    /* the three timers count from the start: the system sets their mode to 0 (free, by the clock). Until something is written there the
     * core's stand still, and programs that measure with timer 2 without setting it wait for ever */
    for (i = 0; i < 3; i++) { io_write(s, 0x1F801104 + 16 * i, 0, 2); io_write(s, 0x1F801108 + 16 * i, 0, 2); io_write(s, 0x1F801100 + 16 * i, 0, 2); }
}
int ps1_system_unknown(unsigned table, unsigned n) { return unknown_calls[table][n >> 5 & 7] >> (n & 31) & 1; }
const Ps1UnknownCall* ps1_system_unknown_call(unsigned i) { return i < unknown_count ? &unknown_list[i] : NULL; }
