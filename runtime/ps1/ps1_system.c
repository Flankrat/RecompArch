/* SPDX-License-Identifier: GPL-2.0-or-later */
/* ps1_system.c: the console's own system (what its ROM would do) as native code: events, threads, interrupts,
 * the heap, controllers, drawing calls and text. No system file is used or needed.
 *
 * Taken from PCSX-ReARMed, libpcsxcore/psxbios.c as of October 2022 (commit a94ccc7), and changed for RecompArch in December
 * 2026: works on ps1_bus.h's state; handlers the program registered are not run inside a system call but
 * one after the other through a list of what is still to do, so that a frame may end, a thread change or a
 * state be saved at any moment; the plain C library functions are written new; drawing calls as they were
 * before October 2021. Not taken: the rework of 2023 and later, machine code that imitates the ROM, the fonts'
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

#include "ps1_join_api.h"
#include "ps1_machine.h"
#include "ps1_system.h"

enum { V0 = 2, A0 = 4, A1, A2, A3, S0 = 16, K0 = 26, GP = 28, SP, FP, RA };
enum { STATUS = 12, CAUSE = 13, EPC = 14 };
#define REG(n) (s->r[n])
#define BACK 0x80001000u        /* where a handler we called returns to */
/* The stack handlers run on: just under the end of the 64 KB that belong to the system. Our own choice, as is
 * the first random number below; neither is a value of the console's ROM. */
#define INTERRUPT_STACK 0x8000FF00u
/* What lies at the system's entries: a branch to itself. The core's interpreter may run an instruction or two
 * further than asked (those behind a load cost nothing); so it can't run past an entry before we look. */
#define STAY 0x1000FFFFu

/* events */
enum { UNUSED = 0, WAITING = 0x1000, ACTIVE = 0x2000, HAPPENED = 0x4000, CALLS_BACK = 0x1000 };
typedef struct { uint32_t status, mode, handler; } Event;
typedef struct { uint32_t status, reg[34], pc; } Thread; /* status 0 free, 1 waiting, 2 running */

/* what is left to do when a called handler comes back */
typedef struct
{
    uint32_t call[24], arg[24], count, next; /* handlers to call; arg goes into s0 */
    uint32_t ra;        /* a system call's caller... */
    uint32_t interrupt; /* ...or 1: an interrupted program */
} Todo;

static struct
{
    Event events[6][32][32]; /* kind, number, what happened */
    Thread threads[8];
    uint32_t thread;
    uint32_t saved[35];
    uint32_t chain[8], exit_jump;
    uint32_t heap, heap_end;
    uint32_t pad_word, pad_buffer[2], pad_length[2], pads_on;
    uint32_t random, clear_timer[4];
    Todo todo[8];
    uint32_t depth;
} sys;

static void (*text_out)(char);
static uint32_t unknown_calls[3][8]; /* a bit per call nobody has written yet */

/* ---- memory ---- */
static inline uint8_t* at(MipsState* s, uint32_t a) { return s->ram + (a & s->ram_mask); }
static inline uint32_t get32(MipsState* s, uint32_t a) { uint32_t v; memcpy(&v, s->ram + (a & s->ram_mask & ~3u), 4); return v; }
static inline void put32(MipsState* s, uint32_t a, uint32_t v)
{
    memcpy(s->ram + (a & s->ram_mask & ~3u), &v, 4);
    ps1_join_written(a & ~3u, 4);
}
static inline uint8_t get8(MipsState* s, uint32_t a) { return *at(s, a); }
static inline void put8(MipsState* s, uint32_t a, uint8_t v) { *at(s, a) = v; ps1_join_written(a, 1); }
static uint32_t io_read(MipsState* s, uint32_t a, unsigned size) { return s->bus->load(s, a, size, 0); }
static void io_write(MipsState* s, uint32_t a, uint32_t v, unsigned size) { s->bus->store(s, a, v, size, 0); }

