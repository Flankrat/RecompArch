// SPDX-License-Identifier: GPL-2.0-or-later
// Wii Remote mappings, as Dolphin's "Emulated Wii Remote" configuration (mapping.h): buttons,
// D-pad, pointer, tilt, swing and shake of the remote, and the Nunchuk's stick, C, Z and
// shake. A remote without its own mapping keeps the built-in controls (motion.cpp with the
// [Input] / [Keyboard] bindings and the game's motion profile).
#pragma once

#include <cstdint>

struct ControllerKind;

// The Wii Remote's controls and settings (for the mapping window)
const ControllerKind& Wiimote_Kind();

// What a mapped remote does this moment (motion.cpp turns it into the WPAD sample)
struct WiiMapped
{
    uint16_t buttons = 0;           // WPAD button bits (remote and Nunchuk C/Z)
    float nunX = 0, nunY = 0;       // Nunchuk stick, -1..1
    float pointX = 0, pointY = 0;   // pointer movement, -1..1 (speed: point_speed)
    float tiltX = 0, tiltY = 0;     // tilt right / forward, -1..1 of the most tilt (tilt_max)
    float swingX = 0, swingY = 0, swingZ = 0;   // swing direction now: right, forward, up (-1..1)
    bool shake = false, nunShake = false;
    int pointSpeed = 100, tiltMax = 85;          // settings (percent, degrees)
    // real motion (the IMU groups, from a DSU controller: dsu_client.h), as Dolphin's
    // IMU Accelerometer / IMU Gyroscope: the remote's acceleration in g (WPAD axes: left,
    // forward, up;
    // imu: something reads there, so it replaces tilt, swing and shake) and its rotation in
    // degrees per second (pitch up, yaw right; gyro: something reads there, which aims the
    // pointer when imuPoint is on)
    bool imu = false, gyro = false;
    float accelX = 0, accelY = 0, accelZ = 0;
    float gyroPitch = 0, gyroYaw = 0;
    bool imuPoint = true, recenter = false;
    int imuRange = 40;                           // degrees of turn across the screen
};

// A remote that has its own mapping: reads it into out and returns true; false: the
// built-in controls apply. Not while input is scripted.
bool WiiMapping_Read(int chan, WiiMapped& out);
