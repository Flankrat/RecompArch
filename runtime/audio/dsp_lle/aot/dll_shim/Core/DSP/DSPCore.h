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

// ("inline" is always_inline here: dsp_dll_interp.h. One of these called out of line would get
// the SDSP's address, and all of it would stay in memory)
struct SDSP
{
    // The registers and the pc are copies, written back when the run or step ends (the
    // destructor): a register held in the program's state through a pointer had to be loaded
    // again after every 16-bit store, the pc's at every instruction and every DRAM write
    // included (any u16 store may alias a u16 reached through a pointer), so each instruction
    // read and wrote the DSP's state in memory. Nothing outside the handlers reads them while a
    // run goes on: the hardware registers' functions (read_ifx/write_ifx) work on the
    // program's SDSP, not on these.
    inline explicit SDSP(Aot::View& view)
        : v(view), r(*view.r), pc(*view.pc), control_reg(*view.control_reg), reg_stack_ptrs(view.reg_stack_ptrs),
          reg_stacks(view.reg_stacks), iram(view.iram), dram(view.dram), irom(view.irom), coef(view.coef)
    {
    }
    inline ~SDSP()
    {
        FlushSRAll();
        *v.r = r;
        *v.pc = pc;
    }
    SDSP(const SDSP&) = delete;
    SDSP& operator=(const SDSP&) = delete;

    // ---- The status register's result bits, worked out only where something looks at them
    // (tools/dsp_recomp.py's blocks). Nearly every arithmetic instruction sets all six
    // (SR_CMP_MASK), and the next one sets them again before anything read them. So an
    // instruction only notes what they follow from (UpdateSR64 and the others in
    // DSPIntHelpers.inl): its result and first operand. A condition is answered from those
    // (IsSRFlagSet), and FlushSR writes the bits into r.sr: before an instruction that uses
    // the register itself, and where a run or a block ends. The kind of note is a constant at each place
    // in a block, so what isn't used costs nothing. The sticky overflow bit adds up over
    // instructions: sr_sticky's sign holds it, or-ed in by each, until FlushSR.
    enum : u8
    {
        SR_NOTED_NONE,    // r.sr's bits are right
        SR_NOTED_ADD,     // from a 64-bit sum: sr_result = sr_first + something
        SR_NOTED_SUB,     // from a difference: sr_result = sr_first - something
        SR_NOTED_VALUE,   // from a 64-bit value, the carry given (sr_carry)
        SR_NOTED_WORD     // from a 16-bit value (sr_result), over-32-bits given (sr_over)
    };
    u8 sr_noted = SR_NOTED_NONE;
    bool sr_carry = false, sr_over = false;
    s64 sr_result = 0, sr_first = 0;
    s64 sr_overflow = 0;   // (negative: the noted instruction overflowed)
    s64 sr_sticky = 0;     // (negative: one since the last FlushSR did)

    inline bool NotedFlag(u16 flag) const
    {
        const s64 res = sr_result;
        switch (flag)
        {
        case SR_CARRY:
            if (sr_noted == SR_NOTED_ADD) return static_cast<u64>(sr_first) > static_cast<u64>(res);
            if (sr_noted == SR_NOTED_SUB) return static_cast<u64>(sr_first) >= static_cast<u64>(res);
            return sr_carry;
        case SR_OVERFLOW: return sr_overflow < 0;
        case SR_ARITH_ZERO: return res == 0;
        case SR_SIGN: return res < 0;
        case SR_OVER_S32: return sr_noted == SR_NOTED_WORD ? sr_over : res != static_cast<s32>(res);
        default:   // SR_TOP2BITS: the top two bits of the middle word are equal
            return (((sr_noted == SR_NOTED_WORD ? res >> 14 : res >> 30) + 1) & 2) == 0;
        }
    }
    inline void FlushSR()
    {
        if (sr_noted != SR_NOTED_NONE)
        {
            r.sr = static_cast<u16>((r.sr & ~SR_CMP_MASK) | (NotedFlag(SR_CARRY) ? SR_CARRY : 0) |
                                    (NotedFlag(SR_OVERFLOW) ? SR_OVERFLOW : 0) | (NotedFlag(SR_ARITH_ZERO) ? SR_ARITH_ZERO : 0) |
                                    (NotedFlag(SR_SIGN) ? SR_SIGN : 0) | (NotedFlag(SR_OVER_S32) ? SR_OVER_S32 : 0) |
                                    (NotedFlag(SR_TOP2BITS) ? SR_TOP2BITS : 0));
            sr_noted = SR_NOTED_NONE;
        }
    }
    // (the sticky bit too: where r.sr itself is read, changed or left)
    inline void FlushSRAll()
    {
        FlushSR();
        r.sr |= static_cast<u16>((static_cast<u64>(sr_sticky) >> 63) * SR_OVERFLOW_STICKY);
        sr_sticky = 0;
    }

