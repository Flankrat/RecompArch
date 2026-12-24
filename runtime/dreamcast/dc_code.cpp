// SPDX-License-Identifier: GPL-3.0-or-later
// dc_code.cpp: see dc_code.h
#include "dreamcast/dc_code.h"

#include "dreamcast/dc_machine.h"
#include "platform/library_check.h"

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#else
#include <dlfcn.h>
#endif

const DcGame* DcCode_Load(const std::filesystem::path& file, std::string& why)
{
    constexpr const char* NAME = "recomp_dc_game";
    // (Linux' loader takes a library cut short without a word: library_check.h)
    if (const std::string problem = LibraryFile_Problem(file); !problem.empty()) return why = "it is damaged (" + problem + "); build it again", nullptr;
#ifdef _WIN32
    const HMODULE library = LoadLibraryW(file.c_str());
    if (!library) return why = "Windows error " + std::to_string(GetLastError()), nullptr;
    const auto get = reinterpret_cast<DcGameFn>(reinterpret_cast<void*>(GetProcAddress(library, NAME)));
#else
    void* const library = dlopen(file.c_str(), RTLD_NOW | RTLD_LOCAL);
    if (!library)
    {
        const char* text = dlerror();
        return why = text ? text : "it can't be loaded", nullptr;
    }
    const auto get = reinterpret_cast<DcGameFn>(dlsym(library, NAME));
#endif
    if (!get) return why = "it holds no Dreamcast code", nullptr;
    const DcGame* const game = get(DC_GAME_ABI, &DcMachine_HostCalls());
    if (!game || game->abi != DC_GAME_ABI || game->cpu_size != sizeof(ShCpu)) return why = "it was built for another version of RecompArch", nullptr;
    return game;
}
