// SPDX-License-Identifier: GPL-3.0-or-later
// Where the Wii U's finished sound goes (cafe_sound.h): to the sink the family set, counted per device.
#include "cafe_sound.h"

#include <atomic>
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
}
