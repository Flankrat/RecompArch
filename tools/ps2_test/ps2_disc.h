// SPDX-License-Identifier: GPL-3.0-or-later
//
// Small discs for the PlayStation 2's tests, made here: a file system (ISO 9660) with a few files, as an image's bytes and as a disc in memory.
#pragma once
#include <algorithm>
#include <cstdint>
#include <cstring>
#include <map>
#include <string>
#include <vector>

#include "disc/disc_image.h"

namespace ps2_disc
{
using Bytes = std::vector<uint8_t>;
struct File
{
    std::string name; // "SYSTEM.CNF;1", or in a folder "DATA/BIG.BIN;1"
    Bytes data;
    uint8_t flags = 0; // 0x80: only a piece of the file, the next entry goes on with it
};
inline Bytes Text(const std::string& s) { return Bytes(s.begin(), s.end()); }
inline Bytes SystemCnf(const std::string& program = "MAIN.ELF") { return Text("BOOT2 = cdrom0:\\" + program + ";1\r\nVER = 1.00\r\nVMODE = NTSC\r\n"); }

inline void Record(Bytes& to, const std::string& name, uint32_t sector, uint32_t size, uint8_t flags)
{
    Bytes r(33);
    const auto both = [&](size_t at, uint32_t v) { for (int i = 0; i < 4; i++) r[at + i] = (uint8_t)(v >> 8 * i), r[at + 7 - i] = (uint8_t)(v >> 8 * i); };
    both(2, sector), both(10, size);
    r[25] = flags, r[32] = (uint8_t)name.size();
    r.insert(r.end(), name.begin(), name.end());
    if (r.size() & 1)
        r.push_back(0);
    r[0] = (uint8_t)r.size();
    to.insert(to.end(), r.begin(), r.end());
}
// The sectors of 2048 bytes; the lists of the root and of up to five folders lie from sector 20 on, the files behind them.
inline Bytes Iso(const std::vector<File>& files, uint32_t sectors = 200)
{
    Bytes iso(sectors * 2048);
    std::map<std::string, Bytes> lists;
    std::map<std::string, uint32_t> places = {{"", 20}};
    for (const File& f : files)
        if (const size_t slash = f.name.find('/'); slash != std::string::npos)
            places.emplace(f.name.substr(0, slash), (uint32_t)(20 + places.size()));
    for (const auto& [folder, at] : places)
        Record(lists[folder], std::string(1, '\0'), at, 2048, 2), Record(lists[folder], "\1", 20, 2048, 2);
    for (const auto& [folder, at] : places)
        if (!folder.empty())
            Record(lists[""], folder, at, 2048, 2);
    uint32_t at = 26;
    for (const File& f : files)
    {
        const size_t slash = f.name.find('/');
        Record(lists[slash == std::string::npos ? "" : f.name.substr(0, slash)], slash == std::string::npos ? f.name : f.name.substr(slash + 1), at, (uint32_t)f.data.size(), f.flags);
        std::copy(f.data.begin(), f.data.end(), iso.begin() + at * 2048);
        at += (uint32_t)(f.data.size() + 2047) / 2048;
    }
    for (const auto& [folder, list] : lists)
        std::copy(list.begin(), list.end(), iso.begin() + places[folder] * 2048);
    uint8_t* const v = &iso[16 * 2048];
    std::memcpy(v, "\1CD001\1", 7);
    std::memset(v + 8, ' ', 64);
    std::memcpy(v + 8, "PLAYSTATION", 11);
    for (int i = 0; i < 4; i++)
        v[80 + i] = v[87 - i] = (uint8_t)(sectors >> 8 * i);
    Bytes r;
    Record(r, std::string(1, '\0'), 20, 2048, 2);
    std::copy(r.begin(), r.end(), v + 156);
    return iso;
}

// The same as a disc, without an image's file. Its whole sectors are of mode 2; `music` sectors follow behind the data.
struct Disc : DiscSource
{
    Bytes iso;
    std::vector<DiscTrack> tracks_;
    std::vector<DiscSession> sessions_{1};
    DiscMedium medium_ = DiscMedium::Data;
    uint64_t length, bad = ~0ull; // bad: a sector that can't be read
    explicit Disc(Bytes data, uint32_t music = 0) : iso(std::move(data)), length(iso.size() / 2048 + music)
    {
        tracks_.resize(music ? 2 : 1);
        tracks_[0].sectors = iso.size() / 2048;
        if (music)
            tracks_[1].number = 2, tracks_[1].kind = DiscTrackKind::Audio, tracks_[1].start = iso.size() / 2048, tracks_[1].sectors = music;
    }
    DiscMedium medium() const override { return medium_; }
    const std::vector<DiscTrack>& tracks() const override { return tracks_; }
    const std::vector<DiscSession>& sessions() const override { return sessions_; }
    uint64_t sectors() const override { return length; }
    bool read_data(uint64_t sector, uint32_t count, void* out) override
    {
        std::memset(out, 0, (size_t)count * 2048);
        if (sector > iso.size() / 2048 || count > iso.size() / 2048 - sector || (bad >= sector && bad < sector + count))
            return false;
        return std::memcpy(out, &iso[sector * 2048], (size_t)count * 2048), true;
    }
    bool read_raw(uint64_t sector, uint8_t out[2352]) override
    {
        for (int i = 0; i < 2352; i++)
            out[i] = (uint8_t)(sector * 3 + i);
        if (sector >= length || sector == bad)
            return false;
        if (sector * 2048 < iso.size())
            out[15] = 2, std::memcpy(out + 24, &iso[sector * 2048], 2048);
        return true;
    }
    bool subheader(uint64_t, uint8_t[8]) override { return false; }
    bool subq(uint64_t, uint8_t[12]) override { return false; }
    bool subcode(uint64_t, uint8_t[96]) override { return false; }
};
} // namespace ps2_disc
