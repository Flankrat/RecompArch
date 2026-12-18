// SPDX-License-Identifier: GPL-2.0-or-later
// Sound output on Linux through SDL3. Every sound source gets its own SDL audio stream: the
// DSP, streamed disc audio, each Wii Remote's speaker, linked GBAs on GameCube ports and the
// Skylanders portal. All of these streams are bound to one playback device, and SDL mixes
// them. Data is handed over in 10 ms batches (20 ms for the remote speakers). Once a source
// has run dry it first collects 30 ms of data before playing again, and a batch is dropped
// when its stream already has too much queued.
#include "../../audio/audio_out.h"
#include "../../log.h"
#include "sdl.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <vector>

float g_audioVolume = 1.0f;
// The Wii Remote speaker's sound is played through the same output as the TV sound. On the
// console it comes from the small speaker in the remote and is much quieter than the TV, so at
// full gain it would stand out too loudly; it is scaled to 0.6 of the main volume instead.
float g_speakerVolume = 0.6f;
// Counters for the status line.
int g_audioPeak = 0;
int g_audioUnderruns = 0;
int g_audioDrops = 0;
int g_audioRepeats = 0;
uint64_t g_audioFrames = 0;     // stereo frames the DSP produced, in total
FILE* g_audioDump = nullptr;    // --dump-audio
bool g_audioMute = false;       // --mute

// The playback device every stream is bound to (0: no audio).
static SDL_AudioDeviceID s_playbackDevice = 0;

// A signed 16-bit stream with `channels` channels at `rate`, bound to the device; null on failure.
static SDL_AudioStream* MakeStream(int channels, int rate)
{
    SDL_AudioSpec spec{};
    spec.format = SDL_AUDIO_S16;
    spec.channels = channels;
    spec.freq = rate;
    SDL_AudioStream* st = SDL_CreateAudioStream(&spec, nullptr);
    if (!st || !SDL_BindAudioStream(s_playbackDevice, st))
    {
        LOG_ERROR("audio: could not set up a {}-channel stream at {} Hz: {}", channels, rate, SDL_GetError());
        if (st) SDL_DestroyAudioStream(st);
        return nullptr;
    }
    if (g_audioMute) SDL_SetAudioStreamGain(st, 0.0f);   // --mute: silent, but everything else runs
    return st;
}

void AudioOut_Init()
{
    if (!SDL_InitSubSystem(SDL_INIT_AUDIO))
    {
        LOG_ERROR("audio: SDL's audio could not start ({}); playing without sound", SDL_GetError());
        return;
    }
    s_playbackDevice = SDL_OpenAudioDevice(SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK, nullptr);
    if (!s_playbackDevice)
    {
        LOG_ERROR("audio: no playback device could be opened ({}); playing without sound", SDL_GetError());
        return;
    }
    const char* driver = SDL_GetCurrentAudioDriver();
    // driver can be null if SDL cannot name it; log a stand-in then
    LOG_INFO("audio: playing through SDL, audio driver: {}{}", driver ? driver : "(not reported)",
             g_audioMute ? "; every stream is silenced by --mute" : "");
}

// How many whole batches of `portionSize` the stream still has waiting to play.
static int Batches(SDL_AudioStream* st, uint32_t portionSize)
{
    int queued = SDL_GetAudioStreamQueued(st);
    if (queued <= 0 || portionSize == 0) return 0;
    return queued / (int)portionSize;
}

// ---------------------------------------------------------------- the DSP's output
static SDL_AudioStream* s_dspStream = nullptr;
static uint32_t s_dspRate = 0;
static std::vector<int16_t> s_dspStaging;   // interleaved left, right

void AudioOut_PushDSP(const uint8_t* data, uint32_t bytes, uint32_t sampleRate)
{
    if (!s_playbackDevice) return;
    // A new stream when there is none yet or the sample rate changed.
    if (!s_dspStream || s_dspRate != sampleRate)
    {
        if (s_dspStream) SDL_DestroyAudioStream(s_dspStream);
        s_dspStream = MakeStream(2, (int)sampleRate);
        s_dspRate = sampleRate;
    }
    if (!s_dspStream) return;
    uint32_t frames = bytes / 4;
    g_audioFrames += frames;
    for (uint32_t i = 0; i < frames; i++)
    {
        // Each frame: big-endian 16-bit, the right channel first, then the left.
        const uint8_t* f = data + i * 4;
        int16_t r = (int16_t)((f[0] << 8) | f[1]);
        int16_t l = (int16_t)((f[2] << 8) | f[3]);
        g_audioPeak = std::max(g_audioPeak, std::max(std::abs((int)l), std::abs((int)r)));
        s_dspStaging.push_back((int16_t)(l * g_audioVolume));
        s_dspStaging.push_back((int16_t)(r * g_audioVolume));
        if (g_audioDump)
        {
            // --dump-audio: the unscaled samples, left then right, host order
            int16_t pair[2] = {l, r};
            fwrite(pair, sizeof(pair), 1, g_audioDump);
        }
    }
    const uint32_t batch = sampleRate / 100;   // 10 ms of frames
    if (s_dspStaging.size() / 2 < batch) return;
    int queued = Batches(s_dspStream, batch * 4);
    if (queued == 0)
    {
        // Ran dry: wait until a 30 ms cushion is staged, then count the underrun and go on.
        if (s_dspStaging.size() / 2 < batch * 3) return;
        g_audioUnderruns++;
    }
    else if (queued > 8)
    {
        // More than 80 ms waiting: drop this batch to keep the latency down.
        g_audioDrops++;
        s_dspStaging.clear();
        return;
    }
    SDL_PutAudioStreamData(s_dspStream, s_dspStaging.data(), (int)(s_dspStaging.size() * sizeof(int16_t)));
    s_dspStaging.clear();
}

