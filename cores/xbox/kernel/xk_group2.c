/* SPDX-License-Identifier: MIT
 * Copyright (c) 2026 RecompArch contributors
 *
 * The original Xbox kernel's clock, floating point state and short waits. The numbers R1 to R29 are the
 * rules of the notes this was written from; DESIGN.md explains why the parts without a lock are right.
 *
 * Any function here may be interrupted by another call of itself on the same thread, so nothing ever waits
 * for something that another caller holds. All atomics are sequentially consistent on purpose. */
#include "xk_group2.h"

#include <stdatomic.h>
#include <stdbool.h>
#include <stddef.h>
#include <string.h>

_Static_assert(ATOMIC_INT_LOCK_FREE == 2 && ATOMIC_LONG_LOCK_FREE == 2 && ATOMIC_LLONG_LOCK_FREE == 2 &&
                   ATOMIC_POINTER_LOCK_FREE == 2,
               "interrupt code can't wait for a lock inside an atomic");
_Static_assert(sizeof(_Atomic uint32_t) == 4, "KeTickCount is exactly 4 bytes");
_Static_assert(sizeof(_Atomic uint8_t) == 1 && ATOMIC_CHAR_LOCK_FREE == 2, "a mark is written byte by byte");

/* ---- the log (R29) ---- */

/* Where a counter stops. Only a test sets another value: nothing can be called 4294967296 times there. */
#ifndef XK_GROUP2_COUNT_MOST
#define XK_GROUP2_COUNT_MOST UINT32_MAX
#endif

typedef enum Kind {
    TICKS_MISSING,
    DATE_MISSING,
    RESTORE_MISSING,
    SAVE_MISSING,
    NO_MARK,
    STORE_FULL,
    GIVEN_UP,
    LONG_STALL,
    KINDS
} Kind;

static const struct {
    const char *function;
    const char *what;
} kinds[KINDS] = {
    [TICKS_MISSING] = {"KeTickCount", "memory that doesn't exist"},
    [DATE_MISSING] = {"KeQuerySystemTime", "memory that doesn't exist"},
    [RESTORE_MISSING] = {"KeRestoreFloatingPointState", "memory that doesn't exist"},
    [SAVE_MISSING] = {"KeSaveFloatingPointState", "memory that doesn't exist"},
    [NO_MARK] = {"KeRestoreFloatingPointState", "no saved state found"},
    [STORE_FULL] = {"KeSaveFloatingPointState", "refused because all places are taken"},
    [GIVEN_UP] = {"KeSaveFloatingPointState", "overwritten states given up"},
    [LONG_STALL] = {"KeStallExecutionProcessor", "long stall"},
};

static _Atomic uint32_t happened[KINDS];

/* Counts one more of this kind. True for the first one: only that one gets a line of its own. */
static bool first_time(Kind kind)
{
    uint32_t before = atomic_load(&happened[kind]);
    while (before < XK_GROUP2_COUNT_MOST && !atomic_compare_exchange_weak(&happened[kind], &before, before + 1)) {
    }
    return before == 0;
}

void xk_group2_note_counts(void)
{
    for (unsigned kind = 0; kind < KINDS; kind++) {
        uint32_t count = atomic_load(&happened[kind]);
        if (count > 1)
            xk_note("%s: %s, in all %u times%s", kinds[kind].function, kinds[kind].what, (unsigned)count,
                    count == XK_GROUP2_COUNT_MOST ? " or more" : "");
    }
}

/* ---- numbers in the console's memory: little-endian, at any address ---- */

static void put_le(uint8_t *to, uint64_t value, unsigned bytes)
{
    for (unsigned i = 0; i < bytes; i++)
        to[i] = (uint8_t)(value >> (8 * i));
}

static uint64_t get_le(const uint8_t *from, unsigned bytes)
{
    uint64_t value = 0;
    for (unsigned i = 0; i < bytes; i++)
        value |= (uint64_t)from[i] << (8 * i);
    return value;
}

/* The console would stop with an access fault here; we leave a line in the log and do nothing. */
static uint8_t *console_bytes(uint32_t address, uint32_t bytes, Kind missing)
{
    uint8_t *place = xk_mem(address, bytes);
    if (!place && first_time(missing))
        xk_note("%s: the %u bytes it was given don't exist", kinds[missing].function, (unsigned)bytes);
    return place;
}

