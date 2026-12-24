// SPDX-License-Identifier: GPL-3.0-or-later
// Tools > Skylanders Portal and Tools > Infinity Base (the hub), as Dolphin's
// SkylanderPortalWindow and InfinityBaseWindow: turning the emulated USB device on (it is plugged
// into the Wii as the game starts), and putting figures on it while a game plays
// (ios/usb/figures.h: the game puts them on its emulated portal / base).
#pragma once

#include "../ios/usb/real_portal.h"

#include <string>

// The real portal or base (ios/usb/real_portal.h): when one is plugged in or in use, a line that says so and the
// button to use it or stop using it. True: it changed the settings, which the caller saves.
bool FiguresUI_RealRow(RealPortal::Toy toy);
// Draws the windows that are open (each one's flag: closing it sets it false)
void FiguresUI_Draw(bool* skylandersOpen, bool* infinityOpen);
// A "@@hub figure ..." line from the game: what is on a slot now, or why it failed
void FiguresUI_Reported(const std::string& rest);
// The game ended: nothing is on the portal or base any more
void FiguresUI_GameEnded();
