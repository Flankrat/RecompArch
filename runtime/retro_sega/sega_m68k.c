/* RecompArch's 68000 in BlastEm's consoles: the run loop, interrupts, the bus.
 *
 * BlastEm - Copyright 2013-2024 Michael Pavone and contributors.
 * Derived from BlastEm's m68k.cpu (m68k_execute, m68k_interrupt, stop) and m68k_util.c
 * (github.com/libretro/blastem, commit b910633a2564a167939891c1c66b8b8de0c6f22f), GPL-3.0-or-later:
 * when the console is called, when an interrupt is taken, what an access does, the saved state's form.
 * Modified for RecompArch, Dec 22 2026: the processor is runtime/m68k, interpreted or recompiled;
 * time is counted in its own clock (sega_cpu.h); saved states also hold what BlastEm's leave out.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later */
#include <stddef.h>
#include <stdlib.h>
#include <string.h>

#include "sega_m68k_bus.h"
#define M68K_IMPLEMENT
#include "m68k/m68k_ops.h"
#include "m68k/m68k_blocks.h"
#include "m68k_interp.inc"
#undef m68k_reset /* from here on BlastEm's (sega_names.h) */
#define m68k_reset blastem_m68k_reset

#include "m68k.h"
#include "sega_crc.h"

SegaCpuCounts sega_cpu_counts;
SegaMissedFn sega_missed_fn;
void* sega_missed_user;
void sega_cpu_on_missed(SegaMissedFn fn, void* user)
{
    sega_missed_fn = fn;
    sega_missed_user = user;
}

#define CTX(c) ((m68k_context*)((char*)(c)->user - offsetof(m68k_context, bus)))

/* ---- time ---- */

static inline uint32_t now(const m68k_context* x)
{
    return (uint32_t)x->cpu.cycles * x->opts->gen.clock_divider + x->bus.offset;
}
static inline uint32_t earliest(const m68k_context* x)
{
    uint32_t t = x->bus.deadline;
    if (x->sync_cycle < t)
        t = x->sync_cycle;
    return x->int_cycle < t ? x->int_cycle : t;
}
/* The processor's limit, so that it stops at the first instruction that starts at or after `until`.
 * Inside an instruction it may only come nearer: 0 means "leave". */
static uint64_t limit_for(const m68k_context* x, uint32_t until)
{
    const uint32_t t = now(x), div = x->opts->gen.clock_divider;
    return x->cpu.cycles + (until > t ? (until - t + div - 1) / div : 0);
}
/* The console has run while x->cycles said `before`; it may have moved every clock. */
static inline void console_ran(m68k_context* x, uint32_t before, uint32_t next)
{
    if (x->cycles != before || earliest(x) != next)
    {
        uint64_t limit;
        x->bus.offset += x->cycles - before;
        /* If the clocks were set back, bus.deadline lies too far ahead; sync_cycle, which the
         * console has set anew, is then the nearer one. */
        limit = limit_for(x, earliest(x));
        if (limit < x->cpu.limit)
            x->cpu.limit = limit;
    }
}

/* ---- the bus ---- */

/* From 0x400000 to the work RAM lie the console's chips, which may look at the last program word. */
static inline void show_prefetch(m68k_context* x, uint32_t a)
{
    if (a - 0x400000u < 0xA00000u)
    {
        if (x->bus.fetched != ~0u)
        {
            const uint32_t at = x->bus.fetched & 0xFFFFFF;
            x->prefetch = x->read16[at >> 16](at, x, x->read16_data[at >> 16]);
        }
        else
            x->prefetch = x->cpu.irc;
    }
}
#define ACCESS_BEGIN                                                                                         \
    m68k_context* x = CTX(c);                                                                                \
    const uint32_t before = now(x) + 4 * x->opts->gen.clock_divider, page = a >> 16, next = earliest(x);     \
    show_prefetch(x, a);                                                                                     \
    x->cycles = before
#define ACCESS_END console_ran(x, before, next)

