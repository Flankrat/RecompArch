// SPDX-License-Identifier: GPL-2.0-or-later
// Sound output on Windows through XAudio2. Every stream (the DSP's output, the disc stream,
// each Wii Remote speaker, the integrated GBAs and the Skylanders portal) has a source voice of
// its own; XAudio2 mixes them into the one mastering voice. Samples are collected in a staging
// vector and handed over in batches; a handed-over batch is kept in that stream's "in flight"
// deque until XAudio2 reports it played, because XAudio2 reads the memory in place.
#include "../../audio/audio_out.h"
#include "../../log.h"
#include <windows.h>
#include <xaudio2.h>
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <deque>
#include <utility>
#include <vector>

// the engine and its output
static IXAudio2* s_audioEngine = nullptr;
static IXAudio2MasteringVoice* s_outputVoice = nullptr;

// the DSP's stream: voice, the rate it was made for, samples not yet handed over, and the
// handed-over batches XAudio2 may still be reading
static IXAudio2SourceVoice* s_dspVoice = nullptr;
static uint32_t s_dspRate = 0;
static std::vector<int16_t> s_dspStaging;
static std::deque<std::vector<int16_t>> s_dspInFlight;

// batches per second for the stereo streams: one batch holds 10 ms of sound
static constexpr uint32_t kBatchesPerSecond = 100;

// Shared with the rest of the program (main.cpp, hotkeys.cpp, the status line in crash.cpp).
float g_audioVolume = 1.0f;     // master volume, 0..1
float g_speakerVolume = 0.6f;   // extra factor for the Wii Remote speakers, 0..1 (they are loud otherwise)
int g_audioPeak = 0;            // loudest sample since the status line last reset it
int g_audioUnderruns = 0;       // restarts of the DSP stream after it had played out
int g_audioDrops = 0;           // DSP batches thrown away because too much was queued
int g_audioRepeats = 0;         // counted by hw/dsp.cpp
uint64_t g_audioFrames = 0;     // DSP stereo frames received so far
FILE* g_audioDump = nullptr;    // --dump-audio: the DSP stream is written here as it arrives

// A 16-bit PCM format description with the given channel count and rate.
static WAVEFORMATEX PcmFormat(WORD channels, uint32_t rate)
{
    WAVEFORMATEX wf{};
    wf.wFormatTag = WAVE_FORMAT_PCM;
    wf.nChannels = channels;
    wf.wBitsPerSample = 16;
    wf.nSamplesPerSec = rate;
    wf.nBlockAlign = (WORD)(channels * 2);   // bytes per frame
    wf.nAvgBytesPerSec = rate * wf.nBlockAlign;
    return wf;
}

// (Re)makes the DSP stream's voice for a new rate: the old voice and whatever it still had
// queued go away, a stereo voice is made and started. On failure there is no voice and the
// rate stays unknown, so the next push tries again.
static void MakeDspVoice(uint32_t rate)
{
    if (s_dspVoice) s_dspVoice->DestroyVoice();
    s_dspVoice = nullptr;
    s_dspInFlight.clear();
    WAVEFORMATEX wf = PcmFormat(2, rate);
    if (FAILED(s_audioEngine->CreateSourceVoice(&s_dspVoice, &wf)))
    {
        LOG_ERROR("audio: no XAudio2 voice for the DSP output at {} Hz", rate);
        s_dspVoice = nullptr;
        return;
    }
    s_dspVoice->Start();
    s_dspRate = rate;
}

// Hands a stream's staged samples to its voice as one buffer. The vector moves into the
// in-flight deque first, so the memory XAudio2 reads stays alive until it has been played.
static void SubmitStaged(IXAudio2SourceVoice* voice, std::vector<int16_t>& staging, std::deque<std::vector<int16_t>>& inFlight)
{
    inFlight.push_back(std::move(staging));
    staging.clear();
    XAUDIO2_BUFFER xb{};
    xb.AudioBytes = (UINT32)(inFlight.back().size() * sizeof(int16_t));
    xb.pAudioData = (const BYTE*)inFlight.back().data();
    voice->SubmitSourceBuffer(&xb);
}

// Forgets the buffers XAudio2 has finished with: of the in-flight ones only the newest
// `queued` are still in its queue (it plays them in order).
static void DropPlayed(std::deque<std::vector<int16_t>>& inFlight, UINT32 queued)
{
    while (inFlight.size() > queued) inFlight.pop_front();
}

// --mute (main.cpp): the engine runs but the master volume is 0.
bool g_audioMute = false;

