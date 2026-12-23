/* SPDX-License-Identifier: GPL-3.0-or-later */
/* gba_abi.h: what a recompiled Game Boy Advance game's code and the program agree on.
 *
 * tools/gameboy/gba_recomp.py turns the game's ARM and Thumb code into C functions that include only
 * this file. The code does the processor's own work (registers, flags, jumps inside the game) itself
 * and asks the console for memory and for what a jump costs, through the GbaHost table.
 *
 * Time. The console's own clock says when something next happens (an interrupt, a picture line, a
 * timer): `next_event`. Until `cycles` gets there nothing but the processor can change anything, so
 * compiled code only counts, and looks at the clock once between two instructions. What an
 * instruction costs is worked out as in the base emulator, mGBA (src/arm/isa-arm.c and
 * isa-thumb.c): the cost of fetching from where the code is, read at the same moments, because the game
 * can change it (WAITCNT) while it runs.
 *
 * Plain C without the C library, and no globals: two Advances can run in one program (the link
 * cable). The macros are the ones tools/arm/semantics.py and tools/arm/emit_blocks.py write. */
#ifndef RECOMP_GBA_ABI_H
#define RECOMP_GBA_ABI_H

#include "../arm/arm_ops.h"
#include "../retro/retro_abi.h"

#define GBA_ABI 2

/* The flags word. N Z C V can be read and written on their own */
typedef union GbaPsr
{
    struct
    {
        uint32_t mode : 5, thumb : 1, no_fiq : 1, no_irq : 1, unused : 20, v : 1, c : 1, z : 1, n : 1;
    } bit;
    uint32_t word;
} GbaPsr;

/* The processor: the first words of mGBA's own (struct ARMCore), used in place, so the
 * interpreter can take over between any two instructions. gba_exec.c checks that they match.
 *
 * r[15] is what mGBA keeps there: between two instructions the address of the next one plus one
 * instruction's size. While compiled code runs it is only brought up to date where somebody may look. */
typedef struct GbaCpu
{
    uint32_t r[16];
    GbaPsr cpsr, spsr;
    int32_t cycles;         /* since the console's clock last moved on */
    int32_t next_event;     /* when it has to move on */
} GbaCpu;

/* What fetching the next instruction costs where the code is now (mGBA's order) */
typedef struct GbaWaits
{
    uint32_t seq32, seq16, nonseq32, nonseq16;
} GbaWaits;

typedef struct GbaCtx GbaCtx;

/* `pc` is what the running instruction reads as PC (its address + 8, Thumb + 4). `t` is the running
 * instruction's time so far; what an access costs is added to it. */
typedef struct GbaHost
{
    uint32_t (*ld32)(GbaCtx* c, uint32_t pc, uint32_t address, int32_t* t);   /* turned, if not aligned */
    uint32_t (*ld16)(GbaCtx* c, uint32_t pc, uint32_t address, int32_t* t);
    uint32_t (*ld8)(GbaCtx* c, uint32_t pc, uint32_t address, int32_t* t);
    void (*st32)(GbaCtx* c, uint32_t pc, uint32_t address, uint32_t value, int32_t* t);
    void (*st16)(GbaCtx* c, uint32_t pc, uint32_t address, uint32_t value, int32_t* t);
    void (*st8)(GbaCtx* c, uint32_t pc, uint32_t address, uint32_t value, int32_t* t);
    /* Several registers at once, straight from or into r[]; returns the moved address.
     * kind: 1 the address moves before each access, 2 it goes down */
    uint32_t (*ldm)(GbaCtx* c, uint32_t pc, uint32_t address, uint32_t list, uint32_t kind, int32_t* t);
    uint32_t (*stm)(GbaCtx* c, uint32_t pc, uint32_t address, uint32_t list, uint32_t kind, int32_t* t);
    int32_t (*stall)(GbaCtx* c, uint32_t pc, int32_t wait);     /* the multiplier works for `wait` cycles */
    /* A jump: the code's place, its costs and r[15] are those of the target afterwards. Returns what it
     * costs. jump_x: bit 0 chooses ARM or Thumb */
    int32_t (*jump)(GbaCtx* c, uint32_t to);
    int32_t (*jump_x)(GbaCtx* c, uint32_t to);
    /* Compiled code stops before the instruction at `at` */
    void (*leave)(GbaCtx* c, uint32_t at);
    /* The interpreter runs the instruction at `at`: one that changes the processor's mode, calls the
     * console's system, or that no compiler writes. The function must return behind it. */
    void (*step)(GbaCtx* c, uint32_t at);
} GbaHost;

