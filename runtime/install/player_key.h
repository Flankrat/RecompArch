// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// Console keys the player supplies. RecompArch ships none: a disc whose contents are encrypted
// can only be installed with the player's own key file, asked for by name when it is needed
// (ui/launcher.cpp DrawKeyPrompt, the Android app's dialog) and only once:
//   Wii discs            the Wii common key            (wii_key.h: the disc reader decrypts)
//   Xbox 360 discs       the Xbox 360 executable key   (xex_plain.h: default.xex is stored
//                        decrypted when the game is installed, so building and playing it
//                        never need the key)
//   PSP programs         the PSP key file              (psp_plain.h: the program is stored decrypted
//                        when the game is installed; a plain BOOT.BIN on the disc or the
//                        player's own decrypted copy need no key file at all)
//   PS3 programs         the PS3 key file              (ps3_plain.h: programs and modules are stored decrypted when
//                        the game is installed; a download also needs its own licence and a locked disc image its
//                        disc key, both used once and never kept; plain programs and open disc copies need nothing)
//   Vita games           the Vita key file             (vita_plain.h: the game's programs are stored plain when it
//                        is installed; each game also needs its own licence file, found inside or beside what the
//                        player picked by content ID (game_licence.h), asked for once only if none is found, and
//                        never kept. A game whose programs are already plain needs neither)
//   3DS games            the 3DS key file              (n3ds_plain.h: an encrypted .cxi, card image or package is
//                        stored as a plain .cxi when the game is installed; a game that uses a seed also needs a
//                        seeddb.bin holding it. A decrypted game file needs nothing)
//   Wii U games          the Wii U key file            (wiiu_plain.h: the game is stored decrypted when it is
//                        installed; a disc image also needs its own disc key, found beside it or asked for once,
//                        and never kept. A game that is already decrypted needs neither)
// GameCube and Xbox discs, and an Xbox 360 game whose default.xex isn't encrypted, need none.
//
// The player picks a key file (16 bytes, or a text file with 32 hex digits) or types the key. It
// is checked against a SHA-256 of the right key (a one-way hash: the key itself isn't in the
// program) and kept in the program's folder, keys/<file>, outside any source tree. It is never
// sent, logged, or put into a report or a package.
// A "named" key file (the PSP's; PlayerKeyInfo::prefix) holds many values, a line "<name> = <hex>"
// each (player_key_named.h), and has no stored hash (owner, Dec 23: the game is the check). Here it
// is only checked for its form: at least one line whose name starts with the prefix. Only those
// lines are kept, as text in a fixed form (KeyBytes holds that text); the console's own module
// decides which names it needs and whether the values open the game.
//
// Another console adds an entry to PlayerKey and to the table in player_key.cpp, and decrypts while it installs, in a file
// of its own as xex_plain.h: a console family's library and the build kit never get a key.
//
// The build switch RECOMP_PLAYER_KEYS (CMake, on by default) off: a program that takes no keys and
// holds no decryption of its own; an encrypted disc or program is then refused.
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <map>
#include <string>
#include <vector>

#ifndef RECOMP_PLAYER_KEYS
#define RECOMP_PLAYER_KEYS 1
#endif

using KeyBytes = std::vector<uint8_t>;

enum class PlayerKey
{
    Wii,
    Xbox360,
    Psp,
    Ps3,
    Vita,
    N3ds,
    WiiU,   // (new ones at the end: the Android app uses the numbers, NativeLibrary.kt KEY_*)
};
// Every PlayerKey, in its order (for the screens and messages that go through them all)
inline constexpr PlayerKey kPlayerKeys[] = { PlayerKey::Wii, PlayerKey::Xbox360, PlayerKey::Psp, PlayerKey::Ps3, PlayerKey::Vita, PlayerKey::N3ds, PlayerKey::WiiU };

