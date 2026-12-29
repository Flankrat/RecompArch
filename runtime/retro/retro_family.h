// SPDX-License-Identifier: GPL-3.0-or-later
// retro_family.h: what every small console needs to be a console family of the hub
// (family/family.h), written once: opening the game file and its compiled code, running at the
// console's own speed, handing over pictures, sound and rumble, reading the pads, keeping the
// cartridge's saves with backups, noting missed code, pause / reset / stop.
//
// A console brings a RetroConsole (what it does with one picture's worth of time) and a
// RetroFamilyDef (its names and settings rows), and gets its RaFamily table from
// RetroFamily<def>(). It opens no window, device or file itself.
#pragma once

#include "family/family.h"
#include "install/rom_games.h"   // kRetroGameFile
#include "retro/retro_code.h"

#include <cstdint>
#include <filesystem>
#include <memory>
#include <string>
#include <vector>

constexpr uint32_t kRetroMaxPads = 8;

// What a console is opened with
struct RetroGame
{
    std::vector<uint8_t> file;      // the game file, whole
    std::filesystem::path image;    // or the disc image to play (RetroFamilyDef::discs); `file` is empty then
    void* library = nullptr;        // the game's compiled code, loaded; nullptr: none (interpreted)
    // a function or table the library exports, or nullptr
    void* (*symbol)(void* library, const char* name) = nullptr;
    // one of the family's settings rows, e.g. Setting("colours"); "" when there is none
    std::string Setting(const char* key) const;
    const RaHost* host = nullptr;
    const char* family = "";
};

// One finished picture; its size may change from one to the next
struct RetroPicture
{
    const uint32_t* pixels = nullptr;   // 0xAARRGGBB, rows from the top; valid until the next Run
    uint32_t width = 0, height = 0;
    uint32_t pitch = 0;                 // pixels from one row to the next; 0: width
    float aspect = 0;                   // the shape on screen; 0: width / height
};

// One picture's sound, left and right in turn
struct RetroSound
{
    const int16_t* samples = nullptr;
    size_t pairs = 0;
    uint32_t rate = 48000;
};

class RetroConsole
{
public:
    // Defined in retro_family.cpp, not here: as the class's first virtual function written out of line it is its "key function",
    // so its type information and table are made in that one file, not again in every console's library.
    virtual ~RetroConsole();
    // Ready to run. false: error says why, in words for the player. A game whose compiled code
    // doesn't fit still opens (note: why it is interpreted).
    virtual bool Open(const RetroGame& game, std::string& error, std::string& note) = 0;
    // Runs until the next picture is finished, with these pads held
    virtual void Run(const RaPad* pads, uint32_t count) = 0;
    virtual RetroPicture Picture() const = 0;
    virtual RetroSound Sound() = 0;
    virtual double PicturesPerSecond() const = 0;
    virtual void Reset() = 0;
    virtual uint32_t Pads() const { return 1; }
    // 0..1 for a pad's motor during the last picture
    virtual double Rumble(uint32_t /*pad*/) const { return 0; }
    // The saves, in the usual .sav format. SaveMark: a number that changes with their contents;
    // SaveRead empty: this game keeps nothing.
    virtual uint64_t SaveMark() const { return 0; }
    virtual std::vector<uint8_t> SaveRead() { return {}; }
    virtual void SaveWrite(const std::vector<uint8_t>& /*data*/) {}
    // Whether a save file is one of the save memory the game has now. false: SaveWrite would cut it (another kind of memory is set
    // for the game), so the kit puts the file aside under a name of its own instead, and tells the player. Backups it says no to
    // aren't counted among the newest few that are kept.
    virtual bool SaveFits(const std::vector<uint8_t>& /*data*/) { return true; }
    // The settings that can change while playing were saved
    virtual void ApplySettings(const RetroGame& /*game*/) {}
    virtual RetroCounts Counts() const { return {}; }
    // Its processors' tables, whose missed code is noted when the game ends
    virtual std::vector<RetroCode*> Code() { return {}; }
};

struct RetroFamilyDef
{
    const char* id;        // "gb": its settings' prefix
    const char* name;      // "Game Boy"
    const char* core;      // the games' core: "core_gb"
    const RaSetting* settings;
    uint32_t settingCount;
    std::unique_ptr<RetroConsole> (*make)();
    bool discs = false;    // it takes disc images too: a game may be RetroGame::image instead of a file
};

// ---- the parts of the family's table that are the same for all
RaGame* RetroFamily_Open(const RetroFamilyDef& def, const RaHost* host, const RaGameInfo* game, char* err, size_t errSize);
int RetroFamily_Start(RaGame* game);   // runs the game on the calling thread; returns after stop
int RetroFamily_Pause(RaGame* game, int paused);
RaRunState RetroFamily_State(RaGame* game);
int RetroFamily_Reset(RaGame* game);
int RetroFamily_ApplySettings(RaGame* game);
// Saves, and returns when that is done. A game in the middle of a save runs on for up to 2 s, unseen (platform/save_rest.h)
int RetroFamily_Stop(RaGame* game);
int RetroFamily_Status(RaGame* game, char* out, size_t outSize);
// Frees a game. Not in the RaFamily table: the program runs one game per process and the host
// ends the process after stop (family_core.cpp keeps the game until then). For tests and tools
// that open several games in one process. Only when start has returned or was never called;
// what stop would keep (the save, the notes) is kept first if stop never came. nullptr: nothing.
void RetroFamily_Close(RaGame* game);

// The family's table for this program (nullptr for another interface version)
template <const RetroFamilyDef& Def>
const RaFamily* RetroFamily(uint32_t hostAbi)
{
    static const RaFamily table = {
        sizeof(RaFamily), RA_FAMILY_ABI, Def.id, Def.name, Def.settings, Def.settingCount,
        [](const RaHost*, const RaGameInfo* g) -> int { return g && g->core && std::string(g->core) == Def.core ? 1 : 0; },
        [](const RaHost* h, const RaGameInfo* g, char* e, size_t n) -> RaGame* { return RetroFamily_Open(Def, h, g, e, n); },
        RetroFamily_Start, RetroFamily_Pause, RetroFamily_State, RetroFamily_Reset, RetroFamily_ApplySettings,
        RetroFamily_Stop, RetroFamily_Status, nullptr, nullptr,
    };
    return hostAbi == RA_FAMILY_ABI ? &table : nullptr;
}

// The list of missed code in a game's folder, which the next build reads
extern const char* const kRetroMissedFile;