/* ---- calling the program's handlers ---- */
static void go_on(MipsState* s)
{
    Todo* t = &sys.todo[sys.depth - 1];
    if (t->next < t->count)
    {
        REG(S0) = t->arg[t->next] ? t->arg[t->next] : REG(S0);
        REG(RA) = BACK;
        s->pc = t->call[t->next++];
        return;
    }
    sys.depth--;
    if (!t->interrupt) { REG(RA) = t->ra; s->pc = t->ra; return; }
    if (sys.exit_jump)
    {
        /* the program wants to come back at a place of its own (setjmp's buffer) */
        uint32_t i, b = sys.exit_jump;
        io_write(s, 0x1F801070, 0, 4);
        REG(RA) = get32(s, b); REG(SP) = get32(s, b + 4); REG(FP) = get32(s, b + 8);
        for (i = 0; i < 8; i++) REG(S0 + i) = get32(s, b + 12 + 4 * i);
        REG(GP) = get32(s, b + 44);
        REG(V0) = 1;
        s->pc = REG(RA);
        return;
    }
    io_write(s, 0x1F801070, 0, 4);
    ps1_system_resume(s);
}
/* ReturnFromException: the program as it was */
void ps1_system_resume(MipsState* s)
{
    memcpy(s->r, sys.saved, 34 * 4);
    s->pc = s->cop0[EPC]; /* (in a delay slot that is the branch: it runs again) */
    REG(K0) = s->cop0[EPC];
    s->cop0[STATUS] = (s->cop0[STATUS] & ~0xFu) | (s->cop0[STATUS] >> 2 & 0xFu);
}
static Todo* new_todo(uint32_t ra, uint32_t interrupt)
{
    Todo* t = &sys.todo[sys.depth < 7 ? sys.depth++ : 7];
    t->count = t->next = 0;
    t->ra = ra;
    t->interrupt = interrupt;
    return t;
}
static void add_call(Todo* t, uint32_t handler, uint32_t arg)
{
    if (handler && t->count < 24) { t->arg[t->count] = arg; t->call[t->count++] = handler; }
}
static void deliver(Todo* t, uint32_t kind, uint32_t n, uint32_t what)
{
    Event* e = &sys.events[kind][n][what];
    if (e->status != ACTIVE) return;
    if (e->mode == CALLS_BACK) add_call(t, e->handler, 0);
    else e->status = HAPPENED;
}

/* ---- events ---- */
static void which_event(uint32_t cls, uint32_t spec, uint32_t* kind, uint32_t* n, uint32_t* what)
{
    uint32_t i;
    *kind = cls >> 24 & 0xF;
    if (*kind > 5) *kind = 5;
    *n = cls & 0x1F;
    *what = spec == 0x0301 ? 16 : spec == 0x0302 ? 17 : 0;
    if (!*what) for (i = 0; i < 16; i++) if (spec >> i & 1) { *what = i; break; }
}
static Event* by_handle(uint32_t h) { return &sys.events[(h >> 5 & 7) % 6][h & 31][h >> 8 & 31]; }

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
#define ARGUMENT (n < 4 ? REG(A0 + n) : get32(s, REG(SP) + 4 * n))
    while ((c = (char)get8(s, format++)) != 0)
    {
        char text[80];
        unsigned k = 0, i;
        if (c != '%') { out(c); continue; }
        spec[k++] = '%';
        while ((c = (char)get8(s, format++)) != 0 && strchr("-+ #0123456789.*lh", c) && k < 12)
        {
            if (c == '*') { k += (unsigned)snprintf(spec + k, 5, "%d", (int)(ARGUMENT % 100)); n++; }
            else if (c != 'l' && c != 'h') spec[k++] = c;
        }
        if (!c) break;
        if (c == 'D') c = 'd';
        if (c == 'p') c = 'x';
        spec[k] = c; spec[k + 1] = 0;
        if (c == 's') { uint32_t a = ARGUMENT; n++; if (!a) continue; while ((c = (char)get8(s, a++)) != 0) out(c); continue; }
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
    while (get8(s, a) == ' ' || get8(s, a) == '\t') a++;
    if (get8(s, a) == '-') { minus = 1; a++; }
    else if (get8(s, a) == '+') a++;
    while (get8(s, a) >= '0' && get8(s, a) <= '9') n = n * 10 + get8(s, a++) - '0';
    return minus ? 0u - n : n;
}
static uint32_t next_random(void) { sys.random = sys.random * 1103515245u + 12345u; return sys.random >> 16 & 0x7FFF; }

