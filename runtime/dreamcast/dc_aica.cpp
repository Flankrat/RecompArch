// SPDX-License-Identifier: GPL-3.0-or-later
// dc_aica.cpp: the sound chip's registers (dc_aica.h; sources named there)
#include "dreamcast/dc_aica.h"

#include <cstring>

namespace
{
enum : uint32_t { TIMA = 0x2890, SCIEB = 0x289C, SCIPD = 0x28A0, SCIRE = 0x28A4, SCILV0 = 0x28A8, MCIEB = 0x28B4, MCIPD = 0x28B8,
                  MCIRE = 0x28BC, ARMRST = 0x2C00, IRQL = 0x2D00, IRQR = 0x2D04, MONITOR = 0x2810, POSITION = 0x2814 };
constexpr uint32_t SOURCES = 0x7FF;     // eleven sources
constexpr uint32_t ASKED = 0x20;        // bit 5: the other processor asks
}

void DcAica::Reset()
{
    std::memset(regs, 0, sizeof regs);
    for (uint32_t& s : steps_left) s = 1;
    sci_pending = mci_pending = 0;
    fiq = false, level = 0;
    held = true, released = false;
    for (DcVoice& v : voice) v = DcVoice{};
    std::memset(sound, 0, sizeof sound);
    made = 0;
    regs[ARMRST / 4] = 1;
}

uint32_t DcAica::Read(uint32_t offset, int size)
{
    const uint32_t at = offset & ~3u;
    uint32_t word = regs[at / 4];
    switch (at)
    {
    case SCIPD: word = sci_pending; break;
    case MCIPD: word = mci_pending; break;
    case SCIRE: case MCIRE: word = 0; break;
    case IRQL: word = level; break;
    case MONITOR: word = Monitor(); break;
    case POSITION: word = Position(); break;
    default:
        if (at >= 0x2800 && at < 0x2D08) word &= 0xFFFF;      // the common registers have no upper half
        break;
    }
    word >>= (offset & 3) * 8;
    return size == 4 ? word : word & ((1u << size * 8) - 1);
}

void DcAica::Write(uint32_t offset, uint32_t v, int size, bool from_sound_cpu)
{
    const uint32_t at = offset & ~3u, shift = (offset & 3) * 8;
    const uint32_t mask = (size == 4 ? 0xFFFFFFFFu : (1u << size * 8) - 1) << shift;
    const uint32_t old = regs[at / 4], word = (old & ~mask) | (v << shift & mask);
    if (at == ARMRST && from_sound_cpu) return;     // (only the main processor holds and lets go)
    regs[at / 4] = word;
    const uint32_t low = word & 0xFFFF;
    if (at < 0x2000 && (at & 0x7F) == 0)            // a voice's first register: bit 15 (every voice's bit 14 now) does its work and is gone
    {
        regs[at / 4] &= ~0x8000u;
        if (word & 0x8000) KeysNow();
        return;
    }
    switch (at)
    {
    case TIMA: case TIMA + 4: case TIMA + 8:        // a new count and speed: the next step is a whole step away
        steps_left[(at - TIMA) / 4] = 1u << (low >> 8 & 7);
        break;
    case SCIEB: Check(); break;
    case SCIPD:
        if (low & ASKED) sci_pending |= ASKED, Check();
        break;
    case SCIRE: sci_pending &= ~low; break;
    case MCIPD:
        if (low & ASKED) mci_pending |= ASKED;
        break;
    case MCIRE: mci_pending &= ~low; break;
    case IRQR:
        if (low & 1) fiq = false, Check();          // done: a source still pending and enabled asks again at once
        break;
    case ARMRST:
        if (held && !(low & 1)) released = true;
        held = low & 1;
        break;
    default: break;
    }
}

void DcAica::Sample()
{
    Voices();
    bool any = false;
    for (int i = 0; i < 3; i++)
    {
        if (--steps_left[i]) continue;
        uint32_t& r = regs[(TIMA + 4 * uint32_t(i)) / 4];
        steps_left[i] = 1u << (r >> 8 & 7);
        const uint32_t count = (r + 1) & 0xFF;
        r = (r & ~0xFFu) | count;
        if (count == 0)                             // from FF to 0: pending for both processors
        {
            sci_pending |= 0x40u << i, mci_pending |= 0x40u << i;
            any = true;
        }
    }
    if (any) Check();
}

void DcAica::Check()
{
    const uint32_t ready = sci_pending & Reg(SCIEB) & SOURCES;
    if (!ready) return;
    uint32_t source = 0;
    while (!(ready >> source & 1)) source++;
    const uint32_t bit = source < 7 ? source : 7;   // sources from 8 on share bit 7's level
    level = 0;
    for (uint32_t k = 0; k < 3; k++) level |= (Reg(SCILV0 + 4 * k) >> bit & 1) << k;
    fiq = true;
}
