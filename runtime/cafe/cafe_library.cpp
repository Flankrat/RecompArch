// SPDX-License-Identifier: GPL-3.0-or-later
#include "cafe_library.h"

#include <cmath>
#include <fstream>
#include <iterator>

#include "../platform/library_check.h"
#include "../platform/utf8_path.h"
#ifdef _WIN32
#include <windows.h>
#else
#include <dlfcn.h>
#endif

#include "../cpu/ppc_espresso.h"
#if defined(__x86_64__) || defined(_M_X64)
#include "../cpu/cpu_fma3.h"
#endif

namespace cafe
{
namespace
{
// (as the program does it for GameCube and Wii games: runtime/cpu/game_dll.cpp)
PPCHostApi OurFunctions()
{
    PPCHostApi api{};
    api.version = PPC_HOST_API_VERSION;
    api.size = sizeof api;
#define CAFE_HOST_FILL(r, n, p, a) api.n = &::n;
    PPC_HOST_FUNCS(CAFE_HOST_FILL)
#undef CAFE_HOST_FILL
    api.nearbyint_ = [](double v) { return std::nearbyint(v); };
    api.trunc_ = [](double v) { return std::trunc(v); };
    api.ceil_ = [](double v) { return std::ceil(v); };
    api.floor_ = [](double v) { return std::floor(v); };
    api.fma_ = [](double x, double y, double z) { return Recomp_FusedMultiplyAdd(x, y, z); };
    api.override_ = [](const char*) -> PPCFunc { return nullptr; };
    api.hw_ = nullptr;               // (a Wii U game reaches no hardware registers)
    return api;
}

#if defined(__x86_64__) || defined(_M_X64)
bool WantsFma3(const std::filesystem::path& library)
{
    std::ifstream in(library, std::ios::binary);
    const std::string bytes((std::istreambuf_iterator<char>(in)), {});
    return bytes.find("cpu:fma3") != std::string::npos;      // (its stamp: tools/code_stamp.py)
}
#endif
}

bool LoadCode(const std::filesystem::path& library, GameCode& code, std::string& error, GameImage* image)
{
    // (Linux' loader takes a library cut short without a word: library_check.h)
    if (const std::string problem = LibraryFile_Problem(library); !problem.empty())
    {
        error = std::format("The game's code ({}) is damaged: {}. Build the game again.", PathToUtf8(library), problem);
        return false;
    }
#if defined(__x86_64__) || defined(_M_X64)
    if (WantsFma3(library) && !GameDll_CpuHasFma3())
    {
        error = "The game's code was built for a processor with FMA3 instructions, which this PC lacks. Build the game again.";
        return false;
    }
#endif
#ifdef _WIN32
    const HMODULE loaded = LoadLibraryW(std::filesystem::absolute(library).c_str());
    const auto find = [&](const char* name) { return loaded ? (void*)GetProcAddress(loaded, name) : nullptr; };
#else
    void* const loaded = dlopen(std::filesystem::absolute(library).c_str(), RTLD_NOW | RTLD_LOCAL);
    const auto find = [&](const char* name) { return loaded ? dlsym(loaded, name) : nullptr; };
#endif
    const auto start = (const PPCGameModule* (*)(const PPCHostApi*))find("RecompGame_Init");
    const auto ask = (const CafeGameTables* (*)())find("CafeGame_Tables");
    if (!start || !ask)
    {
        error = std::format("The game's code ({}) can't be loaded. Build the game again.", PathToUtf8(library));
        return false;
    }
    static const PPCHostApi api = OurFunctions();
    const PPCGameModule* module = start(&api);
    const CafeGameTables* tables = ask();
    if (!module || module->version != PPC_GAME_MODULE_VERSION || module->size != sizeof(PPCGameModule) || module->error ||
        tables->version != CAFE_GAME_TABLES_VERSION || tables->size != sizeof(CafeGameTables))
    {
        error = "The game's code was built for another version of RecompArch. Build the game again.";
        return false;
    }
    if (const auto lies = (const uint8_t* (*)(uint64_t*))find("CafeGame_Image"); image && lies) image->bytes = lies(&image->size);
    code = { tables->functions, tables->functionCount, tables->importNames, tables->imports, tables->importCount, tables->missing };
    return true;
}
}