// One value of a key file: most hold a single one, a console with several keys names each
struct PlayerKeyValue
{
    const char* name;      // in a text file with several: "<name> = <hex digits>", a line each
    size_t size;           // its bytes
    uint8_t sha256[32];
};
struct PlayerKeyInfo
{
    const char* name;      // "Wii common key", as the player is asked for it
    const char* file;      // its file in keys/
    const char* console;   // "Wii": "This is a Wii game"
    const char* missing;   // the words an error holds when this key is what is missing
    const PlayerKeyValue* values;
    size_t count;
    const char* prefix = nullptr;   // a named key file without hashes (values, count: none): its names start with this
    bool copy = false;              // the player's own decrypted copy of a game's program is taken instead, in every
                                    // build (owner, Dec 23): the key prompt offers "Decrypted copy: choose file..."
    const char* const* names = nullptr;   // a named key file whose names are this fixed list (ended by nullptr) instead
                                          // of a prefix: the names players' files already use (the 3DS's). Matched in any
                                          // letter case, stored as written in the list; other lines are not kept
};
const PlayerKeyInfo& PlayerKey_Info(PlayerKey which);
// All its values' bytes together. KeyBytes holds them one after another, in the table's order.
// 0 for a named key file (its KeyBytes is its text, of any length).
size_t PlayerKey_Size(PlayerKey which);
// Whether it is a named key file (PlayerKeyInfo::prefix or names)
bool PlayerKey_Named(PlayerKey which);
// Whether it is only taken as a file, never typed (several values, or a named key file)
bool PlayerKey_FileOnly(PlayerKey which);

// A key from what the player gave: a file with its bytes, or its hex digits (spaces, dashes and a
// 0x prefix are ignored; several values: the text file's lines). False if it is neither.
bool PlayerKey_Parse(PlayerKey which, const std::string& text, KeyBytes& out);
bool PlayerKey_ParseFile(PlayerKey which, const std::filesystem::path& file, KeyBytes& out);
// Why a file the player picked isn't that key, as the prompt says it (never holding a value). A named key file: the
// line that isn't "name = hex digits", or that no line has one of its names (design: PSP-KEYS-DESIGN.md section 3).
std::string PlayerKey_ParseMessage(PlayerKey which, const std::filesystem::path& file);
// Overwrites a key (or text it was typed as) in memory once it isn't needed any more
void PlayerKey_Wipe(void* p, size_t size);
// Whether it is that key (each value's SHA-256 matches)
bool PlayerKey_Check(PlayerKey which, const KeyBytes& key);
// The stored key: keys/<file> next to the program, or in the folder set here (the program sets it
// on Linux, before any key is read: an AppImage's own folder is read-only)
void PlayerKey_SetFolder(const std::filesystem::path& folder);
std::filesystem::path PlayerKey_Path(PlayerKey which);
bool PlayerKey_Load(PlayerKey which, KeyBytes& out);
bool PlayerKey_Have(PlayerKey which);
// Whether this program takes key files at all (RECOMP_PLAYER_KEYS), for screens that offer them
bool PlayerKey_Supported();
// Stores a checked key (false: not the key, not written, or a program without player keys). A Wii key: WiiKey_Save (wii_key.h)
// instead, which also hands it to the disc reader. Written beside the old file first (<file>.new) and then put in its
// place, so a failed write never leaves a cut-short key file.
bool PlayerKey_Save(PlayerKey which, const KeyBytes& key, std::string& error);
// A named key file's further check before it is saved (the form alone says nothing about sizes): set by the console's
// module where it is linked in (psp_plain.cpp sets the PSP's: each value it knows must have its size; names it doesn't
// know are kept, e.g. for later parts). Gets the parsed values; false with a sentence that holds no value. nullptr: none.
using PlayerKeyValueCheck = bool (*)(const std::map<std::string, std::vector<uint8_t>>& values, std::string& error);
void PlayerKey_SetValueCheck(PlayerKey which, PlayerKeyValueCheck check);
// What to say when a game needs it: "<what> is encrypted: the <name> is needed." (which
// PlayerKey_IsMissingError recognises), or without player keys that it can't be read
std::string PlayerKey_NeededError(PlayerKey which, const std::string& what);
// Whether an error says that a key is missing, and which (never without player keys: there is
// nothing to ask for)
bool PlayerKey_IsMissingError(const std::string& error, PlayerKey* which = nullptr);
// A disc reader's own message as the player is to see it: about a missing key, always these words
std::string PlayerKey_ShownError(const std::string& error);
