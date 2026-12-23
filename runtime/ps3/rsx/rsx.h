// SPDX-License-Identifier: GPL-3.0-or-later
// rsx.h: the PlayStation 3's graphics processor (RSX, a relative of the NVIDIA GeForce 7 series).
//
// It reads commands from memory: numbers for its registers, some of which make it do something. This part
// reads them, keeps the registers, and does what needs no 3D: clearing, copying and scaling pictures, writing the
// marks ("labels") programs wait for. All of it on the PC's processor, in the console's own memory, so the
// result is exact and a program can read it back. Triangles are drawn the same way (rsx_draw.cpp, rsx_shaders.cpp):
// slowly, as the measure for drawing with the PC's graphics card, which is not here yet.
//
// Register numbers and command words from PSL1GHT's rsx/nv40.h (taken there from the free nouveau driver's
// register list) and librsx (MIT, commit 44970be).
#pragma once

#include <cstdint>

namespace ps3::rsx
{
// ---- where its memory lies among the console's addresses (chosen by us, as the system does it on the console)
constexpr uint32_t kLocal = 0xC0000000, kLocalSize = 0x0F900000;
// (The size, 249 of its 256 MiB, is unsettled: PSL1GHT names no number. It was put down from general knowledge of the
// console, without a source to check it against. Programs ask for it, cellGcmGetConfiguration.)
constexpr uint32_t kSystem = 0xE1000000, kSystemSize = 0x100000;
constexpr uint32_t kLabels = kSystem;             // 256 of them, 16 bytes each
constexpr uint32_t kReports = kSystem + 0x10000;  // 2048, 16 bytes each
constexpr uint32_t kControl = kSystem + 0x40000;  // put, get, reference

// A picture's memory as commands name it: an offset in the RSX's own memory, or one in the program's memory
// that the program has opened to the RSX (MapMain). 0: nothing there.
uint32_t Address(uint32_t location, uint32_t offset, uint64_t size);
void MapMain(uint32_t offset, uint32_t address, uint32_t size); // whole MiB
void UnmapMain(uint32_t offset);
bool OffsetOf(uint32_t address, uint32_t& offset);              // the other way round, for both memories

void Reset();
// Runs commands from "get" up to "put", or up to one that has to wait. True: something was done.
bool Run();

// Two commands of our own, written by our version of the console's library: show buffer n; wait until it is shown
constexpr uint32_t kShow = 7 << 13 | 0x1F00, kWaitShown = 7 << 13 | 0x1F04;
extern bool (*g_show)(uint32_t buffer); // false: has to wait
extern bool (*g_all_shown)();
extern uint64_t (*g_clock)(); // nanoseconds of guest time
extern uint64_t g_most_work;  // of one drawing, in instructions of the small programs and the like (Work in rsx_inside.h)
} // namespace ps3::rsx
