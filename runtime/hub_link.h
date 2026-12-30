// SPDX-License-Identifier: GPL-3.0-or-later
// A game the hub plays, talking to it (the game's side). The hub (ui/hub_game.h) starts this
// program for the game with --hub-child and a pipe on each side, as Dolphin keeps its main
// window while the game plays in its own: the hub sends a command per line on our input, we
// write status lines ("@@hub ...") on our output, among the log's lines.
//
//   hub -> game: pause | resume | toggle-pause | stop | fullscreen | screenshot
//                reload-config | reload-controllers | wiimote-scan <0|1 pair for good>
//                fullscreen-is <0|1> (the hub's window went fullscreen or back, the game in it)
//                camera-off (the "Camera on" badge, button or hotkey: the webcam closes at once)
//   game -> hub: @@hub state running|paused
//                @@hub state ending (every half second while the game's end is under way: it saves)
//                @@hub state ended (once, its last word: the end is through, nothing is written any more)
//                @@hub state gave-up (instead of ended: the console hung in its end, and the process goes without it)
//                @@hub fullscreen <0|1> (inside the hub: F11 / Alt+Enter / the setting asks the hub)
//                @@hub wiimote <player 0-3> <battery %, -1 none> <extension 0 none 1 Nunchuk 2 Classic 3 other>
//                @@hub pads <numbers> | @@hub remotes <numbers> (which port each PC controller and real Wii
//                Remote has here, on each change and every two seconds: the hub's have the same; input/pad_ports.h)
//                @@hub scan <what a Bluetooth scan did>
//                @@hub camera 1 <name> | @@hub camera 0 (a webcam is open for the game / closed:
//                the hub's "Camera on" indicator; motion/camera_gate.h)
//   The hub's end of the pipe closed without a "stop": the hub crashed or was ended from outside.
//   The game saves and ends itself, as at "stop"; and if it hangs, another thread ends it (hub_gone.h).
#pragma once

#include <string>

// Starts listening to the hub (a thread); --hub-child only
void HubLink_Start();
// The process goes now: the game's end is through (stopped), or took too long. Nothing without a hub
void HubLink_Ended(bool stopped);
// The game wants to start anew, and this process can't do that by itself: the hub ends it ("stop") and starts the game again.
// False: there is no hub
bool HubLink_AskRestart();
// The Android app's game menu (the game in the app's own process, no hub): the settings as the
// game starts them (what a reload compares with), and one of the hub's commands above, run here
void HubLink_Init();
void HubLink_Command(const std::string& cmd);
// The render thread, once per presented frame: settings the hub changed that need it (window,
// vsync, texture filtering) are applied here
void HubLink_OnFrame();
