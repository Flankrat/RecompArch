// SPDX-License-Identifier: GPL-3.0-or-later
// Recording from the microphone (mic_in.h): SDL3 audio recording on Windows and Linux, AAudio
// on Android.
#include "mic_in.h"
#include "../log.h"

#include <vector>

#ifdef __ANDROID__
#include <aaudio/AAudio.h>

struct MicIn
{
    AAudioStream* stream = nullptr;
    void (*cb)(void*, const int16_t*, size_t) = nullptr;
    void* user = nullptr;
};

// AAudio's thread: the samples just recorded
static aaudio_data_callback_result_t MicData(AAudioStream*, void* user, void* data, int32_t frames)
{
    MicIn* m = (MicIn*)user;
    m->cb(m->user, (const int16_t*)data, (size_t)frames);
    return AAUDIO_CALLBACK_RESULT_CONTINUE;
}

MicIn* MicIn_Open(uint32_t rate, void (*cb)(void*, const int16_t*, size_t), void* user)
{
    AAudioStreamBuilder* b = nullptr;
    if (AAudio_createStreamBuilder(&b) != AAUDIO_OK) return nullptr;
    MicIn* m = new MicIn{ nullptr, cb, user };
    AAudioStreamBuilder_setDirection(b, AAUDIO_DIRECTION_INPUT);
    AAudioStreamBuilder_setFormat(b, AAUDIO_FORMAT_PCM_I16);
    AAudioStreamBuilder_setChannelCount(b, 1);
    // (AAudio converts to this rate itself when the microphone records at another one)
    AAudioStreamBuilder_setSampleRate(b, (int32_t)rate);
    AAudioStreamBuilder_setInputPreset(b, AAUDIO_INPUT_PRESET_GENERIC);
    AAudioStreamBuilder_setPerformanceMode(b, AAUDIO_PERFORMANCE_MODE_LOW_LATENCY);
    AAudioStreamBuilder_setDataCallback(b, MicData, m);
    aaudio_result_t r = AAudioStreamBuilder_openStream(b, &m->stream);
    AAudioStreamBuilder_delete(b);
    if (r != AAUDIO_OK || AAudioStream_requestStart(m->stream) != AAUDIO_OK)
    {
        // (most often: the app wasn't allowed to record)
        LOG_WARN("microphone: can't record ({}): allowed to use the microphone?", AAudio_convertResultToText(r));
        if (m->stream) AAudioStream_close(m->stream);
        delete m;
        return nullptr;
    }
    LOG_INFO("microphone: recording at {} Hz", AAudioStream_getSampleRate(m->stream));
    return m;
}

void MicIn_Close(MicIn* m)
{
    if (!m) return;
    AAudioStream_requestStop(m->stream);
    AAudioStream_close(m->stream);   // (waits for the callback to finish)
    delete m;
}

#else
#include <SDL3/SDL.h>

struct MicIn
{
    SDL_AudioStream* stream = nullptr;
    void (*cb)(void*, const int16_t*, size_t) = nullptr;
    void* user = nullptr;
    std::vector<int16_t> buf;
};

// SDL's audio thread: what was recorded since, converted to the rate asked for
static void SDLCALL MicData(void* user, SDL_AudioStream* stream, int additional, int)
{
    MicIn* m = (MicIn*)user;
    int avail = SDL_GetAudioStreamAvailable(stream);
    if (avail <= 0) return;
    m->buf.resize((size_t)avail / sizeof(int16_t));
    int got = SDL_GetAudioStreamData(stream, m->buf.data(), avail);
    if (got > 0) m->cb(m->user, m->buf.data(), (size_t)got / sizeof(int16_t));
    (void)additional;
}

MicIn* MicIn_Open(uint32_t rate, void (*cb)(void*, const int16_t*, size_t), void* user)
{
    if (!SDL_WasInit(SDL_INIT_AUDIO) && !SDL_InitSubSystem(SDL_INIT_AUDIO))
    {
        LOG_WARN("microphone: no audio recording ({})", SDL_GetError());
        return nullptr;
    }
    MicIn* m = new MicIn{ nullptr, cb, user, {} };
    SDL_AudioSpec spec{ SDL_AUDIO_S16, 1, (int)rate };
    // the default recording device; SDL converts what it records to this format and rate
    m->stream = SDL_OpenAudioDeviceStream(SDL_AUDIO_DEVICE_DEFAULT_RECORDING, &spec, MicData, m);
    if (!m->stream)
    {
        LOG_WARN("microphone: can't record: {}", SDL_GetError());
        delete m;
        return nullptr;
    }
    SDL_ResumeAudioStreamDevice(m->stream);
    LOG_INFO("microphone: recording at {} Hz", rate);
    return m;
}

void MicIn_Close(MicIn* m)
{
    if (!m) return;
    SDL_DestroyAudioStream(m->stream);   // (closes the device; the callback has finished)
    delete m;
}
#endif
