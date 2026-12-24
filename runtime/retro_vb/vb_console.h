// SPDX-License-Identifier: GPL-3.0-or-later
// vb_console.h: a Virtual Boy that runs one picture at a time. RecompArch's V810 (runtime/v810) with the
// picture, sound, timer and pad chips of Beetle VB (vb_vip.cpp, vb_vsu.cpp, vb_timer.cpp, vb_pad.cpp).
//
//   vb::Console* c = vb::Open(rom, size, 48000);      // nullptr: no Virtual Boy cartridge
//   vb::SetCode(c, blocks, count);                    // recompiled code; without it everything is interpreted
//   for (;;) { vb::RunPicture(c, buttons); ... vb::Eye(c, 0) ... vb::Sound(c, samples, max) ... }
//
// Nothing here is global, and nothing depends on the PC's clock: the same buttons give the same run.
#pragma once

#include <cstddef>
#include <cstdint>

struct V810Block; // v810/v810_blocks.h

namespace vb
{

constexpr int kColumns = 384, kLines = 224;
constexpr double kPicturesPerSecond = 20000000.0 / (4 * 384 * 259); // 50.27

// The buttons as the console reads them. Bit 0 says that the batteries are low, bit 1 is always set.
enum : uint16_t
{
    kBatteryLow = 0x0001,
    kA = 0x0004,
    kB = 0x0008,
    kR = 0x0010,
    kL = 0x0020,
    kRightPadUp = 0x0040,
    kRightPadRight = 0x0080,
    kLeftPadRight = 0x0100,
    kLeftPadLeft = 0x0200,
    kLeftPadDown = 0x0400,
    kLeftPadUp = 0x0800,
    kStart = 0x1000,
    kSelect = 0x2000,
    kRightPadLeft = 0x4000,
    kRightPadDown = 0x8000,
};

struct Counts // instructions the interpreter ran, and how often recompiled code was entered
{
    uint64_t interpreted = 0, entered = 0;
    uint64_t compiled_clocks = 0, interpreted_clocks = 0, waiting_clocks = 0; // waiting: HALT
    // of interpreted_clocks: code in the cartridge that no block holds, and code outside it (the rest is code that is in
    // a block but can't be entered where the processor stood, mostly after an interrupt, and taking interrupts)
    uint64_t missed_clocks = 0, outside_clocks = 0;
};

struct Console;

// The cartridge is copied. Its size must be a power of two from 256 bytes to 16 MB.
Console* Open(const uint8_t* rom, size_t size, uint32_t sample_rate);
void Close(Console* c);
void Reset(Console* c); // as switching off and on; what the cartridge saved stays

// Code made by tools/v810/emit_blocks.py for this cartridge; `blocks` sorted by address, kept by the caller.
// Blocks whose bytes aren't in the cartridge, or that start outside them, are refused: returns how many were taken.
uint32_t SetCode(Console* c, const V810Block* blocks, uint32_t count);

// Called with every address in the cartridge where the interpreter entered code that no block holds (again and again: the
// caller keeps them). nullptr: nobody wants to know.
void OnMissed(Console* c, void (*missed)(void* user, uint32_t addr), void* user);

void RunPicture(Console* c, uint16_t buttons);
const uint8_t* Eye(const Console* c, int eye);         // 0 left, 1 right: kLines rows of kColumns brightnesses
// left, right in turn; returns pairs written. Need not be called: RunPicture keeps the newest 20 ms of what nobody
// has fetched and drops the rest, so after a while without it up to two pictures' sound (40 ms) is waiting.
size_t Sound(Console* c, int16_t* samples, size_t pairs);

uint8_t* Save(Console* c); // the cartridge's battery memory, 64 KB
const Counts& Counted(const Console* c);

} // namespace vb
