// SPDX-License-Identifier: GPL-2.0-or-later
// From Dolphin (Source/Core/AudioCommon/Microphone.cpp, Copyright 2025 Dolphin Emulator Project),
// with cubeb's stream replaced by audio/mic_in.h (the samples arrive on its thread, as cubeb's
// did on its own); the ring, the gain and the loudness level are Dolphin's.
#include "microphone.h"
#include "../../audio/mic_in.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace AudioCommon
{
Microphone::Microphone(const MicrophoneState& sampler, std::string) : m_sampler(sampler) {}

Microphone::~Microphone() { StreamTerminate(); }

void Microphone::Initialize() { StreamInit(); }

void Microphone::StreamInit()
{
    // TODO (Dolphin's): Not here but rather inside the WiiSpeak device if possible?
    StreamStart(m_sampler.GetDefaultSamplingRate());
}

void Microphone::StreamTerminate() { StreamStop(); }

void Microphone::StreamStart(u32 sampling_rate)
{
    {
        std::lock_guard lock(m_ring_lock);
        m_stream_buffer.assign(GetStreamSize(), 0);
        m_stream_rpos = 0;
        m_stream_wpos = 0;
        m_samples_avail = 0;
    }
    m_in = MicIn_Open(sampling_rate, Recorded, this);
    if (m_in) INFO_LOG_FMT(AUDIO, "USB microphone: recording at {} Hz", sampling_rate);
}

void Microphone::StreamStop()
{
    MicIn_Close(m_in);   // (waits for its thread's callback to finish)
    m_in = nullptr;
}

void Microphone::Recorded(void* user, const int16_t* samples, size_t count)
{
    auto* mic = static_cast<Microphone*>(user);
    // Skip data when the emulated microphone is muted (Dolphin's CubebDataCallback)
    if (mic->IsMicrophoneMuted()) return;
    mic->DataCallback(samples, (long)count);
}

void Microphone::OnOverflow() { m_samples_avail = GetStreamSize(); }

long Microphone::DataCallback(const SampleType* input_buffer, long nframes)
{
    std::lock_guard lock(m_ring_lock);
    // Skip data if sampling is off or mute is on
    if (!m_sampler.IsSampleOn() || m_sampler.IsMuted() || m_stream_buffer.empty()) return nframes;
    const auto gain = ComputeGain(GetVolumeModifier());
    const u32 stream_size = GetStreamSize();
    const bool swapped = AreSamplesByteSwapped();
    for (long i = 0; i < nframes; i++)
    {
        // (Dolphin's MathUtil::SaturatingCast of the sample with the gain)
        const FloatType v = std::clamp<FloatType>(input_buffer[i] * gain, -32768.0f, 32767.0f);
        const SampleType le_sample = static_cast<SampleType>(v);
        UpdateLoudness(le_sample);
        m_stream_buffer[m_stream_wpos] = swapped ? (SampleType)Common::swap16((u16)le_sample) : le_sample;
        m_stream_wpos = (m_stream_wpos + 1) % stream_size;
    }
    m_samples_avail += nframes;
    if (m_samples_avail > stream_size) OnOverflow();
    return nframes;
}

u16 Microphone::ReadIntoBuffer(u8* ptr, u32 size)
{
    const u32 samples_per_read = GetBufferSizeSamples();
    const u32 bytes_per_read = samples_per_read * sizeof(SampleType);
    std::lock_guard lock(m_ring_lock);
    const u32 stream_size = GetStreamSize();
    u8* const begin = ptr;
    for (u8* const end = begin + size; ptr < end; ptr += bytes_per_read, size -= bytes_per_read)
    {
        if (size < bytes_per_read || m_samples_avail < samples_per_read || m_stream_buffer.empty()) break;
        SampleType* last_buffer = &m_stream_buffer[m_stream_rpos];
        std::memcpy(ptr, last_buffer, bytes_per_read);
        m_samples_avail -= samples_per_read;
        m_stream_rpos += samples_per_read;
        m_stream_rpos %= stream_size;
    }
    return static_cast<u16>(ptr - begin);
}

u16 Microphone::GetLoudnessLevel() const
{
    if (m_sampler.IsMuted() || IsMicrophoneMuted()) return 0;
    return m_loudness_level;
}

// Based on graphical cues on Monster Hunter 3, the level seems properly displayed with values
// between 0 and 0x3a00. (Dolphin's)
void Microphone::UpdateLoudness(const SampleType sample)
{
    // Based on MH3 graphical cues, let's use a 0x4000 window
    static const u32 WINDOW = 0x4000;
    static const FloatType UNIT = (m_loudness.DB_MAX - m_loudness.DB_MIN) / WINDOW;
    m_loudness.Update(sample);
    if (m_loudness.samples_count >= m_loudness.SAMPLES_NEEDED)
    {
        const FloatType amp_db = m_loudness.GetAmplitudeDb();
        m_loudness_level = static_cast<u16>(std::max<FloatType>(0, (amp_db - m_loudness.DB_MIN) / UNIT));
        m_loudness.Reset();
    }
}

bool Microphone::HasData(u32 sample_count) const
{
    std::lock_guard lock(m_ring_lock);
    return m_samples_avail >= sample_count;
}

Microphone::FloatType Microphone::ComputeGain(FloatType relative_db) const { return m_loudness.ComputeGain(relative_db); }

void Microphone::SetSamplingRate(u32 sampling_rate)
{
    StreamStop();
    StreamStart(sampling_rate);
}

u32 Microphone::GetBufferSizeSamples() const { return BUFF_SIZE_SAMPLES; }

const Microphone::FloatType Microphone::Loudness::DB_MIN = 20 * std::log10(FloatType(1) / MAX_AMPLITUDE);
const Microphone::FloatType Microphone::Loudness::DB_MAX = 20 * std::log10(FloatType(1));

void Microphone::Loudness::Update(const SampleType sample)
{
    ++samples_count;
    peak_min = std::min(sample, peak_min);
    peak_max = std::max(sample, peak_max);
}

Microphone::SampleType Microphone::Loudness::GetPeak() const
{
    return (SampleType)std::max(std::abs((int)peak_min), std::abs((int)peak_max));
}

Microphone::FloatType Microphone::Loudness::GetDecibel(FloatType value) { return 20 * std::log10(value); }
Microphone::FloatType Microphone::Loudness::GetAmplitude() const { return GetPeak() / MAX_AMPLITUDE; }
Microphone::FloatType Microphone::Loudness::GetAmplitudeDb() const { return GetDecibel(GetAmplitude()); }
Microphone::FloatType Microphone::Loudness::ComputeGain(FloatType db) { return std::pow(FloatType(10), db / 20); }

void Microphone::Loudness::Reset()
{
    samples_count = 0;
    peak_min = 0;
    peak_max = 0;
}
}   // namespace AudioCommon
