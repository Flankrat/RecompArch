// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// What the system's functions keep between calls: blocks of memory, open files, the picture, text output, the clock, power.
#include <cstdint>
#include <cstdio>
#include <filesystem>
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
struct VitaFonts;                                       // vita_font.h

struct VitaKernel::System
{
    System();
    struct Block { std::string name; uint32_t base = 0, size = 0; };
    // A file the program writes. It writes to a copy beside the player's files, and only when it closes it does the copy take the file's place. So a
    // program that is ended at any moment, and a PC that is, leave the old file or the new one, never half of one
    struct Unfinished
    {
        std::filesystem::path target, copy;
        int open = 0;                                   // handles on it
        bool changed = false, failed = false, gone = false;     // since it took its place last; a write failed; the program removed the file
        bool grows = false;                             // nothing lay there before, or the program only added to it so far: what is there of it is whole at any time
        uint64_t since = 0, changedAt = 0, waits = 0;           // on the core's clock. since: the first change after a rest; waits: the first one that isn't in its place yet
        // It has been written to for so long without a rest (LongOpen) that it isn't a save, but a file that stays open: a log, a journal
        bool lasting = false;
        // Begun empty over an older one that is whole, and hasn't taken its place yet: until it is closed it may be the beginning of a save
        bool anew = false;
        std::string why;                                // the PC's reason, when it didn't let it take its place
        int tries = 0;                                  // closed, but the PC didn't let it take its place: tried again at each beat
    };
    // The program removed it. It goes from the disk a little later: most programs write it anew at once, and if they are ended before that, the old one stays
    struct Removed { std::filesystem::path path; uint64_t at = 0; };
    struct File { FILE* host = nullptr; bool console = false, append = false, reads = false, writes = false; uint32_t error = 0; std::shared_ptr<Unfinished> way; };     // error: of a write, not told by Sync or Close yet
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
        uint64_t begins = 0;                            // when the block given to play() is heard
    };

    ~System();
    void Say(const std::string& text) { if (say) say(text); }
    void Tell(const std::string& text) { if (tell) tell(text); else Say(text + "\n"); }

    std::function<void(const std::string&)> say;        // text the program or the system writes to the console
    std::function<void(const std::string&)> tell;       // a message for the player. Without it: say
    std::function<void(const Picture&)> show;           // a new picture is to be shown
    std::function<void(const Picture&)> gone;           // it is taken away again, or replaced: the last look at what the program drew
    std::function<Pad(uint64_t beat)> pad;
    std::function<std::vector<Touch>(int surface, uint64_t beat)> touch;                    // 0 the screen, 1 the back
    std::function<Motion(uint64_t beat)> motion;
    std::function<void(int port, const Sound&, const int16_t* samples)> play;               // one block, channels side by side
    // Told at each beat of the screen, with the core's clock at it: a host that shows the program to somebody waits here for the PC's clock to get there.
    // False: the program is to end. Without it a program runs as fast as it can
    std::function<bool(uint64_t clock)> pace;
    std::function<uint64_t()> clock;                    // the date: microseconds since 1970, UTC. Without it the clock begins at kStart in every run
    static constexpr uint64_t kStart = 1766000000000000;
    uint64_t UnixTime(const VitaKernel& k) const { return clock ? clock() : kStart + k.Now(); }
    int zone = 0;                                       // the player's time zone, minutes ahead of UTC
    int speeds[4] = {333, 222, 111, 111};               // MHz: processor, bus, graphics, crossbar. Kept and given back; they change nothing yet
    std::set<int> powerCallbacks;
    std::string gameFolder, dataFolder;                 // app0: and everything else. Empty: no such files
    std::map<int, Block> blocks;
    struct Heap { uint32_t size = 0; std::map<uint32_t, uint32_t> taken; };         // (address -> how much)
    std::map<uint32_t, Heap> heaps;                     // sceClibMspace...: by where they are
    std::string fontFile;                               // a TrueType file that stands in for the console's own fonts. Empty: there is none
    std::shared_ptr<VitaFonts> fonts;                   // made when a program first asks for one
    uint32_t message = 0, messageMode = 0, keyboard = 0;        // the system's message and its keyboard: SceCommonDialogStatus
    std::map<int, File> files;
    std::vector<std::shared_ptr<Unfinished>> unfinished;        // those of the files being written
    int nextCopy = 1;
    std::vector<Removed> removed;
    uint64_t filesChanged = 0;                          // when the program last wrote, closed, removed or renamed anything but a lasting file. 0: never
    // At each beat: files that stay open take their place now and then, removed ones go, and what couldn't take its place is tried again
    void KeepFiles(uint64_t clock);
    // At the program's end. keep: what is open takes its place, as when the console closes it. Else only the lasting ones: a save that isn't through is
    // thrown away, and what the program had removed for it stays
    void EndFiles(bool keep, bool exited = false);
    void RecoverFiles();                                // before the program starts: what an earlier run kept beside a save that somebody held
    bool stopping = false;                              // the program's clock runs without a pace then: no file becomes a lasting one
    bool Saving() const;                                // is a file being written, or one gone that may be written anew?
    std::function<void(const std::string&)> lost;       // for the player: a save couldn't be written
    bool lostTold = false;
    std::function<void()> lacking;                      // for the player: the program called a function that isn't there
    std::map<int, Folder> folders;
    Picture picture;
    uint64_t pictureBeat = 0;                           // the beat it is shown from. 0: none was given yet
    uint64_t padRead = 0, touchRead[2] = {};            // the last beat sceCtrlRead and sceTouchRead gave
    uint32_t padMode = 0;
    bool touchOn[2] = {}, touchForce[2] = {}, motionOn = false;
    uint32_t motionCount = 0, motionSettings[4] = {}, motionAngle = 0x40A00000;        // (5.0: assumed)
    std::map<int, Sound> sounds;
    std::unique_ptr<VitaGraphics> graphics;             // never null
    uint64_t random = 0x9E3779B97F4A7C15ull;            // where sceKernelGetRandomNumber's numbers come from: a host that wants others in every run puts another one here
    int nextId = 0x101, nextFile = 3;
};

struct VitaNamed { std::string_view name; uint32_t (*function)(VitaKernel&, VitaCpu&); };
std::span<const VitaNamed> VitaFiles();                 // vita_files.cpp
std::span<const VitaNamed> VitaDevices();               // vita_devices.cpp
std::span<const VitaNamed> VitaSync();                  // vita_sync.cpp
std::span<const VitaNamed> VitaClock();                 // vita_clock.cpp
std::span<const VitaNamed> VitaMore();                  // vita_more.cpp
std::span<const VitaNamed> VitaFont();                  // vita_font.cpp
std::span<const VitaNamed> VitaGxm();                   // vita_gxm.cpp
std::span<const VitaNamed> VitaGxmDrawing();            // vita_gxm_drawing.cpp
// A whole file by the program's name for it, as it is now. False: it isn't there, or is larger than this (vita_files.cpp)
bool VitaReadFile(VitaKernel& k, const std::string& name, size_t most, std::vector<uint8_t>& bytes);
}   // namespace vita
