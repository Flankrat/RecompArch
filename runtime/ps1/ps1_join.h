/* SPDX-License-Identifier: GPL-3.0-or-later */
/* ps1_join.h: compiled code in the core's processor loop. Included at the end of the core's cpu.c (our
 * patch), because it works on that file's own variables. The core already lets another engine take turns
 * with its interpreter: CPU_RunReal(..., &ready) runs until nothing is half done and hands back. Here
 * that engine is the game's compiled code; whatever wasn't compiled stays the interpreter's.
 *
 * The waits (loads, the geometry coprocessor, the instruction cache) follow the core's processor,
 * cpu.c and cpu_run.h of Beetle PSX, which come from Mednafen: Copyright (C) 2011-2016 Mednafen Team, GPL-2.0-or-later. */
#include "ps1_bus.h"
#include "mips_code.h"
#include "r3000a_cop0.h"
#include "ps1_join_api.h"

static MipsState ps1_state;
static Ps1System ps1_system;

/* After anything the program did to the hardware: an event may be nearer now, or an interrupt due. Then the code leaves at the next
 * block, whatever its clock says: `cycles` would not do, because what overlaps the load is taken off again afterwards. */
static void ps1_look_again(MipsState* s)
{
    if (next_event_ts < s->limit) s->limit = next_event_ts;
    if (IPCache) s->limit = INT64_MIN;
}

static uint32_t ps1_load(MipsState* s, uint32_t a, unsigned size, int left)
{
    int32_t now = (int32_t)(s->cycles - left), before = now;
    uint32_t v;
    ReadFudge = 0; /* (the code counts that itself: MIPS_LOAD_ALONE) */
    v = size == 1 ? ReadMemory_u8(&now, a) : size == 2 ? ReadMemory_u16(&now, a) : ReadMemory_u32(&now, a, false, false);
    ReadAbsorb[ReadAbsorbWhich] = 0;
    ReadAbsorbWhich = 0;
    s->load_wait = LDAbsorb;
    s->cycles += now - before;
    ps1_look_again(s);
    return v;
}
/* A store can start a DMA that holds the processor until it is done (clearing a drawing list is one). The program's next
 * instruction already sees what it wrote, so the time passes here, in the middle of the block, from event to event. A picture
 * may end meanwhile: the core then says "stop", which a block can't do before its end. So the DMA goes on into the pause between
 * two pictures, but not up to the next one's first line (some 20 lines of 2150 cycles). */
static void ps1_held(MipsState* s, int left)
{
    enum { STEP = 16, PAUSE = 40000 };
    const int32_t before = (int32_t)(s->cycles - left);
    int32_t now = before, over = 0;
    for (;;)
    {
        const bool on = PSX_EventHandler(now);
        if (!Halted || over >= PAUSE) break;
        if (on) now = next_event_ts;
        else { now += STEP; over += STEP; }
    }
    s->cycles += now - before;
    s->load_wait = 0; /* (whatever was under way is there by now) */
}
static void ps1_store(MipsState* s, uint32_t a, uint32_t v, unsigned size, int left)
{
    int32_t now = (int32_t)(s->cycles - left);
    if (size == 1) WriteMemory_u8(&now, a, v);
    else if (size == 2) WriteMemory_u16(&now, a, v);
    else WriteMemory_u32(&now, a, v, false);
    if (Halted) ps1_held(s, left);
    ps1_look_again(s);
}
/* (memory is seen at several addresses; programs run at 80000000 and up) */
static void ps1_code_written(MipsState* s, uint32_t a) { mips_code_line_written(s, 0x80000000u | (a & s->ram_mask)); }

