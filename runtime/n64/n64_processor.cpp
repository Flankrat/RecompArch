// SPDX-License-Identifier: GPL-3.0-or-later
// (one of the two files that know ares; the other is n64_console.cpp)
#include "n64_processor.h"
#include "n64_play.h"

#include <n64/n64.hpp>

#include <algorithm>

namespace N = ares::Nintendo64;

namespace n64core
{
namespace
{
Processor* g_at_work;   // (one console per process, as in ares)

// ares counts half cycles of the processor. An instruction takes one cycle, and what the caches, the memory and the slower
// calculations make it wait: here always the same, two cycles. Measured with ares's processor, which has all of that: 2.02 to 2.06
// in the processor tests' three programs, 1.4 to 2.0 in libdragon's examples (the lower ones mostly wait in short loops).
constexpr int64_t kHalfCycles = 4;
// No more than this between two looks at the console's other chips, as in ares (Accuracy::CPU::JitInterleaving)
constexpr int64_t kLongest = 4096;
// A device is brought up to date before it is asked something, but not for every few instructions of a waiting loop
constexpr int64_t kStale = 128;
// A picture that never begins (its first line set past the last one): RunFrame comes back after a twentieth of a second all the same.
// The slowest picture that can be set, 512 lines of 4096 quarter dots, takes 43 ms.
constexpr int64_t kNoPicture = 187'500'000 / 20;
}

Processor::~Processor()
{
    if (g_at_work == this) g_at_work = nullptr;
    n64_play_free(m_cpu);
}

// The loader has left the signal processor's memory and runs in the console's own memory, between two instructions
bool Processor::Ready()
{
    const uint64_t pc = N::cpu.ipu.pc;
    return pc >= 0xFFFFFFFF80000000ull && pc < 0xFFFFFFFF80800000ull && !N::cpu.pipeline.state && !N::cpu.pipeline.nstate;
}

void Processor::TakeOver()
{
    auto& from = N::cpu;
    N64Registers at = {};
    at.pc = from.ipu.pc;
    at.hi = from.ipu.hi.u64;
    at.lo = from.ipu.lo.u64;
    for (int i = 0; i < 32; i++)
    {
        at.r[i] = from.ipu.r[i].u64;
        at.f[i] = from.fpu.r[i].u64;
        at.cop0[i] = i == 7 || (i >= 21 && i <= 25) || i == 31 ? 0 : (uint64_t)from.getControlRegister(i);
    }
    at.fcr31 = from.getControlRegisterFPU(31);
    at.ll = from.scc.llbit;
    const auto registers = from.scc.tlb;
    for (int i = 0; i < 32; i++)
    {
        from.scc.tlb = from.tlb.entry[i];
        at.tlb[i][0] = from.getControlRegister(5);
        at.tlb[i][1] = from.getControlRegister(10);
        at.tlb[i][2] = from.getControlRegister(2);
        at.tlb[i][3] = from.getControlRegister(3);
    }
    from.scc.tlb = registers;
    // what its data cache holds and memory doesn't yet
    for (auto& line : from.dcache.lines)
    {
        if (line.valid() && line.dirty) line.writeBack();
        line.setValid(false);
        line.dirty = 0;
    }
    const N64Console console = { Read, Write, TimerRead, Cop0Written };
    m_cpu = n64_play_new(&console, m_game, &at);
    m_counted = 0;
    m_lines = ~0u;
    Lines();
}

void Processor::Catch_up(bool devices)
{
    const int64_t now = n64_play_done(m_cpu);
    if (now > m_counted) N::cpu.step((now - m_counted) * kHalfCycles);
    m_counted = std::max(now, m_counted);
    if (!devices) return;
    N::cpu.synchronize();
    if (m_loadTo && !N::pi.io.dmaBusy)
    {
        n64_play_loaded(m_cpu, m_loadFrom, m_loadTo);
        m_loadTo = 0;
    }
    Lines();
}

void Processor::Lines()
{
    const uint32_t lines = (uint32_t)N::cpu.scc.cause.interruptPending << 8 & 0xFC00;
    if (lines == m_lines) return;
    m_lines = lines;
    n64_play_interrupts(m_cpu, lines);
}

bool Processor::RunFrame()
{
    g_at_work = this;
    N::vi.refreshed = false;
    int64_t wait = kNoPicture;
    while (!m_cpu && !N::vi.refreshed && wait > 0)
    {
        if (Ready()) { TakeOver(); break; }
        const int64_t before = N::cpu.clock;
        const bool look = N::cpu.instruction();
        wait -= N::cpu.clock - before;
        if (look) N::cpu.synchronize();
    }
    while (m_cpu && !N::vi.refreshed && wait > 0)
    {
        if (N::cpu.scc.sysadFrozen)      // (the program read where nothing is: the real processor waits for ever, the picture goes on)
        {
            N::cpu.step(kLongest);
            N::cpu.synchronize();
            wait -= kLongest;
            continue;
        }
        // as far as the next thing that happens by itself: a transfer's end, or the timer
        const int64_t event = N::queue.timeToNextEvent();
        const int64_t timer = (int64_t)((uint64_t)(N::cpu.scc.compare - N::cpu.effectiveCount()) & N::CPU::CountMask) * 2;
        int64_t left = std::min(kLongest, std::max<int64_t>(event, 0));
        if (timer) left = std::min(left, timer);
        const uint64_t before = n64_play_interpreted(m_cpu);
        const int64_t from = m_counted;
        n64_play(m_cpu, std::max<int64_t>((left + kHalfCycles - 1) / kHalfCycles, 1));
        if (n64_play_interpreted(m_cpu) - before > 64) Note();
        Catch_up(true);
        wait -= (m_counted - from) * kHalfCycles;
    }
    const bool came = N::vi.refreshed;
    N::vi.refreshed = false;
    return came;
}

// Code was interpreted: where it lies in the cartridge, if it was copied from there as it is
void Processor::Note()
{
    uint32_t pc = 0;
    if (!m_game || m_missed.size() >= 256 || n64_play_has_code(m_cpu, &pc) || pc >> 30 != 2) return;
    const uint32_t at = pc & 0x1FFFFFFF;
    for (auto load = m_loads.rbegin(); load != m_loads.rend(); ++load)
    {
        if (at < load->address || at >= load->address + load->size) continue;
        const Load found = { load->file, 0x80000000u | load->address, load->size };
        for (const Load& known : m_missed)
            if (known.file == found.file && known.address == found.address) return;
        m_missed.push_back(found);
        return;
    }
}

uint64_t Processor::Instructions() const { return m_cpu ? (uint64_t)n64_play_done(m_cpu) : 0; }
uint64_t Processor::Interpreted() const { return m_cpu ? n64_play_interpreted(m_cpu) : 0; }

int Processor::Read(uint32_t address, int size, uint64_t* value)
{
    constexpr auto kWho = N::RBusDevice::VR4300_DCACHE;
    if (address < 0x03F00000)
    {
        auto& ram = N::rdram.ram;
        *value = size == 4 ? ram.read<N::Word>(address, kWho) : size == 1 ? ram.read<N::Byte>(address, kWho)
               : size == 2 ? ram.read<N::Half>(address, kWho) : ram.read<N::Dual>(address, kWho);
        return 1;
    }
    Processor& p = *g_at_work;
    const uint32_t lines = p.m_lines;    // (before the devices are brought up to date: that alone can ask for an interrupt)
    p.Catch_up(N::cpu.clock + (n64_play_done(p.m_cpu) - p.m_counted) * kHalfCycles >= kStale);
    constexpr auto kDirect = N::RBusDevice::VR4300_UNCACHED;
    *value = size == 4 ? N::bus.read<N::Word>(address, N::cpu, kDirect) : size == 1 ? N::bus.read<N::Byte>(address, N::cpu, kDirect)
           : size == 2 ? N::bus.read<N::Half>(address, N::cpu, kDirect) : N::bus.read<N::Dual>(address, N::cpu, kDirect);
    if (size < 8) *value &= ((uint64_t)1 << 8 * size) - 1;   // (the bus carries whole words: what else is on it isn't the program's)
    p.Lines();
    if (p.m_lines != lines || N::cpu.scc.sysadFrozen || N::vi.refreshed) n64_play_stop(p.m_cpu);
    return 1;
}

int Processor::Write(uint32_t address, int size, uint64_t value)
{
    constexpr auto kWho = N::RBusDevice::VR4300_DCACHE;
    // (repeating is for a write past the processor's cache. This processor has none and can't tell them apart: programs switch it on
    // right before that one write, with interrupts off)
    if (address < 0x03F00000 && !g_at_work->m_repeat)
    {
        auto& ram = N::rdram.ram;
        if (size == 4) ram.write<N::Word>(address, value, kWho);
        else if (size == 1) ram.write<N::Byte>(address, value, kWho);
        else if (size == 2) ram.write<N::Half>(address, value, kWho);
        else ram.write<N::Dual>(address, value, kWho);
        return 1;
    }
    Processor& p = *g_at_work;
    if (address >= 0x03F00000) p.Catch_up(true);
    if (address == 0x0460000C && !N::pi.io.dmaBusy && !N::pi.io.ioBusy)   // a transfer from the cartridge into memory
    {
        const uint32_t to = N::pi.io.dramAddress, from = N::pi.io.pbusAddress, bytes = ((uint32_t)value & 0xFFFFFF) + 1;
        p.m_loadFrom = to;
        p.m_loadTo = to + bytes;
        if (from >= 0x10000000 && from < 0x1FC00000)
        {
            // (one that goes on where the last one ended, in the file and in memory, is the same piece)
            if (!p.m_loads.empty() && p.m_loads.back().file + p.m_loads.back().size == from - 0x10000000
                && p.m_loads.back().address + p.m_loads.back().size == to) p.m_loads.back().size += bytes;
            else p.m_loads.push_back({ from - 0x10000000, to, bytes });
            if (p.m_loads.size() > 4096) p.m_loads.erase(p.m_loads.begin(), p.m_loads.begin() + 2048);
        }
    }
    constexpr auto kDirect = N::RBusDevice::VR4300_UNCACHED;
    if (size == 4) N::bus.write<N::Word>(address, value, N::cpu, kDirect);
    else if (size == 1) N::bus.write<N::Byte>(address, value, N::cpu, kDirect);
    else if (size == 2) N::bus.write<N::Half>(address, value, N::cpu, kDirect);
    else N::bus.write<N::Dual>(address, value, N::cpu, kDirect);
    if (p.m_repeat || (address & 0x1FF0000F) == 0x04300000) p.m_repeat = N::bus.read<N::Word>(0x04300000, N::cpu, kDirect) >> 7 & 1;
    p.Lines();
    n64_play_stop(p.m_cpu);              // what it started may be over sooner than the processor was asked to run
    return 1;
}

uint64_t Processor::TimerRead(unsigned cop0)
{
    g_at_work->Catch_up(false);
    return (uint64_t)N::cpu.getControlRegister(cop0);
}

void Processor::Cop0Written(unsigned cop0, uint64_t value)
{
    if (cop0 != 9 && cop0 != 11 && cop0 != 6) return;      // Count, Compare; Wired, for Random
    Processor& p = *g_at_work;
    p.Catch_up(false);
    N::cpu.setControlRegister(cop0, value);
    p.Lines();
    if (cop0 != 6) n64_play_stop(p.m_cpu);
}
}
