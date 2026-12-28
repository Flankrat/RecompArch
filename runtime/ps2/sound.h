// SPDX-License-Identifier: GPL-3.0-or-later
// Written for RecompArch.
//
// Sound of the PlayStation 2, first piece: the stream that homebrew sends through PS2SDK's audsrv, and the way out of the sound chip.
//
// WHAT THIS IS, IN PLAIN WORDS
// The sound chip (SPU2) hangs on the second processor. Homebrew rarely drives it itself: it loads PS2SDK's module audsrv and sends it
// pieces of a stream ("here are 2 KB of 22,050 Hz stereo"). The module keeps them in a ring, turns every 512 samples of 48 kHz into one
// block, and hands the block to the chip's second core, whose "sound data input" plays it with two volumes (the input's and the core's).
// Here the module's calls are answered by our own code (layer A in PS2-DESIGN.md 21), and the blocks come out at the console's time:
// one every 512 / 48,000 s, counted from the console's clock (6,144 of the main processor's cycles a sample), never the PC's.
//
// The numbers (call numbers, ring sizes, what each call answers, the bytes each format uses per block) are the module's, from PS2SDK's
// audsrv at commit f59ffda (ee/rpc/audsrv, iop/sound/audsrv): facts only, no code. How 22,050 Hz becomes 48 kHz is our own (each output
// sample takes the input sample at or before its time); the module's own tables are not copied, so single samples may differ from a console.
// Levels as in PCSX2 (the base emulator, af289635): the input's volume has 0x7FFF as full, so audsrv's loudest (0x3fff) is about half;
// the core's own volume is at its full 0x3FFF.
// Known differences in time from the module (they only move when things happen, by a block): it renders each block one ahead (it moves on
// in the ring before it waits for the chip), so on a console room appears a block earlier and the sound starts a block later than here;
// and it wakes a waiting WAIT_AUDIO only when the room is at least a tenth of the ring, so for formats whose step is short of that (11,025 Hz
// 8 bits mono: 116 bytes, a tenth is 117) a console answers one block later than here.
// Not here yet (PS2-DESIGN.md 21): its short sounds (ADPCM), CD audio, callbacks to the main processor, the chip's voices and reverb.
#pragma once
#include <cstdint>
#include <string>
#include <vector>

namespace iop
{
class Audsrv
{
public:
    static constexpr uint32_t SERVICE = 0x870884e;      // the number a program binds to
    static constexpr int BLOCK = 512;                   // samples of 48 kHz per block
    static constexpr int64_t SAMPLE_CYCLES = 6144;      // the main processor's cycles per sample: 294,912,000 / 48,000
    static constexpr uint16_t MAX_VOLUME = 0x3fff;      // the most audsrv takes (and the core's full volume)

    // A call: `a` holds what was sent and gets the answer in its first word. False: a function this doesn't have (nothing changed).
    // `wait` is set when the call can't be answered yet (WAIT_AUDIO with too little room): ask again after the next block.
    bool Call(uint32_t function, std::vector<uint8_t>& a, bool& wait);
    // One block: 512 pairs of samples (left, right), as the chip puts them out. Silence when nothing plays.
    void Block(int16_t out[BLOCK * 2]);
    bool WantsCallback() const;  // a program asked to be called back and there is room now (not done yet: see sound.cpp)

    // What a program can see, for the tests.
    bool initialized = false, playing = false, sending = false;
    int freq = 0, bits = 0, channels = 0;
    int ring_size = sizeof ring_, read_at = 0, write_at = 0, threshold = 0;
    uint16_t volume = MAX_VOLUME;
    int Available() const;
    int Queued() const;

private:
    int SetFormat(int f, int b, int c);
    int Step(int f, int b, int c) const; // bytes of the stream one block uses; 0: a format the module doesn't take
    uint8_t ring_[20480]{};
};
} // namespace iop
