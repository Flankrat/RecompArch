/* RecompArch's Z80 in BlastEm's consoles: the run loop, interrupts, the bus.
 *
 * BlastEm - Copyright 2013-2024 Michael Pavone and contributors.
 * Derived from BlastEm's z80.cpu (z80_execute, z80_interrupt) and z80_util.c
 * (github.com/libretro/blastem, commit b910633a2564a167939891c1c66b8b8de0c6f22f), GPL-3.0-or-later:
 * reset and bus requests, when an interrupt is asked for, what an access does, the saved state's form.
 * Modified for RecompArch, Dec 22 2026: the processor is runtime/z80, interpreted or recompiled; time
 * is counted in its own clock (sega_cpu.h); saved states also hold what BlastEm's leave out.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later */
#include <stddef.h>
#include <stdlib.h>
#include <string.h>

#include "sega_z80_bus.h"
#define Z80_IMPLEMENT
#include "z80/z80_ops.h"
#include "z80/z80_blocks.h"
#include "z80_interp.inc"
#undef z80_run /* from here on BlastEm's (sega_names.h) */
#define z80_run blastem_z80_run
#undef z80_reset
#undef z80_execute

#include "sega_crc.h"
#include "z80.h"

#define CTX(c) ((z80_context*)((char*)(c)->user - offsetof(z80_context, bus)))
#define NEVER 0xFFFFFFFFu
#define NOTHING_AHEAD 0x10000u

static inline uint32_t now(const z80_context* x)
{
    return (uint32_t)x->cpu.cycles * x->opts->gen.clock_divider + x->bus.offset;
}

/* ---- the bus ---- */

/* The console has run while x->cycles said `before`. If it changed a clock or an interrupt, the
 * processor leaves after this instruction and the loop below works everything out anew. */
typedef struct Asked
{
    uint32_t before, int_cycle, int_end, nmi, sync;
} Asked;

static inline Asked ask(z80_context* x, uint32_t cycles)
{
    Asked k = {now(x) + cycles * x->opts->gen.clock_divider, x->int_cycle, x->int_end_cycle, x->nmi_cycle,
               x->sync_cycle};
    x->cycles = k.before;
    return k;
}
static inline void answered(z80_context* x, const Asked* k)
{
    x->bus.offset += x->cycles - k->before;
    if (x->cycles != k->before || x->int_cycle != k->int_cycle || x->int_end_cycle != k->int_end ||
        x->nmi_cycle != k->nmi || x->sync_cycle != k->sync)
        x->cpu.limit = 0;
}

static uint32_t slow_read(z80_context* x, uint32_t a, uint32_t cycles)
{
    const Asked k = ask(x, cycles);
    const uint32_t v = read_byte(a, (void**)x->mem_pointers, &x->opts->gen, x);
    answered(x, &k);
    return v;
}
uint32_t sega_z80_rd(Z80* c, uint32_t a)
{
    z80_context* x = CTX(c);
    const uint8_t* fast = x->fastread[a >> 10];
    if (fast)
        return fast[a & 0x3FF];
    if (x->ahead == a)
    {
        x->ahead = NOTHING_AHEAD;
        return x->ahead_value;
    }
    return slow_read(x, a, 3);
}
/* The byte behind a DD or FD, at the moment its fetch begins. Where looking costs time or changes
 * something (a banked window, a chip), it is read now, and the fetch then gets what was read. */
uint32_t sega_z80_peek(Z80* c, uint32_t a)
{
    z80_context* x = CTX(c);
    const uint8_t* fast = x->fastread[a >> 10];
    if (fast)
        return fast[a & 0x3FF];
    x->ahead_value = (uint8_t)slow_read(x, a, 3);
    x->ahead = a;
    return x->ahead_value;
}
void sega_z80_wr(Z80* c, uint32_t a, uint32_t v)
{
    z80_context* x = CTX(c);
    uint8_t* fast = x->fastwrite[a >> 10];
    if (fast)
    {
        /* The same memory may show at several addresses; the functions are at the one they were made for. */
        if (x->code_bytes && fast[a & 0x3FF] != v)
        {
            uint32_t page;
            for (page = 0; page < 64; page++)
                if (x->fastread[page] == fast && x->code_bytes[page << 10 | (a & 0x3FF)])
                    c->code_changed = 1;
        }
        fast[a & 0x3FF] = (uint8_t)v;
    }
    else
    {
        const Asked k = ask(x, 3);
        write_byte(a, (uint8_t)v, (void**)x->mem_pointers, &x->opts->gen, x);
        answered(x, &k);
    }
}

