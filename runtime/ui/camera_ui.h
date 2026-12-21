// SPDX-License-Identifier: GPL-3.0-or-later
// The hub's side of webcam body tracking (batch 14): the camera list and the preview on a Kinect
// game's Input page, and the "Camera on" indicator (the status bar, the badge over the game).
// RecompArch's own code.
//
// The camera rules (FRR-STUDY 5.2; motion/camera_gate.h): the camera list is asked for only once
// the player picked Webcam (and only while that page shows); the preview opens the camera only
// while it shows and closes when the page goes; nothing is saved or sent (the preview's pictures
// stay in this window).
#pragma once

#include <string>
#include <vector>

// The cameras by name, listed the first time it's asked for (refresh: list again).
const std::vector<std::string>& CameraUI_Devices(bool refresh = false);
// The preview checkbox and, while on, the picture with the body the model finds in it (green
// points). Opens the camera and the model in this process while shown; closes them when the
// page isn't drawn for a frame (CameraUI_Frame) or the box is cleared. busy: a game has the
// camera (one camera, one user): the preview isn't offered then.
void CameraUI_Preview(const std::string& device, bool mirrored, bool busy);
// Once per hub frame, after drawing: the preview closes if its page wasn't drawn this frame.
void CameraUI_Frame();
// The hub's own preview has a camera open.
bool CameraUI_PreviewOn();
void CameraUI_StopPreview();
// The "Camera on" indicator (status bar): an icon, "Camera on" and what has it, and a button that
// turns it off at once (the game's camera through "camera-off", the preview here). The hotkey
// Ctrl+Shift+C does the same (launcher.cpp).
void CameraUI_StatusBar();
// The game's camera and the preview off at once.
void CameraUI_TurnOff();
// Whether anything has a camera open (the game's or the preview).
bool CameraUI_AnyOn();
