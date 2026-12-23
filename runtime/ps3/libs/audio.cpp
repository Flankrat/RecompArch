// SPDX-License-Identifier: GPL-3.0-or-later
// The library cellAudio: a program opens a port, a ring of blocks of 256 samples per channel (floats, 48,000 a
// second), and fills the block after the one being played. The console plays block after block, tells
// where it is and sends an event for each. All of that happens at fixed guest times; what is played goes to
// lv2::Options::sound as left and right. Structures from PSL1GHT's audio/audio.h (MIT); the error numbers aren't in it (unsettled).
#include "../lv2/lv2.h"

#include <algorithm>

namespace ps3::lv2
{
namespace
{
constexpr uint32_t kSamples = 256, kRate = 48000;
constexpr uint32_t kFirstPort = 0xE0000000, kPortSpace = 0x100000; // where the rings lie: 8 channels, 32 blocks take 256 KiB
constexpr uint32_t kReady = 1, kRunning = 2, kClosed = 0x1010;
constexpr uint32_t kIndexPlace = 0xF0000; // in each port's space: the number of the block being played, 64 bits

struct Port
{
    uint32_t status = kClosed, channels = 0, blocks = 0;
    float level = 1;
    uint64_t block = 0;
    uint32_t base = 0;
};
Port s_ports[8];
bool s_started = false;
std::vector<uint64_t> s_queues; // keys of the event queues that want to know
uint64_t s_first = 0, s_blocks = 0; // when the clock of blocks started, and how many have gone by

float ReadFloat(uint32_t at) { return std::bit_cast<float>(Read<uint32_t>(at)); }
uint64_t BlockTime(uint64_t n) { return s_first + n / kRate * (uint64_t(kSamples) * kUnitsPerSecond) + n % kRate * kSamples * kUnitsPerSecond / kRate; }

void NextBlock()
{
    if (!s_started) return;
    float out[2 * kSamples] = {};
    bool playing = false;
    for (Port& p : s_ports)
    {
        if (p.status != kRunning) continue;
        playing = true;
        p.block = (p.block + 1) % p.blocks;
        Write<uint64_t>(p.base + kIndexPlace, p.block);
        const uint32_t from = p.base + uint32_t(p.block) * p.channels * kSamples * 4;
        for (uint32_t k = 0; k < kSamples; k++)
        {
            float v[8] = {};
            for (uint32_t c = 0; c < p.channels; c++) v[c] = ReadFloat(from + 4 * (k * p.channels + c));
            // eight: front left and right, centre, bass, back left and right, side left and right (the order is unsettled)
            constexpr float beside = 0.70710678f;
            const float both = p.channels == 8 ? v[2] * beside + v[3] * beside : 0;
            out[2 * k] += p.level * (v[0] + both + (v[4] + v[6]) * beside);
            out[2 * k + 1] += p.level * (v[1] + both + (v[5] + v[7]) * beside);
        }
        std::memset(g_memory + from, 0, p.channels * kSamples * 4); // a program that is late gives silence, not the same block again
    }
    if (playing)
    {
        for (float& v : out) v = v > 1 ? 1.0f : v < -1 ? -1.0f : v == v ? v : 0.0f;
        if (g_options.sound) g_options.sound(out, kSamples);
        for (uint64_t key : s_queues)
            if (const uint32_t q = QueueWithKey(key)) SendEvent(q, 0, 0, 0, 0); // (what the event says is unsettled; a full queue loses it)
    }
    At(BlockTime(++s_blocks), NextBlock);
}

uint32_t Init()
{
    if (s_started) return kBusy;
    s_started = true;
    s_first = Now();
    s_blocks = 1;
    At(BlockTime(1), NextBlock);
    return kOk;
}
uint32_t Quit()
{
    if (!s_started) return kInvalid;
    s_started = false;
    for (Port& p : s_ports) p.status = kClosed;
    return kOk;
}
uint32_t Open(uint32_t wish, uint32_t answer)
{
    if (!s_started || !Memory_Usable(wish, 28)) return kInvalid;
    const uint64_t channels = Read<uint64_t>(wish), blocks = Read<uint64_t>(wish + 8), attributes = Read<uint64_t>(wish + 16);
    if ((channels != 2 && channels != 8) || (blocks != 8 && blocks != 16 && blocks != 32)) return kInvalid;
    for (uint32_t k = 0; k < 8; k++)
    {
        Port& p = s_ports[k];
        if (p.status != kClosed) continue;
        const uint32_t base = kFirstPort + k * kPortSpace;
        if (!Memory_Take(base, kPortSpace)) return kNoMemory;
        std::memset(g_memory + base, 0, kPortSpace);
        p = { kReady, uint32_t(channels), uint32_t(blocks), attributes & 0x1000 ? ReadFloat(wish + 24) : 1.0f, 0, base };
        Write<uint32_t>(answer, k);
        return kOk;
    }
    return kNoMemory;
}
Port* Get(uint32_t port) { return s_started && port < 8 && s_ports[port].status != kClosed ? &s_ports[port] : nullptr; }
uint32_t Start(uint32_t port)
{
    Port* const p = Get(port);
    if (!p) return kInvalid;
    p->status = kRunning;
    return kOk;
}
uint32_t Stop(uint32_t port)
{
    Port* const p = Get(port);
    if (!p) return kInvalid;
    p->status = kReady;
    return kOk;
}
uint32_t Close(uint32_t port)
{
    Port* const p = Get(port);
    if (!p) return kInvalid;
    p->status = kClosed;
    return kOk;
}
uint32_t Config(uint32_t port, uint32_t at)
{
    if (port >= 8 || !Memory_Usable(at, 32)) return kInvalid;
    const Port& p = s_ports[port];
    Write<uint32_t>(at, p.base + kIndexPlace);
    Write<uint32_t>(at + 4, p.status);
    Write<uint64_t>(at + 8, p.channels);
    Write<uint64_t>(at + 16, p.blocks);
    Write<uint32_t>(at + 24, p.channels * p.blocks * kSamples * 4);
    Write<uint32_t>(at + 28, p.base);
    return kOk;
}
uint32_t CreateQueue(uint32_t answer, uint32_t key_answer)
{
    if (!Memory_Usable(answer, 4) || !Memory_Usable(key_answer, 8)) return kInvalid;
    uint64_t key = 0x5265636F6D700000ull; // (ours: "Recomp")
    while (QueueWithKey(key)) key++;
    Write<uint32_t>(answer, NewQueue(key, 32));
    Write<uint64_t>(key_answer, key);
    return kOk;
}
uint32_t SetQueue(uint64_t key)
{
    if (!QueueWithKey(key)) return kInvalid;
    if (std::find(s_queues.begin(), s_queues.end(), key) == s_queues.end()) s_queues.push_back(key);
    return kOk;
}
uint32_t RemoveQueue(uint64_t key) { return std::erase(s_queues, key) ? kOk : kInvalid; }
} // namespace

void Audio_Start()
{
    AddLibrary({ { "cellAudio", 0x0B168F92, LV2_CALL(Init) }, { "cellAudio", 0xCA5AC370, LV2_CALL(Quit) }, { "cellAudio", 0xCD7BC431, LV2_CALL(Open) },
                 { "cellAudio", 0x89BE28F2, LV2_CALL(Start) }, { "cellAudio", 0x5B1E2C73, LV2_CALL(Stop) }, { "cellAudio", 0x4129FE2D, LV2_CALL(Close) },
                 { "cellAudio", 0x74A66AF0, LV2_CALL(Config) }, { "cellAudio", 0x04AF134E, LV2_CALL(CreateQueue) },
                 { "cellAudio", 0x377E0CD9, LV2_CALL(SetQueue) }, { "cellAudio", 0xFF3626FD, LV2_CALL(RemoveQueue) } });
}
} // namespace ps3::lv2