/* ---- the clock and KeTickCount ---- */

#define STEPS_PER_MS 10000u /* steps of 100 ns */
#define STEPS_PER_US 10u

static _Atomic(_Atomic uint32_t *) tick_cell; /* KeTickCount in the console's memory; NULL before fill */
static _Atomic uint64_t newest_ms;            /* the newest millisecond anyone has seen; only grows */

/* Makes KeTickCount show millisecond `ms` or a later one (R6, R8). */
static void show_ms(uint64_t ms)
{
    _Atomic uint32_t *cell = atomic_load(&tick_cell);
    if (!cell)
        return;

    uint64_t known = atomic_load(&newest_ms);
    while (known < ms && !atomic_compare_exchange_weak(&newest_ms, &known, ms)) {
    }

    /* The cell has to be read before newest_ms: whoever wrote the cell took the number from newest_ms, so
     * what we read there now is at least as new. If the cell changes in between, the exchange fails. */
    uint32_t shown = atomic_load(cell);
    for (;;) {
        uint32_t wanted = (uint32_t)atomic_load(&newest_ms);
        if (shown == wanted || atomic_compare_exchange_weak(cell, &shown, wanted))
            return;
    }
}

/* One reading of the clock, in whole milliseconds, with KeTickCount brought along (R1, R3, R9). */
static uint64_t read_ms(void)
{
    uint64_t ms = xk_clock() / STEPS_PER_MS;
    show_ms(ms);
    return ms;
}

void xk_group2_clock_step(void)
{
    if (atomic_load(&tick_cell))
        (void)read_ms();
}

static void fill_tick_count(uint32_t address)
{
    /* This pointer may be kept (INTERFACE.md); its address is a multiple of 16. */
    void *place = console_bytes(address, 4, TICKS_MISSING);
    if (!place)
        return;
    atomic_store(&tick_cell, (_Atomic uint32_t *)place);
    (void)read_ms();
}

static void query_interrupt_time(XkCall *call)
{
    uint64_t time = read_ms() * STEPS_PER_MS;
    call->ret = (uint32_t)time;
    call->ret_hi = (uint32_t)(time >> 32);
}

static void query_system_time(XkCall *call)
{
    uint8_t *current_time = console_bytes(call->arg[0], 8, DATE_MISSING);
    if (!current_time)
        return;
    uint64_t time = read_ms() * STEPS_PER_MS;
    put_le(current_time, time + (uint64_t)xk_clock_to_date(), 8); /* R11: the sum isn't rounded */
}

/* ---- the stall ---- */

#define LONG_STALL_US 10000u

static void stall_execution_processor(XkCall *call)
{
    uint32_t microseconds = call->arg[0];
    if (microseconds == 0)
        return;

    const uint64_t begin = xk_clock();
    const uint64_t length = (uint64_t)microseconds * STEPS_PER_US;
    if (microseconds > LONG_STALL_US && first_time(LONG_STALL))
        xk_note("KeStallExecutionProcessor: the game stalls for %u microseconds", (unsigned)microseconds);

    uint64_t now;
    do {
        xk_relax();
        now = xk_clock();
        show_ms(now / STEPS_PER_MS); /* R18 */
    } while (now - begin < length);
}

/* ---- the store of floating point states ---- */

#define STATUS_OK 0u
#define STATUS_NO_ROOM 0xC000009Au

#define IMAGE_BYTES 512
#define PLACES 256u /* also the index that ends the free list */

/* The lowest bits of Place.state; above them stands the serial number of the save. */
enum { PHASE_FREE = 0, PHASE_BUSY = 1, PHASE_KEPT = 2 };

typedef struct Place {
    _Alignas(16) uint8_t image[IMAGE_BYTES]; /* belongs to whoever made the place BUSY */
    _Atomic uint64_t state;
    _Atomic uint32_t address; /* where the mark of this state stands in the console's memory */
    _Atomic uint32_t link; /* on the free list: index of the next place + 1; 0 means the place right behind */
} Place;

static Place places[PLACES];

/* First free place in the lower half, a count of changes in the upper. All zero is the full list. */
static _Atomic uint64_t free_head;
static _Atomic uint64_t last_serial;

static uint64_t state_of(uint64_t serial, unsigned phase)
{
    return serial << 2 | phase;
}

