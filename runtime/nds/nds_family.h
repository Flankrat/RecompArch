// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// The Nintendo DS as a console family (family/family.h) on nds_console.h. In preparation: the hub
// doesn't list it yet, only its test uses it (tools/nds_test).
#include "family/family.h"

const RaFamily* Nds_Family(uint32_t hostAbi);   // nullptr: this host is too different
