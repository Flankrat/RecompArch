// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
// Picks the release that is running from the game ID of the installed disc, together with
// its recompiled code, its guest addresses and the identity the system emulation reports.
#include "cpu/ppc_context.h"
#include "install/releases.h"
#include <string>
#include <vector>

// Chooses the release for gameId and loads that release's code from the game's library.
// Returns false and fills error when the ID is unknown or the library has no code for it.
bool Region_Select(const std::string& gameId, std::string& error);
// the release Region_Select picked
const GameRelease& Region_Current();
// the recompiled code running now (the main code, or another program's after Region_UseCode)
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
// the release's save folder in the NAND, e.g. "/title/00010000/52454e45/data" for RENE8P
std::string Region_TitleDataDir();
