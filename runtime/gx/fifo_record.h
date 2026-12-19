// SPDX-License-Identifier: GPL-3.0-or-later
// FIFO recordings, as Dolphin's FIFO Player: the GP's command stream of a few frames, with
// the RAM it reads (display lists, vertex arrays, textures, palettes) and the GP's state when
// the recording started, saved to a file and played back later without the game. A graphics
// bug caught this way can be looked at again and again (and sent with a bug report) without
// playing to the spot that shows it, and a renderer change can be checked against it.
//
// The file (.rafifo, little-endian): an 8-byte magic "RAFIFO1\0", a u32 version, the game ID
// (16 bytes, zero-padded), then records. Every record is a type byte, the payload's size
// (u32), the size it was compressed to (u32, zlib) and the compressed payload:
//   'S' the GP's state: GXState (BP, CP, XF memory and registers, the BP mask), the four
//       TEV konst colours and TMEM (where palettes are loaded)
//   'M' RAM pages: each a physical address (u32) and its 4 KiB
//   'C' command bytes, as the gather pipe sent them
//   'F' the end of a frame (no payload)
// A recording starts with 'S' and every page of RAM ('M'), then per frame the pages that
// changed since the frame before, that frame's commands and 'F'.
#pragma once

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <string>

// Recording (the game). Starts at the next frame's start (the CPU thread, where the commands
// come from) and stops after `frames` frames (0: when FifoRec_Stop or the hotkey says).
void FifoRec_Start(const std::filesystem::path& file, int frames);
void FifoRec_Stop();
bool FifoRec_Active();
// --fifo-record <file> <start frame> <frames>: a recording that starts by itself (test runs)
void FifoRec_StartAt(const std::filesystem::path& file, int startFrame, int frames);

// Hooks: every command byte for the GP (gx_fifo.cpp ToStream), and the start of every frame
// (hw/vi.cpp, at the top field's first line)
extern bool g_fifoRecording;
void FifoRec_OnCommands(const uint8_t* b, size_t n);
void FifoRec_OnFrame();

// Playback (--fifo-play <file>): runs on the game thread in place of a game, with nothing
// but RAM and the renderer. loops: times it plays the recording before the program ends
// (0: until the window is closed); fast: as fast as it can, without waiting for 60 Hz.
[[noreturn]] void FifoPlay_Run(const std::filesystem::path& file, int loops, bool fast);
