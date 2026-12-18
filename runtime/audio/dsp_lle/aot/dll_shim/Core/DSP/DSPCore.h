// Copyright 2008 Dolphin Emulator Project
// Copyright 2004 Duddie & Tratax
// Copyright 2026 Flankrat
// SPDX-License-Identifier: GPL-2.0-or-later
//
// Modified for RecompArch: the stack and memory-map methods follow Dolphin's
// Source/Core/Core/DSP/DSPStacks.cpp and DSPMemoryMap.cpp, reduced to what the instruction
// handlers use and reaching the hardware registers through an Aot::View.
//
// aot/dll_shim: Core/DSP/DSPCore.h for the DSP's instruction handlers built into a game's library
// (tools/dsp_recomp.py --freestanding). SDSP and DSPCore here have only what the handlers use
// (Interpreter/*.inl), working on the program's DSP state through an Aot::View
// (aot/dsp_aot_view.h); each method is the program's own (DSPMemoryMap.cpp, DSPStacks.cpp) with
// the hardware registers reached through the view's functions.
#pragma once
#include "Common/CommonTypes.h"
#include "Core/DSP/DSPCoreDefs.h"
#include "aot/dsp_aot_view.h"

namespace DSP
{
// The hardware registers (data addresses 0xFxxx), for ReadDMEM / WriteDMEM below: calls into the
// program that recompiled code almost never makes (a mixing loop reads and writes data RAM). As
// plain calls inside every load and store they made the compiler save the DSP registers it
// holds in host registers around each one. Here they are out of line, marked cold, and keep
// all of the caller's registers themselves (clang's preserve_most), so a load or store costs
// the data-RAM path only.
#if defined(__clang__) && (defined(__x86_64__) || defined(__aarch64__))
#define AOT_COLD_CALL [[gnu::noinline, gnu::cold]] __attribute__((preserve_most))
#else
#define AOT_COLD_CALL [[gnu::noinline, gnu::cold]]
#endif
AOT_COLD_CALL static u16 AotReadIFX(Aot::View& v, u16 address)
{
    return v.read_ifx(v.sdsp, address);
}
AOT_COLD_CALL static void AotWriteIFX(Aot::View& v, u16 address, u16 value)
{
    v.write_ifx(v.sdsp, address, value);
}

struct SDSP
{
    // The registers and the pc are copies, written back when the run or step ends (the
    // destructor): a register held in the program's state through a pointer had to be loaded
    // again after every 16-bit store, the pc's at every instruction and every DRAM write
    // included (any u16 store may alias a u16 reached through a pointer), so each instruction
    // read and wrote the DSP's state in memory. Nothing outside the handlers reads them while a
    // run goes on: the hardware registers' functions (read_ifx/write_ifx) work on the
    // program's SDSP, not on these.
    explicit SDSP(Aot::View& view)
        : v(view), r(*view.r), pc(*view.pc), control_reg(*view.control_reg), reg_stack_ptrs(view.reg_stack_ptrs),
          reg_stacks(view.reg_stacks), iram(view.iram), dram(view.dram), irom(view.irom), coef(view.coef)
    {
    }
    ~SDSP()
    {
        *v.r = r;
        *v.pc = pc;
    }
    SDSP(const SDSP&) = delete;
    SDSP& operator=(const SDSP&) = delete;

    Aot::View& v;
    DSP_Regs r;
    u16 pc;
    u16& control_reg;
    u8* reg_stack_ptrs;
    u16 (*reg_stacks)[DSP_STACK_DEPTH];
    u16* iram;
    u16* dram;
    u16* irom;
    u16* coef;

    void SetSRFlag(u16 flag) { r.sr |= flag; }
    bool IsSRFlagSet(u16 flag) const { return (r.sr & flag) != 0; }

    // (DSPMemoryMap.cpp)
    u16 ReadIMEM(u16 address) const
    {
        switch (address >> 12)
        {
        case 0: return iram[address & DSP_IRAM_MASK];
        case 8: return irom[address & DSP_IROM_MASK];
        default: return 0;
        }
    }
    u16 ReadDMEM(u16 address)
    {
        if (__builtin_expect((address >> 12) == 0x0, 1)) return dram[address & DSP_DRAM_MASK];
        switch (address >> 12)
        {
        case 0x1: return coef[address & DSP_COEF_MASK];
        case 0xf: return AotReadIFX(v, address);
        default: return 0;
        }
    }
    void WriteDMEM(u16 address, u16 value)
    {
        if (__builtin_expect((address >> 12) == 0x0, 1))
        {
            dram[address & DSP_DRAM_MASK] = value;
            return;
        }
        if ((address >> 12) == 0xf) AotWriteIFX(v, address, value);
    }
    u16 PeekInstruction() const { return ReadIMEM(pc); }
    u16 FetchInstruction()
    {
        const u16 opc = PeekInstruction();
        pc++;
        return opc;
    }
    void SkipInstruction() { pc += v.insn_size(PeekInstruction()); }

    // (DSPStacks.cpp)
    void StoreStack(StackRegister stack_reg, u16 val)
    {
        const auto reg_index = static_cast<size_t>(stack_reg);
        reg_stack_ptrs[reg_index]++;
        reg_stack_ptrs[reg_index] &= DSP_STACK_MASK;
        reg_stacks[reg_index][reg_stack_ptrs[reg_index]] = r.st[reg_index];
        r.st[reg_index] = val;
    }
    u16 PopStack(StackRegister stack_reg)
    {
        const auto reg_index = static_cast<size_t>(stack_reg);
        const u16 val = r.st[reg_index];
        r.st[reg_index] = reg_stacks[reg_index][reg_stack_ptrs[reg_index]];
        reg_stack_ptrs[reg_index]--;
        reg_stack_ptrs[reg_index] &= DSP_STACK_MASK;
        return val;
    }
};

class DSPCore
{
public:
    explicit DSPCore(SDSP& dsp) : m_dsp(dsp) {}
    SDSP& DSPState() { return m_dsp; }
    const SDSP& DSPState() const { return m_dsp; }

private:
    SDSP& m_dsp;
};
}  // namespace DSP
