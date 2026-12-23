// SPDX-License-Identifier: GPL-3.0-or-later
// Screenshots of a console family's game (the hub's Screenshot button, the hotkey: input/hotkeys.h).
// GameCube/Wii games' are taken by their renderer (gx/renderer.cpp ScreenshotIfAsked); a family draws
// its own pictures, so the compositor, which gets every finished one, takes them: the frame as the
// game made it, at the game's own size, without the black bars, the frame rate or notices. Same
// folder, name and notice as there.
#pragma once

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <vector>

// How a frame's pixels lie in memory, 4 bytes each (what the families hand over)
enum class FramePixels
{
    Unknown,
    Bgra8,     // blue, green, red, (ignored)
    Rgba8,     // red, green, blue, (ignored)
    Rgb10A2,   // one 32-bit word: red in the low 10 bits, then green, blue, 2 bits ignored (the Xbox 360)
};

// The frame as the PNG writer takes it (platform/image.h): RGBA8, opaque, rows packed. `pitch`: bytes from
// one row to the next, `size`: bytes there are. False: a kind of pixel it doesn't know, or too few bytes.
bool FrameShot_Rgba(const uint8_t* rows, size_t size, size_t pitch, uint32_t w, uint32_t h, FramePixels kind,
                    std::vector<uint32_t>& rgba);

// Writes the picture and tells the player where it is, or that it couldn't be written (a notice and a log
// line; Android: into the phone's pictures). Takes a moment: call it holding no lock.
void FrameShot_Save(const std::filesystem::path& file, uint32_t w, uint32_t h, const std::vector<uint32_t>& rgba);
// The picture couldn't be read back from the graphics card
void FrameShot_Failed(const std::filesystem::path& file);
