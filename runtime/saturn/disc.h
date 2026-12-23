// SPDX-License-Identifier: GPL-3.0-or-later
// The disc in the running console. Reading the player's image file is not done here: that is the shared reader's work
// (runtime/disc, one for all consoles). It gives sectors; this gives the console's drive what it expects around them:
// the table of contents and the Q channel, the position information a real drive reads next to every sector.
#pragma once
#include <cstdint>
#include <filesystem>
#include <memory>
#include <string>
#include <vector>

#include "saturn.h"

namespace saturn {

struct DiscTrack
{
    bool data;        // else music
    int32_t start;    // the first sector (index 1), counted from the disc's first one behind the lead-in's two seconds
    uint32_t pregap;  // sectors before it that are already this track's (index 0)
};

// A disc image. Called on the thread that runs the console.
struct DiscImage
{
    virtual ~DiscImage() = default;
    virtual const std::vector<DiscTrack>& tracks() const = 0; // in order, the first is track 1; at most 99
    virtual uint32_t sectors() const = 0;                     // of the whole disc
    // A sector as it is on the disc: 2352 bytes. False: the image doesn't hold that (only the 2048 bytes a program sees, or
    // the file is cut off).
    virtual bool read_raw(uint32_t sector, uint8_t out[2352]) = 0;
    virtual bool read_data(uint32_t sector, uint8_t out[2048]) = 0;
};

// The player's image file (disc_files.cpp). nullptr: `error` is one sentence for the player, without a full stop.
std::shared_ptr<DiscImage> OpenDiscFile(const std::filesystem::path& path, std::string& error);

// What a disc says about itself, and its first program ready to be started (disc_start.cpp).
struct DiscStart
{
    std::string title, maker, product, version, file; // file: the first program's name
    std::string areas;                // J Japan, T Asia, U North America, B South America, K Korea (60 Hz); E Europe, A Asia, L South America (50 Hz)
    int number = 1, count = 1;        // this disc's number in the game, and how many it has
    char id[16] = {};                 // the header's product number and version as they stand there
    uint32_t master_stack = 0, slave_stack = 0;
    Program program;
};
// False: this can't be started; `error` says why, for the player.
bool ReadDiscStart(DiscImage& disc, DiscStart& out, std::string& error);
// Which of a disc's regions the console takes if the player chose none (0: the disc names none)
char PreferredArea(const std::string& areas);
inline bool AreaIs50Hz(char area) { return area == 'E' || area == 'A' || area == 'L'; }

// What a game needs beyond the normal console, from Mednafen's lists (mednafen/ss/db.cpp).
struct GameNeeds
{
    int cartridge_mb = 0;             // a memory cartridge: 1 or 4
    std::string other_cartridge;      // one that isn't supported yet: what it is
    Config::Cache cache = Config::Cache::Data;
    uint32_t quirks = 0;              // Config::quirks
};
GameNeeds NeedsOf(const DiscStart& disc);

// Puts a disc in (nullptr: opens the lid). Between Open and Close, also while a program runs. Throws std::exception if the
// table of contents makes no sense. The image stays in use until the next call or RemoveDisc.
void InsertDisc(std::shared_ptr<DiscImage> image);
// Forgets the disc without opening the lid; after Close.
void RemoveDisc();
// How many sectors the drive wanted and the image couldn't give, since InsertDisc. The console gets zeros for them.
uint32_t UnreadableSectors();

// What the drive gets for a sector (-150 and up): 2352 bytes, then 96 with the Q channel in bit 6. For tests.
bool DriveSector(int32_t sector, uint8_t out[2352 + 96]);

} // namespace saturn
