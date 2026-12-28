// SPDX-License-Identifier: GPL-3.0-or-later
// dc_voice.cpp: the sound chip's 64 voices (stage S3; dc_aica.h): 16-bit, 8-bit and 4-bit ADPCM waves from sound
// memory, loops, pitch, envelopes, the low-frequency oscillator, volume and pan, mixed into 44,100 stereo samples a second, with the disc's music.
//
// Written new; what the chip does, the envelope times and the oscillator's speeds and depths are from MAME a9ce991f,
// src/devices/sound/aica.cpp. Its terms, for the two tables of times and the ones of the oscillator that stand here:
//   license:BSD-3-Clause, copyright-holders: ElSemi, Deunan Knute, R. Belmont, thanks-to: kingshriek
//   Redistribution and use in source and binary forms, with or without modification, are permitted provided that the
//   following conditions are met: 1. Redistributions of source code must retain the above copyright notice, this list of
//   conditions and the following disclaimer. 2. Redistributions in binary form must reproduce the above copyright notice,
//   this list of conditions and the following disclaimer in the documentation and/or other materials provided with the
//   distribution. 3. Neither the name of the copyright holder nor the names of its contributors may be used to endorse or
//   promote products derived from this software without specific prior written permission.
//   THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS "AS IS" AND ANY EXPRESS OR IMPLIED WARRANTIES,
//   INCLUDING, BUT NOT LIMITED TO, THE IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE ARE
//   DISCLAIMED. IN NO EVENT SHALL THE COPYRIGHT HOLDER OR CONTRIBUTORS BE LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL,
//   SPECIAL, EXEMPLARY, OR CONSEQUENTIAL DAMAGES (INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS OR
//   SERVICES; LOSS OF USE, DATA, OR PROFITS; OR BUSINESS INTERRUPTION) HOWEVER CAUSED AND ON ANY THEORY OF LIABILITY,
//   WHETHER IN CONTRACT, STRICT LIABILITY, OR TORT (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY OUT OF THE USE
//   OF THIS SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.
//
// Voice n's registers begin at n * 80 (hex), one in every 32-bit word. As far as they are used here:
//   00  0-6 start address 16-22, 7-8 kind (0: 16 bits, 1: 8 bits, 2: ADPCM, 3: ADPCM that keeps its state over a loop),
//       9 loops, 10 noise, 14 key on, 15 "now": every voice's bit 14 takes effect
//   04  start address 0-15       08  loop start      0C  end (both in samples; an end of 0 is 65,536)
//   10  0-4 attack, 6-10 first decay, 11-15 second decay
//   14  0-4 release, 5-9 the level where the second decay begins, 10-13 how much the pitch speeds the envelope up
//       (15: not at all), 14 the first decay waits for the loop start
//   18  0-9 pitch, 11-14 octave (signed): 1024 + pitch steps of 1/1024 sample at octave 0
//   1C  0-2 depth and 3-4 shape on the volume, 5-7 depth and 8-9 shape on the pitch, 10-14 speed
//   24  0-4 pan, 8-11 volume     28  8-15 attenuation, steps of 3/8 dB
// All attenuations are kept in steps of 3/32 dB (the envelope's own), so they are added, not multiplied.
//
// Not done: noise, the filter (2C-44 and 28 bits 0-5), the effects program and what is sent to it (20; stage S5), and the
// 18-bit output (2800 bit 8: the host takes 16 bits).
// Choices of ours: one voice at full volume in the middle is the full 16 bits on both sides (MAME says itself that it
// isn't sure of the scale; its own is half as loud); the oscillator turns at the speed its table says at all 32 speeds (MAME
// rounds its step to 1/65536 of a turn, so its eight slowest stand still); the first decay begins as soon as the attack is over, also when its rate is 0 (MAME stays
// in "attack" then); a wave without a loop that has ended counts as released, so it can be started again.
#include "dreamcast/dc_aica.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace
{
constexpr int FRACTION = 18;                        // of a position: enough for the lowest octave
constexpr int32_t LEVEL_ONE = 1 << 16, LOUDEST = 0x3FF * LEVEL_ONE, BEGIN = 0x17F * LEVEL_ONE;
enum : uint8_t { ATTACK, DECAY1, DECAY2, RELEASE };

// From nothing to the loudest and back, in milliseconds, by rate (0 and 1: never)
constexpr double kAttack[64] = {0, 0, 8100, 6900, 6000, 4800, 4000, 3400, 3000, 2400, 2000, 1700, 1500, 1200, 1000, 860, 760, 600, 500, 430, 380, 300,
    250, 220, 190, 150, 130, 110, 95, 76, 63, 55, 47, 38, 31, 27, 24, 19, 15, 13, 12, 9.4, 7.9, 6.8, 6.0, 4.7, 3.8, 3.4, 3.0, 2.4, 2.0, 1.8, 1.6, 1.3,
    1.1, 0.93, 0.85, 0.65, 0.53, 0.44, 0.40, 0.35, 0, 0};       // (the last two: at once)
constexpr double kDecay[64] = {0, 0, 118200, 101300, 88600, 70900, 59100, 50700, 44300, 35500, 29600, 25300, 22200, 17700, 14800, 12700, 11100, 8900,
    7400, 6300, 5500, 4400, 3700, 3200, 2800, 2200, 1800, 1600, 1400, 1100, 920, 790, 690, 550, 460, 390, 340, 270, 230, 200, 170, 140, 110, 98, 85, 68,
    57, 49, 43, 34, 28, 25, 22, 18, 14, 12, 11, 8.5, 7.1, 6.1, 5.4, 4.3, 3.6, 3.1};
constexpr double kSpeed[32] = {0.17, 0.19, 0.23, 0.27, 0.34, 0.39, 0.45, 0.55, 0.68, 0.78, 0.92, 1.10, 1.39, 1.60, 1.87, 2.27, 2.87, 3.31, 3.92, 4.79,
    6.15, 7.18, 8.60, 10.8, 14.4, 17.2, 21.5, 28.7, 43.1, 57.4, 86.1, 172.3};   // of the oscillator, in Hz
constexpr double kCents[8] = {0, 7, 13.5, 27, 55, 112, 230, 494};               // its depth on the pitch

struct Tables
{
    int32_t gain[1024];                             // 32768 * 10 ^ (-3/32 dB * i / 20)
    int32_t attack[64], decay[64];                  // steps of the level a sample
    uint32_t speed[32];                             // steps of the oscillator's 2^32 a sample
    uint32_t bend[8][256];                          // 65536 * 2 ^ (cents / 1200)
    uint8_t noise[256];
    Tables()
    {
        for (int i = 0; i < 1024; i++) gain[i] = int32_t(std::lround(32768 * std::pow(10.0, -3.0 * i / 32 / 20)));
        const auto rate = [](double ms) { return ms == 0 ? 0 : int32_t(1023 * 1000.0 / (44100 * ms) * LEVEL_ONE); };
        for (int i = 0; i < 64; i++) attack[i] = i >= 62 ? 1024 * LEVEL_ONE : rate(kAttack[i]), decay[i] = rate(kDecay[i]);
        for (int i = 0; i < 32; i++) speed[i] = uint32_t(kSpeed[i] * 4294967296.0 / 44100);
        for (int d = 0; d < 8; d++)
            for (int i = 0; i < 256; i++) bend[d][i] = uint32_t(std::lround(65536 * std::pow(2.0, kCents[d] * (i - 128) / 128 / 1200)));
        uint32_t x = 1;
        for (uint8_t& n : noise) x = x * 1103515245 + 12345, n = uint8_t(x >> 16);      // (any will do, but the same every time)
    }
};
const Tables& T()
{
    static const Tables tables;
    return tables;
}

// The oscillator's shapes: how much quieter (0 to 255) and where the pitch goes (-128 to 127)
int Quieter(uint32_t shape, uint32_t i)
{
    switch (shape)
    {
    case 0: return int(255 - i);
    case 1: return i < 128 ? 255 : 0;
    case 2: return int(i < 128 ? 255 - i * 2 : i * 2 - 256);
    default: return T().noise[i];
    }
}
int Bend(uint32_t shape, uint32_t at)
{
    const int i = int(at);
    switch (shape)
    {
    case 0: return i < 128 ? i : i - 256;
    case 1: return i < 128 ? 127 : -128;
    case 2: return i < 64 ? i * 2 : i < 128 ? 255 - i * 2 : i < 192 ? 256 - i * 2 : i * 2 - 511;
    default: return std::clamp(128 - int(T().noise[i]), -128, 127);
    }
}
}

