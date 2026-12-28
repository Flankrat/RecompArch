// SPDX-License-Identifier: GPL-3.0-or-later
// Written for RecompArch from the sound chip's public descriptions (psx-spx for the voices, which are the PlayStation 1's; PS2SDK's registers).
//
// The PlayStation 2's sound chip, as the modules a disc brings along see it: registers, 2 MB of its own memory, two halves ("cores") of 24 voices.
//
// WHAT THIS IS, IN PLAIN WORDS
// A sound driver on the second processor puts packed samples into the chip's memory and says which voice plays what, how fast and how loud. The chip
// makes 48,000 pairs of samples a second out of it. Music that is streamed comes another way: a running transfer feeds a half with finished samples
// ("auto"). The second half takes the first one's sound in and puts it out with its own.
//
// Not here yet: the echo (what a voice sends to it is left out), volumes that slide by themselves (they are at their end at once), and the chip's own way
// to smooth between two samples (a straight line is drawn). A program that needs no more than that sounds right.
#pragma once
#include <cstdint>
#include <functional>
#include <vector>

namespace iop
{
class Spu2
{
public:
    static constexpr int CYCLES = 768; // of the second processor for one pair of samples
    Spu2();
    void Reset();
    uint16_t Read(uint32_t at);              // `at`: from 0x1F900000, below 0x800
    void Write(uint32_t at, uint16_t v);
    // Memory of the second processor to the chip's, or back. Gives how many of its cycles that takes.
    int64_t Transfer(int core, uint8_t* ram, uint32_t address, uint32_t bytes, bool to_chip);
    void Run(int64_t cycles);                // plays up to this time
    void Skip(int64_t cycles);               // up to this time nothing was on: nothing is worked out
    uint64_t worked_out = 0;                 // how many pairs so far (for tests)
    std::function<void()> interrupt;         // a voice or a transfer has reached the place the program watches
    std::vector<int16_t> out;                // pairs that are finished and not taken yet

private:
    struct Voice
    {
        uint16_t volume[2]{}, pitch = 0, adsr[2]{};
        uint32_t start = 0, loop = 0, next = 0; // in words
        int32_t level = 0, counter = 0;
        enum { OFF, ATTACK, DECAY, SUSTAIN, RELEASE } phase = OFF;
        bool loop_set = false;                   // the program gave the place to go back to itself
        uint32_t position = 0;                   // 12 bits after the point
        int16_t samples[28 + 1]{};               // [0]: the last one of the block before
        int32_t old[2]{};
        bool fresh = false;                      // the first block isn't there yet
    };
    struct Core
    {
        Voice voice[24];
        uint16_t registers[0x400]{};
        uint32_t on[7]{};                        // PMON, NON, VMIXL, VMIXEL, VMIXR, VMIXER; one more unused
        uint32_t watch = 0, to = 0, ended = 0;
        uint16_t mix = 0, control = 0, automatic = 0, noise = 0;
        uint16_t volume[8]{};                    // main, echo, the other half, stream: left and right
        std::vector<int16_t> stream;             // left in blocks of 256, then right
        size_t stream_at = 0;
    };
    void Block(int c, Voice& v);
    void Envelope(Voice& v);
    void Watch(uint32_t from, uint32_t words);
    void Pair(int32_t* l, int32_t* r);
    Core core_[2];
    std::vector<uint16_t> memory_;
    uint16_t told_ = 0;                          // which half's interrupt it was
    int64_t played_ = 0;                         // cycles
    uint32_t noise_ = 1;
};
} // namespace iop
