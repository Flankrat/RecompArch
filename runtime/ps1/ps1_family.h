// SPDX-License-Identifier: GPL-3.0-or-later
// The PlayStation family (family/family.h), compiled into the program like the Game Boy's.
#pragma once

#include "family/family.h"

#include <cstdint>
#include <string>
#include <vector>

const RaFamily* Ps1_Family(uint32_t hostAbi);
// Where the player's own BIOS file comes from (install/player_bios.h PlayerBios_Load; the program sets it, the tests their own):
// the file for a disc with these region letters, and a line about it for the log. Not set: there never is one
using Ps1BiosSource = bool (*)(const std::string& letters, std::vector<uint8_t>& bios, std::string& said);
void Ps1Family_SetBiosSource(Ps1BiosSource source);
