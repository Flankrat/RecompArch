// SPDX-License-Identifier: GPL-3.0-or-later
// Game files by descriptor and by contents (game_file.h).
#include "game_file.h"

#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <map>
#include <mutex>
#include <string>
#include <vector>

#ifndef _WIN32
#include <sys/stat.h>
#include <unistd.h>
#include <cerrno>
#endif

namespace fs = std::filesystem;

namespace
{
constexpr char kDescriptor[] = "/proc/self/fd/";

std::mutex s_mutex;
std::map<std::string, std::string> s_names;   // "/proc/self/fd/57" -> "Kite (World).gb"

std::string Utf8(const fs::path& p)
{
    const std::u8string u = p.u8string();
    return std::string(u.begin(), u.end());
}

// A name another app gave its file, as one plain file name: no folders, no line breaks or tabs (it goes
// into lists), not longer than a file system takes
std::string Plain(std::string s)
{
    if (const size_t slash = s.find_last_of("/\\"); slash != std::string::npos) s.erase(0, slash + 1);
    std::replace_if(s.begin(), s.end(), [](unsigned char c) { return c < 0x20 || c == 0x7F; }, ' ');
    if (s.size() > 255)
    {
        // (the ending is what tells the console: it stays)
        const size_t dot = s.rfind('.');
        const std::string ending = dot != std::string::npos && s.size() - dot <= 16 ? s.substr(dot) : "";
        size_t keep = 255 - ending.size();
        while (keep > 0 && ((unsigned char)s[keep] & 0xC0) == 0x80) keep--;   // (not inside a character)
        s = s.substr(0, keep) + ending;
    }
    return s == "." || s == ".." ? "" : s;
}

uint32_t Be32(const uint8_t* p) { return (uint32_t)p[0] << 24 | p[1] << 16 | p[2] << 8 | p[3]; }

constexpr GameFileKind kNone{ nullptr, nullptr };
constexpr GameFileKind kGameCube{ "gc", "GameCube" };
constexpr GameFileKind kWii{ "wii", "Wii" };

// A GameCube or Wii disc's header: a number of its own for each console
GameFileKind DiscHeader(const uint8_t* d, size_t have)
{
    if (have < 0x20) return kNone;
    if (Be32(d + 0x18) == 0x5D1C9EA3) return kWii;
    if (Be32(d + 0x1C) == 0xC2339F3D) return kGameCube;
    return kNone;
}

// The containers a GameCube or Wii disc comes in: where each keeps the disc's header as it is
GameFileKind Container(const uint8_t* d, size_t have)
{
    if (have < 0x100) return kNone;
    // RVZ, WIA: a header of 0x48 bytes, then the disc's kind and, 0x10 further, its first 0x80 bytes
    if (!memcmp(d, "RVZ\x01", 4) || !memcmp(d, "WIA\x01", 4)) return DiscHeader(d + 0x58, have - 0x58);
    // CISO: 0x8000 bytes of table, then the blocks that are there; the first holds the header
    if (!memcmp(d, "CISO", 4)) return have > 0x8000 && d[8] == 1 ? DiscHeader(d + 0x8000, have - 0x8000) : kNone;
    // WBFS: only Wii discs; the disc's header is in the second sector (its size: 1 << byte 8)
    if (!memcmp(d, "WBFS", 4)) return kWii;
    // TGC: a GameCube disc inside a demo disc
    if (Be32(d) == 0xAE0F38A2) return kGameCube;
    // (GCZ, NFS: compressed or encrypted from the first byte on; the disc reader tells)
    return kNone;
}

// Game Boy, Game Boy Color: no number of their own. The header has a checksum (0x14D, over
// 0x134-0x14C), without which the console starts nothing, and the size of the game's memory (0x148),
// which has to be the file's. (The console compares the maker's logo at 0x104. We don't: that would
// need a copy of it.) 0x143 has its top bit set for games made for the Color.
GameFileKind GameBoy(const uint8_t* d, size_t have, uint64_t size)
{
    if (have < 0x150 || d[0x148] > 8 || size != (uint64_t)0x8000 << d[0x148]) return kNone;
    uint8_t sum = 0;
    bool blank = true;
    for (int i = 0x134; i <= 0x14C; i++)
    {
        sum = (uint8_t)(sum - d[i] - 1);
        blank = blank && d[i] == d[0x134];
    }
    if (sum != d[0x14D] || blank) return kNone;
    return d[0x143] & 0x80 ? GameFileKind{ "gbc", "Game Boy Color" } : GameFileKind{ "gb", "Game Boy" };
}
}   // namespace

