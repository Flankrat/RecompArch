// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// "Add to Steam": a game of the hub as a non-Steam game in Steam's library, so it starts
// from Steam (Big Picture, the Steam Deck's Game Mode) with Steam Input. Steam keeps a
// user's non-Steam games in <Steam>/userdata/<account>/config/shortcuts.vdf, a binary KeyValues
// file ("binary VDF": a type byte, a key, a value; objects end with 0x08); the entry here is
// the one Steam itself writes for "Add a Non-Steam Game to My Library". The shortcut starts
// the hub with --data <install> --play: the hub plays that game at once and closes with it
// (ui/launcher.cpp).
//
// Steam reads the file when it starts and writes its own copy back when it exits or changes a
// shortcut, so a change made while it runs would be lost: SteamShortcuts_Add refuses then.
// The file is kept before the first change (shortcuts.vdf.before-recomparch) and before each
// one (shortcuts.vdf.bak).
#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

namespace steam
{
// One key of a binary VDF file
struct Node
{
    enum class Type : uint8_t { Object = 0, String = 1, Int32 = 2, UInt64 = 7 };
    Type type = Type::Object;
    std::string key;
    std::string str;              // String
    uint32_t i32 = 0;             // Int32 (Steam's own int32: the bits as they are)
    uint64_t u64 = 0;             // UInt64
    std::vector<Node> kids;       // Object
    Node* Find(const std::string& k);   // a child by key (case-insensitive, as Steam), or nullptr
    const Node* Find(const std::string& k) const;
    Node& Set(const std::string& k, const std::string& v);   // a String child, made if missing
    Node& SetInt(const std::string& k, uint32_t v);         // an Int32 child, made if missing
};

// The keys at the top of a file (for shortcuts.vdf: one object, "shortcuts"). False: why says
// what's wrong (the file is then left alone)
bool ParseVdf(const std::vector<uint8_t>& data, std::vector<Node>& top, std::string& why);
std::vector<uint8_t> WriteVdf(const std::vector<Node>& top);

// What a shortcut starts
struct Shortcut
{
    std::string name;            // the name in the library ("Super Smash Bros. Melee")
    std::string exe;             // the program (unquoted; quoted in the file, as Steam writes it)
    std::string startDir;        // its folder
    std::string launchOptions;   // its arguments
    std::string icon;            // a picture for the library's list (.png / .ico), or ""
};

// The id Steam gives a non-Steam game (its grid pictures are named by it):
// CRC-32 of the quoted exe and the name, with the top bit set
uint32_t ShortcutAppId(const Shortcut& s);

// The shortcut in a shortcuts.vdf's keys: the entry for the same program and arguments is
// updated (its name, folder and icon), else a new one goes after the others. Returns its app id;
// updated: whether it was there already.
uint32_t AddShortcut(std::vector<Node>& top, const Shortcut& s, bool& updated);

// The config folders of the Steam accounts on this computer (<Steam>/userdata/<id>/config,
// made if missing), from Steam's install (the registry on Windows; ~/.steam/steam,
// ~/.local/share/Steam or Flatpak's on Linux). RECOMP_STEAM_DIR names another Steam folder
// (tests). Empty: Steam isn't installed (or no one has signed in to it yet).
std::vector<std::filesystem::path> UserConfigDirs();

// Whether Steam is running now (its own note of its process, checked to still be there)
bool SteamRunning();

struct AddResult
{
    int users = 0;               // accounts the shortcut is in now
    int added = 0, updated = 0;  // of them: new / already there
    uint32_t appId = 0;
    std::string error;           // "" when it worked for every account
};
// The shortcut for every account in configDirs; portrait (optional): the library's cover
// picture, copied to config/grid/<app id>p.<ext> (Steam's name for a game's portrait)
AddResult AddToAll(const Shortcut& s, const std::vector<std::filesystem::path>& configDirs,
                   const std::filesystem::path& portrait = {});
}   // namespace steam
