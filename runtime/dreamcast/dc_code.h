// SPDX-License-Identifier: GPL-3.0-or-later
// dc_code.h: loads a game's compiled code, a library built on the player's PC (dc_program.h).
#pragma once
#include <filesystem>
#include <string>

#include "dreamcast/dc_program.h"

// The game's code, or null and `why`. The library stays loaded until the program ends (threads may still be in it).
// Whether it fits the program in memory needs no check here: each piece is compared before it runs (DcMachine::AddCode).
const DcGame* DcCode_Load(const std::filesystem::path& file, std::string& why);
