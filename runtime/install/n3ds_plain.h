// SPDX-License-Identifier: GPL-3.0-or-later
// The 3DS's encrypted game files at install (N3DS-KEYS-DESIGN.md): turned once into the readable form the 3DS loader
// already takes (runtime/n3ds/loader/n3ds_program.h), a plain .cxi, with the player's own key file (keys/3ds.key,
// player_key.h PlayerKey::N3ds: named values, the names players' 3DS key files already use). Building and playing never
// see a key.
//   .cxi / .app   the game itself (NCCH): the extended header and ExeFS header with the first key slot, the game's code
//                 and RomFS with the slot its crypto method names (original, 7.x, New 3DS 9.3, New 3DS 9.6), with the
//                 game's seed where it uses one; "fixed key" files with the all-zero key; files marked plain are left be
//   .3ds / .cci   a game card image: only its first partition (the game) is turned into the .cxi; manual, Download Play
//                 and the system update partitions are never opened
//   .cia          an installable package: the ticket's title key opened with the common key its index names, the main
//                 content (index 0) opened with it, then that NCCH as above
// The game is the check: the file's own SHA-256 hashes of its extended header, ExeFS, code and RomFS must match after
// decrypting (wrong values or a damaged file: "These values don't open this game"). Nothing here is stored but the plain
// .cxi; values are read, used and wiped.
// A decrypted game never needs the key file: a readable .cxi or card image is taken as it is, and a package whose game is
// readable is unpacked, in every build. "Is it encrypted" works in every build too; the decryption only with
// RECOMP_PLAYER_KEYS (without it n3ds_crypto.cpp isn't built and N3dsPlain_Install refuses with the neutral sentence).
// The key file must hold every value a game needs. The scrambler's constant (generator) is missing from many 3DS key files:
// it is asked for by name like any other, never worked out and never built in.
#pragma once
#ifndef RECOMP_PLAYER_KEYS
#define RECOMP_PLAYER_KEYS 1   // CMake sets it; on by default as in player_key.h
#endif
#include "player_key.h"
#include "player_key_named.h"
#include "../n3ds/loader/n3ds_program.h"

#include <array>
#include <atomic>
#include <cstdint>
#include <filesystem>
#include <map>
#include <string>
#include <utility>
#include <vector>

// A game's seed (16 bytes) by its title ID: from seeddb.bin files (the usual form: a count, 12 bytes of zeros, then
// 32-byte entries of title ID (little-endian), seed, 8 bytes padding). Each seed is checked against the game's header
// before it is used, so a wrong one is never taken.
using N3dsSeeds = std::map<uint64_t, std::array<uint8_t, 16>>;
// Reads a seeddb.bin into seeds (added; an entry already there is kept). False for a file that isn't one (too big, a
// count that doesn't fit its size). At most 1 MiB.
bool N3dsPlain_ReadSeedDb(const std::filesystem::path& file, N3dsSeeds& seeds);
bool N3dsPlain_ParseSeedDb(const std::vector<uint8_t>& bytes, N3dsSeeds& seeds);
void N3dsPlain_WipeSeeds(N3dsSeeds& seeds);

// Where the plain bytes go, front to back
class N3dsSink
{
public:
    virtual ~N3dsSink() = default;
    // Once before the first Write, when everything has been checked: how many bytes will come (false: no room for them)
    virtual bool Begin(uint64_t size) { (void)size; return true; }
    virtual bool Write(const void* data, size_t size) = 0;
};

// Whether the file's game is encrypted (the loader's own answer, LoadStatus::Encrypted; for a package its content's)
bool N3dsPlain_IsEncrypted(n3ds::ByteSource& file);

enum class N3dsDecrypt
{
    Ok,              // the sink got the whole plain NCCH, every hash of it checked
    AlreadyPlain,    // marked plain: nothing to do (the loader takes the file as it is)
    MissingValues,   // missing: the key file's names this file needs
    NeedsSeed,       // the game uses a seed and none of seeds fits it
    WrongValues,     // the values don't open it (or the file is damaged: the two can't be told apart)
    Damaged,         // its headers contradict themselves or lie outside the file
    NotSupported,    // a program without player keys; or a system title's fixed key
    NotAGame,        // a package that holds only data (a manual, an add-on)
    ReadFailed,      // the game's file couldn't be read to its end
    WriteFailed,
};
// One NCCH (a .cxi, a card image's partition, a package's content) at [offset, offset + size) of in.
N3dsDecrypt N3dsPlain_DecryptNcch(n3ds::ByteSource& in, uint64_t offset, uint64_t size, const NamedKeys& keys,
                                  const N3dsSeeds& seeds, N3dsSink& out, std::vector<std::string>& missing);
// A whole file: .cxi, .cci/.3ds (first partition) or .cia (main content); the sink gets the plain .cxi
N3dsDecrypt N3dsPlain_DecryptFile(n3ds::ByteSource& in, const NamedKeys& keys, const N3dsSeeds& seeds, N3dsSink& out,
                                  std::vector<std::string>& missing);
// "Your 3DS key file lacks values this game needs: a, b. A decrypted copy ..." / "These values don't open this game: ..." (no value)
std::string N3dsPlain_DecryptMessage(N3dsDecrypt result, const std::vector<std::string>& missing);
// Every name the decryption knows, with its size (all 16 bytes), for the setup screen and the tests (no values)
std::vector<std::pair<std::string, size_t>> N3dsPlain_KeyNames();

// As the installer asks: game -> plain .cxi at `to` (written beside it first, then put in place; nothing left behind
// on failure). The key file is the stored one (keys/3ds.key); seeds from the seeddb.bin files named (missing ones are
// skipped: keys/seeddb.bin and one beside the game are the usual places).
enum class N3dsOpen
{
    Plain,         // `to` holds the plain .cxi (checked again by the loader)
    AlreadyPlain,  // nothing written: the loader takes the game file itself
    AskKeyFile,    // encrypted and not opened: the key prompt for the 3DS key file; message says why (missing names, or
                   // that there is no key file yet). Never for a game that is readable already
    AskSeed,       // the game needs its seed: message says so (a seeddb.bin holding it)
    Refused,       // not a 3DS file, a program without player keys, or a system title
    Damaged,
};
// Callers branch on `what`, never on the words: PlayerKey_IsMissingError(message) is true only for the "key file is
// needed" prompt (and never without player keys).
struct N3dsOpenResult
{
    N3dsOpen what = N3dsOpen::Refused;
    std::string message;               // for the window; never holds a value
    std::vector<std::string> missing;  // AskKeyFile: the names the key file lacks, if that is why
};
// done (may be null) counts the bytes written; cancel (may be null) stops it (the result says nothing then)
N3dsOpenResult N3dsPlain_Install(const std::filesystem::path& game, const std::filesystem::path& to,
                                 const std::vector<std::filesystem::path>& seedDbs, std::atomic<uint64_t>* done = nullptr,
                                 const std::atomic<bool>* cancel = nullptr);