static uint64_t next_head(uint64_t old_head, uint32_t first)
{
    return ((old_head >> 32) + 1) << 32 | first;
}

/* A free place, now ours, or PLACES if there is none. */
static uint32_t take_free_place(void)
{
    uint64_t head = atomic_load(&free_head);
    for (;;) {
        uint32_t index = (uint32_t)head;
        if (index == PLACES)
            return PLACES;
        uint32_t link = atomic_load(&places[index].link);
        uint32_t next = link ? link - 1 : index + 1;
        if (atomic_compare_exchange_weak(&free_head, &head, next_head(head, next)))
            return index;
    }
}

static void give_place_back(uint32_t index)
{
    atomic_store(&places[index].state, state_of(0, PHASE_FREE));
    uint64_t head = atomic_load(&free_head);
    do {
        atomic_store(&places[index].link, (uint32_t)head + 1);
    } while (!atomic_compare_exchange_weak(&free_head, &head, next_head(head, index)));
}

/* What stands in the game's 32 bytes. */
#define MARK_BYTES 32
static const uint8_t mark_text[8] = {'X', 'K', 'G', '2', '.', 'F', 'P', 'S'};

typedef struct Mark {
    uint32_t index;
    uint32_t address; /* the console's address the mark was made for */
    uint64_t serial;
} Mark;

static uint64_t mark_check(const Mark *mark)
{
    return ~(((uint64_t)mark->address << 32 | mark->index) ^ mark->serial);
}

static void make_mark(uint8_t to[MARK_BYTES], const Mark *mark)
{
    memcpy(to, mark_text, sizeof mark_text);
    put_le(to + 8, mark->index, 4);
    put_le(to + 12, mark->address, 4);
    put_le(to + 16, mark->serial, 8);
    put_le(to + 24, mark_check(mark), 8);
}

/* The game's 32 bytes, in and out. A search for lost states may look at them while another thread's Save writes
 * them. It doesn't matter which bytes it sees then, but it must not be a data race: hence atomics. */
static void copy_in(uint8_t to[MARK_BYTES], uint8_t *console)
{
    for (unsigned i = 0; i < MARK_BYTES; i++)
        to[i] = atomic_load_explicit((_Atomic uint8_t *)console + i, memory_order_relaxed);
}

static void copy_out(uint8_t *console, const uint8_t from[MARK_BYTES])
{
    for (unsigned i = 0; i < MARK_BYTES; i++)
        atomic_store_explicit((_Atomic uint8_t *)console + i, from[i], memory_order_relaxed);
}

/* Anything may stand there (R28). True only if the bytes have the form of a mark and the index is in range. */
static bool read_mark(uint8_t *console, Mark *mark)
{
    uint8_t bytes[MARK_BYTES];
    copy_in(bytes, console); /* judge one copy: another thread could change the original */
    mark->index = (uint32_t)get_le(bytes + 8, 4);
    mark->address = (uint32_t)get_le(bytes + 12, 4);
    mark->serial = get_le(bytes + 16, 8);
    return memcmp(bytes, mark_text, sizeof mark_text) == 0 && get_le(bytes + 24, 8) == mark_check(mark) &&
           mark->index < PLACES;
}

/* Whether exactly this mark still stands where Save wrote it. */
static bool mark_stands(const Mark *mark)
{
    uint8_t *console = xk_mem(mark->address, MARK_BYTES); /* NULL is an ordinary answer here, no line for it */
    if (!console)
        return false;
    uint8_t bytes[MARK_BYTES], wanted[MARK_BYTES];
    copy_in(bytes, console);
    make_mark(wanted, mark);
    return memcmp(bytes, wanted, MARK_BYTES) == 0;
}

/* Makes the place of a mark ours. False if the state it stands for is gone. */
static bool take_marked_place(const Mark *mark)
{
    uint64_t kept = state_of(mark->serial, PHASE_KEPT);
    return atomic_compare_exchange_strong(&places[mark->index].state, &kept, state_of(mark->serial, PHASE_BUSY));
}

/* R24a: the store is full. Gives up every state whose mark the game has overwritten. One of the places is then
 * ours, the others go back on the free list. PLACES if there was none. Never waits, writes nothing to the console. */
