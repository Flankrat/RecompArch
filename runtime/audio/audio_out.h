// SPDX-License-Identifier: GPL-2.0-only
#pragma once
#include <cstdint>

void AudioOut_Init();
// Big-endian interleaved stereo s16 samples as DMA'd by the AI.
void AudioOut_PushDSP(const uint8_t* data, uint32_t bytes, uint32_t sampleRate);
// Stereo s16 (left, right; host order) streamed from the disc (DTK) at `sampleRate`, mixed
// with the DSP's output.
void AudioOut_PushStream(const int16_t* lr, uint32_t frames, uint32_t sampleRate);
// Mono s16 PCM decoded from a Wii Remote speaker stream (one voice per remote).
void AudioOut_PushSpeaker(int chan, const int16_t* pcm, uint32_t samples);
// Stereo s16 (left, right; host order) from the integrated GBA in a port (hw/gba_core.cpp) at
// `sampleRate`, mixed with the game's. Called from that GBA's own thread.
void AudioOut_PushGBA(int port, const int16_t* lr, uint32_t frames, uint32_t sampleRate);
// Stereo s16 from the emulated Skylanders portal's speaker (ios/usb/emulated/skylander.cpp)
void AudioOut_PushPortal(const int16_t* lr, uint32_t frames, uint32_t sampleRate);
