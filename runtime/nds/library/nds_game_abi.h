// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// nds_game_abi.h: what a DS game's library and the program agree on (nds_game_library.h), without any C++
// library: the library is built from it on the player's PC.
#include <stdint.h>

struct NdsCodeModule;
namespace nds_host { struct Calls; }

constexpr uint32_t kNdsGameLibraryAbi = 1;
#define NDS_LIBRARY_EXPORT "recomp_nds_game"
// The library's one export: its code, or nullptr when abi or layout (nds_code::Layout) aren't its own
using NdsGameEntry = const NdsCodeModule* (*)(uint32_t abi, uint64_t layout, const nds_host::Calls* calls);