struct GbaCtx
{
    GbaCpu* cpu;
    const GbaWaits* waits;
    const GbaHost* h;
    uint64_t count;         /* instructions compiled code ran (also those whose condition failed) */
    uint32_t stop;          /* code in RAM: it wrote into itself, and has to be left before the next instruction */
    uint32_t alone;         /* tests, in code built with GBA_EVERY: instructions left before it stops */
};

/* One compiled function (a RetroFunc's fn): ARM or Thumb, enterable at every instruction, `at` being that
 * entry's index. Its places are offsets in the cartridge (code in RAM: addresses); its state is 1 for Thumb. */
typedef void (*GbaFn)(GbaCtx* c, uint32_t at);

typedef struct GbaGame
{
    uint32_t abi;            /* GBA_ABI */
    uint32_t rom_size;
    uint32_t rom_crc32;      /* the ROM the code was made from: it fits no other */
    uint32_t func_count;
    const RetroFunc* const* funcs;
    uint32_t piece_count;    /* code that runs from RAM, known by its bytes */
    const RetroPiece* const* pieces;
    uint32_t instructions;   /* how many were compiled (for reports) */
} GbaGame;

/* What a game's library exports, under this name */
typedef const GbaGame* (*GbaGetGame)(void);
#define GBA_LIBRARY_EXPORT "recomp_gba_game"

/* ---- what the generated code is written with ---- */

#define ARM_FUNCTION(name) __attribute__((visibility("hidden"))) void name(GbaCtx* c, uint32_t at)
/* thumb: 0 or 1 for the whole function */
#define ARM_ENTER(thumb) \
    GbaCpu* const cpu = c->cpu; const GbaHost* const h = c->h; const GbaWaits* const w = c->waits; \
    enum { THUMB_ = (thumb) }; (void)h; (void)w

#define ARM_R(i) (cpu->r[i])
#define ARM_N (cpu->cpsr.bit.n)
#define ARM_Z (cpu->cpsr.bit.z)
#define ARM_C (cpu->cpsr.bit.c)
#define ARM_V (cpu->cpsr.bit.v)
#define ARM_CPSR() (cpu->cpsr.word)

#define GBA_RARE(x) __builtin_expect(!!(x), 0)
#ifdef GBA_EVERY     /* tests: back to the program after every instruction */
#define GBA_ALONE_ || c->alone-- == 0
#else
#define GBA_ALONE_
#endif
#ifdef GBA_RAM       /* code in RAM (see `stop`) */
#define GBA_STOP_ || c->stop
#else
#define GBA_STOP_
#endif
#define GBA_FETCH_ (1 + (int32_t)(THUMB_ ? w->seq16 : w->seq32))
/* after a load, a store or a multiplication the next fetch isn't in sequence any more */
#define GBA_BROKEN_ ((int32_t)(THUMB_ ? w->nonseq16 - w->seq16 : w->nonseq32 - w->seq32))

/* between two instructions */
#define ARM_NEXT(address) \
    do { if (GBA_RARE(cpu->cycles >= cpu->next_event GBA_STOP_ GBA_ALONE_)) { h->leave(c, (address)); return; } c->count++; } while (0)
/* an instruction whose condition doesn't hold */
#define ARM_SKIP() (void)(cpu->cycles += GBA_FETCH_)
/* around one that runs; pc: what it reads as PC */
#define ARM_BEGIN(pc) const uint32_t pc_ = (pc); int32_t t_ = GBA_FETCH_; (void)pc_
#define ARM_END() (void)(cpu->cycles += t_)

