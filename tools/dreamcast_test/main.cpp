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
// Built with -DDC_CODE="file" the recompiled code in that file is used too.
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <string>

#include "dreamcast/dc_machine.h"
#ifdef DC_CODE
#include DC_CODE
#endif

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
    {   // the processor's channel 1, its own registers as the target
        auto p = std::make_unique<DcMachine>();
        DcMachine& m = *p;
        const uint32_t set[4] = {FROM, 0xFFA00010, 4, 0x5431};      // both addresses count up, 4 bytes each, start by itself
        for (uint32_t i = 0; i < 4; i++) m.Write(FROM + i * 4, set[i], 4);
        m.Write(0xFFA00040, 1, 4);
        for (uint32_t i = 0; i < 4; i++) m.Write(0xFFA00010 + i * 4, set[i], 4);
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
        CHECK(Word(m, 0x8C200000) == 0 && (m.dma[1].control & 2) && !(m.dma[3].control & 2));
        Put(m, 0x8C010000, {0xAFFE, 0x0009});
        Start(m, 0x8C010000);
        m.Run(1000);
        CHECK(Word(m, 0x8C200000) == 0x600DF00D && (m.dma[3].control & 2));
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

// The disc and what our system calls get to see of the machine
static void CheckDisc()
{
    struct Disc : DcDisc
    {
        bool Read(uint32_t sector, uint32_t count, uint8_t* out) override
        {
            if (sector < 45000 || sector + count > 45100) return false;
            for (uint32_t i = 0; i < count * 2048; i++) out[i] = uint8_t(sector + i / 2048);
            return true;
        }
    } disc;
    disc.tracks = {{1, 1, 0, 0, 300}, {2, 1, 1, 450, 300}, {3, 2, 0, 45000, 100}};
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
    CHECK(h.ram(h.m, 0x8C000000, 16) == p->ram && !h.ram(h.m, 0x8CFFFFFF, 2) && !h.ram(h.m, 0, 1) && h.now(h.m) == p->now());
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

int main(int argc, char** argv)
{
    std::string file, stop = "done\n", picture_path, said;
    std::vector<std::pair<int, int>> pixels;
    double seconds = 10;
    unsigned buttons = 0;
    for (int i = 1; i < argc; i++)
    {
        const std::string a = argv[i];
        auto next = [&]() -> const char* { return i + 1 < argc ? argv[++i] : ""; };
        if (a == "--check")
        {
            CheckMemory(), CheckLimits(), CheckTransfers(), CheckScanLines(), CheckTimers(), CheckInterrupts(), CheckTwo(), CheckBeam(), CheckDrawing(), CheckVmu(), CheckDisc();
            std::printf("%s\n", bad ? "FAILED" : "all right");
            return bad != 0;
        }
        else if (a == "--seconds") seconds = std::atof(next());
        else if (a == "--stop") stop = next();
        else if (a == "--picture") picture_path = next();
        else if (a == "--buttons") buttons = unsigned(std::strtoul(next(), nullptr, 16));
        else if (a == "--pixel")
        {
            int x = 0, y = 0;
            if (std::sscanf(next(), "%d,%d", &x, &y) == 2) pixels.push_back({x, y});
        }
        else file = a;
    }
    std::vector<uint8_t> program(0xFF0000);
    std::FILE* f = std::fopen(file.c_str(), "rb");
    if (!f) return std::fprintf(stderr, "can't open %s\n", file.c_str()), 2;
    program.resize(std::fread(program.data(), 1, program.size(), f));
    std::fclose(f);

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
    m.LoadRam(0x8C010000, program.data(), program.size());
    Start(m, 0x8C010000);
#ifdef DC_CODE
    m.AddCode(code, sizeof code / sizeof *code);
#endif
    const uint64_t end = uint64_t(seconds * double(DC_CLOCK));
    bool done = false;
    while (m.now() < end && !done)
    {
        m.Run(m.now() + DC_CLOCK / 60);
        done = !stop.empty() && said.find(stop) != std::string::npos;
    }
    m.Run(m.now() + DC_CLOCK / 20);                 // so that the last picture is shown
    std::fputs(said.c_str(), stdout);
    uint64_t hash = 0xCBF29CE484222325ull;
    for (uint32_t v : picture) hash = (hash ^ v) * 0x100000001B3ull;
    std::printf("== picture %dx%d %016llx, %u shown, stopped %d, unknown %zu\n", width, height, (unsigned long long)hash, m.frames, int(done), m.unknown.size());
    for (auto [x, y] : pixels) std::printf("== pixel %d,%d %06X\n", x, y, x < width && y < height ? picture[size_t(y) * width + x] & 0xFFFFFF : 0xBADBAD);
    std::fprintf(stderr, "%.3f s of console time, %llu interrupts, %llu instructions interpreted, %llu entries into recompiled code\n",
                 double(m.now()) / double(DC_CLOCK), (unsigned long long)m.interrupts, (unsigned long long)m.instructions, (unsigned long long)m.native_entries);
    if (!picture_path.empty() && !picture.empty()) Bmp(picture_path.c_str(), picture, width, height);
#ifdef DC_CODE
    CheckReplaced(program);
    std::printf("== interpreted %llu%s\n", (unsigned long long)m.instructions, bad ? " BAD" : "");
#endif
    return bad != 0;
}
