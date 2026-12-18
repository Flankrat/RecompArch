// SPDX-License-Identifier: GPL-2.0-or-later
// Android sound output. Every audio producer (the DSP, the disc stream, the Wii Remote
// speakers, the integrated GBAs, the Skylanders portal) pushes PCM into its own queue, which is
// resampled to 48 kHz on the way in; one AAudio stream's data callback mixes the queues.
// Android can take the output stream away at any time (headphones plugged in, the app sent to
// the background, another app grabbing the device). A lost stream must be closed and a new one
// opened, but never from inside AAudio's own callback, so a separate reopen thread does that,
// and a once-a-second check from the DSP push restarts it if the stream has stopped playing.
#include "../../audio/audio_out.h"
#include "../../log.h"
#include <aaudio/AAudio.h>
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <deque>
#include <mutex>
#include <thread>
#include <vector>

// ---- globals shared with the rest of the emulator ----
float g_audioVolume = 1.0f;
float g_speakerVolume = 0.6f;
int g_audioPeak = 0;
int g_audioUnderruns = 0;
int g_audioDrops = 0;
uint64_t g_audioFrames = 0;
int g_audioRepeats = 0; // incremented by hw/dsp.cpp only
FILE* g_audioDump = nullptr;
bool g_audioMute = false;

