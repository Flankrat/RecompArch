// SPDX-License-Identifier: GPL-3.0-or-later
// main.cpp: the Dreamcast machine without a window, for tools/tests/test_dreamcast.py and for looking
// at what a program does.
//
//   dreamcast_test --check                         the machine's own checks
//   dreamcast_test PROGRAM.bin [options]           runs a plain program loaded at 8C010000
//     --seconds N     console time at most (default 10); it also ends when the program says "done"
//     --stop TEXT     ... or says TEXT (empty: never)
//     --picture FILE  the last picture as a BMP file
//     --pixel X,Y     prints that dot of the last picture (may be given more than once)
//     --buttons HEX   what the player holds down
//     --calls         started by our own system calls (dc_calls.h), as programs built with a library need it
//     --font FILE     writes the font programs get (dc_font.cpp) and ends
//     --disc FILE     a disc in the drive: FILE is the data track from sector 45000 on, 2048 bytes a sector
//     --keys TEXT     a keyboard in the second port types this after a second; / is Enter, ~ waits a second
//     --card FILE     the memory unit's file (made when the program writes)
//     --report FILE   what of the program ran compiled (DcMachine::NativeReport)
//     --watch         once a second of console time: where the processor is and which interrupts wait
//     --memory FILE   main memory (16 MB, from 0C000000) at the end, for looking at where a program stands; sound
//                     memory (2 MB) into FILE.sound
//   dreamcast_test --image DISC [options]          the player's own disc (CUE, GDI, CHD) in the drive, started from it
//                                                  by our own system calls as after switching on; needs -DDC_IMAGE
//     --tracks        only prints the tracks as the system calls report them, and the first 16 bytes of the second
//                     of two whole sectors read from each track's start, then ends
// Built with -DDC_CODE="file" the recompiled code in that file is used too; with -DDC_PROGRAM and the files
// of tools/dreamcast/program.py, that program. With -DDC_IMAGE (and runtime/disc linked in) --image works.
#include <algorithm>
#include <atomic>
#include <bit>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <map>
#include <memory>
#include <stdexcept>
#include <string>

#include "dreamcast/dc_calls.h"
#include "dreamcast/dc_code.h"
#include "dreamcast/dc_program.h"
#include "dreamcast/dc_saves.h"
#include "../test_harness/half_library.h"
#include "platform/save_file.h"
#include "dreamcast/dc_workers.h"
#ifdef DC_CODE
#include DC_CODE
#endif
#ifdef DC_IMAGE
#include "dreamcast/dc_image.h"
#include "platform/utf8_path.h"
#endif
#undef OUT   // (windows.h, through save_file.h, has macros of these names)
#undef far

static int bad = 0;
#define CHECK(x) ((x) ? (void)0 : (void)(bad++, std::printf("BAD line %d: %s\n", __LINE__, #x)))

static uint32_t Word(DcMachine& m, uint32_t a) { return m.Read(a, 4); }

// A program in memory: words from `at`
static void Put(DcMachine& m, uint32_t at, std::initializer_list<uint16_t> words)
{
    for (uint16_t w : words) m.Write(at, w, 2), at += 2;
}
static void Start(DcMachine& m, uint32_t pc)
{
    m.cpu.pc = pc;
    m.cpu.sr = SH_SR_MD;
    m.cpu.r[15] = 0x8C00F000;
    m.cpu.vbr = 0x8C000000;
}

static void CheckMemory()
{
    auto p = std::make_unique<DcMachine>();
    DcMachine& m = *p;
    // the two ways to count video memory lead to every byte exactly once
    std::vector<bool> seen(0x800000);
    bool twice = false;
    for (uint32_t i = 0; i < 0x800000; i++) { const uint32_t at = DcVram32(i); twice |= seen[at]; seen[at] = true; }
    CHECK(!twice);
    CHECK(DcVram32(0) == 0 && DcVram32(4) == 8 && DcVram32(0x400000) == 4 && DcVram32(0x400007) == 15);
    m.Write(0xA5000000, 0x11223344, 4), m.Write(0xA5400000, 0x55667788, 4);
    CHECK(Word(m, 0xA4000000) == 0x11223344 && Word(m, 0xA4000004) == 0x55667788);
    CHECK(m.Read(0xA5400002, 2) == 0x5566 && m.Read(0xA5000003, 1) == 0x11);
    // main memory is seen at several addresses
    m.Write(0x8C123456, 0xABCD, 2);
    CHECK(m.Read(0xAC123456, 2) == 0xABCD && m.Read(0x0D123456, 2) == 0xABCD && m.Read(0x8F123457, 1) == 0xAB);
    // the edges are safe, and what nobody answers is counted
    m.Write(0x8CFFFFFE, 0x12345678, 4), m.Read(0x8CFFFFFF, 4), m.Read(0xA47FFFFF, 4), m.Read(0x7C000FFF, 4);
    CHECK(Word(m, 0xA1000000) == 0 && m.unknown.size() == 1);
    CHECK(!m.Ptr(0x8CFFFFF0, 32) && m.Ptr(0x8CFFFFE0, 32) && !m.Ptr(0xA5000000, 4) && !m.LoadRam(0x8CFFFFFF, "ab", 2));
    // clearing an interrupt: only the bits written, and external ones not at all
    m.Raise(DC_IRQ_VBLANK_IN), m.Raise(DC_IRQ_MAPLE), m.Raise(DC_IRQ_AICA);
    CHECK(Word(m, 0xA05F6900) == (1u << 30 | 1u << 12 | 1u << 3));
    m.Write(0xA05F6900, 1u << 3, 4), m.Write(0xA05F6904, ~0u, 4);
    CHECK(Word(m, 0xA05F6900) == (1u << 30 | 1u << 12) && Word(m, 0xA05F6904) == 2);
}

// The settings memory's last bytes, and tables that end however many addresses a program tries
static void CheckLimits()
{
    auto p = std::make_unique<DcMachine>();
    DcMachine& m = *p;
    m.flash[DC_FLASH_SIZE - 2] = 0x34, m.flash[DC_FLASH_SIZE - 1] = 0x12;
    CHECK(m.flash.size() >= DC_FLASH_SIZE + 3 && (Word(m, 0xA021FFFE) & 0xFFFF) == 0x1234 && (Word(m, 0xA021FFFF) & 0xFF) == 0x12);
    const size_t registers = m.plain.size();
    for (uint32_t a = 0; a < 0x10000; a += 4) Word(m, 0xA0700000 + a), Word(m, 0xFF800000 + a);
    CHECK(m.plain.size() == registers);             // reading makes no entries
    uint64_t tried = 0;
    for (uint32_t a = 0; a < 0x100000; a += 4) m.Write(0xA1000000 + a, a, 4), tried++;
    CHECK(m.unknown.size() == DC_UNKNOWN_LIMIT && m.unknown_more == tried - DC_UNKNOWN_LIMIT);
    m.Write(0xA1000000, 0, 4);
    CHECK(m.unknown[0x01000000] == 2 && m.unknown_more == tried - DC_UNKNOWN_LIMIT);
    // the empty boot memory is one address in this list, however much of it is read
    auto q = std::make_unique<DcMachine>();
    uint32_t any = 0;
    for (uint32_t a = 0; a < 0x200000; a += 4) any |= Word(*q, 0xA0000000 + a);
    CHECK(any == 9 && q->unknown.size() == 1 && q->unknown[0] == 0x80000 && q->unknown_more == 0);
    // but for its first instruction, a nop: a pointer read from address 0 isn't null
    CHECK(Word(*q, 0) == 9 && Word(*q, 0x80000000) == 9 && q->Read(0, 2) == 9 && q->Read(0, 1) == 9 && q->Read(1, 1) == 0 && q->Read(2, 2) == 0 && Word(*q, 9) == 0);
    for (uint32_t a = 0; a < 0x100000; a += 4) m.Write(0xFC000000 + a, a, 4);
    CHECK(m.plain.size() == DC_PLAIN_LIMIT && Word(m, 0xFC000010) == 0x10);
    for (uint32_t a = 0; a < 0x10000; a += 4) m.Write(0xA0700000 + a, a + 1, 4);
    CHECK(Word(m, 0xA070FFFC) == 0xFFFD && m.plain.size() <= DC_PLAIN_LIMIT + 0x4000);     // the sound chip's always fit
}

// Transfers whose target is the registers that start them: each runs once, and can run again after its end
static void CheckTransfers()
{
    constexpr uint32_t FROM = 0x8C100000;
    {   // the graphics chip's: its eight registers come out of memory, "start" among them
        auto p = std::make_unique<DcMachine>();
        DcMachine& m = *p;
        const uint32_t set[8] = {0x005F7C00, FROM, 0x20, 0, 0, 1, 1, 0};
        for (uint32_t i = 0; i < 8; i++) m.Write(FROM + i * 4, set[i], 4);
        for (uint32_t i = 0; i < 7; i++) m.Write(0xA05F7C00 + i * 4, set[i], 4);
        CHECK(Word(m, 0xA05F7C18) == 1 && !(m.irq_state[0] >> DC_IRQ_PVR_DMA & 1));
        Put(m, 0x8C010000, {0xAFFE, 0x0009});
        Start(m, 0x8C010000);
        m.Run(1000);
        CHECK(Word(m, 0xA05F7C18) == 0 && (m.irq_state[0] >> DC_IRQ_PVR_DMA & 1));
        m.Write(0xA05F7C00, 0x8C200000, 4), m.Write(0xA05F7C18, 1, 4);      // and the next one works
        CHECK(Word(m, 0x8C200004) == FROM);
    }
    for (uint32_t c = 0; c < 4; c++)                // the four to the sound chip and the expansion port, both directions
        for (uint32_t back = 0; back < 2; back++)
        {
            auto p = std::make_unique<DcMachine>();
            DcMachine& m = *p;
            const uint32_t at = 0x005F7800 + c * 0x20;
            const uint32_t set[8] = {back ? FROM & 0x1FFFFFFF : at, back ? at : FROM, 0x20, back, 0, 1, 1, 0};
            for (uint32_t i = 0; i < 8; i++) m.Write(FROM + i * 4, set[i], 4);
            for (uint32_t i = 0; i < 7; i++) m.Write(0xA0000000 + at + i * 4, set[i], 4);
            Put(m, 0x8C010000, {0xAFFE, 0x0009});
            Start(m, 0x8C010000);
            CHECK(Word(m, 0xA0000000 + at + 0x18) == 1);
            m.Run(1000);
            CHECK(Word(m, 0xA0000000 + at + 0x18) == 0 && (m.irq_state[0] >> (DC_IRQ_G2_0 + c) & 1));
        }
    {   // channel 2 and the controllers: a second start before the end changes nothing
        auto p = std::make_unique<DcMachine>();
        DcMachine& m = *p;
        m.Write(0xFFA00020, FROM, 4), m.Write(0xA05F6800, 0x11000000, 4), m.Write(0xA05F6804, 0x40, 4);
        m.Write(0xA05F6808, 1, 4), m.Write(0xA05F6808, 1, 4);
        CHECK(m.dma[2].source == FROM + 0x40);
        for (uint32_t i = 0; i < 2; i++)            // two lists with one request each, to an empty port
            m.Write(FROM + i * 0x20, 0x80000000, 4), m.Write(FROM + i * 0x20 + 4, 0x0C200000 + i * 0x20, 4), m.Write(FROM + i * 0x20 + 8, 1, 4);
        m.Write(0xA05F6C14, 1, 4);
        for (uint32_t i = 0; i < 2; i++) m.Write(0xA05F6C04, (FROM & 0x1FFFFFFF) + i * 0x20, 4), m.Write(0xA05F6C18, 1, 4);
        CHECK(Word(m, 0x8C200000) == 0xFFFFFFFF && Word(m, 0x8C200020) == 0);
    }
    {   // into video memory, by channel 2 and by the store queues: the program says which layout each of the two areas means
        auto p = std::make_unique<DcMachine>();
        DcMachine& m = *p;
        for (uint32_t i = 0; i < 64; i += 4) m.Write(FROM + i, 0x01010101 * (i + 1), 4);
        const auto send = [&](uint32_t to) {
            std::fill(m.vram.begin(), m.vram.end(), uint8_t(0));
            m.due[DC_EV_CH2] = DC_NEVER;
            m.Write(0xFFA00020, FROM, 4), m.Write(0xA05F6800, to, 4), m.Write(0xA05F6804, 0x40, 4), m.Write(0xA05F6808, 1, 4);
        };
        // (A4...: across both chips; A5...: one after the other. What lies in a row in one doesn't in the other)
        const auto lies = [&](uint32_t at) { bool right = true; for (uint32_t i = 0; i < 64; i += 4) right &= Word(m, at + i) == 0x01010101 * (i + 1); return right; };
        send(0x11000100);
        CHECK(lies(0xA4000100) && !lies(0xA5000100));
        send(0x13000100);                           // (as KallistiOS sets it, also for a program that doesn't)
        CHECK(lies(0xA5000100) && !lies(0xA4000100));
        m.Write(0xA05F6884, 1, 4), m.Write(0xA05F6888, 0, 4);
        send(0x11000100);
        CHECK(lies(0xA5000100) && !lies(0xA4000100));
        send(0x13000100);
        CHECK(lies(0xA4000100) && !lies(0xA5000100));
        std::fill(m.vram.begin(), m.vram.end(), uint8_t(0));
        m.Write(0xFF000038, 0x10, 4);               // the first store queue goes to 10000000 and on
        for (uint32_t i = 0; i < 32; i += 4) m.Write(0xE1000200 + i, i + 7, 4);
        DcPref(&m.cpu, 0xE1000200);
        CHECK(Word(m, 0xA5000200) == 7 && Word(m, 0xA5000204) == 11 && Word(m, 0xA500021C) == 35);
    }
    {   // the processor's channel 1, its own registers as the target
        auto p = std::make_unique<DcMachine>();
        DcMachine& m = *p;
        const uint32_t set[4] = {FROM, 0xFFA00010, 4, 0x5431};      // both addresses count up, 4 bytes each, start by itself
        for (uint32_t i = 0; i < 4; i++) m.Write(FROM + i * 4, set[i], 4);
        m.Write(0xFFA00040, 1, 4);
        for (uint32_t i = 0; i < 4; i++) m.Write(0xFFA00010 + i * 4, set[i], 4);
        CHECK((m.dma[1].control & 3) == 1);         // moved, but its time isn't over
        Put(m, 0x8C010000, {0xAFFE, 0x0009});
        Start(m, 0x8C010000);
        m.Run(4 * 8 - 10);
        CHECK((m.dma[1].control & 3) == 1);
        m.Run(1000);
        CHECK((m.dma[1].control & 3) == 3 && m.dma[1].count == 0);
    }
    {   // channel 1 starts channel 3: that one runs, but after it
        auto p = std::make_unique<DcMachine>();
        DcMachine& m = *p;
        const uint32_t set[4] = {FROM + 0x100, 0x8C200000, 1, 0x5431};
        for (uint32_t i = 0; i < 4; i++) m.Write(FROM + i * 4, set[i], 4);
        m.Write(FROM + 0x100, 0x600DF00D, 4);
        m.Write(0xFFA00040, 1, 4);
        m.Write(0xFFA00010, FROM, 4), m.Write(0xFFA00014, 0xFFA00030, 4), m.Write(0xFFA00018, 4, 4), m.Write(0xFFA0001C, 0x5431, 4);
        CHECK(Word(m, 0x8C200000) == 0 && !(m.dma[1].control & 2) && !(m.dma[3].control & 2));
        Put(m, 0x8C010000, {0xAFFE, 0x0009});
        Start(m, 0x8C010000);
        m.Run(1000);
        CHECK(Word(m, 0x8C200000) == 0x600DF00D && (m.dma[3].control & 2) && (m.dma[1].control & 2));
    }
}

// The scan line interrupt's three forms, counted over one picture of 263 lines
static void CheckScanLines()
{
    const struct { uint32_t value; int first, step, count; } forms[] = {
        {100, 100, 0, 1}, {0, 0, 0, 1}, {300, 0, 0, 0},                             // one line; none behind the last
        {0x1000 | 50, 50, 50, 5}, {0x1000 | 262, 262, 0, 1}, {0x1000 | 300, 0, 0, 0},      // every n-th
        {0x2000, 0, 1, 263}, {0x2000 | 77, 0, 1, 263}};                             // every one
    for (const auto& f : forms)
    {
        auto p = std::make_unique<DcMachine>();
        DcMachine& m = *p;
        Put(m, 0x8C010000, {0xAFFE, 0x0009});
        Start(m, 0x8C010000);
        m.cpu.sr |= 0xF0;
        m.Write(0xA05F80C8, f.value, 4);
        const uint64_t line = 858 * DC_CLOCK / 13'500'000, whole = 263 * 858 * DC_CLOCK / 13'500'000;
        m.Run(whole - line / 2);                    // the middle of the last line, then line by line through the next picture
        m.irq_state[0] = 0;
        int count = 0, last = -1;
        bool right = true;
        for (int i = 0; i < 263; i++)
        {
            m.Run(whole + uint64_t(i) * 858 * DC_CLOCK / 13'500'000 + line / 2);
            if (!(m.irq_state[0] >> DC_IRQ_HBLANK & 1)) continue;
            m.irq_state[0] = 0;
            right &= count ? i == last + f.step : i == f.first;
            last = i, count++;
        }
        CHECK(right && count == f.count);
    }
}

// Timers against counting tick by tick
static void CheckTimers()
{
    auto p = std::make_unique<DcMachine>();
    DcMachine& m = *p;
    Put(m, 0x8C010000, {0xAFFE, 0x0009});           // bra to itself
    Start(m, 0x8C010000);
    m.cpu.sr |= 0xF0;                               // nothing gets through
    for (const uint32_t reload : {0u, 1u, 9u, 1000u})
        for (const int speed : {0, 1, 2})
        {
            m.Write(0xFFD80004, 0, 1);
            m.Write(0xFFD80008, reload, 4), m.Write(0xFFD8000C, reload, 4), m.Write(0xFFD80010, uint32_t(speed), 2);
            m.Write(0xFFD80004, 1, 1);
            const uint64_t from = m.now(), tick = 16u << 2 * speed;
            bool fine = true;
            for (int i = 0; i < 40; i++)
            {
                m.Run(m.now() + 137 * uint64_t(i + 1));
                const uint64_t ticks = (m.now() - from) / tick;
                uint32_t want = reload;
                bool under = false;
                for (uint64_t k = 0; k < ticks; k++) want == 0 ? (want = reload, under = true) : want--;
                fine &= Word(m, 0xFFD8000C) == want && (m.Read(0xFFD80010, 2) >> 8 & 1) == unsigned(under);
            }
            CHECK(fine);
        }
    CHECK(m.interrupts == 0);
}

// The watchdog: how fast it counts, its interrupt, what a write needs, and what happens when nobody resets it
static void CheckWatchdog()
{
    auto p = std::make_unique<DcMachine>();
    DcMachine& m = *p;
    int left = -1;
    m.leave_game = [&](int reason) { left = reason; };
    auto count = [&] { return m.Read(0xFFC00008, 1); };
    auto control = [&] { return m.Read(0xFFC0000C, 1); };
    Put(m, 0x8C010000, {0xAFFE, 0x0009});           // bra to itself
    Put(m, 0x8C000600, {0xAFFE, 0x0009});
    Start(m, 0x8C010000);
    m.cpu.sr |= 0xF0;
    for (const uint32_t speed : {0u, 3u, 7u})
    {
        const uint64_t tick = 32ull << speed;
        m.Write(0xFFC0000C, 0xA500 | speed, 2), m.Write(0xFFC00008, 0x5A05, 2);
        m.Run(m.now() + 1000 * tick);
        CHECK(count() == 5 && control() == speed);  // stands still
        m.Write(0xFFC0000C, 0xFFFFA580 | speed, 2); // (only the lower half of a register's value counts)
        const uint64_t from = m.now();
        m.Run(from + 250 * tick);
        CHECK(count() == 5 + (m.now() - from) / tick && control() == (0x80 | speed));
        m.Run(from + 251 * tick);
        CHECK(count() == (5 + (m.now() - from) / tick) % 256 && control() == (0x88 | speed));
        m.Write(0xFFC0000C, 0xA580 | speed, 2);     // the flag goes, the counting doesn't stop
        CHECK(control() == (0x80 | speed));
        m.Write(0xFFC0000C, 0xA588 | speed, 2);     // and it can't be set
        CHECK(control() == (0x80 | speed));
    }
    m.Write(0xFFC0000C, 0xA500, 2), m.Write(0xFFC00008, 0x5A21, 2);
    m.Write(0xFFC00008, 0x7777, 2), m.Write(0xFFC00008, 0x5A, 1), m.Write(0xFFC00008, 0x5A11, 4), m.Write(0xFFC0000C, 0x5A80, 2);
    CHECK(count() == 0x21 && control() == 0);       // without its word, or not as 16 bits: nothing
    CHECK(m.interrupts == 0 && left == -1);
    // the interrupt, at the level the program gave it
    m.Write(0xFFD00008, 0x3000, 2), m.Write(0xFFC00008, 0x5A00, 2), m.Write(0xFFC0000C, 0xA580, 2);
    m.cpu.sr = SH_SR_MD | 0x30;
    m.Run(m.now() + 256 * 32 + 100);
    CHECK(m.interrupts == 0 && control() == 0x88);
    m.cpu.sr = SH_SR_MD | 0x20;
    m.Run(m.now() + 100);
    CHECK(m.interrupts == 1 && m.intevt == 0x560);
    // its interrupt round after round, though nobody reads its registers: the handler only takes the flag away
    Put(m, 0x8C000600, {0x2211, 0x002B, 0x0009});   // mov.w r1,@r2 (the other bank's); rte
    m.cpu.rbank[1] = 0xA580, m.cpu.rbank[2] = 0xFFC0000C;
    m.Write(0xFFC0000C, 0xA500, 2), m.Write(0xFFC00008, 0x5A00, 2);
    m.cpu.pc = 0x8C010000, m.cpu.sr = SH_SR_MD | 0x20;
    m.Run(m.now() + 100);
    m.interrupts = 0;
    m.Write(0xFFC0000C, 0xA580, 2);
    m.Run(m.now() + 10 * 256 * 32 + 2000);
    CHECK(m.interrupts == 10);
    m.Write(0xFFC0000C, 0xA500, 2), m.Write(0xFFC00008, 0x5A00, 2), m.Write(0xFFC0000C, 0xA580, 2);
    m.interrupts = 0;
    m.Write(0xFFC00008, 0x5AF0, 2);                 // a new count while it runs: 16 steps to the end
    m.Run(m.now() + 16 * 32 + 100);
    CHECK(m.interrupts == 1);
    Put(m, 0x8C000600, {0xAFFE, 0x0009});
    m.cpu.pc = 0x8C010000;
    // as a watchdog: a program that resets it in time goes on, one that doesn't has left the console
    m.Write(0xFFC0000C, 0xA540, 2), m.Write(0xFFC00008, 0x5A00, 2), m.Write(0xFFC0000C, 0xA5C0, 2);
    for (int i = 0; i < 20; i++) m.Run(m.now() + 200 * 32), m.Write(0xFFC00008, 0x5A00, 2);
    CHECK(left == -1 && !m.stopped);
    m.Run(m.now() + 255 * 32);
    CHECK(left == -1 && !m.stopped);
    m.Run(m.now() + 2 * 32);
    CHECK(left == DC_LEAVE_RESTART && m.stopped && control() == 0x50);
    // a program that has left while its watchdog was on has left once
    for (const bool crash : {false, true})
    {
        m.Reset();
        int times = 0;
        m.leave_game = [&](int reason) { left = reason, times++; };
        Put(m, 0x8C010000, {0xAFFE, 0x0009});
        Put(m, 0x8C010100, {0x000B, 0x0009, 0x0000});
        m.PrepareBios();
        Start(m, crash ? 0x8C010104 : 0x8C010100);
        m.cpu.pr = m.BiosHost().end_address, m.cpu.vbr = m.BiosHost().vector_base;
        m.Write(0xFFC00008, 0x5A00, 2), m.Write(0xFFC0000C, 0xA5C0, 2);
        m.Run(m.now() + 3 * 256 * 32);
        CHECK(times == 1 && m.stopped && left == (crash ? DC_LEAVE_CRASHED : DC_LEAVE_ENDED));
    }
    m.Reset();
    CHECK(control() == 0 && count() == 0 && !m.stopped);
}

// An interrupt gets in when it may, the strongest first, and the time it takes is the console's
static void CheckInterrupts()
{
    auto p = std::make_unique<DcMachine>();
    DcMachine& m = *p;
    Put(m, 0x8C010000, {0x001B, 0xAFFD, 0x7401});   // sleep; bra back; add #1,r4
    Put(m, 0x8C000600, {0x7501, 0x002B, 0x0009});   // add #1,r5 (bank 0's R5 doesn't change: r1 is bank 1 only); rte
    Start(m, 0x8C010000);
    m.Write(0xA05F6930, 1 << 3, 4);                 // picture ends: level 6
    m.Write(0xA05F6910, 1 << 4, 4);                 // picture starts: level 2
    m.cpu.sr |= 0x30;                               // only above 3
    // (the source is never cleared, so it comes again at once: 262 lines a picture, none before the first)
    m.Run(DC_CLOCK / 1000);
    CHECK(m.interrupts == 0 && m.cpu.r[4] == 0 && m.sleeping);
    m.Run(DC_CLOCK / 50);
    CHECK(m.interrupts > 0 && m.intevt == 0x320 && !m.sleeping);
    m.irq_state[0] = 0;
    m.Run(m.now() + 100);
    m.irq_state[0] = 0;
    const uint64_t before = m.interrupts;
    m.Raise(DC_IRQ_VBLANK_OUT);
    m.Run(m.now() + 1000);
    CHECK(m.interrupts == before);                  // level 2 isn't above 3
    m.cpu.sr &= ~0xF0u;
    m.Run(m.now() + 1000);
    CHECK(m.interrupts > before && m.intevt == 0x3A0);
}

// Two machines at once don't touch each other, and the same program gives the same result again
static void CheckTwo()
{
    auto a = std::make_unique<DcMachine>(), b = std::make_unique<DcMachine>();
    for (DcMachine* m : {a.get(), b.get()})
    {
        Put(*m, 0x8C010000, {0x7401, 0x2542, 0xAFFC, 0x7504});       // add #1,r4; mov.l r4,@r5; bra back; add #4,r5
        Start(*m, 0x8C010000);
        m->cpu.r[5] = 0x8C100000;
    }
    for (int i = 1; i < 50; i++) a->Run(uint64_t(i) * 1000), b->Run(uint64_t(i) * 1000);
    a->Run(200000);
    for (int i = 50; i <= 2000; i++) b->Run(uint64_t(i) * 100);
    CHECK(a->cpu.r[4] == b->cpu.r[4] && a->now() == b->now() && !std::memcmp(a->ram, b->ram, 0x1000000) && a->cpu.r[4] > 10000);
}

// Pictures come exactly 1/59.94 s apart, however long it runs, and a new event cuts the time slice short
static void CheckBeam()
{
    auto p = std::make_unique<DcMachine>();
    DcMachine& m = *p;
    Put(m, 0x8C010000, {0xAFFE, 0x0009});
    Start(m, 0x8C010000);
    m.Write(0xA05F80D8, 524 << 16 | 857, 4), m.Write(0xA05F8044, 0x00800001, 4), m.Write(0xA05F80CC, 0x15 << 16 | 0x208, 4);
    m.Run(DC_CLOCK / 10);
    const uint32_t frames = m.frames;
    const uint64_t start = m.frame_start;
    m.Run(m.now() + 2 * DC_CLOCK);
    const uint64_t passed = m.frame_start - start, count = m.frames - frames;       // 525 * 858 dots at 27 MHz each
    CHECK(count >= 119 && count <= 121);
    CHECK(passed % 3336666 < 1000 && (passed + 500) / 3336666 >= 119);
    // line by line: the beam's register follows the clock, and says "between pictures" from line 208h to 15h
    bool line_right = true, blank_right = true;
    for (int i = 0; i < 2000; i++)
    {
        m.Run(m.now() + 1709);
        const uint32_t s = Word(m, 0xA05F810C), line = s & 0x3FF;
        const uint64_t into = (m.now() - m.frame_start) * 27 / 200 / 858;
        line_right &= line == into || line + 1 == into || line == into + 1;
        blank_right &= bool(s >> 13 & 1) == (line >= 0x208 || line < 0x15);
    }
    CHECK(line_right && blank_right);
    // the picture ends on its line, not a line later
    const uint64_t end = m.frame_start + 3336666 + 0x208 * 858 * 200 / 27;
    m.Run(end - 50);
    const uint32_t shown = m.frames;
    m.Run(end + 50);
    CHECK(m.frames == shown + 1);
    // something due earlier than the processor meant to run: time neither jumps nor is lost
    const uint64_t now = m.now();
    m.cpu.cycles = 1000, m.slice_end = now + 1000;
    m.Schedule(DC_EV_RENDER, now + 100);
    CHECK(m.now() == now && m.cpu.cycles == 100);
    m.Schedule(DC_EV_RENDER, now + 500);
    CHECK(m.now() == now && m.cpu.cycles == 100);
}

// Small pictures drawn directly: what the demo doesn't show
static void Send(DcMachine& m, std::initializer_list<uint32_t> words)
{
    uint32_t at = 0xE0000000;
    m.Write(0xFF000038, 0x10, 4);
    for (uint32_t w : words) m.Write(at, w, 4), at += 4;
    DcPref(&m.cpu, 0xE0000000);
}
static uint32_t F(float f) { uint32_t v; std::memcpy(&v, &f, 4); return v; }
struct Scene
{
    std::unique_ptr<DcMachine> p = std::make_unique<DcMachine>();
    DcMachine& m = *p;
    Scene()
    {
        const uint32_t set[][2] = {{0x20, 0}, {0x2C, 0x100000}, {0x48, 6}, {0x4C, 16}, {0x60, 0x200000}, {0x68, 31 << 16}, {0x6C, 31 << 16},
                                   {0x88, 0}, {0x8C, 1 << 24 | 0x1000 << 3}, {0x128, 0}, {0x144, 0x80000000}};     // 32x32 dots, 8 bits a colour
        for (auto& r : set) m.Write(0xA05F8000 + r[0], r[1], 4);
    }
    void Triangle(uint32_t list, uint32_t isp, uint32_t tsp, uint32_t tcw, uint32_t colour, bool turned = false, uint32_t offset = 0)
    {
        Send(m, {0x80000000 | list << 24 | (tcw ? 8u : 0u) | (offset ? 4u : 0u), 7u << 29 | isp, tsp, tcw, 0, 0, 0, 0});
        const float x[3] = {0, turned ? 64.f : 0, turned ? 0 : 64.f}, y[3] = {0, turned ? 0 : 64.f, turned ? 64.f : 0};
        for (int i = 0; i < 3; i++) Send(m, {i == 2 ? 0xF0000000u : 0xE0000000u, F(x[i]), F(y[i]), F(1), F(x[i] / 8), F(y[i] / 8), colour, offset});
    }
    uint32_t Dot(int x, int y) { return Word(m, 0xA5200000 + uint32_t(y) * 128 + uint32_t(x) * 4); }
    void Draw() { Send(m, {0, 0, 0, 0, 0, 0, 0, 0}), m.Write(0xA05F8014, 1, 4); }
};
constexpr uint32_t SOLID = 1u << 29 | 2 << 22;