/* Ports have a memory map of their own; BlastEm's functions take it from the same place. */
static cpu_options port_options(const z80_context* x)
{
    cpu_options o = x->opts->gen;
    o.address_mask = x->io_mask;
    o.memmap = x->io_map;
    o.memmap_chunks = x->io_chunks;
    return o;
}
uint32_t sega_z80_in(Z80* c, uint32_t port)
{
    z80_context* x = CTX(c);
    cpu_options o = port_options(x);
    const Asked k = ask(x, 4);
    const uint32_t v = read_byte(port, (void**)x->mem_pointers, &o, x);
    answered(x, &k);
    return v;
}
void sega_z80_out(Z80* c, uint32_t port, uint32_t v)
{
    z80_context* x = CTX(c);
    cpu_options o = port_options(x);
    const Asked k = ask(x, 4);
    write_byte(port, (uint8_t)v, (void**)x->mem_pointers, &o, x);
    answered(x, &k);
}
uint32_t sega_z80_vector(Z80* c) { return CTX(c)->int_value; }

/* ---- recompiled functions ---- */

static const Z80Block* blocks;
static uint32_t block_count;

void sega_z80_use_blocks(const Z80Block* list, uint32_t count)
{
    blocks = list;
    block_count = count;
}

static void forget_blocks(z80_context* x)
{
    if (x->block_state)
    {
        memset(x->block_state, 0, block_count);
        memset(x->code_bytes, 0, 0x10000);
        x->cpu.code_changed = 1;
    }
}
/* While the Z80 is stopped the 68000 may have written into its memory, without a word. */
static void look_for_changes(z80_context* x)
{
    uint32_t page;
    if (!x->block_state)
        return;
    for (page = 0; page < 64; page++)
        if (x->fastread[page] && memcmp(x->seen + (page << 10), x->fastread[page], 0x400))
        {
            memcpy(x->seen + (page << 10), x->fastread[page], 0x400);
            forget_blocks(x);
        }
}

static int block_fits(z80_context* x, const Z80Block* b)
{
    uint32_t crc = SEGA_CRC_START, a;
    for (a = b->first; a < b->first + b->size; a++)
    {
        const uint8_t* page = a < 0x10000 ? x->fastread[a >> 10] : NULL;
        if (!page)
            return 0;
        crc = sega_crc_byte(crc, page[a & 0x3FF]);
    }
    if (sega_crc_end(crc) != b->crc)
        return 0;
    memset(x->code_bytes + b->first, 1, b->size);
    return 1;
}
/* The list is sorted by address. A block without a function: the interpreter is meant to run what is there. */
static const Z80Block* find_block(z80_context* x, uint32_t pc)
{
    const Z80Block* left_out = NULL;
    uint32_t lo = 0, hi = block_count;
    if (!x->block_state)
        return NULL;
    while (lo < hi)
    {
        const uint32_t mid = (lo + hi) / 2;
        if (blocks[mid].addr < pc)
            lo = mid + 1;
        else
            hi = mid;
    }
    /* Several sound programs may have been made for one place; at most one fits what is there now. */
    for (; lo < block_count && blocks[lo].addr == pc; lo++)
    {
        if (!blocks[lo].run)
        {
            left_out = &blocks[lo];
            continue;
        }
        if (!x->block_state[lo])
            x->block_state[lo] = block_fits(x, &blocks[lo]) ? 1 : 2;
        if (x->block_state[lo] == 1)
            return &blocks[lo];
    }
    return left_out;
}

/* Whether a function is made for what is at pc, though it can't be entered there: when its time is up it stops at any
 * instruction, and the interpreter goes on to the next place with a way in. code_bytes says so too, but not after a
 * change to the memory, until the function has been checked again. Slow, so asked only before telling of a place. */
static int inside_a_block(z80_context* x, uint32_t pc)
{
    uint32_t i;
    for (i = 0; x->block_state && i < block_count; i++)
    {
        if (pc - blocks[i].first >= blocks[i].size)
            continue;
        if (!x->block_state[i])
            x->block_state[i] = block_fits(x, &blocks[i]) ? 1 : 2;
        if (x->block_state[i] == 1)
            return 1;
    }
    return 0;
}