void AudioOut_Init()
{
    // XAudio2 is COM-based
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    if (FAILED(XAudio2Create(&s_audioEngine, 0, XAUDIO2_DEFAULT_PROCESSOR)))
    {
        LOG_ERROR("audio: XAudio2 could not be started; running without sound");
        s_audioEngine = nullptr;
        return;
    }
    if (FAILED(s_audioEngine->CreateMasteringVoice(&s_outputVoice)))
    {
        LOG_ERROR("audio: no audio output device for XAudio2; running without sound");
        s_outputVoice = nullptr;
        s_audioEngine->Release();
        s_audioEngine = nullptr;
        return;
    }
    if (g_audioMute) s_outputVoice->SetVolume(0.0f);
    // (tools/smoke_test.ps1 looks for this line)
    LOG_INFO("audio: XAudio2 output is up{}", g_audioMute ? ", volume held at zero by --mute" : "");
}

void AudioOut_PushDSP(const uint8_t* data, uint32_t bytes, uint32_t sampleRate)
{
    if (!s_audioEngine) return;
    if (!s_dspVoice || s_dspRate != sampleRate) MakeDspVoice(sampleRate);
    if (!s_dspVoice) return;
    // each frame is 4 bytes: right then left, both big-endian; staged as left, right in host order
    const uint32_t frames = bytes / 4;
    for (uint32_t i = 0; i != frames; ++i)
    {
        const uint8_t* f = data + i * 4;
        int16_t right = (int16_t)((f[0] << 8) | f[1]);
        int16_t left = (int16_t)((f[2] << 8) | f[3]);
        g_audioPeak = std::max({ g_audioPeak, std::abs((int)left), std::abs((int)right) });
        // the dump gets the game's samples before the volume is applied
        if (g_audioDump)
        {
            int16_t pair[2] = { left, right };
            fwrite(pair, sizeof(pair), 1, g_audioDump);
        }
        s_dspStaging.push_back((int16_t)(left * g_audioVolume));
        s_dspStaging.push_back((int16_t)(right * g_audioVolume));
    }
    g_audioFrames += frames;
    // nothing goes out before a whole batch is staged
    const uint32_t batch = sampleRate / kBatchesPerSecond;
    if (s_dspStaging.size() / 2 < batch) return;
    XAUDIO2_VOICE_STATE st;
    s_dspVoice->GetState(&st, XAUDIO2_VOICE_NOSAMPLESPLAYED);
    DropPlayed(s_dspInFlight, st.BuffersQueued);
    // played out: wait quietly until a 30 ms cushion is staged; the restart then counts as
    // one underrun
    if (st.BuffersQueued == 0)
    {
        if (s_dspStaging.size() / 2 < batch * 3) return;
        g_audioUnderruns++;
    }
    // over 80 ms already waiting: this batch would only add delay, so it is dropped
    if (st.BuffersQueued > 8)
    {
        g_audioDrops++;
        s_dspStaging.clear();
        return;
    }
    SubmitStaged(s_dspVoice, s_dspStaging, s_dspInFlight);
}

// The disc-streamed audio (DTK): a voice of its own with the DSP's batching rules, but no
// underrun or drop counting (only the peak is updated).
static IXAudio2SourceVoice* s_discVoice = nullptr;
static uint32_t s_discRate = 0;
static std::vector<int16_t> s_discStaging;
static std::deque<std::vector<int16_t>> s_discInFlight;

void AudioOut_PushStream(const int16_t* lr, uint32_t frames, uint32_t sampleRate)
{
    if (!s_audioEngine) return;
    if (!s_discVoice || s_discRate != sampleRate)
    {
        // a new rate needs a new voice; the old one's queued buffers are gone with it
        if (s_discVoice) s_discVoice->DestroyVoice();
        s_discVoice = nullptr;
        s_discInFlight.clear();
        WAVEFORMATEX wf = PcmFormat(2, sampleRate);
        if (FAILED(s_audioEngine->CreateSourceVoice(&s_discVoice, &wf)))
        {
            s_discVoice = nullptr;   // the next push makes another attempt
            return;
        }
        s_discVoice->Start();
        s_discRate = sampleRate;
    }
    for (uint32_t i = 0; i < frames * 2; i++)
    {
        g_audioPeak = std::max(g_audioPeak, std::abs((int)lr[i]));
        s_discStaging.push_back((int16_t)(lr[i] * g_audioVolume));
    }
    const uint32_t batch = sampleRate / kBatchesPerSecond;
    if (s_discStaging.size() / 2 < batch) return;
    XAUDIO2_VOICE_STATE vs;
    s_discVoice->GetState(&vs, XAUDIO2_VOICE_NOSAMPLESPLAYED);
    DropPlayed(s_discInFlight, vs.BuffersQueued);
    // the voice ran empty: start again only once 30 ms are staged
    if (vs.BuffersQueued == 0 && s_discStaging.size() / 2 < batch * 3) return;
    // more than 80 ms still to play: leave the staged samples out
    if (vs.BuffersQueued > 8)
    {
        s_discStaging.clear();
        return;
    }
    SubmitStaged(s_discVoice, s_discStaging, s_discInFlight);
}

