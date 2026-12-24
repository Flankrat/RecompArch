// SPDX-License-Identifier: GPL-3.0-or-later
// Loading a program's compiled code from its library (../ppu/ppu_library.h).
#include "lv2.h"

#include "../../platform/library_check.h"
#include "../../platform/utf8_path.h"
#include "../ppu/ppu_library.h"

#include <cmath>
#include <fstream>
#include <iterator>

#ifdef _WIN32
#include <windows.h>
#else
#include <dlfcn.h>
#endif

namespace ps3::lv2
{
namespace
{
const PpuHost kHost = {
    kPpuLibraryVersion, sizeof(Ppu), GoNext, &g_ppu_system_call, &g_ppu_fault, &g_ppu_out_of_time, &g_timebase,
    [](double a, double b, double c) { return std::fma(a, b, c); },
    [](float a, float b, float c) { return std::fmaf(a, b, c); },
    [](double a, double b) { return std::fmod(a, b); },
    [](double v) { return std::floor(v); },
    [](double v) { return std::ceil(v); },
    [](double v) { return std::trunc(v); },
    [](double v) { return std::exp2(v); },
    [](double v) { return std::log2(v); },
};
uint32_t Crc32(const std::vector<uint8_t>& bytes) // as zip files have it
{
    uint32_t table[256];
    for (uint32_t k = 0; k < 256; k++)
    {
        uint32_t v = k;
        for (int bit = 0; bit < 8; bit++) v = v >> 1 ^ (v & 1 ? 0xEDB88320 : 0);
        table[k] = v;
    }
    uint32_t crc = ~0u;
    for (const uint8_t b : bytes) crc = crc >> 8 ^ table[(crc ^ b) & 255];
    return ~crc;
}
} // namespace

bool LoadCode(const std::filesystem::path& library, const std::vector<uint8_t>& program, std::string& why)
{
    const std::filesystem::path file = std::filesystem::absolute(library);
    // (Linux' loader takes a library cut short without a word: library_check.h)
    if (const std::string problem = LibraryFile_Problem(file); !problem.empty())
    {
        why = "The game's code (" + PathShown(file) + ") is damaged: " + problem + ". Build the game again.";
        return false;
    }
#ifdef _WIN32
    const HMODULE loaded = LoadLibraryW(file.c_str());
    const auto get = loaded ? reinterpret_cast<PpuLibraryGet>(reinterpret_cast<void*>(GetProcAddress(loaded, PPU_LIBRARY_GET))) : nullptr;
#else
    void* const loaded = dlopen(file.c_str(), RTLD_NOW | RTLD_LOCAL);
    const auto get = loaded ? reinterpret_cast<PpuLibraryGet>(dlsym(loaded, PPU_LIBRARY_GET)) : nullptr;
#endif
    if (!get)
    {
        why = "The game's code (" + PathShown(file) + ") can't be loaded. Build the game again.";
        return false;
    }
    const PpuLibrary* const l = get(&kHost);
    if (l->version != kPpuLibraryVersion || l->state_size != sizeof(Ppu))
    {
        why = "The game's code was built for another version of RecompArch. Build the game again.";
        return false;
    }
    if (l->program_size != program.size() || l->program_crc != Crc32(program))
    {
        why = "The game's code was built from another program file. Build the game again.";
        return false;
    }
    AddPpuFunctions(l->functions, size_t(l->count));
    return true;
}
} // namespace ps3::lv2