GameFile_Named::GameFile_Named(const fs::path& opened, const std::string& name) : m_opened(Utf8(opened))
{
    std::lock_guard lk(s_mutex);
    s_names[m_opened] = Plain(name);
}

GameFile_Named::~GameFile_Named()
{
    std::lock_guard lk(s_mutex);
    s_names.erase(m_opened);
}

fs::path GameFile_Name(const fs::path& file)
{
    {
        std::lock_guard lk(s_mutex);
        if (auto it = s_names.find(Utf8(file)); it != s_names.end())
            return fs::path(std::u8string(it->second.begin(), it->second.end()));
    }
    return GameFile_Descriptor(file) >= 0 ? fs::path() : file.filename();
}

int GameFile_Descriptor(const fs::path& file)
{
#ifndef _WIN32
    const std::string& s = file.native();
    const size_t n = sizeof(kDescriptor) - 1;
    if (s.compare(0, n, kDescriptor) == 0 && s.size() > n && s.size() < n + 10 &&
        std::all_of(s.begin() + n, s.end(), [](char c) { return c >= '0' && c <= '9'; }))
        return std::atoi(s.c_str() + n);
#else
    (void)file;
#endif
    return -1;
}

FILE* GameFile_Open(const fs::path& file)
{
#ifdef _WIN32
    return _wfopen(file.c_str(), L"rb");
#else
    if (FILE* f = fopen(file.c_str(), "rb")) return f;
    const int handed = GameFile_Descriptor(file);
    const int fd = handed >= 0 ? dup(handed) : -1;
    if (fd < 0) return nullptr;
    FILE* f = fdopen(fd, "rb");
    if (!f) close(fd);
    else rewind(f);   // (whoever read it before left it somewhere)
    return f;
#endif
}

size_t GameFile_Read(const fs::path& file, uint64_t offset, void* out, size_t size)
{
#ifndef _WIN32
    if (const int fd = GameFile_Descriptor(file); fd >= 0)
    {
        size_t got = 0;
        while (got < size)
        {
            const ssize_t n = pread(fd, (char*)out + got, size - got, (off_t)(offset + got));
            if (n < 0 && errno == EINTR) continue;
            if (n <= 0) break;
            got += (size_t)n;
        }
        return got;
    }
#endif
    FILE* f = GameFile_Open(file);
    if (!f) return 0;
#ifdef _WIN32
    const bool there = _fseeki64(f, (int64_t)offset, SEEK_SET) == 0;
#else
    const bool there = fseeko(f, (off_t)offset, SEEK_SET) == 0;
#endif
    const size_t got = there ? fread(out, 1, size, f) : 0;
    fclose(f);
    return got;
}

uint64_t GameFile_Size(const fs::path& file)
{
#ifndef _WIN32
    if (const int fd = GameFile_Descriptor(file); fd >= 0)
    {
        struct stat st;
        return fstat(fd, &st) == 0 && st.st_size > 0 ? (uint64_t)st.st_size : 0;
    }
#endif
    std::error_code ec;
    const uint64_t size = fs::file_size(file, ec);
    return ec ? 0 : size;
}

GameFileKind GameFile_KindOf(const uint8_t* start, size_t have, uint64_t size)
{
    // (what has a number of its own first; the Game Boy's checksum fits one file in 256 by chance)
    if (GameFileKind k = DiscHeader(start, have); k.console) return k;
    if (GameFileKind k = Container(start, have); k.console) return k;
    return GameBoy(start, have, size);
}

GameFileKind GameFile_Kind(const fs::path& file)
{
    std::vector<uint8_t> start(kGameFileStart);
    const size_t have = GameFile_Read(file, 0, start.data(), start.size());
    return GameFile_KindOf(start.data(), have, GameFile_Size(file));
}

bool GameFile_WiiHeader(const fs::path& file, uint8_t (&out)[kWiiHeaderBytes])
{
    uint8_t d[0x10] = {};
    if (GameFile_Read(file, 0, d, sizeof(d)) != sizeof(d)) return false;
    // (the same places as Container's)
    uint64_t at = 0;
    if (!memcmp(d, "RVZ\x01", 4) || !memcmp(d, "WIA\x01", 4)) at = 0x58;
    else if (!memcmp(d, "CISO", 4))
    {
        if (d[8] != 1) return false;   // (the first block isn't in the file)
        at = 0x8000;
    }
    else if (!memcmp(d, "WBFS", 4))
    {
        if (d[8] < 9 || d[8] > 20) return false;   // (a sector of 512 bytes to 1 MB)
        at = (uint64_t)1 << d[8];
    }
    return GameFile_Read(file, at, out, kWiiHeaderBytes) == kWiiHeaderBytes && DiscHeader(out, kWiiHeaderBytes).console == kWii.console;
}
