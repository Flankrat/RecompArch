// SPDX-License-Identifier: GPL-3.0-or-later
// The PlayStation Vita's encrypted games at install (VITA-DESIGN.md 11a; owner, Dec 23 2026): a game's programs
// (eboot.bin and the game's own libraries) are made plain once, while the game is installed, with
//   - the player's Vita key file, keys/vita.key (player_key.h PlayerKey::Vita: named values "vita_... = hex"), and
//   - the game's own licence file, found inside or beside what the player picked and matched by content ID
//     (game_licence.h), asked for once only when none is found.
// Neither is kept with the game, logged or reported; building and playing never need them. The game itself is the
// check: values or a licence that don't open it (a licence tied to a console, another game's) end in "This copy
// can't be opened here."
// "Is it encrypted", the content IDs and every message work in every build; decrypting only with RECOMP_PLAYER_KEYS
// (runtime/install/vita_decrypt/, Vita3K's steps with every key removed). A game whose programs are already plain
// needs nothing at all.
// Not covered (the result says so, "Needs something this version doesn't have"): data files that are still encrypted
// (the console's file-system layer: no source open to us), packages (.pkg), game cards.
#pragma once
#ifndef RECOMP_PLAYER_KEYS
#define RECOMP_PLAYER_KEYS 1   // CMake sets it; on by default as in player_key.h
#endif
#include "game_licence.h"
#include "player_key.h"
#include "player_key_named.h"
#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

using VitaBytes = std::vector<uint8_t>;

// A SELF (a Vita program file: "SCE\0", version 3)
bool VitaPlain_IsSelf(const VitaBytes& file);
// A SELF with a segment its table marks as not plain (from the open header alone)
bool VitaPlain_IsEncrypted(const VitaBytes& file);
// The content ID a game's program carries (its licence control block), "" for none (homebrew)
std::string VitaPlain_ContentId(const VitaBytes& self);
// The content ID of a Vita licence file (512 bytes); "" when the file isn't one
std::string VitaPlain_LicenceContentId(const VitaBytes& file);
// What a Vita licence looks like, for game_licence.h
extern const GameLicenceKind kVitaLicence;

// One program made plain with the player's values and the game's licence. Ok: plain holds it (same layout,
// segments marked plain), checked. Missing: the names the key file lacks are in missing.
enum class VitaDecrypt { Ok, MissingValues, WontOpen, Damaged, Unsupported, NotSupported };
VitaDecrypt VitaPlain_Decrypt(const VitaBytes& self, const VitaBytes& licence, const NamedKeys& keys, VitaBytes& plain,
                              std::vector<std::string>& missing);
std::string VitaPlain_DecryptMessage(VitaDecrypt result, const std::vector<std::string>& missing);
// Every name the decryption knows, with its size in bytes (no values), for the setup screen and the tests
std::vector<std::pair<std::string, size_t>> VitaPlain_KeyNames();

// The installer's step for one game: its program files (eboot.bin, sce_module/*.suprx, ...), as read from what the
// player picked. Encrypted ones are replaced by their plain form in place; nothing is written here.
//   picked: what the player chose (the licence is searched inside and beside it)
//   chosen_licence: the file the player chose when asked (nullptr: search)
enum class VitaOpen
{
    Plain,         // every program is plain now (or was already)
    AskKeyFile,    // the Vita key file is missing, or lacks values (missing names them): ask for it
    AskLicence,    // no licence of this game was found: message is the question, asked once
    Refused,       // "This copy can't be opened here." (or, without player keys, that it is encrypted)
    Damaged,       // a program file is damaged: message names it
    PartMissing,   // a kind of program this version doesn't open: message names it
};
struct VitaProgramFile
{
    std::string path;   // in the game, as "eboot.bin", "sce_module/libc.suprx"
    VitaBytes bytes;
};
struct VitaOpenResult
{
    VitaOpen what = VitaOpen::Refused;
    std::string message;               // for the window; never holds a value or a path to the licence
    std::vector<std::string> missing;  // AskKeyFile: the names the key file lacks, if that is why
};
VitaOpenResult VitaPlain_Open(std::vector<VitaProgramFile>& programs, const std::string& game_name,
                              const std::filesystem::path& picked, const std::filesystem::path* chosen_licence);
