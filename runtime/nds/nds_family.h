// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// The Nintendo DS as a console family (family/family.h) on nds_console.h. The hub has it (family/family_host.cpp)
// and installs its games (install/rom_games.cpp), hidden as unfinished for now; tools/nds_test tests it.
#include "family/family.h"

const RaFamily* Nds_Family(uint32_t hostAbi);   // nullptr: this host is too different