/* As the 68000's count_interpreted: only the first place of a stretch that isn't compiled is told of, and the builder
 * follows the rest from there. What a JP (HL), (IX) or (IY) inside such a stretch leads to is told of one build later,
 * once the stretch is compiled; so a sound program can take three builds until all of it is.
 * left_out: the library knows that this instruction is the interpreter's (or an interrupt is taken instead). */
static inline void count_interpreted(z80_context* x, int left_out)
{
    const uint32_t pc = x->cpu.pc;
    sega_cpu_counts.z80_interpreted++;
    if (left_out || x->cpu.halted || (x->code_bytes && x->code_bytes[pc]) || (!x->in_missed && inside_a_block(x, pc)))
    {
        x->in_missed = 0;
        return;
    }
    sega_cpu_counts.z80_missed++;
    if (sega_missed_fn && !x->in_missed)
        sega_missed_fn(sega_missed_user, 1, pc);
    x->in_missed = 1;
}

/* ---- the run loop ---- */

/* The console calls this too, when it has moved an interrupt. */
void z80_sync_cycle(z80_context* x, uint32_t target)
{
    /* Over: the console works out the next one when it sees this. Not before interrupts are allowed:
     * until then the program may still set the picture's height, on which that moment depends. */
    if (x->cpu.iff1 && x->int_cycle < target && x->cycles > x->int_end_cycle)
        x->int_cycle = NEVER;
    if (x->int_cycle < target && x->int_cycle > x->cycles)
        target = x->int_cycle;
    if (x->nmi_cycle < target)
        target = x->nmi_cycle;
    x->sync_cycle = target;
}

static void execute(z80_context* x, uint32_t target)
{
    Z80* c = &x->cpu;
    x->bus.offset += x->cycles - now(x); /* the console may have set the clock since */
    while (x->cycles < target)
    {
        const uint32_t t = x->cycles, div = x->opts->gen.clock_divider;
        uint32_t until;
        z80_sync_cycle(x, target);
        until = x->sync_cycle;
        if (t >= x->nmi_cycle)
        {
            x->nmi_cycle = NEVER;
            c->nmi_pending = 1;
        }
        c->int_line = t >= x->int_cycle && t <= x->int_end_cycle;
        if (c->int_line && x->int_end_cycle < until)
            until = x->int_end_cycle + 1;
        c->limit = c->cycles + (until > t ? (until - t + div - 1) / div : 1);
        while (c->cycles < c->limit)
        {
            const Z80Block* b;
            if (c->code_changed)
            {
                c->code_changed = 0;
                forget_blocks(x);
                c->code_changed = 0;
            }
            b = !c->halted && !z80_irq_ready(c) && x->ahead == NOTHING_AHEAD ? find_block(x, c->pc) : NULL;
            if (b && b->run)
            {
                const uint64_t started = c->cycles;
                /* What the interpreter does before each instruction. Recompiled code sets these where it matters. */
                b->run(c);
                x->in_missed = 0;
                sega_cpu_counts.z80_blocks++;
                if (c->cycles != started)
                    continue;
            }
            /* With an interrupt due the step only takes it: the instruction at pc isn't run now, and find_block wasn't
             * asked whether the library leaves it out. Not missed then; the answer's first instruction is told of. */
            count_interpreted(x, (b && !b->run) || z80_irq_ready(c));
            z80_step(c);
        }
        x->cycles = now(x);
    }
    x->pc = c->pc;
}

void z80_run(z80_context* x, uint32_t target)
{
    if (x->reset || x->busack)
        x->cycles = target;
    else if (target > x->cycles)
    {
        /* A bus request is granted at the end of a machine cycle; running for one is close to it. */
        if (x->busreq)
            target = x->cycles + 4 * x->opts->gen.clock_divider;
        execute(x, target);
        if (x->busreq)
            x->busack = 1;
    }
}

