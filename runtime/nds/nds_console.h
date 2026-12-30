// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// nds_console.h: one Nintendo DS with a game in it, without a window, files or real time: give it the
// buttons, let it run for one picture, take the picture and the sound. The hardware is melonDS's
// (melonds/); its processors run the game's code compiled ahead of time (nds_code.h) or interpreted. None of melonDS's own types show here.
//
// The system files are free replacements that come with melonDS (FreeBIOS, a made-up firmware): no
// file of a console is needed, looked for or accepted. The microphone hears silence and the radio
// finds nobody. Several consoles can exist at once; each is used by one thread at a time.
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

struct NdsCodeModule;     // nds_code.h: a game's code, compiled ahead of time

// A game file in memory, with room up to the next power of two (zeros), as melonDS wants a cartridge: it takes such
// memory as it is and would copy any other
struct NdsFileData
{
    std::unique_ptr<uint8_t[]> bytes;
    size_t size = 0, room = 0;
    static NdsFileData Make(size_t size);   // (all zeros)
};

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
    // save: what Save() gave last time, or nothing; saveNotes: what SaveNotes() gave with it, or nothing;
    // saveSize: the size of the game's save memory if the player has chosen it, or 0; code: this game's,
    // compiled ahead of time (tools/nds_recomp.py). What isn't in it is interpreted, and the result is the same either way
    // The first form takes the file over: 512 MB of it needn't be in memory twice.
    static std::unique_ptr<NdsConsole> Open(NdsFileData&& rom, const std::vector<uint8_t>& save,
                                            const Clock& clock, std::string& error,
                                            const std::vector<uint8_t>& saveNotes = {}, size_t saveSize = 0,
                                            const NdsCodeModule* code = nullptr);
    static std::unique_ptr<NdsConsole> Open(const std::vector<uint8_t>& rom, const std::vector<uint8_t>& save,
                                            const Clock& clock, std::string& error,
                                            const std::vector<uint8_t>& saveNotes = {}, size_t saveSize = 0,
                                            const NdsCodeModule* code = nullptr);
    virtual ~NdsConsole() = default;

    virtual void Run(const Input& in) = 0;             // one picture's time
    virtual const uint32_t* Picture() const = 0;       // kWidth x kHeight, 0xXXRRGGBB, until the next Run
    virtual const int16_t* Sound(size_t& pairs) = 0;   // left, right since the last call, at kSoundRate
    virtual void Reset() = 0;                          // off and on again; the save stays
    // Whether the 3D picture is drawn by a thread of its own beside the console: from Open() on where the PC has more than one
    // processor. The picture is the same either way
    virtual void DrawBeside(bool on) = 0;
    virtual bool DrawsBeside() const = 0;
    virtual const char* Stopped() const = 0;           // why the console switched itself off, or nullptr

    // How a cartridge's save memory works shows only while the game uses it (nds_save.h). Until SaveKnown(),
    // Save() is the save as it was, or empty for a new game, and what the game has saved since is only in
    // SaveNotes(): both belong on the disk.
    virtual uint64_t SaveMark() const = 0;             // changes whenever one of them does
    virtual std::vector<uint8_t> Save() const = 0;     // empty: the game has none
    virtual bool SaveKnown() const = 0;
    virtual bool SaveCertain() const = 0;              // no other kind of save memory is possible any more; SaveKnown() alone can be a (good) guess
    virtual bool SaveDoubtful() const = 0;             // the game may have misread its save at this start, and has written since
    virtual std::vector<uint8_t> SaveDropped() = 0;    // notes with what the game wrote after misreading its save, once; or nothing
    // saveFile: what is on the disk; own: written by RecompArch. Empty: too much
    virtual std::vector<uint8_t> SaveNotes(const std::vector<uint8_t>& saveFile, bool own = false) const = 0;
    virtual bool SaveNotesJoin() const = 0;            // several notes one after the other say "one of these saves": for the moment in which one replaces the other
    enum class Notes { None, Used, UsedAndOwn };       // the ones given to Open(): not for this save; taken over; and it was RecompArch that wrote the save
    virtual Notes NotesTaken() const = 0;
    virtual int SaveKindChanges() const = 0;           // how often the save memory turned out to be another kind
    virtual int SaveRestarts() const = 0;              // and the console was switched off and on for that

    // Instructions run so far, by processor (ARM9, ARM7), if there is compiled code
    struct CodeCounts { uint64_t compiled[2] = {}, interpreted[2] = {}; };
    virtual CodeCounts Counts() const = 0;

    // For tests: a word of main memory, and one number for all of main memory
    virtual uint32_t MemoryWord(uint32_t address) const = 0;
    virtual uint64_t MemoryHash() const = 0;
};