#define ARM_LD32(a, seq) gba_ld32(c, h, w, pc_, (a), &t_, THUMB_)
#define ARM_LD16(a, seq) gba_ld16(c, h, w, pc_, (a), &t_, THUMB_)
#define ARM_LD8(a, seq) gba_ld8(c, h, w, pc_, (a), &t_, THUMB_)
#define ARM_ST32(a, v, seq) do { h->st32(c, pc_, (a), (v), &t_); t_ += GBA_BROKEN_; } while (0)
#define ARM_ST16(a, v, seq) do { h->st16(c, pc_, (a), (v), &t_); t_ += GBA_BROKEN_; } while (0)
#define ARM_ST8(a, v, seq) do { h->st8(c, pc_, (a), (v), &t_); t_ += GBA_BROKEN_; } while (0)
/* list of registers; before, down: how the address moves */
#define ARM_LDM(a, list, before, down) gba_ldm(c, h, w, pc_, (a), (list), (before) | (down) << 1, &t_, THUMB_)
#define ARM_STM(a, list, before, down) gba_stm(c, h, w, pc_, (a), (list), (before) | (down) << 1, &t_, THUMB_)
/* a shift by a register takes one cycle more; the ARM form counts it at once, as mGBA does */
#define ARM_COST_SHIFT() (void)(THUMB_ ? (t_ += 1) : (cpu->cycles += 1))
/* the multiplier is done sooner when the upper bytes of its second factor hold nothing but the sign */
#define ARM_COST_MULTIPLY(factor, extra, is_signed) \
    (void)(t_ += h->stall(c, pc_, (extra) + gba_factor_bytes((factor), (is_signed))) + GBA_BROKEN_)

/* jumps: ARM_JUMP_TO goes on behind it (the target is known), the others leave the function */
#define ARM_JUMP_TO(address) do { t_ += h->jump(c, (address)); ARM_END(); } while (0)
#define ARM_JUMP(value) do { t_ += h->jump(c, (value)); ARM_END(); return; } while (0)
#define ARM_JUMP_X(value) do { t_ += h->jump_x(c, (value)); ARM_END(); return; } while (0)
/* on in another compiled function, without growing the stack */
#define ARM_TAIL(name, entry) __attribute__((musttail)) return name(c, (entry))
#define ARM_LEAVE(address) do { h->leave(c, (address)); return; } while (0)
#define ARM_STEP(address) do { h->step(c, (address)); return; } while (0)

#define GBA_INLINE static inline __attribute__((always_inline, unused))
GBA_INLINE int32_t gba_broken(const GbaWaits* w, int THUMB_) { return GBA_BROKEN_; }
GBA_INLINE uint32_t gba_ld32(GbaCtx* c, const GbaHost* h, const GbaWaits* w, uint32_t pc, uint32_t a, int32_t* t, int thumb)
{
    const uint32_t v = h->ld32(c, pc, a, t);
    *t += gba_broken(w, thumb);
    return v;
}
GBA_INLINE uint32_t gba_ld16(GbaCtx* c, const GbaHost* h, const GbaWaits* w, uint32_t pc, uint32_t a, int32_t* t, int thumb)
{
    const uint32_t v = h->ld16(c, pc, a, t);
    *t += gba_broken(w, thumb);
    return v;
}
GBA_INLINE uint32_t gba_ld8(GbaCtx* c, const GbaHost* h, const GbaWaits* w, uint32_t pc, uint32_t a, int32_t* t, int thumb)
{
    const uint32_t v = h->ld8(c, pc, a, t);
    *t += gba_broken(w, thumb);
    return v;
}
GBA_INLINE uint32_t gba_ldm(GbaCtx* c, const GbaHost* h, const GbaWaits* w, uint32_t pc, uint32_t a, uint32_t list, uint32_t kind,
                            int32_t* t, int thumb)
{
    const uint32_t moved = h->ldm(c, pc, a, list, kind, t);
    *t += gba_broken(w, thumb);
    return moved;
}
GBA_INLINE uint32_t gba_stm(GbaCtx* c, const GbaHost* h, const GbaWaits* w, uint32_t pc, uint32_t a, uint32_t list, uint32_t kind,
                            int32_t* t, int thumb)
{
    const uint32_t moved = h->stm(c, pc, a, list, kind, t);
    *t += gba_broken(w, thumb);
    return moved;
}
/* How many bytes of a factor the multiplier has to look at: 1 to 4 */
GBA_INLINE int32_t gba_factor_bytes(uint32_t v, int is_signed)
{
    if (is_signed) v ^= (uint32_t)((int32_t)v >> 31);
    return v < 0x100u ? 1 : v < 0x10000u ? 2 : v < 0x1000000u ? 3 : 4;
}

#endif
