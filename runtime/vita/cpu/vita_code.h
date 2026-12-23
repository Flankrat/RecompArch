// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// What a recompiled PlayStation Vita program is compiled against (tools/vita/recompile.py includes it in every
// file it writes): memory, system functions and special registers behind the ARM_ macros of tools/arm/semantics.py.
//
// Compile such code with -frounding-math -ffp-contract=off.
//
// Memory: a Vita program sees plain memory only, never hardware, so its 4 GB are one reserved piece of the PC's address space
// and an access is one addition. Where the program has no memory the piece has none either: a wrong address
// faults, and whoever runs the program names it (guest address = host address - memory; tools/vita_test/vita_run.cpp does).
#include <cstdint>
#include <cstring>

#include "arm/arm_state.h"
#include "arm/arm_ops.h"
#include "arm/arm_v5te.h"
#include "arm/arm_v6_media.h"
#include "arm/arm_vfp_host.h"
#include "arm/arm_v7.h"
#include "arm/arm_neon_ops.h"
#include "arm/arm_functions.h"

namespace vita
{
struct VitaCpu;

// What the rest of the console does for the processor. Its functions run with the host's usual
// floating-point settings, and the registers in the state are up to date
class VitaHost
{
public:
    virtual ~VitaHost() = default;
    // A system function, by its number in report.json: arguments and result in registers as in any call. May let
    // other guest threads run before it comes back
    virtual void SystemFunction(VitaCpu& cpu, uint32_t number) = 0;
    // The thread's time is used up (cpu.ticks < 0): add more, perhaps after others had their turn
    virtual void TimeUp(VitaCpu& cpu) = 0;
    // An instruction the processor refuses. Must not come back
    [[noreturn]] virtual void Undefined(VitaCpu& cpu, uint32_t instruction, uint32_t address) = 0;
};

// One guest thread's processor state; a thread keeps its own for as long as it lives
struct VitaCpu : ArmCtx
{
    VitaCpu() : ArmCtx{} {}

    uint32_t threadLocal = 0;       // CP15 c13,c0,3: the thread's local storage (read only)
    // LDREX's reservation. The scheduler clears it whenever another guest thread gets the host. Guest threads take
    // turns on one host thread, which makes that all there is to an atomic update
    bool exclusive = false;
    uint32_t exclusiveAddress = 0;
    uint32_t exclusiveBytes = 0;
    void CancelExclusive() { exclusive = false; }

    int32_t givenAway = 0;          // ticks the thread didn't use because it lets others go first (YIELD)
    uint8_t* memory = nullptr;      // the host's address of the guest's address 0
    VitaHost* host = nullptr;
};

// Runs recompiled code from cpu.r[15] on, until it goes to `stop`. False: it went to an address without
// code (cpu.r[15]), which the caller notes for the next build
bool Vita_Run(VitaCpu& cpu, uint32_t stop);
// Makes `code` call the host of whichever thread's time is up
void Vita_Prepare(ArmCode& code);

namespace code
{
inline VitaCpu& Cpu(ArmCtx* c) { return *static_cast<VitaCpu*>(c); }

void SystemFunction(ArmCtx* c, uint32_t number);
[[noreturn]] void Undefined(ArmCtx* c, uint32_t instruction, uint32_t address);

template <class T> inline T Load(ArmCtx* c, uint32_t address)
{
    T value;
    std::memcpy(&value, Cpu(c).memory + address, sizeof value);
    return value;
}
template <class T> inline void Store(ArmCtx* c, uint32_t address, T value) { std::memcpy(Cpu(c).memory + address, &value, sizeof value); }

inline void Mark(ArmCtx* c, uint32_t address, uint32_t bytes)
{
    Cpu(c).exclusive = true;
    Cpu(c).exclusiveAddress = address;
    Cpu(c).exclusiveBytes = bytes;
}
inline bool Take(ArmCtx* c, uint32_t address, uint32_t bytes)
{
    const VitaCpu& cpu = Cpu(c);
    const bool mine = cpu.exclusive && cpu.exclusiveAddress == address && cpu.exclusiveBytes == bytes;
    Cpu(c).CancelExclusive();
    return mine;
}
// The thread lets others go first at the next place that looks. What it had left isn't time that passes: a program that asks
// a thousand times and then gives up would else be out of time far too early. (Not called Yield: windows.h has a macro of that name)
inline void LetOthers(ArmCtx* c)
{
    if (c->ticks < 0) return;
    Cpu(c).givenAway += c->ticks + 1;
    c->ticks = -1;
}
}   // namespace code
}   // namespace vita

#define ARM_LD8(a, seq) vita::code::Load<uint8_t>(c, (a))
#define ARM_LD16(a, seq) vita::code::Load<uint16_t>(c, (a))
#define ARM_LD32(a, seq) vita::code::Load<uint32_t>(c, (a))
#define ARM_LD16U ARM_LD16
#define ARM_LD32U ARM_LD32
#define ARM_ST8(a, value, seq) vita::code::Store<uint8_t>(c, (a), (uint8_t)(value))
#define ARM_ST16(a, value, seq) vita::code::Store<uint16_t>(c, (a), (uint16_t)(value))
#define ARM_ST32(a, value, seq) vita::code::Store<uint32_t>(c, (a), (value))
#define ARM_ST16U ARM_ST16
#define ARM_ST32U ARM_ST32

#define ARM_SWI(number, pc) vita::code::SystemFunction(c, (number))
#define ARM_UNDEF(word, pc) vita::code::Undefined(c, (word), (pc))
#define ARM_UNALIGNED(a) vita::code::Undefined(c, 0, (a))
#define ARM_EXCL_MARK(a, bytes) vita::code::Mark(c, (a), (bytes))
#define ARM_EXCL_TAKE(a, bytes) vita::code::Take(c, (a), (bytes))
#define ARM_EXCL_CLEAR() vita::code::Cpu(c).CancelExclusive()
// YIELD, WFE, WFI
#define ARM_HINT(n) ((void)((n) <= 3 ? vita::code::LetOthers(c) : (void)0))
// The only special register a program reads; what it may write there are memory barriers, and guest threads take turns
#define ARM_CP15_READ(key) ((key) == 0xD03 ? vita::code::Cpu(c).threadLocal : 0u)
#define ARM_CP15_WRITE(key, value) ((void)(value))
// VFP's short vectors: the Vita's processor doesn't have them
#define ARM_VFP_VECTOR(word) vita::code::Undefined(c, (word), 0)
