// SPDX-License-Identifier: GPL-3.0-or-later
// nds_game_library.cpp: see nds_game_library.h. Loads a game's library and hands it the console's functions.
#include "nds_game_library.h"

#include "nds_code.h"
#include "platform/library_check.h"

#ifdef _WIN32
#include <windows.h>
#else
#include <dlfcn.h>
#endif

namespace
{
using namespace melonDS;
// The program's side of nds_code.h's table: each entry calls the console's own function
const nds_host::Calls kCalls = {
#define X(name, cls, member, params, args) [](cls* cpu NDS_HOST_MORE params) { cpu->cls::member args; },
    NDS_HOST_CALLS(X)
#undef X
    [](NDS* nds, u32 a) { nds->MonitorARM9Jump(a); },
};
}   // namespace

uint64_t NdsGameLibrary_Layout() { return nds_code::Layout(); }

std::unique_ptr<NdsGameLibrary> NdsGameLibrary::Load(const std::string& path, std::string& error)
{
    std::unique_ptr<NdsGameLibrary> lib(new NdsGameLibrary);
    void* entry = nullptr;
    // (Linux' loader takes a library cut short without a word: library_check.h)
    if (const std::string problem = LibraryFile_Problem(std::u8string(path.begin(), path.end())); !problem.empty())
        return error = "The game's code is damaged (" + problem + "); build it again: " + path, nullptr;
#ifdef _WIN32
    const int n = MultiByteToWideChar(CP_UTF8, 0, path.c_str(), -1, nullptr, 0);
    std::wstring wide(n > 0 ? n : 1, L'\0');
    if (n > 0) MultiByteToWideChar(CP_UTF8, 0, path.c_str(), -1, wide.data(), n);
    HMODULE h = LoadLibraryW(wide.c_str());
    if (!h) return error = "The game's code can't be loaded: " + path + " (error " + std::to_string(GetLastError()) + ")", nullptr;
    lib->m_handle = h;
    entry = reinterpret_cast<void*>(GetProcAddress(h, NDS_LIBRARY_EXPORT));
#else
    void* h = dlopen(path.c_str(), RTLD_NOW | RTLD_LOCAL);
    if (!h) return error = "The game's code can't be loaded: " + path + " (" + dlerror() + ")", nullptr;
    lib->m_handle = h;
    entry = dlsym(h, NDS_LIBRARY_EXPORT);
#endif
    if (!entry) return error = "The game's code has no " NDS_LIBRARY_EXPORT ": " + path, nullptr;
    lib->m_module = reinterpret_cast<NdsGameEntry>(entry)(kNdsGameLibraryAbi, nds_code::Layout(), &kCalls);
    if (!lib->m_module) return error = "The game's code was built by another version of RecompArch; build it again: " + path, nullptr;
    return lib;
}

NdsGameLibrary::~NdsGameLibrary()
{
    if (!m_handle) return;
#ifdef _WIN32
    FreeLibrary(static_cast<HMODULE>(m_handle));
#else
    dlclose(m_handle);
#endif
}
