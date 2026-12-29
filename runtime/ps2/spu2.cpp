// SPDX-License-Identifier: GPL-3.0-or-later
// Written for RecompArch. See spu2.h.
#include "spu2.h"

#include <algorithm>
#include <cstring>

namespace iop
{
namespace
{
constexpr uint32_t WORDS = 1u << 20;
// Registers of a half, from its start. Places in the chip's memory take two: the high part first.
constexpr uint32_t R_LISTS = 0x180, R_MIX = 0x198, R_CONTROL = 0x19A, R_WATCH = 0x19C, R_ON = 0x1A0, R_OFF = 0x1A4, R_TO = 0x1A8, R_DATA = 0x1AC, R_AUTO = 0x1B0, R_PLACES = 0x1C0, R_ENDED = 0x340,
                   R_STATE = 0x344, R_VOLUMES = 0x760, R_TOLD = 0x7C2;
constexpr uint16_t C_ON = 0x8000, C_WATCH = 0x40;
int32_t Cut(int32_t v) { return std::clamp(v, -32768, 32767); }
void Half(uint32_t& v, bool low, uint16_t x) { v = low ? (v & 0xFFFF0000) | x : (v & 0xFFFF) | (uint32_t)x << 16; }
// A volume register: 15 bits with a sign, or (bit 15) one that slides to its end.
int32_t Volume(uint16_t v) { return v & 0x8000 ? (v & 0x2000 ? 0 : 0x7FFF) : (int16_t)(uint16_t)(v << 1); }
} // namespace

Spu2::Spu2() : memory_(WORDS) {}
void Spu2::Reset()
{
    core_[0] = {}, core_[1] = {}, told_ = 0;
    std::fill(memory_.begin(), memory_.end(), (uint16_t)0);
}

uint16_t Spu2::Read(uint32_t at)
{
    if (at == R_TOLD)
        return told_;
    const uint32_t c = at >= R_VOLUMES ? (at - R_VOLUMES) / 0x28 & 1 : at >> 10 & 1, r = at >= R_VOLUMES ? at : at & 0x3FE;
    Core& k = core_[c];
    if (r < R_LISTS)
    {
        const Voice& v = k.voice[(r >> 4) % 24];
        switch (r & 14)
        {
        case 0: case 2: return v.volume[r >> 1 & 1];
        case 4: return v.pitch;
        case 6: case 8: return v.adsr[(r & 14) == 8];
        case 10: return (uint16_t)v.level;
        default: return (uint16_t)(Volume(v.volume[r >> 1 & 1]) >> 1);
        }
    }
    if (r >= R_PLACES && r < R_PLACES + 24 * 12)
    {
        const Voice& v = k.voice[(r - R_PLACES) / 12];
        const uint32_t n = (r - R_PLACES) % 12 / 2, place = n < 2 ? v.start : n < 4 ? v.loop : v.next;
        return (uint16_t)(n & 1 ? place : place >> 16);
    }
    switch (r)
    {
    case R_ENDED: return (uint16_t)k.ended;
    case R_ENDED + 2: return (uint16_t)(k.ended >> 16);
    case R_STATE: return k.control & 0x30 ? 0x80 : 0; // the transfer is ready
    case R_CONTROL: return k.control;
    case R_TO: return (uint16_t)(k.to >> 16);
    case R_TO + 2: return (uint16_t)k.to;
    case R_DATA:
    {
        const uint16_t d = memory_[k.to & (WORDS - 1)];
        k.to = (k.to + 1) & (WORDS - 1);
        return d;
    }
    case R_AUTO: return k.automatic;
    }
    return k.registers[(at & 0x7FF) >> 1];
}
void Spu2::Write(uint32_t at, uint16_t x)
{
    const uint32_t c = at >= R_VOLUMES ? (at - R_VOLUMES) / 0x28 & 1 : at >> 10 & 1, r = at >= R_VOLUMES ? at : at & 0x3FE;
    Core& k = core_[c];
    k.registers[(at & 0x7FF) >> 1] = x;
    if (at >= R_VOLUMES && at < R_VOLUMES + 0x50)
    {
        if (const uint32_t n = (at - R_VOLUMES) % 0x28 / 2; n < 8)
            k.volume[n] = x;
        return;
    }
    if (at >= R_VOLUMES)
        return;
    if (r < R_LISTS)
    {
        Voice& v = k.voice[(r >> 4) % 24];
        switch (r & 14)
        {
        case 0: case 2: v.volume[r >> 1 & 1] = x; break;
        case 4: v.pitch = x & 0x3FFF; break;
        case 6: case 8: v.adsr[(r & 14) == 8] = x; break;
        case 10: v.level = x & 0x7FFF; break;
        }
        return;
    }
    if (r >= R_PLACES && r < R_PLACES + 24 * 12)
    {
        Voice& v = k.voice[(r - R_PLACES) / 12];
        const uint32_t n = (r - R_PLACES) % 12 / 2;
        Half(n < 2 ? v.start : n < 4 ? v.loop : v.next, n & 1, n & 1 ? x & 0xFFF8 : x & 0xF);
        v.loop_set = v.loop_set || n == 2 || n == 3;
        return;
    }
    if (r < R_LISTS + 24) // which voices: changed by the one before, are noise, are heard left (dry, echo), right
        return Half(k.on[(r - R_LISTS) / 4], !(r & 2), r & 2 ? x & 0xFF : x); // (here the low part comes first)
    switch (r)
    {
    case R_MIX: k.mix = x; break;
    case R_CONTROL:
        k.control = x;
        if (!(x & C_WATCH))
            told_ &= ~(4u << c);
        break;
    case R_WATCH: case R_WATCH + 2: Half(k.watch, r & 2, x); break;
    case R_ON: case R_ON + 2: case R_OFF: case R_OFF + 2:
        for (uint32_t n = 0; n < 16; n++)
            if (const uint32_t voice = (r & 2 ? 16 : 0) + n; (x >> n & 1) && voice < 24)
            {
                Voice& v = k.voice[voice];
                if (r >= R_OFF)
                {
                    v.phase = v.phase == Voice::OFF ? Voice::OFF : Voice::RELEASE, v.counter = 0;
                    continue;
                }
                v.phase = Voice::ATTACK, v.level = v.counter = 0, v.next = v.loop = v.start & (WORDS - 1), v.position = 0, v.old[0] = v.old[1] = 0, v.fresh = true, v.loop_set = false;
                k.ended &= ~(1u << voice);
            }
        break;
    case R_TO: case R_TO + 2: Half(k.to, r & 2, x); break;
    case R_DATA:
        memory_[k.to & (WORDS - 1)] = x;
        k.to = (k.to + 1) & (WORDS - 1);
        break;
    case R_AUTO:
        k.automatic = x;
        if (!x)
            k.stream.clear(), k.stream_at = 0;
        break;
    case R_ENDED: case R_ENDED + 2: k.ended = 0; break;
    }
}
void Spu2::Watch(uint32_t from, uint32_t words)
{
    for (int c = 0; c < 2; c++)
        if ((core_[c].control & C_WATCH) && (core_[c].watch - from & (WORDS - 1)) < words && !(told_ & 4 << c))
        {
            told_ |= (uint16_t)(4 << c);
            if (interrupt)
                interrupt();
        }
}
int64_t Spu2::Transfer(int c, uint8_t* ram, uint32_t address, uint32_t bytes, bool to_chip)
{
    Core& k = core_[c];
    constexpr uint32_t RAM = 2u << 20;
    const auto word = [&](uint32_t n) { return ram + ((address + n * 2) & (RAM - 2)); };
    const uint32_t words = bytes / 2;
    if (to_chip && (k.automatic & (1 << c)))
    { // it isn't put away but heard: 256 samples for the left, 256 for the right, and so on
        k.stream.erase(k.stream.begin(), k.stream.begin() + (ptrdiff_t)std::min(k.stream.size(), k.stream_at / 512 * 512));
        k.stream_at %= 512;
        if (k.stream.size() > 1u << 20)
            k.stream.clear(), k.stream_at = 0;
        const size_t before = k.stream.size();
        k.stream.resize(before + words);
        for (uint32_t n = 0; n < words; n++)
            std::memcpy(&k.stream[before + n], word(n), 2);
        // It is through when the chip has taken it, which is a block before it is heard.
        return std::max<int64_t>(CYCLES, ((int64_t)(k.stream.size() - k.stream_at) / 2 - 128) * CYCLES);
    }
    for (uint32_t n = 0; n < words; n++)
        if (uint16_t& m = memory_[(k.to + n) & (WORDS - 1)]; to_chip)
            std::memcpy(&m, word(n), 2);
        else
            std::memcpy(word(n), &m, 2);
    Watch(k.to & (WORDS - 1), words);
    k.to = (k.to + words) & (WORDS - 1);
    return std::max<int64_t>(64, (int64_t)bytes * 3 / 8);
}

// The next 28 samples: 16 bytes, how much they are packed, marks, then 4 bits each. A sample is what it says plus what the two before it foretell.
void Spu2::Block(int c, Voice& v)
{
    constexpr int32_t A[8] = {0, 60, 115, 98, 122, 0, 0, 0}, B[8] = {0, 0, -52, -55, -60, 0, 0, 0};
    const uint32_t at = v.next & (WORDS - 1) & ~7u;
    Watch(at, 8);
    const uint16_t head = memory_[at];
    const int shift = (head & 15) > 12 ? 9 : head & 15, way = head >> 4 & 7;
    v.samples[0] = v.fresh ? 0 : v.samples[28];
    for (int n = 0; n < 28; n++)
    {
        const int32_t d = (int16_t)(uint16_t)(memory_[at + 1 + (uint32_t)n / 4] >> n % 4 * 4 << 12) >> shift;
        const int32_t s = Cut(d + ((v.old[0] * A[way] + v.old[1] * B[way] + 32) >> 6));
        v.old[1] = v.old[0], v.old[0] = s, v.samples[n + 1] = (int16_t)s;
    }
    if ((head & 0x400) && !v.loop_set) // here it goes back to
        v.loop = at;
    v.next = (at + 8) & (WORDS - 1);
    if (head & 0x100) // the last one
    {
        core_[c].ended |= 1u << (&v - core_[c].voice);
        v.next = v.loop & (WORDS - 1);
        if (!(head & 0x200))
            v.phase = Voice::OFF, v.level = 0;
    }
    v.fresh = false;
}
void Spu2::Envelope(Voice& v)
{
    uint32_t rate = 0;
    bool falls = false, bends = false;
    switch (v.phase)
    {
    case Voice::OFF: return;
    case Voice::ATTACK: rate = v.adsr[0] >> 8 & 0x7F, bends = v.adsr[0] >> 15; break;
    case Voice::DECAY: rate = (v.adsr[0] >> 4 & 15) << 2, falls = bends = true; break;
    case Voice::SUSTAIN: rate = v.adsr[1] >> 6 & 0x7F, falls = v.adsr[1] >> 14 & 1, bends = v.adsr[1] >> 15; break;
    case Voice::RELEASE: rate = (v.adsr[1] & 31) << 2, falls = true, bends = v.adsr[1] >> 5 & 1; break;
    }
    if (rate == 0x7F) // never
        return;
    const int shift = (int)rate >> 2;
    int32_t step = falls ? (int32_t)(rate & 3) - 8 : 7 - (int32_t)(rate & 3), wait = 0x8000 >> std::max(0, shift - 11);
    step *= 1 << std::max(0, 11 - shift);
    if (bends && !falls && v.level > 0x6000)
        shift < 10 ? step /= 4 : shift >= 11 ? wait /= 4 : (step /= 2, wait /= 2);
    if (bends && falls)
        step = step * v.level >> 15;
    v.counter += std::max(wait, 1);
    if (!(v.counter & 0x8000))
        return;
    v.counter = 0;
    v.level = std::clamp(v.level + step, 0, 0x7FFF);
    if (v.phase == Voice::ATTACK && v.level == 0x7FFF)
        v.phase = Voice::DECAY; // (and on at once, when it is to stay up there)
    if (v.phase == Voice::DECAY && v.level <= ((v.adsr[0] & 15) + 1) * 0x800)
        v.phase = Voice::SUSTAIN;
    else if (v.phase == Voice::RELEASE && !v.level)
        v.phase = Voice::OFF;
}
void Spu2::Pair(int32_t* left, int32_t* right)
{
    noise_ = noise_ << 1 | ((noise_ >> 15 ^ noise_ >> 12 ^ noise_ >> 11 ^ noise_ >> 10 ^ 1) & 1);
    int32_t other[2]{};
    for (int c = 0; c < 2; c++)
    {
        Core& k = core_[c];
        int32_t dry[2]{}, before = 0;
        for (int n = 0; n < 24; n++)
        {
            Voice& v = k.voice[n];
            if (v.phase == Voice::OFF)
            {
                before = 0;
                continue;
            }
            if (v.fresh)
                Block(c, v);
            const int32_t part = (int32_t)(v.position & 0xFFF), at = (int32_t)(v.position >> 12);
            int32_t s = (k.on[1] >> n & 1) ? (int16_t)noise_ : v.samples[at] + ((v.samples[at + 1] - v.samples[at]) * part >> 12);
            s = s * v.level >> 15;
            if (k.on[2] >> n & 1)
                dry[0] += s * Volume(v.volume[0]) >> 15;
            if (k.on[4] >> n & 1)
                dry[1] += s * Volume(v.volume[1]) >> 15;
            uint32_t step = v.pitch;
            if (n && (k.on[0] >> n & 1)) // its speed follows the voice before it
                step = (uint32_t)std::clamp<int32_t>((int32_t)step * (before + 0x8000) >> 15, 0, 0x3FFF);
            before = s;
            Envelope(v);
            v.position += std::min(step, 0x4000u);
            while (v.position >= 28u << 12 && v.phase != Voice::OFF)
                v.position -= 28 << 12, Block(c, v);
            v.position = v.phase == Voice::OFF ? 0 : v.position;
        }
        int32_t sum[2]{};
        for (int s = 0; s < 2; s++)
        {
            if (k.mix >> (11 - s) & 1)
                sum[s] += Cut(dry[s]);
            if ((k.automatic & (1 << c)) && k.stream_at + 256 < k.stream.size() && (k.mix >> (7 - s) & 1))
                sum[s] += k.stream[k.stream_at + (size_t)s * 256] * Volume(k.volume[6 + s]) >> 15;
            if (c == 1 && (k.mix >> (3 - s) & 1))
                sum[s] += other[s] * Volume(k.volume[4 + s]) >> 15;
            other[s] = k.control & C_ON ? Cut(Cut(sum[s]) * Volume(k.volume[s]) >> 15) : 0;
        }
        if (k.stream_at + 256 < k.stream.size() && ++k.stream_at % 512 == 256)
            k.stream_at += 256; // (the right side's part)
    }
    *left = other[0], *right = other[1];
}
void Spu2::Run(int64_t cycles)
{
    for (; played_ + CYCLES <= cycles; played_ += CYCLES)
    {
        int32_t l = 0, r = 0;
        Pair(&l, &r), worked_out++;
        if (out.size() < 1u << 18)
            out.push_back((int16_t)l), out.push_back((int16_t)r);
    }
}
void Spu2::Skip(int64_t cycles) { played_ += std::max<int64_t>(0, (cycles - played_) / CYCLES) * CYCLES; }
} // namespace iop