/* the geometry coprocessor goes on by itself; whoever touches it before it is done waits */
static void ps1_gte_wait(MipsState* s, int left)
{
    const int64_t now = s->cycles - left;
    if (now < gte_ts_done) s->cycles += gte_ts_done - now;
}
static uint32_t ps1_gte_read(MipsState* s, unsigned reg, int left)
{
    const int64_t before = s->cycles;
    ps1_gte_wait(s, left);
    s->load_wait = (int32_t)(s->cycles - before);
    return reg < 32 ? GTE_ReadDR(reg) : GTE_ReadCR(reg - 32);
}
static void ps1_gte_write(MipsState* s, unsigned reg, uint32_t v, int left)
{
    ps1_gte_wait(s, left);
    if (reg < 32) GTE_WriteDR(reg, v); else GTE_WriteCR(reg - 32, v);
}
static void ps1_gte_run(MipsState* s, uint32_t command, int left)
{
    ps1_gte_wait(s, left);
    gte_ts_done = (int32_t)(s->cycles - left) + GTE_Instruction(command);
}
static void ps1_cache_fill(MipsState* s, uint32_t a)
{
    uint32_t i;
    s->load_wait = 0;
    s->ahead = 0;
    if (a >= 0xA0000000u || !(BIU & 0x800)) { s->cycles += 4 * (4 - (a >> 2 & 3)); return; } /* (no cache: every instruction) */
    for (i = 0; i < 4; i++) ICache[((a & 0xFF0) >> 2) + i].TV = (a & ~15u) | i << 2 | 0x2;
    s->cycles += 3;
    for (i = a >> 2 & 3; i < 4; i++)
    {
        ICache[((a & 0xFF0) >> 2) + i].TV &= ~0x2u;
        memcpy(&ICache[((a & 0xFF0) >> 2) + i].Data, s->ram + (((a & ~15u) + 4 * i) & s->ram_mask), 4);
        s->cycles++;
    }
}
static const Ps1Bus ps1_bus = { ps1_load, ps1_store, ps1_code_written, ps1_gte_read, ps1_gte_write, ps1_gte_run, ps1_cache_fill, ps1_gte_wait };

int ps1_join_init(Ps1System system)
{
    MipsState* s = &ps1_state;
    memset(s, 0, sizeof *s);
    s->r = GPR;
    s->cop0 = cpu_CP0.Regs;
    s->ram = MainRAM->data8;
    s->ram_mask = MainRAM->size - 1;
    s->scratchpad = ScratchRAM->data8;
    s->bus = &ps1_bus;
    s->cache = &ICache[0].TV;
    ps1_system = system;
    if (!mips_code_init(s)) return 0;
    s->line_used = s->code->line_used;
    return 1;
}
void ps1_join_free(void) { mips_code_free(&ps1_state); ps1_state.r = NULL; }
int ps1_join_add(const MipsPiece* piece) { return mips_code_add(&ps1_state, piece); }
MipsState* ps1_join_state(void) { return &ps1_state; }
void ps1_join_written(uint32_t addr, uint32_t bytes)
{
    uint32_t a;
    if (!ps1_state.code) return;
    if (!PS1_IS_RAM(addr)) return; /* (the scratchpad holds no code) */
    for (a = addr & ~15u; a < addr + bytes; a += 16) MIPS_CODE_WRITTEN(&ps1_state, 0x80000000u | (a & ps1_state.ram_mask));
}
void ps1_join_flush(void)
{
    unsigned i;
    for (i = 0; i < 1024; i++) ICache[i].TV |= 0x2; /* the interpreter's cache: every word is one it hasn't got */
    ps1_join_written(0x80000000u, ps1_state.ram_mask + 1);
}
/* what the DMA (dma.c) calls after it wrote `words` words */
void CPU_LightrecClear(uint32_t addr, uint32_t words) { ps1_join_written(addr, words * 4); }
void ps1_join_start(uint32_t pc)
{
    BACKED_PC = pc;
    BACKED_new_PC = pc + 4;
    BACKED_LDWhich = 0x22;
    BDBT = 0;
}

uint32_t ps1_join_pc(void) { return BACKED_PC; }

/* Compiled code left with a load on its way: one in the slot of `jr`, or of a call to a function nobody has looked at yet.
 * Where compiled code goes on and its first instruction doesn't name the register, the value can land at once. Without this
 * the interpreter would take over, and keep the rest of the block; and a function that is only ever called with a load in the
 * slot would never be looked at, so never run compiled. */
