/******************************************************************************/
/* Mednafen Sega Saturn Emulation Module                                      */
/******************************************************************************/
/* scu_dsp_common.inc, scu_dsp_gen.cpp, scu_dsp_mvi.cpp, scu_dsp_jmp.cpp, scu_dsp_misc.cpp, scu.inc:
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
// Modified for RecompArch (Dec 2026): the Saturn's SCU DSP, taken from Mednafen 1.32.1, src/ss
// (mednafen-1.32.1.tar.xz, sha256 de7eb94ab66212ae7758376524368a8ab208234b33796625ca630547dbc83832).
// Changes:
//  - the five instruction files and the DSP parts of scu.inc are one header of inline functions
//    that take the instruction word as an argument. Called with a word read from program RAM they
//    are the interpreter; called with a constant (tools/scu_dsp.py's output) the compiler folds the
//    decoding away and they are the recompiled program. One text for both, so they can't disagree;
//  - no function-pointer tables, no global state: the DSP is an argument (two Saturns can
//    run in one process, for the link cable);
//  - the rest of the console is reached through ScuDspBus, not through Mednafen's memory arrays;
//  - the prefetched instruction remembers the slot it came from, so compiled code can follow it.
//
// WHAT IT IS: a small processor inside the SCU (the chip between the Saturn's CPUs and its other
// buses) that games use for 3D matrix work and sound decoding. 256 instruction words, four banks of
// 64 data words, one instruction every 2 console cycles. One instruction word can do an ALU step, a
// multiply and up to three moves at once. It always holds the NEXT instruction already fetched, so
// the instruction after a jump still runs.
#pragma once
#include <cstdint>

#if defined(_MSC_VER) && !defined(__clang__)
#define SCUDSP_INLINE __forceinline
#else
#define SCUDSP_INLINE inline __attribute__((always_inline))
#endif

namespace saturn {

struct ScuDsp;

// The buses the DSP's DMA reaches. `until` is the DSP's DMA clock (console cycles left, counting
// down): each access subtracts what it takes. The work RAM's cost is known (2) and charged here.
struct ScuDspBus
{
    void* user;
    uint32_t (*read32)(void* user, uint32_t addr, int32_t* until);              // A-bus, work RAM
    void (*write32)(void* user, uint32_t addr, uint32_t value, int32_t* until); // A-bus, work RAM
    uint16_t (*read16)(void* user, uint32_t addr, int32_t* until);              // B-bus, twice a word
    // (second: the lower half of a 32-bit word, which costs some chips less)
    void (*write16)(void* user, uint32_t addr, uint16_t value, bool second, int32_t* until);
    void (*end_irq)(void* user, bool active);                                   // the DSP-end interrupt line
};

// A program compiled ahead of time. `covered` has a bit for each slot it holds; `words` are the
// instructions it was made from, compared before it is used. run() executes from the DSP's state
// until the time is up, the DSP stops, or the next instruction isn't covered.
struct ScuDspProgram
{
    const char* name;
    uint32_t covered[8];
    const uint32_t* words; // 256
    void (*run)(ScuDsp& d);
};

struct ScuDsp
{
    enum : uint32_t { kPaused = 0x80000000u, kExecute = 1u };
    enum : int16_t { kNoSlot = -1 };

    // Program and data
    uint32_t prog[256];
    uint32_t data[4][64];
    uint8_t ct[4];           // where each data bank is read and written (6 bits)
    uint64_t ac, p;          // 48 bits; the upper 16 may hold rubbish
    uint32_t rx, ry;
    uint32_t ra0, wa0;       // DMA addresses, in 32-bit words
    uint16_t lop;            // 12 bits
    uint8_t top, pc, ra;     // ra: the CPUs' data RAM address
    bool z, s, c, v, end;

    // The instruction already fetched
    uint32_t next;
    int16_t next_slot;       // where it came from, kNoSlot after a flush (then it is a NOP)
    bool next_looped;        // it runs under LPS

    // Running
    uint32_t state;          // kPaused | kExecute
    int32_t cycles;          // console cycles left to spend
    int32_t t0_until;        // DMA busy while this is below `cycles`
    uint32_t pram_buf[256];  // a DMA into program RAM, applied at the next MVI to PC/RA0/WA0 or END
    uint32_t pram_count;

    ScuDspBus bus;
    const ScuDspProgram* active; // compiled code for what is in program RAM, or null
    uint64_t n_compiled, n_interpreted; // instructions run each way (for the native report)

    bool Running() const { return state == kExecute; }
};

void ScuDspReset(ScuDsp& d, bool power_on);
// Lets `elapsed` console cycles pass.
void ScuDspRun(ScuDsp& d, int32_t elapsed);
// The CPUs' four ports: 0x80 control, 0x84 program data, 0x88 data address, 0x8C data.
void ScuDspWrite(ScuDsp& d, uint32_t port, uint32_t value);
uint32_t ScuDspRead(ScuDsp& d, uint32_t port);
// Which programs exist. The table must outlive its use.
void ScuDspSetPrograms(const ScuDspProgram* const* programs, unsigned count);

// ---- the instructions --------------------------------------------------------------------------

namespace scudsp {

enum { kEndCycles = 1000000 };
constexpr uint64_t kMask48 = 0xFFFFFFFFFFFFull;

SCUDSP_INLINE void AddCt(ScuDsp& d, unsigned bank, unsigned n) { d.ct[bank] = (d.ct[bank] + n) & 0x3F; }

// Fetches the instruction after the one that starts now.
SCUDSP_INLINE void Fetch(ScuDsp& d, bool looped)
{
    if (!looped || !d.lop)
    {
        d.next = d.prog[d.pc];
        d.next_slot = d.pc;
        d.next_looped = false;
        d.pc++;
    }
    if (looped)
        d.lop = (d.lop - 1) & 0x0FFF;
}

SCUDSP_INLINE void Flush(ScuDsp& d)
{
    d.next = 0;
    d.next_slot = ScuDsp::kNoSlot;
    d.next_looped = false;
}

SCUDSP_INLINE bool Condition(const ScuDsp& d, unsigned cond)
{
    if (!(cond & 0x40))
        return true;
    bool hit = false;
    if (cond & 1) hit |= d.z;
    if (cond & 2) hit |= d.s;
    if (cond & 4) hit |= d.c;
    if (cond & 8) hit |= d.t0_until < d.cycles;
    return hit == bool(cond & 0x20);
}

void FinishProgramDma(ScuDsp& d); // scu_dsp.cpp

SCUDSP_INLINE void Flags32(ScuDsp& d, uint32_t r, bool carry)
{
    d.c = carry;
    d.s = r >> 31;
    d.z = !r;
}

// The ALU step: works on AC and P, the result goes to the moves and (if asked) back to AC.
SCUDSP_INLINE uint64_t Alu(ScuDsp& d, unsigned op)
{
    const uint64_t a = d.ac;
    const uint32_t l = uint32_t(a), pl = uint32_t(d.p);
    uint32_t r;
    switch (op)
    {
    case 0x1: r = l & pl; Flags32(d, r, false); break;
    case 0x2: r = l | pl; Flags32(d, r, false); break;
    case 0x3: r = l ^ pl; Flags32(d, r, false); break;
    case 0x4: r = l + pl; d.v |= (~(l ^ pl) & (l ^ r)) >> 31; Flags32(d, r, r < l); break;
    case 0x5: r = l - pl; d.v |= ((l ^ pl) & (l ^ r)) >> 31; Flags32(d, r, l < pl); break;
    case 0x6: // AD2: all 48 bits
    {
        const uint64_t t = (a & kMask48) + (d.p & kMask48);
        d.v |= ((~(a ^ d.p) & (a ^ t)) >> 47) & 1;
        d.c = (t >> 48) & 1;
        d.s = (t >> 47) & 1;
        d.z = !(t & kMask48);
        return t;
    }
    case 0x8: r = uint32_t(int32_t(l) >> 1); Flags32(d, r, l & 1); break;
    case 0x9: r = l >> 1 | l << 31; Flags32(d, r, l & 1); break;
    case 0xA: r = l << 1; Flags32(d, r, l >> 31); break;
    case 0xB: r = l << 1 | l >> 31; Flags32(d, r, l >> 31); break;
    case 0xF: r = l << 8 | l >> 24; Flags32(d, r, (l >> 24) & 1); break;
    default: return a;
    }
    return (a & ~uint64_t(0xFFFFFFFF)) | r;
}

// ALU, X-bus, Y-bus and D1-bus in one word. A data bank read by any bus this cycle can't be
// written by the D1-bus, and each bank's counter moves on by at most one.
SCUDSP_INLINE void General(ScuDsp& d, uint32_t w, bool looped)
{
    const unsigned x = (w >> 23) & 7, y = (w >> 17) & 7, d1 = (w >> 12) & 3;
    const uint64_t alu = Alu(d, (w >> 26) & 0xF);
    unsigned read = 0, step = 0; // banks read, banks to advance

    if ((x & 3) == 2)
        d.p = uint64_t(int64_t(int32_t(d.rx)) * int32_t(d.ry));
    if (x >= 3)
    {
        const unsigned b = (w >> 20) & 3;
        const uint32_t val = d.data[b][d.ct[b]];
        read |= 1u << b;
        step |= ((w >> 22) & 1) << b;
        if ((x & 3) == 3) d.p = uint64_t(int64_t(int32_t(val)));
        if (x & 4) d.rx = val;
    }

    if ((y & 3) == 1) d.ac = 0;
    else if ((y & 3) == 2) d.ac = alu;
    if (y >= 3)
    {
        const unsigned b = (w >> 14) & 3;
        const uint32_t val = d.data[b][d.ct[b]];
        read |= 1u << b;
        step |= ((w >> 16) & 1) << b;
        if ((y & 3) == 3) d.ac = uint64_t(int64_t(int32_t(val)));
        if (y & 4) d.ry = val;
    }

    if (d1 & 1)
    {
        const unsigned dst = (w >> 8) & 0xF;
        uint32_t val = uint32_t(int32_t(int8_t(w)));
        if (d1 & 2)
        {
            const unsigned src = w & 0xF, b = src & 3;
            if (src < 8)
            {
                val = d.data[b][d.ct[b]];
                read |= 1u << b;
                if ((src & 4) && dst != b) step |= 1u << b;
            }
            else if (src == 0x9) val = uint32_t(alu);
            else if (src == 0xA) val = uint32_t(alu >> 16);
            else val = 0xFFFFFFFF;
        }
        switch (dst)
        {
        case 0x0: case 0x1: case 0x2: case 0x3:
            if (!(read & (1u << dst)))
            {
                d.data[dst][d.ct[dst]] = val;
                step |= 1u << dst;
            }
            break;
        case 0x4: d.rx = val; break;
        case 0x5: d.p = uint64_t(int64_t(int32_t(val))); break;
        case 0x6: d.ra0 = val; break;
        case 0x7: d.wa0 = val; break;
        case 0xA: if (!looped || d.lop == 0x0FFF) d.lop = val & 0x0FFF; break;
        case 0xB: d.top = uint8_t(val); break;
        case 0xC: case 0xD: case 0xE: case 0xF:
            d.ct[dst & 3] = val & 0x3F;
            step &= ~(1u << (dst & 3));
            break;
        default: break;
        }
    }
    for (unsigned b = 0; b < 4; b++)
        if (step & (1u << b)) AddCt(d, b, 1);
}

SCUDSP_INLINE void LoadImmediate(ScuDsp& d, uint32_t w, bool looped)
{
    const unsigned dst = (w >> 26) & 0xF, cond = (w >> 19) & 0x7F;
    const uint32_t val = (cond & 0x40) ? uint32_t(int32_t(w << 13) >> 13) : uint32_t(int32_t(w << 7) >> 7);
    if (!Condition(d, cond))
        return;
    if (d.pram_count && (dst == 0x6 || dst == 0x7))
    {
        d.pc--;
        FinishProgramDma(d);
    }
    switch (dst)
    {
    case 0x0: case 0x1: case 0x2: case 0x3:
        d.data[dst][d.ct[dst]] = val;
        AddCt(d, dst, 1);
        break;
    case 0x4: d.rx = val; break;
    case 0x5: d.p = uint64_t(int64_t(int32_t(val))); break;
    case 0x6: d.ra0 = val; break;
    case 0x7: d.wa0 = val; break;
    case 0xA: if (!looped || d.lop == 0x0FFF) d.lop = val & 0x0FFF; break;
    case 0xC: // PC: a call; TOP keeps the way back
        d.top = d.pc - 1;
        d.pc = uint8_t(val);
        if (d.pram_count) FinishProgramDma(d);
        break;
    default: break;
    }
}

// Which bus an address belongs to: 0 A-bus, 1 B-bus, 2 work RAM, -1 none.
SCUDSP_INLINE int BusOf(uint32_t a)
{
    if (a >= 0x02000000 && a <= 0x058FFFFF) return 0;
    if (a >= 0x05A00000 && a <= 0x05FBFFFF) return 1;
    return a >= 0x06000000 ? 2 : -1;
}

inline void Dma(ScuDsp& d, uint32_t w)
{
    const unsigned mode = (w >> 15) & 7, ram = (w >> 8) & 7, bank = ram & 3;
    const bool hold = w & 0x4000, to_bus = w & 0x1000;
    if (d.t0_until < d.cycles) // the DMA before this one must finish first
        d.cycles = d.t0_until & ~1;
    d.t0_until = d.cycles;

    uint8_t count = uint8_t(w); // 0 = 256
    if (w & 0x2000)
    {
        count = uint8_t(d.data[w & 3][d.ct[w & 3]]);
        AddCt(d, w & 3, (w >> 2) & 1);
    }

    if (to_bus)
    {
        const uint32_t add = (1u << mode) & ~1u;
        uint32_t addr = (d.wa0 << 2) & 0x07FFFFFF;
        const int bus = BusOf(addr);
        if (bus < 0) return;
        do
        {
            uint32_t val = 0xFFFFFFFF;
            if (!(ram & 4))
            {
                val = d.data[bank][d.ct[bank]];
                AddCt(d, bank, 1);
            }
            if (bus == 1)
            {
                d.bus.write16(d.bus.user, addr, uint16_t(val >> 16), false, &d.t0_until);
                addr += add;
                d.bus.write16(d.bus.user, addr, uint16_t(val), true, &d.t0_until);
            }
            else
            {
                d.bus.write32(d.bus.user, bus == 2 ? addr & ~3u : addr, val, &d.t0_until);
                if (bus == 2) d.t0_until -= 2;
            }
            addr += add;
        } while (--count);
        if (!hold) d.wa0 = (addr + 2) >> 2;
        return;
    }

    const uint32_t add = (1u << (mode & 2)) & ~1u;
    uint32_t addr = (d.ra0 << 2) & 0x07FFFFFF;
    const int bus = BusOf(addr);
    if (bus < 0) return;
    d.pram_count = 0;
    do
    {
        uint32_t val;
        if (bus == 1)
        {
            val = uint32_t(d.bus.read16(d.bus.user, addr, &d.t0_until)) << 16;
            val |= d.bus.read16(d.bus.user, addr | 2, &d.t0_until);
            addr += 4;
        }
        else
        {
            val = d.bus.read32(d.bus.user, addr, &d.t0_until);
            if (bus == 2) d.t0_until -= 2;
            addr += add;
        }
        if (!(ram & 4))
        {
            d.data[bank][d.ct[bank]] = val;
            AddCt(d, bank, 1);
        }
        else if (ram == 4)
            d.pram_buf[d.pram_count++ & 0xFF] = val;
    } while (--count);
    if (!hold) d.ra0 = addr >> 2;
}

SCUDSP_INLINE void Control(ScuDsp& d, unsigned op)
{
    switch (op)
    {
    case 0: // BTM: back to TOP while LOP lasts
        if (d.lop) d.pc = d.top;
        d.lop = (d.lop - 1) & 0x0FFF;
        break;
    case 1: // LPS: the instruction after this one repeats
        d.next_looped = true;
        break;
    default: // END, ENDI
        if (op == 3)
        {
            d.end = true;
            d.bus.end_irq(d.bus.user, true);
        }
        if (d.pram_count)
            FinishProgramDma(d);
        else
        {
            d.state &= ~ScuDsp::kExecute;
            d.cycles -= kEndCycles; // leaves the run loop; ScuDspRun puts it back
        }
        break;
    }
}

// Runs one instruction. Returns whether there is time for another.
SCUDSP_INLINE bool Step(ScuDsp& d, uint32_t w, bool looped)
{
    Fetch(d, looped);
    switch (w >> 28)
    {
    case 0x0: case 0x1: case 0x2: case 0x3: General(d, w, looped); break;
    case 0x8: case 0x9: case 0xA: case 0xB: LoadImmediate(d, w, looped); break;
    case 0xC: Dma(d, w); break;
    case 0xD: if (Condition(d, (w >> 19) & 0x7F)) d.pc = uint8_t(w); break;
    case 0xE: case 0xF: Control(d, (w >> 27) & 3); break;
    default: break; // 4-7: nothing, but the time passes
    }
    d.cycles -= 2;
    return d.cycles > 0 && d.Running();
}

} // namespace scudsp
} // namespace saturn