// ---------------------------------------------------------------- disc-streamed audio (DTK)
// Its own stereo stream with the DSP's batching rules; only the peak counter is touched.
static SDL_AudioStream* s_discStream = nullptr;
static uint32_t s_discRate = 0;
static std::vector<int16_t> s_discStaging;   // interleaved left, right

void AudioOut_PushStream(const int16_t* lr, uint32_t frames, uint32_t sampleRate)
{
    if (!s_playbackDevice) return;
    // Make the stream on first use, and again whenever the sample rate moves.
    if (!s_discStream || s_discRate != sampleRate)
    {
        if (s_discStream) SDL_DestroyAudioStream(s_discStream);
        s_discStream = MakeStream(2, (int)sampleRate);
        s_discRate = sampleRate;
    }
    if (!s_discStream) return;
    for (uint32_t i = 0; i < frames * 2; i++)
    {
        g_audioPeak = std::max(g_audioPeak, std::abs((int)lr[i]));
        s_discStaging.push_back((int16_t)(lr[i] * g_audioVolume));
    }
    const uint32_t batch = sampleRate / 100;   // frames in 10 ms
    if (s_discStaging.size() / 2 < batch) return;
    int queued = Batches(s_discStream, batch * 4);
    // Nothing left to play: hold back until 30 ms are staged so playback resumes smoothly.
    if (queued == 0 && s_discStaging.size() / 2 < batch * 3) return;
    if (queued > 8)
    {
        s_discStaging.clear();   // over 80 ms already waiting: throw the staged audio away
        return;
    }
    SDL_PutAudioStreamData(s_discStream, s_discStaging.data(), (int)(s_discStaging.size() * sizeof(int16_t)));
    s_discStaging.clear();
}

// ---------------------------------------------------------------- Wii Remote speakers
// One mono stream per remote at the speaker's 6000 Hz, fed in 20 ms batches.
static constexpr int kSpeakerRate = 6000;
static constexpr uint32_t kSpeakerBatch = kSpeakerRate / 50;
static SDL_AudioStream* s_speakerStream[4];
static std::vector<int16_t> s_speakerStaging[4];
static FILE* s_speakerDump = nullptr;   // speaker_dump.raw, with --dump-audio

void AudioOut_PushSpeaker(int chan, const int16_t* pcm, uint32_t samples)
{
    if (chan < 0 || chan > 3 || !s_playbackDevice) return;
    if (!s_speakerStream[chan])
    {
        s_speakerStream[chan] = MakeStream(1, kSpeakerRate);
        if (!s_speakerStream[chan]) return;
    }
    if (g_audioDump)
    {
        // --dump-audio: the speakers' raw samples go to a file of their own
        if (!s_speakerDump) s_speakerDump = fopen("speaker_dump.raw", "wb");
        if (s_speakerDump)
        {
            fwrite(pcm, sizeof(int16_t), samples, s_speakerDump);
            fflush(s_speakerDump);
        }
    }
    std::vector<int16_t>& staging = s_speakerStaging[chan];
    const float scale = g_speakerVolume * g_audioVolume;
    for (uint32_t i = 0; i < samples; i++) staging.push_back((int16_t)(pcm[i] * scale));
    if (staging.size() < kSpeakerBatch) return;
    if (Batches(s_speakerStream[chan], kSpeakerBatch * 2) > 6)
    {
        staging.clear();   // too far behind: drop
        return;
    }
    SDL_PutAudioStreamData(s_speakerStream[chan], staging.data(), (int)(staging.size() * sizeof(int16_t)));
    staging.clear();
}

// ---------------------------------------------------------------- GBAs and the portal
// Slots 0-3 carry the integrated GBAs, slot 4 the Skylanders portal's speaker. Each slot has
// its own stereo stream; there is no cushion and no counter for these sources.
static constexpr int kExtraSlots = 5;
static SDL_AudioStream* s_extraStream[kExtraSlots];
static uint32_t s_extraRate[kExtraSlots];
static std::vector<int16_t> s_extraStaging[kExtraSlots];   // interleaved left, right

static void PushExtra(int index, const int16_t* lr, uint32_t frames, uint32_t sampleRate)
{
    if (index < 0 || index >= kExtraSlots || sampleRate == 0 || !s_playbackDevice) return;
    SDL_AudioStream*& st = s_extraStream[index];
    if (!st || s_extraRate[index] != sampleRate)
    {
        if (st) SDL_DestroyAudioStream(st);
        st = MakeStream(2, (int)sampleRate);
        s_extraRate[index] = sampleRate;
    }
    if (!st) return;
    std::vector<int16_t>& staging = s_extraStaging[index];
    for (uint32_t i = 0; i < frames * 2; i++) staging.push_back((int16_t)(lr[i] * g_audioVolume));
    const uint32_t batch = sampleRate / 100;   // frames in 10 ms
    if (staging.size() / 2 < batch) return;
    if (Batches(st, batch * 4) > 8)
    {
        staging.clear();   // the stream is too far ahead: discard what was staged
        return;
    }
    SDL_PutAudioStreamData(st, staging.data(), (int)(staging.size() * sizeof(int16_t)));
    staging.clear();
}

void AudioOut_PushGBA(int port, const int16_t* lr, uint32_t frames, uint32_t sampleRate)
{
    if (port >= 0 && port <= 3) PushExtra(port, lr, frames, sampleRate);
}

void AudioOut_PushPortal(const int16_t* lr, uint32_t frames, uint32_t sampleRate) { PushExtra(4, lr, frames, sampleRate); }