static void ps1_land(MipsState* s)
{
    uint32_t w;
    if (!PS1_IS_RAM(s->pc) || !mips_code_find(s, s->pc)) return;
    memcpy(&w, s->ram + (s->pc & s->ram_mask), 4);
    if (w >> 27 != 1 && ((w >> 21 & 31) == s->pend_reg || (w >> 16 & 31) == s->pend_reg)) return; /* (J and JAL name none) */
    W32(s->pend_reg, s->pend_val);
    s->pend_reg = 0;
}

/* CPU_Run's part for a program with compiled code */
static int32_t ps1_execute(PS_CPU* self, int32_t timestamp)
{
    MipsState* s = &ps1_state;
    static uint32_t left_at; /* where compiled code left last */
    for (;;)
    {
        const int whole = BACKED_new_PC == BACKED_PC + 4 && !BDBT && (BACKED_LDWhich == 0 || BACKED_LDWhich >= 32);
        MipsFn fn;
        if (whole && ps1_system && !IPCache) /* (an interrupt that is due goes first: a system call may be waiting for it) */
        {
            /* the console's own system is ours: calls and exceptions end up here */
            s->pc = BACKED_PC;
            s->cycles = timestamp;
            if (ps1_system(s))
            {
                /* (the multiplier and the geometry chip went on meanwhile; no load is under way any more) */
                const int32_t took = (int32_t)s->cycles - timestamp;
                muldiv_ts_done = muldiv_ts_done > took ? muldiv_ts_done - took : 0;
                gte_ts_done = gte_ts_done > took ? gte_ts_done - took : 0;
                ReadAbsorb[ReadAbsorbWhich] = 0;
                ReadAbsorbWhich = 0;
                BACKED_PC = s->pc;
                BACKED_new_PC = s->pc + 4;
                timestamp = (int32_t)s->cycles;
                CPU_RecalcIPCache();
                if (timestamp >= next_event_ts && !PSX_EventHandler(timestamp)) return timestamp;
                continue;
            }
        }
        /* (while the cache is cut off from memory, stores don't go where compiled code puts them) */
        fn = whole && !IPCache && !(CP0.SR & 0x10000) && timestamp < next_event_ts ? mips_code_find(s, BACKED_PC) : NULL;
        if (!fn)
        {
            bool ready = false;
            s->ahead = 0;
            s->over = 0;
            s->interpreted += !Halted; /* (a DMA may hold the processor: time passes, nothing runs) */
            timestamp = CPU_RunReal(self, timestamp, &ready);
            if (!ready) return timestamp;
            continue;
        }
        GPR[0] = 0;
        s->pc = BACKED_PC;
        s->cycles = timestamp;
        s->limit = next_event_ts;
        s->pend_reg = 0;
        gte_ts_done += timestamp;
        s->hilo_ready = (int64_t)timestamp + muldiv_ts_done;
        s->load_wait = 0;
        if (s->pc != left_at) s->ahead = 0, s->over = 0; /* (it belongs to the block that would have come next) */
        fn(s);
        left_at = s->pc;
        if (s->pend_reg) ps1_land(s);
        gte_ts_done = gte_ts_done > s->cycles ? gte_ts_done - (int32_t)s->cycles : 0;
        muldiv_ts_done = s->hilo_ready > s->cycles ? (int32_t)(s->hilo_ready - s->cycles) : 0;
        s->compiled += (uint64_t)(s->cycles - timestamp);
        timestamp = (int32_t)s->cycles;
        BACKED_PC = s->pc;
        BACKED_new_PC = s->pc + 4;
        BDBT = 0;
        BACKED_LDWhich = s->pend_reg ? s->pend_reg : 0x22;
        BACKED_LDValue = s->pend_val;
        LDAbsorb = 0;
        CPU_RecalcIPCache();
        if (timestamp >= next_event_ts && !PSX_EventHandler(timestamp)) return timestamp;
    }
}
