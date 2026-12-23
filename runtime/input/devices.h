// SPDX-License-Identifier: GPL-3.0-or-later
// The input devices that controller mappings read, as Dolphin's ControllerInterface: each PC
// controller in a player slot ("Pad 1" .. "Pad 4", platform/input.h), and the keyboard with
// the mouse buttons ("Keyboard"), and each controller a DSU server sends ("DSU 1".., with its
// motion: input/dsu_client.h). Every device has named inputs, each read as 0..1: a button,
// one half of a stick axis ("Left X+", "Left X-"), a trigger; a DSU controller's motion
// inputs ("Accel Up", "Gyro Yaw Right", ...) read in g and degrees per second instead. A
// mapping (input/gc_mapping.h) says which of them drive each button and stick of an emulated
// controller.
#pragma once

#include <string>
#include <vector>

// The devices connected now (the keyboard always)
std::vector<std::string> Devices_List();
// A device's inputs, in the order the mapping window lists them
std::vector<std::string> Devices_Inputs(const std::string& device);
// An input's value now, 0..1 (0 for a device or input that isn't there)
float Devices_Read(const std::string& device, const std::string& input);
// Whether a device can be read now: it is connected, and the keyboard is this program's
bool Devices_Reachable(const std::string& device);
// The device's name to show ("Pad 1: DualSense Wireless Controller")
std::string Devices_Describe(const std::string& device);

// Reads every device once (call before a batch of Devices_Read: each read then uses this
// snapshot rather than asking the controller again)
void Devices_Update();

// The keyboard counts only while one of our windows is in front: the game's
// (Window_Focused), or the launcher's while it shows the mapping window (set by the launcher)
void Devices_SetLauncherFocused(bool focused);
// ... or another program's window that this one reads controllers for (an Xbox game's program,
// runtime/external.cpp: this process has no window of its own then)
void Devices_SetOtherProgramFocused(bool focused);

// Detecting inputs for a binding (the mapping window's "press a button"), as Dolphin's
// ControllerInterface::InputDetector: Start with the devices to listen to (the controller's
// device, or all of them), then Poll every frame. Every input has to be let go first (so the
// click or button that started it doesn't count). Inputs pressed past Dolphin's threshold
// (0.55) are collected until they are all let go again (or 1 s after the first), so several
// held together come back together, for a combination binding ("A & B").
struct DetectedInput { std::string device, input; };
void Devices_DetectStart(const std::vector<std::string>& devices);
bool Devices_DetectPoll(std::vector<DetectedInput>& found);