uint32_t sega_m68k_rd16(M68k* c, uint32_t a)
{
    uint32_t v;
    ACCESS_BEGIN;
    v = x->read16[page](a, x, x->read16_data[page]);
    ACCESS_END;
    return v;
}
uint32_t sega_m68k_rd8(M68k* c, uint32_t a)
{
    uint32_t v;
    ACCESS_BEGIN;
    v = x->read8[page](a, x, x->read8_data[page]);
    ACCESS_END;
    return v;
}
void sega_m68k_wr16(M68k* c, uint32_t a, uint32_t v)
{
    ACCESS_BEGIN;
    x->write16[page](a, x, (uint16_t)v, x->write16_data[page]);
    ACCESS_END;
}
void sega_m68k_wr8(M68k* c, uint32_t a, uint32_t v)
{
    ACCESS_BEGIN;
    x->write8[page](a, x, (uint8_t)v, x->write8_data[page]);
    ACCESS_END;
}
/* The Genesis breaks TAS: the locked read and write reads, but its write never arrives. */
uint32_t sega_m68k_tas(M68k* c, uint32_t a)
{
    const uint32_t v = sega_m68k_rd8(c, a);
    if (!(CTX(c)->opts->gen.flags & M68K_OPT_BROKEN_READ_MODIFY))
    {
        c->cycles += 6;
        sega_m68k_wr8(c, a, v | 0x80);
        c->cycles -= 6;
    }
    return v;
}
uint32_t sega_m68k_iack(M68k* c, uint32_t level)
{
    m68k_context* x = CTX(c);
    const uint32_t before = now(x) + 4 * x->opts->gen.clock_divider, next = earliest(x);
    x->status = (uint8_t)(m68k_get_sr(c) >> 8);
    x->int_ack = (uint8_t)level;
    x->cycles = before;
    if (x->int_ack_handler)
        ((int_ack_fun)x->int_ack_handler)(x);
    console_ran(x, before, next);
    return x->int_pending_num ? x->int_pending_num : 24 + level;
}
void sega_m68k_reset_line(M68k* c)
{
    m68k_context* x = CTX(c);
    const uint32_t before = now(x), next = earliest(x);
    x->cycles = before;
    if (x->reset_handler)
        ((m68k_reset_handler)x->reset_handler)(x);
    console_ran(x, before, next);
}
/* The mask may have changed, and with it when the next interrupt is due: the loop below asks the
 * console again before the next instruction. */
void sega_m68k_sr_written(M68k* c)
{
    CTX(c)->bus.sr_written = 1;
    c->limit = 0;
}

/* ---- recompiled functions ---- */

static const M68kBlock* blocks;
static uint32_t block_count;

void sega_m68k_use_blocks(const M68kBlock* list, uint32_t count)
{
    blocks = list;
    block_count = count;
}

/* Only from cartridge ROM: nothing can write there unnoticed, and it is read without waiting. */
#define ROM_END 0x400000u
#define COVER_BYTES (ROM_END / 16)

/* An instruction the interpreter is about to carry out: counted, and told of if it is the first of a
 * stretch that isn't compiled. Inside such a stretch in the cartridge only what a jump through a register leads to
 * is new to the next build; it follows everything else by itself. Not so after code in RAM (see below). */
static inline void count_interpreted(m68k_context* x)
{
    const M68k* c = &x->cpu;
    const uint32_t pc = c->pc & 0xFFFFFF, op = c->ird;
    sega_cpu_counts.m68k_interpreted++;
    if (c->stopped || c->halted || (pc < ROM_END && x->covered && x->covered[pc >> 4] >> (pc >> 1 & 7) & 1))
    {
        x->in_missed = 0;
        return;
    }
    if (pc < ROM_END)
    {
        sega_cpu_counts.m68k_missed_rom++;
        if (sega_missed_fn && (!x->in_missed || x->jumped))
            sega_missed_fn(sega_missed_user, 0, pc);
    }
    else
    {
        /* Code in RAM isn't followed by the builder: where it goes in the cartridge, even by a plain JSR or JMP to an
         * address, is new to the next build. So the first cartridge instruction after it is told of. */
        sega_cpu_counts.m68k_missed_ram++;
        x->in_missed = 0;
        return;
    }
    x->in_missed = 1;
    /* JSR and JMP: (An), d16(An), d8(An,Xn), d8(PC,Xn) */
    x->jumped = (op & 0xFF80) == 0x4E80 && ((op & 0x38) == 0x10 || (op & 0x38) == 0x28 || (op & 0x38) == 0x30 || (op & 0x3F) == 0x3B);
}

static int block_fits(m68k_context* x, const M68kBlock* b)
{
    uint32_t crc = SEGA_CRC_START, a;
    if ((b->addr & 1) || b->first + b->size > ROM_END)
        return 0;
    for (a = b->first & ~0x3FFu; a < b->first + b->size; a += 0x400)
        if (!get_native_pointer(a, (void**)x->mem_pointers, &x->opts->gen) ||
            get_native_write_pointer(a, (void**)x->mem_pointers, &x->opts->gen))
            return 0;
    for (a = b->first; a < b->first + b->size; a += 2)
    {
        const uint32_t w = m68k_instruction_fetch(a, x);
        crc = sega_crc_byte(sega_crc_byte(crc, w >> 8), w & 0xFF);
    }
    return sega_crc_end(crc) == b->crc;
}

