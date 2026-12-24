// SPDX-License-Identifier: GPL-3.0-or-later
// dc_aica.h: the sound chip's registers (stage S1): the reset of its processor, three timers, and the
// interrupts to its processor (the fast interrupt) and to the main processor. Voices and the effects
// program come later (S3, S5); until then their registers only remember what was written.
//
// The registers are 16 bits wide, one in the low half of every 32-bit word, at 00700000 for the main
// processor and at 00800000 for the sound processor (same offsets). Offsets, bits and behaviour from MAME
// (github.com/mamedev/mame a9ce991f: src/devices/sound/aica.cpp, BSD-3-Clause, ElSemi, Deunan Knute,
// R. Belmont; src/mame/sega/dc.cpp, LGPL-2.1-or-later, Samuele Zannoli, R. Belmont, ElSemi, David Haywood,
// Angelo Salese, Olivier Galibert, MetalliC; dccons.cpp, LGPL-2.1-or-later, Angelo Salese, R. Belmont: the
// reset word at 2C00 and the clock). Facts only; no code of MAME's is here.
//   2890/2894/2898  timers A, B, C: bits 0-7 the count, bits 8-10 how many samples a step takes (1 << n)
//   289C/28A0/28A4  to the sound processor: enabled, pending, clear      bits: 5 = the main processor asked,
//   28A8/28AC/28B0  the level bits 0, 1, 2 of each source (8 and up use bit 7's)   6, 7, 8 = timer A, B, C
//   28B4/28B8/28BC  to the main processor: enabled, pending, clear       5 = the sound processor asked
//   2C00            bit 0: the sound processor is held in reset (1 after power on)
//   2D00            the level of the fast interrupt now asked for (read); 2D04 bit 0: done with it (write)
// Choices of ours where the sources don't say (DREAMCAST-DESIGN.md, S1):
//   - a timer that overflows starts again from 0 and keeps counting (MAME's stops at FF until written);
//   - its interrupt comes when the count goes from FF to 00, 256 - v steps after v was written (MAME's when the
//     count reaches FF, one step earlier);
//   - the fast interrupt is raised whenever something new is pending and enabled (a timer, a write of bit 5,
//     a write of the enables), with the level of the lowest such source; a write of 1 to 2D04 lowers it and looks
//     again, so a second source still pending and enabled asks at once (MAME only lowers it; a chip whose line
//     follows its pending sources would ask again; KallistiOS's driver clears its source before writing 2D04);
//     a driver that writes 2D04 first gets one more entry for the same source, because a clear (28A4) doesn't lower
//     the line; one that never clears is entered without end. (A chip whose line follows its pending sources would
//     drop the line on the clear, so it wouldn't give the extra entry. If music or timing runs double, look here.)
#pragma once
#include <cstdint>

struct DcAica
{
    uint32_t regs[0x8000 / 4] = {};     // 0000-7FFF as last written
    uint32_t steps_left[3] = {};        // samples until each timer counts again
    uint32_t sci_pending = 0, mci_pending = 0;
    bool fiq = false;                   // the line to the sound processor
    uint32_t level = 0;                 // what 2D00 reads
    bool held = true;                   // 2C00 bit 0
    bool released = false;              // the main processor just let the sound processor go: the machine restarts it

    void Reset();
    uint32_t Read(uint32_t offset, int size);                   // offset 0000-7FFF; the bytes as the access sees them
    void Write(uint32_t offset, uint32_t v, int size, bool from_sound_cpu);
    void Sample();                      // one sample (1 / 44,100 s) has passed: the timers count
    bool MainLine() const { return (mci_pending & Reg(0x28B4)) != 0; }      // the interrupt to the main processor
    uint32_t Reg(uint32_t offset) const { return regs[offset / 4] & 0xFFFF; }

private:
    void Check();                       // something may have become pending: the fast interrupt
};
