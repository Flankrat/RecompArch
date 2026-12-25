// SPDX-License-Identifier: GPL-3.0-or-later
// Wii U games at install (WIIU-KEYS-DESIGN.md, PLAYER-KEYS.md "Wii U"): what the player picked becomes the decrypted
// code/, content/ and meta/ folders that tools/build_cafe_game.py and the Wii U family take. Three kinds:
//   - an already decrypted game (a folder with code/): taken as it is, no key file, in every build
//   - a NUS title (a folder with title.tmd, title.tik or cetk, and <content ID>.app files, .h3 beside hashed ones)
//   - a disc image: .wud, .wux (compressed), or a split dump game_part1.wud, game_part2.wud, ...
// Encrypted ones need the values of the player's Wii U key file (a named key file, "wiiu_common = <32 hex digits>").
// A disc image also needs its own disc key: looked for beside the image (<name>.key, game.key, disc.key: 16 bytes or
// 32 hex digits; or a keys.txt with one key per line), else asked for once. It is used for that install only and never
// kept, logged or put in a report. The title key comes from the title's own ticket. The game is the check: every
// content's SHA-1 (or its hash tree, H0 to H3) must match the title's TMD; no hash of any key is stored anywhere.
// Only "what is it" and the decrypted folder work without RECOMP_PLAYER_KEYS; all decryption is inside #if.
// This file knows no PlayerKey: the caller loads the key file (wiiu_plain_key.cpp joins it to player_key.h).
#pragma once
#ifndef RECOMP_PLAYER_KEYS
#define RECOMP_PLAYER_KEYS 1   // CMake sets it; on by default as in player_key.h
#endif
#include "player_key_named.h"

#include <array>
#include <atomic>
#include <cstdint>
#include <filesystem>
#include <string>
#include <utility>
#include <vector>

enum class WiiuSource
{
    Plain,     // a decrypted game: a folder with code/ (and content/, meta/)
    Nus,       // title.tmd + ticket + .app files
    Wud,       // a raw disc image (or the first part of a split one)
    Wux,       // a compressed disc image
    Unknown,   // none of these
};
// From names and open headers only (nothing is decrypted): every build
WiiuSource WiiuPlain_Detect(const std::filesystem::path& picked);

// How much one install may write and read (a hostile title can't make it fill the disk or the memory)
struct WiiuLimits
{
    uint64_t total = 64ull << 30;   // all files together (a Wii U disc holds 25 GB)
    uint64_t file = 8ull << 30;     // one file
    uint32_t files = 200000;        // files and folders in the title
    uint32_t contents = 4096;       // contents in the TMD
    uint32_t fst = 64u << 20;       // bytes of a file table (a title's content 0, a disc's SI table)
    uint32_t depth = 48;            // folder depth
    uint32_t path = 1024;           // bytes of one file's path in the title
    uint32_t paths = 32u << 20;     // bytes of all paths together (nested long names would fill the memory)
    uint64_t image = 0x5D3A00000ull;   // a disc image (a whole Wii U disc)
    bool checkSpace = true;         // refuse when the output's drive has less free space than the title needs
    uint64_t spareSpace = 64u << 20;   // and that much more
    // for the caller's progress window (each may be null): bytes to write, bytes written, and whether to stop
    std::atomic<uint64_t>* expected = nullptr;
    std::atomic<uint64_t>* done = nullptr;
    const std::atomic<bool>* cancel = nullptr;
};