// ---- the wave
int DcAica::Wave(DcVoice& v, const uint32_t* r, uint32_t i)
{
    const uint32_t start = (r[0] & 0x7F) << 16 | (r[1] & 0xFFFF), kind = r[0] >> 7 & 3;
    if (kind == 0)
    {
        const uint32_t a = ((start & ~1u) + i * 2) & 0x1FFFFE;
        return int16_t(ram[a] | ram[a + 1] << 8);
    }
    if (kind == 1) return int8_t(ram[(start + i) & 0x1FFFFF]) * 256;
    // ADPCM, the lower half of a byte first: each four bits move the last sample by 1, 3 .. 15 eighths of a step that
    // grows and shrinks with them
    static constexpr int kGrow[8] = {230, 230, 230, 230, 307, 409, 512, 614};
    if (i == (r[2] & 0xFFFF) && !v.looped) v.loop_wave = v.wave, v.loop_step = v.step;      // what the loop goes on from
    const int bits = ram[(start + i / 2) & 0x1FFFFF] >> (i & 1) * 4 & 15;
    const int move = std::min(v.step * ((bits & 7) * 2 + 1) / 8, 0x7FFF);
    v.wave = std::clamp(bits & 8 ? v.wave - move : v.wave + move, -32768, 32767);
    v.step = std::clamp(v.step * kGrow[bits & 7] >> 8, 0x7F, 0x6000);
    return v.wave;
}