namespace {

// ---------------------------------------------------------------------------
// Source queues (no AAudio in this part)
// ---------------------------------------------------------------------------
constexpr int kOutRate = 48000;
constexpr int kNumSources = 11;
constexpr int kSrcDsp = 0;
constexpr int kSrcDisc = 1;
constexpr int kSrcSpeaker0 = 2;
constexpr int kSrcGba0 = 6;
constexpr int kSrcPortal = 10;
constexpr size_t kCushionFrames = kOutRate * 30 / 1000; // 1440
constexpr size_t kMaxQueuedFrames = kOutRate * 80 / 1000; // 3840
constexpr uint32_t kSpeakerRate = 6000;
constexpr int kReopenTries = 50; // 50 tries, each failed one followed by a wait: about 10 s
constexpr int kReopenGapMs = 200;
constexpr int64_t kHealthIntervalMs = 1000;

struct Source
{
    std::deque<int16_t> q; // interleaved L,R at 48 kHz
    bool primed = false;
    uint32_t inRate = 0; // 0 = never received data
    double pos = 0.0; // position between the previous and the next input frame
    double prevL = 0.0, prevR = 0.0;
};

Source g_sources[kNumSources];
std::mutex g_queueLock;

// One output sample: the interpolated value is formed in double, narrowed to float, scaled by
// the gain as a float product, clamped as a float and then truncated toward zero.
int16_t MakeSample(double prev, double cur, double pos, float gain)
{
    const float interp = static_cast<float>(prev + (cur - prev) * pos);
    const float v = interp * gain;
    if (v > 32767.0f) return 32767;
    if (v < -32768.0f) return -32768;
    return static_cast<int16_t>(v); // truncates toward zero
}

// `in` holds `frames` frames of `channels` (1 or 2) samples at `rate`.
void PushToSource(int idx, const int16_t* in, uint32_t frames, int channels, uint32_t rate, float gain)
{
    if (rate == 0 || frames == 0) return;
    std::lock_guard<std::mutex> lk(g_queueLock);
    Source& s = g_sources[idx];
    if (s.inRate != rate)
    {
        s.inRate = rate;
        s.pos = 0.0;
    }
    if (s.q.size() / 2 > kMaxQueuedFrames)
    {
        ++g_audioDrops;
        return;
    }
    const double step = static_cast<double>(rate) / kOutRate;
    for (uint32_t i = 0; i < frames; ++i)
    {
        double curL, curR;
        if (channels == 1)
            curL = curR = in[i];
        else
        {
            curL = in[i * 2];
            curR = in[i * 2 + 1];
        }
        while (s.pos < 1.0)
        {
            s.q.push_back(MakeSample(s.prevL, curL, s.pos, gain));
            s.q.push_back(MakeSample(s.prevR, curR, s.pos, gain));
            s.pos += step;
        }
        s.pos -= 1.0;
        s.prevL = curL;
        s.prevR = curR;
    }
}

void UnprimeAll()
{
    std::lock_guard<std::mutex> lk(g_queueLock);
    for (Source& s : g_sources) s.primed = false;
}

// Fills `out` (`frames` stereo frames) with the mix of all sources. `scratch` is the caller's
// reusable 32-bit accumulator.
void MixSources(int16_t* out, int32_t frames, std::vector<int32_t>& scratch)
{
    const size_t n = static_cast<size_t>(frames) * 2;
    if (scratch.size() < n) scratch.resize(n);
    std::fill(scratch.begin(), scratch.begin() + n, 0);
    {
        std::lock_guard<std::mutex> lk(g_queueLock);
        for (int idx = 0; idx < kNumSources; ++idx)
        {
            Source& s = g_sources[idx];
            if (!s.primed)
            {
                if (s.q.size() / 2 < kCushionFrames) continue;
                s.primed = true;
            }
            const size_t take = std::min(s.q.size(), n);
            for (size_t i = 0; i < take; ++i) scratch[i] += s.q[i];
            s.q.erase(s.q.begin(), s.q.begin() + take);
            if (take < n)
            {
                s.primed = false;
                if (s.inRate != 0 && idx == kSrcDsp) ++g_audioUnderruns;
            }
        }
    }
    if (g_audioMute)
    {
        std::fill(out, out + n, int16_t(0));
        return;
    }
    for (size_t i = 0; i < n; ++i) out[i] = static_cast<int16_t>(std::clamp<int32_t>(scratch[i], -32768, 32767));
}

// ---------------------------------------------------------------------------
// AAudio stream
// ---------------------------------------------------------------------------
std::atomic<AAudioStream*> g_stream{nullptr};
std::mutex g_streamLock; // open/close lock
std::atomic<bool> g_enabled{false};
std::atomic<bool> g_reopenRunning{false};
std::atomic<int64_t> g_lastHealthMs{0};

// Clock used by the health check and the reopen's waits. Normally the steady clock and a real
// sleep; kept as two plain function pointers so a host test can drive time by hand.
int64_t SteadyNowMs()
{
    using namespace std::chrono;
    return duration_cast<milliseconds>(steady_clock::now().time_since_epoch()).count();
}
void RealSleepMs(int ms)
{
    std::this_thread::sleep_for(std::chrono::milliseconds(ms));
}
struct TimeSource
{
    int64_t (*nowMs)();
    void (*sleepMs)(int);
};
TimeSource g_time{SteadyNowMs, RealSleepMs};

aaudio_data_callback_result_t DataCallback(AAudioStream*, void*, void* audio, int32_t numFrames)
{
    static std::vector<int32_t> scratch; // only touched from the audio thread
    MixSources(static_cast<int16_t*>(audio), numFrames, scratch);
    return AAUDIO_CALLBACK_RESULT_CONTINUE;
}

void StartReopen();

void ErrorCallback(AAudioStream*, void*, aaudio_result_t error)
{
    LOG_WARN("audio: stream lost ({}), will reopen", AAudio_convertResultToText(error));
    StartReopen();
}

// Opens and starts a stream. Returns AAUDIO_OK and the stream, or an error code.
aaudio_result_t OpenStream(AAudioStream** outStream)
{
    *outStream = nullptr;
    AAudioStreamBuilder* b = nullptr;
    aaudio_result_t r = AAudio_createStreamBuilder(&b);
    if (r != AAUDIO_OK) return r;
    AAudioStreamBuilder_setDirection(b, AAUDIO_DIRECTION_OUTPUT);
    AAudioStreamBuilder_setFormat(b, AAUDIO_FORMAT_PCM_I16);
    AAudioStreamBuilder_setChannelCount(b, 2);
    AAudioStreamBuilder_setSampleRate(b, kOutRate);
    AAudioStreamBuilder_setPerformanceMode(b, AAUDIO_PERFORMANCE_MODE_LOW_LATENCY);
    AAudioStreamBuilder_setUsage(b, AAUDIO_USAGE_GAME);
    AAudioStreamBuilder_setDataCallback(b, DataCallback, nullptr);
    AAudioStreamBuilder_setErrorCallback(b, ErrorCallback, nullptr);
    AAudioStream* st = nullptr;
    r = AAudioStreamBuilder_openStream(b, &st);
    AAudioStreamBuilder_delete(b);
    if (r != AAUDIO_OK) return r;
    r = AAudioStream_requestStart(st);
    if (r != AAUDIO_OK)
    {
        AAudioStream_close(st);
        return r;
    }
    *outStream = st;
    return AAUDIO_OK;
}

void ReopenWorker()
{
    {
        std::lock_guard<std::mutex> lk(g_streamLock);
        if (AAudioStream* old = g_stream.exchange(nullptr))
        {
            AAudioStream_requestStop(old);
            AAudioStream_close(old);
        }
        UnprimeAll();
        aaudio_result_t r = AAUDIO_ERROR_UNAVAILABLE;
        bool ok = false;
        for (int attempt = 0; attempt < kReopenTries && !ok; ++attempt)
        {
            AAudioStream* st = nullptr;
            r = OpenStream(&st);
            if (r == AAUDIO_OK)
            {
                g_stream.store(st);
                LOG_INFO("audio: output restored, device rate {} Hz", AAudioStream_getSampleRate(st));
                ok = true;
            }
            else
            {
                g_time.sleepMs(kReopenGapMs); // every failed try is followed by a wait, the last one too
            }
        }
        if (!ok) LOG_ERROR("audio: could not reopen output: {}", AAudio_convertResultToText(r));
    }
    g_reopenRunning.store(false);
}

void StartReopen()
{
    if (g_reopenRunning.exchange(true)) return;
    try
    {
        std::thread(ReopenWorker).detach();
    }
    catch (...)
    {
        // No thread could be made: drop the "running" mark so a later request can try again.
        g_reopenRunning.store(false);
    }
}

void HealthCheck()
{
    const int64_t now = g_time.nowMs();
    if (now - g_lastHealthMs.load() < kHealthIntervalMs) return;
    g_lastHealthMs.store(now);
    if (g_reopenRunning.load()) return;
    std::unique_lock<std::mutex> lk(g_streamLock, std::try_to_lock);
    if (!lk.owns_lock()) return;
    AAudioStream* st = g_stream.load();
    aaudio_stream_state_t state = AAUDIO_STREAM_STATE_DISCONNECTED;
    if (st)
    {
        state = AAudioStream_getState(st);
        if (state == AAUDIO_STREAM_STATE_STARTED || state == AAUDIO_STREAM_STATE_STARTING) return;
    }
    lk.unlock();
    LOG_WARN("audio: output stream is {}, trying to reopen", AAudio_convertStreamStateToText(state));
    StartReopen();
}

void UpdatePeak(int v)
{
    if (v < 0) v = -v;
    if (v > g_audioPeak) g_audioPeak = v;
}

} // namespace