/* The list is sorted by address. */
static const M68kBlock* find_block(m68k_context* x, uint32_t pc)
{
    uint32_t lo = 0, hi = x->block_state ? block_count : 0;
    if (pc >= ROM_END)
        return NULL;
    while (lo < hi)
    {
        const uint32_t mid = (lo + hi) / 2;
        if (blocks[mid].addr < pc)
            lo = mid + 1;
        else
            hi = mid;
    }
    if (!x->block_state || lo == block_count || blocks[lo].addr != pc)
        return NULL;
    if (!x->block_state[lo])
        x->block_state[lo] = block_fits(x, &blocks[lo]) ? 1 : 2;
    return x->block_state[lo] == 1 ? &blocks[lo] : NULL;
}

void m68k_invalidate_code_range(m68k_context* x, uint32_t start, uint32_t end)
{
    (void)end;
    if (x->block_state && start < ROM_END)
    {
        memset(x->block_state, 0, block_count);
        m68k_code_changed(&x->cpu);
    }
}

/* ---- the run loop ---- */

static void sync(m68k_context* x, uint32_t target)
{
    const uint32_t before = x->cycles = now(x);
    x->status = (uint8_t)(m68k_get_sr(&x->cpu) >> 8);
    x->pc = x->cpu.pc;
    x->prefetch = x->cpu.irc;
    x->bus.sr_written = 0;
    x->sync_cycle = target;
    x->sync_components(x, 0);
    x->bus.offset += x->cycles - before;
}

static void run_until(m68k_context* x, uint32_t until)
{
    M68k* c = &x->cpu;
    c->limit = limit_for(x, until);
    while (c->cycles < c->limit)
    {
        const M68kBlock* b;
        c->code_changed = 0;
        b = !c->t && !c->stopped && !c->halted ? find_block(x, c->pc) : NULL;
        if (b)
        {
            const uint64_t started = c->cycles;
            b->run(c);
            x->bus.fetched = ~0u;
            x->in_missed = 0;
            sega_cpu_counts.m68k_blocks++;
            if (c->cycles != started)
                continue;
        }
        count_interpreted(x);
        m68k_step(c);
    }
}

void m68k_execute(m68k_context* x, uint32_t target)
{
    M68k* c = &x->cpu;
    x->bus.offset += x->cycles - now(x); /* the console may have set the clock since */
    x->bus.deadline = target;
    x->bus.fetched = ~0u;
    sync(x, target);
    while (x->cycles < target)
    {
        if (x->cycles >= x->sync_cycle || x->bus.sr_written)
        {
            sync(x, target);
            if (x->cycles >= target)
                break;
        }
        if (x->cycles >= x->int_cycle && !c->halted)
        {
            /* The processor looks at the interrupt lines before an instruction's end: the one after
             * the interrupt came still runs. */
            if (x->int_pending == INT_PENDING_NONE)
            {
                x->int_pending = x->int_priority;
                x->int_pending_num = x->int_num;
                if (!c->stopped)
                    run_until(x, x->cycles + 1);
            }
            else
            {
                if (x->int_pending == INT_PENDING_SR_CHANGE)
                {
                    x->int_pending = x->int_priority;
                    x->int_pending_num = x->int_num;
                }
                c->limit = ~0ull;
                m68k_take_interrupt(c, x->int_pending);
                x->int_pending = INT_PENDING_NONE;
                x->int_pending_num = 0;
                sync(x, target);
            }
        }
        else if (c->stopped)
        {
            /* STOP looks at the interrupt lines every 4 cycles. */
            const uint32_t step = 4 * x->opts->gen.clock_divider, until = earliest(x);
            c->cycles += 4 * (until > x->cycles ? (until - x->cycles + step - 1) / step : 1);
        }
        else
        {
            const uint32_t until = earliest(x);
            run_until(x, until > x->cycles ? until : x->cycles + 1);
        }
        x->cycles = now(x);
    }
    x->status = (uint8_t)(m68k_get_sr(c) >> 8);
    x->pc = c->pc;
    x->prefetch = c->irc;
}

/* ---- the rest of the interface ---- */

static sync_fun* new_sync;
static int_ack_fun new_int_ack;

/* BlastEm's backend.c defines these adapters but its backend.h doesn't declare them: each calls the
 * handler it gets as data with the handler's own parameters. */
