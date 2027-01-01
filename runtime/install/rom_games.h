// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// The small consoles' games: most are one file, a cartridge (Game Boy...) or a program; some consoles
// have discs or game folders (rom_sets.h). A console is one row of the table in rom_games.cpp: its names, its file
// endings and how its games are told from other files; a console whose family is a library beside
// the program has its row in library_consoles.h. Installing, checking, listing, building and
// starting such games work the same for all of them, from that row.
//
// There is no list of known games: each file the player has is a game of its own, named by its
// contents. Its ID is the console's letters and the file's CRC-32 ("GB1A2B3C4D"), so two versions
// of a game never share an install, a code library or a save. The hub lists them as experimental
// games (local_games.h).
//
// An install is games/<Name>/game/<ID>/:
//   rom.bin                  the game file, unchanged (kRetroGameFile)
//   recomparch_release.txt   the ID, then "console", "title" and "region" lines
//   disc/source_image.txt    where the file was
// A disc or a folder has its files there instead of rom.bin (rom_sets.h); its ID is made from them.
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

struct GameInfo;
struct DiscSource;   // disc/disc_image.h
struct RomDisc;      // rom_disc.h
struct RomSet;       // rom_sets.h

// The game file's name in an install, whatever the console (retro_family.cpp opens it)
inline constexpr const char* kRetroGameFile = "rom.bin";
// A disc's main program there, for the build step
inline constexpr const char* kRomProgramFile = "program.bin";

inline constexpr size_t kRomStart = 0x200;
// The largest file of most of these consoles, and as much of a larger one as `recognise` gets to see
inline constexpr uint64_t kRomWhole = 64ull << 20;

struct RomConsole
{
    const char* console;      // its games' GameInfo::console: "gb"
    const char* name;         // for the player: "Game Boy"
    const char* core;         // the family that plays them: "core_gb" (retro_family.h RetroFamilyDef)
    const char* family;       // that family's id, its settings' section: "gb"
    const char* idPrefix;     // "GB" (an ID is this and 8 digits, so its length tells "GB" from "GBC")
    const char* extensions;   // ".gb .gbc"
    int pads;                 // how many controllers it takes
    float color[3];           // its badge in the game list
    // whether the file is one of its games; headerTitle: the name inside it ("" if none)
    bool (*recognise)(const uint8_t* rom, size_t size, std::string& headerTitle);
    // true while the console can't play a game's disc yet: the hub leaves it out (RomConsole_At)
    bool unfinished;
    // for endings that other files have too (".bin", ".md"): whether its first kRomStart bytes are a
    // game's. nullptr: the ending is enough
    bool (*starts)(const uint8_t* first, size_t size) = nullptr;
    // what a file that isn't one of its games is instead, for the player ("a Mega-CD disc"); nullptr: not known
    const char* (*instead)(const uint8_t* rom, size_t size) = nullptr;
    // one of its games that can't be played all the same: why, a whole sentence for the player; nullptr: it can. Asked
    // before anything is installed, so that he doesn't hear it only when he starts the game
    const char* (*refuse)(const uint8_t* rom, size_t size) = nullptr;
    // no game of it is larger. Over kRomWhole, `recognise` and the others get the file's own size, but only its first
    // kRomWhole bytes
    uint64_t largest = kRomWhole;
    // "": its family is in this program. Else the library beside the program that holds it, without its ending
    // ("recomparch_saturn"; library_consoles.h)
    const char* library = "";
    // for the player, on its settings page: what the PC controller's parts are on this console, as its family reads them
    // (its Buttons() or ReadPad()): whole sentences, starting small, as they come behind "The PC controller: ". Every console
    // the hub shows has one (tools/rom_test)
    const char* buttons = "";
    // For a console with discs: whether this is one of its discs, by what is on it, and then what it holds (rom_disc.h).
    // nullptr: it takes none
    bool (*disc)(DiscSource& disc, RomDisc& out) = nullptr;
    // For a console whose games can be folders of files: how many folders up from this file, which is one of its games' main
    // files, the game's own folder is: 1 the one it lies in. 0: the file is the whole game. Everything in that folder is
    // installed, so more than 0 only if it surely belongs to the game
    int (*folder)(const std::filesystem::path& file) = nullptr;
    // "": a game's code is built before it is played. Else a yes-or-no setting of its family ("nds.compiled"): while it is off,
    // its games play right after they are installed, interpreted, and nothing asks for a build (cpu/rom_build.h RomBuild_Wanted)
    const char* compiledSetting = "";
    // For a console with `folder`, when a game's folder can hold several programs: the one the game starts with, whichever of them is given, so
    // that it is one game with one ID (and is listed once). nullptr: a game has one main file
    std::filesystem::path (*program)(const std::filesystem::path& file) = nullptr;
    // For a console with `folder`, when a game's main file is installed by itself although it may need more: what the player should know then, whole
    // sentences for RomSet::note. "" or nullptr: nothing
    std::string (*note)(const std::filesystem::path& file) = nullptr;
    // For a console with `folder` whose games were installed from their main file alone at first (the PlayStation 2's programs): a game keeps the
    // ID and the name that file gives it, with its folder or without, so that one that is installed already stays the same game with the same
    // saves, and gets its other files when it is installed again. A folder that can't be taken is no reason to refuse the file then
    bool folderKeepsId = false;
};
// The consoles this program plays (null past the last one). Unfinished ones are left out, so the hub neither offers nor
// lists them, unless RECOMP_UNFINISHED_CONSOLES=1 is set (for tests and the lanes' own runs)
const RomConsole* RomConsole_At(size_t i);
// The file endings of the consoles that are shown (RomConsole_At), each once and without its dot: "gb", "gbc". The file
// dialogs offer these, so a hidden console's files aren't offered either
std::vector<std::string> Rom_Endings();
// The console of an installed game; null for every other kind of game
const RomConsole* RomConsole_Of(const GameInfo* game);

