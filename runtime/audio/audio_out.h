// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <cstdint>

// Opens the host audio output
void AudioOut_Init();
// Samples from the audio interface's DMA, exactly as delivered: big-endian 16-bit stereo,
// left and right interleaved
void AudioOut_PushDSP(const uint8_t* samples, uint32_t byteCount, uint32_t sampleRate);
// The disc's streamed audio: 16-bit stereo frames in host byte order (left, right), mixed
// in with the audio processor's sound
void AudioOut_PushStream(const int16_t* frames, uint32_t frameCount, uint32_t sampleRate);
// One Wii Remote's speaker: 16-bit mono, a separate voice per remote
void AudioOut_PushSpeaker(int channel, const int16_t* samples, uint32_t sampleCount);
// A handheld console plugged into a controller port and emulated inside the program: 16-bit
// stereo in host order, mixed with the game; called on that handheld's own thread
void AudioOut_PushGBA(int port, const int16_t* frames, uint32_t frameCount, uint32_t sampleRate);
// Stereo s16 from the emulated Skylanders portal's speaker (ios/usb/emulated/skylander.cpp)
void AudioOut_PushPortal(const int16_t* lr, uint32_t frames, uint32_t sampleRate);
// A console family's final mix (family/family.h audio_push), 16-bit stereo in host order: its
// level and frame count go to the status line even when no output device is open (a muted
// family run opens none), then it plays like the disc stream (audio/audio_family.cpp)
void AudioOut_PushFamily(const int16_t* lr, uint32_t frames, uint32_t sampleRate);