// FPSCR's flags belong to the program. What the machine computes for itself meanwhile (colours out of the graphics
// chip's lists, a picture, a hash table that grows) leaves none, and takes none of the program's away
static void CheckFlags()
{
    for (const uint32_t own : {0x00u, 0x20u})       // the program's own: none; a division by zero
        for (int part = 0; part < 4; part++)
        {
            Scene s;
            DcMachine& m = s.m;
            Start(m, 0x8C010000);
            Put(m, 0x8C010000, {uint16_t(own ? 0xF123 : 0x0009), 0x6012, 0x7104, 0x0283, 0x4310, 0x8BFA, 0xAFFE, 0x0009});     // [fdiv fr2,fr1]; 1: mov.l @r1,r0; add #4,r1; pref @r2; dt r3; bf 1b
            m.cpu.r[1] = 0x8C100000, m.cpu.r[2] = 0x8C100000, m.cpu.r[3] = 200;
            m.cpu.fpscr = SH_FPSCR_DN | 1, m.cpu.fr[1] = 0x3F800000, m.cpu.fr[2] = 0;
            if (part == 0) m.cpu.r[1] = 0xA1000000;                 // 200 places nothing answers at, each remembered
            if (part == 1)                                          // 200 corners of a strip, their colour in one word
            {
                Send(m, {0x80000000, 7u << 29, SOLID, 0, 0, 0, 0, 0});
                uint32_t at = 0xE0000000;
                for (const uint32_t w : {0xE0000000u, F(3), F(5), F(1), 0u, 0u, 0x12345678u, 0u}) m.Write(at, w, 4), at += 4;
                m.cpu.r[2] = 0xE0000000;
            }
            if (part == 2) s.Triangle(0, 0, SOLID, 0, 0x12345678), Send(m, {0, 0, 0, 0, 0, 0, 0, 0}),       // the program has a picture drawn, and events follow
                Put(m, 0x8C010000, {uint16_t(own ? 0xF123 : 0x0009), 0x2652, 0xAFFE, 0x0009}), m.cpu.r[5] = 1, m.cpu.r[6] = 0xA05F8014;     // mov.l r5,@r6
            if (part == 3) m.bios_call = [](int, DcBiosRegs& r) { volatile float x = 1, y = 3; r.r[0] = F(x / y); }, m.cpu.r[3] = 1, m.PrepareBios(),
                Put(m, 0x8C010000, {uint16_t(own ? 0xF123 : 0x0009), 0x440B, 0x0009, 0xAFFE, 0x0009}), m.cpu.r[4] = m.BiosHost().call_address[0];       // jsr @r4
            m.Run(m.now() + (part == 2 ? DC_CLOCK / 50 : 20000));
            CHECK((m.cpu.fpscr & 0x7C) == own);
            CHECK(part || m.unknown.size() == 200);
            CHECK(part != 2 || m.drawings == 1);
            CHECK(part != 3 || m.cpu.r[0] == 0x3EAAAAAA);
        }
}
static void CheckDrawing()
{
    {   // both ways round, and leaving one of them out
        for (int turned = 0; turned < 2; turned++)
            for (uint32_t cull = 0; cull < 4; cull++)
            {
                Scene s;
                s.Triangle(0, cull << 27, SOLID, 0, 0xFF123456, turned);
                s.Draw();
                const bool drawn = cull < 2 || (cull == 2) == bool(turned);
                CHECK(s.Dot(4, 4) == (drawn ? 0xFF123456 : 0xFF000000) || (!drawn && (s.Dot(4, 4) & 0xFFFFFF) == 0));
            }
    }
    {   // a strip turns every other triangle round; it still counts as one side
        Scene s;
        Send(s.m, {0x80000000, 7u << 29 | 3u << 27, SOLID, 0, 0, 0, 0, 0});
        const float at[4][2] = {{0, 32}, {0, 0}, {32, 32}, {32, 0}};
        for (int i = 0; i < 4; i++) Send(s.m, {i == 3 ? 0xF0000000u : 0xE0000000u, F(at[i][0]), F(at[i][1]), F(1), 0, 0, 0xFF00FF00, 0});
        s.Draw();
        const uint32_t first = s.Dot(4, 24), second = s.Dot(28, 8);
        CHECK(first == second);
    }
    {   // alpha blending works on alpha too: half of a half, and half of a whole
        Scene s;
        s.Triangle(0, 0, 1u << 29 | 2 << 22 | 1 << 20, 0, 0xFF000000);
        Send(s.m, {0, 0, 0, 0, 0, 0, 0, 0});
        s.Triangle(2, 0, 4u << 29 | 5u << 26 | 2 << 22 | 1 << 20, 0, 0x80FF0000);
        s.Draw();
        CHECK(s.Dot(4, 4) == 0xBF800000);
    }
    {   // four bits a dot: the lower half of a byte is the first dot of two
        Scene s;
        s.m.Write(0xA05F8108, 3, 4);
        for (uint32_t i = 0; i < 16; i++) s.m.Write(0xA05F9000 + i * 4, 0xFF000000 | i, 4);
        for (uint32_t i = 0; i < 32; i++) s.m.Write(0xA4300000 + i, 0x21, 1);           // the dots alternate downwards: 1, 2, 1, 2
        s.Triangle(0, 1 << 25, SOLID, 5u << 27 | 0x300000 >> 3, ~0u);
        s.Draw();
        CHECK((s.Dot(0, 0) & 0xFFFFFF) == 1 && (s.Dot(0, 1) & 0xFFFFFF) == 2 && (s.Dot(1, 0) & 0xFFFFFF) == 1);
    }
    {   // a compressed texture: a book of 2x2 blocks (dots down first), then one byte a block
        Scene s;
        const uint16_t block[4] = {0xF800, 0x07E0, 0x001F, 0xFFFF};
        for (uint32_t i = 0; i < 4; i++) s.m.Write(0xA4300000 + 5 * 8 + i * 2, block[i], 2);
        for (uint32_t i = 0; i < 16; i++) s.m.Write(0xA4300800 + i, 5, 1);
        s.Triangle(0, 1 << 25, SOLID, 1u << 30 | 1u << 27 | 0x300000 >> 3, ~0u);
        s.Draw();
        CHECK((s.Dot(0, 0) & 0xFFFFFF) == 0xFF0000 && (s.Dot(0, 1) & 0xFFFFFF) == 0x00FF00 && (s.Dot(1, 0) & 0xFFFFFF) == 0x0000FF && (s.Dot(3, 3) & 0xFFFFFF) == 0xFFFFFF);
    }
    {   // the second colour is added
        Scene s;
        for (uint32_t i = 0; i < 128; i++) s.m.Write(0xA4300000 + i, 0xFF, 1);
        s.Triangle(0, 1 << 25 | 1 << 24, SOLID | 1 << 6, 1u << 27 | 0x300000 >> 3, 0xFF204060, false, 0x00101010);
        s.Draw();
        CHECK((s.Dot(4, 4) & 0xFFFFFF) == 0x305070);
    }
    {   // fog from the header's vertex alpha, half way to the fog colour
        Scene s;
        s.m.Write(0xA05F80B4, 0x0000FF, 4);
        for (uint32_t i = 0; i < 128; i++) s.m.Write(0xA4300000 + i, 0xFF, 1);
        s.Triangle(0, 1 << 25 | 1 << 24, 1u << 29 | 1 << 22 | 1 << 6, 1u << 27 | 0x300000 >> 3, 0xFFFF0000, false, 0xFF000000);
        s.Draw();
        CHECK((s.Dot(4, 4) & 0xFFFFFF) == 0x0000FF);
    }
}

// A program that crashes ends; it doesn't take RecompArch with it. (Before: such an exception cost no console
// time, so the clock stood still and Run() never came back.)
static void CheckCrashes()
{
    for (const uint16_t word : {0x0000, 0xC301, 0xFFFD})     // no instruction; a system call; our own call with nobody behind it
    {
        auto p = std::make_unique<DcMachine>();
        DcMachine& m = *p;
        int lines = 0;
        m.log = [&](const std::string&) { lines++; };
        Put(m, 0x8C010000, {word});                 // and nothing at all where the handler should be
        Start(m, 0x8C010000);
        m.Run(2000);
        CHECK(m.stopped && m.now() >= 2000 && m.now() < 2100 && lines > 0 && lines < 5);
        m.Write(0xA05F6930, 1 << 3, 4);             // an interrupt doesn't wake it, and pictures go on
        m.Run(DC_CLOCK / 25);
        CHECK(m.stopped && m.interrupts == 0 && m.frames >= 2 && m.instructions < 10);
        m.Reset();
        CHECK(!m.stopped);
    }
    {   // a handler that goes back to the same word: endless, but time passes, and the log stays short
        auto p = std::make_unique<DcMachine>();
        DcMachine& m = *p;
        int lines = 0;
        m.log = [&](const std::string&) { lines++; };
        Put(m, 0x8C010000, {0x0000}), Put(m, 0x8C000100, {0x002B, 0x0009});     // rte
        Start(m, 0x8C010000);
        m.Run(100000);
        CHECK(!m.stopped && m.now() >= 100000 && m.illegal > 1000 && m.illegal < 20000 && lines == int(DC_ILLEGAL_LOGGED));
    }
    {   // the exception itself takes time, whatever the handler does
        auto p = std::make_unique<DcMachine>();
        const uint64_t t = p->now();
        p->cpu.sr = SH_SR_MD;
        DcTrapa(&p->cpu, 1, 0x8C010000);
        CHECK(p->now() > t && p->now() < t + 100 && !p->stopped);
    }
    {   // one of our own calls that returns to itself
        auto p = std::make_unique<DcMachine>();
        DcMachine& m = *p;
        int calls = 0;
        m.host_call = [&](int) { calls++; };
        Put(m, 0x8C003000, {0xFFFD});
        Start(m, 0x8C003000);
        m.cpu.pr = 0x8C003000;
        m.Run(10000);
        CHECK(calls > 100 && calls < 10000 && m.now() >= 10000);
    }
    for (const bool slot : {false, true})           // floating point switched off: which code, and where to go back to
    {
        auto p = std::make_unique<DcMachine>();
        DcMachine& m = *p;
        if (slot) Put(m, 0x8C010000, {0xA002, 0xF000, 0x0009, 0x0009});         // bra; fadd in its slot
        else Put(m, 0x8C010000, {0xF000, 0x0009});
        Put(m, 0x8C000100, {0xAFFE, 0x0009});
        Start(m, 0x8C010000);
        m.cpu.sr |= 0x8000;
        m.Run(100);
        CHECK(m.expevt == (slot ? 0x820u : 0x800u) && m.cpu.spc == 0x8C010000 && !m.stopped);
    }
    for (const bool slot : {false, true})           // a word that is no instruction: which code, and where to go back to
    {
        auto p = std::make_unique<DcMachine>();
        DcMachine& m = *p;
        if (slot) Put(m, 0x8C010000, {0x0009, 0xA002, 0x0000, 0x0009, 0x0009});         // bra, and the word in its slot
        else Put(m, 0x8C010000, {0x0009, 0x0000, 0x0009});
        Put(m, 0x8C000100, {0xAFFE, 0x0009});
        Start(m, 0x8C010000);
        m.Run(100);
        CHECK(m.expevt == (slot ? 0x1A0u : 0x180u) && m.cpu.spc == 0x8C010002 && !m.stopped);
    }
    for (const bool slot : {false, true})           // another one while the first is handled: where it stopped and why, not the first's
    {
        auto p = std::make_unique<DcMachine>();
        DcMachine& m = *p;
        Put(m, 0x8C010000, {0xC301, 0x0009});       // trapa
        if (slot) Put(m, 0x8C000100, {0x0009, 0xA002, 0x0000, 0x0009, 0x0009});
        else Put(m, 0x8C000100, {0x0009, 0x0000, 0x0009});
        Start(m, 0x8C010000);
        m.Run(1000);
        CHECK(m.stopped && m.cpu.pc == 0x8C000102 && m.expevt == (slot ? 0x1A0u : 0x180u) && m.cpu.spc == 0x8C010002);
    }
    {   // a system call inside a handler: its number, and the address behind it, though the processor is still on it
        auto p = std::make_unique<DcMachine>();
        DcMachine& m = *p;
        Put(m, 0x8C010000, {0xC301, 0x0009}), Put(m, 0x8C000100, {0x0009, 0xC305, 0x0009});
        Start(m, 0x8C010000);
        m.Run(1000);
        CHECK(m.stopped && m.cpu.pc == 0x8C000104 && m.expevt == 0x160 && m.tra == 5 * 4 && m.cpu.spc == 0x8C010002);
    }
    {   // recompiled code doesn't keep `pc` up to date: the address comes from what it says about itself
        auto p = std::make_unique<DcMachine>();
        p->cpu.sr = SH_SR_MD | SH_SR_BL, p->cpu.pc = 0x8C010000;
        DcIllegal(&p->cpu, 0, 0x8C010040, 0);
        CHECK(p->stopped && p->cpu.pc == 0x8C010040 && p->expevt == 0x180);
    }
}

// "Start drawing" while the chip draws changes nothing, whoever writes it, and the end is told in time
static void CheckDrawStart()
{
    auto p = std::make_unique<DcMachine>();
    DcMachine& m = *p;
    m.Write(0x8C100000, 1, 4);
    m.Write(0xFFA00040, 1, 4);                      // channel 1: 200 words, all to that register
    m.Write(0xFFA00010, 0x8C100000, 4), m.Write(0xFFA00014, 0xA05F8014, 4), m.Write(0xFFA00018, 200, 4), m.Write(0xFFA0001C, 0x0431, 4);
    CHECK(m.drawings == 1);
    Put(m, 0x8C010000, {0x2102, 0xAFFD, 0x0009});   // mov.l r0,@r1; bra back
    Start(m, 0x8C010000);
    m.cpu.r[0] = 1, m.cpu.r[1] = 0xA05F8014;
    m.Run(DC_CLOCK / 600 - 1000);
    CHECK(m.drawings == 1 && !(m.irq_state[0] & 7));
    m.Run(DC_CLOCK / 600 + 1000);
    CHECK(m.drawings == 2 && (m.irq_state[0] & 7) == 7);       // told, and the next start counts again
    // A reset of the part that draws ends a drawing without telling; one of the part that takes lists doesn't
    m.Reset();
    for (const uint32_t part : {1u, 2u})
    {
        m.Write(0xA05F8014, 1, 4);
        const uint32_t before = m.drawings;
        m.Write(0xA05F8008, part, 4), m.Write(0xA05F8008, 0, 4);
        CHECK(!(m.irq_state[0] & 7));
        m.Write(0xA05F8014, 1, 4);
        CHECK(m.drawings == before + (part == 2));
    }
}

// Pictures of one dot are counted, not shown a million times a second; ordinary ones are all shown
static void CheckShown()
{
    for (const bool tiny : {true, false})
    {
        auto p = std::make_unique<DcMachine>();
        DcMachine& m = *p;
        uint32_t shown = 0;
        m.frame = [&](const uint32_t*, int, int) { shown++; };
        Put(m, 0x8C010000, {0xAFFE, 0x0009});
        Start(m, 0x8C010000);
        if (tiny) m.Write(0xA05F80D8, 0, 4), m.Write(0xA05F80CC, 0, 4);
        m.Run(tiny ? 100000 : DC_CLOCK / 5);
        CHECK(tiny ? shown == 1 && m.frames > 1000 : shown == m.frames && shown >= 11);
    }
    {   // after a reset the clock starts at 0 again, and so do the pictures
        auto p = std::make_unique<DcMachine>();
        DcMachine& m = *p;
        uint32_t shown = 0;
        m.frame = [&](const uint32_t*, int, int) { shown++; };
        for (int round = 0; round < 2; round++)
        {
            shown = 0;
            Put(m, 0x8C010000, {0xAFFE, 0x0009});
            Start(m, 0x8C010000);
            m.Run(DC_CLOCK / 5);
            CHECK(shown == m.frames && shown >= 11);
            m.Reset();
        }
    }
}

// The rest of the interrupts: who may, with which number, and when
static void CheckMoreInterrupts()
{
    for (const uint32_t level : {0u, 5u})           // the processor's transfers: their level stands in bits 8-11
        for (uint32_t c = 0; c < 4; c++)
        {
            auto p = std::make_unique<DcMachine>();
            DcMachine& m = *p;
            Put(m, 0x8C010000, {0xAFFE, 0x0009}), Put(m, 0x8C000600, {0xAFFE, 0x0009});
            Start(m, 0x8C010000);
            m.Write(0xFFD0000C, 0xF00F | level << 8, 2);      // (their neighbours' levels are high)
            m.Write(0xFFA00040, 1, 4);
            const uint32_t at = 0xFFA00000 + c * 16;
            m.Write(at, 0x8C100000, 4), m.Write(at + 4, 0x8C200000, 4), m.Write(at + 8, 4, 4), m.Write(at + 12, 0x5435, 4);
            m.Run(1000);
            CHECK(m.interrupts == (level ? 1u : 0u) && (!level || m.intevt == 0x640 + c * 0x20));
        }
    {   // SLEEP ends with an interrupt even while SR.BL holds them off
        auto p = std::make_unique<DcMachine>();
        DcMachine& m = *p;
        Put(m, 0x8C010000, {0x001B, 0xAFFE, 0x0009}), Put(m, 0x8C000600, {0xAFFE, 0x0009});
        Start(m, 0x8C010000);
        m.cpu.sr |= SH_SR_BL;
        m.Write(0xA05F6930, 1 << 3, 4);
        m.Run(1000);
        CHECK(m.sleeping && m.interrupts == 0);
        m.Raise(DC_IRQ_VBLANK_IN);
        m.Run(2000);
        CHECK(!m.sleeping && m.interrupts == 1 && m.cpu.pc == 0x8C000600);
    }
    {   // the end of the time between pictures, by the beam alone; and the controllers read at its start
        auto p = std::make_unique<DcMachine>();
        DcMachine& m = *p;
        Put(m, 0x8C010000, {0xAFFE, 0x0009});
        Start(m, 0x8C010000);
        m.Write(0xA05F80CC, 40 << 16 | 200, 4);
        for (uint32_t i = 0; i < 2; i++) m.Write(0x8C100000 + i * 4, i ? 0x0C200000 : 0x80000000, 4);
        m.Write(0xA05F6C04, 0x0C100000, 4), m.Write(0xA05F6C14, 1, 4), m.Write(0xA05F6C10, 1, 4);
        const uint64_t line = 858 * DC_CLOCK / 13'500'000;
        m.Run(line * 39);
        CHECK(!(m.irq_state[0] & (1 << DC_IRQ_VBLANK_OUT | 1 << DC_IRQ_VBLANK_IN)) && Word(m, 0x8C200000) == 0);
        m.Run(line * 42);
        CHECK((m.irq_state[0] >> DC_IRQ_VBLANK_OUT & 1) && !(m.irq_state[0] >> DC_IRQ_VBLANK_IN & 1));
        m.Run(line * 202);
        CHECK((m.irq_state[0] >> DC_IRQ_VBLANK_IN & 1) && Word(m, 0x8C200000) == 0xFFFFFFFF);
        m.Run(line * 230);
        CHECK(m.irq_state[0] >> DC_IRQ_MAPLE & 1);
    }
    {   // interlaced: half the lines a picture, and the field changes with each
        auto p = std::make_unique<DcMachine>();
        DcMachine& m = *p;
        Put(m, 0x8C010000, {0xAFFE, 0x0009});
        Start(m, 0x8C010000);
        m.Write(0xA05F80D8, 523 << 16 | 857, 4), m.Write(0xA05F80D0, 0x110, 4);
        const uint64_t half = 262 * 858 * DC_CLOCK / 13'500'000;
        m.Run(half * 10 + half / 2);
        CHECK(m.field == 10 && !(Word(m, 0xA05F810C) >> 10 & 1) && (Word(m, 0xA05F810C) & 0x3FF) <= 132);
        m.Run(half * 11 + half / 2);
        CHECK(m.field == 11 && (Word(m, 0xA05F810C) >> 10 & 1));
    }
}

// The processor's own units ask for an interrupt only when the program wants one, and stand in line when several have the same level
static void CheckOwnInterrupts()
{
    auto p = std::make_unique<DcMachine>();
    DcMachine& m = *p;
    Put(m, 0x8C010000, {0xAFFE, 0x0009}), Put(m, 0x8C000600, {0xAFFE, 0x0009});
    // the next one that gets in, with all interrupts above level 3 allowed; 0: none. The program is at work again afterwards
    auto next = [&] {
        Start(m, 0x8C010000), m.cpu.sr |= 0x30, m.intevt = 0, m.interrupts = 0;
        m.Run(m.now() + 100);
        return m.interrupts ? m.intevt : 0;
    };
    // everything has something to say, and nobody asked for an interrupt: transfers 0 and 1, timers 0 to 2, the watchdog's round
    m.Write(0xFFD00004, 0x5555, 2), m.Write(0xFFD00008, 0x5555, 2), m.Write(0xFFD0000C, 0x5555, 2);
    for (auto& d : m.dma) d.control = 2;
    for (auto& t : m.timer) t.control = 0x100;
    CHECK(next() == 0);
    for (auto& d : m.dma) d.control |= 4;
    for (auto& t : m.timer) t.control |= 0x20;
    m.scif_control = 0x80, m.watch_control = 8;
    // the manual's order, each taking its request back when it has been heard
    for (uint32_t i = 0; i < 4; i++) CHECK(next() == 0x640 + i * 0x20), m.dma[i].control = 0;
    for (uint32_t i = 0; i < 3; i++) CHECK(next() == 0x400 + i * 0x20), m.timer[i].control = 0;
    CHECK(next() == 0x760), m.Write(0xFFE80008, 0, 2);
    CHECK(next() == 0x560), m.watch_control = 0;
    CHECK(next() == 0);
    // a level that is raised lets one in that waits, right then
    m.Write(0xFFD0000C, 0, 2), m.scif_control = 0x80;
    CHECK(next() == 0);
    m.cpu.cycles = 5000, m.slice_end = m.now() + 5000;
    const uint64_t t = m.now();
    m.Write(0xFFD0000C, 0x50, 2);
    CHECK(m.cpu.cycles == 0 && m.attention && m.now() == t);
    m.scif_control = 0;
    // the system chip's three words of sources, each with its own mask for each level
    for (uint32_t word = 0; word < 3; word++)
        for (uint32_t wire = 0; wire < 3; wire++)
        {
            m.irq_state[word] = 0x100;
            CHECK(next() == 0);
            m.Write(0xA05F6910 + wire * 16 + word * 4, 0x100, 4);
            CHECK(next() == (wire ? 0x3A0u - wire * 0x40 : 0u));      // (the weakest is level 2)
            m.Write(0xA05F6910 + wire * 16 + word * 4, 0, 4), m.irq_state[word] = 0;
        }
}

// Starting again leaves nothing behind but what the console keeps too
static void CheckReset()
{
    auto p = std::make_unique<DcMachine>(), q = std::make_unique<DcMachine>();
    DcMachine &m = *p, &fresh = *q;
    for (uint32_t a = 0xFFD80004; a < 0xFFD80030; a += 4) m.Write(a, 0x127, 4);     // timers
    for (uint32_t a = 0xFFA00000; a < 0xFFA00044; a += 4) m.Write(a, 0x8001, 4);    // transfers
    for (uint32_t a = 0xFFD00004; a < 0xFFD00010; a += 4) m.Write(a, 0x4321, 2);    // levels
    for (const uint32_t a : {0x10u, 0x1Cu, 0x20u, 0x24u, 0x28u, 0x38u, 0x3Cu}) m.Write(0xFF000000 + a, 0x14, 4);
    for (uint32_t a = 0xA05F6910; a < 0xA05F6940; a += 4) m.Write(a, ~0u, 4);
    m.Write(0xFFE80008, 0x80, 2), m.Write(0xA05F8144, 0x80000000, 4);
    Send(m, {0x80000000, 7u << 29, SOLID, 0, 0, 0, 0, 0});
    for (int i = 0; i < 3; i++) Send(m, {i == 2 ? 0xF0000000u : 0xE0000000u, F(0), F(0), F(1), 0, 0, ~0u, 0});
    m.PrepareBios();
    for (int i = 0; i < 2; i++) m.CallProgram(0x8C010000, 0);
    m.Reset();
    DcScene scene;
    CHECK(!m.ta.Take(0, scene));
    CHECK(!std::memcmp(m.irq_mask, fresh.irq_mask, sizeof m.irq_mask) && !std::memcmp(m.ipr, fresh.ipr, sizeof m.ipr) && !m.scif_control && !m.dmaor && !m.tstr);
    for (const uint32_t a : {0x10u, 0x1Cu, 0x20u, 0x24u, 0x28u, 0x38u, 0x3Cu}) CHECK(Word(m, 0xFF000000 + a) == 0);
    for (int i = 0; i < 3; i++) CHECK(m.timer[i].reload == fresh.timer[i].reload && m.timer[i].count == fresh.timer[i].count && m.timer[i].control == fresh.timer[i].control);
    for (const auto& d : m.dma) CHECK(!d.source && !d.target && !d.count && !d.control);
    // and none of the functions that waited: one of our calls goes back to where it came from
    m.bios_call = [](int, DcBiosRegs&) {};
    m.PrepareBios();
    Put(m, 0x8C010000, {0xAFFE, 0x0009}), Put(m, 0x8C020000, {0x430B, 0x0009, 0xAFFE, 0x0009});     // jsr @r3
    Start(m, 0x8C020000);
    m.cpu.r[3] = m.BiosHost().call_address[0];
    m.Run(m.now() + 1000);
    CHECK(m.cpu.pc >= 0x8C020004 && m.cpu.pc < 0x8C020008);
}

// The processor's transfers and registers in all the forms the demo doesn't use
static void CheckMoreTransfers()
{
    auto p = std::make_unique<DcMachine>();
    DcMachine& m = *p;
    auto channel1 = [&](uint32_t from, uint32_t to, uint32_t count, uint32_t control) {
        m.Write(0xFFA0001C, 0, 4), m.Write(0xFFA00010, from, 4), m.Write(0xFFA00014, to, 4), m.Write(0xFFA00018, count, 4), m.Write(0xFFA0001C, control, 4);
    };
    for (uint32_t i = 0; i < 8; i++) m.Write(0x8C100000 + i * 4, 0x11110000 + i, 4);
    m.Write(0xFFA00040, 1, 4);
    channel1(0x8C10001C, 0x8C20001C, 8, 0xA431);    // both addresses count down
    CHECK(Word(m, 0x8C200000) == 0x11110000 && Word(m, 0x8C20001C) == 0x11110007 && Word(m, 0x8C200020) == 0 && m.dma[1].source == 0x8C0FFFFC);
    channel1(0x8C100000, 0x8C300000, 2, 0x5401);    // 8 bytes a unit
    CHECK(Word(m, 0x8C30000C) == 0x11110003 && Word(m, 0x8C300010) == 0);
    const uint64_t t = m.now();
    channel1(0x8C100000, 0x8C300100, 0, 0x0411);    // a count of 0 means 16777216
    CHECK(m.due[DC_EV_DMAC] == t + 0x1000000ull * 8);
    // flags that can only be cleared: writing 1 doesn't set them
    m.Write(0xFFA0003C, 2, 4), m.Write(0xFFD8001C, 0x100, 2);
    CHECK(m.dma[3].control == 0 && m.Read(0xFFD8001C, 2) == 0);
    CHECK(!(m.dma[1].control & 2));                 // still on its way
    auto wait = [&] { m.stopped = true, m.Run(m.now() + 1000), m.stopped = false; };
    m.Write(0xFFA0001C, 0x0410, 4), wait();         // switched off: that end is never told
    CHECK(!(m.dma[1].control & 2) && m.dma_end[1] == DC_NEVER);
    // two at once: each is told at its own end
    channel1(0x8C100000, 0x8C300100, 50, 0x0411);
    m.Write(0xFFA00030, 0x8C100000, 4), m.Write(0xFFA00034, 0x8C300200, 4), m.Write(0xFFA00038, 100, 4), m.Write(0xFFA0003C, 0x0411, 4);
    m.stopped = true, m.Run(m.now() + 600), m.stopped = false;
    CHECK((m.dma[1].control & 2) && !(m.dma[3].control & 2));
    wait();
    CHECK(m.dma[3].control & 2);
    // its control written once more while it moves: it doesn't begin again
    channel1(0x8C100000, 0x8C300100, 50, 0x5431);
    const uint64_t its_end = m.dma_end[1];
    m.stopped = true, m.Run(m.now() + 100), m.stopped = false;
    m.Write(0xFFA0001C, 0x5431, 4);
    CHECK(m.dma[1].source == 0x8C100000 + 200 && m.dma_end[1] == its_end);
    wait();
    CHECK(m.dma[1].control & 2);
    {   // the console starts again while one moves: the channel is free
        auto q = std::make_unique<DcMachine>();
        DcMachine& x = *q;
        for (int turn = 0; turn < 2; turn++)
        {
            x.Write(0x8C100000, 0x55550000 + turn, 4), x.Write(0xFFA00040, 1, 4);
            x.Write(0xFFA00010, 0x8C100000, 4), x.Write(0xFFA00014, 0x8C200000, 4), x.Write(0xFFA00018, 100, 4), x.Write(0xFFA0001C, 0x0431, 4);
            CHECK(Word(x, 0x8C200000) == 0x55550000u + uint32_t(turn));
            x.Reset();
        }
    }
    for (const uint32_t size : {1u, 2u})            // a byte or two at a time: that many bytes, no more
    {
        m.Write(0x8C340000, 0, 4), m.Write(0x8C340004, 0, 4);
        channel1(0x8C100004, 0x8C340000, 3, 0x5401 | size << 4), wait();
        CHECK(Word(m, 0x8C340000) == (size == 1 ? 0x110001u : 0x11110001u) && Word(m, 0x8C340004) == (size == 1 ? 0u : 2u));
    }
    m.Write(0xFFA00040, 0, 4);                      // the whole unit off: it waits, and starts when that goes on. Counts have 24 bits
    channel1(0x8C100008, 0x8C350000, 0xFF000001, 0x5431);
    CHECK(Word(m, 0x8C350000) == 0 && Word(m, 0xFFA00018) == 1);
    m.Write(0xFFA00040, 1, 4), wait();
    CHECK(Word(m, 0x8C350000) == 0x11110002 && Word(m, 0x8C350004) == 0);
    m.Write(0xFFA0003C, 0, 4);
    m.Write(0xFFA0001C, 0x0413, 4);
    CHECK(m.dma[1].control & 2);
    m.Write(0xFFA0001C, 0x0410, 4);
    CHECK(!(m.dma[1].control & 2));
    // each store queue has a target of its own
    m.Write(0xFF000038, 0x10, 4), m.Write(0xFF00003C, 0x0C, 4);
    for (uint32_t i = 0; i < 8; i++) m.Write(0xE0000020 + i * 4, 0x22220000 + i, 4);
    DcPref(&m.cpu, 0xE0400020);
    CHECK(Word(m, 0x8C400020) == 0x22220000 && Word(m, 0x8C40003C) == 0x22220007);
    // single writes for the graphics chip gather until 32 bytes are there, and go to where the first one belongs
    for (uint32_t i = 0; i < 8; i++) m.Write(0xB1000040 + i * 4, 0x33330000 + i, 4);
    CHECK(Word(m, 0xA4000040) == 0x33330000 && Word(m, 0xA400005C) == 0x33330007 && Word(m, 0xA4000060) == 0);
    m.Write(0xB1000080, 0x44440000, 4), m.Write(0xB1000098, 0x44440006, 4);
    CHECK(Word(m, 0xA4000080) == 0);                // (not before the last word)
    // the store queues: seen at every 64 bytes of E0000000 to E3FFFFFF, and readable
    m.Write(0xE3FFFFC4, 0x66660001, 4), m.Write(0xE0000024, 0x66660002, 4);
    CHECK(Word(m, 0xE0000004) == 0x66660001 && Word(m, 0xE2000024) == 0x66660002 && m.Read(0xE1000006, 2) == 0x6666);
    // the memory in the processor's cache: two pieces, told apart by bit 13 of the address or, if the program says so, bit 25
    m.Write(0x7C000010, 1, 4), m.Write(0x7C002010, 2, 4);
    CHECK(Word(m, 0x7C000010) == 1 && Word(m, 0x7C002010) == 2 && Word(m, 0x7E000010) == 1 && Word(m, 0x7C001010) == 1);
    m.Write(0xFF00001C, 0x8A8, 4);
    CHECK(Word(m, 0xFF00001C) == 0xA0);             // ("empty the caches" reads as 0)
    CHECK(Word(m, 0x7C000010) == 1 && Word(m, 0x7C002010) == 1 && Word(m, 0x7E000010) == 2);
    m.Write(0xFF00001C, 0, 4);
    // a transfer into the graphics chip and one of the controllers' are over: the count is 0, the start registers too
    m.Write(0xFFA00020, 0x8C100000, 4), m.Write(0xFFA00028, 5, 4), m.Write(0xA05F6800, 0x11000000, 4), m.Write(0xA05F6804, 0x20, 4), m.Write(0xA05F6808, 1, 4);
    m.Write(0x8C110000, 0x80000700, 4), m.Write(0xA05F6C04, 0x0C110000, 4), m.Write(0xA05F6C14, 1, 4), m.Write(0xA05F6C18, 1, 4);
    CHECK(Word(m, 0xA05F6808) == 1 && Word(m, 0xA05F6C18) == 1);
    m.stopped = true, m.Run(m.now() + 10000), m.stopped = false;
    CHECK(Word(m, 0xA05F6808) == 0 && Word(m, 0xA05F6C18) == 0 && m.dma[2].count == 0 && (m.dma[2].control & 2));
    m.Write(0xFFD80010, 5, 2), m.Write(0xFFD8000C, 7, 4), m.Write(0xFFD80004, 1, 1);     // a timer counted by a clock that isn't connected
    m.stopped = true, m.Run(m.now() + 100000), m.stopped = false;
    CHECK(Word(m, 0xFFD8000C) == 7);
    // the battery clock's halves, the cable (VGA: both bits 0, whatever was written), where the object list starts
    const uint32_t seconds = m.clock_base + uint32_t(m.now() / DC_CLOCK);
    CHECK(Word(m, 0xA0710000) == seconds >> 16 && Word(m, 0xA0710004) == (seconds & 0xFFFF) && seconds >> 16 != (seconds & 0xFFFF));
    m.Write(0xFF800030, 0xF00, 4);
    CHECK(Word(m, 0xFF800030) == 0xC00);
    m.Write(0xA05F8164, 0x123400, 4), m.Write(0xA05F8144, 0x80000000, 4);
    CHECK(Word(m, 0xA05F8134) == 0x123400 >> 2);
    // to the sound chip: longer than 2 MB, and "switch off when done"
    for (const uint32_t once : {0u, 1u << 31})
    {
        auto q = std::make_unique<DcMachine>();
        DcMachine& x = *q;
        x.Write(0x8C300000, 0x44440000 + (once >> 31), 4);
        const uint32_t set[7] = {0x00800000, 0x8C100000, 0x200020 | once, 0, 0, 1, 1};
        for (uint32_t i = 0; i < 7; i++) x.Write(0xA05F7800 + i * 4, set[i], 4);
        CHECK(Word(x, 0xA0800000) == 0x44440000 + (once >> 31) && x.due[DC_EV_G2_0] == x.now() + 0x200020ull * 8);
        CHECK(Word(x, 0xA05F7814) == (once ? 0u : 1u));
    }
}

