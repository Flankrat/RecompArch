// SPDX-License-Identifier: GPL-3.0-or-later
// The PS3's locked files at install (PS3-DESIGN.md section 8, stage H; PLAYER-KEYS.md, owner Dec 23 ~11:13): one module, used
// once while a game is installed, so that building and playing never need a key. Three layers, each optional:
//   program layer   a game's EBOOT.BIN and its .sprx/.self modules are "SELF" files: the program inside is encrypted with
//                   console-wide values, one set per key revision. A plain ELF, or a SELF with no encryption (a "fake"
//                   SELF), needs nothing.
//   downloads       a downloaded game's programs (NPDRM SELF) are also locked to that title: the player's own licence
//                   (<content ID>.rap, or a .rif with the console's act.dat and the console's ID in the key file) is needed
//                   besides the console-wide values. Matched by the content ID both carry; used once, never kept.
//   locked discs    a disc image whose file data is still locked needs one value of its own (the disc key, a .dkey file
//                   beside the image or typed once). An open disc image or folder doesn't.
// The values come by name from the player's key file keys/ps3.key (player_key.h PlayerKey::Ps3, a "name = hex" line each;
// the names: Ps3Plain_KeyNames). None is in the program. The game is the check: a wrong value gives padding that isn't
// zero, a program that isn't a PS3 ELF, or a segment of the wrong length, and is refused.
// "What is it", the content ID and the fake SELF work in every build; everything that decrypts only with RECOMP_PLAYER_KEYS.
// Written from the file layouts as libsce (LittleBigRefresh, MIT) reads them; CREDITS.md. No key of libsce's is used.
#pragma once
#ifndef RECOMP_PLAYER_KEYS
#define RECOMP_PLAYER_KEYS 1   // CMake sets it; on by default as in player_key.h
#endif
#include "player_key_named.h"
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

using Ps3Bytes = std::vector<uint8_t>;

// ---- What a program file is (from its open header alone; every build) ----
enum class Ps3FileKind
{
    PlainElf,      // a PS3 program as it is: nothing to do
    FakeSelf,      // a SELF without encryption (homebrew, the player's own resigned copy): unwrapped without any key
    Self,          // a disc game's program or module: console-wide values
    NpdrmSelf,     // a download's program or module: console-wide values plus that title's licence (unless it is free)
    Other,         // no PS3 program (or a SELF kind a game never has, e.g. the system's own)
};
Ps3FileKind Ps3Plain_Kind(const Ps3Bytes& file);
// A download's content ID ("UP0001-BLUS12345_00-GAMENAME00000000"), from the NPDRM header; empty for any other file
std::string Ps3Plain_ContentId(const Ps3Bytes& file);
// Whether a download's program needs a licence (its licence type is "local"; a "free" one needs none)
bool Ps3Plain_NeedsLicence(const Ps3Bytes& file);

// ---- The player's licence for one download (never stored, logged or kept after the install) ----
struct Ps3Licence
{
    enum class Kind { None, Rap, Rif } kind = Kind::None;
    std::vector<uint8_t> rap;      // Rap: the 16 bytes of <content ID>.rap
    std::vector<uint8_t> rif;      // Rif: the .rif file (0x98 bytes or more) ...
    std::vector<uint8_t> actdat;   // ... and the console's act.dat; the console's ID is the key file's ps3_idps
    std::string contentId;         // Rap: the content ID its file name gives (Ps3Plain_RapContentId); required (a .rap
                                   // without one is not taken) and must match the game's
};
// The content ID a .rif names (0x10, 48 bytes); empty if it isn't one
std::string Ps3Plain_RifContentId(const Ps3Bytes& rif);
// A .rap's content ID is only its file name ("<content ID>.rap"): the name without the extension, if it looks like one
std::string Ps3Plain_RapContentId(const std::string& fileName);
// Overwrites the licence's bytes in memory and empties it
void Ps3Plain_WipeLicence(Ps3Licence& licence);
// Looks for this download's licence where the player keeps the game (PLAYER-KEYS.md, vita's points 1-2): inside the picked
// folder (down to 3 levels), then beside it. A .rap counts by its name (<content ID>.rap), a .rif by the content ID inside
// it (with an act.dat in the same folder or above it, up to the picked folder's parent); files of the wrong size are passed
// over and links (to files or folders, act.dat included) aren't followed. False if none fits (the installer then asks once,
// naming the game and the file kinds).
// Only with RECOMP_PLAYER_KEYS (false without: nothing is read). To be replaced by the shared "find this game's licence"
// helper once that exists (PLAYER-KEYS.md notes); the matching rules stay.
bool Ps3Plain_FindLicence(const std::string& pickedFolder, const std::string& contentId, Ps3Licence& out);

