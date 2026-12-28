// SPDX-License-Identifier: GPL-3.0-or-later
// ps1_image.h: a player's disc image as a PlayStation disc, on top of the reader all disc consoles share (runtime/disc:
// .cue/.bin, .chd, .iso, .cso ...). Knows such a disc from other consoles', finds what it starts, and hands it to the core's
// drive. Nothing is decrypted: these discs aren't encrypted.
//
//   std::string error;
//   auto disc = Ps1Image_Open(path, error);          // nullptr: `error` is a sentence for the player
//   ps1_play_open_disc(&disc->reader, disc->Region(), disc->stack, disc->program.data(), ...);     (ps1_play.h)
//
// A game of several discs: open the next one's image, ps1_machine_disc_put(nullptr, nullptr) opens the lid, and half a second
// or so later ps1_machine_disc_put(&next->reader, next->Region()) closes it with the other disc in.
#pragma once

#include "disc/disc_image.h"

extern "C"
{
#include "ps1/ps1_machine.h"
}

#include <cstdint>
#include <filesystem>
#include <memory>
#include <string>
#include <vector>

struct Ps1Image
{
    std::string id;                  // "SLUS-01234" from the program's name on the disc; "" when that isn't in the usual form (homebrew)
    std::string start;               // the program's path on the disc: "SLUS_012.34", "DEMO/MAIN.EXE"
    std::string volume;              // the disc's own name, "" if it has none
    std::string region;              // the four letters the drive reads off a licensed disc, "SCEA"; "" where the disc has no such text
    bool european = false;           // 50 pictures a second
    uint32_t stack = 0;              // what SYSTEM.CNF says; 0: nothing
    std::vector<uint8_t> program;    // the program, whole: a PS-X EXE
    Ps1DiscReader reader = {};       // for ps1_machine_disc_put; good as long as this object lives

    const char* Region() const { return region.empty() ? nullptr : region.c_str(); }

    std::shared_ptr<DiscSource> source;
    std::vector<Ps1DiscTrack> tracks;
    Ps1Image() = default;
    Ps1Image(const Ps1Image&) = delete;             // (`reader` points into it)
    Ps1Image& operator=(const Ps1Image&) = delete;
};

// Whether an opened image is a PlayStation disc (not a PlayStation 2 one): for telling the consoles' discs apart. Reads a few sectors.
bool Ps1Image_Recognise(DiscSource& disc);
// Opens an image of one. Never throws.
std::unique_ptr<Ps1Image> Ps1Image_Open(const std::filesystem::path& path, std::string& error);
// How many sectors consoles have read off discs since the program started, for the log
uint64_t Ps1Image_SectorsRead();
// The same with an image that is open already
std::unique_ptr<Ps1Image> Ps1Image_Of(std::shared_ptr<DiscSource> disc, std::string& error);
