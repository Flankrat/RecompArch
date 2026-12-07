// SPDX-License-Identifier: GPL-2.0-only
// Audio output through SDL3 audio streams (PipeWire, PulseAudio or ALSA). Same batching
// and latency limits as the XAudio2 version: 10 ms batches, a 30 ms cushion after
// running dry, batches dropped beyond 80 ms of queued audio.
#include "../../audio/audio_out.h"
#include "../../log.h"

#include <SDL3/SDL.h>

#include <algorithm>
#include <cstdlib>
#include <vector>

static SDL_AudioDeviceID s_device = 0;
static SDL_AudioStream* s_stream = nullptr;
static uint32_t s_rate = 0;
static std::vector<int16_t> s_staging;
static constexpr uint32_t BATCH_FRAMES_PER_SEC_DIV = 100;   // 10 ms batches
float g_audioVolume = 1.0f;
int g_audioPeak = 0;                           // max |sample| since last status line
int g_audioUnderruns = 0, g_audioDrops = 0;   // since last status line
uint64_t g_audioFrames = 0;                    // stereo frames produced (total)
int g_audioRepeats = 0;                        // AI blocks identical to the previous one
FILE* g_audioDump = nullptr;   // --dump-audio: raw interleaved s16 stereo (host order)
bool g_audioMute = false;      // --mute (test runs)

static SDL_AudioStream* MakeStream(int channels, int rate)
{
    SDL_AudioSpec spec{ SDL_AUDIO_S16, channels, rate };
    SDL_AudioStream* st = SDL_CreateAudioStream(&spec, nullptr);
    if (!st || !SDL_BindAudioStream(s_device, st))
    {
        LOG_ERROR("SDL audio: cannot create a stream ({})", SDL_GetError());
        if (st) SDL_DestroyAudioStream(st);
        return nullptr;
    }
    if (g_audioMute) SDL_SetAudioStreamGain(st, 0.0f);
    return st;
}

void AudioOut_Init()
{
    if (!SDL_InitSubSystem(SDL_INIT_AUDIO))
    {
        LOG_ERROR("SDL audio init failed ({}); audio disabled", SDL_GetError());
        return;
    }
    s_device = SDL_OpenAudioDevice(SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK, nullptr);
    if (!s_device)
    {
        LOG_ERROR("SDL audio: no output device ({}); audio disabled", SDL_GetError());
        return;
    }
    LOG_INFO("SDL audio initialised ({}){}", SDL_GetCurrentAudioDriver() ? SDL_GetCurrentAudioDriver() : "?", g_audioMute ? " (muted)" : "");
}

// queued audio of a stream in batches of `batchBytes`
static int Batches(SDL_AudioStream* st, uint32_t batchBytes) { return SDL_GetAudioStreamQueued(st) / (int)batchBytes; }

void AudioOut_PushDSP(const uint8_t* data, uint32_t bytes, uint32_t sampleRate)
{
    if (!s_device) return;
    if (!s_stream || s_rate != sampleRate)
    {
        if (s_stream) SDL_DestroyAudioStream(s_stream);
        s_stream = MakeStream(2, (int)sampleRate);
        s_rate = sampleRate;
    }
    if (!s_stream) return;
    uint32_t frames = bytes / 4;
    g_audioFrames += frames;
    // DMA data is big-endian, right channel first
    for (uint32_t i = 0; i < frames; i++)
    {
        int16_t r = (int16_t)((data[4 * i] << 8) | data[4 * i + 1]);
        int16_t l = (int16_t)((data[4 * i + 2] << 8) | data[4 * i + 3]);
        g_audioPeak = std::max(g_audioPeak, std::max(std::abs((int)l), std::abs((int)r)));
        s_staging.push_back((int16_t)(l * g_audioVolume));
        s_staging.push_back((int16_t)(r * g_audioVolume));
        if (g_audioDump) { int16_t lr[2] = { l, r }; fwrite(lr, 2, 2, g_audioDump); }
    }
    uint32_t batch = sampleRate / BATCH_FRAMES_PER_SEC_DIV;
    if (s_staging.size() / 2 < batch) return;

    int queued = Batches(s_stream, batch * 4);
    if (queued == 0)
    {
        // ran dry: rebuild a 30 ms cushion before resuming so jitter is absorbed
        if (s_staging.size() / 2 < batch * 3) return;
        g_audioUnderruns++;
    }
    if (queued > 8)
    {
        g_audioDrops++;
        // too much latency: drop this batch
        s_staging.clear();
        return;
    }
    SDL_PutAudioStreamData(s_stream, s_staging.data(), (int)(s_staging.size() * sizeof(int16_t)));
    s_staging.clear();
}

// ---------------------------------------------------------------- disc-streamed audio (DTK)
// A stream of its own on the same device (SDL mixes it with the DSP's), batched like the DSP's.
static SDL_AudioStream* s_dtkStream = nullptr;
static uint32_t s_dtkRate = 0;
static std::vector<int16_t> s_dtkStaging;