// The sample behind the one at v.at
void DcAica::Ahead(DcVoice& v, const uint32_t* r)
{
    const uint32_t kind = r[0] >> 7 & 3, loop = r[2] & 0xFFFF;
    // (the position has 16 bits, so an end of 0 is reached after 65,536 samples: KallistiOS's largest streams have it)
    const uint32_t last = kind == 3 ? ((r[3] & 0xFFFF) + 3) & ~3u : r[3] & 0xFFFF, end = last ? last : 0x10000;
    uint32_t i = v.at + 1;
    if (r[0] & 0x200)
    {
        if (i >= end)
        {
            i = loop, v.turns = true;
            if (kind == 2) v.wave = v.loop_wave, v.step = v.loop_step;
            v.looped = true;
        }
    }
    else if (i >= end && i >= loop)
    {
        v.over = true, v.next_at = i;               // (the last sample is held until its time is over)
        return;
    }
    v.next_at = i;
    v.next = Wave(v, r, i);
}

void DcAica::KeysNow()
{
    for (uint32_t n = 0; n < 64; n++)
    {
        const uint32_t* r = &regs[n * 0x20];
        DcVoice& v = voice[n];
        if (!(r[0] & 0x4000)) { v.state = RELEASE; continue; }
        if (v.state != RELEASE) continue;           // (it is held already)
        const uint32_t phase = v.phase;
        v = DcVoice{};
        v.on = true, v.state = ATTACK, v.level = BEGIN, v.phase = phase;
        v.now = Wave(v, r, 0);
        Ahead(v, r);
    }
}

