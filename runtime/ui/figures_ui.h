// SPDX-License-Identifier: GPL-3.0-or-later
// Tools > Skylanders Portal and Tools > Infinity Base (the hub), as Dolphin's
// SkylanderPortalWindow and InfinityBaseWindow: turning the emulated USB device on (it is plugged
// into the Wii as the game starts), and putting figures on it while a game plays
// (ios/usb/figures.h: the game puts them on its emulated portal / base).
#pragma once

#include <string>

// Draws the windows that are open (each one's flag: closing it sets it false)
void FiguresUI_Draw(bool* skylandersOpen, bool* infinityOpen);
// A "@@hub figure ..." line from the game: what is on a slot now, or why it failed
void FiguresUI_Reported(const std::string& rest);
// The game ended: nothing is on the portal or base any more
void FiguresUI_GameEnded();