enum class WiiuOpen
{
    Plain,         // folder holds the decrypted game (picked itself for a decrypted game, else out)
    AskKeyFile,    // the Wii U key file is needed, lacks a value, or its values don't open this game (message)
    AskTitle,      // a disc image with several games: titles lists them, titleId chooses one (message)
    AskDiscKey,    // a disc image whose disc key wasn't found beside it, or the given one doesn't open it (message)
    Refused,       // not a Wii U game this can install, or the output folder is already there (message)
    Damaged,       // a check failed: a hash, a size, a table (message names the part, never a key or a key file)
    PartMissing,   // a file of the title isn't there (message names it)
    TooBig,        // over WiiuLimits or the free space (message)
    NotSupported,  // encrypted, and this program has no player keys (RECOMP_PLAYER_KEYS=OFF)
};
// One game on a disc image
struct WiiuDiscTitle
{
    uint64_t id = 0;
    std::string name;   // as the game's own meta.xml has it (UTF-8, one line); empty if it couldn't be read
};
// Callers branch on what, never on the words.
struct WiiuOpenResult
{
    WiiuOpen what = WiiuOpen::Refused;
    std::string message;                // for the window; never holds a value or a key file's path
    std::vector<std::string> missing;   // AskKeyFile: names the key file lacks, if that is why
    std::vector<WiiuDiscTitle> titles;  // AskTitle: the games to choose from
    std::filesystem::path folder;       // Plain: where the decrypted game is
    uint64_t bytes = 0;                 // Plain after decrypting: bytes written
    uint32_t files = 0;                 // and files written
};

// Installs what the player picked into out (which must not exist yet): written into "<out>.part" first and renamed
// when every check has passed; on any failure nothing is left behind (a slash at out's end is ignored). keys: the Wii U key file's values (nullptr: no
// key file). discKey: a disc key the player chose when asked (nullptr: only what lies beside the image). A decrypted
// game is not copied: folder is picked. titleId: which game of a disc image with several (0: ask, if there are several).
// An update, add-on or other title on a disc is never installed as the game.
WiiuOpenResult WiiuPlain_Install(const std::filesystem::path& picked, const std::filesystem::path& out,
                                 const NamedKeys* keys, const uint8_t* discKey = nullptr, const WiiuLimits& limits = {},
                                 uint64_t titleId = 0);

// The same with the stored key file (keys/wiiu.key, player_key.h PlayerKey::WiiU), read, used and wiped here
// (wiiu_plain_key.cpp). Without one the message is the "key file is needed" prompt that PlayerKey_IsMissingError knows.
WiiuOpenResult WiiuPlain_InstallWithKeyFile(const std::filesystem::path& picked, const std::filesystem::path& out,
                                            const uint8_t* discKey = nullptr, const WiiuLimits& limits = {}, uint64_t titleId = 0);

// The disc keys a file holds: 16 bytes, or text with one key of 32 hex digits per line (# comments, other lines
// ignored). At most 4096, files of 64 KB at most. False: none. The caller wipes them after use.
bool WiiuPlain_ReadDiscKeys(const std::filesystem::path& file, std::vector<std::array<uint8_t, 16>>& keys);
// The values of a Wii U key file for a caller without player_key.h (recomparch_wiiu_install): the same form as
// PlayerKey_ParseNamed takes, and its words when a line is wrong, but no copy of a digit stays in memory. The caller
// wipes them (PlayerKey_WipeNamed). False with a sentence that holds no value.
bool WiiuPlain_ReadKeyFile(const std::filesystem::path& file, NamedKeys& keys, std::string& error);
// Overwrites a key, or text it was typed as (never optimised away; every build)
void WiiuPlain_Wipe(void* p, size_t size);

// Every value name the Wii U key file can hold, with its size (no values): for the setup screen, the save check and the
// tests. Empty without RECOMP_PLAYER_KEYS.
std::vector<std::pair<std::string, size_t>> WiiuPlain_KeyNames();
// The key file's check before it is saved: each known value must have its size ("The value wiiu_common has 30 hex
// digits; it needs 32."). Same shape as player_key.h's PlayerKeyValueCheck.
bool WiiuPlain_CheckValues(const NamedKeys& values, std::string& error);

#if RECOMP_PLAYER_KEYS && defined(RECOMP_WIIU_KEY_TEST)
// The test program's own encrypter, never in the program: it makes made-up titles and disc images
namespace wiiu_test
{
void CbcEncrypt(const uint8_t key[16], uint8_t iv[16], uint8_t* data, size_t size);
void Sha1(const void* data, size_t size, uint8_t out[20]);
// Called with the "<out>.part" folder before the first file is written ("write") and before it is renamed ("rename"), and before the
// stored key file is read ("keys")
extern void (*g_step)(const char* step, const std::filesystem::path& part);
}
#endif
