// SPDX-License-Identifier: GPL-3.0-or-later
// The disc in the running console. Reading the player's image file is not done here: that is the shared reader's work
// (runtime/disc, one for all consoles). It gives sectors; this gives the console's drive what it expects around them:
// the table of contents and the Q channel, the position information a real drive reads next to every sector.
#pragma once
#include <cstdint>
#include <memory>
#include <vector>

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
