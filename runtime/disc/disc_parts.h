// SPDX-License-Identifier: GPL-3.0-or-later
// Inside runtime/disc only: what the readers of the different kinds of image share.
#pragma once

#include "disc_image.h"

#include <cstddef>
#include <stdexcept>

namespace discs {

constexpr uint32_t kRaw = 2352, kUser = 2048, kMode2 = 2336;   // bytes of a sector: whole, its data, Mode 2 without sync and header
constexpr uint64_t kHighDensity = 45000;                       // where a GD-ROM's second area starts
constexpr uint64_t kMaxBytes = 1ull << 36;                     // 64 GB: more than any disc; a size above it is damage

// The one sentence for the player. Only inside runtime/disc; DiscImage_Open catches it.
struct Error : std::runtime_error
{
    using std::runtime_error::runtime_error;
};

// A file's name for a message: always UTF-8
std::string NameOf(const std::filesystem::path& path);

// Something with bytes in it: a file, or the unpacked side of a packed one
struct Bytes
{
    virtual ~Bytes() = default;
    virtual uint64_t size() const = 0;
    virtual bool read(uint64_t at, size_t n, uint8_t* out) = 0;   // all n bytes, or false
};

// A file on the PC, read by position. Its size is the one it had when it was opened: when another program
// cuts it off later, reads fail (it isn't mapped into memory, where that would end the program).
std::shared_ptr<Bytes> OpenFile(const std::filesystem::path& path);   // throws Error
// The whole text of a small file (a CUE sheet or GDI list) as UTF-8 or whatever bytes it holds
std::string ReadText(const std::filesystem::path& path, size_t most);
// The file a sheet names: beside the sheet and nowhere else, whatever folder the name has in front.
std::filesystem::path Beside(const std::filesystem::path& sheet, const std::string& name);

enum class SubLayout { None, Interleaved, Separate };   // 96 bytes of subchannels: bit by bit, or P's 12 bytes, then Q's, ...

// Sectors first .. first+count-1 are at `offset`, `stride` bytes from one to the next
struct Extent
{
    uint64_t first = 0, count = 0;
    std::shared_ptr<Bytes> bytes;     // null: a gap that is described but not stored
    uint64_t offset = 0;
    uint32_t size = kRaw, stride = kRaw;
    bool audio = false, swap = false; // swap: samples are stored big-endian
    bool sub = false;                 // 96 bytes of subchannels lie behind the sector's 2352
};

struct Layout
{
    DiscMedium medium = DiscMedium::Data;
    std::vector<DiscTrack> tracks;
    std::vector<Extent> extents;      // in order, not overlapping
    std::vector<std::filesystem::path> files;   // beside the opened one: a list's track files, each once
};

Layout OpenCue(const std::filesystem::path& path);
Layout OpenGdi(const std::filesystem::path& path);
Layout OpenCdi(const std::filesystem::path& path);
Layout OpenChd(std::shared_ptr<Bytes> file, const std::string& name);
std::shared_ptr<Bytes> OpenCso(std::shared_ptr<Bytes> file, const std::string& name);   // CSO and ZSO: the ISO inside
Layout OnePlainTrack(std::shared_ptr<Bytes> bytes, DiscMedium medium);                  // 2048-byte sectors

// The rest of a track from its kind of sector
inline uint8_t ControlOf(DiscTrackKind kind) { return kind == DiscTrackKind::Audio ? 0 : 4; }
// A decimal number of at most nine digits; false for anything else
bool Number(const std::string& text, uint32_t& out);

// The checksum behind the first ten bytes of a Q channel is right
bool QChecksumRight(const uint8_t q[12]);
void QOf(const uint8_t sub[96], SubLayout layout, uint8_t out[12]);

// One block of LZ4 (the "block format"): how many bytes came out, at most `room`; 0 when it's damaged
size_t Lz4Block(const uint8_t* in, size_t n, uint8_t* out, size_t room);

}   // namespace discs
