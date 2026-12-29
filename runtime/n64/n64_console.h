/* SPDX-License-Identifier: GPL-3.0-or-later */
/* The Nintendo 64 as the rest of RecompArch sees it. The hardware is ares's (ISC); this header hides all of it. One
 * console per process, as in ares. Nothing here reads files: the caller hands over the game and gets the saves.
 *
 * No file from the console is needed. The console's own start-up program sets up the memory chips, copies the
 * cartridge's loader and jumps to it; the loader copies the game and starts it. n64core::Start leaves the machine in the
 * state after that (Start::Game), or before the cartridge's loader (Start::Loader: homebrew whose loader does more
 * than copy, such as libdragon's; Start::Auto recognises it). */
#pragma once
#include <cstdint>
#include <functional>
#include <span>
#include <string>
#include <vector>

#include "n64_processor.h"

namespace n64core
{
enum class StartAt { Auto, Game, Loader };
enum class SaveType { None, Eeprom4k, Eeprom16k, Sram, Sram3, Sram4, Flash };   /* Sram3, Sram4: three and four chips of 32 KB */

struct Options
{
    StartAt start = StartAt::Auto;
    uint32_t entry = 0;          /* where the game's first megabyte goes and starts; 0: the header's address */
    SaveType save = SaveType::None;
    bool expansion_pak = true;   /* 8 MB instead of 4 MB */
    bool pal = false;
    bool own_processor = false;  /* RecompArch's VR4300 (n64_processor.h); off: ares's */
    const N64Game* code = nullptr; /* the game's compiled code for it; none: interpreted. Must stay loaded until Stop */
    bool live_recompiler = false; /* ares's own, for its processor and the signal processor; off: its interpreters */
    bool live_signal_processor = false; /* the same for the signal processor alone */
    bool renderer = false;       /* the drawing chip on the graphics card (Vulkan); off, or no card: only what the processor draws */
    unsigned scale = 1;          /* 2, 4: draw that much finer than the console */
    unsigned pads = 1;           /* how many controllers are plugged in (0-4) */
    bool rumble_paks = false;    /* each with a Rumble Pak in it */
    bool settled_pictures = false; /* for tests: RunFrame waits for its picture, which a thread of ares's hands over. Without, TakePicture
                                      may still give the one before, as the PC's load has it */
    std::vector<uint8_t> save_data;
};
struct Pad
{
    int8_t x = 0, y = 0;         /* the stick, up and right positive */
    bool a = false, b = false, z = false, start = false, l = false, r = false;
    bool up = false, down = false, left = false, right = false;
    bool c_up = false, c_down = false, c_left = false, c_right = false;
};
struct Picture { std::vector<uint32_t> pixels; unsigned width = 0, height = 0; };   /* 0xAARRGGBB */

/* rom: big-endian, as tools/n64/n64_rom.py writes it. False with a sentence in `error` when it can't start. */
bool Start(std::span<const uint8_t> rom, const Options& options, std::string& error);
void Stop();
void RunFrame();                                 /* until the next picture; RecompArch's processor: a twentieth of a second at most */
bool Renders();                                  /* the drawing chip draws (known after the first RunFrame) */
uint64_t Instructions();                         /* that RecompArch's processor has run, and those that weren't compiled */
uint64_t Interpreted();
std::vector<Load> Missed();
void SetPad(unsigned port, const Pad& pad);
bool Rumbles(unsigned port);                     /* the pad's motor has run since the last call, or still does */
Picture TakePicture();
std::vector<int16_t> TakeSound(unsigned& rate);  /* left, right, left ... since the last call */
std::vector<uint8_t> Save();                     /* the cartridge's save memory as it is now */
uint64_t SaveMark();                             /* a number that changes with it; quicker than Save */
constexpr size_t kLogMost = 64 * 1024;
std::string TakeLog();                           /* what the program printed (homebrew debug output), the last kLogMost characters at most */

/* For tests: the processor as it is between two instructions, and memory as the processor sees it. */
struct CpuState { uint64_t pc, hi, lo, r[32], f[32]; uint32_t status, cause, fcr31; uint64_t epc; };
CpuState Cpu();
bool ReadMemory(uint32_t address, uint8_t* out, size_t size);
void SetMessages(std::function<void(const std::string&)> to);
}
