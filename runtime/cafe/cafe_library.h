// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// A Wii U game's recompiled code as a library of its own (tools/build_cafe_game.py makes it, on the
// player's PC): loads it, gives it our functions (cafe_host.cpp) and gets its functions' addresses.
#include <filesystem>

#include "cafe_loader.h"

namespace cafe
{
constexpr const char* kCodeLibrary =
#ifdef _WIN32
    "cafe_code.dll";
#else
    "cafe_code.so";
#endif
// False with a message for the player if it can't be used. It stays loaded.
bool LoadCode(const std::filesystem::path& library, GameCode& code, std::string& error);
}
