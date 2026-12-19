// SPDX-License-Identifier: GPL-3.0-or-later
// The hub child's services for console families (family/family.h): the RaHost table, filled
// with RecompArch's own log, folders, settings, sound output, controller mappings and overlay
// notices, and the list of families this program has.
//
// Today the list holds one family, GameCube / Wii (family/gc_wii_family.h), compiled in. The
// Xbox families join it from batches 6 and 7 (as DLLs next to the exe, owner decision D2).
#pragma once

#include "family/family.h"

#include <cstddef>

// The host table (one per process; it never changes)
const RaHost* FamilyHost_Get();
// The families this program has, in the order they are asked "is this game yours?"
const RaFamily* const* FamilyHost_List(size_t& count);
// The hub saved settings (hub_link's reload-config): the texts setting() handed out before
// are dropped (family.h: valid until the next apply_settings); call before Family_ApplySettings
void FamilyHost_SettingsChanged();
