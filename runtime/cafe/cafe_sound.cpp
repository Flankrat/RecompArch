// SPDX-License-Identifier: GPL-3.0-or-later
// Where the Wii U's finished sound goes (cafe_sound.h): to the sink the family set, counted per device; and the GamePad's
// sound mixed into the television's.
#include "cafe_sound.h"

#include <algorithm>
#include <cmath>
#include <mutex>

namespace cafe
{
namespace
{
std::mutex s_lock;                          // (the sink is set by the family's thread, used by the AX library's)
SoundSink s_sink;
std::atomic<uint64_t> s_frames[2]{ 0, 0 };
}

void SetSoundSink(SoundSink sink)
{
    std::lock_guard lock(s_lock);
    s_sink = std::move(sink);
    for (auto& count : s_frames) count = 0;
}

void SoundOut(int device, const int16_t* samples, uint32_t frames, uint32_t channels)
{
    if (device < 0 || device > 1 || !frames || !channels) return;
    s_frames[device] += frames;
    std::lock_guard lock(s_lock);
    if (s_sink) s_sink(device, samples, frames, channels);
}

uint64_t SoundFrames(int device) { return device >= 0 && device <= 1 ? s_frames[device].load() : 0; }

PadSound PadSoundFrom(const std::string& setting)
{
    return setting == "off" ? PadSound::Off : setting == "mix" ? PadSound::Mixed : PadSound::Automatic;
}

// Is the GamePad's sound the television's again? With T and P the two, (T*P)^2 / (T*T * P*P) is 1 when one is the other at any
// loudness and near 0 when they have nothing in common. Measured in bought games: 1.00 for a plain copy, mostly over 0.9 (rarely down
// to 0.45) where the same sounds are mixed a little differently, under 0.2 for a sound of its own. Between the limits it stays as it
// was, so that nothing flutters.
void SoundMixer::Compare(const int16_t* pad, uint32_t frames, uint32_t channels)
{
    constexpr double kMemory = 48000 * 0.25;       // the past counts for about a quarter of a second
    constexpr uint32_t kEnough = 48000 / 10;       // no answer before a tenth of a second was heard
    constexpr double kSilence = 32.0 * 32.0;       // (a copy fading out ends in rounding, which is like nothing)
    constexpr double kCopy = 0.8, kOwn = 0.3;
    double tt = 0, pp = 0, tp = 0, ttMono = 0, ppMono = 0, tpMono = 0;
    for (uint32_t i = 0; i < frames; i++)
    {
        const double tl = m_television[i * m_channels], tr = m_television[i * m_channels + (m_channels > 1)];
        const double pl = pad[i * channels], pr = pad[i * channels + (channels > 1)];
        tt += tl * tl + tr * tr;
        pp += pl * pl + pr * pr;
        tp += tl * pl + tr * pr;
        ttMono += (tl + tr) * (tl + tr);
        ppMono += (pl + pr) * (pl + pr);
        tpMono += (tl + tr) * (pl + pr);
    }
    if (pp < kSilence * 2 * frames) return;        // nothing to compare: what was found stays
    const double fade = std::exp(-(double)frames / kMemory);
    const auto take = [fade](double& sum, double now) { sum = sum * fade + now; };
    take(m_tt, tt);
    take(m_pp, pp);
    take(m_tp, tp);
    take(m_ttMono, ttMono);
    take(m_ppMono, ppMono);
    take(m_tpMono, tpMono);
    m_heard = std::min(m_heard + frames, kEnough);
    if (m_heard < kEnough) return;
    const auto alike = [](double a, double b, double both) { return a > 0 && b > 0 ? both * both / (a * b) : 0.0; };
    const double most = std::max(alike(m_tt, m_pp, m_tp), alike(m_ttMono, m_ppMono, m_tpMono));
    if (most > kCopy) m_own = false;
    else if (most < kOwn) m_own = true;
}

void SoundMixer::Take(int device, const int16_t* samples, uint32_t frames, uint32_t channels, const SoundSink& out)
{
    const auto goOn = [&] {
        if (m_frames) out(kTelevision, m_television.data(), m_frames, m_channels);
        m_frames = 0;
    };
    if (device == kTelevision)
    {
        goOn();                                    // (no GamePad's block came for the last one: it isn't lost)
        m_television.assign(samples, samples + (size_t)frames * channels);
        m_frames = frames;
        m_channels = channels;
        return;
    }
    if (device != kGamePad || !m_frames) return;   // (the television's sound keeps the time)
    if (frames == m_frames)
    {
        Compare(samples, frames, channels);
        const PadSound how = m_how;
        const float wanted = how == PadSound::Mixed || (how == PadSound::Automatic && m_own) ? kPadLoudness : 0;
        constexpr float kStep = kPadLoudness / (48000 / 50);       // from nothing to all in 20 ms: no click
        const auto add = [](int16_t& sample, float more) { sample = (int16_t)std::lround(std::clamp(sample + more, -32768.0f, 32767.0f)); };
        if (wanted > 0 || m_loudness > 0)
            for (uint32_t i = 0; i < frames; i++)
            {
                m_loudness = m_loudness < wanted ? std::min(m_loudness + kStep, wanted) : std::max(m_loudness - kStep, wanted);
                const float left = samples[i * channels] * m_loudness, right = samples[i * channels + (channels > 1)] * m_loudness;
                int16_t* const to = &m_television[(size_t)i * m_channels];
                if (m_channels == 1) add(to[0], (left + right) / 2);
                else
                {
                    add(to[0], left);
                    add(to[1], right);
                }
            }
    }
    goOn();
}
}