// Requests to a memory unit that would reach past its 128 KB, or past the block they name
static void CheckKeyboard()
{
    auto p = std::make_unique<DcMachine>();
    DcMachine& m = *p;
    // one request to port B's main device: a list of its header, where the answer goes, and the request itself
    auto ask = [&](uint8_t command, uint8_t address, uint32_t function) {
        m.Write(0x8C100000, 0x80010001, 4), m.Write(0x8C100004, 0x0C200000, 4);
        m.Write(0x8C100008, uint32_t(command) | uint32_t(address) << 8 | 0x01000000, 4), m.Write(0x8C10000C, function, 4);
        for (uint32_t i = 0; i < 32; i++) m.Write(0x8C200000 + i * 4, 0xCCCCCCCC, 4);
        m.due[DC_EV_MAPLE] = DC_NEVER;
        m.Write(0xA05F6C04, 0x0C100000, 4), m.Write(0xA05F6C14, 1, 4), m.Write(0xA05F6C18, 1, 4);
        return Word(m, 0x8C200000);
    };
    CHECK(ask(1, 0x60, 0) == 0xFFFFFFFF);           // nobody there
    m.keyboard[1].connected = m.pad[1].connected = m.vmu[1].connected = true;
    CHECK(ask(1, 0x60, 0) == 0x1C600005 && Word(m, 0x8C200004) == 0x40000000 && (Word(m, 0x8C200008) & 0xFF) == 2);
    CHECK((ask(2, 0x60, 0) & 0xFF) == 6 && Word(m, 0x8C200004) == 0x40000000);     // the long form of the same
    m.keyboard[1].shift = 2, m.keyboard[1].keys[0] = 4, m.keyboard[1].keys[5] = 0x28;
    CHECK(ask(9, 0x60, 0x40000000) == 0x03600008 && Word(m, 0x8C200004) == 0x40000000 && Word(m, 0x8C200008) == 0x00040002 && Word(m, 0x8C20000C) == 0x28000000 && Word(m, 0x8C200010) == 0xCCCCCCCC);
    CHECK((ask(9, 0x60, 0x01000000) & 0xFF) == 0xFE && (ask(12, 0x60, 0x40000000) & 0xFF) == 0xFD && ask(3, 0x60, 0) == 0x00600007);
    CHECK(ask(1, 0x41, 0) == 0xFFFFFFFF);           // a keyboard has no memory unit
    m.keyboard[1].connected = false;
    CHECK(ask(9, 0x60, 0x01000000) == 0x03610008);  // the controller again, with its memory unit
}

static void CheckVmuGuards()
{
    auto p = std::make_unique<DcMachine>();
    DcMachine& m = *p;
    m.pad[0].connected = m.vmu[0].connected = true;
    DcVmu_Format(m.vmu[0]);
    for (size_t i = 0; i < m.vmu[0].data.size(); i++) m.vmu[0].data[i] = uint8_t(i / 512 + 1);
    const std::vector<uint8_t> before = m.vmu[0].data;
    // sends `data` words of 77h to a block and part of it (or asks for that block); returns the answer's first byte
    auto ask = [&](uint32_t command, uint32_t block, uint32_t part, uint32_t data) {
        const uint32_t n = 3 + data;
        m.Write(0x8C100000, 0x80000000 | (n - 1), 4), m.Write(0x8C100004, 0x0C200000, 4);
        m.Write(0x8C100008, command | 0x01 << 8 | (n - 1) << 24, 4), m.Write(0x8C10000C, 0x02000000, 4);
        m.Write(0x8C100010, part << 8 | (block >> 8) << 16 | (block & 255) << 24, 4);
        for (uint32_t i = 0; i < data; i++) m.Write(0x8C100014 + i * 4, 0x77777777, 4);
        m.due[DC_EV_MAPLE] = DC_NEVER;
        m.Write(0xA05F6C04, 0x0C100000, 4), m.Write(0xA05F6C14, 1, 4), m.Write(0xA05F6C18, 1, 4);
        return Word(m, 0x8C200000) & 0xFF;
    };
    constexpr uint32_t READ = 11, WRITE = 12, DONE = 7, DATA = 8, REFUSED = 0xFB;
    CHECK(ask(READ, 255, 0, 0) == DATA && Word(m, 0x8C20000C) == 0x00000000 && Word(m, 0x8C200008) == 0xFF000000);
    CHECK(ask(READ, 254, 0, 0) == DATA && Word(m, 0x8C20000C) == 0xFFFFFFFF);
    CHECK(ask(READ, 256, 0, 0) == REFUSED && ask(READ, 0xFFFF, 0, 0) == REFUSED);
    CHECK(ask(WRITE, 256, 0, 32) == REFUSED && ask(WRITE, 5, 4, 32) == REFUSED);
    CHECK(ask(WRITE, 255, 5, 32) == REFUSED && ask(WRITE, 255, 255, 0) == REFUSED);     // (behind the block: "what is left of it" isn't below zero)
    CHECK(ask(WRITE, 5, 3, 33) == REFUSED && ask(WRITE, 5, 0, 129) == REFUSED && ask(WRITE, 255, 3, 253) == REFUSED);
    CHECK(m.vmu[0].data == before);                 // nothing was touched
    m.vmu[0].changed = false;
    CHECK(ask(WRITE, 5, 3, 32) == DONE && m.vmu[0].changed);
    size_t changed = 0;
    for (size_t i = 0; i < before.size(); i++) changed += m.vmu[0].data[i] != before[i];
    CHECK(changed == 128 && m.vmu[0].data[5 * 512 + 384] == 0x77 && m.vmu[0].data[6 * 512 - 1] == 0x77);
    CHECK(ask(WRITE, 255, 0, 128) == DONE && m.vmu[0].data[131071] == 0x77);
}

// What the controllers' wires carry beyond one request for the buttons: lists of several, places that aren't requests, what a device
// says about itself, and requests that are too short or not for it
static void CheckMaple()
{
    auto p = std::make_unique<DcMachine>();
    DcMachine& m = *p;
    m.pad[2].connected = m.vmu[2].connected = true;
    DcVmu_Format(m.vmu[2]);
    constexpr uint32_t LIST = 0x8C100000, OUT = 0x8C200000, PAD = 0xA0, UNIT = 0x81;
    auto run = [&] { m.due[DC_EV_MAPLE] = DC_NEVER, m.Write(0xA05F6C04, LIST & 0x1FFFFFFF, 4), m.Write(0xA05F6C14, 1, 4), m.Write(0xA05F6C18, 1, 4); };
    // one request; returns the answer's first word
    auto ask = [&](uint32_t command, uint32_t to, std::initializer_list<uint32_t> data) {
        uint32_t at = LIST + 12;
        m.Write(LIST, 0x80000000 | uint32_t(data.size()), 4), m.Write(LIST + 4, OUT & 0x1FFFFFFF, 4);
        m.Write(LIST + 8, command | to << 8 | uint32_t(data.size()) << 24, 4);
        for (const uint32_t w : data) m.Write(at, w, 4), at += 4;
        for (uint32_t i = 0; i < 0x240; i += 4) m.Write(OUT + i, 0xCCCCCCCC, 4);
        run();
        return Word(m, OUT);
    };
    // buttons and axes, each in its place: right and left lever, then two sticks
    m.pad[2].buttons = 0x0104, m.pad[2].right = 1, m.pad[2].left = 2, m.pad[2].x = 3, m.pad[2].y = 4, m.pad[2].x2 = 5, m.pad[2].y2 = 6;
    CHECK(ask(9, PAD, {0x01000000}) == 0x03A10008 && Word(m, OUT + 4) == 0x01000000 && Word(m, OUT + 8) == 0x0201FEFB && Word(m, OUT + 12) == 0x06050403);
    CHECK((ask(9, PAD, {0x02000000}) & 0xFF) == 0xFE && (ask(9, PAD, {}) & 0xFF) == 0xFE);     // asked for what it isn't
    CHECK(ask(9, 0x20, {0x01000000}) == 0xFFFFFFFF && ask(1, 0x82, {}) == 0xFFFFFFFF);         // another port; the second place, where nothing is
    // what they say they are
    CHECK(ask(1, PAD, {}) == 0x1CA10005 && Word(m, OUT + 4) == 0x01000000 && Word(m, OUT + 8) == 0xFE060F00 && m.Read(OUT + 20, 1) == 0xFF && m.Read(OUT + 22, 4) == 0x746E6F43);
    CHECK(ask(1, UNIT, {}) == 0x1C810005 && Word(m, OUT + 4) == 0x0E000000 && Word(m, OUT + 8) == 0x403F7E7E && Word(m, OUT + 12) == 0x00100500 && Word(m, OUT + 16) == 0x00410F00);
    // where the memory unit keeps its things: the root 255, the table 254, the directory from 253 down, 13 blocks of it, 200 for the player
    CHECK(ask(10, UNIT, {0x02000000, 0}) == 0x07810008 && Word(m, OUT + 8) == 255 && Word(m, OUT + 12) == (254u << 16 | 255) && Word(m, OUT + 16) == (253u << 16 | 1)
          && Word(m, OUT + 20) == 13 && Word(m, OUT + 24) == (31u << 16 | 200));
    // too short to name a block: refused, whatever lies behind the request; a picture that isn't whole isn't shown
    CHECK((ask(11, UNIT, {0x02000000}) & 0xFF) == 0xFB && (ask(12, UNIT, {0x02000000}) & 0xFF) == 0xFB);
    m.vmu[2].changed = false;
    CHECK((ask(12, UNIT, {0x04000000, 0, 0x12345678}) & 0xFF) == 7 && m.vmu[2].screen_updates == 0 && !m.vmu[2].changed);
    // a list: a word that is no request (kind 7: do nothing) takes one word, and the list goes on until its last one
    const uint32_t list[] = {0x00000700, 0x00000000, OUT & 0x1FFFFFFF, 0x00000003 | PAD << 8, 0x80000001, (OUT & 0x1FFFFFFF) + 0x20, 0x01000009 | PAD << 8, 0x01000000,
                             0x80000000, (OUT & 0x1FFFFFFF) + 0x40, 0x00000003 | PAD << 8};
    for (uint32_t i = 0; i < std::size(list); i++) m.Write(LIST + i * 4, list[i], 4);
    for (uint32_t i = 0; i < 0x60; i += 4) m.Write(OUT + i, 0xCCCCCCCC, 4);
    run();
    CHECK(Word(m, OUT) == 0x00A10007 && Word(m, OUT + 0x20) == 0x03A10008 && Word(m, OUT + 0x40) == 0xCCCCCCCC);
    // switched off: nothing is asked, by the program or at the picture's end, and nobody waits for an end that never comes
    m.Write(OUT, 0, 4);
    m.due[DC_EV_MAPLE] = DC_NEVER;
    m.Write(0xA05F6C18, 0, 4), m.Write(0xA05F6C14, 0, 4), m.Write(0xA05F6C10, 1, 4), m.Write(0xA05F6C18, 1, 4);
    CHECK(Word(m, OUT) == 0 && Word(m, 0xA05F6C18) == 0 && m.due[DC_EV_MAPLE] == DC_NEVER);
    Put(m, 0x8C010000, {0xAFFE, 0x0009});
    Start(m, 0x8C010000);
    m.Run(m.now() + DC_CLOCK / 30);
    CHECK(m.frames > 0 && Word(m, OUT) == 0);
}

// The registers of the system chip and the graphics chip that only say something, and transfers that are switched off
static void CheckChips()
{
    auto p = std::make_unique<DcMachine>();
    DcMachine& m = *p;
    m.irq_state[2] = 1;                             // the first of the three words says that the third holds something
    CHECK(Word(m, 0xA05F6900) == 1u << 31 && Word(m, 0xA05F6908) == 1);
    m.irq_state[2] = 0;
    m.Write(0xA05F688C, 1, 4), m.Write(0xA05F689C, 0, 4), m.Write(0xA05F7880, 0, 4);
    CHECK(Word(m, 0xA05F688C) == 0 && Word(m, 0xA05F689C) == 0x0B && Word(m, 0xA05F7880) == 0x12);
    m.Write(0xA05F8000, 0, 4), m.Write(0xA05F8004, 0, 4), m.Write(0xA05F8050, 0x200000, 4);
    CHECK(Word(m, 0xA05F8000) == 0x17FD11DB && Word(m, 0xA05F8004) == 0x11 && Word(m, 0xA05F8114) == 0x200000);
    // the graphics chip's own transfer: the other way, with its time; and off
    m.Write(0xA5001000, 0xCAFE0001, 4), m.Write(0xA500101C, 0xCAFE0002, 4);
    m.Write(0xA05F7C00, 0x05001000, 4), m.Write(0xA05F7C04, 0x0C300000, 4), m.Write(0xA05F7C08, 0x20, 4), m.Write(0xA05F7C0C, 1, 4);
    m.Write(0xA05F7C18, 1, 4);
    CHECK(Word(m, 0x8C300000) == 0 && Word(m, 0xA05F7C18) == 0);
    m.Write(0xA05F7C14, 1, 4), m.Write(0xA05F7C18, 1, 4);
    CHECK(Word(m, 0x8C300000) == 0xCAFE0001 && Word(m, 0x8C30001C) == 0xCAFE0002 && Word(m, 0xA05F7C18) == 1 && m.due[DC_EV_PVR_DMA] == m.now() + 0x20);
    for (uint32_t c = 0; c < 4; c++)                // the four of the expansion bus, off
    {
        const uint32_t at = 0xA05F7800 + c * 0x20;
        m.Write(at, 0x0C300000, 4), m.Write(at + 4, 0x0C300100, 4), m.Write(at + 8, 0x20, 4), m.Write(at + 0x18, 1, 4);
        CHECK(Word(m, at + 0x18) == 0 && Word(m, 0x8C300000) == 0xCAFE0001 && m.due[DC_EV_G2_0 + c] == DC_NEVER);
    }
    // channel 2 out of a place that isn't main memory; into the lists, longer than their 8 MB of addresses; and film pictures
    m.Write(0xFFA00020, 0x04000000, 4), m.Write(0xA05F6800, 0x11000000, 4), m.Write(0xA05F6804, 0x20, 4), m.Write(0xA05F6808, 1, 4);
    CHECK(m.unknown.size() == 1 && m.unknown.count(0x04000000));
    m.due[DC_EV_CH2] = DC_NEVER;
    m.Write(0xFFA00020, 0x8C400000, 4), m.Write(0xA05F6800, 0x10000000, 4), m.Write(0xA05F6804, 0x800020, 4), m.Write(0xA05F6808, 1, 4);
    CHECK(m.unknown.size() == 1 && Word(m, 0xA05F8138) == 0x800020);
    Send(m, {0});                                   // (one piece more by a store queue)
    CHECK(Word(m, 0xA05F8138) == 0x800040);
    m.Write(0xFF000038, 0x10, 4), DcPref(&m.cpu, 0xE0800000);
    CHECK(m.unknown.count(0x10800000) && Word(m, 0xA05F8138) == 0x800040);
    // a list begins only with the register's upper bit, which reads as 0 then
    m.Write(0xA05F8128, 0x300000, 4), m.Write(0xA05F8144, 1, 4);
    CHECK(Word(m, 0xA05F8138) == 0x800040);
    m.Write(0xA05F8144, 0x80000000, 4);
    CHECK(Word(m, 0xA05F8138) == 0x300000 && Word(m, 0xA05F8144) == 0);
    // "between pictures" as a piece in the middle of the lines, where the program puts its end behind its beginning
    m.Write(0xA05F80CC, 200 << 16 | 10, 4);
    Put(m, 0x8C010000, {0xAFFE, 0x0009});
    Start(m, 0x8C010000);
    const uint64_t line = 858 * DC_CLOCK / 13'500'000, from = m.frame_start;
    for (const uint32_t at : {5u, 100u, 230u})
    {
        m.Run(from + at * line + line / 2);
        CHECK(Word(m, 0xA05F810C) == (at | (at == 100 ? 1u << 13 | 1u << 11 : 0)));
    }
    // two half pictures of one line together: each still has one, so time goes on
    m.Write(0xA05F80D0, 0x110, 4), m.Write(0xA05F80D8, 857, 4);
    m.Run(m.now() + line);                          // (the lines that had passed count one by one first)
    const uint32_t field = m.field;
    m.Run(m.now() + 100 * line);
CHECK(m.field - field >= 99 && m.field - field <= 101);
}

// What the graphics chip is sent: a list has an end, and some headers are two pieces long
static void CheckLists()
{
    DcTa ta;
    DcScene scene;
    uint32_t piece[8] = {0x80000000};
    auto send = [&] { return ta.Piece(reinterpret_cast<const uint8_t*>(piece)); };
    ta.Begin(0);
    for (uint32_t i = 0; i < (32u << 20) / 32; i++) send();
    piece[0] = 0;
    CHECK(send() == -1);                            // the 32 MB are full: not even the list's end is taken
    ta.Begin(0);
    // brightness instead of colours, with two volumes: the colours come in a second piece, which starts with a 0 here
    const uint32_t head[8] = {0x80000000 | 0x40 | 2 << 4, 7u << 29, 1u << 29 | 2 << 22, 0, 1u << 29, 0, 0, 0};
    std::memcpy(piece, head, 32);
    CHECK(send() == -1);
    const float faces[8] = {0, 0.5f, 0.25f, 0.125f, 1, 1, 1, 1};
    std::memcpy(piece, faces, 32);
    CHECK(send() == -1);
    for (int i = 0; i < 3; i++)
    {
        const uint32_t v[8] = {i == 2 ? 0xF0000000u : 0xE0000000u, F(i == 1 ? 8.f : 0), F(i == 2 ? 8.f : 0), F(1), F(1), F(1), 0, 0};
        std::memcpy(piece, v, 32);
        CHECK(send() == -1);
    }
    piece[0] = 0;
    CHECK(send() == DC_LIST_OPAQUE);
    CHECK(ta.Take(0, scene) && scene.vertices.size() == 3 && scene.vertices[0].base[1] == 0.5f && scene.vertices[2].base[3] == 0.125f);
}

// Every form of header and corner, by what comes out for it: how many pieces it takes, and what stands where
static void CheckCornerForms()
{
    constexpr uint32_t UV16 = 1, OFFSET = 4, TEXTURE = 8, FLOATS = 1 << 4, BRIGHT = 2 << 4, TWO = 0x40;
    DcTa ta;
    DcScene scene;
    bool quiet = true;                              // nothing but the list's end is told
    const auto send = [&](std::initializer_list<uint32_t> words) {
        uint32_t piece[8] = {};
        std::copy(words.begin(), words.end(), piece);
        return ta.Piece(reinterpret_cast<const uint8_t*>(piece));
    };
    const auto also = [&](std::initializer_list<uint32_t> words) { quiet &= send(words) == -1; };
    const auto uv = [](float u, float v) { return (F(u) & 0xFFFF0000) | F(v) >> 16; };
    const auto is = [](const float* c, float a, float r, float g, float b) { return c[0] == a && c[1] == r && c[2] == g && c[3] == b; };
    // a second piece begins with 0 wherever it can: taken for a piece of its own it would end the list
    for (const uint32_t form : {TEXTURE | OFFSET | BRIGHT, TEXTURE | OFFSET | FLOATS, TEXTURE | TWO, TWO, TWO | BRIGHT, TEXTURE | TWO | BRIGHT, TEXTURE | UV16, TEXTURE | UV16 | TWO, FLOATS})
    {
        const uint32_t colours = form & 0x30;
        const bool two = form & TWO, textured = form & TEXTURE, long_head = colours == BRIGHT && (two || (textured && (form & OFFSET)));
        ta.Begin(0), quiet = true;
        also({0x80000000 | form, 0, 0, 0, 0, 0, 0, 0});
        // (its colours: the surface's, then the second colour's or the second set's)
        if (long_head) also({0, F(1), F(0.5f), F(0.25f), 0, F(0.5f), F(1), F(0.5f)});
        for (uint32_t i = 0; i < 3; i++)
        {
            const uint32_t head = i == 2 ? 0xF0000000 : 0xE0000000, x = F(float(i)), y = F(float(i * i)), z = F(1);
            const float k = float(i + 1);
            if (!textured)
                if (colours == FLOATS) also({head, x, y, z, F(0.25f), F(0.5f), F(0.75f), F(2)});
                else if (colours == BRIGHT) also({head, x, y, z, F(0.5f), F(0.25f), 0, 0});
                else also({head, x, y, z, 0xFF0000FF, 0x00FF0000, 0, 0});
            else
            {
                const uint32_t u = form & UV16 ? uv(k, k + 4) : F(k), v = form & UV16 ? 0 : F(k + 4);
                if (colours == FLOATS) also({head, x, y, z, u, v, 0, 0}), also({0, F(0.5f), F(0.75f), F(-1), F(1), F(0.25f), F(0.5f), F(0.75f)});
                else also({head, x, y, z, u, v, colours ? F(0.5f) : 0xFF0000FF, colours ? F(0.25f) : 0x00FF0000});
                if (two) also({form & UV16 ? uv(k - 1, k + 16) : F(k - 1), form & UV16 ? 0 : F(k + 16), colours ? F(1) : 0x00FF00FF, colours ? F(0) : 0xFF000000, 0, 0, 0, 0});
            }
        }
        CHECK(send({0}) == DC_LIST_OPAQUE && quiet);
        CHECK(ta.Take(0, scene) && scene.vertices.size() == 3 && scene.inside.size() == (two ? 3u : 0u));
        if (scene.vertices.size() != 3 || scene.inside.size() != (two ? 3u : 0u)) continue;
        const DcVertex& c = scene.vertices[2];
        CHECK(c.x == 2 && c.y == 4 && (!textured || (c.u == 3 && c.v == 7)));
        if (colours == FLOATS) CHECK(textured ? is(c.base, 0, 0.5f, 0.75f, 0) && is(c.offset, 1, 0.25f, 0.5f, 0.75f) : is(c.base, 0.25f, 0.5f, 0.75f, 1));
        else if (colours == BRIGHT) CHECK(is(c.base, 0, 0.5f, 0.25f, 0.125f) && (two || is(c.offset, 0, 0.125f, 0.25f, 0.125f)));
        else CHECK(is(c.base, 1, 0, 0, 1) && (!textured || is(c.offset, 0, 1, 0, 0)));
        if (!two) continue;
        const DcInside& d = scene.inside[2];
        CHECK(!textured || (d.u == 2 && d.v == 19));
        if (colours == BRIGHT) CHECK(textured ? is(d.base, 0, 0.5f, 1, 0.5f) : is(d.base, 0, 0.125f, 0.25f, 0.125f));
        else CHECK(textured ? is(d.base, 0, 1, 0, 1) && is(d.offset, 1, 0, 0, 0) : is(d.base, 0, 1, 0, 0));
    }
    // a sprite: two pieces a corner set, the fourth corner's depth and texture place follow from the others. One without an area is nothing,
    // and the bit for a second set means nothing with it. A header's own list counts only when none is open
    ta.Begin(0), quiet = true;
    also({0xA0000000 | TEXTURE | UV16 | TWO, 0, 0, 0, 0xFF00FF00, 0, 0, 0});
    also({0xF0000000, F(0), F(8), F(1), F(0), F(0), F(2), F(8)}), also({0, F(4), F(8), F(8), 0, uv(1, 2), uv(3, 4), uv(5, 8)});
    also({0xA0000000 | 1 << 24, 0, 0, 0, 0xFF00FF00, 0, 0, 0});
    also({0xF0000000, F(0), F(0), F(1), F(1), F(1), F(1), F(2)}), also({F(2), F(1), F(3), F(3), 0, 0, 0, 0});
    CHECK(send({0}) == DC_LIST_OPAQUE && quiet && ta.Take(0, scene) && scene.lists[DC_LIST_OPAQUE].size() == 1 && scene.vertices.size() == 6 && scene.inside.empty());
    if (scene.vertices.size() == 6)
    {
        const DcVertex& c = scene.vertices[5];
        CHECK(!scene.lists[DC_LIST_OPAQUE][0].two_sets() && c.x == 8 && c.y == 8 && c.z == 3 && c.u == 3 && c.v == 6 && scene.vertices[4].u == 5);
    }
    // a volume's triangle takes two pieces too; here the second one begins with a 0
    ta.Begin(0), quiet = true;
    also({0x81000000, 0, 0, 0, 0, 0, 0, 0});
    also({0xF0000000, F(1), F(2), F(3), F(4), F(5), F(6), F(7)}), also({0, F(9), 0, 0, 0, 0, 0, 0});
    CHECK(send({0}) == DC_LIST_OPAQUE_VOLUME && quiet && ta.Take(0, scene) && scene.vertices.size() == 3 && scene.vertices[2].x == 7 && scene.vertices[2].z == 9);
    // places for lists: a program uses a few in turn; what was left behind long ago is gone, the newest never is
    for (uint32_t i = 0; i < 100; i++) ta.Begin(i << 20);
    size_t kept = 0;
    for (uint32_t i = 0; i < 100; i++) kept += ta.Take(i << 20, scene);
    CHECK(kept >= 1 && kept <= 16 && ta.Take(99 << 20, scene));
}

