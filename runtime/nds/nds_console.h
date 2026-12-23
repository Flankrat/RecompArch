// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// nds_console.h: one Nintendo DS with a game in it, without a window, files or real time: give it the
// buttons, let it run for one picture, take the picture and the sound. The hardware is melonDS's
// (melonds/), its processors still interpreted. None of melonDS's own types show here.
//
// The system files are free replacements that come with melonDS (FreeBIOS, a made-up firmware): no
// file of a console is needed, looked for or accepted. The microphone hears silence and the radio
// finds nobody. Several consoles can exist at once; each is used by one thread at a time.
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

class NdsConsole
{
public:
    static constexpr int kWidth = 256, kHeight = 384;   // both screens, the upper one first
    static constexpr int kScreenHeight = 192;
    static constexpr double kPicturesPerSecond = 33513982.0 / (355 * 6 * 263);   // 59.83
    static constexpr uint32_t kSoundRate = 48000;

    enum Button : uint32_t
    {
        kA = 1, kB = 2, kSelect = 4, kStart = 8, kRight = 0x10, kLeft = 0x20, kUp = 0x40, kDown = 0x80,
        kR = 0x100, kL = 0x200, kX = 0x400, kY = 0x800
    };
    struct Input
    {
        uint32_t buttons = 0;       // Button bits held
        bool touching = false;      // a finger on the lower screen, at
        int touchX = 0, touchY = 0; // 0..255, 0..191
    };
    struct Clock                    // the date and time the console starts with
    {
        int year = 2026, month = 1, day = 1, hour = 12, minute = 0, second = 0;
    };

    // nullptr: `error` says why in words for the player. rom: the whole .nds file, not encrypted;
    // save: what Save() gave last time, or nothing
    static std::unique_ptr<NdsConsole> Open(const std::vector<uint8_t>& rom, const std::vector<uint8_t>& save,
                                            const Clock& clock, std::string& error);
    virtual ~NdsConsole() = default;

    virtual void Run(const Input& in) = 0;             // one picture's time
    virtual const uint32_t* Picture() const = 0;       // kWidth x kHeight, 0xXXRRGGBB, until the next Run
    virtual const int16_t* Sound(size_t& pairs) = 0;   // left, right since the last call, at kSoundRate
    virtual void Reset() = 0;                          // off and on again; the save stays
    virtual const char* Stopped() const = 0;           // why the console switched itself off, or nullptr

    virtual uint64_t SaveMark() const = 0;             // changes whenever the game writes its save
    // Empty: the game has none. How a cartridge's save memory works shows only while the game uses it
    // (nds_save.h): as long as SaveKnown() is false, what Save() gives mustn't be written to a file.
    virtual std::vector<uint8_t> Save() const = 0;
    virtual bool SaveKnown() const = 0;

    // For tests: a word of main memory, and one number for all of main memory
    virtual uint32_t MemoryWord(uint32_t address) const = 0;
    virtual uint64_t MemoryHash() const = 0;
};
