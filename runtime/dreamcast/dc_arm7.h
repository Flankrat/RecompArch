// SPDX-License-Identifier: GPL-3.0-or-later
// dc_arm7.h: the sound chip's own processor, an ARM7DI, interpreted one instruction at a time.
//
// What it is: ARMv3 in 32-bit mode. ARM instructions only (no Thumb, no BX), no halfword loads and no long
// multiply (MAME src/mame/sega/dccons.cpp a9ce991f: "ARM7DI @ 2.8223 MHz (no T or M extensions)"; a fact).
// Those words, and coprocessor instructions, take the undefined-instruction exception, as on the chip.
// Its memory: the 2 MB of sound memory from 0 (seen again up to 7FFFFF) and the sound chip's registers
// from 800000. Everything else goes to io_read / io_write as well, and the machine answers it.
//
// What every instruction does is the same as what tools/arm/semantics.py writes for it (the shared ARM table, with
// arch V4: PC + 12 where a register shift or a store reads it, a word load from an odd address turns the word,
// STM stores the moved base unless the base comes first, LDM keeps a loaded base). The arithmetic is
// runtime/arm/arm_ops.h's. tools/tests/test_dc_arm7.py compiles the table's C for random instructions and
// compares it with this, word by word, and replays the table's recorded ARMv4T cases (Unicorn).
// What the table leaves to a console is here: the modes and their banked registers, the saved status words,
// exceptions and the fast interrupt, LDM/STM with ^ and an empty list, MRS of the saved word.
// Known looseness, harmless for real sound drivers: mode 1F (System, ARMv4) is accepted, and the flag byte keeps
// bit 27 (Q, ARMv5) when written; the multiply's cycle count is the ARM7TDMI's (1 to 4 extra), the ARM7DI's older
// multiplier may take up to 16 (timing only, the same compiled or interpreted).
// Written from the ARM Architecture Reference Manual (ARM DDI 0100). No emulator's code.
#pragma once
#include <cstdint>

#include "arm/arm_state.h"

enum : uint32_t { ARM7_USR = 0x10, ARM7_FIQ = 0x11, ARM7_IRQ = 0x12, ARM7_SVC = 0x13, ARM7_ABT = 0x17, ARM7_UND = 0x1B, ARM7_SYS = 0x1F };

struct DcArm7
{
    ArmCtx c{};                     // r0-r15 of the mode it is in, N Z C V (Q and GE are only kept, as the table does)
                                    // r15 is the address of the next instruction; an instruction reads its own + 8
    uint32_t mode = ARM7_SVC;
    bool irq_off = true, fiq_off = true;    // the I and F bits
    uint32_t banked[6][2] = {};     // r13 and r14 of the modes not running: user/system, FIQ, IRQ, supervisor, abort, undefined
    uint32_t spsr[6] = {};          // the saved status word of each mode that has one (0: user/system has none)
    uint32_t other_r8[5] = {};      // r8-r12 of the other side: the user's while in FIQ mode, FIQ's otherwise
    bool fiq = false;               // the sound chip holds the fast interrupt line
    uint64_t cycles = 0;            // done since Reset, in the processor's clock
    uint64_t undefined = 0, swis = 0;       // counted for reports
    uint64_t strays = 0;            // accesses the machine had no answer for (the machine counts them)
    uint8_t* ram = nullptr;         // the 2 MB of sound memory
    void* bus = nullptr;
    uint32_t (*io_read)(void* bus, uint32_t a, int size) = nullptr;     // addresses from 800000 on; aligned to their size
    void (*io_write)(void* bus, uint32_t a, uint32_t v, int size) = nullptr;

    void Reset();                   // as the reset line lets go: supervisor mode, both interrupts off, from address 0
    unsigned Step();                // one instruction, or the entry into the fast interrupt: the cycles it took
    uint32_t Cpsr() const;
    void SetCpsr(uint32_t value, uint32_t mask);    // as MSR: the flags always, the control byte only outside user mode
    uint32_t Load(uint32_t a, int size);            // a is a multiple of size
    void Store(uint32_t a, uint32_t v, int size);

private:
    static int Bank(uint32_t mode);
    void SwitchMode(uint32_t to);
    void Enter(uint32_t vector, uint32_t to, uint32_t lr);
    void ReturnFromException();     // the saved word back, as MOVS pc,... and LDM ...^ with pc do it
    uint32_t& UserReg(int n);       // a register as user mode sees it (STM ^, LDM ^ without pc)
    unsigned Data(uint32_t w, uint32_t pc);
    unsigned Single(uint32_t w, uint32_t pc);
    unsigned Block(uint32_t w, uint32_t pc);
    unsigned Undefined(uint32_t pc);
};
