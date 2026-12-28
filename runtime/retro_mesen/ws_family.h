// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "family/family.h"

// The WonderSwan as a console family (ws_family.cpp); nullptr for another interface version
const RaFamily* Ws_Family(uint32_t hostAbi);