void z80_assert_reset(z80_context* x, uint32_t cycle)
{
    z80_run(x, cycle);
    x->reset = 1;
}
void z80_clear_reset(z80_context* x, uint32_t cycle)
{
    Z80* c = &x->cpu;
    z80_run(x, cycle);
    if (x->reset)
    {
        c->im = c->iff1 = c->iff2 = c->i = c->r = 0;
        c->halted = c->after_ei = c->after_ld_a_ir = c->q = c->nmi_pending = 0;
        c->pc = x->pc = 0;
        x->ahead = NOTHING_AHEAD;
        x->reset = 0;
        /* A program starts, often a new one: many games run a few instructions that only clear the chip and then wait
         * in a loop until the sound program is loaded. Not compiled either, it has to be told of all the same. */
        x->in_missed = 0;
        if (x->busreq)
            x->busack = 1;
        look_for_changes(x);
    }
}
#define LONGEST_MACHINE_CYCLE 6
void z80_assert_busreq(z80_context* x, uint32_t cycle)
{
    z80_run(x, cycle);
    x->busreq = 1;
    /* It is a long way ahead already: that was a wait inside a machine cycle, and it is granted. */
    if (x->cycles - cycle > LONGEST_MACHINE_CYCLE * x->opts->gen.clock_divider)
        x->busack = 1;
}
void z80_clear_busreq(z80_context* x, uint32_t cycle)
{
    z80_run(x, cycle);
    x->busreq = x->busack = 0;
    x->cycles += x->opts->gen.clock_divider; /* it needs at least a cycle to go on */
    look_for_changes(x);
}
void z80_assert_nmi(z80_context* x, uint32_t cycle) { x->nmi_cycle = cycle; }
uint8_t z80_get_busack(z80_context* x, uint32_t cycle)
{
    z80_run(x, cycle);
    return x->busack;
}

/* ---- the rest of the interface ---- */

static memmap_chunk const* new_io_chunks;
static uint32_t new_io_count, new_io_mask;

void init_z80_opts(z80_options* options, memmap_chunk const* chunks, uint32_t num_chunks,
                   memmap_chunk const* io_chunks, uint32_t num_io_chunks, uint32_t clock_divider,
                   uint32_t io_address_mask)
{
    memset(options, 0, sizeof(*options));
    options->gen.memmap = chunks;
    options->gen.memmap_chunks = num_chunks;
    options->gen.address_mask = 0xFFFF;
    options->gen.max_address = 0xFFFF;
    options->gen.clock_divider = clock_divider;
    new_io_chunks = io_chunks;
    new_io_count = num_io_chunks;
    new_io_mask = io_address_mask;
}
void z80_options_free(z80_options* opts) { free(opts); }

z80_context* init_z80_context(z80_options* options)
{
    /* The console frees it in one go. */
    z80_context* x = calloc(1, sizeof(z80_context) + (block_count ? block_count + 0x20000u : 0));
    x->cpu.user = &x->bus;
    x->opts = options;
    x->io_map = (memmap_chunk*)new_io_chunks;
    x->io_chunks = new_io_count;
    x->io_mask = new_io_mask;
    x->int_cycle = x->int_end_cycle = x->nmi_cycle = NEVER;
    x->ahead = NOTHING_AHEAD;
    if (block_count)
    {
        x->code_bytes = (uint8_t*)(x + 1);
        x->seen = x->code_bytes + 0x10000;
        x->block_state = x->seen + 0x10000;
    }
    z80_invalidate_code_range(x, 0, 0xFFFF);
    return x;
}

/* 1 KB of memory that is simply there, or NULL. */
static uint8_t* plain_page(uint8_t* first, uint8_t* last) { return first && last == first + 1023 ? first : NULL; }

void z80_invalidate_code_range(z80_context* x, uint32_t start, uint32_t end)
{
    cpu_options* o = &x->opts->gen;
    void** m = (void**)x->mem_pointers;
    for (start &= ~0x3FFu; start < end; start += 1024)
    {
        x->fastread[start >> 10] =
            plain_page(get_native_pointer(start, m, o), get_native_pointer(start + 1023, m, o));
        x->fastwrite[start >> 10] =
            plain_page(get_native_write_pointer(start, m, o), get_native_write_pointer(start + 1023, m, o));
    }
    forget_blocks(x);
}

static uint32_t earlier(uint32_t cycle, uint32_t deduction)
{
    return cycle == NEVER ? NEVER : cycle > deduction ? cycle - deduction : 0;
}
void z80_adjust_cycles(z80_context* x, uint32_t deduction)
{
    x->cycles -= deduction;
    x->int_cycle = earlier(x->int_cycle, deduction);
    x->int_end_cycle = earlier(x->int_end_cycle, deduction);
    x->nmi_cycle = earlier(x->nmi_cycle, deduction);
}
/* `cycles` is what counts between runs; execute() works the offset out again from it. */
void z80_clock_divider_updated(z80_options* options) { (void)options; }

