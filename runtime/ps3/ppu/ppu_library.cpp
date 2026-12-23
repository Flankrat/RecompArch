// SPDX-License-Identifier: GPL-3.0-or-later
// The part of a program's code library that is the same for every program (ppu_library.h). Compiled only into
// those libraries, by tools/ps3/build_game.py, with the headers of the folder kit in place of the C++ library's.
#include "ppu_library.h"

#include "../../cpu/game_dll_stack_probe.h"

extern const ps3::PpuFunctionEntry g_translated[]; // ppu_table.cpp, from tools/ps3/ppu_translate.py
extern const size_t g_translated_count;
extern const uint32_t g_program_size, g_program_crc; // ppu_program.cpp, from tools/ps3/build_game.py

namespace
{
const ps3::PpuHost* s_host;
}

// The mathematical functions the compiler may ask for by name, and those of kit/cmath
#define NOT_ITSELF __attribute__((no_builtin))
extern "C"
{
NOT_ITSELF double fma(double a, double b, double c) { return s_host->fma(a, b, c); }
NOT_ITSELF float fmaf(float a, float b, float c) { return s_host->fmaf(a, b, c); }
NOT_ITSELF double fmod(double a, double b) { return s_host->fmod(a, b); }
NOT_ITSELF double floor(double v) { return s_host->floor(v); }
NOT_ITSELF double ceil(double v) { return s_host->ceil(v); }
NOT_ITSELF double trunc(double v) { return s_host->trunc(v); }
NOT_ITSELF double exp2(double v) { return s_host->exp2(v); }
NOT_ITSELF double log2(double v) { return s_host->log2(v); }
// (and what it makes of assignments and loops)
NOT_ITSELF void* memcpy(void* to, const void* from, size_t n)
{
    for (size_t k = 0; k < n; k++) static_cast<volatile unsigned char*>(to)[k] = static_cast<const unsigned char*>(from)[k];
    return to;
}
NOT_ITSELF void* memset(void* to, int v, size_t n)
{
    for (size_t k = 0; k < n; k++) static_cast<volatile unsigned char*>(to)[k] = static_cast<unsigned char>(v);
    return to;
}
#ifdef _WIN32
int _fltused = 0; // (the compiler refers to it in code with numbers that aren't whole)
#endif
}

namespace ps3
{
void (*g_ppu_system_call)(Ppu&) = [](Ppu& c) { (*s_host->system_call)(c); };
void (*g_ppu_fault)(Ppu&, uint32_t, PpuFault) = [](Ppu& c, uint32_t address, PpuFault fault) { (*s_host->fault)(c, address, fault); };
void (*g_ppu_out_of_time)(Ppu&) = [](Ppu& c) { (*s_host->out_of_time)(c); };
void GoNext(Ppu& c) { PPU_TAIL s_host->go_next(c); }
} // namespace ps3

#ifdef _WIN32
#define PPU_EXPORT extern "C" __declspec(dllexport)
#else
#define PPU_EXPORT extern "C" __attribute__((visibility("default")))
#endif
PPU_EXPORT const ps3::PpuLibrary* recomp_ps3_code(const ps3::PpuHost* host)
{
    static ps3::PpuLibrary library;
    library = { ps3::kPpuLibraryVersion, sizeof(ps3::Ppu), g_program_size, g_program_crc, g_translated, g_translated_count };
    if (host->version == ps3::kPpuLibraryVersion)
    {
        s_host = host;
        ps3::g_timebase = [] { return (*s_host->timebase)(); };
    }
    return &library;
}
