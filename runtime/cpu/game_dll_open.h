// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// Opens a game's code library, also when its file was replaced after this program loaded it.
//
// The hub loads a game's library to look at it, builds the game again and looks again. By then
// tools/build_game_dll.py has put a new file at the same path, but the old library is still
// loaded, and both Windows' and glibc's loaders answer a path they have loaded before with that
// old library, without looking at the file. The hub then judged the old build again and went on
// asking for a rebuild after every good one, until it was started again (Sentry RECOMPARCH-H).
// So a replaced file is loaded by a name of its own: a hard link next to it (a copy where the
// drive has no hard links), named "<library>.old-loaded<n>". The next build removes it with the
// others it moved aside (build_game_dll.py install: "<library>.old-*").
//
// Header only, so that tools/gamedll_test can use it without the runtime.
#include <cstdint>
#include <filesystem>
#include <format>
#include <map>
#include <string>
#include <system_error>

#ifdef _WIN32
#include "../platform/quiet_load.h"
#else
#include <dlfcn.h>
#endif

// The library at path as it is now, or null with why. The old one stays loaded: a pointer into
// it may still be around.
inline void* GameDll_OpenFile(const std::filesystem::path& path, std::string& why)
{
    namespace fs = std::filesystem;
    struct Opened
    {
        void* lib = nullptr;
        fs::file_time_type written;
        std::uintmax_t size = 0;
    };
    static std::map<fs::path, Opened> s_opened;   // what each path held when it was opened last

    auto load = [&why](const fs::path& file) -> void* {
#ifdef _WIN32
        void* lib = (void*)Platform_LoadLibraryQuiet(file.wstring().c_str());   // (no "Bad Image" box: quiet_load.h)
        why = lib ? "" : std::format("error {}", GetLastError());
#else
        void* lib = dlopen(file.c_str(), RTLD_NOW | RTLD_LOCAL);
        why = lib ? "" : dlerror();
#endif
        return lib;
    };

    std::error_code ec;
    Opened now;
    now.written = fs::last_write_time(path, ec);
    now.size = fs::file_size(path, ec);
    auto before = s_opened.find(path);
    if (before == s_opened.end())
        now.lib = load(path);
    else if (before->second.written == now.written && before->second.size == now.size)
    {
        why.clear();
        return before->second.lib;   // (the same file: loading it again could give an older one)
    }
    else
    {
        // a name no file has yet (another hub, or one before this, may have left some)
        fs::path own;
        for (int n = 1;; n++)
        {
            own = path;
            own += std::format(".old-loaded{}", n);
            if (fs::exists(own, ec)) continue;
            fs::create_hard_link(path, own, ec);
            if (ec) fs::copy_file(path, own, ec);
            break;
        }
        if (ec)
        {
            why = std::format("its new build can't be opened next to the old one: {}; start the program again", ec.message());
            return nullptr;
        }
        now.lib = load(own);
    }
    if (now.lib) s_opened[path] = now;
    return now.lib;
}