/* BlastEm's layout, so that its states load here and ours there; behind it what it leaves out. */
void z80_serialize(z80_context* x, serialize_buffer* buf)
{
    const Z80* c = &x->cpu;
    const uint8_t first[14] = {c->c, c->b, c->e, c->d, c->l, c->h, c->ixl, c->ixh, c->iyl, c->iyh, c->i, c->r, c->a, c->f};
    const uint16_t second[3] = {c->bc2, c->de2, c->hl2};
    const uint8_t is_nmi = x->nmi_cycle != NEVER && (x->nmi_cycle < x->int_cycle || !c->iff1);
    int i;
    for (i = 0; i < 14; i++)
        save_int8(buf, first[i]);
    for (i = 0; i < 3; i++)
    {
        save_int8(buf, (uint8_t)second[i]);
        save_int8(buf, second[i] >> 8);
    }
    for (i = 0; i < 6; i++)
        save_int8(buf, 0); /* a second IX, IY, I and R: the chip has none */
    save_int8(buf, c->af2 >> 8);
    save_int8(buf, (uint8_t)c->af2);
    save_int16(buf, (uint16_t)(c->halted ? c->pc - 1 : c->pc)); /* BlastEm repeats the HALT */
    save_int16(buf, c->sp);
    save_int8(buf, c->im);
    save_int8(buf, c->iff1);
    save_int8(buf, c->iff2);
    save_int8(buf, is_nmi);
    save_int8(buf, x->busack);
    save_int32(buf, x->cycles);
    save_int32(buf, is_nmi ? x->nmi_cycle : x->int_cycle);
    save_int32(buf, 0);
    save_int32(buf, x->int_cycle);
    save_int32(buf, x->int_end_cycle);
    save_int32(buf, x->nmi_cycle);

    save_int8(buf, c->halted);
    save_int16(buf, c->wz);
    save_int8(buf, c->q);
    save_int8(buf, c->after_ei);
    save_int8(buf, c->after_ld_a_ir);
    save_int8(buf, c->nmi_pending);
    save_int8(buf, x->ahead != NOTHING_AHEAD);
    save_int8(buf, x->ahead_value);
}

void z80_deserialize(deserialize_buffer* buf, void* vcontext)
{
    z80_context* x = vcontext;
    Z80* c = &x->cpu;
    uint8_t* const first[14] = {&c->c,   &c->b,   &c->e, &c->d, &c->l, &c->h, &c->ixl, &c->ixh,
                                &c->iyl, &c->iyh, &c->i, &c->r, &c->a, &c->f};
    uint16_t* const second[3] = {&c->bc2, &c->de2, &c->hl2};
    int i;
    for (i = 0; i < 14; i++)
        *first[i] = load_int8(buf);
    for (i = 0; i < 3; i++)
    {
        *second[i] = load_int8(buf);
        *second[i] |= (uint16_t)(load_int8(buf) << 8);
    }
    for (i = 0; i < 6; i++)
        load_int8(buf);
    c->af2 = (uint16_t)(load_int8(buf) << 8);
    c->af2 |= load_int8(buf);
    c->pc = load_int16(buf);
    c->sp = load_int16(buf);
    c->im = load_int8(buf);
    c->iff1 = load_int8(buf);
    c->iff2 = load_int8(buf);
    load_int8(buf);
    x->busack = load_int8(buf);
    x->cycles = load_int32(buf);
    load_int32(buf);
    load_int32(buf);
    x->int_cycle = load_int32(buf);
    x->int_end_cycle = load_int32(buf);
    x->nmi_cycle = load_int32(buf);
    c->halted = c->q = c->after_ei = c->after_ld_a_ir = c->nmi_pending = 0;
    c->wz = 0;
    x->ahead = NOTHING_AHEAD;
    if (buf->cur_pos < buf->size)
    {
        c->halted = load_int8(buf);
        if (c->halted)
            c->pc++;
        c->wz = load_int16(buf);
        c->q = load_int8(buf);
        c->after_ei = load_int8(buf);
        c->after_ld_a_ir = load_int8(buf);
        c->nmi_pending = load_int8(buf);
        if (load_int8(buf))
            x->ahead = c->pc;
        x->ahead_value = load_int8(buf);
    }
    x->pc = c->pc;
    forget_blocks(x);
}

/* BlastEm's debugger isn't part of a recompiled game. */
void zinsert_breakpoint(z80_context* x, uint16_t address, uint8_t* bp_handler)
{
    (void)x, (void)address, (void)bp_handler;
}
void zremove_breakpoint(z80_context* x, uint16_t address) { (void)x, (void)address; }
