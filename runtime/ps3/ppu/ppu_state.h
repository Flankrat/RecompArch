// SPDX-License-Identifier: GPL-3.0-or-later
// ppu_state.h: one hardware thread of the PlayStation 3's main processor (PPU), as the translated
// code and the interpreter see it.
#pragma once

#include <cstddef>
#include <cstdint>

#if defined(__BYTE_ORDER__) && __BYTE_ORDER__ != __ORDER_LITTLE_ENDIAN__
#error "the PPU code counts on a little-endian machine (every PC and phone is one)"
#endif

namespace ps3
{
// A vector register. The console numbers its parts from the left, this machine from the right, so
// the whole register is kept back to front: every part is then an ordinary number here, a load or store
// is one byte swap, and instructions that treat all parts alike needn't care about the order. Where it
// matters, code uses the functions below, which count from the left as the manuals do.
union Vec
{
    uint8_t b[16];
    int8_t sb[16];
    uint16_t h[8];
    int16_t sh[8];
    uint32_t w[4];
    int32_t sw[4];
    float f[4];
    uint64_t d[2];
    unsigned __int128 q;

    uint8_t& byte(int i) { return b[15 - i]; }
    uint16_t& half(int i) { return h[7 - i]; }
    uint32_t& word(int i) { return w[3 - i]; }
    uint8_t byte(int i) const { return b[15 - i]; }
    uint16_t half(int i) const { return h[7 - i]; }
    uint32_t word(int i) const { return w[3 - i]; }
};

union Fpr
{
    double d;
    uint64_t u;
};

// The four bits of a condition field
constexpr uint8_t kLess = 8, kGreater = 4, kEqual = 2, kSummary = 1;

struct Ppu
{
    uint64_t r[32];
    Fpr f[32];
    Vec v[32];
    uint64_t lr, ctr;
    uint8_t cr[8];                  // one condition field each
    uint8_t xer_so, xer_ov, xer_ca; // 0 or 1
    uint8_t xer_count;              // for lswx and stswx
    // What the program wrote, bits 0-31 of the register. The exception flags a calculation would set
    // aren't kept, and calculations round to nearest whatever it says (only fctiw and fctid follow it; fcfid doesn't either).
    uint32_t fpscr;
    uint32_t vscr; // kVscrSaturated, kVscrFlush
    uint32_t vrsave;
    // lwarx / ldarx: what was read, as it lies in memory. The store that follows compares and swaps
    // in one step (as the Wii U's ppc_espresso.h does), so other threads may run at the same time.
    uint64_t reserved_value;
    uint32_t reserved_address;
    uint8_t reserved_size; // 0: no reservation
    uint8_t* memory;       // where the console's address 0 lies; 4 GiB follow
    int64_t budget;        // instructions the thread may still do before others get their turn (ppu_run.h)
    uint32_t next;         // the interpreter's place, and where a jump to an unknown address wants to go
};

constexpr uint32_t kVscrSaturated = 1;
constexpr uint32_t kVscrFlush = 0x10000; // numbers too small to be normal count as zero in vectors
} // namespace ps3
