// SPDX-License-Identifier: GPL-3.0-or-later
// Hotkeys, as Dolphin's Hotkey Settings: program actions (fullscreen, stop, pause, a
// screenshot) bound to keys, buttons or combinations ("Pad 1:Back & Pad 1:Start") in
// the same mapping window as the controllers (Options > Hotkey Settings, mapping.h). Read by a
// small thread while a game runs, so they also work while the game is paused.
#pragma once

#include <filesystem>
#include <string>

struct ControllerKind;

// The hotkeys as a mapping kind (one "port"; always in use, the keyboard by default)
const ControllerKind& Hotkeys_Kind();

// Starts reading them for this game (its ID names its screenshots). Not while input is
// scripted (TAS): a key on the desk mustn't change a reproducible run.
void Hotkeys_Start(const std::string& gameId);

// A screenshot of the next frame (the hub's Emulation > Take Screenshot)
void Hotkeys_RequestScreenshot();
// The settings the hotkeys change too, from g_config: emulation speed (or fast forward's),
// VSync at 100% only, volume (or muted), texture dumping. At the start and when the hub's
// settings change (hub_link.cpp).
void Hotkeys_ApplySettings();
// The fast forward speed on or off (the hotkey; the hub's / app's "toggle-fast-forward")
void Hotkeys_ToggleFastForward();
// One frame on and paused again, or paused (the hotkey; "frame-advance")
void Hotkeys_FrameAdvance();

// A FIFO recording (gx/fifo_record.h) from the next frame, or the one being made stopped
// (the hotkey; the hub's Tools > Start/Stop FIFO Recording). Saved as
// <game folder>/fifo/<game ID>_<date>_<time>.rafifo
void Hotkeys_ToggleFifoRecording();

// The renderer, once per presented frame: whether a screenshot was asked for since the last
// one, and where it goes (<game folder>/screenshots/<game ID>_<date>_<time>.png)
bool Hotkeys_TakeScreenshot(std::filesystem::path& out);
// The same for a game whose folder is this one, not the current game's (family/family_host.cpp)
bool Hotkeys_TakeScreenshotIn(const std::filesystem::path& gameFolder, std::filesystem::path& out);
