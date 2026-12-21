// SPDX-License-Identifier: GPL-3.0-or-later
// The camera rules in one place (FRR-STUDY 5.2, owner rulings K1 and Dec 19): RecompArch's own code.
//
//   - Off by default, per game. While off, nothing camera-related runs: no device listing, no
//     permission prompt, no model load, no helper. Every such step calls CameraGate::Note first,
//     so a test can check that playing in Controller mode touched none of them.
//   - The camera is open only while a game needs it (or the settings preview shows). While one
//     is open the hub shows a camera icon and "Camera on" (the game reports "@@hub camera 1
//     <name>", hub_link.cpp) and a small badge over the game; one click there, the hotkey, or the
//     hub's "camera-off" command closes it at once (TurnOff), and the game goes on with the
//     controls.
//   - No picture is ever saved or sent. (Recording would be a debug option the player turns on;
//     there is none yet.) The microphone gets the same rules when it is used (it isn't now).
// A Kinect is a camera too: batch 13's sensors use the same gate.
#pragma once

#include <atomic>
#include <cstdint>
#include <functional>
#include <string>

namespace motion
{
enum class CameraStep : uint32_t
{
    list_devices,   // asked the platform which cameras there are
    open_device,    // opened (or tried to open) a camera
    permission,     // asked the system for the camera permission (Android)
    load_runtime,   // loaded ONNX Runtime
    load_model,     // loaded a pose model
    count
};

class CameraGate
{
public:
    // A camera step is about to run (logged once per step kind).
    static void Note(CameraStep step);
    // How often a step ran since the program started (or ResetCountsForTest).
    static uint32_t Count(CameraStep step);
    static uint32_t TotalCount();
    static void ResetCountsForTest();

    // A camera is open now (name for the hub's indicator) / closed again.
    static void Opened(const std::string& name);
    static void Closed();
    static bool IsOn();
    static std::string OnName();
    // Bumped on each Opened / Closed, so a watcher can tell a change (hub_link.cpp).
    static uint32_t Generation();

    // Close every open camera at once (the badge, the hotkey, the hub's command): whoever holds
    // a camera registers how to close it.
    static void TurnOff();
    using OffHandler = std::function<void()>;
    static void SetOffHandler(OffHandler handler);

    // Where the camera code's log lines go (the program's log: family_host.cpp; default stderr).
    using LogSink = void (*)(const char* line);
    static void SetLogSink(LogSink sink);
};

// One log line of the camera code, printf-style (through CameraGate's sink).
void CameraLogf(const char* format, ...);
}  // namespace motion
