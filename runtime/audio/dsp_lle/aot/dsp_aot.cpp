// Copyright 2026 Flankrat
// SPDX-License-Identifier: GPL-3.0-or-later
// The registry of recompiled DSP programs and the choice of the one that runs (dsp_aot.h).
#include "aot/dsp_aot.h"

#include "Core/DSP/DSPCore.h"
#include "Core/DSP/DSPTables.h"

#include <atomic>
#include <cstring>
#include <mutex>
#include <vector>

namespace DSP::Aot
{
// the free ROM's recompiled version (dsp_rom_aot.cpp, made by tools/dsp_recomp.py --rom), built
// against aot/dll_shim as a game library's programs are
extern const FreeProgram2 Rom_Program2;

bool g_enabled = false;

namespace
{
std::mutex s_lock;
// a registered program: built into the program (exec) or from a game's library (free)
struct Entry
{
    Program p;
    FreeExecFn free = nullptr;
    const u16* words = nullptr;   // (a game library's: the words it was made from)
    FreeRunFn freeRun = nullptr;
};
std::vector<Entry> s_programs;
std::atomic<bool> s_runsStopAtMail{true};
Entry s_iram{};                         // the one matching the instruction RAM now (none: both null)
View s_view{};                          // the DSP's state for a game library's code (MakeView)
int s_romState = 0;                     // 0 not checked yet, 1 the ROM matches, -1 it doesn't
std::atomic<uint64_t> s_compiled{0}, s_interpreted{0};

// CRC-32 (zlib's) of DSP words as big-endian bytes, as tools/dsp_recomp.py computes it
uint32_t Crc(const u16* words, size_t n)
{
    uint32_t c = 0xFFFFFFFFu;
    for (size_t i = 0; i < n; i++)
        for (int b = 0; b < 2; b++)
        {
            c ^= (uint8_t)(b == 0 ? words[i] >> 8 : words[i] & 0xFF);
            for (int k = 0; k < 8; k++) c = (c >> 1) ^ (0xEDB88320u & (0u - (c & 1)));
        }
    return ~c;
}
}  // namespace

void SetEnabled(bool on)
{
    g_enabled = on;
}

void Register(const Program& p)
{
    std::lock_guard g(s_lock);
    s_programs.push_back({ p, nullptr });
}

void RegisterFree(const FreeProgram& p)
{
    std::lock_guard g(s_lock);
    s_programs.push_back({ { p.name, p.base, p.size, p.crc, nullptr }, p.exec, p.words });
}

void RegisterFree2(const FreeProgram2& p2, bool stopsAtMail)
{
    std::lock_guard g(s_lock);
    if (!stopsAtMail) s_runsStopAtMail = false;
    const FreeProgram& p = p2.p;
    s_programs.push_back({ { p.name, p.base, p.size, p.crc, nullptr }, p.exec, p.words, p2.run });
}

bool RunsStopAtMail() { return s_runsStopAtMail.load(std::memory_order_relaxed); }

void ClearPrograms()
{
    std::lock_guard g(s_lock);
    s_programs.clear();
    s_runsStopAtMail = true;
    s_iram = Entry{};
}

namespace
{
// the View of the program's DSP state that a game library's code works through (aot/dsp_aot_view.h)
void MakeView(SDSP& s)
{
    s_view.r = &s.r;
    s_view.pc = &s.pc;
    s_view.control_reg = &s.control_reg;
    s_view.reg_stack_ptrs = s.reg_stack_ptrs;
    s_view.reg_stacks = s.reg_stacks;
    s_view.iram = s.iram;
    s_view.dram = s.dram;
    s_view.irom = s.irom;
    s_view.coef = s.coef;
    s_view.sdsp = &s;
    s_view.read_ifx = [](void* d, u16 a) { return static_cast<SDSP*>(d)->ReadIFX(a); };
    s_view.write_ifx = [](void* d, u16 a, u16 v) { static_cast<SDSP*>(d)->WriteIFX(a, v); };
    s_view.insn_size = [](u16 w) { return (u16)GetOpTemplate(w)->size; };
    s_view.exceptions = &s.exceptions;
    s_view.step_counter = s.StepCounterPtr();
    s_view.code_flags = s.GetAnalyzer().CodeFlagsData();
}
}  // namespace

void IramChanged()
{
    std::lock_guard g(s_lock);
    s_iram = Entry{};
}

void IramLoaded(SDSP& s, u16 base, u32 words)
{
    std::lock_guard g(s_lock);
    s_iram = Entry{};
    MakeView(s);
    if (base >= DSP_IRAM_SIZE || words == 0 || words > DSP_IRAM_SIZE - base) return;
    for (const Entry& e : s_programs)
    {
        const Program& p = e.p;
        if (p.base != base || words > p.size) continue;
        // made from exactly this code, or from code that starts with it (a game library's
        // program found in main.dol, which covers then only what was loaded)
        const bool same = e.words ? std::memcmp(e.words, s.iram + base, words * sizeof(u16)) == 0
                                  : (words == p.size && Crc(s.iram + base, words) == p.crc);
        if (same)
        {
            s_iram = e;   // (a copy: registering more mustn't move it)
            s_iram.p.size = (u16)words;
            break;
        }
    }
}

namespace
{
// Whether the pc is in the boot ROM and its recompiled version can run it
bool InRom(SDSP& s)
{
    const FreeProgram& rom = Rom_Program2.p;
    if (s.pc < rom.base || s.pc - rom.base >= rom.size) return false;
    // (the ROM in use is the one it was made from: checked once)
    if (s_romState == 0) s_romState = Crc(s.irom, rom.size) == rom.crc ? 1 : -1;
    if (s_view.sdsp != &s) MakeView(s);
    return s_romState > 0;
}
}  // namespace

bool IramCovered()
{
    std::lock_guard g(s_lock);
    return s_iram.p.exec || s_iram.free;
}

int RunSlow(Interpreter::Interpreter& I, SDSP& s, int budget)
{
    if (budget <= 0 || ExceptionDue(s.exceptions, s.r.sr)) return 0;
    int n = 0;
    // (the microcode in instruction RAM first: where nearly every run is)
    if (s.pc >= s_iram.p.base && s.pc - s_iram.p.base < s_iram.p.size)
    {
        const u16 end = (u16)(s_iram.p.base + s_iram.p.size);   // (the part the game loaded)
        if (s_iram.freeRun) n = s_iram.freeRun(&s_view, budget, end);
        else if (s_iram.p.run) n = s_iram.p.run(I, s, budget, end);
    }
    else if (InRom(s))
        n = Rom_Program2.run(&s_view, budget, (u16)(Rom_Program2.p.base + Rom_Program2.p.size));
    // (only the DSP's thread runs it and counts: a plain add instead of a locked read-modify-write
    // per run; another thread reading it for the report sees a whole value either way)
    s_compiled.store(s_compiled.load(std::memory_order_relaxed) + (uint64_t)n, std::memory_order_relaxed);
    return n;
}

uint64_t CompiledSteps() { return s_compiled.load(); }
uint64_t InterpretedSteps() { return s_interpreted.load(); }

bool ExecSlow(Interpreter::Interpreter& I, SDSP& s)
{
    bool ran = false;
    if (InRom(s))
        ran = Rom_Program2.p.exec(&s_view);
    else if ((s_iram.p.exec || s_iram.free) && s.pc >= s_iram.p.base && s.pc - s_iram.p.base < s_iram.p.size)
        ran = s_iram.free ? s_iram.free(&s_view) : s_iram.p.exec(I, s);
    (ran ? s_compiled : s_interpreted).fetch_add(1, std::memory_order_relaxed);
    return ran;
}
}  // namespace DSP::Aot
