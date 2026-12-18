// SPDX-License-Identifier: GPL-2.0-or-later
// Recording from the computer's (or phone's) microphone, for the emulated GameCube Microphone
// (hw/exi.cpp; Dolphin's AudioCommon/Microphone with cubeb). The default recording device, mono,
// 16-bit, at the rate the game asks for (the system converts). Windows and Linux: SDL3's audio
// recording; Android: an AAudio input stream (the app needs the RECORD_AUDIO permission, which
// GameActivity asks for when a microphone is plugged into a slot).
#pragma once

#include <cstddef>
#include <cstdint>

struct MicIn;

// Starts recording; cb gets the samples as they come, on another thread. nullptr: no microphone
// (none there, or not allowed), said in the log.
MicIn* MicIn_Open(uint32_t rate, void (*cb)(void* user, const int16_t* samples, size_t count), void* user);
// Stops (cb is not called again once this returns)
void MicIn_Close(MicIn* mic);
