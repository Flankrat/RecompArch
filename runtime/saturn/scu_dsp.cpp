/* scu.inc - SCU Emulation
**  Copyright (C) 2015-2021 Mednafen Team
**
** This program is free software; you can redistribute it and/or
** modify it under the terms of the GNU General Public License
** as published by the Free Software Foundation; either version 2
** of the License, or (at your option) any later version.
**
** This program is distributed in the hope that it will be useful,
** but WITHOUT ANY WARRANTY; without even the implied warranty of
** MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
** GNU General Public License for more details.
**
** You should have received a copy of the GNU General Public License
** along with this program; if not, write to the Free Software Foundation, Inc.,
** 51 Franklin Street, Fifth Floor, Boston, MA  02110-1301, USA.
*/
// SPDX-License-Identifier: GPL-2.0-or-later
//
// Modified for RecompArch (Dec 2026): the SCU DSP's run loop, reset and CPU ports, from Mednafen's
// scu.inc (see scu_dsp.h for the version and what changed). New here: finding a compiled program for
// what is in program RAM, and handing over between it and the interpreter at any instruction.
#include "scu_dsp.h"

#include <cstring>

namespace saturn {
namespace {

enum { kMaxSlice = 64 }; // Mednafen's DSP_UpdateTimingGran: time the DSP may save up

const ScuDspProgram* const* g_programs;
unsigned g_program_count;

bool Covers(const ScuDspProgram& p, unsigned slot) { return p.covered[slot >> 5] >> (slot & 31) & 1; }

// Compiled code is used only when every word it was made from is in program RAM: games load
// different programs over each other, so an address says nothing.
const ScuDspProgram* Find(const ScuDsp& d)
{
    for (unsigned i = 0; i < g_program_count; i++)
    {
        const ScuDspProgram& p = *g_programs[i];
        if (!Covers(p, d.pc))
            continue;
        unsigned slot = 0;
        while (slot < 256 && (!Covers(p, slot) || p.words[slot] == d.prog[slot]))
            slot++;
        if (slot == 256)
            return &p;
    }
    return nullptr;
}

// Runs until the time is up or the DSP stops. Compiled code leaves early at an instruction it
// doesn't hold; one interpreted step then moves on.
void Execute(ScuDsp& d)
{
    while (d.cycles > 0 && d.Running())
    {
        if (d.active && d.next_slot >= 0 && Covers(*d.active, unsigned(d.next_slot)))
        {
            const uint64_t before = d.n_compiled;
            d.active->run(d);
            if (d.n_compiled != before)
                continue;
        }
        d.n_interpreted++;
        scudsp::Step(d, d.next, d.next_looped);
    }
}

} // namespace

// A DMA into program RAM lands: the words go in from PC on, and the program goes on at TOP.
void scudsp::FinishProgramDma(ScuDsp& d)
{
    if (d.t0_until < d.cycles)
        d.cycles = d.t0_until & ~1;
    d.t0_until = d.cycles;
    for (uint32_t i = 0; i < d.pram_count; i++)
        d.prog[d.pc++] = d.pram_buf[i & 0xFF];
    d.pram_count = 0;
    d.pc = d.top;
    Flush(d);
    d.active = Find(d);
}

void ScuDspSetPrograms(const ScuDspProgram* const* programs, unsigned count)
{
    g_programs = programs;
    g_program_count = count;
}

void ScuDspReset(ScuDsp& d, bool power_on)
{
    const ScuDspBus bus = d.bus;
    if (power_on)
    {
        std::memset(&d, 0, sizeof d);
        d.bus = bus;
    }
    d.state = 0;
    d.t0_until = 0x10000000;
    d.cycles = 0;
    d.pc = d.ra = d.top = 0;
    d.lop = 0;
    d.z = d.s = d.v = d.c = d.end = false;
    d.ac = d.p = 0;
    d.rx = d.ry = d.ra0 = d.wa0 = 0;
    std::memset(d.ct, 0, sizeof d.ct);
    std::memset(d.pram_buf, 0, sizeof d.pram_buf);
    d.pram_count = 0;
    d.active = nullptr;
    scudsp::Flush(d);
    d.bus.end_irq(d.bus.user, false);
}

void ScuDspRun(ScuDsp& d, int32_t elapsed)
{
    d.t0_until += elapsed;
    if (d.t0_until > 0x10000000)
        d.t0_until = 0x10000000;
    d.cycles += elapsed;
    if (d.cycles > kMaxSlice)
        d.cycles = kMaxSlice;
    if (!d.Running())
        return;
    Execute(d);
    if (!d.Running())
        d.cycles += scudsp::kEndCycles;
}

void ScuDspWrite(ScuDsp& d, uint32_t port, uint32_t value)
{
    switch (port & 0xFC)
    {
    case 0x80:
        if (value & (1u << 25))
            d.state |= ScuDsp::kPaused;
        else if (value & (1u << 26))
            d.state &= ~ScuDsp::kPaused;
        else
        {
            if (value & (1u << 16))
                d.state |= ScuDsp::kExecute;
            else if (d.state & ScuDsp::kExecute)
            {
                d.state &= ~ScuDsp::kExecute;
                if (d.cycles < 0) d.cycles = 0;
                if (d.t0_until < 0) d.t0_until = 0;
            }
            if ((value & (1u << 17)) && d.state == 0) // one step
            {
                d.n_interpreted++;
                scudsp::Step(d, d.next, d.next_looped);
                d.cycles += 2; // a step by hand takes no time
                if (d.cycles < -(scudsp::kEndCycles / 2))
                    d.cycles += scudsp::kEndCycles;
            }
        }
        if (value & (1u << 15))
        {
            d.pc = uint8_t(value);
            scudsp::Flush(d);
            d.pram_count = 0;
        }
        if (d.Running() && !d.active)
            d.active = Find(d);
        break;
    case 0x84:
        if (!d.Running())
        {
            d.prog[d.pc++] = value;
            d.active = nullptr;
        }
        break;
    case 0x88:
        d.ra = uint8_t(value);
        break;
    case 0x8C:
        if (!d.Running())
        {
            d.data[d.ra >> 6][d.ra & 0x3F] = value;
            d.ra++;
        }
        break;
    default:
        break;
    }
}

uint32_t ScuDspRead(ScuDsp& d, uint32_t port)
{
    if ((port & 0xFC) == 0x80)
    {
        const uint32_t r = d.pc | uint32_t(d.t0_until < d.cycles) << 23 | uint32_t(d.s) << 22 | uint32_t(d.z) << 21 |
                           uint32_t(d.c) << 20 | uint32_t(d.v) << 19 | uint32_t(d.end) << 18 |
                           uint32_t(d.Running()) << 16;
        d.v = false;
        d.end = false;
        d.bus.end_irq(d.bus.user, false);
        return r;
    }
    if ((port & 0xFC) == 0x8C && !d.Running())
    {
        const uint32_t r = d.data[d.ra >> 6][d.ra & 0x3F];
        d.ra++;
        return r;
    }
    return 0xFFFFFFFF;
}

} // namespace saturn
