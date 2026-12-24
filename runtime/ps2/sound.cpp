// SPDX-License-Identifier: GPL-3.0-or-later
// Written for RecompArch. See sound.h; the module's numbers are facts from PS2SDK's audsrv (f59ffda), no code.
#include "sound.h"

#include <algorithm>
#include <cstring>

namespace iop
{
namespace
{
// The module's calls.
enum : uint32_t { INIT = 0, QUIT = 1, FORMAT_OK = 2, SET_FORMAT = 3, PLAY_AUDIO = 4, WAIT_AUDIO = 5, STOP_AUDIO = 6, SET_VOLUME = 7,
                  SET_THRESHOLD = 8, AVAILABLE = 0x1a, QUEUED = 0x1b };
// Its errors: plain numbers, some calls give them negative.
constexpr int32_t NOT_INITIALIZED = 1, FORMAT_NOT_SUPPORTED = 3, ARGS = 5;
// The formats it takes and how many bytes of the stream one block of 512 samples at 48 kHz uses (the module's own numbers: some are
// one or two bytes short of 512 * freq / 48,000, so a stream played with them runs that much faster; kept as it is).
struct Format { int freq, bits, channels, step; };
constexpr Format FORMATS[] = {
    {11025, 8, 1, 116},  {11025, 8, 2, 234},  {11025, 16, 1, 234}, {11025, 16, 2, 470}, {12000, 16, 2, 512},
    {22050, 8, 1, 235},  {22050, 16, 1, 470}, {22050, 16, 2, 940}, {24000, 16, 2, 1024},
    {32000, 8, 1, 340},  {32000, 16, 1, 682}, {32000, 16, 2, 1364},
    {44100, 8, 1, 470},  {44100, 16, 1, 940}, {44100, 16, 2, 1880}, {48000, 16, 1, 1024}, {48000, 16, 2, 2048},
};
int32_t Word(const std::vector<uint8_t>& a, size_t n)
{
    int32_t v = 0;
    if (n * 4 + 4 <= a.size())
        std::memcpy(&v, &a[n * 4], 4);
    return v;
}
void Answer(std::vector<uint8_t>& a, int32_t v)
{
    if (a.size() >= 4)
        std::memcpy(a.data(), &v, 4);
}
// The core's (master) volume: 0x3fff is full, the sample (nearly) as it is; 0 silence. As in PCSX2 (af289635, SPU2: the master volume's
// largest value is 0x3FFF, scaled up to 0x7FFF).
int32_t Loud(int32_t s, uint16_t volume) { return (s * (int32_t)((volume & 0x7fffu) << 1)) >> 15; }
// The sound-data input's volume: 0x7FFF is full, so audsrv's 0x3fff plays at about half the level. As in PCSX2 (af289635, SPU2/spu2sys.cpp: the
// input volume is the written value sign-extended from 16 bits; Mixer.cpp: volume * sample >> 15).
int32_t Input(int32_t s, uint16_t volume) { return (s * (int32_t)(int16_t)volume) >> 15; }
} // namespace

int Audsrv::Step(int f, int b, int c) const
{
    for (const Format& x : FORMATS)
        if (x.freq == f && x.bits == b && x.channels == c)
            return x.step;
    return 0;
}
int Audsrv::SetFormat(int f, int b, int c)
{
    if (!Step(f, b, c))
        return -FORMAT_NOT_SUPPORTED;
    const int shift = (b == 16) + (c == 2);
    const int feed = ((BLOCK * f) / 48000) << shift; // about one block of the stream
    freq = f, bits = b, channels = c;
    ring_size = feed * 10;            // ten blocks, about 107 ms
    write_at = 0;
    read_at = (feed * 5) & ~3;        // it starts half a ring behind: what lies there is played first
    return 0;
}
int Audsrv::Available() const { return write_at <= read_at ? read_at - write_at : ring_size - (write_at - read_at); }
int Audsrv::Queued() const { return write_at < read_at ? ring_size - (read_at - write_at) : write_at - read_at; }
bool Audsrv::WantsCallback() const { return sending && threshold > 0 && Available() >= threshold; }

bool Audsrv::Call(uint32_t function, std::vector<uint8_t>& a, bool& wait)
{
    wait = false;
    switch (function)
    {
    case INIT: // once; a second time (also after QUIT) changes nothing, as with the module
        if (!initialized)
        {
            read_at = write_at = 0, playing = false, threshold = 0;
            SetFormat(48000, 16, 2);
            initialized = sending = true;
        }
        Answer(a, 0);
        break;
    case QUIT: // the blocks stop; the ring and the format stay
        playing = false, threshold = 0, sending = false;
        Answer(a, 0);
        break;
    case FORMAT_OK:
        Answer(a, Step(Word(a, 0), Word(a, 1), Word(a, 2)) ? 1 : 0);
        break;
    case SET_FORMAT:
        Answer(a, SetFormat(Word(a, 0), Word(a, 1), Word(a, 2)));
        break;
    case PLAY_AUDIO: // word 0: bytes, then the bytes; takes what fits, says how much
    {
        if (!initialized)
        {
            Answer(a, -NOT_INITIALIZED);
            break;
        }
        playing = true;
        int left = std::min(std::clamp(Word(a, 0), 0, (int)a.size() - 4), Available()), sent = 0;
        while (left > 0)
        {
            const int part = write_at >= read_at ? std::min(ring_size - write_at, left) : left;
            std::memcpy(&ring_[write_at], &a[4 + sent], (size_t)part);
            sent += part, left -= part, write_at += part;
            if (write_at >= ring_size)
                write_at = 0;
        }
        Answer(a, sent);
        break;
    }
    case WAIT_AUDIO: // until so many bytes fit
    {
        const int32_t bytes = Word(a, 0);
        if (ring_size < bytes)
            Answer(a, ARGS);
        else if (Available() >= bytes)
            Answer(a, 0);
        else
            wait = true;
        break;
    }
    case STOP_AUDIO: // the input is muted; the ring isn't read meanwhile
        playing = false, threshold = 0;
        Answer(a, 0);
        break;
    case SET_VOLUME:
    {
        const int32_t v = Word(a, 0);
        if (v < 0 || v > MAX_VOLUME)
            Answer(a, ARGS);
        else
            volume = (uint16_t)v, Answer(a, 0);
        break;
    }
    case SET_THRESHOLD:
    {
        const int32_t v = Word(a, 0);
        if (v > ring_size / 2)
            Answer(a, ARGS);
        else
            threshold = v, Answer(a, 0);
        break;
    }
    case AVAILABLE: Answer(a, Available()); break;
    case QUEUED: Answer(a, Queued()); break;
    default: return false;
    }
    return true;
}

void Audsrv::Block(int16_t out[BLOCK * 2])
{
    std::memset(out, 0, sizeof(int16_t) * BLOCK * 2);
    if (!sending)
        return; // nothing goes to the chip: its input is silent
    const int step = Step(freq, bits, channels); // (a new format counts from the next block on, as with the module)
    if (!playing || !step)
        return;
    const int frame = (bits / 8) * channels, in = step / frame;
    auto byte = [&](int at) -> int { return at >= 0 && at < (int)sizeof ring_ ? ring_[at] : 0; };
    auto sample = [&](int at) -> int32_t { // one channel's sample of the stream as 16 bits
        if (bits == 8)
            return (byte(at) - 128) * 256;
        return (int16_t)(byte(at) | byte(at + 1) << 8);
    };
    const uint16_t in_volume = playing ? volume : 0; // the input's volume; the core's own is the loudest
    for (int p = 0; p < BLOCK; p++)
    {
        const int at = read_at + (p * in / BLOCK) * frame; // the input sample at or before this output sample's time
        const int32_t l = sample(at), r = channels == 2 ? sample(at + bits / 8) : l;
        out[p * 2] = (int16_t)Loud(Input(l, in_volume), MAX_VOLUME);
        out[p * 2 + 1] = (int16_t)Loud(Input(r, in_volume), MAX_VOLUME);
    }
    read_at += step;
    if (read_at >= ring_size)
        read_at = 0; // (the module starts again at 0, also when a step reached past the end)
}
} // namespace iop
