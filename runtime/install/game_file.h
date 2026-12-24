// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// A game file as it is handed to the installer. On a PC that is a path. The Android app may not open
// the player's files by their paths: Android gives it an open file, and the program gets
// "/proc/self/fd/<n>", which has no name and which it may not even open a second time. So that nothing
// that takes a game file has to know:
//   its name       the app says what the file is called while it is open (GameFile_Named);
//   its contents   read through the open file itself (GameFile_Open, GameFile_Read);
//   its console    told by the format's own marks (GameFile_Kind): a name can be missing or wrong.
// A console whose files are found by their endings uses GameFile_Name(file) where it would use
// file.filename(), and looks at the contents when that name has no ending it knows.
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <string>

// While it lives, `opened` (a "/proc/self/fd/<n>") is called `name` (as Android shows it, UTF-8)
class GameFile_Named
{
public:
    GameFile_Named(const std::filesystem::path& opened, const std::string& name);
    ~GameFile_Named();
    GameFile_Named(const GameFile_Named&) = delete;
    GameFile_Named& operator=(const GameFile_Named&) = delete;

private:
    std::string m_opened;
};

// The file's name without its folders ("Kite (World).gb"), UTF-8: the one given above, else the path's
// own; "" for an open file nobody named
std::filesystem::path GameFile_Name(const std::filesystem::path& file);
// The descriptor of a "/proc/self/fd/<n>"; -1 for an ordinary path
int GameFile_Descriptor(const std::filesystem::path& file);

// The endings of disc images the installer reads (install.cpp) and the library looks for, small letters. The
// consoles whose games are one file have theirs in rom_games.h; crash reports hide the names of both (report_names.h)
inline constexpr const char* kDiscImageEndings[] = { ".iso", ".rvz", ".wia", ".wbfs", ".ciso", ".gcz", ".nfs", ".xiso", ".gcm" };
inline constexpr const char* kPickedImageEnding = ".tgc";   // only taken when the player picks it

// Opens it for reading (binary); null when it can't be. An open file is opened again where that is
// allowed, else read through the descriptor (which then shares its position: one reader at a time)
FILE* GameFile_Open(const std::filesystem::path& file);
// Up to size bytes from offset on; how many there were (0 also when it can't be read)
size_t GameFile_Read(const std::filesystem::path& file, uint64_t offset, void* out, size_t size);
uint64_t GameFile_Size(const std::filesystem::path& file);   // (0 also when it can't be told)

// What a file's contents say it is
struct GameFileKind
{
    const char* console;   // consoles.h id: "gc"; nullptr: not a game file of a kind we know
    const char* name;      // for the player, also of a console this program doesn't have: "GameCube"
};
// from its first bytes (kGameFileStart of them are enough) and its whole size
inline constexpr size_t kGameFileStart = 0x8100;
GameFileKind GameFile_KindOf(const uint8_t* start, size_t have, uint64_t size);
GameFileKind GameFile_Kind(const std::filesystem::path& file);
