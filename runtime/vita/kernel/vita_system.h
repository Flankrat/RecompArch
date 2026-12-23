// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// What the system's functions keep between calls: blocks of memory, open files, the picture, text output, the clock, power.
#include <cstdint>
#include <cstdio>
#include <functional>
#include <map>
#include <memory>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "vita_kernel.h"

namespace vita
{
struct VitaGraphics;                                    // vita_gxm.h

struct VitaKernel::System
{
    System();
    struct Block { std::string name; uint32_t base = 0, size = 0; };
    struct File { FILE* host = nullptr; bool console = false, append = false, reads = false, writes = false; uint32_t error = 0; };     // error: of a write, not told by Sync or Close yet
    struct Folder
    {
        struct Entry { std::string name; bool folder; int64_t size; };
        std::vector<Entry> names;                       // as it was when it was opened
        size_t next = 0;
    };
    // As the program gave it: 4 bytes a pixel (red first), pitch in pixels. base 0: nothing is shown
    struct Picture { uint32_t base = 0, pitch = 0, format = 0, width = 0, height = 0; };

    // What a host answers when it is asked for the buttons, touches and movement of one beat of the screen (VitaKernel::kBeat).
    // It may be asked more than once for the same beat and has to say the same again
    struct Pad { uint32_t buttons = 0; uint8_t lx = 128, ly = 128, rx = 128, ry = 128; };     // SCE_CTRL_ bits; sticks: 0 left and up, 255 right and down
    struct Touch { uint8_t id = 0, force = 128; int16_t x = 0, y = 0; };                      // 1920 x 1088
    struct Motion { float acceleration[3] = {0, 0, -1}, rotation[3] = {0, 0, 0}, turn[4] = {0, 0, 0, 1}; };    // in g; radians a second; a quaternion
    struct Sound
    {
        int type = 0, rate = 48000, channels = 2, volume[2] = {32768, 32768};
        uint32_t frames = 0;                            // in one block
        uint64_t end = 0, lastBegins = 0;               // when all it was given is through; when the last block begins
    };

    ~System();
    void Say(const std::string& text) { if (say) say(text); }

    std::function<void(const std::string&)> say;        // text the program or the system writes to the console
    std::function<void(const Picture&)> show;           // a new picture is to be shown
    std::function<void(const Picture&)> gone;           // it is taken away again, or replaced: the last look at what the program drew
    std::function<Pad(uint64_t beat)> pad;
    std::function<std::vector<Touch>(int surface, uint64_t beat)> touch;                    // 0 the screen, 1 the back
    std::function<Motion(uint64_t beat)> motion;
    std::function<void(int port, const Sound&, const int16_t* samples)> play;               // one block, channels side by side
    std::function<uint64_t()> clock;                    // the date: microseconds since 1970, UTC. Without it the clock begins at kStart in every run
    static constexpr uint64_t kStart = 1766000000000000;
    uint64_t UnixTime(const VitaKernel& k) const { return clock ? clock() : kStart + k.Now(); }
    int zone = 0;                                       // the player's time zone, minutes ahead of UTC
    int speeds[4] = {333, 222, 111, 111};               // MHz: processor, bus, graphics, crossbar. Kept and given back; they change nothing yet
    std::set<int> powerCallbacks;
    std::string gameFolder, dataFolder;                 // app0: and everything else. Empty: no such files
    std::map<int, Block> blocks;
    std::map<int, File> files;
    std::map<int, Folder> folders;
    Picture picture;
    uint64_t pictureBeat = 0;                           // the beat it is shown from. 0: none was given yet
    uint64_t padRead = 0, touchRead[2] = {};            // the last beat sceCtrlRead and sceTouchRead gave
    uint32_t padMode = 0;
    bool touchOn[2] = {}, touchForce[2] = {}, motionOn = false;
    uint32_t motionCount = 0, motionSettings[4] = {}, motionAngle = 0x40A00000;        // (5.0: assumed)
    std::map<int, Sound> sounds;
    std::unique_ptr<VitaGraphics> graphics;             // never null
    int nextId = 0x101, nextFile = 3;
};

struct VitaNamed { std::string_view name; uint32_t (*function)(VitaKernel&, VitaCpu&); };
std::span<const VitaNamed> VitaFiles();                 // vita_files.cpp
std::span<const VitaNamed> VitaDevices();               // vita_devices.cpp
std::span<const VitaNamed> VitaSync();                  // vita_sync.cpp
std::span<const VitaNamed> VitaClock();                 // vita_clock.cpp
std::span<const VitaNamed> VitaGxm();                   // vita_gxm.cpp
std::span<const VitaNamed> VitaGxmDrawing();            // vita_gxm_drawing.cpp
}   // namespace vita
