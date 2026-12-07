// SPDX-License-Identifier: GPL-2.0-only
// The game the hub plays, as Dolphin's main window keeps running beside its render window:
// Play starts this program again for the game (--hub-child), in its own window, and the hub
// stays open to pause, stop or reset it, take a screenshot, toggle fullscreen, and change its
// settings and controllers while it plays (hub_link.h is the game's side). One game at a time.
#pragma once

#include <filesystem>
#include <string>

// Starts the game in this install folder (false with error when it can't). parentWindow: render
// inside that window (Display > Render to the main window; Windows), else in its own. embed: the
// shared block's name (ui/embed_view.h): the game then draws through shared textures the hub
// shows in its layout, and parentWindow only takes its fullscreen and keep-on-top requests;
// "" with a parentWindow: its window goes inside the hub's as a child window (the old way)
bool HubGame_Start(const std::filesystem::path& data, void* parentWindow, std::string& error, const std::string& embed = {});
bool HubGame_Running();
// Once per hub frame: reads what the game said, notices when it has ended
void HubGame_Poll();
void HubGame_Send(const std::string& command);
void HubGame_Stop();
// Stop and start the same game again (Emulation > Reset; a setting that needs a restart)
void HubGame_Reset();
bool HubGame_Paused();
// Which install is playing
const std::filesystem::path& HubGame_Data();
// The game's last "status:" line (frame rate, audio), for the hub's status bar
const std::string& HubGame_StatusLine();
// What the game's last Bluetooth scan did (it connects real Wii Remotes while it plays)
const std::string& HubGame_ScanMessage();
// How the last game ended ("" while one plays or before the first): e.g. "stopped", "ended
// with code 3"
const std::string& HubGame_LastEnd();
// Rendering inside the hub's window: the game's window once it exists (nullptr before, or when
// it has a window of its own); the hub places it (UiWindow_PlaceChild)
bool HubGame_Embedded();
void* HubGame_Window();
// Inside the hub's window through shared textures (not a child window)
bool HubGame_Shared();
// The game asked for fullscreen on (1) or off (0) since the last call (-1: no), when inside
// the hub's window (its F11 / Alt+Enter / the setting: the hub's window goes fullscreen)
int HubGame_TakeFullscreenRequest();
// Inside the hub's window, the game's Display > Keep window on top is on: the hub keeps its
// window above the others while it plays (the game's own window does that itself otherwise)
bool HubGame_OnTop();
// The playing game's GameCube Controller Adapter for Wii U: a bit per port with a controller
// plugged in (port 1 = bit 0), or -1 when it has no adapter open (or no game plays)
int HubGame_AdapterPorts();

// The hub saved settings / a controller mapping: a playing game takes them over
void HubGame_SettingsChanged();
void HubGame_ControllersChanged();
