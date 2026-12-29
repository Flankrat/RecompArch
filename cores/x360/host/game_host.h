// SPDX-License-Identifier: MIT (cores/x360/LICENSE)
// How a game's own code (the recipe's hooks/*.cpp) reaches RecompArch's host services
// (runtime/family/family.h: the motion service for Kinect games, logging, settings...).
//
// A game's hooks are compiled once into the object library that both of its builds link: the
// game's own program (no host) and its console family library, which the
// hub child loads (x360_family.cpp). Only the family library has a host: x360_family.cpp hands
// it over when the hub opens the game (SetGameHost), and GameHost() returns it from then on.
// In the program it stays null, so a hook that finds no host must leave the game as it is
// (call the original function).
#pragma once

#include "family.h"

namespace recomparch::x360 {

// The host of the hub child, or null (the game's own program, or before the hub opened the game).
const RaHost* GameHost();

// The host's motion service (revision 2; Kinect input made from the controls), or null when the
// host has none or there is no host.
const RaHost* GameMotionHost();

// (x360_family.cpp, FamilyOpen) the host the game's hooks use from now on
void SetGameHost(const RaHost* host);

// Writes a line to the host's log under "x360" (nothing without a host).
void GameLog(RaLogLevel level, const char* text);

}  // namespace recomparch::x360
