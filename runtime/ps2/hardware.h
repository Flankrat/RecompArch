// Copyright 2002-2026 PCSX2 Dev Team
// SPDX-License-Identifier: GPL-3.0-or-later
//
// What lies between the PlayStation 2's main processor and its vector units and graphics chip: the transfers (DMA), the
// interrupt registers, the picture's clock, and the registers through which a program sees all of it.
//
// WHAT THIS IS, IN PLAIN WORDS
// The main processor doesn't carry its data around itself. It writes down a list ("take these, then go on there") and a
// transfer unit works through it while the program goes on. Ten of these transfers can run; here are the ones to both
// data units, to the graphics chip, to and from the film decoder and to and from the fast 16 KB memory. The list of a whole picture runs this way.
//
// Everything here has a time of its own. The main processor calls Run with its time before it looks at anything, and what
// was due until then happens in the order of these times. So it makes no difference how often Run is called.
//
// Modified for RecompArch: follows PCSX2 (pcsx2/Dmac.cpp, Hw.cpp, SPR.cpp, Vif1_Dma.cpp, Gif.cpp, GS.cpp and IPU/IPUdma.cpp at commit af2896354507,
// GPL-3.0+); written new. Checked against results recorded on a real PlayStation 2 (ps2autotests dma, gs).
// The four timers (T0..T3) are the registers as the console has them, with the behaviour PCSX2 shows (pcsx2/Counters.cpp: a written one
// clears a flag, a flag is set only while its interrupt is on, an interrupt only when its flag rises); written new, no code taken. Gates
// (counting only in the picture's pause) are not done.
#pragma once
#include "ipu.h"
#include "vif.h"

namespace hw
{
enum : uint32_t { VIF0, VIF1, GIF, FROM_IPU, TO_IPU, SIF0, SIF1, SIF2, FROM_SPR, TO_SPR, CHANNELS };
enum : uint32_t { I_GS, I_SBUS, I_VBLANK, I_VBLANK_END, I_VIF0, I_VIF1, I_IPU = 8, I_TIMER0 }; // causes in I_STAT (timer n: I_TIMER0 + n)
constexpr int64_t FIELD_CYCLES = 294912000 * 1001ll / 60000, BLANK_CYCLES = FIELD_CYCLES * 22 / 262, LINE_CYCLES = FIELD_CYCLES * 2 / 525;
// How many pixels the graphics chip may look at in the time of a half picture. The console itself fills about 40 million then; what
// asks for much more is a broken list, and could hold the program up for minutes.
constexpr uint64_t FIELD_PIXELS = 1ull << 26;
struct Channel
{
    uint32_t chcr, madr, qwc, tadr, asr[2], sadr;
    bool last;       // when `qwc` is through, so is the transfer
    uint32_t stretch; // FROM_SPR, TO_SPR: what is left before the next jump
    int64_t at;      // GIF, FROM_SPR, TO_SPR (a data unit has its own clock)
};
struct Machine
{
    uint8_t *ram, *scratch; // 32 MB and 16 KB
    vu::Machine* vu[2];
    gs::Machine chip;
    gif::Unit gif;
    vif::Unit vif[2];
    Channel channel[CHANNELS];
    uint32_t d_ctrl, d_stat, d_pcr, d_sqwc, d_rbsr, d_rbor, d_stadr, d_enable, i_stat, i_mask;
    uint8_t store[256]; // what waits before way 3 of the graphics chip
    uint32_t stored;
    uint64_t chip_regs[16];
    bool to_main;          // BUSDIR: the chip's pixels go to the main processor
    uint32_t csr, imr;     // (csr: only HSINT, VSINT and which half picture; the rest is in chip.told)
    int64_t now, blank_at, line; // `blank_at`: when the picture's pause begins or ends next
    bool blank;
    uint64_t pictures;     // half pictures so far
    std::vector<uint8_t> back; // pixels on their way to the main processor
    size_t back_at;
    ipu::Unit film;        // the film decoder (ipu.h), and when it takes its next step
    int64_t film_at;
    uint64_t left_out;     // what a program asked for and this can't do yet
    // The four timers T0..T3: a 16-bit count, its mode (clock, zero return, count on, which interrupts, the two flags), compare value, hold;
    // `since`: the processor cycle the count belongs to (counted on when somebody looks, see Count in hardware.cpp).
    struct Timer { uint32_t count, mode, comp, hold; int64_t since; } timer[4];
    // Before this time nothing happens by itself, so Run only sets the clock (a program that waits looks at a register millions of times a
    // second). Only while no vector unit runs and no data unit is inside a packet; every write takes it back.
    int64_t quiet_until;
    // The register that was read last (0: none) and what it held. Until `quiet_until` it holds that still: programs wait by asking again and
    // again. Whoever changes a register sets it to 0.
    uint32_t seen_at = 0, seen_size = 0;
    uint64_t seen = 0;
    bool ask_anew = false; // for tests: neither this nor `quiet_until` is used
};
void Reset(Machine& h, uint8_t* ram, uint8_t* scratch, vu::Machine* vu0, vu::Machine* vu1);
void Run(Machine& h, int64_t now);
bool Vu0Alone(const Machine& h); // nothing of this can do something to vector unit 0, neither now nor later, unless the processor begins it
int64_t Next(const Machine& h); // when something is due next: compiled code should look up by then
// Registers. False: not one of these. Addresses without the upper three bits; call Run first.
bool Read(Machine& h, uint32_t address, void* out, uint32_t size);
bool Write(Machine& h, uint32_t address, const void* in, uint32_t size);
// The highest cause that waits for an answer, or -1; the console's own handler clears its bit.
int PendingInterrupt(const Machine& h);
int PendingTransfer(const Machine& h);
} // namespace hw