uint16_t interp_read_fixed_16(uint32_t address, void* context, void* data);
uint8_t interp_read_fixed_8(uint32_t address, void* context, void* data);
void interp_write_ignored_16(uint32_t address, void* context, uint16_t value, void* data);
void interp_write_ignored_8(uint32_t address, void* context, uint8_t value, void* data);
uint16_t interp_read_func_16(uint32_t address, void* context, void* data);
uint8_t interp_read_func_8(uint32_t address, void* context, void* data);
void interp_write_func_16(uint32_t address, void* context, uint16_t value, void* data);
void interp_write_func_8(uint32_t address, void* context, uint8_t value, void* data);

/* For a page handled by one of the console's own functions (the I/O ports, the picture chip...),
 * get_interp_* hands back that function itself, cast to the interp_* type, which has one parameter
 * more (backend.c: "not safe for all calling conventions due to the extra param"); its data is then
 * NULL. Calling a function through a pointer of another type is undefined in C (clang's
 * -fsanitize=function reported it at sega_m68k_rd16 for genesis.c's unused_read). So such a page gets
 * BlastEm's own adapter instead, with the function as its data, as BlastEm's WebAssembly build does.
 * The other answers with NULL data (a fixed value of 0, writes that are ignored) are adapters already. */
static void own_handler_wrapped(m68k_context* x, uint32_t page)
{
    if (!x->read16_data[page] && x->read16[page] != interp_read_fixed_16)
        x->read16_data[page] = (void*)x->read16[page], x->read16[page] = interp_read_func_16;
    if (!x->read8_data[page] && x->read8[page] != interp_read_fixed_8)
        x->read8_data[page] = (void*)x->read8[page], x->read8[page] = interp_read_func_8;
    if (!x->write16_data[page] && x->write16[page] != interp_write_ignored_16)
        x->write16_data[page] = (void*)x->write16[page], x->write16[page] = interp_write_func_16;
    if (!x->write8_data[page] && x->write8[page] != interp_write_ignored_8)
        x->write8_data[page] = (void*)x->write8[page], x->write8[page] = interp_write_func_8;
}

void init_m68k_opts(m68k_options* opts, memmap_chunk* memmap, uint32_t num_chunks, uint32_t clock_divider,
                    sync_fun* sync_components, int_ack_fun int_ack)
{
    memset(opts, 0, sizeof(*opts));
    opts->gen.memmap = memmap;
    opts->gen.memmap_chunks = num_chunks;
    opts->gen.address_mask = 0xFFFFFF;
    opts->gen.byte_swap = 1;
    opts->gen.max_address = 0x1000000;
    opts->gen.bus_cycles = 4;
    opts->gen.clock_divider = clock_divider;
    opts->gen.mem_ptr_off = offsetof(m68k_context, mem_pointers);
    new_sync = sync_components;
    new_int_ack = int_ack;
}

m68k_context* init_68k_context(m68k_options* opts, m68k_reset_handler* reset_handler)
{
    /* the console frees it in one go */
    m68k_context* x = calloc(1, sizeof(m68k_context) + (block_count ? COVER_BYTES + block_count : 0));
    uint32_t i;
    x->cpu.user = &x->bus;
    x->cpu.s = 1;
    x->cpu.ipl_mask = 7;
    x->opts = opts;
    x->reset_handler = (void*)reset_handler;
    x->int_cycle = 0xFFFFFFFFu;
    x->int_pending = INT_PENDING_NONE;
    x->sync_components = new_sync;
    x->int_ack_handler = (void*)new_int_ack;
    x->bus.fetched = ~0u;
    for (i = 0; i < 256; i++)
    {
        x->read16[i] = get_interp_read_16(x, &opts->gen, i << 16, (i + 1) << 16, x->read16_data + i);
        x->read8[i] = get_interp_read_8(x, &opts->gen, i << 16, (i + 1) << 16, x->read8_data + i);
        x->write16[i] = get_interp_write_16(x, &opts->gen, i << 16, (i + 1) << 16, x->write16_data + i);
        x->write8[i] = get_interp_write_8(x, &opts->gen, i << 16, (i + 1) << 16, x->write8_data + i);
        own_handler_wrapped(x, i);
    }
    if (block_count)
    {
        x->covered = (uint8_t*)(x + 1);
        x->block_state = x->covered + COVER_BYTES;
        for (i = 0; i < block_count; i++)
        {
            /* (its last word is only read ahead; two functions with one start both mark theirs, so the longer counts) */
            uint32_t a = blocks[i].first;
            for (; a + 2 < blocks[i].first + blocks[i].size && a < ROM_END; a += 2)
                x->covered[a >> 4] |= (uint8_t)(1 << (a >> 1 & 7));
        }
    }
    return x;
}

