// SPDX-License-Identifier: GPL-3.0-or-later
// Disc images of CD, GD-ROM and DVD consoles: one reader for PlayStation 1 and 2, Saturn, Dreamcast and
// PSP. (GameCube and Wii discs: ios/disc.h, with nod.) tools/disc has the same model in Python for the
// build tools.
//
//   std::string error;
//   std::shared_ptr<DiscSource> disc = DiscImage_Open(path, &error);    // .cue .gdi .cdi .chd .iso .bin .cso .zso
//   if (!disc) tell the player: `error` is one sentence
//   disc->read_data(16, 1, sector);
//
// THE RULE: it gives back what is in the player's file, sector by sector, and knows no console. Finding
// the program to start, the region or the game's ID is the console's part. It never repairs, invents or
// removes anything: a disc with a check that needs data the image lacks behaves as the image does. It
// reads no extra files that supply such data, and it decrypts nothing.
//
// SECTORS count from 0, the first one behind the lead-in's two seconds (00:02:00 in a CD's own count).
// A GD-ROM's high-density area starts at sector 45000 and is session 2.
//
// THREADS: every call may come from any thread, at the same time too; a lock inside lets them read one
// after the other. An image that is still being read stays alive as long as somebody holds its pointer.
#pragma once

#include <cstdint>
#include <filesystem>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

enum class DiscTrackKind { Audio, Mode1, Mode2 };   // Mode2: also CD-XA and CD-i

// What the image says about the disc. Data: 2048-byte sectors of a CD, DVD or UMD, the file doesn't say which.
enum class DiscMedium { Data, Cd, GdRom, Dvd };

struct DiscTrack
{
    int number = 1;                      // 1..99
    DiscTrackKind kind = DiscTrackKind::Mode1;   // as the image's list calls it; a sector's own mode byte decides what is read
    int session = 1;
    uint8_t control = 0;                 // the Q channel's flags: 4 data, 2 copying allowed, 1 pre-emphasis, 8 four channels
    bool whole = false;                  // read_raw works: the image holds all 2352 bytes of its sectors
    uint64_t start = 0;                  // the first sector of index 1
    uint32_t pregap = 0;                 // sectors before `start` that already belong to it (index 0)
    uint64_t sectors = 0;                // from `start` to its end
    std::vector<uint64_t> later;         // where index 2, 3, ... begin (most discs have none)
};

struct DiscSession
{
    int number = 1, first_track = 1, last_track = 1;
    uint64_t lead_out = 0;               // the first sector behind its last track
};

struct DiscSource
{
    virtual ~DiscSource() = default;
    virtual DiscMedium medium() const = 0;
    virtual const std::vector<DiscTrack>& tracks() const = 0;      // in order; at least one
    virtual const std::vector<DiscSession>& sessions() const = 0;  // in order; at least one
    virtual uint64_t sectors() const = 0;                          // the end of the last track
    // The files the image is made of, the opened one first; a list of tracks (.cue, .gdi) has its track files behind it
    virtual std::vector<std::filesystem::path> files() const { return {}; }

    // All of these: false = the image doesn't have it (not on the disc, not stored in this kind of image, or the file is damaged
    // or was cut off meanwhile), and the output is zeros. A gap that a CUE sheet or CHD only describes reads as silence or zeros.

    // The 2352 bytes of a sector as they are on the disc; music as little-endian 16-bit samples, left first
    virtual bool read_raw(uint64_t sector, uint8_t out[2352]) = 0;
    // The 2048 bytes a program sees, of `count` sectors in a row. (Of a Mode 2 Form 2 sector, which has 2324, the first 2048:
    // take read_mode2 for film and sound sectors.) Music: false
    virtual bool read_data(uint64_t sector, uint32_t count, void* out) = 0;
    // A Mode 2 sector without its sync and header: the 8 bytes of subheader, then the rest as stored (Form 1: 2048 bytes of data and
    // 280 of checks; Form 2: 2324 bytes of data and 4 of check). Also where the image keeps only these 2336 bytes (a CUE sheet's
    // MODE2/2336, a CHD's MODE2 and MODE2_FORM_MIX), which read_raw can't give. Mode 1 sectors and music: false
    virtual bool read_mode2(uint64_t sector, uint8_t out[2336])
    {
        uint8_t raw[2352];
        const bool good = read_raw(sector, raw) && raw[15] == 2;
        for (int i = 0; i < 2336; i++) out[i] = good ? raw[16 + i] : 0;
        return good;
    }
    // A Mode 2 sector's 8 bytes of file number, channel, submode and coding, twice
    virtual bool subheader(uint64_t sector, uint8_t out[8]) = 0;
    // The subchannels, only where the image holds them (some CHD files): the 12 bytes of Q with their
    // checksum as recorded, right or wrong; and all eight as a drive gives them (96 bytes, P in bit 7, Q in bit 6)
    virtual bool subq(uint64_t sector, uint8_t out[12]) = 0;
    virtual bool subcode(uint64_t sector, uint8_t out[96]) = 0;
};

// Opens an image. nullptr: `error` (may be null) is one sentence for the player. Never throws.
std::unique_ptr<DiscSource> DiscImage_Open(const std::filesystem::path& path, std::string* error);

// Whether the file could be such an image, by its name only (for lists and dialogs).
bool DiscImage_HasKnownName(const std::filesystem::path& path);

// Where a sector lies, by the disc's table of contents: what a drive's position display shows. Worked out
// from tracks(), so it is no copy of recorded subchannel data and never stands in for subq().
struct DiscPosition
{
    int track = 0;          // DISC_LEAD_OUT behind a session's last track
    int index = 0;          // 0 in the gap before a track
    int64_t in_track = 0;   // sectors from the track's index 1, negative in its gap; in the lead-out from its start
    uint8_t control = 0;
};
constexpr int DISC_LEAD_OUT = 0xAA;
DiscPosition DiscImage_Position(const DiscSource& disc, uint64_t sector);

// Minutes, seconds and frames (1/75 s) as a CD counts them: sector 0 is 00:02:00
struct DiscTime { uint32_t minute, second, frame; };
inline DiscTime DiscImage_Time(uint64_t sector)
{
    const uint64_t n = sector + 150;
    return { (uint32_t)(n / 4500), (uint32_t)(n / 75 % 60), (uint32_t)(n % 75) };
}

// The place a disc is put into. The player's side (a "Change disc" button) puts one in or takes it out at
// any time; the console's drive asks for it before each read and sees by `changes` that it is another one
// (or none, or the same put in again). A read that is still running keeps the old one alive.
class DiscTray
{
public:
    void Put(std::shared_ptr<DiscSource> disc)   // nullptr: takes it out
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_disc.swap(disc);
        m_changes++;
    }                                            // (the old one is closed here, after the lock, if nobody reads it)
    std::shared_ptr<DiscSource> Get(uint32_t* changes = nullptr) const
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (changes) *changes = m_changes;
        return m_disc;
    }

private:
    mutable std::mutex m_mutex;
    std::shared_ptr<DiscSource> m_disc;
    uint32_t m_changes = 0;
};
