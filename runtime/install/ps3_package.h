// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// PlayStation 3 packages (.pkg) at install: a download, or homebrew, in one file. Its list of files and their contents are read
// here; what a game's own programs need (the console-wide values and the player's licence for that game) is ps3_plain.h's, as for
// a game in a folder. A package never opens a game by itself: its programs stay locked to the player's licence.
//
//   as the store has them   the whole inside is encrypted with one console-wide value, ps3_pkg_key in the player's key file
//                           (AES-128 in counter mode, starting from 16 bytes in the package's own header). RECOMP_PLAYER_KEYS only
//   as homebrew tools do    ("not finalized") scrambled with bytes that come from the package's own header; no key: every build
//
// From public descriptions of the layout (psdevwiki.com, "PKG files"), which disagree about where in the header those 16 bytes lie:
// both places are tried, and the list of files is the check (every name and place in it has to be right). No emulator's or tool's code
// was read. Not confirmed on a real package.
#include "player_key_named.h"

#include <cstdint>
#include <filesystem>
#include <fstream>
#include <functional>
#include <string>
#include <vector>

inline constexpr const char* kPs3PackageKey = "ps3_pkg_key";   // the key file's name for the value (16 bytes)

struct Ps3PackageFile
{
    std::string path;      // "USRDIR/EBOOT.BIN"
    uint64_t at = 0;       // in the package's inside
    uint64_t size = 0;
    uint32_t kind = 0;     // the list's own number for what it is
};
enum class Ps3PackageOpen
{
    Ok,
    MissingValue,   // the key file has no ps3_pkg_key of 16 bytes
    WrongValue,     // it doesn't open this package, or the package is damaged
    Damaged,        // cut off, or its header contradicts itself
    NotSupported,   // encrypted, in a build without player keys
};

class Ps3Package
{
public:
    // Whether these first bytes (0x80 of them are looked at) are a PlayStation 3 package's; and whether that needs the key file
    static bool Is(const std::vector<uint8_t>& start);
    static bool NeedsKey(const std::vector<uint8_t>& start);

    Ps3Package() = default;
    ~Ps3Package();
    Ps3Package(const Ps3Package&) = delete;
    Ps3Package& operator=(const Ps3Package&) = delete;
    Ps3PackageOpen Open(const std::filesystem::path& file, const NamedKeys& keys);
    const std::vector<Ps3PackageFile>& Files() const { return m_files; }
    // A file's bytes in pieces; false: they can't be read, or `write` said stop
    bool Read(const Ps3PackageFile& f, const std::function<bool(const uint8_t*, size_t)>& write);

    // The inside's bytes turned from one form into the other (the same step both ways; the test makes its packages with it).
    // at: where they lie in the inside, a multiple of 16. key: null for a homebrew package
    static bool Turn(const uint8_t* key, const uint8_t start[16], uint64_t at, uint8_t* data, size_t size);

private:
    bool ReadAt(uint64_t at, uint8_t* data, size_t size);
    bool List(uint32_t count);

    std::ifstream m_in;
    uint64_t m_data = 0, m_size = 0;   // the inside: where it begins, and its length
    uint8_t m_key[16] = {}, m_start[16] = {};
    bool m_locked = false;
    std::vector<Ps3PackageFile> m_files;
};
