// SPDX-License-Identifier: GPL-2.0-or-later
// The integrated GBA: a Game Boy Advance emulated with mGBA (cmake/mgba.cmake) in a controller
// port, linked to the GameCube over the link cable (hw/si.cpp), as Dolphin's HW::GBA::Core
// (Core/HW/GBACore.cpp, GPL-2.0-or-later). Each GBA runs on a thread of its own, but only ever
// up to the console's time: the console tells it how far to go (SyncJoybus, about every
// millisecond, and with every link cable command), so the two stay in step whatever speed the
// game runs at. Its picture is drawn over the game's (gx/renderer.cpp), its sound mixed with
// the game's (audio_out.h).
//
// What it runs: the GBA BIOS (gba_bios.bin, which the player provides: a GBA with no cartridge
// boots to it and waits for the program the GameCube game sends, as Four Swords Adventures and
// Final Fantasy Crystal Chronicles do) and a cartridge ROM if one is chosen for the port, with
// its save next to the program's other data (<user>/gba/saves/).
#pragma once

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

class GbaCore;

namespace GbaCores
{
// The GBA of a port (0-3), started with the port's ROM and the BIOS (nullptr: mGBA isn't in
// this build, or it couldn't start; the log says why). Made the first time it is asked for.
GbaCore* Get(int port, uint64_t now);
// Stops a port's GBA (its save is written as it goes)
void Stop(int port);

// The latest picture of each running GBA, for drawing (RGBA bytes, width x height)
struct Frame
{
    int port;
    uint32_t width, height;
    std::vector<uint8_t> rgba;
    uint64_t serial;   // changes with each new picture
};
// Copies the pictures of the running GBAs into frames (one per GBA); false: none running
bool Frames(std::vector<Frame>& frames);
}   // namespace GbaCores

class GbaCore
{
public:
    explicit GbaCore(int port);
    ~GbaCore();
    bool Start(uint64_t now);
    void Stop();
    void Reset();
    bool IsStarted() const;

    // Runs the GBA up to the console's time now (timebase ticks) with these keys held
    void SyncJoybus(uint64_t now, uint16_t keys);
    // A link cable command (5 bytes in buf): the GBA runs up to now, takes the command, and
    // runs on for the time the transfer takes; GetJoybusResponse waits for its answer
    void SendJoybusCommand(uint64_t now, uint64_t transferTime, const uint8_t* buf, uint16_t keys);
    int GetJoybusResponse(uint8_t* out);
    // Waits until the GBA has done all it was asked
    void Flush();

    struct Impl;
    Impl* Internals() { return m.get(); }   // (gba_core.cpp's own)

private:
    std::unique_ptr<Impl> m;
};