// ---- Program layer and downloads (RECOMP_PLAYER_KEYS) ----
enum class Ps3Decrypt
{
    Ok,              // plain holds the ELF, checked
    MissingValues,   // missing: the key file's names this file needs
    NeedsLicence,    // a download whose licence wasn't given (or whose act.dat/ps3_idps is missing: missing names it)
    OtherLicence,    // the licence names another content ID
    WrongValues,     // the values (or the licence) don't open it, or the file is damaged
    NotSupported,    // a locked program in a build without player keys
    NotAProgram,     // not a PS3 game's program file (or a SELF kind no game has), or so damaged that it can't be read,
                     // or it asks for more memory than any game program could need (every build; no key involved)
};
// plain is left empty unless Ok. A fake SELF and a plain ELF are Ok without any key (plain = the ELF). Never throws: a
// file that would need more memory than there is gives NotAProgram.
Ps3Decrypt Ps3Plain_Decrypt(const Ps3Bytes& file, const NamedKeys& keys, const Ps3Licence& licence, Ps3Bytes& plain,
                            std::vector<std::string>& missing);
// The sentence for the window (never holds a value)
std::string Ps3Plain_DecryptMessage(Ps3Decrypt result, const std::vector<std::string>& missing);
// Every name the decryption knows and its size in bytes, for the key file's check and the setup screen (no values)
std::vector<std::pair<std::string, size_t>> Ps3Plain_KeyNames();
// The key file's check before it is saved (player_key.h PlayerKey_SetValueCheck): a known name must have its size
bool Ps3Plain_CheckValues(const NamedKeys& values, std::string& error);

// ---- Locked disc images ----
// Sector 0 of a PS3 disc image lists its open regions (pairs of first and last sector); everything between them is locked.
struct Ps3DiscRegion { uint32_t first, last; bool locked; };
// The regions from sector 0 (2048 bytes); empty if sector 0 isn't such a list
std::vector<Ps3DiscRegion> Ps3Disc_Regions(const uint8_t* sector0, size_t size);
// Whether sector lba lies in a locked region
bool Ps3Disc_IsLockedSector(const std::vector<Ps3DiscRegion>& regions, uint32_t lba);
// The disc key from typed text: exactly 32 hex digits (spaces and '-' between them allowed). Anything else is false, also
// 16 typed characters (never taken as raw bytes: half the digits must not become a silent wrong key).
bool Ps3Disc_ParseKey(const std::string& text, std::vector<uint8_t>& key);
// The disc key from a .dkey file: exactly 16 bytes are the raw key; otherwise the file is text, read as Ps3Disc_ParseKey.
bool Ps3Disc_KeyFromFile(const Ps3Bytes& file, std::vector<uint8_t>& key);
// Decrypts one 2048-byte sector of a locked region in place (RECOMP_PLAYER_KEYS; false without it)
bool Ps3Disc_DecryptSector(const std::vector<uint8_t>& discKey, uint32_t lba, uint8_t* sector);
// Whether a disc key opens this image: sector lba is locked and should start with expect (e.g. a known file's first
// bytes, "SCE\0" for EBOOT.BIN). The installer passes a sector it knows the contents of. n must be 4 to 2048 (else false).
bool Ps3Disc_KeyOpens(const std::vector<uint8_t>& discKey, uint32_t lba, const uint8_t* sector, const uint8_t* expect, size_t n);