void AudioOut_PushStream(const int16_t* lr, uint32_t frames, uint32_t sampleRate)
{
    if (!s_device) return;
    if (!s_dtkStream || s_dtkRate != sampleRate)
    {
        if (s_dtkStream) SDL_DestroyAudioStream(s_dtkStream);
        s_dtkStream = MakeStream(2, (int)sampleRate);
        s_dtkRate = sampleRate;
    }
    if (!s_dtkStream) return;
    for (uint32_t i = 0; i < frames * 2; i++)
    {
        g_audioPeak = std::max(g_audioPeak, std::abs((int)lr[i]));
        s_dtkStaging.push_back((int16_t)(lr[i] * g_audioVolume));
    }
    uint32_t batch = sampleRate / BATCH_FRAMES_PER_SEC_DIV;
    if (s_dtkStaging.size() / 2 < batch) return;
    int queued = Batches(s_dtkStream, batch * 4);
    if (queued == 0 && s_dtkStaging.size() / 2 < batch * 3) return;   // the cushion
    if (queued > 8)
    {
        s_dtkStaging.clear();   // too much latency: drop this batch
        return;
    }
    SDL_PutAudioStreamData(s_dtkStream, s_dtkStaging.data(), (int)(s_dtkStaging.size() * sizeof(int16_t)));
    s_dtkStaging.clear();
}

// ---------------------------------------------------------------- Wii Remote speakers
// The SDK configures the speaker for 4-bit ADPCM at 12 MHz / 2000 = 6000 Hz.
static constexpr uint32_t SPEAKER_RATE = 6000;
float g_speakerVolume = 0.6f;   // the remote speaker is quieter than the TV
static SDL_AudioStream* s_spkStream[4];
static std::vector<int16_t> s_spkStaging[4];

void AudioOut_PushSpeaker(int chan, const int16_t* pcm, uint32_t samples)
{
    if (!s_device || chan < 0 || chan > 3) return;
    if (!s_spkStream[chan] && !(s_spkStream[chan] = MakeStream(1, SPEAKER_RATE))) return;
    if (g_audioDump)
    {
        static FILE* f = fopen("speaker_dump.raw", "wb");
        if (f) { fwrite(pcm, 2, samples, f); fflush(f); }
    }
    auto& st = s_spkStaging[chan];
    for (uint32_t i = 0; i < samples; i++) st.push_back((int16_t)(pcm[i] * g_speakerVolume * g_audioVolume));
    uint32_t batch = SPEAKER_RATE / 50;   // 20 ms batches
    if (st.size() < batch) return;
    if (Batches(s_spkStream[chan], batch * 2) > 6)
    {
        st.clear();
        return;
    }
    SDL_PutAudioStreamData(s_spkStream[chan], st.data(), (int)(st.size() * sizeof(int16_t)));
    st.clear();
}

// ---------------------------------------------------------------- integrated GBAs and the Skylanders portal
// A stream of their own each (hw/gba_core.cpp), batched like the disc stream's.
static SDL_AudioStream* s_gbaStream[5];
static uint32_t s_gbaRate[5];
static std::vector<int16_t> s_gbaStaging[5];

// (stream 0-3: the integrated GBAs, 4: the Skylanders portal's speaker)
static void PushExtra(int port, const int16_t* lr, uint32_t frames, uint32_t sampleRate)
{
    if (!s_device || port < 0 || port > 4 || sampleRate == 0) return;
    if (!s_gbaStream[port] || s_gbaRate[port] != sampleRate)
    {
        if (s_gbaStream[port]) SDL_DestroyAudioStream(s_gbaStream[port]);
        s_gbaStream[port] = MakeStream(2, (int)sampleRate);
        s_gbaRate[port] = sampleRate;
    }
    if (!s_gbaStream[port]) return;
    auto& st = s_gbaStaging[port];
    for (uint32_t i = 0; i < frames * 2; i++) st.push_back((int16_t)(lr[i] * g_audioVolume));
    uint32_t batch = sampleRate / BATCH_FRAMES_PER_SEC_DIV;
    if (st.size() / 2 < batch) return;
    if (Batches(s_gbaStream[port], batch * 4) > 8)
    {
        st.clear();   // too much latency: drop this batch
        return;
    }
    SDL_PutAudioStreamData(s_gbaStream[port], st.data(), (int)(st.size() * sizeof(int16_t)));
    st.clear();
}

void AudioOut_PushGBA(int port, const int16_t* lr, uint32_t frames, uint32_t sampleRate)
{
    if (port >= 0 && port <= 3) PushExtra(port, lr, frames, sampleRate);
}

void AudioOut_PushPortal(const int16_t* lr, uint32_t frames, uint32_t sampleRate) { PushExtra(4, lr, frames, sampleRate); }
