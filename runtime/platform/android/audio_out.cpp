// SPDX-License-Identifier: GPL-2.0-only
// Audio output on Android through AAudio (audio/audio_out.h). One 48 kHz stereo output
// stream; each source (the DSP's output, the disc's streamed audio, the Wii Remote speakers)
// is converted to 48 kHz (linear interpolation) into a queue of its own, and AAudio's callback
// mixes the queues. The same latency limits as the other platforms: a 30 ms cushion after a
// queue runs dry, and audio dropped beyond 80 ms queued.
#include "../../audio/audio_out.h"
#include "../../log.h"

#include <aaudio/AAudio.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <deque>
#include <mutex>

float g_audioVolume = 1.0f;
int g_audioPeak = 0;                           // max |sample| since last status line
int g_audioUnderruns = 0, g_audioDrops = 0;   // since last status line
uint64_t g_audioFrames = 0;                    // stereo frames produced (total)
int g_audioRepeats = 0;                        // AI blocks identical to the previous one
FILE* g_audioDump = nullptr;                   // --dump-audio
bool g_audioMute = false;                      // --mute
float g_speakerVolume = 0.6f;                  // the remote speaker is quieter than the TV

namespace
{
constexpr uint32_t kRate = 48000;
constexpr size_t kCushion = kRate * 30 / 1000;   // frames
constexpr size_t kMaxQueued = kRate * 80 / 1000;

struct Source
{
    std::deque<int16_t> queue;   // interleaved stereo at kRate
    bool primed = false;         // the cushion is there (after running dry)
    double phase = 0;            // resampler position between the last two input frames
    int16_t prev[2] = {};
    uint32_t inRate = 0;
};

std::mutex s_lock;
Source s_sources[6];   // 0 DSP, 1 disc stream, 2-5 Wii Remote speakers
AAudioStream* s_stream = nullptr;

// Adds frames (channels 1 or 2, at rate) to a source at kRate
void Push(Source& src, const int16_t* pcm, uint32_t frames, int channels, uint32_t rate, float gain)
{
    std::lock_guard lk(s_lock);
    if (src.inRate != rate)
    {
        src.inRate = rate;
        src.phase = 0;
    }
    if (src.queue.size() / 2 > kMaxQueued)
    {
        g_audioDrops++;   // too much latency: this batch goes
        return;
    }
    double step = (double)rate / kRate;
    for (uint32_t i = 0; i < frames; i++)
    {
        int16_t cur[2] = { pcm[i * channels], pcm[i * channels + (channels - 1)] };
        // the output frames that fall between the previous input frame and this one
        while (src.phase < 1.0)
        {
            for (int c = 0; c < 2; c++)
            {
                float v = (float)(src.prev[c] + (cur[c] - src.prev[c]) * src.phase) * gain;
                src.queue.push_back((int16_t)std::clamp(v, -32768.0f, 32767.0f));
            }
            src.phase += step;
        }
        src.phase -= 1.0;
        src.prev[0] = cur[0];
        src.prev[1] = cur[1];
    }
}

aaudio_data_callback_result_t OnAudio(AAudioStream*, void*, void* data, int32_t frames)
{
    int16_t* out = (int16_t*)data;
    static std::vector<int32_t> mix;   // (the callback thread only: no allocation after the first)
    mix.assign((size_t)frames * 2, 0);
    {
        std::lock_guard lk(s_lock);
        for (Source& s : s_sources)
        {
            if (!s.primed)
            {
                if (s.queue.size() / 2 < kCushion) continue;   // building the cushion
                s.primed = true;
            }
            size_t take = std::min(s.queue.size(), mix.size());
            for (size_t i = 0; i < take; i++) mix[i] += s.queue[i];
            s.queue.erase(s.queue.begin(), s.queue.begin() + (long)take);
            if (take < mix.size() && s.inRate)
            {
                s.primed = false;   // ran dry
                if (&s == &s_sources[0]) g_audioUnderruns++;
            }
        }
    }
    for (size_t i = 0; i < mix.size(); i++) out[i] = g_audioMute ? 0 : (int16_t)std::clamp(mix[i], -32768, 32767);
    return AAUDIO_CALLBACK_RESULT_CONTINUE;
}

void OnError(AAudioStream*, void*, aaudio_result_t error)
{
    LOG_WARN("AAudio: the stream stopped ({})", AAudio_convertResultToText(error));
}
}   // namespace

void AudioOut_Init()
{
    AAudioStreamBuilder* b = nullptr;
    if (AAudio_createStreamBuilder(&b) != AAUDIO_OK)
    {
        LOG_ERROR("AAudio: cannot make a stream; audio disabled");
        return;
    }
    AAudioStreamBuilder_setFormat(b, AAUDIO_FORMAT_PCM_I16);
    AAudioStreamBuilder_setChannelCount(b, 2);
    AAudioStreamBuilder_setSampleRate(b, kRate);   // (AAudio converts to the device's rate)
    AAudioStreamBuilder_setPerformanceMode(b, AAUDIO_PERFORMANCE_MODE_LOW_LATENCY);
    AAudioStreamBuilder_setUsage(b, AAUDIO_USAGE_GAME);
    AAudioStreamBuilder_setDataCallback(b, OnAudio, nullptr);
    AAudioStreamBuilder_setErrorCallback(b, OnError, nullptr);
    aaudio_result_t r = AAudioStreamBuilder_openStream(b, &s_stream);
    AAudioStreamBuilder_delete(b);
    if (r != AAUDIO_OK || AAudioStream_requestStart(s_stream) != AAUDIO_OK)
    {
        LOG_ERROR("AAudio: cannot start the output ({}); audio disabled", AAudio_convertResultToText(r));
        s_stream = nullptr;
        return;
    }
    LOG_INFO("AAudio: {} Hz output, {} frames per burst{}", AAudioStream_getSampleRate(s_stream),
             AAudioStream_getFramesPerBurst(s_stream), g_audioMute ? " (muted)" : "");
}

void AudioOut_PushDSP(const uint8_t* data, uint32_t bytes, uint32_t sampleRate)
{
    if (!s_stream) return;
    uint32_t frames = bytes / 4;
    g_audioFrames += frames;
    // DMA data is big-endian, right channel first
    std::vector<int16_t> lr(frames * 2);
    for (uint32_t i = 0; i < frames; i++)
    {
        int16_t r = (int16_t)((data[4 * i] << 8) | data[4 * i + 1]);
        int16_t l = (int16_t)((data[4 * i + 2] << 8) | data[4 * i + 3]);
        g_audioPeak = std::max(g_audioPeak, std::max(std::abs((int)l), std::abs((int)r)));
        lr[2 * i] = l;
        lr[2 * i + 1] = r;
    }
    if (g_audioDump) fwrite(lr.data(), 2, lr.size(), g_audioDump);
    Push(s_sources[0], lr.data(), frames, 2, sampleRate, g_audioVolume);
}

void AudioOut_PushStream(const int16_t* lr, uint32_t frames, uint32_t sampleRate)
{
    if (!s_stream) return;
    for (uint32_t i = 0; i < frames * 2; i++) g_audioPeak = std::max(g_audioPeak, std::abs((int)lr[i]));
    Push(s_sources[1], lr, frames, 2, sampleRate, g_audioVolume);
}

void AudioOut_PushSpeaker(int chan, const int16_t* pcm, uint32_t samples)
{
    if (!s_stream || chan < 0 || chan > 3) return;
    // (the SDK sets the speaker to 4-bit ADPCM at 6000 Hz)
    Push(s_sources[2 + chan], pcm, samples, 1, 6000, g_speakerVolume * g_audioVolume);
}