    // Whether an exception would be taken before the next instruction (SDSP::CheckExceptions):
    // one is pending, and it is the CPU's interrupt (7) or exceptions are enabled. One that is
    // masked just stays pending, for as long as the program likes: the run goes on.
    inline bool ExceptionDue() const { return Aot::ExceptionDue(*v.exceptions, r.sr); }

    // ---- The product register is four words that are added up when it is read. After a
    // multiplication its value is known as one number: kept here, while the block knows it.
    bool prod_known = false;
    s64 prod_value = 0;

    // ---- What tools/dsp_recomp.py knows about the instruction it runs: its second word (-1:
    // read from instruction memory), and the size of the instruction a loop or IF would skip
    int second_word = -1, skipped_size = 0;

    // ---- Set by an access to a hardware register: only there can an exception come up, and
    // only there does something happen that ends a run (leave): a DMA into instruction memory
    // (the run was made from the code before), a mail written or taken (who runs the DSP may be
    // waiting for it: Interpreter::RunPieces)
    bool hw_access = false, leave = false;
    // Set around an instruction whose addresses were just found to be in data memory
    bool data_only = false;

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

    inline void SetSRFlag(u16 flag) { r.sr |= flag; }
    inline bool IsSRFlagSet(u16 flag) const
    {
        if ((flag & SR_CMP_MASK) && sr_noted != SR_NOTED_NONE) return NotedFlag(flag);
        return (r.sr & flag) != 0;
    }

    // (DSPMemoryMap.cpp)
    inline u16 ReadIMEM(u16 address) const
    {
        switch (address >> 12)
        {
        case 0: return iram[address & DSP_IRAM_MASK];
        case 8: return irom[address & DSP_IROM_MASK];
        default: return 0;
        }
    }
    inline u16 ReadDMEM(u16 address)
    {
        if (data_only || __builtin_expect((address >> 12) == 0x0, 1)) return dram[address & DSP_DRAM_MASK];
        switch (address >> 12)
        {
        case 0x1: return coef[address & DSP_COEF_MASK];
        case 0xf:
            hw_access = true;
            if ((address & 0xff) == 0xff || (address & 0xff) == 0xfd) leave = true;   // (CMBL, DMBL: takes the mail)
            return AotReadIFX(v, address);
        default: return 0;
        }
    }
    inline void WriteDMEM(u16 address, u16 value)
    {
        if (data_only || __builtin_expect((address >> 12) == 0x0, 1))
        {
            dram[address & DSP_DRAM_MASK] = value;
            return;
        }
        if ((address >> 12) == 0xf)
        {
            hw_access = true;
            // (a length written to DSBL starts the DMA; DSCR bit 1: into instruction memory)
            if ((address & 0xff) == 0xcb && (v.read_ifx(v.sdsp, 0xffc9) & DSP_CR_IMEM)) leave = true;
            if ((address & 0xff) >= 0xfc) leave = true;   // (the mailboxes)
            AotWriteIFX(v, address, value);
        }
    }
    inline u16 PeekInstruction() const { return ReadIMEM(pc); }
    inline u16 FetchInstruction()
    {
        if (second_word >= 0)
        {
            pc++;
            return static_cast<u16>(second_word);
        }
        const u16 opc = PeekInstruction();
        pc++;
        return opc;
    }
    inline void SkipInstruction() { pc += skipped_size ? skipped_size : v.insn_size(PeekInstruction()); }

    // (DSPStacks.cpp)
    inline void StoreStack(StackRegister stack_reg, u16 val)
    {
        const auto reg_index = static_cast<size_t>(stack_reg);
        reg_stack_ptrs[reg_index]++;
        reg_stack_ptrs[reg_index] &= DSP_STACK_MASK;
        reg_stacks[reg_index][reg_stack_ptrs[reg_index]] = r.st[reg_index];
        r.st[reg_index] = val;
    }
    inline u16 PopStack(StackRegister stack_reg)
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
    inline explicit DSPCore(SDSP& dsp) : m_dsp(dsp) {}
    inline SDSP& DSPState() { return m_dsp; }
    inline const SDSP& DSPState() const { return m_dsp; }

private:
    SDSP& m_dsp;
};
}  // namespace DSP
