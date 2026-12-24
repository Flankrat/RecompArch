// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// The Wii U's sound. Games mix it with the console's AX library (snd_core and sndcore2): Cemu's version of it,
// in runtime/cafe/cemu/Cafe/OS/libs/snd_core. It makes one frame every 3 ms of the GUEST's time (an event of the
// scheduler asks for it, cafe_sound_libs.cpp), so the sound keeps the game's own pace and two runs sound the same.
// Each finished frame (144 samples at 48 kHz per channel) comes out here, and goes on to the host (family.h's
// audio_push) through the sink the family set.
#include <cstdint>
#include <functional>
#include <string>

namespace cafe
{
enum SoundDevice { kTelevision = 0, kGamePad = 1 };
// device, interleaved 16-bit samples in the PC's byte order, frames, channels (1, 2 or 6); always 48000 a second
using SoundSink = std::function<void(int device, const int16_t* samples, uint32_t frames, uint32_t channels)>;
void SetSoundSink(SoundSink sink);         // before the game starts; empty: the sound is made and dropped
void SoundOut(int device, const int16_t* samples, uint32_t frames, uint32_t channels);    // from the AX library's thread
uint64_t SoundFrames(int device);          // frames handed out since the sink was set (tools/cafe_test/sound_main.cpp)

// cafe_sound_libs.cpp (with the graphics' files: they share Cemu's names, so tests of the system leave both out)
void InitializeSoundLibraries();           // snd_core, sndcore2, snd_user and snduser2 name their functions
void InitializeSoundEffects();             // (part of it: AXFX, cafe_sound_effects.cpp)
void StartSound();                         // AXInit: the 3 ms frames begin; under no lock, on a guest thread
void ReleaseSoundLibraries();
}
