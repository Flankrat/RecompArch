// SPDX-License-Identifier: GPL-2.0-or-later
// The registry of recompiled DSP programs and the choice of the one that runs (dsp_aot.h).
#include "aot/dsp_aot.h"

#include "Core/DSP/DSPCore.h"

#include <atomic>
#include <mutex>
#include <vector>

namespace DSP::Aot
{
// the free ROM's recompiled version (dsp_rom_aot.cpp, made by tools/dsp_recomp.py --rom)
extern const u32 Rom_Crc;
extern const u16 Rom_Base;
extern const u16 Rom_Size;
bool Rom_Exec(Interpreter::Interpreter& I, SDSP& s);

bool g_enabled = false;

namespace
{
std::mutex s_lock;
std::vector<Program> s_programs;        // registered microcode (game libraries)
Program s_iram{};                       // the one matching the instruction RAM now (exec null: none)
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
    s_programs.push_back(p);
}

void IramLoaded(SDSP& s)
{
    std::lock_guard g(s_lock);
    s_iram = Program{};
    for (const Program& p : s_programs)
        if (p.base < DSP_IRAM_SIZE && p.base + p.size <= DSP_IRAM_SIZE && Crc(s.iram + p.base, p.size) == p.crc)
        {
            s_iram = p;   // (a copy: registering more mustn't move it)
            break;
        }
}

uint64_t CompiledSteps() { return s_compiled.load(); }
uint64_t InterpretedSteps() { return s_interpreted.load(); }

bool ExecSlow(Interpreter::Interpreter& I, SDSP& s)
{
    bool ran = false;
    if (s.pc >= Rom_Base && s.pc - Rom_Base < Rom_Size)
    {
        // (the ROM in use is the one it was made from: checked once)
        if (s_romState == 0) s_romState = Crc(s.irom, Rom_Size) == Rom_Crc ? 1 : -1;
        ran = s_romState > 0 && Rom_Exec(I, s);
    }
    else if (s_iram.exec && s.pc >= s_iram.base && s.pc - s_iram.base < s_iram.size)
        ran = s_iram.exec(I, s);
    (ran ? s_compiled : s_interpreted).fetch_add(1, std::memory_order_relaxed);
    return ran;
}
}  // namespace DSP::Aot