// Every way to shade, blend, compare and store a dot, each against a value worked out by hand
static void CheckDotForms()
{
    constexpr uint32_t AT = 0x300000, TEX = AT >> 3, PLAIN = 1u << 26, ALPHA = 1 << 20, OPAQUE = 1u << 29 | 2 << 22;
    // a surface over the whole picture at one depth; u and v are the same in every dot
    const auto surface = [](Scene& s, uint32_t list, uint32_t mode, uint32_t tsp, uint32_t tcw, uint32_t colour, float depth = 1, float u = 0, float v = 0) {
        Send(s.m, {0x80000000 | list << 24 | (tcw ? 8u : 0u), mode << 29, tsp, tcw, 0, 0, 0, 0});
        for (int i = 0; i < 3; i++) Send(s.m, {i == 2 ? 0xF0000000u : 0xE0000000u, F(i == 2 ? 64.f : 0), F(i == 1 ? 64.f : 0), F(depth), F(u), F(v), colour, 0});
    };
    const auto end = [](Scene& s) { Send(s.m, {0}); };
    {   // the eight factors, on each side: (surface * its factor) + (what is there * its factor)
        const uint32_t src = 0x40801020, dst = 0xC0204080;
        const auto part = [](uint32_t c, int i) { return float(c >> (24 - 8 * i) & 255) / 255; };
        int wrong = 0;
        for (uint32_t a = 0; a < 8; a++)
            for (uint32_t b = 0; b < 8; b++)
            {
                Scene s;
                surface(s, 0, 7, OPAQUE | ALPHA, 0, dst), end(s);
                surface(s, 2, 6, a << 29 | b << 26 | 2 << 22 | ALPHA, 0, src, 2);
                s.Draw();
                const uint32_t got = s.Dot(4, 4);
                for (int i = 0; i < 4; i++)
                {
                    const float sa = part(src, 0), da = part(dst, 0), si = part(src, i), di = part(dst, i);
                    const float f[2][8] = {{0, 1, di, 1 - di, sa, 1 - sa, da, 1 - da}, {0, 1, si, 1 - si, sa, 1 - sa, da, 1 - da}};
                    const float want = std::min(1.f, si * f[0][a] + di * f[1][b]) * 255;
                    wrong += std::abs(float(got >> (24 - 8 * i) & 255) - want) > 1;
                }
            }
        CHECK(wrong == 0);
    }
    {   // the eight comparisons, with a farther, an equal and a nearer surface behind the first
        const uint32_t passes[8] = {0, 1, 2, 3, 4, 5, 6, 7};    // bit 0: farther, bit 1: equal, bit 2: nearer
        for (uint32_t mode = 0; mode < 8; mode++)
            for (int k = 0; k < 3; k++)
            {
                Scene s;
                surface(s, 0, 7, OPAQUE, 0, 0xFFFF0000, 2), surface(s, 0, mode, OPAQUE, 0, 0xFF0000FF, float(k + 1)), s.Draw();
                CHECK((s.Dot(4, 4) & 0xFFFFFF) == (passes[mode] >> k & 1 ? 0x0000FFu : 0xFF0000u));
            }
    }
    for (const uint32_t alpha : {0x7Fu, 0x80u, 0x81u})      // surfaces with holes: a dot counts from this alpha on, and always as "nearer or equal"
    {
        Scene s;
        s.m.Write(0xA05F811C, 0x80, 4);
        surface(s, 0, 7, OPAQUE, 0, 0xFFFF0000, 2), end(s);
        surface(s, 4, 0, OPAQUE | ALPHA, 0, alpha << 24 | 0x0000FF, 2), surface(s, 4, 7, OPAQUE | ALPHA, 0, 0xFF00FF00, 1), s.Draw();
        CHECK((s.Dot(4, 4) & 0xFFFFFF) == (alpha >= 0x80 ? 0x0000FFu : 0xFF0000u));
    }
    {   // the four ways to put texture and colour together, with the texture's alpha and the colour's in use or not. 4444: alpha 6, red F, green 5
        for (uint32_t way = 0; way < 4; way++)
            for (uint32_t off = 0; off < 4; off++)  // bit 0: the texture's alpha is off, bit 1: the colour's
            {
                Scene s;
                for (uint32_t i = 0; i < 64; i++) s.m.Write(0xA4000000 + AT + i * 2, 0x6F50, 2);
                surface(s, 0, 7, OPAQUE | way << 6 | (off & 1) << 19 | (off & 2 ? 0 : ALPHA), 2u << 27 | TEX, 0x33FF66CC), s.Draw();
                const float ta = off & 1 ? 1 : 0.4f, ca = off & 2 ? 1 : 0.2f, t[3] = {1, 1 / 3.f, 0}, c[3] = {1, 0.4f, 0.8f};
                const float a[4] = {ta, ta, ca, ca * ta};
                const uint32_t got = s.Dot(4, 4);
                bool right = std::abs(float(got >> 24) - a[way] * 255) <= 1;
                for (int i = 0; i < 3; i++)
                {
                    const float mixed = way == 0 ? t[i] : way == 2 ? t[i] * ta + c[i] * (1 - ta) : t[i] * c[i];
                    right &= std::abs(float(got >> (16 - 8 * i) & 255) - mixed * 255) <= 1;
                }
                CHECK(right);
            }
    }
    const auto texel = [&](uint32_t tsp, uint32_t tcw, float u, float v, auto fill) {
        Scene s;
        fill(s.m), surface(s, 0, 7, OPAQUE | ALPHA | tsp, tcw | TEX, ~0u, 1, u, v), s.Draw();
        return s.Dot(4, 4);
    };
    {   // 1555: the upper bit is the alpha. Palettes of 16 and of 256 colours, each in its own piece of the 1024, in the four colour forms
        for (const uint32_t bit : {0u, 0x8000u})
            CHECK(texel(0, PLAIN, 0, 0, [&](DcMachine& m) { m.Write(0xA4000000 + AT, 0x7C1F | bit, 2); }) == (bit ? 0xFFFF00FF : 0x00FF00FF));
        for (const uint32_t form : {0u, 1u, 2u, 3u})
            for (const bool wide : {false, true})
            {
                const auto fill = [&](DcMachine& m) {
                    m.Write(0xA05F8108, form, 4), m.Write(0xA4000000 + AT, wide ? 0x25 : 0x5, 1);
                    m.Write(0xA05F9000 + (wide ? 0x325 : 0x2A5) * 4, form == 3 ? 0x40302010 : 0x7C1F, 4);
                };
                const uint32_t want[4] = {0x00FF00FF, 0xFF7B82FF, 0x77CC11FF, 0x40302010};
                CHECK(texel(0, wide ? 6u << 27 | 3 << 25 : 5u << 27 | 0x2A << 21, 0, 0, fill) == want[form]);
            }
    }
    {   // YUV: two dots share their colour. Brightness 128 and 64, U 160, V 64: red and blue by hand
        const auto fill = [](DcMachine& m) { m.Write(0xA4000000 + AT, 0x80A0, 2), m.Write(0xA4000002 + AT, 0x4040, 2); };
        CHECK(texel(0, PLAIN | 3u << 27, 0, 0, fill) == 0xFF28A1B7 && texel(0, PLAIN | 3u << 27, 0.125f, 0, fill) == 0xFF006177);
    }
    {   // rows of another length than the texture's (register E4, in 32 dots), as they are and compressed
        const auto far_row = [](DcMachine& m) { m.Write(0xA05F80E4, 2, 4), m.Write(0xA4000000 + AT + 64 * 2, 0x07E0, 2); };
        CHECK(texel(0, PLAIN | 1u << 25 | 1u << 27, 0, 0.125f, far_row) == 0xFF00FF00 && texel(0, PLAIN | 1u << 27, 0, 0.125f, far_row) == 0xFF000000);
        const auto packed = [](DcMachine& m) { m.Write(0xA05F80E4, 2, 4), m.Write(0xA4000000 + AT + 8, 0x07E0, 2), m.Write(0xA4000800 + AT + 32, 1, 1); };
        CHECK(texel(0, 1u << 30 | PLAIN | 1u << 25 | 1u << 27, 0, 0.25f, packed) == 0xFF00FF00);
    }
    {   // beyond the edge: again from the start, or the last dot for ever; also on the side below 0
        const auto fill = [](DcMachine& m) { for (uint32_t i = 0; i < 64; i++) m.Write(0xA4000000 + AT + i * 2, i % 8 == 7 ? 0xF800 : i % 8 == 0 ? 0x001F : 0, 2); };
        CHECK(texel(0, PLAIN | 1u << 27, 1.0f, 0, fill) == 0xFF0000FF && texel(1 << 16, PLAIN | 1u << 27, 1.0f, 0, fill) == 0xFFFF0000);
        CHECK(texel(0, PLAIN | 1u << 27, -0.05f, 0, fill) == 0xFFFF0000 && texel(1 << 16, PLAIN | 1u << 27, -0.05f, 0, fill) == 0xFF0000FF);
        CHECK(texel(1 << 15, PLAIN | 1u << 27, 1.0f, 0, fill) == 0xFF0000FF);      // (that one is for the other direction)
    }
    {   // a mix of four dots: right between two of them, and at a dot's middle that dot alone
        const auto fill = [](DcMachine& m) { for (uint32_t i = 0; i < 64; i++) m.Write(0xA4000000 + AT + i * 2, i % 8 == 1 ? 0xF800 : 0, 2); };
        CHECK(texel(1 << 13, PLAIN | 1u << 27, 0.125f, 0.5f, fill) == 0xFF800000 && texel(1 << 13, PLAIN | 1u << 27, 1.5f / 8, 0.5f, fill) == 0xFFFF0000);
        CHECK(texel(0, PLAIN | 1u << 27, 0.125f, 0.5f, fill) == 0xFFFF0000);
    }
    {   // smaller copies in front: the size across counts for both sides, whatever the other one says
        const auto fill = [](DcMachine& m) { for (uint32_t i = 0; i < 64; i++) m.Write(0xA4000000 + AT + 42 + 6 + i * 2, i == 0 ? 0xF800 : 0x001F, 2); };
        CHECK(texel(1, 1u << 31 | 1u << 27, 0, 1.0f, fill) == 0xFFFF0000 && texel(1, 1u << 31 | 1u << 27, 0, 0.5f, fill) == 0xFF0000FF);
    }
    for (const int e : {-2, 0, 3})                  // the fog table's scale is a number with an exponent of 2: distance 1.5 / 2^e there
    {
        Scene s;
        s.m.Write(0xA05F80B0, 0x0000FF, 4), s.m.Write(0xA05F80B8, 0x8000 | (uint32_t(e) & 255), 4);
        s.m.Write(0xA05F8200 + 8 * 4, 0xFFFF, 4);   // (entry 8: 1.5 to 1.5625)
        surface(s, 0, 7, 1u << 29, 0, 0xFFFF0000, std::ldexp(1.5f, -e)), s.Draw();
        CHECK((s.Dot(4, 4) & 0xFFFFFF) == 0x0000FF);
    }
    {   // half way between an entry's two values; and the form that gives the fog alone, as the surface's alpha
        for (const bool alone : {false, true})
        {
            Scene s;
            s.m.Write(0xA05F80B0, 0x0000FF, 4), s.m.Write(0xA05F80B8, 0x8000, 4), s.m.Write(0xA05F8200 + 8 * 4, 0xFF33, 4);
            surface(s, 0, 7, 1u << 29 | (alone ? 3 << 22 : 0), 0, 0xFFFF0000, 1.53125f), s.Draw();
            CHECK(s.Dot(4, 4) == (alone ? 0x990000FFu : 0xFF660099u));
        }
    }
    {   // how a dot is stored: the forms of register 48, into the picture and as a texture
        const struct { uint32_t control, bytes, want; } forms[] = {
            {0x8000, 2, 0xC108}, {0x0000, 2, 0x4108}, {1, 2, 0x8208}, {2, 2, 0x4844}, {3 | 0x40 << 16, 2, 0xC108}, {3 | 0x41 << 16, 2, 0x4108}, {4, 3, 0x804040}, {6, 4, 0x40804040}};
        for (const auto& f : forms)
            for (const bool texture : {false, true})
            {
                Scene s;
                s.m.Write(0xA05F8048, f.control, 4), s.m.Write(0xA05F8060, 0x200000 | (texture ? 1u << 24 : 0), 4);
                surface(s, 0, 7, OPAQUE | ALPHA, 0, 0x40804040), s.Draw();
                uint32_t got = 0;
                for (uint32_t i = 0; i < f.bytes; i++) got |= s.m.Read((texture ? 0xA4200000 : 0xA5200000) + 5 * 128 + 6 * f.bytes + i, 1) << i * 8;
                CHECK(got == f.want);
            }
    }
    {   // only what lies in the picture's window is stored
        Scene s;
        s.m.Write(0xA05F8068, 31 << 16 | 8, 4), s.m.Write(0xA05F806C, 31 << 16 | 4, 4);
        surface(s, 0, 7, OPAQUE, 0, 0xFFFF0000), s.Draw();
        CHECK(s.Dot(8, 4) == 0xFFFF0000 && s.Dot(7, 4) == 0 && s.Dot(8, 3) == 0);
    }
    {   // the background: its corners are the n-th triangle of a strip, with or without places in a texture; it is as far as register 88 says
        for (const bool packed_uv : {false, true})
        {
            Scene s;
            const uint32_t size = packed_uv ? 5 : 6, colour = packed_uv ? 4 : 5;       // words a corner (and 3 of the header), and where its colour is
            s.m.Write(0xA05F808C, (size - 3) << 24 | 0x1000 << 3 | 3, 4), s.m.Write(0xA05F8088, F(1), 4);
            s.m.Write(0xA5004000, 1u << 25 | (packed_uv ? 1u << 22 : 0), 4), s.m.Write(0xA5004004, OPAQUE | 1 << 6, 4), s.m.Write(0xA5004008, 1u << 27 | TEX, 4);
            for (uint32_t i = 0; i < 64; i++) s.m.Write(0xA4000000 + AT + i * 2, 0xFFFF, 2);
            const float x[6] = {0, 0, 32, 0, 0, 32}, y[6] = {0, 32, 0, 0, 32, 0};
            for (uint32_t i = 0; i < 6; i++)
            {
                const uint32_t at = 0xA500400C + i * size * 4;
                s.m.Write(at, F(x[i]), 4), s.m.Write(at + 4, F(y[i]), 4), s.m.Write(at + colour * 4, i < 3 ? 0xFFFF0000 : 0xFF00FF00, 4);
            }
            surface(s, 0, 6, OPAQUE, 0, 0xFF0000FF, 0.5f), s.Draw();
            CHECK(s.Dot(4, 4) == 0xFF00FF00);
        }
    }
    {   // who says that the program has sorted its surfaces: one register for the whole picture, or the tiles' table when another one says so
        for (const uint32_t by_tiles : {0u, 1u << 21})
        {
            Scene s;
            s.m.Write(0xA05F807C, by_tiles, 4), s.m.Write(0xA05F8098, by_tiles ? 0 : 1, 4);
            s.m.Write(0xA5100000, 1u << 31 | (by_tiles ? 1u << 29 : 0), 4), s.m.Write(0xA510000C, 0, 4);
            surface(s, 2, 7, 1u << 29 | 2 << 22, 0, 0xFFFF0000, 2), surface(s, 2, 7, 1u << 29 | 2 << 22, 0, 0xFF00FF00, 1), s.Draw();
            CHECK((s.Dot(4, 4) & 0xFFFFFF) == 0x00FF00);    // (sorted, the nearer one, the first, would lie on top)
        }
    }
}

// Video memory as the television shows it: each form of its dots, what stands between two rows, and when it is black
static void CheckShownForms()
{
    const struct { uint32_t control, dot, want; } forms[] = {
        {0 << 2 | 1, 0x4208, 0xFF808040}, {0 << 2 | 5 << 4 | 1, 0x4208, 0xFF858545}, {1 << 2 | 1, 0x8408, 0xFF808040}, {1 << 2 | 7 << 4 | 1, 0x8408, 0xFF878347},
        {2 << 2 | 1, 0x804020, 0xFF804020}, {3 << 2 | 1, 0x99804020, 0xFF804020}};
    for (const auto& f : forms)
        for (uint32_t how = 0; how < 3; how++)      // 1: the picture is switched off; 2: the screen is
        {
            auto p = std::make_unique<DcMachine>();
            DcMachine& m = *p;
            const uint32_t form = f.control >> 2 & 3, bytes = form < 2 ? 2 : form + 1;
            std::vector<uint32_t> picture;
            int wide = 0, high = 0;
            m.frame = [&](const uint32_t* dots, int w, int h) { wide = w, high = h, picture.assign(dots, dots + w * h); };
            m.Write(0xA05F8044, how == 1 ? f.control & ~1u : f.control, 4), m.Write(0xA05F8050, 0x1000, 4), m.Write(0xA05F80E8, how == 2 ? 8 : 0, 4);
            m.Write(0xA05F805C, 6u << 20 | 1 << 10 | 2, 4);        // 3 words a row, 2 rows, 5 words between them
            for (uint32_t i = 0; i < bytes; i++) m.Write(0xA5001000 + 8 * 4 + bytes + i, f.dot >> i * 8, 1);
            m.ShowFrame();
            CHECK(wide == int(12 / bytes) && high == 2);
            for (int i = 0; i < wide * high; i++) CHECK(picture[size_t(i)] == (i != wide + 1 ? (how || form > 1 ? 0xFF000000 : 0xFF000000 | (f.control >> 4 & 7) * 0x010001 | (form ? f.control >> 4 & 3 : f.control >> 4 & 7) << 8)
                                                                                 : how ? 0xFF000000 : f.want));
        }
}

// Textures and surfaces in the forms the demo doesn't show
static void CheckMoreDrawing()
{
    constexpr uint32_t AT = 0x300000, TEX = AT >> 3, RGB565 = 1u << 27, PLAIN = 1u << 26, NEAR_ONLY = 0;
    auto colour = [](Scene& s, int x, int y) { return s.Dot(x, y) & 0xFFFFFF; };
    {   // 16 dots wide, 8 high, taking turns: the second square of 8x8 lies behind the first
        Scene s;
        for (uint32_t i = 0; i < 128; i++) s.m.Write(0xA4000000 + AT + i * 2, i < 64 ? 0xF800 : 0x001F, 2);
        s.Triangle(0, 1 << 25, SOLID | 1 << 3, RGB565 | TEX | NEAR_ONLY, ~0u);     // 1 dot of the screen = 1/8 of u: 2 texels
        s.Draw();
        CHECK(colour(s, 1, 1) == 0xFF0000 && colour(s, 5, 1) == 0x0000FF && colour(s, 9, 1) == 0xFF0000);
    }
    for (const uint32_t flip : {0u, 1u << 18, 1u << 17})        // mirrored across, down, or not at all
    {
        Scene s;                                    // dots in rows; the first of each row, or the first row, is red
        for (uint32_t i = 0; i < 64; i++) s.m.Write(0xA4000000 + AT + i * 2, (flip == 1u << 17 ? i / 8 : i % 8) == 0 ? 0xF800 : 0x001F, 2);
        s.Triangle(0, 1 << 25, SOLID | flip, RGB565 | PLAIN | TEX, ~0u);
        s.Draw();
        const bool down = flip == 1u << 17;
        auto at = [&](int i) { return down ? colour(s, 3, i) : colour(s, i, 3); };
        CHECK(at(0) == 0xFF0000 && at(8) == (flip ? 0x0000FFu : 0xFF0000u) && at(15) == (flip ? 0xFF0000u : 0x0000FFu) && at(16) == 0xFF0000);
    }
    for (const bool equal : {false, true})          // "less or equal" at the same depth, and at a nearer one
    {
        Scene s;
        s.Triangle(0, 0, SOLID, 0, 0xFF0000FF);
        Send(s.m, {0x80000000, 3u << 29, SOLID, 0, 0, 0, 0, 0});
        for (int i = 0; i < 3; i++) Send(s.m, {i == 2 ? 0xF0000000u : 0xE0000000u, F(i == 2 ? 64.f : 0), F(i == 1 ? 64.f : 0), F(equal ? 1.f : 2.f), 0, 0, 0xFFFF0000, 0});
        s.Draw();
        CHECK(colour(s, 4, 4) == (equal ? 0xFF0000u : 0x0000FFu));
    }
    for (const uint32_t mode : {4u, 6u})            // two surfaces of other shapes at one depth: "greater" keeps the first in every dot, "greater
    {                                               // or equal" takes the second in every dot
        Scene s;
        const float at[2][3][2] = {{{0, 0}, {0, 64}, {64, 0}}, {{-3, -7}, {-3, 91}, {97, -7}}};
        for (int k = 0; k < 2; k++)
        {
            Send(s.m, {0x80000000, mode << 29, SOLID, 0, 0, 0, 0, 0});
            for (int i = 0; i < 3; i++) Send(s.m, {i == 2 ? 0xF0000000u : 0xE0000000u, F(at[k][i][0]), F(at[k][i][1]), F(0.0123f), 0, 0, k ? 0xFF0000FF : 0xFFFF0000, 0});
        }
        s.Draw();
        int other = 0;
        for (int y = 0; y < 30; y++)
            for (int x = 0; x < 30; x++) other += colour(s, x, y) != (mode == 4 ? 0xFF0000u : 0x0000FFu);
        CHECK(other == 0);
    }
    for (const uint32_t keep : {0u, 1u << 26})      // a near surface that doesn't write its depth doesn't hide a later, farther one
    {
        Scene s;
        const float depth[2] = {2, 1};
        for (int k = 0; k < 2; k++)
        {
            Send(s.m, {0x80000000, 6u << 29 | (k ? 0 : keep), SOLID, 0, 0, 0, 0, 0});
            for (int i = 0; i < 3; i++) Send(s.m, {i == 2 ? 0xF0000000u : 0xE0000000u, F(i == 2 ? 64.f : 0), F(i == 1 ? 64.f : 0), F(depth[k]), 0, 0, k ? 0xFF00FF00 : 0xFFFF0000, 0});
        }
        s.Draw();
        CHECK(colour(s, 4, 4) == (keep ? 0x00FF00u : 0xFF0000u));
    }
    {   // texture mode 2: the picture lies on the colour by its own alpha; the alpha that counts is the colour's
        Scene s;
        for (uint32_t i = 0; i < 64; i++) s.m.Write(0xA4000000 + AT + i * 2, 0x0F00, 2);       // 4444: red, alpha 0
        s.Triangle(0, 1 << 25, SOLID | 2 << 6 | 1 << 20, 2u << 27 | TEX, 0x80204060);
        s.Draw();
        CHECK(s.Dot(4, 4) == 0x80204060);
    }
    {   // fog from the table: depth 3 lies half way between entry 16 (2 to 2.125) + 8 and the next
        Scene s;
        s.m.Write(0xA05F80B0, 0x0000FF, 4), s.m.Write(0xA05F80B8, 0x8000, 4);
        for (uint32_t i = 0; i < 128; i++) s.m.Write(0xA05F8200 + i * 4, i == 24 ? 0xFFFF : 0, 4);
        Send(s.m, {0x80000000, 7u << 29, 1u << 29, 0, 0, 0, 0, 0});
        for (int i = 0; i < 3; i++) Send(s.m, {i == 2 ? 0xF0000000u : 0xE0000000u, F(i == 2 ? 64.f : 0), F(i == 1 ? 64.f : 0), F(3), 0, 0, 0xFFFF0000, 0});
        s.Draw();
        CHECK(colour(s, 4, 4) == 0x0000FF);
    }
    {   // compressed, with its smaller copies in front: 8x8 dots are 16 blocks, the copies take 21/4 + 1 = 6 bytes
        Scene s;
        const uint16_t block[2] = {0xF800, 0x001F};
        for (uint32_t b = 0; b < 2; b++)
            for (uint32_t i = 0; i < 4; i++) s.m.Write(0xA4000000 + AT + b * 8 + i * 2, block[b], 2);
        for (uint32_t i = 0; i < 6 + 16; i++) s.m.Write(0xA4000800 + AT + i, i < 6 ? 0 : i == 6 ? 0 : 1, 1);
        s.Triangle(0, 1 << 25, SOLID, 1u << 31 | 1u << 30 | RGB565 | TEX, ~0u);
        s.Draw();
        CHECK(colour(s, 1, 1) == 0xFF0000 && colour(s, 2, 1) == 0x0000FF && colour(s, 1, 2) == 0x0000FF && colour(s, 7, 7) == 0x0000FF);
    }
}

// One depth, and depths that change along a surface, in every way a surface can be drawn
static void CheckDepths()
{
    constexpr uint32_t KEPT = 1u << 20;             // (its alpha counts; here it is 1)
    const struct { uint32_t list, tsp, sorted_already; } ways[] = {{0, SOLID, 0}, {4, SOLID | KEPT, 0}, {2, SOLID | KEPT, 0}, {2, SOLID | KEPT, 1}};
    const float at[2][3][2] = {{{0, 0}, {0, 64}, {64, 0}}, {{-3, -7}, {-3, 91}, {97, -7}}};
    const auto surface = [&](Scene& s, uint32_t list, uint32_t mode, uint32_t tsp, int shape, const float (&z)[3], uint32_t colour) {
        Send(s.m, {0x80000000 | list << 24, mode << 29, tsp, 0, 0, 0, 0, 0});
        for (int i = 0; i < 3; i++) Send(s.m, {i == 2 ? 0xF0000000u : 0xE0000000u, F(at[shape][i][0]), F(at[shape][i][1]), F(z[i]), 0, 0, colour, 0});
    };
    const auto end = [](Scene& s) { Send(s.m, {0, 0, 0, 0, 0, 0, 0, 0}); };
    const auto wrong = [](Scene& s, auto want) {
        int n = 0;
        for (int y = 0; y < 30; y++)
            for (int x = 0; x < 30; x++) n += (s.Dot(x, y) & 0xFFFFFF) != want(x, y);
        return n;
    };
    for (const auto& w : ways)
    {
        // a slanted surface through a flat one: one corner is near, the other two are far, each corner in turn
        for (int k = 0; k < 3; k++)
        {
            Scene s;
            s.m.Write(0xA05F8098, w.sorted_already, 4);
            float z[3] = {0.5f, 0.5f, 0.5f};
            z[k] = 1.75f;
            surface(s, 0, 6, SOLID, 1, {1, 1, 1}, 0xFF0000FF);
            if (w.list) end(s);
            surface(s, w.list, 6, w.tsp, 0, z, 0xFFFF0000);
            s.Draw();
            // (the near corner's share of a dot is right, below or neither; from 2/5 on the surface is in front; no dot lies on that line)
            CHECK(wrong(s, [&](int x, int y) {
                const int share = k == 2 ? 2 * x + 1 : k == 1 ? 2 * y + 1 : 128 - (2 * x + 1) - (2 * y + 1);        // of 128
                return share * 5 > 2 * 128 ? 0xFF0000u : 0x0000FFu;
            }) == 0);
        }
        // two surfaces of other shapes at one depth: the second is in front in every dot
        Scene s;
        s.m.Write(0xA05F8098, w.sorted_already, 4);
        const float z = 0.0123f;
        surface(s, 0, 6, SOLID, 0, {z, z, z}, 0xFF0000FF);
        if (w.list) end(s);
        surface(s, w.list, 6, w.tsp, 1, {z, z, z}, 0xFFFF0000);
        s.Draw();
        CHECK(wrong(s, [](int, int) { return 0xFF0000u; }) == 0);
    }
    for (const uint32_t mode : {4u, 6u})            // the background at a surface's depth: "greater" keeps it, "greater or equal" doesn't
    {
        Scene s;
        const float z = 0.0123f;
        s.m.Write(0xA05F8088, F(z), 4);
        uint32_t to = 0xA5004000;
        for (const uint32_t v : {0u, SOLID, 0u}) s.m.Write(to, v, 4), to += 4;
        for (const auto& c : at[1])
            for (const uint32_t v : {F(c[0]), F(c[1]), F(z), 0xFF00FF00u}) s.m.Write(to, v, 4), to += 4;
        surface(s, 0, mode, SOLID, 0, {z, z, z}, 0xFFFF0000);
        s.Draw();
        CHECK(wrong(s, [&](int, int) { return mode == 4 ? 0x00FF00u : 0xFF0000u; }) == 0);
    }
}

// Shadow volumes. Every colour here is worked out by hand from what is sent
static void CheckShadows()
{
    constexpr uint32_t SHADOWED = 0x80, TWO = 0x40, SEE_THROUGH = 4u << 29 | 5u << 26 | 2 << 22 | 1 << 20, HALF = 0x100 | 0x80, AT = 0x300000;
    const auto end = [](Scene& s) { Send(s.m, {0, 0, 0, 0, 0, 0, 0, 0}); };
    const auto dot = [](Scene& s, int x) { return s.Dot(x, 4) & 0xFFFFFF; };
    // a surface over the whole picture
    const auto surface = [](Scene& s, uint32_t header, uint32_t tsp, float depth, uint32_t colour, uint32_t second = 0, uint32_t tsp2 = 0) {
        Send(s.m, {0x80000000 | header, 6u << 29, tsp, 0, tsp2, 0, 0, 0});
        for (int i = 0; i < 3; i++)
            Send(s.m, {i == 2 ? 0xF0000000u : 0xE0000000u, F(i == 2 ? 64.f : 0), F(i == 1 ? 64.f : 0), F(depth), header & TWO ? colour : 0, header & TWO ? second : 0, header & TWO ? 0 : colour, 0});
    };
    // one triangle of a volume, over the dots left of `wide`; `kind` 1 or 2: the volume ends with it
    const auto side = [](Scene& s, uint32_t list, uint32_t kind, float depth, float wide, bool last = true, uint32_t cull = 0) {
        Send(s.m, {0x80000000 | list << 24 | (kind && last ? TWO : 0), kind << 29 | cull << 27, 0, 0, 0, 0, 0, 0});
        Send(s.m, {0xF0000000, F(wide), F(-1000), F(depth), F(wide), F(1000), F(depth), F(-1000)});
        Send(s.m, {F(0), F(depth), 0, 0, 0, 0, 0, 0});
    };
    const auto volume = [&](Scene& s, uint32_t list, uint32_t kind, float near_side, float far_side, float wide) {
        side(s, list, 0, near_side, wide), side(s, list, kind, far_side, wide);
    };
    // darker inside: a surface behind the volume, in it and in front of it; one that volumes don't matter to; the register off
    for (const uint32_t header : {SHADOWED, 0u})
        for (const uint32_t shadow : {HALF, 0x80u, 0x1FFu})
            for (const float depth : {0.25f, 1.0f, 3.0f})
            {
                Scene s;
                s.m.Write(0xA05F8074, shadow, 4);
                surface(s, header, SOLID, depth, 0xFF8040C0), end(s);
                volume(s, DC_LIST_OPAQUE_VOLUME, 1, 2, 0.5f, 16);
                s.Draw();
                const uint32_t in = depth != 1 || !header || shadow == 0x80 ? 0x8040C0 : shadow == HALF ? 0x402060 : 0x8040BF;     // (255 / 256)
                CHECK(dot(s, 15) == in && dot(s, 16) == 0x8040C0);
            }
    {   // the surface that is seen counts, not one behind it; and what a farther one looks like in shadow is gone
        for (const bool near_one : {false, true})
        {
            Scene s;
            s.m.Write(0xA05F8074, HALF, 4);
            surface(s, near_one ? 0 : SHADOWED, SOLID, 1, 0xFF808080), surface(s, near_one ? SHADOWED : 0, SOLID, 1.5f, 0xFF4040F0), end(s);
            volume(s, DC_LIST_OPAQUE_VOLUME, 1, 2, 0.5f, 16);
            s.Draw();
            CHECK(dot(s, 3) == (near_one ? 0x202078u : 0x4040F0u) && dot(s, 20) == 0x4040F0);
        }
    }
    {   // several volumes: two that overlap are both shadow, one of the second kind is a hole in what came before it, not in what comes after
        Scene s;
        s.m.Write(0xA05F8074, HALF, 4);
        surface(s, SHADOWED, SOLID, 1, 0xFF808080), end(s);
        volume(s, 1, 1, 2, 0.5f, 28), volume(s, 1, 1, 3, 0.75f, 20), volume(s, 1, 2, 2, 0.5f, 12), volume(s, 1, 1, 2, 0.5f, 4);
        s.Draw();
        CHECK(dot(s, 2) == 0x404040 && dot(s, 8) == 0x808080 && dot(s, 16) == 0x404040 && dot(s, 24) == 0x404040 && dot(s, 30) == 0x808080);
    }
    {   // one open surface: what is behind it is in shadow, also with a second one in front, when the volume doesn't say that it is closed
        for (const bool closed : {false, true})
        {
            Scene s;
            s.m.Write(0xA05F8074, HALF, 4);
            surface(s, SHADOWED, SOLID, 1, 0xFF808080), end(s);
            side(s, 1, 0, 3, 8), side(s, 1, 1, 2, 16, closed);
            s.Draw();
            CHECK(dot(s, 2) == (closed ? 0x808080u : 0x404040u) && dot(s, 12) == 0x404040 && dot(s, 20) == 0x808080);
        }
    }
    {   // a triangle of a volume that is turned away can be left out
        for (const uint32_t cull : {2u, 3u})
        {
            Scene s;
            s.m.Write(0xA05F8074, HALF, 4);
            surface(s, SHADOWED, SOLID, 1, 0xFF808080), end(s);
            side(s, 1, 1, 2, 16, true, cull);
            s.Draw();
            CHECK(dot(s, 3) == (cull == 2 ? 0x404040u : 0x808080u));      // (its corners go round with the clock)
        }
    }
    {   // the second set of colours; with the darkening switched on instead, that
        for (const uint32_t shadow : {0u, HALF})
        {
            Scene s;
            s.m.Write(0xA05F8074, shadow, 4);
            surface(s, SHADOWED | TWO, SOLID, 1, 0xFF808080, 0xFF00FF20, SOLID), end(s);
            volume(s, 1, 1, 2, 0.5f, 16);
            s.Draw();
            CHECK(dot(s, 3) == (shadow ? 0x404040u : 0x00FF20u) && dot(s, 20) == 0x808080);
        }
    }
    {   // two brightnesses of two colours from the header, and a strip of two triangles with one colour each
        Scene s;
        Send(s.m, {0x800000E0, 6u << 29, SOLID, 0, SOLID, 0, 0, 0});        // (brightness form, two sets, no smooth colours)
        Send(s.m, {F(1), F(1), F(0), F(0), F(1), F(0), F(0), F(1)});
        const float x[4] = {0, 0, 64, 64}, y[4] = {0, 32, 0, 32}, bright[4][2] = {{0, 0}, {0, 0}, {1, 0.5f}, {0.5f, 1}};
        for (int i = 0; i < 4; i++) Send(s.m, {i == 3 ? 0xF0000000u : 0xE0000000u, F(x[i]), F(y[i]), F(1), F(bright[i][0]), F(bright[i][1]), 0, 0});
        end(s);
        volume(s, 1, 1, 2, 0.5f, 16);
        s.Draw();
        CHECK((s.Dot(3, 4) & 0xFFFFFF) == 0x000080 && (s.Dot(20, 4) & 0xFFFFFF) == 0xFF0000);
        CHECK((s.Dot(15, 30) & 0xFFFFFF) == 0x0000FF && (s.Dot(20, 30) & 0xFFFFFF) == 0x800000);
    }
    {   // smooth colours in a strip's second triangle, whose corners are turned round: only its left lower one is red
        Scene s;
        Send(s.m, {0x800000C2, 6u << 29, SOLID, 0, SOLID, 0, 0, 0});
        const float x[4] = {0, 0, 32, 32}, y[4] = {0, 32, 0, 32};
        for (int i = 0; i < 4; i++) Send(s.m, {i == 3 ? 0xF0000000u : 0xE0000000u, F(x[i]), F(y[i]), F(1), 0xFF0000FF, i == 1 ? 0xFFFF0000 : 0xFF000000, 0, 0});
        end(s);
        volume(s, 1, 1, 2, 0.5f, 100);
        s.Draw();
        CHECK((s.Dot(15, 30) & 0xFFFFFF) == 0x830000 && (s.Dot(23, 30) & 0xFFFFFF) == 0x440000);     // 255 * (1 - 15.5 / 32), (1 - 23.5 / 32)
    }
    for (const bool small : {false, true})          // two textures, each with its own place; places in whole words and in halves
    {
        Scene s;
        for (uint32_t i = 0; i < 64; i++) s.m.Write(0xA4000000 + AT + i * 2, 0xF800, 2), s.m.Write(0xA4000080 + AT + i * 2, i % 8 < 4 ? 0x001F : 0x07E0, 2);
        const uint32_t texture = 1u << 27 | 1u << 26 | AT >> 3;
        Send(s.m, {0x800000C8 | (small ? 1u : 0u), 6u << 29, SOLID, texture, SOLID, texture + 16, 0, 0});
        for (int i = 0; i < 3; i++)
        {
            const float u = i == 2 ? 8.f : 0, v = i == 1 ? 8.f : 0;                 // (the second picture lies half a picture to the right)
            const uint32_t both = F(u + 0.5f) & 0xFFFF0000u, half = both | F(v) >> 16;
            Send(s.m, {i == 2 ? 0xF0000000u : 0xE0000000u, F(i == 2 ? 64.f : 0), F(i == 1 ? 64.f : 0), F(1), small ? F(u) & 0xFFFF0000u : F(u), small ? 0 : F(v), ~0u, 0});
            Send(s.m, {small ? half : F(u + 0.5f), small ? 0 : F(v), ~0u, 0, 0, 0, 0, 0});
        }
        end(s);
        volume(s, 1, 1, 2, 0.5f, 16);
        s.Draw();
        CHECK(dot(s, 1) == 0x00FF00 && dot(s, 5) == 0x0000FF && dot(s, 9) == 0x00FF00 && dot(s, 20) == 0xFF0000);
    }
    for (const uint32_t sorted_already : {0u, 1u})  // see-through surfaces: each is in the volume or not, by its own depth, sorted by the chip or not
    {
        Scene s;
        s.m.Write(0xA05F8074, HALF, 4), s.m.Write(0xA05F8098, sorted_already, 4);
        surface(s, SHADOWED, SOLID, 0.5f, 0xFF0000FF), end(s);
        volume(s, DC_LIST_OPAQUE_VOLUME, 1, 0.6f, 0.4f, 8), end(s);
        surface(s, 0x02000000 | SHADOWED, SEE_THROUGH, 1, 0x80FF0000), surface(s, 0x02000000 | SHADOWED, SEE_THROUGH, 3, 0x8000FF00), end(s);
        volume(s, DC_LIST_TRANSLUCENT_VOLUME, 1, 2, 0.75f, 16);
        s.Draw();
        // 80 is 128 / 255. blue 1 or 1/2; over it red 1 or 1/2; over that green, which is in front of the volume
        const auto over = [](float back, float s) { return s * 128 / 255 + back * 127 / 255; };
        const auto want = [&](float blue, float red) {
            const auto byte = [](float f) { return uint32_t(f * 255 + 0.5f); };
            return byte(over(over(0, red), 0)) << 16 | byte(over(0, 1)) << 8 | byte(over(over(blue, 0), 0));
        };
        CHECK(dot(s, 4) == want(0.5f, 0.5f) && dot(s, 12) == want(1, 0.5f) && dot(s, 20) == want(1, 1));
    }
    for (const uint32_t sorted_already : {0u, 1u})  // the second set says how it is blended, too: see-through outside, solid inside
    {
        Scene s;
        s.m.Write(0xA05F8098, sorted_already, 4);
        surface(s, 0, SOLID, 0.5f, 0xFF0000FF), end(s);
        surface(s, 0x02000000 | SHADOWED | TWO, SEE_THROUGH, 1, 0x80FF0000, 0x8000FF00, SOLID | 1 << 20), end(s);
        volume(s, DC_LIST_TRANSLUCENT_VOLUME, 1, 2, 0.75f, 16);
        s.Draw();
        CHECK(dot(s, 4) == 0x00FF00 && dot(s, 20) == 0x80007F);
    }
    {   // surfaces with holes belong to the solid ones' volumes
        Scene s;
        s.m.Write(0xA05F8074, HALF, 4), s.m.Write(0xA05F811C, 0x80, 4);
        surface(s, 0, SOLID, 0.6f, 0xFF0000FF), end(s);
        volume(s, 1, 1, 2, 0.5f, 16), end(s);
        surface(s, 0x04000000 | SHADOWED, SOLID | 1 << 20, 1, 0xFFFF0000);
        s.Draw();
        CHECK(dot(s, 3) == 0x800000 && dot(s, 20) == 0xFF0000);
    }
    for (const uint32_t list : {0u, 2u})            // more triangles over each other than are kept at a time: the picture is done in parts
    {
        constexpr int SIDES = 2501;                 // (an odd number in front: inside)
        static_assert(SIDES * 1024 > int(DC_FRAGMENT_LIMIT));
        Scene s;
        s.m.Write(0xA05F8074, HALF, 4);
        surface(s, list << 24 | SHADOWED, SOLID, 1, 0xFF808080), end(s);
        for (int i = 0; i < SIDES; i++) side(s, list + 1, i == SIDES - 1, 2, 100);
        s.Draw();
        int wrong = 0;
        for (int y = 0; y < 32; y++)
            for (int x = 0; x < 32; x++) wrong += (s.Dot(x, y) & 0xFFFFFF) != 0x404040;
        CHECK(wrong == 0);
    }
}

