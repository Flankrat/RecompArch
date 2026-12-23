// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// What the C++ of tools/arm/emit_functions.py needs around it: registers held in local variables,
// calls and jumps between functions, and the list of a program's functions. For consoles whose
// programs are recompiled function by function (Nintendo 3DS, PlayStation Vita).
//
// A console's own header includes this one and adds the memory macros (ARM_LD*, ARM_ST*), ARM_SWI
// and ARM_UNDEF, ARM_EXCL_*, ARM_HINT, ARM_CP15_* and ARM_VFP_VECTOR.
//
// How a function works: void f(ArmCtx* c, uint32_t at)
//   * All of the processor's state is in *c when a function is entered and when it is left. In
//     between, the registers it uses are local variables, so the compiler can treat them as such.
//   * at: 0 to start at the top, else the address behind one of its calls, to go on there.
//   * It is left with c->r[15] = where the program goes next (bit 0: in Thumb state). Whoever called
//     it compares that with the address behind the call. Nearly always they are equal; if not (the
//     program unwinds an exception, longjmps, or has switched to a stack of its own), the caller
//     leaves too, and so on down to arm_run(), which finds the right function and goes on there.
//     No host frame holds anything of the guest's, so any way a program may jump works.
//   * Other guest threads get their turn inside ARM_TICK (loops, tail calls) and ARM_SWI, on another
//     host stack; the function then goes on as if nothing had happened.
//   * Or without a host stack for each thread: code written with Options(leaves=True) has its registers in
//     *c at those places, and c->r[15] = where it goes on. The runtime puts another thread's state into *c
//     and sets c->leave; everybody returns down to arm_run(), and that ends as well. The next arm_run() goes
//     on with whatever is in *c. Loops have an entry at their top for that. Behind a system call there is
//     none: the runtime's interpreter runs from there to the next entry.
#include <cstddef>
#include <cstdint>
#include <vector>

#include "arm_state.h"

using ArmFunction = void (*)(ArmCtx* c, uint32_t at);

// A place where a function can be entered. Sorted by nothing in particular.
struct ArmEntry
{
    uint32_t address;       // bit 0: Thumb. In a module that can be moved: counted from its start
    uint32_t at;            // 0: the function's top; else (without bit 0) the place behind a call
    ArmFunction function;
};
// What emit_functions.py writes: one per program or module
struct ArmModule
{
    const char* name;
    const ArmEntry* entries;
    size_t count;
    uint32_t size;          // bytes of memory from its start
    int number;             // for modules that can be moved: their place in ArmCode::bases; else -1
};

// The functions one console has in its memory now
struct ArmCode
{
    struct Slot
    {
        uint32_t address;
        uint32_t at;
        ArmFunction function;   // null: the place is empty. (Not address 0: a program that jumps through a
                                // pointer nobody set asks for just that address, and must get "no code there")
    };
    std::vector<Slot> slots;    // a hash table, at most half full
    uint32_t shift = 32;
    std::vector<uint32_t> bases;            // where the movable modules are, by number
    struct Loaded { const ArmModule* module; uint32_t base; };
    std::vector<Loaded> loaded;
    // The scheduler's turn: called with c->ticks below 0; adds new ones, and may let others run first
    void (*tick)(ArmCtx* c) = nullptr;

    void Add(const ArmModule& module, uint32_t base = 0);
    void Remove(const ArmModule& module);
    const Slot* Find(uint32_t address) const
    {
        if (slots.empty()) return nullptr;
        for (uint32_t k = (address * 0x9E3779B1u) >> shift;; k = (k + 1) & (uint32_t)(slots.size() - 1))
        {
            const Slot& s = slots[k];
            if (!s.function) return nullptr;
            if (s.address == address) return &s;
        }
    }

private:
    void Rebuild();
};

// Runs from c->r[15] until the program goes to `stop` (an address no code has), or to a place
// nobody recompiled, or somebody set c->leave: false then, and c->r[15] says where.
bool arm_run(ArmCtx* c, uint32_t stop);

// A call or jump to an address only known now. If no function begins there, c->r[15] keeps the
// address and everybody leaves, down to arm_run().
inline ArmFunction arm_find(ArmCtx* c, uint32_t to, uint32_t* at)
{
    const ArmCode::Slot* s = c->code->Find(to);
    c->r[15] = to;
    *at = s ? s->at : 0;
    return s ? s->function : nullptr;
}
inline void arm_call(ArmCtx* c, uint32_t to)
{
    uint32_t at;
    if (const ArmFunction f = arm_find(c, to, &at)) f(c, at);
}

#if defined(__clang__)
#define ARM_MUSTTAIL [[clang::musttail]] return
#elif defined(__GNUC__) && __GNUC__ >= 15
#define ARM_MUSTTAIL [[gnu::musttail]] return
#endif
// A jump out of the function. Must not grow the host's stack: a program may go round and round in
// such jumps. Compilers that can't promise that go through arm_run() instead.
#ifdef ARM_MUSTTAIL
#define ARM_TAIL(f, address)                                      \
    do                                                            \
    {                                                             \
        if (__builtin_expect(c->ticks < 0, 0))                    \
        {                                                         \
            c->r[15] = (address);                                 \
            c->code->tick(c);                                     \
            if (c->leave) return;                                 \
        }                                                         \
        ARM_MUSTTAIL f(c, 0);                                     \
    } while (0)
#define ARM_TAIL_TO(address)                                      \
    do                                                            \
    {                                                             \
        uint32_t begin;                                           \
        const ArmFunction next = arm_find(c, (address), &begin);  \
        if (!next) return;                                        \
        if (__builtin_expect(c->ticks < 0, 0))                    \
        {                                                         \
            c->code->tick(c);                                     \
            if (c->leave) return;                                 \
        }                                                         \
        ARM_MUSTTAIL next(c, begin);                              \
    } while (0)
#else
#define ARM_TAIL(f, address) do { c->r[15] = (address); return; } while (0)
#define ARM_TAIL_TO(address) do { c->r[15] = (address); return; } while (0)
#endif

// Time: k counts the instructions run since c->ticks was last brought up to date
#define ARM_TICK()                              \
    do                                          \
    {                                           \
        c->ticks -= k;                          \
        k = 0;                                  \
        if (__builtin_expect(c->ticks < 0, 0)) c->code->tick(c); \
    } while (0)

// The register macros of arm_state.h for registers in local variables
#undef ARM_R
#undef ARM_N
#undef ARM_Z
#undef ARM_C
#undef ARM_V
#undef ARM_CPSR
#undef ARM_SET_CPSR
#define ARM_R(i) r##i
#define ARM_N fN
#define ARM_Z fZ
#define ARM_C fC
#define ARM_V fV
#define ARM_CPSR() (c->n = (uint8_t)fN, c->z = (uint8_t)fZ, c->c = (uint8_t)fC, c->v = (uint8_t)fV, arm_cpsr_word(c))
#define ARM_SET_CPSR(value, mask)                        \
    do                                                   \
    {                                                    \
        arm_set_cpsr_word(c, (value), (mask));           \
        if ((mask) & 0xFF000000u) fN = c->n, fZ = c->z, fC = c->c, fV = c->v; \
    } while (0)
