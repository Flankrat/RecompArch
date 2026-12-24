// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// Games of the small consoles (rom_games.h) that are more than one file: discs, and folders of files. This is rom_games.cpp's and
// install.cpp's part for them; the rest of the program asks rom_games.h, which knows both kinds.
//
// Installed they are copies of the player's files, like a GameCube or Wii game's, so his own aren't needed afterwards:
//   image/<name>...          a disc's image under its own names (several discs: image/1/, image/2/ ...)
//   folder/<path>...         a game folder's files
//   program.bin              a disc's main program, for the build step (RomDisc::program)
//   disc/discs.txt           several discs: their main files in order, one a line
//   recomparch_release.txt   besides a one-file game's lines: "main <file>" and "file <bytes> <CRC-32> <file>" for each
#include "rom_games.h"

#include <atomic>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <string>
#include <vector>

struct RomSet
{
    struct File
    {
        std::filesystem::path from;
        std::string to;          // its place in the install, with "/", UTF-8
        uint64_t size = 0;
        bool made = false;       // not a copy of `from`: its bytes come from `read`, and may be more or fewer than `size`
    };
    // Gives a `made` file's bytes, in pieces, to `write`, and stops when that says false; false with error: it can't
    using Write = std::function<bool(const uint8_t*, size_t)>;
    std::function<bool(const File&, const Write& write, std::string& error)> read;
    std::vector<File> files;     // empty: a one-file game (rom.bin)
    std::string main;            // the one the family opens
    std::vector<std::string> discs;
    std::vector<uint8_t> program;
    std::string note;            // the player should know, though it can be installed: "disc 3 of 3 is missing ..."
    uint64_t most = 0;           // what all files together may have once the `made` ones are written (0: kInstallMaxBytes)
    uint64_t Bytes() const
    {
        uint64_t n = program.size();
        for (const File& f : files) n += f.size;
        return n;
    }
};

// The endings of disc images, if a console that is shown takes discs: "cue", ...
std::vector<std::string> RomSet_DiscEndings();
// Whether the file is a disc for one of the consoles that are shown. Lists (.cue, .gdi) and packed images (.chd, .cso, .zso) count as
// such whatever is in them, so that RomSet_ReadDisc can say what is wrong; an .iso, .bin or .img only if one of them knows the disc
bool RomSet_IsDisc(const std::filesystem::path& file);
// Reads a disc, with the game's other discs beside it. false: error says why it can't be played
bool RomSet_ReadDisc(const std::filesystem::path& file, RomInfo& out, RomSet* set, std::string& error);
// The same for a disc whose program the console's own function can't give because it is encrypted (locked_games.h): `what` says what it
// holds, and what.program, encrypted as it is, goes into the ID. The caller puts the readable program into set->program
bool RomSet_ReadOpenedDisc(const RomConsole& console, DiscSource& disc, const std::filesystem::path& file, const RomDisc& what, RomInfo& out,
                           RomSet* set, std::string& error);
// Reads a game folder: `file` is its main file (its CRC-32: crc) and lies `up` folders deep in it. header: the name inside the file.
// leaveOut: says of a file (and its size) that it isn't part of the game: it isn't copied, and doesn't count for the ID
bool RomSet_ReadFolder(const RomConsole& console, const std::filesystem::path& file, int up, uint32_t crc, const std::string& header, RomInfo& out,
                       RomSet* set, std::string& error, const std::function<bool(const std::filesystem::path&, uint64_t)>& leaveOut = {});
// Copies everything into the new install `to`, and adds its lines to the marker's text. done counts the bytes, cancel stops it (both may
// be null). A `made` file is stopped before a piece that would bring the install over `most` or doesn't fit on the drive.
// false: error says why ("writing ...": there)
bool RomSet_Copy(const RomSet& set, const std::filesystem::path& to, std::string& marker, std::atomic<uint64_t>* done, const std::atomic<bool>* cancel,
                 std::string& error);
// The marker's lines for a new install whose files are already in `to`/folder (`main` is one of them): each is read for its CRC-32
bool RomSet_ListInstall(const std::filesystem::path& to, const std::string& main, std::string& marker, const std::atomic<bool>* cancel, std::string& error);
// An install's main file by its marker, "" for a one-file game; and whether all its files are there with their sizes
std::string RomSet_MainOf(const std::filesystem::path& install);
bool RomSet_CheckInstall(const std::filesystem::path& install, bool& missing, std::string& problem);
// Reads every file of an install and compares it with the CRC-32 it had when it was copied (Install_FullCheck)
bool RomSet_FullCheck(const std::filesystem::path& install, std::atomic<uint64_t>& done, std::atomic<uint64_t>& total, const std::atomic<bool>& cancel,
                      std::string& problem);

// (rom_games.cpp) The title and region in a file's name
void Rom_NameOf(const std::filesystem::path& file, RomInfo& out);
// (rom_games.cpp) What a disc that no console here takes is, by the first 2 KB of its data: "a Mega-CD (Sega CD) disc, ..."; nullptr: not known
const char* Rom_InsteadOfDisc(const uint8_t* first, size_t size);
// (rom_games.cpp) What the player is told about a PlayStation's disc as long as none can be played
std::string Rom_PlayStationDiscSays();
// (rom_games.cpp) Whether a file, or the track file that a .cue names first, is one, without opening it as a disc; false once a console takes them
bool Rom_IsPlayStationDisc(const std::filesystem::path& file);