// More see-through surfaces over each other than are kept at a time: the picture is done in parts, and is the same
static void CheckManyLayers()
{
    constexpr uint32_t LAYERS = 2500;               // times 1024 dots
    static_assert(LAYERS * 1024 > DC_FRAGMENT_LIMIT);
    for (const bool nearest_last : {false, true})
    {
        Scene s;
        s.m.draw_threads = 1;
        Send(s.m, {0x82000000, 7u << 29, 4u << 29 | 5u << 26 | 2 << 22 | 1 << 20, 0, 0, 0, 0, 0});
        for (uint32_t k = 0; k < LAYERS; k++)
        {
            const uint32_t rank = nearest_last ? k : LAYERS - 1 - k;     // the nearest covers all with green, the one behind it is red
            const uint32_t c = rank == LAYERS - 1 ? 0x8000FF00 : rank == LAYERS - 2 ? 0xFFFF0000 : 0xFF0000FF;
            for (int i = 0; i < 3; i++) Send(s.m, {i == 2 ? 0xF0000000u : 0xE0000000u, F(i == 2 ? 64.f : 0), F(i == 1 ? 64.f : 0), F(1.f + float(rank)), 0, 0, c, 0});
        }
        s.Draw();
        bool same = true;
        for (int y = 0; y < 32; y++)
            for (int x = 0; x < 32; x++) same &= s.Dot(x, y) == s.Dot(0, 0);
        CHECK(same && (s.Dot(0, 0) & 0xFFFFFF) == 0x7F8000);
        CHECK(s.m.most_fragments == DC_FRAGMENT_LIMIT);
    }
}

// Who sorts the see-through surfaces is said in the tiles' table, and KallistiOS's begins with a tile that draws nothing and says
// nothing. A sky that is near, sent first and keeps no depth: with the program's own order what comes after it covers it
static void CheckTileTable()
{
    for (const uint32_t own_order : {0u, 1u})
        for (const bool empty_first : {false, true})
        {
            Scene s;
            s.m.Write(0xA05F807C, 1 << 21, 4), s.m.Write(0xA05F8098, own_order ^ 1, 4);     // (the register doesn't count then)
            uint32_t at = 0xA5100000;
            const auto tile = [&](uint32_t head, uint32_t lists) { for (int i = 0; i < 6; i++) s.m.Write(at, i ? lists : head, 4), at += 4; };
            if (empty_first) tile(0x10000000 | (own_order ^ 1) << 29, 0x80000000);
            tile(0x80000000 | own_order << 29, 0x1000);
            for (const bool sky : {true, false})
            {
                Send(s.m, {0x82000000, 7u << 29 | (sky ? 1u << 26 : 0), SOLID, 0, 0, 0, 0, 0});
                for (int i = 0; i < 3; i++)
                    Send(s.m, {i == 2 ? 0xF0000000u : 0xE0000000u, F(i == 2 ? 64.f : 0), F(i == 1 ? 64.f : 0), F(sky ? 2.f : 1.f), 0, 0, sky ? 0xFF0000FF : 0xFF00FF00, 0});
            }
            s.Draw();
            CHECK((s.Dot(5, 5) & 0xFFFFFF) == (own_order ? 0x00FF00 : 0x0000FF));
        }
}

// The see-through dots of a picture done in parts, where every dot is different: one line cut sideways, and one
// column cut across. (CheckManyLayers shows one colour everywhere, so a part in the wrong place goes unseen.)
static void CheckParts()
{
    for (const int threads : {1, 4})
    for (const bool column : {false, true})
    {
        const int size = column ? 1024 : 1280;      // the most the chip draws each way
        const uint32_t layers = DC_FRAGMENT_LIMIT / uint32_t(size) + 60;
        constexpr int WIDE = 20;                    // dots in a stripe of one colour
        Scene s;
        s.m.draw_threads = threads;
        s.m.Write(0xA05F8068, uint32_t(column ? 0 : size - 1) << 16, 4), s.m.Write(0xA05F806C, uint32_t(column ? size - 1 : 0) << 16, 4);
        s.m.Write(0xA05F804C, column ? 1 : 0x1FF, 4);               // a column: 8 bytes from line to line
        // (along the picture, across it)
        auto corner = [&](bool last, float along, float across, float depth, uint32_t c) {
            Send(s.m, {last ? 0xF0000000u : 0xE0000000u, F(column ? across : along), F(column ? along : across), F(depth), 0, 0, c, 0});
        };
        auto colour = [](int stripe) { return 0xFF000000u | uint32_t(stripe + 1) * 0x030201u; };
        auto stripes = [&](int first) {             // every second one, nearest of all
            for (int k = first; k * WIDE < size; k += 2)
            {
                const float a = float(k * WIDE), b = float((k + 1) * WIDE);
                Send(s.m, {0x82000000, 7u << 29, 4u << 29 | 5u << 26 | 2 << 22 | 1 << 20, 0, 0, 0, 0, 0});
                corner(false, a, -2, 2, colour(k)), corner(false, b, -2, 2, colour(k)), corner(false, a, 3, 2, colour(k)), corner(true, b, 3, 2, colour(k));
            }
        };
        stripes(0);                                 // half of them sent before the many, half after
        Send(s.m, {0x82000000, 7u << 29, 4u << 29 | 5u << 26 | 2 << 22 | 1 << 20, 0, 0, 0, 0, 0});
        for (uint32_t k = 0; k < layers; k++) corner(false, 0, -10, 1, 0xFFFFFFFF), corner(false, 5000, 0, 1, 0xFFFFFFFF), corner(true, 0, 10, 1, 0xFFFFFFFF);
        stripes(1);
        s.Draw();
        int wrong = 0;
        for (int i = 0; i < size; i++) wrong += Word(s.m, 0xA5200000 + uint32_t(i) * (column ? 8 : 4)) != colour(i / WIDE);
        CHECK(wrong == 0);
        // it was cut. (Four threads share the column's lines, and each has room for its own.)
        CHECK(threads > 1 && column ? s.m.most_fragments < DC_FRAGMENT_LIMIT / 4 : s.m.most_fragments == DC_FRAGMENT_LIMIT / size_t(threads));
    }
    {   // one dot with more surfaces than one thread's share: it may have all of the room
        constexpr uint32_t LAYERS = DC_FRAGMENT_LIMIT / 8 + 1000;
        Scene s;
        s.m.draw_threads = 8;
        s.m.Write(0xA05F8068, 0, 4), s.m.Write(0xA05F806C, 0, 4);
        Send(s.m, {0x82000000, 7u << 29, 4u << 29 | 5u << 26 | 2 << 22 | 1 << 20, 0, 0, 0, 0, 0});
        // (a strip that goes round the same three corners)
        for (uint32_t k = 0; k < LAYERS + 2; k++)
            Send(s.m, {k == LAYERS + 1 ? 0xF0000000u : 0xE0000000u, F(k % 3 == 2 ? 64.f : 0), F(k % 3 == 1 ? 64.f : 0), F(1), 0, 0, k == LAYERS + 1 ? 0xFF123456 : 0xFFFFFFFF, 0});
        s.Draw();
        CHECK(s.m.most_fragments == LAYERS && (s.Dot(0, 0) & 0xFFFFFF) == 0x123456);
    }
}