// Wii Remote speakers: one mono voice per remote at the speaker's 6000 Hz, fed in 20 ms batches,
// plus the raw dump file all four share under --dump-audio.
static constexpr uint32_t kSpeakerRate = 6000;
static constexpr uint32_t kSpeakerBatch = kSpeakerRate / 50;   // 120 samples
static IXAudio2SourceVoice* s_remoteVoice[4] = {};
static std::vector<int16_t> s_remoteGathered[4];
static std::deque<std::vector<int16_t>> s_remoteSubmitted[4];
static FILE* s_spkDump = nullptr;   // speaker_dump.raw

void AudioOut_PushSpeaker(int chan, const int16_t* pcm, uint32_t samples)
{
    if (!s_audioEngine || chan < 0 || chan > 3) return;
    IXAudio2SourceVoice*& v = s_remoteVoice[chan];
    if (!v)
    {
        WAVEFORMATEX wf = PcmFormat(1, kSpeakerRate);   // mono: 2 bytes per frame
        if (FAILED(s_audioEngine->CreateSourceVoice(&v, &wf)))
        {
            v = nullptr;
            return;
        }
        v->Start();
    }
    // with --dump-audio the speakers' samples (all remotes, as they come) go to their own file
    if (g_audioDump)
    {
        if (!s_spkDump) s_spkDump = fopen("speaker_dump.raw", "wb");
        if (s_spkDump)
        {
            fwrite(pcm, sizeof(int16_t), samples, s_spkDump);
            fflush(s_spkDump);   // keep the file complete even if the run ends abruptly
        }
    }
    auto& st = s_remoteGathered[chan];
    const float scale = g_speakerVolume * g_audioVolume;
    for (uint32_t i = 0; i < samples; i++) st.push_back((int16_t)(pcm[i] * scale));
    if (st.size() < kSpeakerBatch) return;
    XAUDIO2_VOICE_STATE vs;
    v->GetState(&vs, XAUDIO2_VOICE_NOSAMPLESPLAYED);
    DropPlayed(s_remoteSubmitted[chan], vs.BuffersQueued);
    // more than 120 ms waiting: drop this batch rather than fall further behind
    if (vs.BuffersQueued > 6)
    {
        st.clear();
        return;
    }
    SubmitStaged(v, st, s_remoteSubmitted[chan]);
}

// Extra stereo sources: slots 0-3 are the integrated GBAs, slot 4 the Skylanders portal. Each
// slot has its own voice, remade when its rate changes; no cushion, no counters.
static constexpr int kExtraSlots = 5;
static IXAudio2SourceVoice* s_extraVoice[kExtraSlots] = {};
static uint32_t s_extraRate[kExtraSlots] = {};
static std::vector<int16_t> s_extraStaging[kExtraSlots];
static std::deque<std::vector<int16_t>> s_extraInFlight[kExtraSlots];

static void PushExtra(int index, const int16_t* lr, uint32_t frames, uint32_t sampleRate)
{
    if (index < 0 || index >= kExtraSlots || sampleRate == 0 || !s_audioEngine) return;
    IXAudio2SourceVoice*& v = s_extraVoice[index];
    if (!v || s_extraRate[index] != sampleRate)
    {
        if (v) v->DestroyVoice();
        v = nullptr;
        s_extraInFlight[index].clear();
        WAVEFORMATEX wf = PcmFormat(2, sampleRate);
        if (FAILED(s_audioEngine->CreateSourceVoice(&v, &wf)))
        {
            v = nullptr;   // tried again on the next push
            return;
        }
        v->Start();
        s_extraRate[index] = sampleRate;
    }
    auto& staging = s_extraStaging[index];
    for (uint32_t i = 0; i < frames * 2; i++) staging.push_back((int16_t)(lr[i] * g_audioVolume));
    const uint32_t batch = sampleRate / kBatchesPerSecond;
    if (staging.size() / 2 < batch) return;
    XAUDIO2_VOICE_STATE vs;
    v->GetState(&vs, XAUDIO2_VOICE_NOSAMPLESPLAYED);
    DropPlayed(s_extraInFlight[index], vs.BuffersQueued);
    if (vs.BuffersQueued > 8)
    {
        staging.clear();   // too much still waiting to play: skip these samples
        return;
    }
    SubmitStaged(v, staging, s_extraInFlight[index]);
}

void AudioOut_PushGBA(int port, const int16_t* lr, uint32_t frames, uint32_t sampleRate)
{
    if (port >= 0 && port <= 3) PushExtra(port, lr, frames, sampleRate);
}

void AudioOut_PushPortal(const int16_t* lr, uint32_t frames, uint32_t sampleRate) { PushExtra(4, lr, frames, sampleRate); }