/* ---- the calls: 1 when done (goes back to the caller), 2 when it set s->pc itself, 0 unknown ---- */
static int call_a(MipsState* s, uint32_t n)
{
    uint32_t i, a = REG(A0), b = REG(A1), c = REG(A2), v;
    switch (n)
    {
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
    case 0x3E: while ((v = get8(s, a++)) != 0) out((char)v); out('\n'); return 1;
    case 0x3F: print(s, a); return 1;
    case 0x44: ps1_join_written(0x80000000u, s->ram_mask + 1); return 1; /* FlushCache */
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
    uint32_t kind, number, what, i;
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
    case 0x07:
        which_event(a, b, &kind, &number, &what);
        deliver(new_todo(REG(RA), 0), kind, number, what);
        go_on(s);
        return 2;
    case 0x08:
        which_event(a, b, &kind, &number, &what);
        sys.events[kind][number][what].status = WAITING;
        sys.events[kind][number][what].mode = c;
        sys.events[kind][number][what].handler = REG(A3);
        REG(V0) = 0xF1000000u | what << 8 | kind << 5 | number;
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
    case 0x17: sys.depth = 0; ps1_system_resume(s); return 2;
    case 0x18: sys.exit_jump = 0; return 1;
    case 0x19: sys.exit_jump = a; return 1;
    case 0x20:
        which_event(a, b, &kind, &number, &what);
        if (sys.events[kind][number][what].status == HAPPENED) sys.events[kind][number][what].status = ACTIVE;
        return 1;
    case 0x3D: return call_a(s, 0x3C);
    case 0x3F: return call_a(s, 0x3E);
    case 0x5B: return 1;
    }
    return 0;
}
static int call_c(MipsState* s, uint32_t n)
{
    const uint32_t a = REG(A0) & 7, b = REG(A1);
    switch (n)
    {
    case 0x02: sys.chain[a] = b; REG(V0) = 0; return 1;
    case 0x03: sys.chain[a] = 0; REG(V0) = 0; return 1;
    case 0x0A: REG(V0) = sys.clear_timer[a & 3]; sys.clear_timer[a & 3] = b; return 1;
    }
    return 0;
}

static void interrupt(MipsState* s)
{
    const uint32_t due = io_read(s, 0x1F801070, 4) & io_read(s, 0x1F801074, 4);
    Todo* t;
    unsigned i;
    memcpy(sys.saved, s->r, 34 * 4);
    REG(SP) = REG(FP) = INTERRUPT_STACK;
    t = new_todo(0, 1);
    if (due & 1) { read_pads(s); deliver(t, 2, 3, 1); }
    for (i = 0; i < 3; i++)
        if (due >> (4 + i) & 1) { deliver(t, 2, i, 1); io_write(s, 0x1F801070, ~(16u << i), 4); }
    for (i = 0; i < 8; i++)
        if (sys.chain[i]) add_call(t, get32(s, sys.chain[i] + 4), get32(s, sys.chain[i] + 8));
    go_on(s);
}
static void system_call(MipsState* s)
{
    const uint32_t n = REG(A0);
    if (n == 1) { REG(V0) = (s->cop0[STATUS] & 0x404) == 0x404; s->cop0[STATUS] &= ~0x404u; }
    else if (n == 2) s->cop0[STATUS] |= 0x404;
    s->pc = s->cop0[EPC] + 4;
    s->cop0[STATUS] = (s->cop0[STATUS] & ~0xFu) | (s->cop0[STATUS] >> 2 & 0xFu);
}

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
        if (!sys.depth) return 0;
        go_on(s);
        s->cycles += 20;
        return 1;
    case 0x80:
        if (get32(s, 0x80) != STAY) return 0; /* the program has put a handler of its own there */
        n = s->cop0[CAUSE] >> 2 & 31;
        if (n == 0) interrupt(s);
        else if (n == 8) system_call(s);
        else return 0; /* a fault of the program: whoever runs the machine decides */
        s->cycles += 60;
        return 1;
    default: return 0;
    }
    n = REG(9) & 0xFF;
    done = table == 0 ? call_a(s, n) : table == 1 ? call_b(s, n) : call_c(s, n);
    if (!done) unknown_calls[table][n >> 5] |= 1u << (n & 31);
    if (done != 2) s->pc = REG(RA);
    s->cycles += 40;
    return 1;
}
void ps1_system_start(MipsState* s, void (*text)(char))
{
    static const uint32_t ENTRIES[5] = { 0x80, 0xA0, 0xB0, 0xC0, BACK };
    unsigned i;
    memset(&sys, 0, sizeof sys);
    memset(unknown_calls, 0, sizeof unknown_calls);
    for (i = 0; i < 5; i++) { put32(s, ENTRIES[i], STAY); put32(s, ENTRIES[i] + 4, 0); }
    sys.threads[0].status = 2;
    sys.random = 1;
    text_out = text;
    s->cop0[STATUS] = 0x40000000u;
    io_write(s, 0xFFFE0130u, 0x1E988u, 4); /* instruction cache on */
    io_write(s, 0x1F801060, 0x0B88, 4);
}
int ps1_system_unknown(unsigned table, unsigned n) { return unknown_calls[table][n >> 5 & 7] >> (n & 31) & 1; }
