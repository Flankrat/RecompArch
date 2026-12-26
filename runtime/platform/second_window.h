// SPDX-License-Identifier: GPL-3.0-or-later
// A second window for a console with two screens (the Wii U's GamePad, family/screens_host.h): it shows
// pictures from memory, scaled to fit with their shape kept, and says where it is pressed. It opens on a
// monitor the game's own window is not on, and never takes the keyboard focus, not even when pressed: the
// controllers stay the game's, and "Pause on focus loss" doesn't see it. A right click makes it cover its
// monitor and back. Closing it is up to the player (SecondWindow_Closed).
//
// Windows: a thread of its own, drawn with Direct2D into a swap chain (win32/second_window.cpp). Linux: SDL's main thread
// (linux/second_window.cpp). Android: there is none, SecondWindow_Open says false.
#pragma once
#include <cstdint>
#include <string>

// How many monitors the desktop goes over
int SecondWindow_Monitors();
// Opens it for pictures of this shape; false: it can't be made here. cover: over its whole monitor from the start
bool SecondWindow_Open(const std::string& title, uint32_t width, uint32_t height, bool cover);
// Takes it away (the player's setting changed); it can be opened again
void SecondWindow_Close();
// The player closed it (until the next Open)
bool SecondWindow_Closed();
// The newest picture: blue, green, red, unused, the top row first. Copied; never waits for the display.
void SecondWindow_Show(const uint8_t* bgra, uint32_t width, uint32_t height);
// Where it is pressed, 0..1 across the picture from its upper left; held at the edge when the press began on
// the picture and has slid off. False: it isn't.
bool SecondWindow_Pressed(float& x, float& y);