// What a game file is
struct RomInfo
{
    std::string id;
    std::string title;         // from the file's name ("Tetris (World).gb": Tetris), else the header
    std::string region;        // from the file's name ("World"), or ""
    const RomConsole* console = nullptr;
};
// Whether the file is named like one of these consoles' games. Only where other files have that ending
// too are its first bytes looked at. Discs: rom_sets.h RomSet_IsDisc.
bool Rom_IsFile(const std::filesystem::path& file);
// Reads a game file; false with why it isn't one. Only its first kRomWhole bytes are ever in memory: the rest is read
// through for the ID and forgotten. contents (may be null): the file, or nothing when it is larger than that (Rom_Copy).
// set (may be null): the files of a disc or a game folder (then contents stays empty), or none
// The ID of such a larger one is kept while the program runs, so that a file of gigabytes is read through once. done and
// cancel as with Rom_Copy
bool Rom_Read(const std::filesystem::path& file, RomInfo& out, std::string& error, std::vector<uint8_t>* contents = nullptr,
              RomSet* set = nullptr, std::atomic<uint64_t>* done = nullptr, const std::atomic<bool>* cancel = nullptr);
// For a file that nothing here could open: what it is, or which file to take instead, as a sentence without its full stop, if
// one of the consoles that are shown knows (RomConsole::instead by its first 2 KB, LibraryConsole::otherFiles by its ending), or if
// it is a PlayStation's disc; else "". Only the start is read, so the file may be a disc's image of any size. For a file that is
// named like a game here (Rom_IsFile) but can't be played: Rom_Read's reason.
std::string Rom_Instead(const std::filesystem::path& file);
// For a file that nothing here could open: the console it is for when RecompArch can't play that console's games yet
// (unsupported_consoles.h), and a whole sentence about it. Both "" for every other file. Only small pieces of it are read
struct RomUnsupported { std::string console, why; };
RomUnsupported Rom_Unsupported(const std::filesystem::path& file);
// The same without the ID (empty, unless it has to serve as the title), for which the whole file must be read
bool Rom_Look(const std::filesystem::path& file, RomInfo& out, std::string& error);
// Copies a game file in pieces, checking that it still is the one with this ID. done counts the bytes, cancel stops it (both
// may be null). False: error says why
bool Rom_Copy(const std::filesystem::path& from, const std::filesystem::path& to, const std::string& id, std::atomic<uint64_t>* done,
              const std::atomic<bool>* cancel, std::string& error);
// Whether this is the ID of such a game, and of which console (null: none)
bool Rom_IsId(const std::string& id);
const RomConsole* RomConsole_OfId(const std::string& id);
// The region in a file's name, as RomInfo::region (the file isn't opened)
std::string Rom_RegionOf(const std::filesystem::path& file);

// The text of an install's recomparch_release.txt, and what one says; false if it isn't such a
// game's (or of a console this program doesn't play)
std::string Rom_MarkerText(const RomInfo& rom);
bool Rom_ReadInstall(const std::filesystem::path& data, RomInfo& out);
// The line an install's marker has besides for a file over kRomWhole, once that file has been checked: its size and time
std::string Rom_CheckedLine(const std::filesystem::path& file);
// Whether the installed file is there and is the one its ID names; false with the problem
// (missing: it isn't there at all). The hub asks at every click on a game, so a file over kRomWhole is only read through
// when its size or time isn't the one it was checked with. full: the player asked for a check, so the file is always read,
// whatever is known about it (not on the hub's own thread: it takes seconds). done counts the bytes; a cancel ends it, and
// the result says nothing then
struct RomFullCheck
{
    std::atomic<uint64_t>& done;
    const std::atomic<bool>& cancel;
};
bool Rom_CheckInstall(const std::filesystem::path& data, const std::string& id, bool& missing, std::string& problem,
                      const RomFullCheck* full = nullptr);
// The file of an install that the console's family opens: rom.bin, or a disc's image or a folder's main file; and the one its
// build step gets, which for a disc is its main program
std::filesystem::path Rom_MainFile(const std::filesystem::path& data);
std::filesystem::path Rom_ProgramFile(const std::filesystem::path& data);
