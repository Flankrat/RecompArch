// SPDX-License-Identifier: GPL-3.0-or-later
// The game the hub plays, as Dolphin's main window keeps running beside its render window:
// Play starts this program again for the game (--hub-child), in its own window, and the hub
// stays open to pause, stop or reset it, take a screenshot, toggle fullscreen, and change its
// settings and controllers while it plays (hub_link.h is the game's side). One game at a time.
#pragma once

#include <filesystem>
#include <string>

// Starts the game in this install folder (false with error when it can't). embed: the shared
// block's name (ui/embed_view.h; Display > Render to the main window, Windows): the game draws
// through shared textures the hub shows in its layout, and its fullscreen and keep-on-top
// requests go to the hub. "": the game plays in a window of its own.
bool HubGame_Start(const std::filesystem::path& data, std::string& error, const std::string& embed = {});
bool HubGame_Running();
// Once per hub frame: reads what the game said, notices when it has ended
void HubGame_Poll();
void HubGame_Send(const std::string& command);
// Asks the game to end and returns at once. It saves first, which may take a few seconds
// (HubGame_Ending); HubGame_Poll notices when it is gone, and ends it by force when it says nothing
// any more or never gets done.
void HubGame_Stop();
// Asked to end, or ending by itself, but still there (HubGame_Running is true too)
bool HubGame_Ending();
// ... and Reset or a restart was pressed: the same game starts again once it is gone (Stop takes that back)
bool HubGame_StartsAgain();
// It didn't even end by force: a hub that wants to close needn't wait any longer
bool HubGame_WontEnd();
// Reset: back to the console's power-on. In place when the game's console family can (the
// Xbox 360's: batch 8; it announces it with "@@hub reset-in-place 1"), else as HubGame_Restart.
void HubGame_Reset();
// Stop and start the same game again, once it is gone (a setting that needs a restart; a reset that failed)
void HubGame_Restart();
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
// Why the last game (HubGame_Data) couldn't be played, in its console's own words ("@@hub refused
// <sentence>", main.cpp RefuseGame); "" when it played, or ended any other way
const std::string& HubGame_Refused();
// A game that didn't get through its end, so that a save may be lost: it was ended by force, or gave up by itself ("": none). It stays
// until the player has read it (HubGame_ForcedSeen), whatever plays or ends meanwhile; then comes the next such game, if there is one
const std::filesystem::path& HubGame_Forced();
void HubGame_ForcedSeen();
// Play, asked once per hub frame while it is pressed or waits (after HubGame_Poll). Pressed while the last game still saves and
// ends, it waits until that is gone; a Reset pressed before is dropped when it is for another game. chosen: the game it is for. ready:
// whether that can be started; asked again at the end of the wait, as a build or a file check may have begun meanwhile
enum class HubPlay { Drop, Wait, Start };
HubPlay HubGame_Play(const std::filesystem::path& chosen, bool ready);
void HubGame_DropPlay();   // no Play waits any more (called in each frame without one)
// A Play waits, or did until the game that just ended was gone: the game chosen now is the one to start next
bool HubGame_PlayWaits();
// Whether the hub closes with the game that just ended: it was started for that game (--play), has nothing to show about it
// (a crash report, why it was refused, that it was ended by force), and no Play waits
bool HubGame_ClosesHub(bool startedForGame, bool shows, bool playWaits);
// A game plays inside the hub's window (drawn through shared textures)
bool HubGame_Embedded();
// The game was started inside the hub's window but plays in its own after all (its backend,
// Vulkan or OpenGL, can't draw there: platform/embed.h Embed_Leave), once: the hub lets go of
// the shared textures it made for it
bool HubGame_TakeLeftEmbed();
// The game asked for fullscreen on (1) or off (0) since the last call (-1: no), when inside
// the hub's window (its F11 / Alt+Enter / the setting: the hub's window goes fullscreen)
int HubGame_TakeFullscreenRequest();
// Inside the hub's window, the game's Display > Keep window on top is on: the hub keeps its
// window above the others while it plays (the game's own window does that itself otherwise)
bool HubGame_OnTop();
// The playing game's GameCube Controller Adapter for Wii U: a bit per port with a controller
// plugged in (port 1 = bit 0), or -1 when it has no adapter open (or no game plays)
int HubGame_AdapterPorts();
// The playing game has a webcam open ("@@hub camera 1 <name>": the "Camera on" indicator,
// ui/camera_ui.h), and its name; HubGame_Send("camera-off") closes it at once
bool HubGame_CameraOn();
const std::string& HubGame_CameraName();

// The hub saved settings / a controller mapping: a playing game takes them over
void HubGame_SettingsChanged();
void HubGame_ControllersChanged();
