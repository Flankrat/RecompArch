// SPDX-License-Identifier: GPL-2.0-or-later
// From Dolphin (Source/Core/AudioCommon/Microphone.h, Copyright 2025 Dolphin Emulator Project):
// the recording side of the emulated USB microphones (Wii Speak, Logitech USB Microphone). Dolphin
// records with cubeb; here the computer's microphone comes through audio/mic_in.h (SDL3 /
// AAudio), the rest kept as Dolphin's.
#pragma once

#include "usb_compat.h"

#include <atomic>
#include <limits>
#include <memory>
#include <mutex>
#include <string>
#include <type_traits>
#include <vector>

struct MicIn;

namespace AudioCommon
{
class MicrophoneState
{
public:
    virtual ~MicrophoneState() = default;
    virtual bool IsSampleOn() const = 0;
    virtual bool IsMuted() const = 0;
    virtual u32 GetDefaultSamplingRate() const = 0;
};

class Microphone
{
public:
    using FloatType = float;
    using SampleType = s16;
    using UnsignedSampleType = std::make_unsigned_t<SampleType>;

    Microphone(const MicrophoneState& sampler, std::string worker_name);
    virtual ~Microphone();

    void Initialize();
    bool HasData(u32 sample_count) const;
    u16 ReadIntoBuffer(u8* ptr, u32 size);
    u16 GetLoudnessLevel() const;
    FloatType ComputeGain(FloatType relative_db) const;
    void SetSamplingRate(u32 sampling_rate);

protected:
    // sic. can be 16, 32 or 64 on GameCube
    static constexpr u32 BUFF_SIZE_SAMPLES = 32;
    u32 m_samples_avail = 0;

private:
    // (Dolphin's cubeb ones: the device's ID and the stream's name aren't used here, the
    // computer's default microphone records)
    virtual std::string GetInputDeviceId() const = 0;
    virtual std::string GetCubebStreamName() const = 0;
    virtual s16 GetVolumeModifier() const = 0;
    virtual bool AreSamplesByteSwapped() const = 0;
    virtual void OnOverflow();

    static void Recorded(void* user, const int16_t* samples, size_t count);
    long DataCallback(const SampleType* input_buffer, long nframes);
    virtual bool IsMicrophoneMuted() const = 0;
    void UpdateLoudness(SampleType sample);
    void StreamInit();
    void StreamTerminate();
    void StreamStart(u32 sampling_rate);
    void StreamStop();
    virtual u32 GetBufferSizeSamples() const;
    virtual u32 GetStreamSize() const = 0;

    std::vector<SampleType> m_stream_buffer{};
    u32 m_stream_wpos = 0;
    u32 m_stream_rpos = 0;

    // TODO: Find how this level is calculated on real hardware
    std::atomic<u16> m_loudness_level = 0;
    struct Loudness
    {
        void Update(SampleType sample);
        SampleType GetPeak() const;
        static FloatType GetDecibel(FloatType value);
        FloatType GetAmplitude() const;
        FloatType GetAmplitudeDb() const;
        static FloatType ComputeGain(FloatType db);
        void Reset();

        // Samples used to compute the loudness level (arbitrarily chosen)
        static constexpr u16 SAMPLES_NEEDED = 128;
        static_assert((SAMPLES_NEEDED % BUFF_SIZE_SAMPLES) == 0);
        static constexpr FloatType MAX_AMPLITUDE = UnsignedSampleType{ std::numeric_limits<UnsignedSampleType>::max() / 2 };
        static const FloatType DB_MIN;
        static const FloatType DB_MAX;

        u16 samples_count = 0;
        SampleType peak_min = 0;
        SampleType peak_max = 0;
    };
    Loudness m_loudness;

    mutable std::mutex m_ring_lock;
    const MicrophoneState& m_sampler;
    MicIn* m_in = nullptr;   // (the computer's microphone while recording)
};
}   // namespace AudioCommon
