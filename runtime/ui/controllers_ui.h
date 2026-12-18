// SPDX-License-Identifier: GPL-2.0-or-later
// Options > Controllers (the hub), as Dolphin's Controller Settings: the four GameCube
// controller ports and the four Wii Remotes with their mappings, and a mapping window per
// port where each button, stick direction, trigger and motion is bound by pressing it
// (input/mapping.h, input/devices.h).
#pragma once

// Draws the Controllers window while *open (closing it sets *open false), and any mapping
// window opened from it or from ControllersUI_OpenHotkeys
void ControllersUI_Draw(bool* open);
// Options > Hotkey Settings: the hotkeys' mapping window (input/hotkeys.h)
void ControllersUI_OpenHotkeys();
// Options > Free Look Settings: the Free Look camera's mapping window (gx/freelook.h)
void ControllersUI_OpenFreeLook();
