// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// The Wii U's sound. Games mix it with the console's AX library (snd_core and sndcore2): Cemu's version of it,
// in runtime/cafe/cemu/Cafe/OS/libs/snd_core. It makes one frame every 3 ms of the GUEST's time (an event of the
// scheduler asks for it, cafe_sound_libs.cpp), so the sound keeps the game's own pace and two runs sound the same.
// Each finished frame (144 samples at 48 kHz per channel) comes out here, and goes on to the host (family.h's
// audio_push) through the sink the family set.
#include <atomic>
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace cafe
{
enum SoundDevice { kTelevision = 0, kGamePad = 1 };
// device, interleaved 16-bit samples in the PC's byte order, frames, channels (1, 2 or 6); always 48000 a second
using SoundSink = std::function<void(int device, const int16_t* samples, uint32_t frames, uint32_t channels)>;
void SetSoundSink(SoundSink sink);         // before the game starts; empty: the sound is made and dropped
void SoundOut(int device, const int16_t* samples, uint32_t frames, uint32_t channels);    // from the AX library's thread
uint64_t SoundFrames(int device);          // frames handed out since the sink was set (tools/cafe_test/sound_main.cpp)

// ---- the television's sound and the GamePad's in one
// The console has two outputs, the host one. Most games send the GamePad a copy of the television's sound at another loudness:
// played as well, it only makes everything louder. A few give it a sound of its own (Star Fox Zero, a loud one). Automatic tells the two apart by how alike they are.
enum class PadSound { Automatic, Off, Mixed };
PadSound PadSoundFrom(const std::string& setting);      // "auto", "off", "mix"; anything else is Automatic
constexpr float kPadLoudness = 0.5f;       // the GamePad's part beside the television's: its small speaker gets far louder sound

// Both blocks of a 3 ms frame come one after the other from the AX library's thread, the television's first. It waits here for
// the GamePad's, and one block goes on: with no second stream there is nothing that could run apart from the first or run dry.
class SoundMixer
{
public:
    void Set(PadSound how) { m_how = how; }             // (from any thread, also while the game plays)
    void Take(int device, const int16_t* samples, uint32_t frames, uint32_t channels, const SoundSink& out);   // one thread's
    bool OwnSound() const { return m_own; }             // what Automatic thinks of the GamePad's sound now
private:
    void Compare(const int16_t* pad, uint32_t frames, uint32_t channels);
    std::atomic<PadSound> m_how{ PadSound::Automatic };
    std::vector<int16_t> m_television;     // the block that waits
    uint32_t m_frames = 0, m_channels = 0;
    float m_loudness = 0;                  // the GamePad's now, on its way to 0 or kPadLoudness
    bool m_own = false;
    uint32_t m_heard = 0;                  // frames of the GamePad's sound compared so far, up to kEnough
    double m_tt = 0, m_pp = 0, m_tp = 0;           // products of both, left and right; the past fades out
    double m_ttMono = 0, m_ppMono = 0, m_tpMono = 0;   // the same of left + right (a GamePad in mono)
};

// cafe_sound_libs.cpp (with the graphics' files: they share Cemu's names, so tests of the system leave both out)
void InitializeSoundLibraries();           // snd_core, sndcore2, snd_user and snduser2 name their functions
void InitializeSoundEffects();             // (part of it: AXFX, cafe_sound_effects.cpp)
void StartSound();                         // AXInit: the 3 ms frames begin; under no lock, on a guest thread
void ReleaseSoundLibraries();
}
