// SPDX-License-Identifier: GPL-3.0-or-later
// AudioOut_PushFamily (audio_out.h): a console family's final mix into this program's sound
// output, the same on every system. The level is measured here, before the output applies
// the player's volume and mute, and also when no device was opened at all (a muted run of a
// family opens none: family/family_host.cpp), so the status line's "audio out ... peak" shows
// the real sound in every test run. Then the samples go to the output's stereo stream voice
// (the one the GameCube's disc streams use; a family has no disc stream of its own), which
// keeps its queue short: it drops a batch rather than fall behind.
#include "audio/audio_out.h"

#include <algorithm>
#include <cstdlib>

extern int g_audioPeak;          // platform/*/audio_out.cpp: the status line's peak
extern uint64_t g_audioFrames;   // and its frames per second

void AudioOut_PushFamily(const int16_t* lr, uint32_t frames, uint32_t sampleRate)
{
    if (!lr || !frames || !sampleRate) return;
    int peak = g_audioPeak;
    for (uint32_t i = 0; i < frames * 2; i++) peak = std::max(peak, std::abs((int)lr[i]));
    g_audioPeak = std::min(peak, 32767);   // (-32768 counts as 32767: the meter's scale is 0..32767)
    g_audioFrames += frames;
    AudioOut_PushStream(lr, frames, sampleRate);
}