// ---------------------------------------------------------------------------
// Public interface
// ---------------------------------------------------------------------------
void AudioOut_Init()
{
    std::lock_guard<std::mutex> lk(g_streamLock);
    AAudioStream* st = nullptr;
    aaudio_result_t r = OpenStream(&st);
    if (r != AAUDIO_OK)
    {
        LOG_ERROR("audio: cannot open output ({}), sound is off", AAudio_convertResultToText(r));
        return;
    }
    g_stream.store(st);
    g_enabled.store(true);
    LOG_INFO("audio: output open, {} Hz, {} frames per burst{}", AAudioStream_getSampleRate(st),
             AAudioStream_getFramesPerBurst(st), g_audioMute ? ", muted" : "");
}

void AudioOut_PushDSP(const uint8_t* data, uint32_t bytes, uint32_t sampleRate)
{
    if (!g_enabled.load()) return;
    const uint32_t frames = bytes / 4;
    g_audioFrames += frames;
    static thread_local std::vector<int16_t> lr;
    lr.resize(static_cast<size_t>(frames) * 2);
    for (uint32_t i = 0; i < frames; ++i)
    {
        const uint8_t* p = data + i * 4;
        const int16_t right = static_cast<int16_t>((p[0] << 8) | p[1]);
        const int16_t left = static_cast<int16_t>((p[2] << 8) | p[3]);
        lr[i * 2] = left;
        lr[i * 2 + 1] = right;
        UpdatePeak(left);
        UpdatePeak(right);
    }
    if (g_audioDump) fwrite(lr.data(), sizeof(int16_t), lr.size(), g_audioDump);
    HealthCheck();
    PushToSource(kSrcDsp, lr.data(), frames, 2, sampleRate, g_audioVolume);
}

void AudioOut_PushStream(const int16_t* lr, uint32_t frames, uint32_t sampleRate)
{
    if (!g_enabled.load()) return;
    for (uint32_t i = 0; i < frames * 2; ++i) UpdatePeak(lr[i]);
    PushToSource(kSrcDisc, lr, frames, 2, sampleRate, g_audioVolume);
}

void AudioOut_PushSpeaker(int chan, const int16_t* pcm, uint32_t samples)
{
    if (!g_enabled.load() || chan < 0 || chan > 3) return;
    PushToSource(kSrcSpeaker0 + chan, pcm, samples, 1, kSpeakerRate, g_speakerVolume * g_audioVolume);
}

void AudioOut_PushGBA(int port, const int16_t* lr, uint32_t frames, uint32_t sampleRate)
{
    if (!g_enabled.load() || port < 0 || port > 3 || sampleRate == 0) return;
    PushToSource(kSrcGba0 + port, lr, frames, 2, sampleRate, g_audioVolume);
}

void AudioOut_PushPortal(const int16_t* lr, uint32_t frames, uint32_t sampleRate)
{
    if (!g_enabled.load() || sampleRate == 0) return;
    PushToSource(kSrcPortal, lr, frames, 2, sampleRate, g_audioVolume);
}