uint16_t m68k_instruction_fetch(uint32_t address, void* vcontext)
{
    m68k_context* x = vcontext;
    return read_word(address, (void**)x->mem_pointers, &x->opts->gen, x);
}

/* The console calls these between instructions. */
static void begin(m68k_context* x)
{
    x->bus.offset += x->cycles - now(x);
    x->bus.deadline = 0xFFFFFFFFu;
    x->bus.fetched = ~0u;
    x->cpu.limit = ~0ull;
}
static void end(m68k_context* x)
{
    x->cycles = now(x);
    x->status = (uint8_t)(m68k_get_sr(&x->cpu) >> 8);
    x->pc = x->cpu.pc;
    x->prefetch = x->cpu.irc;
}
void m68k_reset(m68k_context* x)
{
    begin(x);
    recomp_m68k_reset(&x->cpu);
    end(x);
}
void start_68k_context(m68k_context* x, uint32_t pc)
{
    begin(x);
    m68k_jump(&x->cpu, pc);
    end(x);
}

void m68k_print_regs(m68k_context* x)
{
    const M68k* c = &x->cpu;
    int i;
    printf("XNZVC\n%d%d%d%d%d\n", c->x, c->n, c->z, c->v, c->c);
    for (i = 0; i < 8; i++)
        printf("d%d: %X\n", i, c->d[i]);
    for (i = 0; i < 8; i++)
        printf("a%d: %X\n", i, c->a[i]);
}

/* BlastEm's layout, so that its states load here and ours there; behind it what it leaves out
 * (BlastEm doesn't look at the rest of a section). */
void m68k_serialize(m68k_context* x, uint32_t pc, serialize_buffer* buf)
{
    const M68k* c = &x->cpu;
    int i;
    (void)pc;
    for (i = 0; i < 8; i++)
        save_int32(buf, c->d[i]);
    for (i = 0; i < 8; i++)
        save_int32(buf, c->a[i]);
    save_int32(buf, c->other_sp);
    save_int32(buf, c->stopped ? c->pc + 2 : c->pc);
    save_int16(buf, m68k_get_sr(c));
    save_int32(buf, x->cycles);
    save_int32(buf, x->int_cycle);
    save_int8(buf, x->int_priority);
    save_int8(buf, x->int_pending);
    save_int8(buf, x->trace_pending);
    save_int16(buf, c->ird);
    save_int8(buf, c->stopped);
    save_int8(buf, x->int_num);
    save_int8(buf, x->int_pending_num);
    save_int16(buf, c->irc);
    save_int8(buf, c->halted);
}

void m68k_deserialize(deserialize_buffer* buf, void* vcontext)
{
    m68k_context* x = vcontext;
    M68k* c = &x->cpu;
    uint32_t sr;
    int i;
    for (i = 0; i < 8; i++)
        c->d[i] = load_int32(buf);
    for (i = 0; i < 8; i++)
        c->a[i] = load_int32(buf);
    c->other_sp = load_int32(buf);
    c->pc = load_int32(buf);
    sr = load_int16(buf);
    m68k_set_ccr(c, sr); /* not m68k_set_sr: the stack pointers are in their places already */
    c->ipl_mask = (sr >> 8) & 7;
    c->s = (sr >> 13) & 1;
    c->t = (sr >> 15) & 1;
    x->cycles = load_int32(buf);
    x->int_cycle = load_int32(buf);
    x->int_priority = load_int8(buf);
    x->int_pending = load_int8(buf);
    x->trace_pending = load_int8(buf);
    c->ird = m68k_instruction_fetch(c->pc, x);
    c->stopped = c->halted = c->irq = c->irq_nmi = 0;
    x->int_num = x->int_pending_num = 0;
    if (buf->cur_pos < buf->size)
    {
        c->ird = load_int16(buf);
        c->stopped = load_int8(buf);
        x->int_num = load_int8(buf);
        x->int_pending_num = load_int8(buf);
    }
    if (c->stopped)
        c->pc -= 2;
    if (buf->cur_pos < buf->size)
    {
        c->irc = load_int16(buf);
        c->halted = load_int8(buf);
    }
    else
        c->irc = m68k_instruction_fetch(c->pc + 2, x);
    begin(x);
    end(x);
    m68k_invalidate_code_range(x, 0, 0x1000000);
}

/* BlastEm's debugger isn't part of a recompiled game. */
void insert_breakpoint(m68k_context* x, uint32_t address, debug_handler handler)
{
    (void)x, (void)address, (void)handler;
}
void remove_breakpoint(m68k_context* x, uint32_t address) { (void)x, (void)address; }
