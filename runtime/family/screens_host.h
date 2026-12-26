// SPDX-License-Identifier: GPL-3.0-or-later
// The host's side of family.h revision 6: a console with two screens says what they are and hands over
// their pictures; the player's setting ("<family>.display", for the console or for one game) says how they are shown
// (screens_draw.h ScreensMode): each in a window (platform/second_window.h), or together in the game's own picture.
#pragma once
#include "family/family.h"

// RaHost.set_screens, present_screens, touch
int ScreensHost_Set(const RaHost* host, uint32_t count, const RaScreenInfo* const* screens);
int ScreensHost_Present(const RaHost* host, uint32_t count, const RaScreenFrame* const* frames);
int ScreensHost_Touch(const RaHost* host, uint32_t screen, RaTouch* const* out, uint32_t max);
// The hub saved settings: the way they are shown is looked up again (a second window the player closed may come back)
void ScreensHost_SettingsChanged();
// The two change places. For the Android app, where one is shown at a time: its game menu and its "Swap Screens" hotkey
void ScreensHost_Swap();
// Whether the game playing has two screens to swap
bool ScreensHost_CanSwap();
