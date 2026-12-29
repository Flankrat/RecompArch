// SPDX-License-Identifier: GPL-3.0-or-later
// The Saturn as the rest of the family sees it: open it, give it a program, run it frame by frame.
//
// Behind this stands Mednafen's hardware (runtime/saturn/mednafen, machine.inc joins it to this). The two SH-2 processors
// run compiled code where there is some (UseCode; tools/saturn_sh2.py makes it) and Mednafen's interpreter elsewhere, with
// the same results at the same console time (sh2_run.inc). The BIOS is our own replacement (bios.cpp). No console file is read or needed.
// One Saturn per process for now: Mednafen keeps its state in globals.
#pragma once
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace saturn {

struct Config
{
    bool pal = false;             // 50 Hz console
    char area = 0;                // its region, a letter as in a disc's header (disc.h); 0: America or, with pal, Europe
    int cartridge_mb = 0;         // RAM cartridge: 0, 1 or 4
    bool memory_cartridge = true; // a 512 KB backup memory cartridge when there is no RAM cartridge
    // The processors' caches. Data: as on the console, for what programs read (Mednafen's normal way). Bypass: reading always
    // gives what memory holds. Full: for the program's own instructions as well. Mednafen's list says which games need which.
    enum class Cache { Data, Bypass, Full } cache = Cache::Data;
    uint32_t quirks = 0;          // Mednafen's special rules for a few games (GameNeeds)
    uint32_t master_stack = 0x06002000, slave_stack = 0x06001000;
    int64_t clock = 0;            // the console's date and time as seconds since 1970; 0: now (tests need the same every time)
};

// A program ready to be put into memory (ReadProgram).
struct Program
{
    struct Part { uint32_t address; std::vector<uint8_t> data; };
    std::vector<Part> parts;
    uint32_t entry = 0;
    bool from_disc = false; // the drive has to be ready before it starts (disc.h, ReadDiscStart)
};

// Reads a program file: a big-endian SuperH ELF, or plain code for 0x06004000. False: `error` says why, for the player.
bool ReadProgram(const std::vector<uint8_t>& file, Program& out, std::string& error);

struct Frame
{
    const uint32_t* pixels; // 0x00RRGGBB
    uint32_t width, height, pitch; // pitch in pixels
    float aspect;           // the picture's shape on a television
    const int16_t* sound;   // 44,100 stereo frames a second
    uint32_t sound_frames;
    double seconds;         // how long this frame took on the console
};

enum class SaveKind { Internal, Cartridge, Clock };
constexpr int kSaveKinds = 3;
// Is this kept memory one the console can go on with? Not: a backup memory that holds something, but no format the BIOS
// knows. The BIOS would format it, so what it holds has to be kept elsewhere first.
bool SaveUsable(SaveKind kind, const void* data, size_t size);

// What the machine needs from outside. All called on the thread that runs it.
struct Callbacks
{
    void* user;
    void (*log)(void* user, bool warning, const char* text);
    // Fills `data` with what was kept; false if there is nothing yet.
    bool (*load)(void* user, SaveKind kind, void* data, size_t size);
    void (*save)(void* user, SaveKind kind, const void* data, size_t size); // (mustn't throw)
};

struct SatLibrary; // sh2_code.h

void Open(const Config& config, const Callbacks& callbacks); // throws std::exception with the reason
// Compiled code for the program about to start (nullptr: none). Between Open and Start; `code` must stay loaded until
// Close. False: it was made for another version of this. With Cache::Full only the interpreter runs.
bool UseCode(const SatLibrary* code);
// Power on, program in memory, ready to run it. From a disc: the console first waits until its drive knows the disc, some
// seconds of its time, which pass here as fast as the PC can.
void Start(const Program& program);
void RunFrame(Frame& out);
void Close();                                                // saves what changed
void SaveChanges();                                          // the same, at once; the console goes on afterwards
// A program writes a save byte by byte, and nothing says that it is complete. So RunFrame saves nothing by itself: whoever runs the
// console looks at SaveMark after every frame and calls SaveChanges when the memories have rested (platform/save_rest.h).
uint64_t SaveMark();                                         // changes whenever the internal memory or the cartridge does
std::vector<uint8_t> SaveMemory(SaveKind kind);              // a copy (empty: there is none; the clock has none here either)
void PutSaveMemory(SaveKind kind, const std::vector<uint8_t>& bytes); // puts such a copy back; that is no change to be saved
bool DropChange(SaveKind kind);                              // what changed isn't to be saved. False: nothing had
// Does the running console's backup memory still have its format? If not, the next Start empties it, so what was kept of
// it has to be put away first. (true for a memory that isn't there, and for the clock)
bool MemoryFormatted(SaveKind kind);

// Pads: ports 0 and 1; 0-11 with both multitaps (0-5 on the first socket, 6-11 on the second).
enum PadButton : uint16_t // (Mednafen's order)
{
    kZ = 1 << 0, kY = 1 << 1, kX = 1 << 2, kR = 1 << 3, kUp = 1 << 4, kDown = 1 << 5, kLeft = 1 << 6, kRight = 1 << 7,
    kB = 1 << 8, kC = 1 << 9, kA = 1 << 10, kStart = 1 << 11, kL = 1 << 15
};
void SetPad(unsigned port, bool connected, uint16_t buttons);
void SetMultitap(unsigned socket, bool on); // between Open and Start

// How much ran compiled and how much in the interpreter since Start, for the first processor [0] and the second [1].
struct Counts { uint64_t compiled[2], interpreted[2]; };
Counts CountInstructions();
// A number made from both processors' registers, clocks and caches and from work RAM: equal states give equal numbers.
uint64_t StateHash();

// Work RAM by console address, for tests and tools (elsewhere: 0, and nothing is written).
uint8_t Peek(uint32_t address);
void Poke(uint32_t address, uint8_t value);
inline uint32_t Peek32(uint32_t a) { return uint32_t(Peek(a)) << 24 | Peek(a + 1) << 16 | Peek(a + 2) << 8 | Peek(a + 3); }

} // namespace saturn