// Which dots a triangle has, against the plain rule asked for each dot: inside all three edges, and of a shared edge the top or the
// left one. Long thin triangles, corners far away, on dots and between them. And: any number of threads draws the same
static void CheckDots()
{
    uint32_t seed = 12345;
    const auto random = [&] { return seed = seed * 1664525 + 1013904223, seed >> 8; };
    const auto place = [&]() -> float {
        const float r = float(random() & 0xFFFF) / 65536;
        switch (random() % 8)
        {
        case 0: return float(random() % 33);
        case 1: return float(random() % 33) + 0.5f;
        case 2: return (r - 0.5f) * 1.9e6f;
        case 3: return (r - 0.5f) * 1000;
        case 4: return 16 + r / 1024;
        default: return r * 40 - 4;
        }
    };
    const auto inside = [](const float* p, const float* q, float turn, float x, float y) {
        const float ex = (q[0] - p[0]) * turn, ey = (q[1] - p[1]) * turn, side = ex * (y - p[1]) - ey * (x - p[0]);
        return side > 0 || (side == 0 && (ey < 0 || (ey == 0 && ex > 0)));
    };
    const std::unique_ptr<Scene> s[3] = {std::make_unique<Scene>(), std::make_unique<Scene>(), std::make_unique<Scene>()};
    for (int i = 0; i < 3; i++) s[i]->m.draw_threads = i * 3 + 1, Put(s[i]->m, 0x8C010000, {0xAFFE, 0x0009}), Start(s[i]->m, 0x8C010000);
    const auto through = [](DcMachine& m) { m.Run(m.now() + DC_CLOCK / 20); };        // (while a picture is drawn, the chip starts no other)
    int wrong = 0, other = 0, drawn = 0;
    for (int picture = 0; picture < 300; picture++)
    {
        std::vector<uint32_t> want(1024, 0);
        for (const auto& a : s) a->m.Write(0xA05F8144, 0x80000000, 4);
        for (uint32_t k = 1; k <= 12; k++)
        {
            float v[3][2];
            for (auto& c : v) c[0] = place(), c[1] = place();
            for (const auto& a : s)
            {
                Send(a->m, {0x80000000, 7u << 29, SOLID, 0, 0, 0, 0, 0});
                for (int i = 0; i < 3; i++) Send(a->m, {i == 2 ? 0xF0000000u : 0xE0000000u, F(v[i][0]), F(v[i][1]), F(1), 0, 0, 0xFF000000 | k, 0});
            }
            const float area = (v[1][0] - v[0][0]) * (v[2][1] - v[0][1]) - (v[2][0] - v[0][0]) * (v[1][1] - v[0][1]), turn = area > 0 ? 1.f : -1.f;
            for (int i = 0; i < 1024 && (area > 0 || area < 0); i++)
            {
                const float x = float(i % 32) + 0.5f, y = float(i / 32) + 0.5f;
                if (inside(v[0], v[1], turn, x, y) && inside(v[1], v[2], turn, x, y) && inside(v[2], v[0], turn, x, y)) want[size_t(i)] = k, drawn++;
            }
        }
        for (const auto& a : s) a->Draw(), through(a->m);
        for (int i = 0; i < 1024; i++) wrong += (s[0]->Dot(i % 32, i / 32) & 0xFFFFFF) != want[size_t(i)];
        for (int i = 1; i < 3; i++) other += s[i]->m.vram != s[0]->m.vram;
    }
    CHECK(wrong == 0 && other == 0 && drawn > 100'000);

    // everything at once: textures, see-through surfaces, volumes; and rows that lie over each other in memory
    for (int picture = 0; picture < 60; picture++)
    {
        const uint32_t start = seed;
        for (const auto& a : s)
        {
            seed = start;
            DcMachine& m = a->m;
            m.Write(0xA05F8144, 0x80000000, 4), m.Write(0xA05F804C, picture % 5 ? 16 : 5, 4), m.Write(0xA05F8074, picture % 2 ? 0x180 : 0x80, 4);
            m.Write(0xA05F8098, picture % 7 == 0, 4);
            for (uint32_t i = 0; i < 4096; i += 4) m.Write(0xA4300000 + i, random() * 257, 4);
            for (const uint32_t list : {0u, 1u, 2u, 3u, 4u})
            {
                for (int k = 0; k < 20; k++)
                {
                    float x[3], y[3], z[3];
                    for (int i = 0; i < 3; i++) x[i] = place(), y[i] = place(), z[i] = 0.1f + float(random() & 255) / 64;
                    const uint32_t two = random() & 1 ? 0x80 : 0, r = random(), mode = list == 2 ? (r & 7) << 29 | (r >> 3 & 7) << 26 : 1u << 29;
                    if (list & 1)
                    {
                        Send(m, {0x80000000 | list << 24 | (k % 4 == 3 ? 0x40u : 0u), k % 4 == 3 ? (random() % 2 + 1) << 29 : 0u, 0, 0, 0, 0, 0, 0});
                        Send(m, {0xF0000000, F(x[0]), F(y[0]), F(z[0]), F(x[1]), F(y[1]), F(z[1]), F(x[2])}), Send(m, {F(y[2]), F(z[2]), 0, 0, 0, 0, 0, 0});
                        continue;
                    }
                    Send(m, {0x80000008 | list << 24 | two, 6u << 29, mode | 2 << 22 | (r >> 6 & 3) << 6 | (r >> 8 & 1) << 13 | (r >> 9 & 1) << 20, (r >> 10 & 1) << 26 | (r >> 11 & 3) << 27 | 0x300000 >> 3, 0, 0, 0, 0});
                    for (int i = 0; i < 3; i++) Send(m, {i == 2 ? 0xF0000000u : 0xE0000000u, F(x[i]), F(y[i]), F(z[i]), F(x[i] / 16), F(y[i] / 16), random() * 257, 0});
                }
                Send(m, {0, 0, 0, 0, 0, 0, 0, 0});
            }
            m.Write(0xA05F8014, 1, 4), through(m);
        }
        for (int i = 1; i < 3; i++) other += s[i]->m.vram != s[0]->m.vram;
    }
    CHECK(other == 0 && s[2]->m.drawings == 360);
    if (std::getenv("DC_DRAW_HASH"))                // (to compare a changed drawing with the one before it)
    {
        uint64_t hash = 0xCBF29CE484222325;
        for (const uint8_t b : s[0]->m.vram) hash = (hash ^ b) * 0x100000001B3;
        printf("everything at once: %016llx\n", static_cast<unsigned long long>(hash));
    }
}

// The threads that draw together: each piece once, whatever their number, and what one of them throws comes out
static void CheckWorkers()
{
    for (const int helpers : {0, 1, 5})
    {
        DcWorkers w(helpers);
        CHECK(w.Threads() == helpers + 1);
        for (int count = 0; count < 200; count++)
        {
            std::vector<std::atomic<int>> done(size_t(count) + 1);
            w.Run(count, [&](int i) { done[size_t(i)]++; });
            CHECK(std::count_if(done.begin(), done.end(), [](const std::atomic<int>& n) { return n == 1; }) == count && done[size_t(count)] == 0);
        }
        std::atomic<int> ran = 0;
        std::string said;
        try { w.Run(20, [&](int i) { ran++; if (i == 7) throw std::runtime_error("seven"); }); }
        catch (const std::exception& e) { said = e.what(); }
        CHECK(said == "seven" && ran == 20);
    }
    const int own = DcWorkers::Helpers();
    CHECK(own >= 0 && own <= 7);
}

// See-through surfaces the chip sorts: at the same depth the one sent later lies on top, and solid ones hide what is behind them
static void CheckSorted()
{
    auto see_through = [](Scene& s, float depth, uint32_t colour) {
        Send(s.m, {0x82000000, 7u << 29, 4u << 29 | 5u << 26 | 2 << 22 | 1 << 20, 0, 0, 0, 0, 0});
        for (int i = 0; i < 3; i++) Send(s.m, {i == 2 ? 0xF0000000u : 0xE0000000u, F(i == 2 ? 64.f : 0), F(i == 1 ? 64.f : 0), F(depth), 0, 0, colour, 0});
    };
    for (const bool red_last : {false, true})
    {
        Scene s;
        see_through(s, 1, red_last ? 0xFF00FF00 : 0xFFFF0000);
        see_through(s, 1, red_last ? 0xFFFF0000 : 0xFF00FF00);
        s.Draw();
        CHECK((s.Dot(4, 4) & 0xFFFFFF) == (red_last ? 0xFF0000u : 0x00FF00u));
    }
    for (const float depth : {0.5f, 1.0f, 2.0f})    // behind a solid surface at depth 1, on it, in front of it
    {
        Scene s;
        s.Triangle(0, 0, SOLID, 0, 0xFF0000FF);
        Send(s.m, {0, 0, 0, 0, 0, 0, 0, 0});
        see_through(s, depth, 0xFFFF0000);
        s.Draw();
        CHECK((s.Dot(4, 4) & 0xFFFFFF) == (depth < 1 ? 0x0000FFu : 0xFF0000u));
    }
}

// Where the full size begins behind its smaller copies. The places are counted by hand: 21 texels of copies for 8x8 dots,
// 85 for 16x16, and the texels that stand in front of them.
static void CheckSmallerCopies()
{
    struct { uint32_t form, size, bytes; } const forms[] = {{5, 8, 12}, {5, 16, 44}, {6, 8, 24}, {6, 16, 88}, {1, 8, 48}, {1, 16, 176}};
    constexpr uint32_t AT = 0x300000;
    for (const auto& t : forms)
        for (const bool copies : {false, true})
        {
            Scene s;                                // copies blue; of the full size the first texel red, the others green
            const uint32_t begin = copies ? t.bytes : 0, texels = t.size * t.size, colour[3] = {0x001F, 0xF800, 0x07E0};
            s.m.Write(0xA05F8108, 1, 4);
            for (uint32_t i = 0; i < 3; i++) s.m.Write(0xA05F9000 + i * 4, colour[i], 4);
            auto put = [&](uint32_t at, uint32_t bytes, uint32_t first, uint32_t rest) {
                for (uint32_t i = 0; i < bytes; i++)
                {
                    const uint32_t c = i == 0 ? first : rest;
                    if (t.form != 1) s.m.Write(0xA4000000 + at + i, t.form == 5 ? rest << 4 | c : c, 1);
                    else if (i % 2 == 0) s.m.Write(0xA4000000 + at + i, colour[c], 2);
                }
            };
            put(AT, begin, 0, 0);
            put(AT + begin, t.form == 5 ? texels / 2 : t.form == 6 ? texels : texels * 2, 1, 2);
            const uint32_t side = t.size == 8 ? 0 : 1;
            Send(s.m, {0x80000008, 7u << 29, SOLID | side << 3 | side, (copies ? 1u << 31 : 0u) | t.form << 27 | AT >> 3, 0, 0, 0, 0});
            for (int i = 0; i < 3; i++)             // one texel a dot
                Send(s.m, {i == 2 ? 0xF0000000u : 0xE0000000u, F(i == 2 ? 64.f : 0), F(i == 1 ? 64.f : 0), F(1), F(i == 2 ? 64.f / float(t.size) : 0), F(i == 1 ? 64.f / float(t.size) : 0), ~0u, 0});
            s.Draw();
            int wrong = 0;
            for (int y = 0; y < int(t.size); y++)
                for (int x = 0; x < int(t.size); x++) wrong += (s.Dot(x, y) & 0xFFFFFF) != (x || y ? 0x00FF00u : 0xFF0000u);
            CHECK(wrong == 0);
        }
}

// Recompiled code runs only while memory holds what it was made from. That is looked at again when the program
// empties the instruction cache, all of it or one line, as it must after it has loaded other code to the same place.
template <uint32_t MARK> static void Piece(ShCpu* cpu) { cpu->r[0] = MARK, cpu->pc = cpu->pr, cpu->cycles -= 10; }
static void CheckOverwrittenCode()
{
    auto p = std::make_unique<DcMachine>();
    DcMachine& m = *p;
    static const uint32_t at = 0x8C010000;
    const uint32_t first[4] = {0x0009000B, 0x00090009, 1, 2}, second[4] = {0x0009000B, 0x00090009, 1, 3};      // rts; they differ in their data
    ShCode pieces[2] = {};
    for (ShCode& c : pieces) c.start = at, c.end = at + 16, c.entries = &at, c.entry_count = 1;
    pieces[0].hash = sh_code_hash(reinterpret_cast<const uint8_t*>(first), 16), pieces[0].run = Piece<1>;
    pieces[1].hash = sh_code_hash(reinterpret_cast<const uint8_t*>(second), 16), pieces[1].run = Piece<2>;
    m.AddCode(pieces, 2);
    m.LoadRam(at, first, 16);
    Put(m, 0x8C020000, {0xAFFE, 0x0009});
    auto ran = [&] {                                // which piece; 0: the interpreter, which leaves r0 alone
        Start(m, at);
        m.cpu.pr = 0x8C020000;
        m.Run(m.now() + 100);
        CHECK(m.cpu.pc >> 4 == 0x8C020000 >> 4);
        return m.cpu.r[0];
    };
    CHECK(ran() == 1);
    m.cpu.r[0] = 0;
    m.Write(at + 12, 3, 4);
    CHECK(ran() == 1);                              // nothing emptied: the cache still holds the old code
    m.cpu.r[0] = 0;
    m.Write(0xFF00001C, 0x909, 4);                  // all of it
    CHECK(ran() == 2);
    m.cpu.r[0] = 0;
    m.Write(at + 12, 9, 4), m.Write(0xF0000100, 0, 4);          // one line; now neither fits
    CHECK(ran() == 0);
    m.Write(0xAC01000C, 2, 4), m.Write(0xF0000100, 0, 4);       // written past the cache
    CHECK(ran() == 1);
}

static void CheckVmu()
{
    DcVmu v;
    DcVmu_Format(v);
    auto word = [&](int block, int at) { return v.data[size_t(block * 512 + at)] | v.data[size_t(block * 512 + at + 1)] << 8; };
    CHECK(v.data.size() == 131072 && word(255, 0) == 0x5555 && word(255, 0x46) == 254 && word(255, 0x4A) == 253);
    int free_blocks = 0, length = 0;
    for (int i = 0; i < 200; i++) free_blocks += word(254, i * 2) == 0xFFFC;
    for (int b = word(255, 0x4A); b != 0xFFFA && length < 300; b = word(254, b * 2)) length++;     // the directory's chain
    CHECK(free_blocks == 200 && length == word(255, 0x4C));
}

// A game's compiled code that was cut short: refused with a reason, and nothing of it is touched
static void CheckHalfLibrary()
{
#ifndef __APPLE__
    const std::filesystem::path half = std::filesystem::temp_directory_path() /
        ("dc-half-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()) + ".lib");
    std::string why;
    CHECK(HalfLibrary(half));
    CHECK(!DcCode_Load(half, why) && why == "it is damaged (part of the file is missing); build it again");
    std::error_code e;
    std::filesystem::remove(half, e);
#endif
}

// The player's saves on the disk: whatever happens, one whole file stays
static void CheckSaves()
{
    namespace fs = std::filesystem;
    std::error_code e;
    const fs::path folder = fs::temp_directory_path() / ("dc-saves-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    const fs::path file = folder / "deep" / "unit.vmu";
    auto beside = [&](const char* ending) { fs::path p = file; p += ending; return p; };
    auto read = [](const fs::path& p) {
        std::ifstream f(p, std::ios::binary);
        return std::vector<uint8_t>(std::istreambuf_iterator<char>(f), {});
    };
    auto write = [](const fs::path& p, const std::vector<uint8_t>& d) { std::ofstream(p, std::ios::binary).write(reinterpret_cast<const char*>(d.data()), std::streamsize(d.size())); };
    int lines = 0;
    auto log = [&](const std::string&) { lines++; };
    auto make = [&] { return DcSaveFile(file, 131072, DcVmu_Whole, log); };
    auto helpers = [&] {                            // files that a write leaves beside the save
        int n = 0;
        for (const auto& f : fs::directory_iterator(file.parent_path(), e)) n += SaveFile_IsHelper(f.path());
        return n;
    };
    // a file of `n` blocks from block `first` upwards, in entry `entry`; `contents` in all its bytes
    auto add = [](DcVmu& v, int entry, int first, int n, uint8_t contents) {
        uint8_t *d = &v.data[size_t(253 * 512 + entry * 32)], *table = &v.data[254 * 512];
        d[0] = 0x33, d[2] = uint8_t(first), d[3] = 0, d[0x18] = uint8_t(n), d[0x19] = 0;
        for (int b = first; b < first + n; b++)
        {
            const int next = b + 1 < first + n ? b + 1 : 0xFFFA;
            table[b * 2] = uint8_t(next), table[b * 2 + 1] = uint8_t(next >> 8);
            std::fill_n(v.data.begin() + b * 512, 512, contents);
        }
        v.changed = true;
    };
    // the tables
    DcVmu v;
    DcVmu_Format(v);
    CHECK(DcVmu_Whole(v.data));
    add(v, 0, 10, 5, 1), add(v, 15, 20, 1, 2);
    CHECK(DcVmu_Whole(v.data));
    const std::vector<uint8_t> good = v.data;
    const struct { int at, value; } faults[] = {{254 * 512 + 12 * 2, 11},              // a chain in a ring
        {254 * 512 + 20 * 2, 0x0B}, {254 * 512 + 11 * 2 + 1, 0x7F}, {253 * 512 + 0x18, 6}, {253 * 512 + 0x18, 4}, {253 * 512 + 0x18, 0},
        {253 * 512 + 15 * 32 + 2, 14},      // the last block of another file
        {253 * 512, 0x12}, {253 * 512 + 32, 0x33}, {255 * 512 + 3, 0}, {255 * 512 + 0x47, 1}, {255 * 512 + 0x4C, 12}};
    for (const auto& x : faults)
    {
        std::vector<uint8_t> d = good;
        d[size_t(x.at)] = uint8_t(x.value);
        CHECK(!DcVmu_Whole(d));
    }
    CHECK(!DcVmu_Whole({}) && !DcVmu_Whole(std::vector<uint8_t>(131072)));

    {   // the first save: not before it is quiet; then nothing more is written without a change
        DcSaveFile s = make();
        std::vector<uint8_t> d;
        CHECK(!s.Load(d) && d.empty() && !lines);
        s.Tick(v.data, v.changed, 1000);
        CHECK(!v.changed && !fs::exists(file));
        v.changed = true;
        s.Tick(v.data, v.changed, DC_CLOCK / 4), s.Tick(v.data, v.changed, DC_CLOCK * 6 / 10);
        CHECK(!fs::exists(file));                   // still quiet for too short
        s.Tick(v.data, v.changed, DC_CLOCK);
        CHECK(read(file) == good && !fs::exists(beside(".bak")) && !helpers());
        fs::remove(file, e);
        s.Tick(v.data, v.changed, DC_CLOCK * 9);
        CHECK(!fs::exists(file) && s.Flush(v.data, v.changed, DC_CLOCK * 9) && !fs::exists(file));
        write(file, good);
    }
    const std::vector<uint8_t> first = good;
    add(v, 1, 30, 2, 3);
    const std::vector<uint8_t> second = v.data;
    {   // the next session: the file from its start is kept, once; what a crash left behind doesn't matter
        write(beside(".12-3.tmp"), {1, 2, 3});
        DcSaveFile s = make();
        std::vector<uint8_t> d;
        CHECK(s.Load(d) && d == first);
        s.Tick(v.data, v.changed, 0), s.Tick(v.data, v.changed, DC_CLOCK);
        CHECK(read(file) == second && read(beside(".bak")) == first && helpers() == 1);
        fs::remove(beside(".12-3.tmp"), e);
        add(v, 2, 40, 1, 4);
        s.Tick(v.data, v.changed, DC_CLOCK * 2), s.Tick(v.data, v.changed, DC_CLOCK * 3);
        CHECK(read(file) == v.data && read(beside(".bak")) == first);
        // tables that don't fit: the good file stays, the state goes beside it; a whole one replaces both
        const std::vector<uint8_t> third = v.data;
        v.data[253 * 512 + 0x18] = 7, v.changed = true;
        s.Tick(v.data, v.changed, DC_CLOCK * 4), s.Tick(v.data, v.changed, DC_CLOCK * 5);
        CHECK(read(file) == third && read(beside(".unfinished")) == v.data && lines == 1);
        v.data = third, v.changed = true;
        // the game ends right after a write: the file from before stays too
        v.data[10 * 512] = 99;
        CHECK(s.Flush(v.data, v.changed, DC_CLOCK * 6) && read(file) == v.data && read(beside(".before")) == third && !fs::exists(beside(".unfinished")));
        // ... but not when it had long been quiet
        fs::remove(beside(".before"), e);
        v.data[10 * 512] = 98, v.changed = true;
        s.Tick(v.data, v.changed, DC_CLOCK * 7);
        CHECK(s.Flush(v.data, v.changed, DC_CLOCK * 8) && read(file) == v.data && !fs::exists(beside(".before")));
    }
    {   // the disk refuses: the old file stays, it is tried again, and only every five seconds
        lines = 0;
        const std::vector<uint8_t> old = read(file);
        DcSaveFile s = make();
        std::vector<uint8_t> d;
        CHECK(s.Load(d));
        g_saveFileFailClose = [](const fs::path&) { return true; };
        v.data[10 * 512] = 100, v.changed = true;
        for (int i = 0; i < 40; i++) s.Tick(v.data, v.changed, DC_CLOCK * uint64_t(i) / 10);
        CHECK(read(file) == old && lines == 1 && !s.Flush(v.data, v.changed, DC_CLOCK * 4) && read(file) == old);
        g_saveFileFailClose = nullptr;
        s.Tick(v.data, v.changed, DC_CLOCK * 60);
        CHECK(read(file) == v.data && !helpers());
    }
    {   // another program holds the save: the new one waits beside it, and is there at the next start
        lines = 0;
        const std::vector<uint8_t> old = read(file);
        {
            DcSaveFile s = make();
            std::vector<uint8_t> d;
            CHECK(s.Load(d) && d == old);
            v.data[10 * 512] = 101, v.changed = true;
            g_saveFileFailRename = [](const fs::path&, const fs::path& to) { return to.filename() == "unit.vmu"; };
            CHECK(!s.Flush(v.data, v.changed, DC_CLOCK) && read(file) == old && helpers() == 1 && lines == 1);
        }
        {   // ... still held: the waiting one is read
            DcSaveFile s = make();
            std::vector<uint8_t> d;
            CHECK(s.Load(d) && d == v.data && read(file) == old);
        }
        g_saveFileFailRename = nullptr;
        DcSaveFile s = make();
        std::vector<uint8_t> d;
        CHECK(s.Load(d) && d == v.data && read(file) == v.data && !helpers());
    }
    {   // a file that is there and can't be read (here: a folder): nothing is saved, and the game mustn't start
        const fs::path strange = folder / "strange.bin";
        fs::create_directories(strange, e);
        DcSaveFile s(strange, 4, nullptr, log);
        std::vector<uint8_t> d{1, 2, 3, 4};
        bool changed = true;
        CHECK(!s.Load(d) && s.Locked() && d[3] == 4 && !s.Flush(d, changed, 0) && fs::is_directory(strange));
    }
    {   // a stop while the program saves: not through before it has been quiet; what never gets through goes, and stays beside the file
        const std::vector<uint8_t> old = read(file);
        const uint64_t ms = DC_CLOCK / 1000;
        DcSaveFile s = make();
        std::vector<uint8_t> d;
        CHECK(s.Load(d) && s.Through());
        for (uint64_t t = 0; t <= 900; t++)         // a part every 0.1 s, the last one at 0.4 s
        {
            if (t % 100 == 0 && t <= 400) d[10 * 512 + t] ^= 0xFF, v.changed = true;
            s.Tick(d, v.changed, 1000 * ms + t * ms);
            CHECK(s.Through() == (t >= 900));
            if (t % 50 == 0) CHECK((read(file) == old) == (t < 900));
        }
        CHECK(read(file) == d);
        const std::vector<uint8_t> done = d;
        fs::remove(beside(".unfinished"), e);
        for (uint64_t t = 0; t < 12000; t++)        // (never quiet, and it says of nothing that it is whole: the file stays)
        {
            if (t % 100 == 0) d[10 * 512 + 1]++, v.changed = true;
            s.Tick(d, v.changed, 5000 * ms + t * ms);
        }
        CHECK(!s.Through() && read(file) == done);
        const std::vector<uint8_t> half = d;
        s.Abandon(d, v.changed);
        CHECK(d == done && s.Through() && read(file) == done && read(beside(".unfinished")) == half);
        s.Tick(d, v.changed, 19000 * ms);
        CHECK(read(file) == done);
    }
    {   // a long rest, then a save in several pieces: the time counts from the last piece, so none of them goes in alone
        DcSaveFile s = make();
        std::vector<uint8_t> d;
        CHECK(s.Load(d));
        const uint64_t ms = DC_CLOCK / 1000;
        d[10 * 512]++, v.changed = true;
        for (uint64_t t = 0; t < 8000; t += 10) s.Tick(d, v.changed, 1000 * ms + t * ms);
        const std::vector<uint8_t> old = read(file);
        CHECK(old == d);
        std::vector<uint8_t> pass = old;            // (what the unit held before the first piece)
        for (uint64_t t = 0; t < 2600; t += 10)     // six pieces, 0.4 s apart
        {
            if (t % 400 == 0 && t <= 2000) d[11 * 512 + t]++, v.changed = true;
            s.Tick(d, v.changed, 9000 * ms + t * ms, &pass);
            CHECK(read(file) == (t < 2500 ? old : d));
        }
    }
    {   // another program holds the save: a stop doesn't wait long for it
        DcSaveFile s = make();
        std::vector<uint8_t> d;
        CHECK(s.Load(d));
        g_saveFileFailRename = [](const fs::path&, const fs::path& to) { return to.filename() == "unit.vmu"; };
        std::vector<uint8_t> pass = d;
        pass[10 * 512]++, d[10 * 512] += 2, v.changed = true;
        const auto from = std::chrono::steady_clock::now();
        s.Tick(d, v.changed, 1000 * DC_CLOCK / 1000), s.Tick(d, v.changed, 2 * DC_CLOCK, &pass), s.Abandon(d, v.changed, &pass);
        CHECK(std::chrono::steady_clock::now() - from < std::chrono::milliseconds(700));        // (a second for each try, unless told otherwise)
        g_saveFileFailRename = nullptr;
        DcSaveFile again = make();
        CHECK(again.Load(d) && read(file) == d && d[10 * 512] == uint8_t(pass[10 * 512] + 1));       // (the save was over: the newest, not the one before)
        // ... nor does a save that ends soon after one that failed get lost: a stop doesn't leave it for the next try in five seconds
        g_saveFileFailRename = [](const fs::path&, const fs::path& to) { return to.filename() == "unit.vmu"; };
        d[10 * 512]++, v.changed = true, again.Tick(d, v.changed, DC_CLOCK), again.Tick(d, v.changed, 2 * DC_CLOCK, &pass);
        CHECK(again.Through());
        pass = d, d[10 * 512]++, v.changed = true, again.Tick(d, v.changed, 3 * DC_CLOCK, &pass);
        CHECK(!again.Through());
        again.Hurry(), again.Tick(d, v.changed, 4 * DC_CLOCK, &pass);
        CHECK(again.Through());
        again.Abandon(d, v.changed, &pass);
        g_saveFileFailRename = nullptr;
        const uint8_t newest = d[10 * 512];
        DcSaveFile third = make();
        CHECK(third.Load(d) && read(file) == d && d[10 * 512] == newest);
    }
    {   // a program that saves all the time: its last whole contents are stored every five seconds and at a stop, and what it wrote since then goes
        DcSaveFile s = make();
        std::vector<uint8_t> d, pass;
        CHECK(s.Load(d));
        const uint64_t ms = DC_CLOCK / 1000;
        std::vector<uint8_t> last = read(file);
        int stored = 0;
        fs::remove(beside(".unfinished"), e);
        for (uint64_t t = 0; t < 21'000; t++)
        {
            if (t % 16 == 0) pass = d;
            if (t % 16 < 4) std::fill_n(d.begin() + 10 * 512 + ptrdiff_t(t % 16) * 128, 128, uint8_t(t / 16)), v.changed = true;
            s.Tick(d, v.changed, 20'000 * ms + t * ms, &pass);
            if (t % 100 == 0)
                if (const std::vector<uint8_t> now = read(file); now != last) stored++, last = now;
        }
        CHECK(stored == 4 && last[10 * 512] == last[10 * 512 + 511] && !s.Through());
        d[10 * 512]++;
        s.Abandon(d, v.changed, &pass);
        const std::vector<uint8_t> whole = read(file);
        CHECK(d == whole && whole[10 * 512] == whole[10 * 512 + 511] && whole != last && pass.empty() && !fs::exists(beside(".unfinished")) && s.Through());
        // what was quiet is newer than the last whole contents before it: they never come back
        pass = d, d[10 * 512]++, v.changed = true;
        s.Tick(d, v.changed, 50'000 * ms, &pass), s.Tick(d, v.changed, 50'600 * ms, &pass);
        CHECK(read(file) == d && pass.empty() && s.Through());
        const std::vector<uint8_t> quiet = d;
        d[11 * 512]++, v.changed = true, s.Tick(d, v.changed, 50'700 * ms, &pass), s.Abandon(d, v.changed, &pass);
        CHECK(d == quiet && read(file) == quiet && fs::exists(beside(".unfinished")));
        // a pause: the whole contents are stored, the rest still waits
        d[11 * 512]++, v.changed = true, pass = d, d[12 * 512]++;
        const std::vector<uint8_t> paused = pass;
        s.Tick(d, v.changed, 50'800 * ms, &pass), s.Meanwhile(50'810 * ms, &pass);
        CHECK(read(file) == paused && !s.Through());
        s.Tick(d, v.changed, 51'400 * ms, &pass);
        CHECK(read(file) == d && s.Through());
        fs::remove(beside(".unfinished"), e);
        // contents whose tables don't fit are never taken as whole
        const std::vector<uint8_t> before = d;
        std::vector<uint8_t> strange = d;
        strange[253 * 512 + 0x18] = 7, d[10 * 512]++, v.changed = true;
        s.Tick(d, v.changed, 60'000 * ms, &strange), s.Abandon(d, v.changed, &strange);
        CHECK(d == before && read(file) == before && fs::exists(beside(".unfinished")));
    }
    {   // the machine's side: the contents are whole when a part is written that was written before
        auto p = std::make_unique<DcMachine>();
        DcMachine& m = *p;
        const auto part = [&](uint32_t block, uint32_t n, uint8_t value) {
            const uint32_t q = 0x8C100000;
            m.Write(q, 0x80000022, 4), m.Write(q + 4, 0x0C200000, 4), m.Write(q + 8, 12 | 1 << 8 | 34 << 24, 4);
            m.Write(q + 12, 0x02000000, 4), m.Write(q + 16, block << 24 | n << 8, 4);
            for (uint32_t i = 0; i < 32; i++) m.Write(q + 20 + i * 4, value * 0x01010101u, 4);
            m.Write(0xA05F6C04, 0x0C100000, 4), m.Write(0xA05F6C14, 1, 4), m.Write(0xA05F6C18, 1, 4);
            m.Run(m.now() + DC_CLOCK / 100);
        };
        m.pad[0].connected = m.vmu[0].connected = true;
        DcVmu_Format(m.vmu[0]);
        Put(m, 0x8C010000, {0xAFFE, 0x0009});
        Start(m, 0x8C010000);
        for (uint32_t n = 0; n < 4; n++) part(100, n, 1);
        part(101, 0, 1);
        CHECK(m.vmu[0].pass.empty() && m.vmu[0].data[100 * 512 + 511] == 1 && m.vmu[0].data[101 * 512] == 1);
        part(100, 2, 2);
        CHECK(m.vmu[0].pass.size() == 131072 && m.vmu[0].pass[100 * 512 + 256] == 1 && m.vmu[0].pass[101 * 512] == 1 && m.vmu[0].data[100 * 512 + 256] == 2);
        part(100, 1, 2), part(101, 0, 2);
        CHECK(m.vmu[0].pass[100 * 512 + 128] == 1);
        part(100, 2, 3);
        CHECK(m.vmu[0].pass[100 * 512 + 128] == 2 && m.vmu[0].pass[101 * 512] == 2 && m.vmu[0].pass[100 * 512 + 256] == 2);
    }
    for (const size_t size : {size_t(0), size_t(131071), size_t(131073)})      // a file that isn't one: kept, never overwritten
    {
        lines = 0;
        const std::vector<uint8_t> broken(size, 0x5A);
        write(file, broken);
        fs::remove(beside(".damaged"), e);
        write(beside(".damaged"), {7});             // an earlier one is there already
        fs::remove(beside(".damaged1"), e);
        DcSaveFile s = make();
        std::vector<uint8_t> d{5};
        CHECK(!s.Load(d) && d.size() == 1 && lines == 1 && !fs::exists(file) && read(beside(".damaged1")) == broken && read(beside(".damaged")).size() == 1);
        v.changed = true;
        CHECK(s.Flush(v.data, v.changed, 0) && read(file) == v.data && read(beside(".damaged1")) == broken);
    }
    {   // contents without tables (the settings memory): any will do
        DcSaveFile s(folder / "settings.bin", 4, nullptr, log);
        std::vector<uint8_t> d{1, 2, 3, 4}, back;
        bool changed = true;
        CHECK(s.Flush(d, changed, 0) && s.Load(back) && back == d);
    }
    {   // the machine's own settings memory, which has spare bytes behind it, changed by a program: a file of 128 KB
        lines = 0;
        const fs::path settings = folder / "machine.bin";
        const uint8_t loop[] = {0xFE, 0xAF, 0x09, 0x00}, mine[8] = {1, 2, 3, 4, 5, 6, 7, 8};
        const DcBiosProgram program{loop, sizeof loop};
        for (int session = 0; session < 2; session++)
        {
            auto p = std::make_unique<DcMachine>();
            DcMachine& m = *p;
            DcCalls system(m);
            DcSaveFile s(settings, DC_FLASH_SIZE, nullptr, log);
            const uint8_t* const place = m.flash.data();
            CHECK(s.Load(m.flash) == (session == 1) && m.flash.data() == place && m.flash.size() > DC_FLASH_SIZE);
            CHECK(m.Read(0xA0204000, 1) == (session ? 1u : 0xFFu) && system.Start(&program) == DC_START_OK);
            bool changed = false;
            m.settings_changed = [&] { changed = true; };
            m.LoadRam(0x8C100000, mine, 8);
            const bool write_it = session == 0;      // write part 2 (at 4000h), or read it
            m.cpu.r[4] = 0x4000, m.cpu.r[5] = 0x8C100000 + (write_it ? 0 : 0x100), m.cpu.r[6] = 8, m.cpu.r[7] = write_it ? 2 : 1;
            m.cpu.pr = 0x8C010000, m.cpu.pc = Word(m, 0x8C0000B8);
            m.Run(m.now() + 200);
            CHECK(m.cpu.r[0] == 8 && changed == write_it);
            if (!write_it) CHECK(!std::memcmp(m.Ptr(0x8C100100, 8), mine, 8));
            CHECK(s.Flush(m.flash, changed, 0));
            const std::vector<uint8_t> d = read(settings);
            CHECK(d.size() == DC_FLASH_SIZE && std::equal(d.begin(), d.end(), m.flash.begin()) && d[0x4007] == 8 && !lines);
        }
    }
    {   // the console starts again (its clock is back at 0) with a save waiting: it is written as if it had just come
        DcSaveFile s(folder / "again.bin", 4, nullptr, log);
        const std::vector<uint8_t> d{1, 2, 3, 4};
        bool changed = true;
        s.Tick(d, changed, DC_CLOCK * 1000), s.Tick(d, changed, 0), s.Tick(d, changed, DC_CLOCK / 4);
        CHECK(!fs::exists(folder / "again.bin"));
        s.Tick(d, changed, DC_CLOCK);
        CHECK(read(folder / "again.bin") == d);
    }
    fs::create_symlink(folder / "again.bin", folder / "link.bin", e);
    if (!e)                                         // (Windows lets only some users make links)
    {
        DcSaveFile s(folder / "link.bin", 4, nullptr, log);
        const std::vector<uint8_t> d{5, 6, 7, 8};
        bool changed = true;
        CHECK(s.Flush(d, changed, 0) && fs::is_symlink(folder / "link.bin") && read(folder / "again.bin") == d);
    }
    fs::remove_all(folder, e);
}

// The disc and what our system calls get to see of the machine
static void CheckDisc()
{
    struct Disc : DcDisc
    {
        int asked = 0;
        bool Read(uint32_t sector, uint32_t count, uint8_t* out) override
        {
            asked++;
            if (sector < 45000 || sector + count > 45100) return false;
            for (uint32_t i = 0; i < count * 2048; i++) out[i] = uint8_t(sector + i / 2048);
            return true;
        }
    } disc;
    disc.tracks = {{1, 1, 0, 0, 300, 0}, {2, 1, 1, 450, 300, 0}, {3, 2, 0, 45000, 100, 1}};
    auto p = std::make_unique<DcMachine>();
    const DcBiosHost h = p->BiosHost();
    DcTrack t[2];
    uint8_t data[4096];
    CHECK(h.disc_tracks(h.m, t, 2) == 0 && !h.disc_read(h.m, 45000, 1, data));
    p->disc = &disc;
    CHECK(h.disc_tracks(h.m, t, 2) == 3 && t[1].audio && t[1].start == 450);
    const uint32_t far = h.disc_ready_at(h.m, 45010, 2);
    CHECK(h.disc_read(h.m, 45010, 2, data) && data[0] == uint8_t(45010) && data[4095] == uint8_t(45011) && !h.disc_read(h.m, 45099, 2, data));
    const uint32_t next = h.disc_ready_at(h.m, 45012, 2);
    CHECK(next == 2 * (DC_CLOCK / 880) && far > next + DC_CLOCK / 50 && far < DC_CLOCK);
    CHECK(h.disc_ready_at(h.m, 45014, 2) > next + DC_CLOCK / 51);        // the arm has to move
    // numbers outside the disc never reach the reader, and take no longer than its last sector
    const int asked = disc.asked;
    CHECK(!h.disc_read(h.m, 45100, 1, data) && !h.disc_read(h.m, 45099, 2, data) && !h.disc_read(h.m, 0xFFFFFFFF, 1, data) && !h.disc_read(h.m, 45099, 0xFFFFFFFF, data) && disc.asked == asked);
    CHECK(h.disc_read(h.m, 45099, 1, data) && disc.asked == asked + 1);
    CHECK(h.disc_ready_at(h.m, 0xFFFFFFFF, 0xFFFFFFFF) == h.disc_ready_at(h.m, 45100, 0) && h.disc_ready_at(h.m, 45099, 0xFFFFFFFF) == h.disc_ready_at(h.m, 45099, 1));
    CHECK(h.ram(h.m, 0x8C000000, 16) == p->ram && !h.ram(h.m, 0x8CFFFFFF, 2) && !h.ram(h.m, 0, 1) && h.now(h.m) == p->now());
}

// The font, read the way a program reads it: 12 dots a row, two rows in three bytes; wide letters 24 dots, three bytes
static void CheckLetters(DcMachine& m, uint32_t font)
{
    using Rows = std::vector<uint32_t>;
    auto narrow = [&](uint32_t n) {
        Rows r;
        for (uint32_t at = font + n * 36; r.size() < 24; at += 3)
        {
            const uint32_t v = m.Read(at, 1) << 16 | m.Read(at + 1, 1) << 8 | m.Read(at + 2, 1);
            r.push_back(v >> 12), r.push_back(v & 0xFFF);
        }
        return r;
    };
    auto wide = [&](uint32_t n) {
        Rows r;
        for (uint32_t at = font + 288 * 36 + n * 72; r.size() < 24; at += 3) r.push_back(m.Read(at, 1) << 16 | m.Read(at + 1, 1) << 8 | m.Read(at + 2, 1));
        return r;
    };
    auto inked = [](const Rows& r) { Rows out; for (uint32_t v : r) if (v) out.push_back(v); return out; };
    std::vector<Rows> seen;
    for (uint32_t c = 33; c < 127; c++)             // every letter shows something, and no two show the same
    {
        const Rows r = narrow(c - 32);
        CHECK(!inked(r).empty() && std::find(seen.begin(), seen.end(), r) == seen.end());
        seen.push_back(r);
    }
    // upright and not mirrored: L is a bar at the left and a longer one at its foot, 7 the other way round
    const Rows l = inked(narrow('L' - 32)), seven = inked(narrow('7' - 32));
    CHECK(l.size() > 12 && l.front() == l[5] && (l.back() & l.front()) == l.front() && l.back() > l.front() && std::popcount(l.back()) > 6);
    CHECK(seven.size() == l.size() && std::popcount(seven.front()) > 6 && std::popcount(seven.back()) < 4);
    CHECK(narrow(96 + 0xE9 - 160) != narrow('e' - 32) && inked(narrow(96)).empty());                  // e with an accent; a fixed space
    CHECK(!inked(narrow(192 + 0xB1 - 160)).empty() && inked(narrow(287)).empty());                    // the small Japanese a; behind the last one
    // wide: row 1, cell 1 is a blank; row 3, cell 33 a wide A; row 16, cell 76 (after seven rows) "one", a line; the last letters
    const Rows one = inked(wide(658 + 75));
    CHECK(inked(wide(0)).empty() && inked(wide(2 * 94 + 32)).size() > 12 && !one.empty() && one.size() < 5 && std::popcount(one[0]) > 15);
    CHECK(!inked(wide(7055)).empty() && !inked(wide(7056)).empty() && !inked(wide(7077)).empty() && wide(7059) != wide(7060));
    // pictures, 32 x 32, on their heads and mirrored: the letter L (107) has its foot in the first rows and its bar at the right
    Rows picture;
    for (uint32_t at = font + 288 * 36 + 7078 * 72 + 107 * 128, y = 0; y < 32; y++, at += 4)
        picture.push_back(m.Read(at, 1) << 24 | m.Read(at + 1, 1) << 16 | m.Read(at + 2, 1) << 8 | m.Read(at + 3, 1));
    const Rows p = inked(picture);
    CHECK(p.size() > 15 && std::popcount(p.front()) > std::popcount(p.back()) && (p.front() & p.back()) == p.back() && (p.back() & (0u - p.back())) == (p.front() & (0u - p.front())));
}

// The machine's side of dc_bios.h: calls and their registers, functions of the program run in between, the
// end of a program, crashes, music, whole sectors, the font's place
static void CheckBios()
{
    auto p = std::make_unique<DcMachine>();
    DcMachine& m = *p;
    const DcBiosHost h = m.BiosHost();
    int left = -1, calls = 0;
    m.leave_game = [&](int reason) { left = reason; };
    m.PrepareBios();
    // jsr to the disc call; r0 to r5; then two functions of the program run (each counts and spoils registers), then back
    Put(m, 0x8C010000, {0x410B, 0x0009, 0x6503, 0xAFFE, 0x0009});       // jsr @r1; nop; mov r0,r5; bra to itself
    Put(m, 0x8C020000, {0x6242, 0x7201, 0x2422, 0xE011, 0xE822, 0x000B, 0x0009});     // [r4]++; r0 and r8 spoilt; rts
    m.bios_call = [&](int call, DcBiosRegs& r) {
        calls++;
        CHECK(call == DC_CALL_DISC && r.r[6] == 77 && r.pc == 0x8C010004 && r.pr == r.pc);
        r.r[0] = 1234;
        h.call_program(h.m, 0x8C020000, 0x8C100000), h.call_program(h.m, 0x8C020000, 0x8C100000);
        CHECK(Word(m, 0x8C100000) == 0);            // not before the call is over
    };
    Start(m, 0x8C010000);
    m.cpu.r[1] = h.call_address[DC_CALL_DISC], m.cpu.r[6] = 77, m.cpu.r[8] = 88, m.cpu.r[4] = 44;
    m.Run(1000);
    CHECK(calls == 1 && Word(m, 0x8C100000) == 2 && m.cpu.r[5] == 1234 && m.cpu.r[0] == 1234 && m.cpu.r[8] == 88 && m.cpu.r[4] == 44 && !m.stopped && left == -1);
    // FPSCR's flags: a function in between neither loses the program's nor leaves its own behind, and the end of
    // Run() keeps them. fdiv fr2,fr1 (a division by zero); mov r0,r5... as above; the function's own fdiv is 0 / 0
    Put(m, 0x8C010000, {0xF123, 0x410B, 0x0009, 0x6503, 0xAFFE, 0x0009});
    Put(m, 0x8C020000, {0xF123, 0x000B, 0x0009});
    m.bios_call = [&](int, DcBiosRegs& r) {
        CHECK((r.fpscr & 0x7C) == 0x20);
        m.cpu.fr[1] = 0, h.call_program(h.m, 0x8C020000, 0);
    };
    m.cpu.pc = 0x8C010000, m.cpu.fpscr = SH_FPSCR_DN | 1, m.cpu.fr[1] = 0x3F800000, m.cpu.fr[2] = 0;
    m.Run(m.now() + 1000);
    CHECK((m.cpu.fpscr & 0x7C) == 0x20 && m.cpu.pc - 0x8C010008 < 4);
    Put(m, 0x8C010000, {0xF123, 0xAFFE, 0x0009});   // the same with nothing in between: only the end of Run() keeps them
    m.cpu.pc = 0x8C010000, m.cpu.fpscr = SH_FPSCR_DN | 1, m.cpu.fr[1] = 0x3F800000, m.cpu.fr[2] = 0;
    m.Run(m.now() + 100);
    CHECK((m.cpu.fpscr & 0x7C) == 0x20);
    Put(m, 0x8C010000, {0x410B, 0x0009, 0x6503, 0xAFFE, 0x0009});
    // the function's rounding goes with it: 1 / 3 towards zero ends in ...AA, to nearest in ...AB
    Put(m, 0x8C010000, {0x410B, 0x0009, 0xF123, 0xAFFE, 0x0009});
    Put(m, 0x8C020000, {0x446A, 0x000B, 0x0009});   // lds r4,fpscr
    m.bios_call = [&](int, DcBiosRegs&) { h.call_program(h.m, 0x8C020000, SH_FPSCR_DN); };
    m.cpu.pc = 0x8C010000, m.cpu.fpscr = SH_FPSCR_DN | 1, m.cpu.fr[1] = 0x3F800000, m.cpu.fr[2] = 0x40400000;
    m.Run(m.now() + 1000);
    CHECK(m.cpu.fr[1] == 0x3EAAAAAA);
    // Two threads: the first one's function changes to the second thread's stack, which makes a call of its own; the
    // function called for that one changes back and ends. So the first thread goes on, not the one that called last
    Put(m, 0x8C010000, {0x410B, 0x0009, 0x7701, 0xAFFE, 0x0009});               // jsr @r1; add #1,r7; bra to itself
    Put(m, 0x8C020000, {0x6FA3, 0x410B, 0x0009, 0xE801, 0xAFFE, 0x0009});       // mov r10,r15; jsr @r1; mov #1,r8; bra to itself
    Put(m, 0x8C030000, {0x6FB3, 0x000B, 0x0009});                               // mov r11,r15; rts
    int asked_for = 0;
    m.bios_call = [&](int, DcBiosRegs&) { h.call_program(h.m, asked_for++ ? 0x8C030000 : 0x8C020000, 0); };
    m.cpu.pc = 0x8C010000, m.cpu.r[7] = m.cpu.r[8] = 0, m.cpu.r[10] = 0x8C00E000, m.cpu.r[11] = m.cpu.r[15] = 0x8C00F000;
    m.Run(m.now() + 1000);
    CHECK(asked_for == 2 && m.cpu.r[7] == 1 && m.cpu.r[8] == 0 && m.cpu.r[15] == 0x8C00F000);
    Put(m, 0x8C010000, {0x410B, 0x0009, 0x6503, 0xAFFE, 0x0009});
    m.bios_call = nullptr;                          // nobody behind the call: "not available"
    m.cpu.pc = 0x8C010000;
    m.Run(m.now() + 1000);
    CHECK(m.cpu.r[5] == ~0u && !m.stopped);
    // a unit may send the program somewhere else, with its registers as they were
    m.bios_call = [&](int, DcBiosRegs& r) { r.pc = 0x8C010006; };
    m.cpu.pc = 0x8C010000, m.cpu.r[5] = 5;
    m.Run(m.now() + 1000);
    CHECK(m.cpu.r[5] == 5 && m.cpu.pc == 0x8C010006);
    // a transfer works without the program switching the unit on, as after a console's start
    m.Write(0x8C100100, 0x12345678, 4);
    m.Write(0xFFA00010, 0x0C100100, 4), m.Write(0xFFA00014, 0x0C100200, 4), m.Write(0xFFA00018, 1, 4), m.Write(0xFFA0001C, 0x5431, 4);
    m.Run(m.now() + 100);
    CHECK(Word(m, 0x8C100200) == 0x12345678 && (Word(m, 0xFFA0001C) & 2) && Word(m, 0xFFA0002C) == 0x1203);
    // functions that never return don't fill memory
    for (int i = 0; i < 1000; i++) m.CallProgram(0x8C020000, 0);
    // coming to the end, and crashing without handlers of one's own
    Put(m, 0x8C010000, {0x000B, 0x0009});
    Start(m, 0x8C010000);
    m.cpu.pr = h.end_address;
    m.Run(m.now() + 1000);
    CHECK(m.stopped && left == DC_LEAVE_ENDED);
    m.Reset();
    left = -1;
    Put(m, 0x8C010000, {0x0000});
    Start(m, 0x8C010000);
    m.cpu.vbr = h.vector_base;
    m.Run(1000);
    CHECK(m.stopped && left == DC_LEAVE_CRASHED && m.cpu.spc == 0x8C010000);
    // an exception while another one is handled, with handlers of the program's own: that is told too, once
    m.Reset();
    int told = 0;
    m.leave_game = [&](int reason) { left = reason, told++; };
    left = -1;
    Put(m, 0x8C010000, {0x0000});
    Put(m, 0x8C000100, {0x0000});
    Start(m, 0x8C010000);
    m.Run(1000);
    CHECK(m.stopped && left == DC_LEAVE_CRASHED && told == 1 && m.cpu.pc == 0x8C000100);
    // an interrupt nobody handles is called one
    m.Reset();
    std::string line;
    m.log = [&](const std::string& s) { line = s; };
    Put(m, 0x8C010000, {0xAFFE, 0x0009});
    m.PrepareBios();
    Start(m, 0x8C010000);
    m.cpu.vbr = h.vector_base;
    m.Write(0xA05F6930, 1 << 3, 4), m.Raise(DC_IRQ_VBLANK_IN);
    m.Run(1000);
    CHECK(m.stopped && line.rfind("interrupt 320 at 8C0100", 0) == 0);
    m.log = nullptr;
    m.Reset();
    // the parts of the settings memory fill it, without gaps or overlap
    std::vector<int> used(DC_FLASH_SIZE);
    for (const DcSettingsPart& s : h.settings_part)
        for (uint32_t i = 0; i < s.size; i++) used[s.offset + i]++;
    CHECK(std::count(used.begin(), used.end(), 1) == int(DC_FLASH_SIZE) && h.system_number_at % 8 == 0 && h.system_number_at <= 16);
    // the font can be read to its last byte and is nobody else's place
    CheckLetters(m, h.font_address);
    m.font[0] = 0x12, m.font[DC_FONT_SIZE - 1] = 0x34;
    CHECK(m.Read(h.font_address, 1) == 0x12 && m.Read(h.font_address + DC_FONT_SIZE - 1, 4) == 0x34 && m.unknown.empty());
    // music: by the console's clock, 75 sectors a second
    uint32_t at = 0;
    const uint64_t sector = DC_CLOCK / 75;
    auto wait = [&](uint64_t sectors) { m.stopped = true; m.Run(m.now() + sectors * sector); };
    CHECK(h.sound_state(h.m, &at) == DC_SOUND_NONE);
    h.sound_play(h.m, 100, 110, 1);
    CHECK(h.sound_state(h.m, &at) == DC_SOUND_NONE);        // no disc
    struct Music : DcDisc { bool Read(uint32_t, uint32_t, uint8_t*) override { return false; } } music;
    music.tracks = {{1, 1, 1, 0, 110, 0}};
    m.disc = &music;
    h.sound_play(h.m, 100, 111, 1);
    CHECK(h.sound_state(h.m, &at) == DC_SOUND_NONE);        // goes on behind the disc's end
    h.sound_play(h.m, 100, 110, 1);
    wait(5);
    CHECK(h.sound_state(h.m, &at) == DC_SOUND_PLAYING && at == 105);
    h.sound_pause(h.m), wait(50);
    CHECK(h.sound_state(h.m, &at) == DC_SOUND_PAUSED && at == 105);
    h.sound_resume(h.m), wait(7);
    CHECK(h.sound_state(h.m, &at) == DC_SOUND_PLAYING && at == 102);        // the second time round
    wait(9);
    CHECK(h.sound_state(h.m, &at) == DC_SOUND_ENDED && at == 110);
    h.sound_play(h.m, 100, 110, DC_REPEAT_FOR_EVER), wait(1003);
    CHECK(h.sound_state(h.m, &at) == DC_SOUND_PLAYING && at == 103);
    h.sound_stop(h.m);
    CHECK(h.sound_state(h.m, nullptr) == DC_SOUND_NONE);
    h.sound_play(h.m, 5, 5, 0);
    CHECK(h.sound_state(h.m, nullptr) == DC_SOUND_NONE);
    m.disc = nullptr;
    h.disc_dma_done(h.m);
    CHECK(m.irq_state[0] >> DC_IRQ_DISC_DMA & 1);
    // the disc's kind, and whole sectors only where the file has them
    struct Whole : DcDisc
    {
        bool Read(uint32_t, uint32_t, uint8_t*) override { return false; }
        bool HasWhole() const override { return true; }
        bool ReadWhole(uint32_t s, uint32_t n, uint8_t* out) override { std::memset(out, int(s), n * 2352); return true; }
    } disc;
    std::vector<uint8_t> data(2352);
    CHECK(h.disc_kind(h.m) == DC_DISC_NONE && !h.disc_has_whole(h.m) && !h.disc_read_whole(h.m, 7, 1, data.data()));
    m.disc = &disc, disc.kind = DC_DISC_CD;
    CHECK(!h.disc_read_whole(h.m, 7, 1, data.data()));      // it has no tracks yet
    disc.tracks = {{1, 1, 1, 0, 8, 0}};
    CHECK(!h.disc_read_whole(h.m, 8, 1, data.data()) && !h.disc_read_whole(h.m, 7, 2, data.data()));
    CHECK(h.disc_kind(h.m) == DC_DISC_CD && h.disc_has_whole(h.m) && h.disc_read_whole(h.m, 7, 1, data.data()) && data[2351] == 7);
}

// The disc unit's disc_dma_seen: it clears the disc's DMA-end bit and nothing else, the same as a program's write of a 1 to it,
// and the interrupt isn't offered afterwards (a wrong bit here brings back the interrupt storm of round 8)
static void CheckDmaSeen()
{
    const uint32_t b14 = 1u << (DC_IRQ_DISC_DMA & 31);
    CHECK((DC_IRQ_DISC_DMA >> 5) == 0 && b14 == 1u << 14);
    auto p = std::make_unique<DcMachine>(), q = std::make_unique<DcMachine>();
    DcMachine& m = *p;
    DcMachine& n = *q;
    const DcBiosHost h = m.BiosHost();
    CHECK(h.disc_dma_seen != nullptr && h.disc_dma_done != nullptr);
    if (!h.disc_dma_seen || !h.disc_dma_done) return;              // the checks below would call nothing
    // only that bit of the normal state goes; external and error states stay; twice is the same as once
    m.irq_state[0] = 0xFFFFFFFF, m.irq_state[1] = 0x12345678, m.irq_state[2] = 0x9ABCDEF0;
    h.disc_dma_seen(h.m);
    CHECK(m.irq_state[0] == ~b14 && m.irq_state[1] == 0x12345678 && m.irq_state[2] == 0x9ABCDEF0);
    h.disc_dma_seen(h.m);
    CHECK(m.irq_state[0] == ~b14 && m.irq_state[1] == 0x12345678 && m.irq_state[2] == 0x9ABCDEF0);
    // the same as a program writing 1 << 14 to the normal state register (SB_IRQ)
    m.irq_state[0] = n.irq_state[0] = 0x0000C0FF, m.irq_state[1] = n.irq_state[1] = 0, m.irq_state[2] = n.irq_state[2] = 0;
    h.disc_dma_seen(h.m);
    n.Write(0xA05F6900, b14, 4);
    CHECK(m.irq_state[0] == 0x000080FF && n.irq_state[0] == m.irq_state[0] && n.irq_state[1] == 0 && n.irq_state[2] == 0);
    // offered while set; not offered once seen; offered again when the next end is raised
    m.irq_state[0] = m.irq_state[1] = m.irq_state[2] = 0;
    Put(m, 0x8C010000, {0x001B, 0xAFFD, 0x0009});   // sleep; bra back; nop
    Put(m, 0x8C000600, {0x002B, 0x0009});           // rte; nop (never clears the source)
    Start(m, 0x8C010000);
    m.Write(0xA05F6920, b14, 4);                    // the disc's DMA end at level 4, nothing else unmasked
    m.Run(m.now() + 1000);
    CHECK(m.interrupts == 0);
    h.disc_dma_done(h.m);
    m.Run(m.now() + 1000);
    CHECK(m.interrupts > 0 && m.intevt == 0x360);
    h.disc_dma_seen(h.m);
    m.Run(m.now() + 200);                           // ends a handler that may be running
    const uint64_t before = m.interrupts;
    m.Run(m.now() + 2000);
    CHECK(m.interrupts == before && !(m.irq_state[0] & b14));
    h.disc_dma_done(h.m);
    m.Run(m.now() + 1000);
    CHECK(m.interrupts > before && m.intevt == 0x360);
}

// Our system calls in the machine: a start, each group once, leaving, and a program from a disc
static void CheckCalls()
{
    auto p = std::make_unique<DcMachine>();
    DcMachine& m = *p;
    int left = -1, changed = 0;
    m.leave_game = [&](int reason) { left = reason; };
    m.settings_changed = [&] { changed++; };
    DcCalls system(m);
    const uint8_t loop[] = {0xFE, 0xAF, 0x09, 0x00};        // bra to itself
    const DcBiosProgram program{loop, sizeof loop};
    m.Write(0x8C300000, 1, 4), m.cpu.r[3] = 5;
    CHECK(system.Start(nullptr) == DC_START_NO_DISC && m.stopped);
    CHECK(system.Start(&program) == DC_START_OK && !m.stopped && m.cpu.pc == 0x8C010000 && m.cpu.r[15] == 0x8C00FFF0 && m.cpu.r[3] == 0 && Word(m, 0x8C300000) == 0);
    CHECK(m.cpu.pr == m.BiosHost().end_address && m.cpu.vbr == m.BiosHost().vector_base && sh_get_sr(&m.cpu) == 0x400000F0 && m.cpu.fpscr == (SH_FPSCR_DN | 1));
    auto call = [&](uint32_t entry, uint32_t r1, uint32_t r4, uint32_t r5, uint32_t r6, uint32_t r7) {
        m.cpu.r[0] = 0x55, m.cpu.r[1] = r1, m.cpu.r[4] = r4, m.cpu.r[5] = r5, m.cpu.r[6] = r6, m.cpu.r[7] = r7;
        m.cpu.pr = 0x8C010000, m.cpu.pc = Word(m, entry);
        m.Run(m.now() + 200);
        CHECK(m.stopped || m.cpu.pc - 0x8C010000 < 4);
        return m.cpu.r[0];
    };
    constexpr uint32_t INFO = 0x8C0000B0, FONT = 0x8C0000B4, SETTINGS = 0x8C0000B8, DISC = 0x8C0000BC, LEAVE = 0x8C0000E0;
    CHECK(call(INFO, 0, 0, 0, 0, 3) == 0x8C000068 && Word(m, 0x8C000068) == 0x4F434552);       // our number: "RECO"...
    CHECK(call(FONT, 0, 0, 0, 0, 0) == DC_FONT_AT);
    CHECK(call(SETTINGS, 0, 2, 0x8C100000, 0, 0) == 0 && Word(m, 0x8C100000) == 0x4000 && Word(m, 0x8C100004) == 0x4000);
    CHECK(call(SETTINGS, 0, 0x4000, 0x8C100000, 8, 2) == 8 && changed == 1 && Word(m, 0xA0204000) == 0x4000);
    CHECK(call(DISC, 0, 0, 0, 0, 1000) == ~0u);     // no such call
    m.Write(FONT, 0, 4), m.restore_entries();
    CHECK(call(FONT, 0, 0, 0, 0, 0) == DC_FONT_AT && !m.stopped && left == -1);
    // The console is started again: the font is free, and recompiled code is compared with memory anew
    CHECK(call(FONT, 1, 0, 0, 0, 0) == 0 && call(FONT, 1, 0, 0, 0, 0) == ~0u);
    static int ran;
    static const uint32_t entries[] = {0x8C010000};
    const ShCode piece{0x8C010000, 0x8C010004, sh_code_hash(loop, sizeof loop), [](ShCpu* cpu) { ran++, cpu->cycles -= 100; }, entries, 1};
    m.AddCode(&piece, 1);
    const uint8_t other[] = {0xFE, 0xAF, 0x09, 0x00, 0x01, 0x74}, changed_loop[] = {0x01, 0x74, 0xFD, 0xAF, 0x09, 0x00};
    for (const DcBiosProgram& started : {program, DcBiosProgram{changed_loop, sizeof changed_loop}, DcBiosProgram{other, sizeof other}})
    {
        CHECK(system.Start(&started) == DC_START_OK);
        ran = 0;
        m.Run(1000);
        CHECK((ran > 0) == (Word(m, 0x8C010000) == 0x0009AFFE));
    }
    CHECK(call(FONT, 1, 0, 0, 0, 0) == 0 && left == -1);
    call(LEAVE, 0, 1, 0, 0, 0);
    CHECK(m.stopped && left == DC_LEAVE_MENU);
    // a disc whose only file is that program. Its sectors: the start area, the descriptors, the directory, the file
    struct Disc : DcDisc
    {
        std::vector<uint8_t> data = std::vector<uint8_t>(32 * 2048);
        bool Read(uint32_t sector, uint32_t count, uint8_t* out) override
        {
            if (sector < 45000 || sector + count > 45032) return false;
            std::memcpy(out, &data[(sector - 45000) * 2048], size_t(count) * 2048);
            return true;
        }
        void Record(size_t at, uint32_t block, uint32_t bytes, uint8_t kind, const char* name, uint8_t length)
        {
            uint8_t* r = &data[at];
            r[0] = uint8_t((33 + length + 1) & ~1), r[25] = kind, r[32] = length;
            std::memcpy(r + 2, &block, 4), std::memcpy(r + 10, &bytes, 4), std::memcpy(r + 33, name, length);
        }
    } disc;
    disc.tracks = {{1, 1, 0, 0, 300, 0}, {3, 2, 0, 45000, 32, 1}};
    std::memcpy(&disc.data[0x60], "MAIN.BIN        ", 16);
    uint8_t* const first = &disc.data[16 * 2048];
    first[0] = 1, std::memcpy(first + 1, "CD001", 5), first[129] = 8;       // blocks of 2048 bytes
    disc.Record(16 * 2048 + 156, 45020, 2048, 2, "", 1);
    disc.Record(20 * 2048, 45021, sizeof loop, 0, "MAIN.BIN;1", 10);
    std::memcpy(&disc.data[21 * 2048], loop, sizeof loop);
    m.disc = &disc;
    CHECK(system.Start(nullptr) == DC_START_OK && !m.stopped && Word(m, 0x8C010000) == 0x0009AFFE && Word(m, 0x8C008060) == 0x4E49414D);
    m.Run(1000);
    CHECK(m.cpu.pc - 0x8C010000 < 4 && m.illegal == 0);
    disc.data[0x60] = 'X';
    CHECK(system.Start(nullptr) == DC_START_NO_SUCH_FILE && m.stopped);
}

#ifdef DC_CODE
// Recompiled code is only used while memory holds what it was made from
static void CheckReplaced(const std::vector<uint8_t>& program)
{
    auto p = std::make_unique<DcMachine>();
    DcMachine& m = *p;
    m.LoadRam(0x8C010000, program.data(), program.size());
    m.AddCode(code, sizeof code / sizeof *code);
    Start(m, 0x8C010000);
    m.Run(1000);
    CHECK(m.native_entries > 0);
    Put(m, 0x8C010000, {0xAFFE, 0x0009});           // other code in its place, and the cache emptied
    m.Write(0xFF00001C, 0x808, 4);
    Start(m, 0x8C010000);
    const uint64_t before = m.native_entries;
    m.Run(m.now() + 1000);
    CHECK(m.native_entries == before && m.cpu.pc == 0x8C010000);
    m.LoadRam(0x8C010000, program.data(), program.size());      // and back again
    Start(m, 0x8C010000);
    m.Run(m.now() + 1000);
    CHECK(m.native_entries > before);
}
#endif

static bool Bmp(const char* path, const std::vector<uint32_t>& picture, int w, int h)
{
    std::FILE* f = std::fopen(path, "wb");
    if (!f) return false;
    const uint32_t bytes = uint32_t(picture.size()) * 4, head[13] = {54 + bytes, 0, 54, 40, uint32_t(w), uint32_t(-h), 1 | 32 << 16, 0, bytes, 2835, 2835, 0, 0};
    std::fwrite("BM", 1, 2, f), std::fwrite(head, 4, 13, f), std::fwrite(picture.data(), 4, picture.size(), f);
    return std::fclose(f) == 0;
}

// --disc: three tracks as on every GD-ROM. The last is the file; the first, 300 sectors, holds made-up bytes; no music
struct PlainDisc : DcDisc
{
    std::vector<uint8_t> data;
    bool Read(uint32_t sector, uint32_t count, uint8_t* out) override
    {
        if (uint64_t(sector) + count <= 300)
        {
            for (uint32_t i = 0; i < count * 2048; i++) out[i] = uint8_t((sector * 2048 + i) * 2654435761u >> 24);
            return true;
        }
        const uint64_t there = data.size() / 2048;
        if (sector < 45000 || uint64_t(sector - 45000) + count > there) return false;
        std::memcpy(out, &data[size_t(sector - 45000) * 2048], size_t(count) * 2048);
        return true;
    }
};

// The sound chip and its processor: sound_arm.s beside this file, assembled (how: its first lines)
static const uint32_t SOUND_ARM[] = {
    0xEA000015, 0xEA00003C, 0xEA000037, 0xEAFFFFFE, 0xEAFFFFFE, 0xEAFFFFFE,
    0xEAFFFFFE, 0xE599B500, 0xE58AB014, 0xE599C0A0, 0xE59AB028, 0xE18BB00C,
    0xE58AB028, 0xE589C0A4, 0xE3A0C001, 0xE589C504, 0xE59AC018, 0xE28CC001,
    0xE58AC018, 0xE3A0C020, 0xE589C0B8, 0xE58A801C, 0xE25EF004, 0xE3A0D801,
    0xE321F0D1, 0xE3A0DA0F, 0xE3A08011, 0xE59F9090, 0xE3A0AA01, 0xE321F0D3,
    0xE3A08022, 0xE59F9080, 0xE3A0AA01, 0xE3A00005, 0xEF000042, 0xE58A0000,
    0xE0810392, 0xE58A0004, 0xE58A8008, 0xE3A01040, 0xE58910A8, 0xE3A01000,
    0xE58910AC, 0xE3A01040, 0xE58910B0, 0xE3A01E1F, 0xE5891090, 0xE599109C,
    0xE3811040, 0xE589109C, 0xE321F093, 0xE3A03000, 0xE3A04000, 0xE2833001,
    0xE2844001, 0xE1530004, 0x158A302C, 0xE58A3010, 0xEAFFFFF9, 0xE2800001,
    0xE14FC000, 0xE58AC00C, 0xE1B0F00E, 0xE3A00055, 0xE1B0F00E, 0x00802800,
};

static void CheckSound()
{
    constexpr uint32_t REGS = 0xA0700000, MEM = 0xA0800000, OUT = MEM + 0x1000;
    constexpr uint64_t MS = DC_CLOCK / 1000;
    // the timers alone, seen by the main processor: a step every 1 << n samples, from where they were set
    {
        auto p = std::make_unique<DcMachine>();
        DcMachine& m = *p;
        Put(m, 0x8C010000, {0xAFFE, 0x0009});
        Start(m, 0x8C010000);
        m.Run(MS);
        m.Write(REGS + 0x2890, 0x0200 | 0xFE, 4);      // timer A: every 4 samples, from FE
        m.Write(REGS + 0x2894, 0x0000 | 0x10, 4);      // timer B: every sample, from 10
        const uint64_t from = m.sound_samples;
        m.Run(m.now() + 3 * MS);
        const uint32_t a = m.Read(REGS + 0x2890, 4), b = m.Read(REGS + 0x2894, 4);
        const uint64_t n = m.sound_samples - from;
        CHECK(n == 132 || n == 133);                    // 3 ms of 44,100 samples a second
        CHECK(a == (0x0200 | ((0xFE + n / 4) & 0xFF)));
        CHECK(b == ((0x10 + n) & 0xFF));
        CHECK((m.Read(REGS + 0x28B8, 4) & 0x1C0) == 0x40);      // only A went over FF
        CHECK(m.Read(REGS + 0x28A0, 4) == 0x40);
        CHECK(!(m.irq_state[1] & 2));                   // not enabled for the main processor
        m.Write(REGS + 0x28B4, 0x40, 4);                // enabled: the system chip sees it at once
        CHECK(m.irq_state[1] & 2);
        m.Write(REGS + 0x28BC, 0x40, 4);                // cleared
        CHECK(!(m.irq_state[1] & 2) && m.Read(REGS + 0x28B8, 4) == 0);
        CHECK(m.Read(REGS + 0x2C00, 4) == 1 && m.arm.cycles == 0);      // the processor was held all the time
    }
    // our program on the sound processor
    auto p = std::make_unique<DcMachine>();
    DcMachine& m = *p;
    Put(m, 0x8C010000, {0xAFFE, 0x0009});
    Start(m, 0x8C010000);
    for (size_t i = 0; i < std::size(SOUND_ARM); i++) m.Write(MEM + uint32_t(i) * 4, SOUND_ARM[i], 4);
    m.Write(REGS + 0x28B4, 0x20, 4);                    // the sound processor may interrupt the main one
    m.Run(MS);
    CHECK(Word(m, OUT + 0x10) == 0 && m.arm.cycles == 0);   // held in reset: nothing runs
    m.Write(REGS + 0x2C00, 0, 4);                       // let go
    m.Run(m.now() + 10 * MS);
    CHECK(Word(m, OUT) == 6);                           // the SWI came back with r0 + 1
    CHECK(Word(m, OUT + 0x04) == 0x55 && m.arm.undefined == 1);
    CHECK(Word(m, OUT + 0x08) == 0x22);                 // supervisor's r8, not FIQ mode's
    CHECK(Word(m, OUT + 0x0C) == 0xD3);                 // what SWI saved: supervisor mode, both interrupts off
    CHECK(Word(m, OUT + 0x14) == 5);                    // the level of timer A
    CHECK(Word(m, OUT + 0x18) == 1);                    // 441 samples: once at about 34
    CHECK(Word(m, OUT + 0x1C) == 0x11);                 // FIQ mode's own r8
    CHECK(Word(m, OUT + 0x28) == 0x40);
    CHECK(m.irq_state[1] & 2);                          // and the main processor was asked
    m.Write(REGS + 0x28BC, 0x20, 4);
    CHECK(!(m.irq_state[1] & 2));
    const uint32_t beat = Word(m, OUT + 0x10);
    m.Run(m.now() + MS);
    CHECK(beat > 1000 && Word(m, OUT + 0x10) > beat);   // the main processor sees it going on
    m.Run(m.now() + 89 * MS);                           // 100 ms in all: 4,410 samples, 1 + (4,410 - 34) / 512
    CHECK(Word(m, OUT + 0x18) == 9);
    CHECK(Word(m, OUT + 0x2C) == 0);                    // each fast interrupt came back to the instruction it stopped before
    // the main processor asks (SCIPD bit 5); the program clears whatever it saw
    m.Write(REGS + 0x289C, 0x60, 4);
    m.Write(REGS + 0x28A0, 0x20, 4);
    m.Run(m.now() + MS / 10);
    // (timers B and C count too, from 0 every sample, so they are pending as well: not enabled, they ask nothing)
    CHECK(Word(m, OUT + 0x18) == 10 && Word(m, OUT + 0x28) == 0x1E0 && (m.Read(REGS + 0x28A0, 4) & 0x60) == 0);
    // held again: it stops; let go: it starts from 0 again
    m.Write(REGS + 0x2C00, 1, 4);
    const uint32_t stopped = Word(m, OUT + 0x10);
    const uint64_t cycles = m.arm.cycles;
    m.Run(m.now() + MS);
    CHECK(Word(m, OUT + 0x10) == stopped && m.arm.cycles == cycles);
    m.Write(OUT, 0, 4);
    m.Write(REGS + 0x2C00, 0, 4);
    m.Run(m.now() + MS);
    CHECK(Word(m, OUT) == 6 && m.arm.strays == 0);
    // the same program twice gives the same at every moment, however often the main processor looks
    auto q = std::make_unique<DcMachine>();
    DcMachine& n = *q;
    Put(n, 0x8C010000, {0xAFFE, 0x0009});
    Start(n, 0x8C010000);
    for (size_t i = 0; i < std::size(SOUND_ARM); i++) n.Write(MEM + uint32_t(i) * 4, SOUND_ARM[i], 4);
    auto r = std::make_unique<DcMachine>();
    DcMachine& o = *r;
    Put(o, 0x8C010000, {0xAFFE, 0x0009});
    Start(o, 0x8C010000);
    for (size_t i = 0; i < std::size(SOUND_ARM); i++) o.Write(MEM + uint32_t(i) * 4, SOUND_ARM[i], 4);
    n.Write(REGS + 0x2C00, 0, 4), o.Write(REGS + 0x2C00, 0, 4);
    bool same = true;
    for (int i = 1; i <= 200; i++)
    {
        n.Run(n.now() + 9973);                          // n looks often, o only every tenth time
        if (i % 10 == 0)
        {
            o.Run(n.now());
            same &= Word(n, OUT + 0x10) == Word(o, OUT + 0x10) && n.arm.cycles == o.arm.cycles && Word(n, OUT + 0x18) == Word(o, OUT + 0x18);
        }
        else (void)Word(n, OUT + 0x10);
    }
    CHECK(same);
    // a read of sound memory brings the sound processor up to the main processor's time first
    n.Run(n.now() + 12345);
    (void)Word(n, OUT + 0x10);
    const uint64_t due = n.now() * DC_ARM_NUM / DC_ARM_DEN;
    CHECK(n.arm_time >= due && n.arm_time < due + 8);
}

// sound_start.s beside this file, assembled as sound_arm.s says
static const uint32_t SOUND_START[] = {
    0xEA000015, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000,
    0x00000000, 0xE59F8050, 0xE3A09A01, 0xE598A480, 0xE20AA007, 0xE35A0002,
    0x12899004, 0xE599B000, 0xE28BB001, 0xE589B000, 0xE3A0A0F6, 0xE588A010,
    0xE3A0A040, 0xE588A024, 0xE3A0A001, 0xE588A484, 0xE25EF004, 0xE3A01A01,
    0xE321F093, 0xE5910008, 0xE2800001, 0xE5810008, 0xEAFFFFFB, 0x00802880,
};

// What the console's start-up leaves in the sound chip: a sound program that sets up no interrupt gets timer A's all the same
static void CheckSoundStart()
{
    constexpr uint32_t REGS = 0xA0700000, MEM = 0xA0800000, OUT = MEM + 0x1000;
    auto p = std::make_unique<DcMachine>();
    DcMachine& m = *p;
    DcCalls system(m);
    const uint8_t loop[] = {0xFE, 0xAF, 0x09, 0x00};        // bra to itself
    const DcBiosProgram program{loop, sizeof loop};
    for (int again = 0; again < 2; again++)                 // (the second time after a reset of the console)
    {
        CHECK(system.Start(&program) == DC_START_OK);
        for (uint32_t i = 0; i < 0x1100; i += 4) m.Write(MEM + i, 0, 4);
        for (size_t i = 0; i < std::size(SOUND_START); i++) m.Write(MEM + uint32_t(i) * 4, SOUND_START[i], 4);
        m.Run(m.now() + DC_CLOCK / 100);
        CHECK(!(m.irq_state[1] & 2));                       // the main processor isn't asked
        m.Write(REGS + 0x2C00, 0, 4);
        m.Run(m.now() + DC_CLOCK / 10);
        const uint32_t beats = Word(m, OUT);
        CHECK(beats >= 440 && beats <= 442 && Word(m, OUT + 4) == 0 && Word(m, OUT + 8) > 1000);    // 4,410 a second
        m.Write(REGS + 0x2C00, 1, 4);
        m.Write(REGS + 0x289C, 0, 4);
    }
}

// sound_arm2.s beside this file, assembled as sound_arm.s says
static const uint32_t SOUND_ARM2[] = {
    0xEA000006, 0xEAFFFFFE, 0xEA000013, 0xEAFFFFFE, 0xEAFFFFFE, 0xEAFFFFFE,
    0xEAFFFFFE, 0xEAFFFFFE, 0xE3A0AA01, 0xE321F0D1, 0xE3A080F8, 0xE3A090F9,
    0xE3A0D0FD, 0xE3A0E0FE, 0xE3A0AA01, 0xE321F0D0, 0xE3A08018, 0xE3A09019,
    0xE3A0D01D, 0xE3A0E01E, 0xEF000001, 0xEF000002, 0xEAFFFFFE, 0xE14F0000,
    0xE51E1004, 0xE20110FF, 0xE3510001, 0x058A0000, 0x01B0F00E, 0xE3510003,
    0x058A0020, 0x0A00000C, 0xE321F0D1, 0xE3A00C11, 0xE8C06300, 0xE58A8004,
    0xE3A010A8, 0xE3A020A9, 0xE28A3E12, 0xE8830006, 0xE8D30300, 0xE28A3E11,
    0xE8C30300, 0xE58A8118, 0xEF000003, 0xE321F0D2, 0xE3A010D3, 0xE169F001,
    0xE3A0DC12, 0xE28F200C, 0xE58D2004, 0xE3A01077, 0xE58D1000, 0xE8DD8001,
    0xE10F3000, 0xE58A3008, 0xE58A000C, 0xE59F4034, 0xE5945000, 0xE58A5010,
    0xE3A04602, 0xE5945000, 0xE58A5014, 0xE59F6020, 0xE3A07001, 0xE5867000,
    0xE5967000, 0xE2077001, 0xE58A7018, 0xE3A07099, 0xE58A701C, 0xEAFFFFFE,
    0x007FFFFC, 0x00802C00,
};

// The sound processor's other modes: STM/LDM with ^ (with and without pc), the saved status word when the mode
// changes, sound memory seen again above 2 MB, and the reset word, which the processor can't write itself
static void CheckSoundModes()
{
    constexpr uint32_t REGS = 0xA0700000, MEM = 0xA0800000, OUT = MEM + 0x1000;
    auto p = std::make_unique<DcMachine>();
    DcMachine& m = *p;
    Put(m, 0x8C010000, {0xAFFE, 0x0009});
    Start(m, 0x8C010000);
    for (size_t i = 0; i < std::size(SOUND_ARM2); i++) m.Write(MEM + uint32_t(i) * 4, SOUND_ARM2[i], 4);
    m.Write(MEM + 0x1FFFFC, 0xCAFEF00D, 4);            // the last word of the 2 MB
    m.Write(REGS + 0x2C00, 0, 4);                       // let go
    m.Run(m.now() + DC_CLOCK / 1000);
    CHECK(Word(m, OUT + 0x1C) == 0x99);                 // the end was reached
    CHECK((Word(m, OUT + 0x00) & 0xFF) == 0xD0);        // SWI from user mode saved user mode, not supervisor's
    CHECK((Word(m, OUT + 0x20) & 0xFF) == 0xD1);        // SWI from FIQ mode saved FIQ mode
    CHECK(Word(m, OUT + 0x100) == 0x18 && Word(m, OUT + 0x104) == 0x19 && Word(m, OUT + 0x108) == 0x1D && Word(m, OUT + 0x10C) == 0x1E);
    CHECK(Word(m, OUT + 0x04) == 0xF8);                 // STM ^ in FIQ mode left FIQ's own r8 alone
    CHECK(Word(m, OUT + 0x110) == 0xA8 && Word(m, OUT + 0x114) == 0xA9);    // LDM ^ without pc loaded the user's r8, r9
    CHECK(Word(m, OUT + 0x118) == 0xF8);                // and not FIQ mode's
    CHECK((Word(m, OUT + 0x08) & 0xFF) == 0xD3 && Word(m, OUT + 0x0C) == 0x77);     // LDM ^ with pc: SPSR back, r0 loaded
    CHECK(Word(m, OUT + 0x10) == 0xCAFEF00D);           // 7FFFFC is 1FFFFC
    CHECK(Word(m, OUT + 0x14) == SOUND_ARM2[0]);        // 200000 is 000000
    CHECK(Word(m, OUT + 0x18) == 0 && (m.Read(REGS + 0x2C00, 4) & 1) == 0);         // its own write of 1 to 2C00 held nothing
    CHECK(m.arm.strays == 0 && m.arm.undefined == 0);
}

// When the sound chip's interrupts come: to the main processor in the cycle its sample belongs to (with 28B4 set
// the chip is looked at every sample), and the samples counted exactly every 64 cycles of the sound processor's
static void CheckSoundTiming()
{
    constexpr uint32_t REGS = 0xA0700000, MEM = 0xA0800000;
    constexpr uint64_t MS = DC_CLOCK / 1000;
    {
        auto p = std::make_unique<DcMachine>();
        DcMachine& m = *p;
        Put(m, 0x8C010000, {0xAFFE, 0x0009});
        Start(m, 0x8C010000);
        m.Run(MS);
        m.Write(REGS + 0x28B4, 0x40, 4);                // timer A to the main processor
        m.Write(REGS + 0x2890, 0x0000 | 0xF0, 4);       // a step every sample from F0: over FF at the 16th
        const uint64_t over = m.sound_samples + 15;     // the sample that brings it over (counted from 0)
        const uint64_t at = (over * 2'000'000 + 440) / 441;     // the main processor's first cycle in that sample
        uint64_t last_clear = m.now();
        for (int i = 0; i < 200000 && !(m.irq_state[1] & 2); i++) last_clear = m.now(), m.Run(m.now() + 1);
        // (seen at the end of the instruction that reaches that cycle: a few cycles of slack, far below a sample's 4,535)
        CHECK((m.irq_state[1] & 2) && last_clear < at + 4 && m.now() >= at && m.now() < at + 8);
        CHECK(m.sound_samples == over + 1);
    }
    {   // the sound processor running (sound_arm.s): after any look, the samples counted are exactly those whose
        // first cycle (64 n) the processor has reached
        auto p = std::make_unique<DcMachine>();
        DcMachine& m = *p;
        Put(m, 0x8C010000, {0xAFFE, 0x0009});
        Start(m, 0x8C010000);
        for (size_t i = 0; i < std::size(SOUND_ARM); i++) m.Write(MEM + uint32_t(i) * 4, SOUND_ARM[i], 4);
        m.Write(REGS + 0x2C00, 0, 4);
        bool exact = true;
        for (int i = 0; i < 3000; i++)
        {
            m.Run(m.now() + 997 + uint64_t(i % 13) * 7);
            (void)m.Read(REGS + 0x2890, 4);             // a look brings the chip up to now
            exact &= m.sound_samples >= 1 && (m.sound_samples - 1) * 64 <= m.arm_time && m.arm_time < m.sound_samples * 64;
        }
        CHECK(exact && m.arm.cycles > 0);
    }
}

// sound_l1.s and sound_l2.s beside this file, assembled as sound_arm.s says
static const uint32_t SOUND_L1[] = {
    0xE59F0020, 0xE3A02A01, 0xE5921000, 0xE3510000, 0x0AFFFFFC, 0xE3A01040,
    0xE58010B4, 0xE3A01001, 0xE5821004, 0xEAFFFFFE, 0x00802800,
};
static const uint32_t SOUND_L2[] = {
    0xEA000016, 0xEAFFFFFE, 0xEAFFFFFE, 0xEAFFFFFE, 0xEAFFFFFE, 0xEAFFFFFE,
    0xEAFFFFFE, 0xE59F8080, 0xE5989000, 0xE2099007, 0xE3A0AA01, 0xE59AB000,
    0xE08AC10B, 0xE58C9004, 0xE28BB001, 0xE58AB000, 0xE3590001, 0x03A0B040,
    0x13A0B080, 0xE59FC054, 0xE58CB000, 0xE3A0B001, 0xE588B004, 0xE25EF004,
    0xE59F0044, 0xE3A01040, 0xE58010A8, 0xE3A01080, 0xE58010AC, 0xE3A01000,
    0xE58010B0, 0xE59F102C, 0xE58010A4, 0xE3A010C0, 0xE580109C, 0xE3A010F0,
    0xE3A020F0, 0xE2803090, 0xE8830006, 0xE321F093, 0xEAFFFFFE, 0x00802D00,
    0x008028A4, 0x00802800, 0x000007FF,
};

// When the sound processor itself enables an interrupt to the main processor (28B4) during a look of the main
// processor's, the chip is looked at every sample from then on: the interrupt comes in the main cycle of the sample
// that brings timer A over FF, not at the next look of the every-32-samples rate set when the processor was let go
static void CheckSoundL1()
{
    constexpr uint32_t REGS = 0xA0700000, MEM = 0xA0800000;
    auto p = std::make_unique<DcMachine>();
    DcMachine& m = *p;
    Put(m, 0x8C010000, {0xAFFE, 0x0009});
    Start(m, 0x8C010000);
    for (size_t i = 0; i < std::size(SOUND_L1); i++) m.Write(MEM + uint32_t(i) * 4, SOUND_L1[i], 4);
    m.Write(REGS + 0x2C00, 0, 4);
    m.Run(m.now() + DC_CLOCK / 1000);
    m.Write(REGS + 0x2890, 0xF0, 4);                    // timer A every sample from F0: over FF 16 samples on
    m.Write(MEM + 0x1000, 1, 4);                        // now the sound processor enables it for us, inside a look of ours
    for (int i = 0; i < 100000 && !m.Read(MEM + 0x1004, 4); i++) m.Run(m.now() + 50);
    for (int i = 0; i < 400000 && !(m.irq_state[1] & 2); i++) m.Run(m.now() + 1);
    const uint64_t seen = m.now();
    const uint32_t count = m.Read(REGS + 0x2890, 4) & 0xFF;    // steps since the overflow (a look: brings it up to now)
    const uint64_t over = m.sound_samples - 1 - count, at = (over * 2'000'000 + 440) / 441;
    CHECK((m.irq_state[1] & 2) && seen >= at && seen < at + 8);
}

// Two fast-interrupt sources pending at once (timers A and B over FF in the same sample, levels 1 and 2). The handler
// clears its own source and then says done (2D04); the second source is still pending and enabled, so its fast
// interrupt follows at once (dc_aica.h: 2D04 looks again)
static void CheckSoundSecondSource()
{
    constexpr uint32_t REGS = 0xA0700000, MEM = 0xA0800000, OUT = MEM + 0x1000;
    auto p = std::make_unique<DcMachine>();
    DcMachine& m = *p;
    Put(m, 0x8C010000, {0xAFFE, 0x0009});
    Start(m, 0x8C010000);
    for (size_t i = 0; i < std::size(SOUND_L2); i++) m.Write(MEM + uint32_t(i) * 4, SOUND_L2[i], 4);
    m.Write(REGS + 0x2C00, 0, 4);
    m.Run(m.now() + DC_CLOCK / 1000);                   // 44 samples: both timers went over FF after 16
    (void)m.Read(REGS + 0x2890, 4);
    CHECK(Word(m, OUT) == 2 && Word(m, OUT + 4) == 1 && Word(m, OUT + 8) == 2);
    CHECK(m.arm.strays == 0 && m.arm.undefined == 0);
}
// The voices (dc_voice.cpp), from the main processor's side, the sound processor held: waves of our own, every number worked out by
// hand from the registers' meaning. Gains: 6 dB down is 16423 / 32768, so 16384 becomes 8211
static void CheckVoices()
{
    constexpr uint32_t REGS = 0xA0700000, MEM = 0xA0800000;
    auto p = std::make_unique<DcMachine>();
    DcMachine& m = *p;
    Put(m, 0x8C010000, {0xAFFE, 0x0009});
    Start(m, 0x8C010000);
    uint64_t from = 0;
    const auto reg = [&](uint32_t voice, uint32_t at, uint32_t v) { m.Write(REGS + voice * 0x80 + at, v, 4); };
    const auto monitor = [&](uint32_t voice, uint32_t at = 0x2810) { m.Write(REGS + 0x280C, voice << 8, 4); return m.Read(REGS + at, 4); };
    const auto run = [&](uint64_t samples) { m.Run(m.now() + samples * DC_CLOCK / 44100 + 1), (void)m.Read(REGS + 0x2890, 4); };
    const auto left = [&](uint64_t i) { return int(m.aica.sound[(from + i) % DcAica::SOUND_KEPT * 2]); };
    const auto right = [&](uint64_t i) { return int(m.aica.sound[(from + i) % DcAica::SOUND_KEPT * 2 + 1]); };
    struct Key { uint32_t flags, start, loop, end, pitch = 0, volume = 0xF00, quieter = 0, lfo = 0, release = 0x1F, envelope = 0x1F; };
    const auto play = [&](uint32_t voice, const Key& k) {
        reg(voice, 4, k.start & 0xFFFF), reg(voice, 8, k.loop), reg(voice, 0xC, k.end), reg(voice, 0x10, k.envelope), reg(voice, 0x14, k.release);
        reg(voice, 0x18, k.pitch), reg(voice, 0x1C, k.lfo), reg(voice, 0x24, k.volume), reg(voice, 0x28, k.quieter << 8);
        reg(voice, 0, 0xC000 | k.flags | k.start >> 16);
        from = m.aica.made;
    };
    const auto off = [&](uint32_t voice) { reg(voice, 0, 0x8000 | (m.Read(REGS + voice * 0x80, 4) & 0x3FFF)), from = m.aica.made; };
    const auto word = [&](uint32_t at, std::initializer_list<int> v) { for (int x : v) m.Write(MEM + at, uint32_t(x) & 0xFFFF, 2), at += 2; };
    constexpr uint32_t LOOP = 0x200, BITS8 = 0x80, ADPCM = 0x100, STREAM = 0x180, FULL = 0x20000;
    word(0x10000, {1000, -2000, 3000, -4000});
    for (uint32_t i = 0; i < 0x400; i += 4) m.Write(MEM + FULL + i, 0x40404040, 4);      // 8 bits: 16384 all along
    word(0x11000, {0x0F07});                            // ADPCM: 7, 0, 15, 0
    word(0x12000, {0x7FFF, 0x7FFF});
    CHECK(monitor(5) == 0x7FF8);                        // never played: released, silent, no end
    m.Write(REGS + 0x2800, 15, 4);

    // 16 bits, once: each sample, then nothing; the end is told once and the key is up
    play(5, {0, 0x10000, 0, 4});
    run(8);
    CHECK(left(0) == 1000 && left(1) == -2000 && left(2) == 3000 && left(3) == -4000 && left(4) == 0 && right(3) == -4000 && right(5) == 0);
    CHECK(monitor(5) == 0xFFF8 && monitor(5) == 0x7FF8 && monitor(5, 0x2814) == 4);
    CHECK(!(m.Read(REGS + 5 * 0x80, 4) & 0xC000));
    reg(6, 0, 0x8000), from = m.aica.made;              // "now" for another voice doesn't start it again
    run(4);
    CHECK(left(0) == 0 && left(3) == 0);
    // an octave lower, from sample 1 to 3 round and round: halfway between two samples lies their mean, also over the loop
    play(5, {LOOP, 0x10000, 1, 3, 0xF << 11, 0xF00, 0, 0, 1 << 10 | 0x1F});
    run(12);
    const int half[] = {1000, -500, -2000, 500, 3000, 500, -2000, 500, 3000, 500};
    for (uint32_t i = 0; i < std::size(half); i++) CHECK(left(i) == half[i]);
    CHECK((monitor(5) & 0xE000) == (0x8000 | 2 << 13) && !(monitor(5) & 0x1FFF));       // round the loop; second decay, not one step down
    off(5);
    run(400);
    // volume, pan, attenuation, everything's volume, one loudspeaker
    play(7, {LOOP | BITS8, FULL, 0, 0x400, 0, 0xD00 | 0x1F});
    run(40);
    CHECK(left(3) == 8211 && right(3) == 0);
    reg(7, 0x24, 0xF02), from = m.aica.made, run(4);
    CHECK(left(2) == 8211 && right(2) == 16384);
    reg(7, 0x24, 0xF12), from = m.aica.made, run(4);
    CHECK(left(2) == 16384 && right(2) == 8211);
    reg(7, 0x24, 0xF00), reg(7, 0x28, 0x10 << 8), from = m.aica.made, run(4);
    CHECK(left(2) == 8211 && right(2) == 8211);
    reg(7, 0x24, 0), from = m.aica.made, run(4);
    CHECK(left(2) == 0 && right(2) == 0);
    reg(7, 0x28, 0), reg(7, 0x24, 0xF1F), m.Write(REGS + 0x2800, 0x800D, 4), from = m.aica.made, run(4);
    CHECK(left(2) == 8211 && right(2) == 8211);
    m.Write(REGS + 0x2800, 0, 4), from = m.aica.made, run(4);
    CHECK(left(2) == 0 && right(2) == 0);
    m.Write(REGS + 0x2800, 15, 4), reg(7, 0x24, 0xF00);
    // released: the shortest time is 3.6 ms from the loudest to nothing, a straight line in dB (6.4 steps of 3/32 dB a sample)
    off(7);
    run(300);
    CHECK(left(9) == 8211 && left(100) > 0 && left(100) < 20 && left(200) == 0);
    CHECK((monitor(7) & 0x7FFF) == 0x7FF8);
    // ADPCM: 7 is up 15/8 of a step of 127; the loop goes on from the state it had there, or (streams) from the one it has
    play(8, {LOOP | ADPCM, 0x11000, 2, 4});
    run(8);
    CHECK(left(0) == 238 && left(1) == 276 && left(2) == -235 && left(3) == -154 && left(4) == -235 && left(5) == -154 && left(6) == -235);
    off(8), run(300);
    play(8, {LOOP | STREAM, 0x11000, 2, 4});
    run(8);
    CHECK(left(3) == -154 && left(4) == -1254);
    off(8), run(300);
    // the oscillator, square, at its fastest (256 samples a turn): on the volume 255 steps down for the first half, on the pitch up
    play(9, {LOOP | BITS8, FULL, 0, 0x400, 0, 0xF00, 0, 31 << 10 | 1 << 3 | 7});
    run(200);
    CHECK(left(0) == 1045 && left(126) == 1045 && left(127) == 16384);
    off(9), run(300);
    play(10, {BITS8, FULL, 0, 0x400, 0, 0xF00, 0, 31 << 10 | 1 << 8 | 7 << 5});     // 494 cents
    run(90);
    CHECK(monitor(10, 0x2814) == uint32_t(double(m.aica.made - from) * 1.32727));
    off(10), run(300);
    play(14, {BITS8, FULL, 0, 0x400, 0, 0xF00, 0, 31 << 10 | 1 << 8 | 5 << 5});     // 112 cents
    run(90);
    CHECK(monitor(14, 0x2814) == uint32_t(double(m.aica.made - from) * 1.0663));
    off(14), run(300);
    // 8 bits have a sign too
    word(0x13000, {0xC040, 0x1080});
    play(15, {BITS8, 0x13000, 0, 4});
    run(6);
    CHECK(left(0) == 16384 && left(1) == -16384 && left(2) == -32768 && left(3) == 4096 && left(4) == 0);
    off(10), run(300);
    // an end of 0 is the whole 65,536 samples
    play(13, {LOOP | BITS8, FULL, 0, 0});
    run(90);
    CHECK(monitor(13, 0x2814) == uint32_t(m.aica.made - from));
    reg(6, 0, 0x8000);                                  // "now" for another voice: a held one plays on, it doesn't start again
    run(20);
    CHECK(monitor(13, 0x2814) == uint32_t(m.aica.made - from));
    off(13), run(300);
    // more than 16 bits hold
    play(11, {LOOP, 0x12000, 0, 2});
    play(12, {LOOP, 0x12000, 0, 2});
    run(6);
    CHECK(left(3) == 32767 && right(3) == 32767);
    off(11);
    off(12), run(300);
    // ---- the envelope, 15 at 14's bits 10-13: not sped up, whatever the pitch. Rate 32 up is 47 ms from 0 to 3FF: 0.4935 a sample
    constexpr uint32_t PLAIN = 15 << 10 | 0x1F;
    play(20, {LOOP | BITS8, FULL, 0, 0x400, 1 << 11 | 0x200, 0xF00, 0, 0, PLAIN, 16});
    run(1500);
    CHECK(left(599) == 16384 * 679 / 1024 && left(1400) == 16384);      // 17F + 600 steps = 679.1, a straight line of the loudness
    off(20), run(300);
    // sped up by 2 * 2 and the pitch's top bit: 14 * 2 + 5 = 33, 38 ms, 0.6104 a sample
    play(21, {LOOP | BITS8, FULL, 0, 0x400, 0x200, 0xF00, 0, 0, 2 << 10 | 0x1F, 14});
    run(600);
    CHECK(left(499) == 16384 * 688 / 1024);
    off(21), run(300);
    // first decay at rate 48 (43 ms) until it is 31 steps down (level 1), then the second at rate 32 (690 ms)
    constexpr uint32_t DECAYS = 0x1F | 24 << 6 | 16 << 11;
    play(22, {LOOP | BITS8, FULL, 0, 0x400, 0, 0xF00, 0, 0, PLAIN | 1 << 5, DECAYS});
    run(1100);
    CHECK(left(0) == 16384 && left(40) == 13061 && left(1058) == 8211);         // 21 and 64 steps down
    off(22), run(300);
    // the same, but the first decay waits for the loop start
    play(23, {LOOP | BITS8, FULL, 1000, 0x400, 0, 0xF00, 0, 0, PLAIN | 1 << 5 | 0x4000, DECAYS});
    run(1100);
    CHECK(left(500) == 16384 && left(1000) == 16384 && left(1040) == 13061);
    off(23), run(300);
    // a stream's end is a multiple of four; noise isn't made, and not the memory either; the second megabyte
    play(24, {STREAM, 0x11000, 0, 2});
    run(8);
    CHECK(left(0) == 238 && left(1) == 276 && left(2) == -235 && left(3) == -154 && left(4) == 0);
    play(25, {0x400 | LOOP | BITS8, FULL, 0, 0x400});
    run(8);
    CHECK(left(3) == 0 && right(3) == 0);
    off(25), run(300);
    m.Write(MEM + 0x115000, 0x40404040, 4);
    play(26, {BITS8, 0x115000, 0, 4});
    run(8);
    CHECK(left(0) == 16384 && left(3) == 16384 && left(4) == 0);
    play(26, {0, 0x115000, 0, 2});                      // (the same bytes as 16 bits)
    run(8);
    CHECK(left(0) == 0x4040 && left(1) == 0x4040 && left(2) == 0);
    // the triangle on the volume: at a quarter of its turn 129 of 255 steps down
    play(27, {LOOP | BITS8, FULL, 0, 0x400, 0, 0xF00, 0, 31 << 10 | 2 << 3 | 7});
    run(100);
    CHECK(std::abs(left(62) - 4071) <= 1);
    off(27), run(300);
    // every speed of the oscillator, on the upper half of the voices: the square lets go after half a turn, 22050 / Hz samples
    // (within 8 of them: a step is a whole number)
    const double hz[32] = {0.17, 0.19, 0.23, 0.27, 0.34, 0.39, 0.45, 0.55, 0.68, 0.78, 0.92, 1.10, 1.39, 1.60, 1.87, 2.27, 2.87, 3.31, 3.92, 4.79, 6.15, 7.18, 8.60,
                           10.8, 14.4, 17.2, 21.5, 28.7, 43.1, 57.4, 86.1, 172.3};
    for (uint32_t s = 0; s < 32; s++)
    {
        play(32 + s, {LOOP | BITS8, FULL, 0, 0x400, 0, 0xF00, 0, s << 10 | 1 << 3 | 7});
        const uint64_t half_turn = uint64_t(22050 / hz[s]);
        run(half_turn + 20);
        CHECK(left(half_turn - 8) == 1045 && left(half_turn + 8) == 16384);
        CHECK((monitor(32 + s) & 0x6000) == 2 << 13 && monitor(32 + s, 0x2814) == (m.aica.made - from) % 0x400);
        off(32 + s), run(300);
    }
}

// Music from the disc: the right sample at the right time, through a pause, a second round and the end; the two inputs' volume and pan
static void CheckDiscMusic()
{
    struct Music : DcDisc
    {
        int reads = 0;
        bool Read(uint32_t, uint32_t, uint8_t*) override { return false; }
        bool ReadWhole(uint32_t sector, uint32_t, uint8_t* out) override
        {
            reads++;
            if (sector == 108) return false;                // (a sector the file doesn't have)
            for (uint32_t i = 0; i < 588; i++)              // sample n of the disc: n on the left, -n on the right
            {
                const int16_t n = int16_t((sector - 100) * 588 + i + 1);
                const uint16_t both[2] = {uint16_t(n), uint16_t(-n)};
                for (int b = 0; b < 4; b++) out[i * 4 + b] = uint8_t(both[b / 2] >> (b % 2 * 8));
            }
            return true;
        }
    } disc;
    disc.tracks = {{1, 1, 1, 0, 110, 0}, {2, 1, 0, 110, 10, 0}};
    auto p = std::make_unique<DcMachine>();
    DcMachine& m = *p;
    const DcBiosHost h = m.BiosHost();
    m.disc = &disc;
    Put(m, 0x8C010000, {0xAFFE, 0x0009});
    Start(m, 0x8C010000);
    m.Write(0xA0702800, 15, 4), m.Write(0xA0702040, 0xF1F, 4), m.Write(0xA0702044, 0xF0F, 4);
    const auto sample = [&](uint64_t n, int side) { return int(m.aica.sound[n % DcAica::SOUND_KEPT * 2 + uint32_t(side)]); };
    const auto run = [&](uint64_t samples) { m.Run(m.now() + samples * 2'000'000 / 441 + 1), m.SoundSync(); };
    run(1000);
    CHECK(sample(999, 0) == 0);
    // 100, 101, then round again once
    uint64_t from = m.sound_samples;                        // (the first sample after "play" is the disc's first)
    h.sound_play(h.m, 100, 102, 1);
    run(2 * 1176 + 50);
    bool right = true;
    for (uint32_t n = 0; n < 2 * 1176; n++) right = right && sample(from + n, 0) == int(n % 1176 + 1) && sample(from + n, 1) == -int(n % 1176 + 1);
    CHECK(right && sample(from + 2 * 1176, 0) == 0 && disc.reads == 4 && h.sound_state(h.m, nullptr) == DC_SOUND_ENDED);
    // a pause holds it, and it goes on with the next sample
    from = m.sound_samples;
    h.sound_play(h.m, 100, 110, 0);
    run(300);
    const uint64_t stop = m.sound_samples;
    h.sound_pause(h.m);
    run(200);
    const uint64_t on = m.sound_samples;
    h.sound_resume(h.m);
    run(300);
    const int last = sample(stop - 1, 0);
    CHECK(last == int(stop - from) && sample(stop, 0) == 0 && sample(on - 1, 0) == 0 && std::abs(sample(on, 0) - last - 1) <= 1 && sample(on + 9, 0) == sample(on, 0) + 9);
    // volume: three steps less are 9 dB; pan: both sides from the left input; one loudspeaker; the chip's own volume
    h.sound_stop(h.m), run(10);
    CHECK(sample(m.sound_samples - 1, 0) == 0);
    h.sound_play(h.m, 107, 108, DC_REPEAT_FOR_EVER);
    m.Write(0xA0702040, 0xC1F, 4), m.Write(0xA0702044, 0, 4), run(100);
    const int whole = 7 * 588 + 95, there = sample(m.sound_samples - 6, 0);
    CHECK(std::abs(there - whole * 0.3548) < 6 && sample(m.sound_samples - 6, 1) == 0);
    m.Write(0xA0702040, 0xF00, 4), run(5);
    CHECK(sample(m.sound_samples - 1, 0) > 4000 && sample(m.sound_samples - 1, 0) == sample(m.sound_samples - 1, 1));
    m.Write(0xA0702040, 0xF1F, 4), m.Write(0xA0702800, 0x800F, 4), run(5);
    CHECK(sample(m.sound_samples - 1, 0) > 4000 && sample(m.sound_samples - 1, 0) == sample(m.sound_samples - 1, 1));
    m.Write(0xA0702800, 0, 4), run(5);
    CHECK(sample(m.sound_samples - 1, 0) == 0);
    // what can't be read, and data, are silence and no noise; the time goes on
    m.Write(0xA0702800, 15, 4);
    h.sound_play(h.m, 108, 109, 0), run(100);
    CHECK(sample(m.sound_samples - 1, 0) == 0 && h.sound_state(h.m, nullptr) == DC_SOUND_PLAYING);
    const int reads = disc.reads;
    h.sound_play(h.m, 110, 111, 0), run(100);
    CHECK(sample(m.sound_samples - 1, 0) == 0 && disc.reads == reads);
    m.disc = nullptr;                                       // (nobody takes a disc out while it plays; nothing may break)
    run(100);
}

int main(int argc, char** argv)
{
    std::string file, stop = "done\n", picture_path, report_path, card_path, disc_path, image_path, memory_path, keys, said;
    std::vector<std::pair<int, int>> pixels;
    double seconds = 10;
    unsigned buttons = 0;
    bool calls = false, watch = false, list_tracks = false;
    for (int i = 1; i < argc; i++)
    {
        const std::string a = argv[i];
        auto next = [&]() -> const char* { return i + 1 < argc ? argv[++i] : ""; };
        if (a == "--check")
        {
            CheckMemory(), CheckLimits(), CheckTransfers(), CheckScanLines(), CheckTimers(), CheckWatchdog(), CheckInterrupts(), CheckTwo(), CheckBeam(), CheckDrawing(), CheckFlags(), CheckVmu(), CheckDisc();
            CheckCrashes(), CheckDrawStart(), CheckShown(), CheckMoreInterrupts(), CheckOwnInterrupts(), CheckReset(), CheckMoreTransfers(), CheckVmuGuards(), CheckMaple(), CheckChips(), CheckKeyboard(), CheckLists(), CheckMoreDrawing(), CheckCornerForms(), CheckDotForms(), CheckShownForms(), CheckDepths(), CheckShadows(), CheckManyLayers(), CheckTileTable(), CheckParts(), CheckDots(), CheckWorkers(), CheckSorted(), CheckSmallerCopies(), CheckOverwrittenCode(), CheckBios(), CheckDmaSeen(), CheckCalls(), CheckHalfLibrary(), CheckSaves(), CheckSoundStart(), CheckSound(), CheckSoundModes(), CheckSoundTiming(), CheckSoundL1(), CheckSoundSecondSource(), CheckVoices(), CheckDiscMusic();
            std::printf("%s\n", bad ? "FAILED" : "all right");
            return bad != 0;
        }
        else if (a == "--seconds") seconds = std::atof(next());
        else if (a == "--stop") stop = next();
        else if (a == "--calls") calls = true;
        else if (a == "--font")                     // writes our own font as programs see it, and ends
        {
            std::FILE* f = std::fopen(next(), "wb");
            if (!f || std::fwrite(DcFont().data(), 1, DC_FONT_SIZE, f) != DC_FONT_SIZE || std::fclose(f)) return 1;
            return 0;
        }
        else if (a == "--picture") picture_path = next();
        else if (a == "--report") report_path = next();
        else if (a == "--card") card_path = next();
        else if (a == "--disc") disc_path = next();
        else if (a == "--image") image_path = next(), calls = true;     // a disc starts only through the system calls
        else if (a == "--keys") keys = next();
        else if (a == "--watch") watch = true;
        else if (a == "--memory") memory_path = next();
        else if (a == "--tracks") list_tracks = true;
        else if (a == "--buttons") buttons = unsigned(std::strtoul(next(), nullptr, 16));
        else if (a == "--pixel")
        {
            int x = 0, y = 0;
            if (std::sscanf(next(), "%d,%d", &x, &y) == 2) pixels.push_back({x, y});
        }
        else file = a;
    }
    std::vector<uint8_t> program;
#ifndef DC_IMAGE
    if (!image_path.empty()) return std::fprintf(stderr, "--image needs a build with -DDC_IMAGE\n"), 2;
    (void)list_tracks;
#endif
    if (!image_path.empty() && !file.empty()) std::fprintf(stderr, "%s is not used: with --image the program is the one on the disc\n", file.c_str());
    if (image_path.empty())                         // a plain program; with a disc image the program is the one on it
    {
        program.resize(0xFF0000);
        std::FILE* f = std::fopen(file.c_str(), "rb");
        if (!f) return std::fprintf(stderr, "can't open %s\n", file.c_str()), 2;
        program.resize(std::fread(program.data(), 1, program.size(), f));
        std::fclose(f);
    }

    auto p = std::make_unique<DcMachine>();
    DcMachine& m = *p;
    std::vector<uint32_t> picture;
    int width = 0, height = 0;
    m.serial = [&](uint8_t c) { said += char(c); };
    m.log = [](const std::string& s) { std::fprintf(stderr, "%s\n", s.c_str()); };
    m.frame = [&](const uint32_t* dots, int w, int h) { picture.assign(dots, dots + size_t(w) * h), width = w, height = h; };
    m.pad[0].connected = true, m.pad[0].buttons = uint16_t(buttons), m.pad[0].left = 0x12, m.pad[0].right = 0x34, m.pad[0].x = 0x56, m.pad[0].y = 0x78;
    m.vmu[0].connected = true;
    DcVmu_Format(m.vmu[0]);
    m.keyboard[1].connected = !keys.empty();
    DcSaveFile card(card_path, m.vmu[0].data.size(), DcVmu_Whole, m.log);
    if (!card_path.empty()) card.Load(m.vmu[0].data), m.vmu[0].changed = false;
    if (!program.empty()) m.LoadRam(0x8C010000, program.data(), program.size());    // (with --image there is none here)
    Start(m, 0x8C010000);
    PlainDisc disc;
    if (!disc_path.empty())
    {
        std::ifstream in(disc_path, std::ios::binary);
        disc.data.assign(std::istreambuf_iterator<char>(in), {});
        if (disc.data.size() < 2048) return std::fprintf(stderr, "can't read %s\n", disc_path.c_str()), 2;
        disc.tracks = {{1, 1, 0, 0, 300, 0}, {2, 1, 1, 300, 600, 0}, {3, 2, 0, 45000, uint32_t(disc.data.size() / 2048), 1}};
        m.disc = &disc;
    }
#ifdef DC_IMAGE
    DcImage image;
    if (!image_path.empty())
    {
        std::string error;
        if (!image.Open(PathFromUtf8(image_path), &error)) return std::fprintf(stderr, "%s\n", error.c_str()), 2;
        m.disc = &image;
        if (list_tracks)                            // what the system calls report, and the second of two whole sectors of each track
        {
            const DcBiosHost h = m.BiosHost();
            DcTrack list[99];
            const int n = h.disc_tracks(h.m, list, 99);
            for (int k = 0; k < n; k++)
            {
                const DcTrack& t = list[k];
                std::printf("track %d session %d audio %d start %u sectors %u area %d", t.number, t.session, t.audio, unsigned(t.start),
                            unsigned(t.sectors), t.area);
                static uint8_t two[2 * 2352];
                if (h.disc_has_whole(h.m) && t.sectors >= 2 && h.disc_read_whole(h.m, t.start, 2, two))
                {
                    std::printf(" second");
                    for (int i = 0; i < 16; i++) std::printf(" %02x", two[2352 + i]);
                }
                std::printf("\n");
            }
            return 0;
        }
    }
#endif
    DcCalls system(m);
    if (calls)
    {
        const DcBiosProgram whole{program.data(), uint32_t(program.size())};
        if (const int r = system.Start(image_path.empty() ? &whole : nullptr); r != DC_START_OK)
            return std::fprintf(stderr, "the start failed: %d (DC_START_..., dc_bios.h)\n", r), 2;
        m.leave_game = [](int reason) { std::fprintf(stderr, "the program has left the console, reason %d\n", reason); };
    }
#ifdef DC_CODE
    m.AddCode(code, sizeof code / sizeof *code);
#endif
#ifdef DC_PROGRAM
    m.AddParts(dc_program, dc_program_parts);
#endif
    const uint64_t end = uint64_t(seconds * double(DC_CLOCK));
    bool done = false;
    uint64_t last_watch = 0;
    size_t typed = 0;
    int waited = 0;
    std::map<uint32_t, uint64_t> where, returns;    // --watch: the processor's place (and PR, where its call returns to), looked at every 100003 cycles (a prime, so a loop
                                                    // that keeps step with the picture is not always caught at the same spot)
    while (m.now() < end && !done && !m.stopped)
    {
        if (watch)
            for (const uint64_t until = m.now() + DC_CLOCK / 60; m.now() < until && !m.stopped;)
                m.Run(std::min<uint64_t>(until, m.now() + 100003)), where[m.cpu.pc & ~15u]++, returns[m.cpu.pr]++;
        else
            m.Run(m.now() + DC_CLOCK / 60);
        // one key is down for five pictures and up for five
        if (const uint64_t turn = m.now() / (DC_CLOCK / 60); turn >= 60 && turn % 5 == 0 && typed / 2 < keys.size())
        {
            const char c = keys[typed / 2];
            uint8_t key = 0;
            if (typed % 2 == 0 && c != '~') key = c >= 'a' && c <= 'z' ? uint8_t(c - 'a' + 4) : c >= '1' && c <= '9' ? uint8_t(c - '1' + 0x1E) : c == '0' ? 0x27 : c == '/' ? 0x28 : 0x2C;
            m.keyboard[1].keys[0] = key;
            if (c != '~' || ++waited == 12) typed += c == '~' ? 2 : 1, waited = 0;
        }
        if (!card_path.empty()) card.Tick(m.vmu[0].data, m.vmu[0].changed, m.now());
        done = !stop.empty() && said.find(stop) != std::string::npos;
        // --watch: where the program is, once a second of console time, and what interrupts it
        if (watch && m.now() / DC_CLOCK != last_watch)
        {
            last_watch = m.now() / DC_CLOCK;
            std::fprintf(stderr, "watch %llu s: pc %08X pr %08X sr %08X intevt %03X, pending %08X %08X %08X, to levels 6/4/2 %08X %08X %08X, %u shown, %u drawn, disc at %u, %llu interrupts, %llu instructions\n",
                         (unsigned long long)last_watch, m.cpu.pc, m.cpu.pr, m.cpu.sr, m.intevt, m.irq_state[0], m.irq_state[1], m.irq_state[2],
                         m.irq_mask[0][0], m.irq_mask[1][0], m.irq_mask[2][0],
                         m.frames, m.drawings, m.disc_head, (unsigned long long)m.interrupts, (unsigned long long)m.instructions);
        }
    }
    m.Run(m.now() + DC_CLOCK / 20);                 // so that the last picture is shown
    if (!card_path.empty()) card.Flush(m.vmu[0].data, m.vmu[0].changed, m.now());
    std::fputs(said.c_str(), stdout);
    uint64_t hash = 0xCBF29CE484222325ull;
    for (uint32_t v : picture) hash = (hash ^ v) * 0x100000001B3ull;
    std::printf("== picture %dx%d %016llx, %u shown, stopped %d, unknown %zu\n", width, height, (unsigned long long)hash, m.frames, int(done), m.unknown.size());
    // the very same run, interpreted or recompiled, says the same here: when and where each interrupt came, and what it left behind
    hash = 0xCBF29CE484222325ull;
    for (uint32_t i = 0; i < 0x1000000; i++) hash = (hash ^ m.ram[i]) * 0x100000001B3ull;
    for (const uint32_t v : m.cpu.r) hash = (hash ^ v) * 0x100000001B3ull;
    std::printf("== run %llu cycles, %llu interrupts, trail %016llx, memory %016llx, pc %08X\n", (unsigned long long)m.now(), (unsigned long long)m.interrupts, (unsigned long long)m.trail, (unsigned long long)hash, m.cpu.pc);
    for (auto [x, y] : pixels) std::printf("== pixel %d,%d %06X\n", x, y, x < width && y < height ? picture[size_t(y) * width + x] & 0xFFFFFF : 0xBADBAD);
    std::fprintf(stderr, "%.3f s of console time, %llu interrupts, %llu instructions interpreted, %llu entries into recompiled code\n",
                 double(m.now()) / double(DC_CLOCK), (unsigned long long)m.interrupts, (unsigned long long)m.instructions, (unsigned long long)m.native_entries);
    if (!report_path.empty())
        if (std::FILE* r = std::fopen(report_path.c_str(), "wb")) std::fputs(m.NativeReport().c_str(), r), std::fclose(r);
    if (!picture_path.empty() && !picture.empty()) Bmp(picture_path.c_str(), picture, width, height);
    if (watch)                                      // the twelve places the processor was seen most
    {
        for (const auto* seen : {&where, &returns})
        {
            std::vector<std::pair<uint64_t, uint32_t>> most;
            for (const auto& [pc, n] : *seen) most.push_back({n, pc});
            std::sort(most.rbegin(), most.rend());
            for (size_t i = 0; i < most.size() && i < 12; i++)
                std::fprintf(stderr, "seen %s %08X %llu times\n", seen == &where ? "at" : "pr", most[i].second, (unsigned long long)most[i].first);
        }
    }
    if (!memory_path.empty())
    {
        auto save = [](const std::string& path, const void* data, size_t size) {
            std::FILE* r = std::fopen(path.c_str(), "wb");
            const bool fine = r && std::fwrite(data, 1, size, r) == size;
            if ((r && std::fclose(r)) || !fine) std::fprintf(stderr, "can't write %s\n", path.c_str());
        };
        save(memory_path, &m.ram[0], 0x1000000);
        save(memory_path + ".sound", m.sound_ram.data(), 0x200000);
        std::fprintf(stderr, "sound processor's reset word (00702C00): %08X\n", m.Read(0xA0702C00, 4));
    }
#ifdef DC_CODE
    CheckReplaced(program);
    std::printf("== interpreted %llu%s\n", (unsigned long long)m.instructions, bad ? " BAD" : "");
#endif
    return bad != 0;
}
