// SPDX-License-Identifier: GPL-2.0-only
#pragma once
// The release being played (USA, Europe or Japan), picked from the installed disc's game
// ID before the game starts: its recompiled code, its game addresses (game_addrs.h) and
// what the system HLE reports (title ID, save folder, console region).
#include "cpu/ppc_context.h"
#include "install/releases.h"

#include <string>
#include <vector>

// Selects the release; false with a message if the ID is not a supported release or this
// build does not contain its code.
bool Region_Select(const std::string& gameId, std::string& error);
const GameRelease& Region_Current();
const PPCRegionCode& Region_Code();
// The release's other programs on the disc, recompiled too (tools/regions.py Executable:
// gameId "<release ID>~<name>", the file files/**/<name>.tgc or .dol), and its main.dol's
// code. Region_UseCode makes one of them (or the main code) the code that runs: its game
// addresses and overridden originals (runtime/cpu/cpu.cpp, when it finds that program in
// main.dol's place).
const std::vector<const PPCRegionCode*>& Region_Executables();
const PPCRegionCode& Region_MainCode();
void Region_UseCode(const PPCRegionCode& code);
// a release has been selected (Region_Code is valid)
bool Region_Selected();
// "/title/00010000/52454e45/data"
std::string Region_TitleDataDir();