// ---- one sample of all voices
void DcAica::Voices()
{
    int32_t left = 0, right = 0;
    const Tables& t = T();
    const bool mono = Reg(0x2800) & 0x8000;
    // a sample to both sides, `down` steps quieter, with the volume and the pan of its register (a voice's 24, or 2040 and 2044)
    const auto send = [&](int32_t s, uint32_t down, uint32_t reg) {
        const uint32_t loud = reg >> 8 & 15, pan = mono ? 0 : reg & 31, aside = (pan & 15) * 32;
        if (!loud) return;
        down += (15 - loud) * 32;
        const auto side = [&](bool quieter) {
            const uint32_t d = down + (quieter ? aside : 0);
            return (quieter && (pan & 15) == 15) || d > 1023 ? 0 : s * t.gain[d] >> 15;
        };
        left += side(!(pan & 16)), right += side(pan & 16);
    };
    for (uint32_t n = 0; n < 2; n++)
        if (disc_music[n]) send(disc_music[n], 0, Reg(0x2040 + n * 4));
    for (uint32_t n = 0; n < 64; n++)
    {
        DcVoice& v = voice[n];
        if (!v.on) continue;
        uint32_t* r = &regs[n * 0x20];
        // the envelope
        const uint32_t faster = r[5] >> 10 & 15, pitch = r[6] & 0x3FF;
        const int octave = int((r[6] >> 11 & 15) ^ 8) - 8;
        const int more = faster == 15 ? 0 : octave + int(faster) * 2 + int(pitch >> 9);
        const auto rate = [&](uint32_t value) { return std::clamp(int(value & 31) * 2 + more, 0, 63); };
        bool rising = false;
        switch (v.state)
        {
        case ATTACK:
            v.level += t.attack[rate(r[4])];
            rising = v.level < LOUDEST;
            if (!rising)
            {
                v.level = LOUDEST;
                if (!(r[5] & 0x4000) || v.at >= (r[2] & 0xFFFF)) v.state = DECAY1;
            }
            break;
        case DECAY1:
            v.level = std::max(v.level - t.decay[rate(r[4] >> 6)], 0);
            if (uint32_t(v.level >> 21) <= 31 - (r[5] >> 5 & 31)) v.state = DECAY2;
            break;
        case DECAY2:
            if (r[4] >> 11 & 31) v.level = std::max(v.level - t.decay[rate(r[4] >> 11)], 0);
            break;
        default:
            v.level = std::max(v.level - t.decay[rate(r[5])], 0);
            if (!v.level) v.on = false, v.ended = true;
            break;
        }
        // the oscillator
        const uint32_t lfo = r[7];
        v.phase += t.speed[lfo >> 10 & 31];
        const uint32_t turn = v.phase >> 24;
        // its sound
        if (v.on && !(r[0] & 0x400))
        {
            int32_t s = v.now + int32_t((int64_t(v.next - v.now) * v.fraction) >> FRACTION);
            uint32_t down = (r[10] >> 8 & 0xFF) * 4;
            if (rising) s = s * (v.level >> 16) >> 10;                  // (the attack is a straight line of the loudness)
            else down += uint32_t((LOUDEST - v.level) >> 16);
            if (lfo & 7) down += uint32_t(Quieter(lfo >> 3 & 3, turn)) >> (7 - (lfo & 7));
            send(s, down, r[9]);
        }
        // on to the next position
        uint64_t step = uint64_t(1024 + pitch) << (octave + 8);         // (of 1 << 18: FRACTION is 10 + 8)
        if (lfo >> 5 & 7) step = step * t.bend[lfo >> 5 & 7][Bend(lfo >> 8 & 3, turn) + 128] >> 16;
        for (step += v.fraction; step >> FRACTION && v.on; step -= 1u << FRACTION)
        {
            v.at = v.next_at, v.now = v.next;
            if (v.turns) v.turns = false, v.ended = true;
            if (v.over)
            {
                v.on = false, v.ended = true, v.state = RELEASE;
                r[0] &= ~0x4000u;                   // (or the next "now", for whichever voice, would start it again)
                break;
            }
            Ahead(v, r);
        }
        v.fraction = uint32_t(step) & ((1u << FRACTION) - 1);
    }
    const uint32_t master = Reg(0x2800) & 15;
    const auto out = [&](int32_t s) {
        s = std::clamp(s, -32768, 32767);
        return int16_t(master ? s * t.gain[(15 - master) * 32] >> 15 : 0);
    };
    int16_t* to = &sound[(made++ % SOUND_KEPT) * 2];
    to[0] = out(left), to[1] = out(right);
}

// 2810: the voice chosen in 280C: 15 it came to its end or round its loop since this was last read, 13-14 the envelope's
// part, 0-12 its attenuation. With bit 14 of 280C the filter's envelope, which isn't there yet.
uint32_t DcAica::Monitor()
{
    const uint32_t choice = Reg(0x280C);
    DcVoice& v = voice[choice >> 8 & 63];
    const uint32_t ended = v.ended ? 0x8000 : 0;
    v.ended = false;
    if (choice & 0x4000) return ended;
    return ended | uint32_t(v.state) << 13 | ((0x1FFFu - uint32_t(v.on ? v.level >> 13 : 0)) & 0x1FF8);
}
uint32_t DcAica::Position() const { return voice[Reg(0x280C) >> 8 & 63].at & 0xFFFF; }