static uint32_t give_up_lost_states(void)
{
    uint32_t ours = PLACES;
    unsigned lost = 0;
    for (uint32_t i = 0; i < PLACES; i++) {
        uint64_t state = atomic_load(&places[i].state);
        if ((state & 3) != PHASE_KEPT)
            continue; /* free, or in the hands of somebody who may not have written the mark yet */
        /* If the place changes hands from here on, its serial number changes too and it isn't taken. */
        const Mark mark = {i, atomic_load(&places[i].address), state >> 2};
        if (mark_stands(&mark) || !take_marked_place(&mark))
            continue;
        lost++;
        if (ours == PLACES)
            ours = i;
        else
            give_place_back(i);
    }
    if (lost && first_time(GIVEN_UP))
        xk_note("KeSaveFloatingPointState: all places taken, %u states given up whose marks are overwritten", lost);
    return ours;
}

/* A place for a new state, ours and BUSY, or PLACES if there is no room. */
static uint32_t find_room(void)
{
    uint32_t index = take_free_place();
    if (index == PLACES)
        index = give_up_lost_states();
    if (index == PLACES)
        index = take_free_place(); /* somebody else may have cleaned up while we looked */
    if (index != PLACES)
        atomic_store(&places[index].state, state_of(0, PHASE_BUSY));
    return index;
}

/* R20: control word 0x037F, MXCSR 0x1F80, everything else 0. */
static const _Alignas(16) uint8_t fresh_image[IMAGE_BYTES] = {[0] = 0x7F, [1] = 0x03, [24] = 0x80, [25] = 0x1F};

static void save_floating_point_state(XkCall *call)
{
    uint8_t *float_save = console_bytes(call->arg[0], MARK_BYTES, SAVE_MISSING);
    if (!float_save)
        return;

    /* A state the game forgot to restore makes room for the new one (R24). A mark that was copied here from
     * elsewhere doesn't count: its original may still be in use. */
    Mark mark;
    if (!read_mark(float_save, &mark) || mark.address != call->arg[0] || !take_marked_place(&mark)) {
        mark.index = find_room();
        if (mark.index == PLACES) {
            if (first_time(STORE_FULL))
                xk_note("KeSaveFloatingPointState: all %u places are taken", (unsigned)PLACES);
            call->ret = STATUS_NO_ROOM;
            return;
        }
    }

    Place *place = &places[mark.index];
    xk_fp_read(place->image);
    mark.address = call->arg[0];
    mark.serial = atomic_fetch_add(&last_serial, 1) + 1;
    uint8_t bytes[MARK_BYTES];
    make_mark(bytes, &mark);
    copy_out(float_save, bytes);
    atomic_store(&place->address, mark.address);
    /* Only now, with the mark in its place, may a search for lost states judge this one (R24a, 5). */
    atomic_store(&place->state, state_of(mark.serial, PHASE_KEPT));
    xk_fp_write(fresh_image);
    call->ret = STATUS_OK;
}

static void restore_floating_point_state(XkCall *call)
{
    uint8_t *float_save = console_bytes(call->arg[0], MARK_BYTES, RESTORE_MISSING);
    if (!float_save)
        return;

    /* The 32 bytes are only read (R25a). Of two that want the same state, one gets the place (R26a). */
    call->ret = STATUS_OK;
    Mark mark;
    if (!read_mark(float_save, &mark) || !take_marked_place(&mark)) {
        if (first_time(NO_MARK))
            xk_note("KeRestoreFloatingPointState: no saved state belongs to these %u bytes", (unsigned)MARK_BYTES);
        return;
    }
    xk_fp_write(places[mark.index].image);
    give_place_back(mark.index);
}

/* ---- what the program sees ---- */

const XkEntry xk_group2[] = {
    {125, 0, "KeQueryInterruptTime", query_interrupt_time},
    {128, 4, "KeQuerySystemTime", query_system_time},
    {139, 4, "KeRestoreFloatingPointState", restore_floating_point_state},
    {142, 4, "KeSaveFloatingPointState", save_floating_point_state},
    {151, 4, "KeStallExecutionProcessor", stall_execution_processor},
};
const unsigned xk_group2_count = sizeof xk_group2 / sizeof xk_group2[0];

const XkData xk_group2_data[] = {
    {156, 4, "KeTickCount", fill_tick_count},
};
const unsigned xk_group2_data_count = sizeof xk_group2_data / sizeof xk_group2_data[0];
