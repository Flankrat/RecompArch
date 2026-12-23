// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// What a recompiled 3DS program is compiled against (tools/n3ds/recompile.py includes it in every file it
// writes): the memory, system calls and special registers behind the ARM_ macros of
// tools/arm/semantics.py.
//
// Compile such code with -frounding-math -ffp-contract=off: a 3DS thread rounds towards zero.
#include <cstdint>
#include <cstring>

#include "arm/arm_state.h"
#include "arm/arm_ops.h"
#include "arm/arm_v5te.h"
#include "arm/arm_v6_media.h"
#include "arm/arm_vfp_host.h"
#include "arm/arm_functions.h"
#include "arm11_state.h"

namespace n3ds
{
// What the rest of the emulated console does for the processor. Its functions run with the host's
// usual floating-point settings; the registers in the state are up to date, but for TimeUp, Load
// and Store, where only their owner's local copies are right.
class Arm11Host
{
public:
    virtual ~Arm11Host() = default;
    // SVC. May change registers, and may let other guest threads run before it comes back
    virtual void SystemCall(Arm11State& cpu, uint32_t number) = 0;
    // The thread's time is used up (cpu.ticks < 0): add more, perhaps after others had their turn
    virtual void TimeUp(Arm11State& cpu) = 0;
    // Memory without a host page: nothing there, or somebody wants to know (drawing). 1, 2 or 4 bytes,
    // never across a page's end
    virtual uint32_t Load(Arm11State& cpu, uint32_t address, uint32_t bytes) = 0;
    virtual void Store(Arm11State& cpu, uint32_t address, uint32_t bytes, uint32_t value) = 0;
    // An instruction the processor refuses. Must not come back
    [[noreturn]] virtual void Undefined(Arm11State& cpu, uint32_t instruction, uint32_t address) = 0;
};

// Runs recompiled code from cpu.r[15] on, until it goes to `stop`. False: it went to an address without
// code (cpu.r[15]), which the caller notes for the next build
bool Arm11_Run(Arm11State& cpu, uint32_t stop);
// Makes `code` call the host of whichever thread's time is up
void Arm11_Prepare(ArmCode& code);

namespace code
{
inline Arm11State& Cpu(ArmCtx* c) { return *static_cast<Arm11State*>(c); }

uint32_t LoadSlow(ArmCtx* c, uint32_t address, uint32_t bytes);
void StoreSlow(ArmCtx* c, uint32_t address, uint32_t bytes, uint32_t value);
void SystemCall(ArmCtx* c, uint32_t number);
void VfpVector(ArmCtx* c, uint32_t instruction);
[[noreturn]] void Undefined(ArmCtx* c, uint32_t instruction, uint32_t address);

template <class T> inline T Load(ArmCtx* c, uint32_t address)
{
    const uint8_t* page = Cpu(c).readPages[address >> 12];
    const uint32_t at = address & 0xFFF;
    if (__builtin_expect(!page || at > 0x1000 - sizeof(T), 0)) return (T)LoadSlow(c, address, sizeof(T));
    T value;
    std::memcpy(&value, page + at, sizeof value);
    return value;
}
template <class T> inline void Store(ArmCtx* c, uint32_t address, T value)
{
    uint8_t* page = Cpu(c).writePages[address >> 12];
    const uint32_t at = address & 0xFFF;
    if (__builtin_expect(!page || at > 0x1000 - sizeof(T), 0)) StoreSlow(c, address, sizeof(T), value);
    else std::memcpy(page + at, &value, sizeof value);
}

inline void Mark(ArmCtx* c, uint32_t address, uint32_t bytes)
{
    Cpu(c).exclusive = true;
    Cpu(c).exclusiveAddress = address;
    Cpu(c).exclusiveBytes = bytes;
}
inline bool Take(ArmCtx* c, uint32_t address, uint32_t bytes)
{
    const Arm11State& cpu = Cpu(c);
    const bool mine = cpu.exclusive && cpu.exclusiveAddress == address && cpu.exclusiveBytes == bytes;
    Cpu(c).CancelExclusive();
    return mine;
}
}   // namespace code
}   // namespace n3ds

// The macros that load and store aligned items are only given aligned addresses by LDM, STM, LDREX and
// the like; the U ones take any address (as the 3DS does)
#define ARM_LD8(a, seq) n3ds::code::Load<uint8_t>(c, (a))
#define ARM_LD16(a, seq) n3ds::code::Load<uint16_t>(c, (a) & ~1u)
#define ARM_LD32(a, seq) n3ds::code::Load<uint32_t>(c, (a) & ~3u)
#define ARM_LD16U(a, seq) n3ds::code::Load<uint16_t>(c, (a))
#define ARM_LD32U(a, seq) n3ds::code::Load<uint32_t>(c, (a))
#define ARM_ST8(a, value, seq) n3ds::code::Store<uint8_t>(c, (a), (uint8_t)(value))
#define ARM_ST16(a, value, seq) n3ds::code::Store<uint16_t>(c, (a) & ~1u, (uint16_t)(value))
#define ARM_ST32(a, value, seq) n3ds::code::Store<uint32_t>(c, (a) & ~3u, (value))
#define ARM_ST16U(a, value, seq) n3ds::code::Store<uint16_t>(c, (a), (uint16_t)(value))
#define ARM_ST32U(a, value, seq) n3ds::code::Store<uint32_t>(c, (a), (value))

#define ARM_SWI(number, pc) n3ds::code::SystemCall(c, (number))
#define ARM_UNDEF(word, pc) n3ds::code::Undefined(c, (word), (pc))
#define ARM_EXCL_MARK(a, bytes) n3ds::code::Mark(c, (a), (bytes))
#define ARM_EXCL_TAKE(a, bytes) n3ds::code::Take(c, (a), (bytes))
#define ARM_EXCL_CLEAR() n3ds::code::Cpu(c).CancelExclusive()
// YIELD, WFE, WFI: the thread waits for others, so its time is over at the next place that looks
#define ARM_HINT(n) ((void)((n) <= 3 ? c->ticks = -1 : 0))
// The words a thread has of its own (c13,c0,2 and 3). Everything else MCR may write here is a memory
// barrier: guest threads take turns on one host thread, so all is in order already
#define ARM_CP15_READ(key) ((key) == 0xD03 ? n3ds::code::Cpu(c).threadLocal : n3ds::code::Cpu(c).threadLocalUser)
#define ARM_CP15_WRITE(key, value) ((void)((key) == 0xD02 ? n3ds::code::Cpu(c).threadLocalUser = (value) : 0u))
#define ARM_VFP_VECTOR(word) n3ds::code::VfpVector(c, (word))
