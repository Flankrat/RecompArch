// SPDX-License-Identifier: GPL-2.0-or-later
// The disc in the running console (disc.h), as Mednafen's drive (mednafen/ss/cdb.cpp) wants it: a CDInterface.
//
// These parts, and only these, are from Mednafen 1.32.1 (src/), GPL-2.0-or-later:
// - the three small definitions of CDInterface below (constructor, destructor, NonDeterministic_CheckSectorReady):
//   cdrom/CDInterface.cpp, Copyright (C) 2009-2018 Mednafen Team;
// - in Drive::ReadRawSectorPWOnly, the packing of the Q channel's bits with the pause bit, and the count down to a track's start:
//   cdrom/CDAccess_Image.cpp, CDAccess_Image::MakeSubPQ (Mednafen - Multi-system Emulator; that file names no holder and no year);
// - in NeedsOf, how the game number is trimmed: ss/ss.cpp, CalcGameID, Copyright (C) 2015-2023 Mednafen Team.
// The interface and the form of the table of contents are Mednafen's too, in its own headers (cdrom/CDInterface.h, CDUtility.h).
// The rest is written for RecompArch.
#include <mednafen/mednafen.h>
#include <mednafen/cdrom/CDInterface.h>
#include <mednafen/endian.h>

#include "mednafen/ss/ss.h"
#include "mednafen/ss/cdb.h"
#include "mednafen/ss/cart.h"
#include "mednafen/ss/db.h"
#include "saturn/disc.h"

#include <algorithm>
#include <cstring>
#include <stdexcept>

namespace Mednafen
{
CDInterface::CDInterface() : UnrecoverableError(false) {}
CDInterface::~CDInterface() {}
bool CDInterface::NonDeterministic_CheckSectorReady(int32) { return true; }
}

namespace saturn {
namespace {
using namespace Mednafen;
using namespace Mednafen::CDUtility;

uint8 Bcd(uint32 v) { return U8_to_BCD(uint8(v)); }
void PutTime(uint8* to, uint32 sectors)
{
    to[0] = Bcd(sectors / 75 / 60);
    to[1] = Bcd(sectors / 75 % 60);
    to[2] = Bcd(sectors % 75);
}

class Drive final : public CDInterface
{
public:
    explicit Drive(std::shared_ptr<DiscImage> image) : disc(std::move(image)), tracks(disc->tracks()), end(int32(disc->sectors()))
    {
        if (tracks.empty() || tracks.size() > 99) throw std::runtime_error("the disc's table of contents has no tracks, or too many");
        if (disc->sectors() > uint32(LBA_Read_Maximum) + 1) throw std::runtime_error("the disc is longer than a CD can be");
        for (size_t i = 0; i < tracks.size(); i++)
        {
            const int32 before = i ? tracks[i - 1].start + 1 : 0; // (a track has at least one sector)
            if (tracks[i].start < before || tracks[i].start >= end || (i && uint32(tracks[i].start - before) < tracks[i].pregap))
                throw std::runtime_error("the disc's table of contents makes no sense: track " + std::to_string(i + 1));
        }
        disc_toc.first_track = 1;
        disc_toc.last_track = uint8(tracks.size());
        for (size_t i = 0; i < tracks.size(); i++) Entry(int(i) + 1, tracks[i].start, tracks[i].data);
        Entry(100, end, tracks.back().data);
    }

    void HintReadSector(int32) override {}
    bool ReadRawSector(uint8* buf, int32 lba) override
    {
        ReadRawSectorPWOnly(buf + 2352, lba, false);
        std::memset(buf, 0, 2352);
        const bool data = tracks[Track(lba)].data;
        bool ok = true;
        if (lba >= 0 && lba < end)
        {
            if (disc->read_raw(uint32(lba), buf)) return true;
            std::memset(buf, 0, 2352);
            if (data && disc->read_data(uint32(lba), buf + 16)) {}
            else
            {
                std::memset(buf, 0, 2352);
                unreadable++;
                ok = false;
            }
        }
        if (data) Frame(buf, lba); // (the parts around the 2048 bytes; also in the two seconds before the disc's first sector)
        return ok;
    }
    bool ReadRawSectorPWOnly(uint8* pw, int32 lba, bool) override
    {
        uint8 q[12] = {};
        bool pause = false;
        if (lba >= end)
        {
            q[0] = uint8((tracks.back().data ? SUBQ_CTRLF_DATA : 0) << 4 | ADR_CURPOS);
            q[1] = 0xAA;                                    // behind the last track
            q[2] = 1;
            PutTime(q + 3, uint32(lba - end));
        }
        else
        {
            const size_t n = Track(lba);
            const DiscTrack& t = tracks[n];
            pause = lba < t.start;
            q[0] = uint8((t.data ? SUBQ_CTRLF_DATA : 0) << 4 | ADR_CURPOS);
            q[1] = Bcd(uint32(n + 1));
            q[2] = pause ? 0 : 1;
            PutTime(q + 3, uint32(pause ? t.start - 1 - lba : lba - t.start)); // (counts down to the track's start)
        }
        PutTime(q + 7, uint32(lba + 150));
        subq_generate_checksum(q);
        for (int i = 0; i < 96; i++) pw[i] = uint8((pause ? 0x80 : 0) | (q[i >> 3] >> (7 - (i & 7)) & 1) << 6);
        return true;
    }

    uint32 unreadable = 0;

private:
    void Entry(int n, int32 start, bool data)
    {
        auto& t = disc_toc.tracks[n];
        t.adr = ADR_CURPOS;
        t.control = data ? SUBQ_CTRLF_DATA : 0;
        t.lba = uint32(start);
        t.valid = true;
    }
    size_t Track(int32 lba) const // the track a sector belongs to; its pregap counts
    {
        size_t n = 0;
        while (n + 1 < tracks.size() && lba >= tracks[n + 1].start - int32(tracks[n + 1].pregap)) n++;
        return n;
    }
    static void Frame(uint8* s, int32 lba)
    {
        std::memset(s + 1, 0xFF, 10);
        PutTime(s + 12, uint32(lba + 150));
        s[15] = 1;
        MDFN_en32lsb(s + 2064, crc32_cdrom_edc(s, 2064));   // (the correction codes behind it stay empty: nothing reads them)
    }

    const std::shared_ptr<DiscImage> disc;
    const std::vector<DiscTrack> tracks;
    const int32 end;
};

std::unique_ptr<Drive> s_drive;
}

void InsertDisc(std::shared_ptr<DiscImage> image)
{
    auto drive = image ? std::make_unique<Drive>(std::move(image)) : nullptr;
    MDFN_IEN_SS::CDB_SetDisc(true, nullptr); // (the lid was open in between, so the console notices the change)
    if (drive) MDFN_IEN_SS::CDB_SetDisc(false, drive.get());
    s_drive = std::move(drive);
}

GameNeeds NeedsOf(const DiscStart& disc)
{
    using namespace MDFN_IEN_SS;
    // the product number as Mednafen's lists have it (ss.cpp, CalcGameID): without the version, which starts with V
    std::string id(disc.id, strnlen(disc.id, sizeof disc.id));
    if (const size_t v = id.rfind('V'); v != std::string::npos)
    {
        id.resize(v);
        while (!id.empty() && static_cast<signed char>(id.back()) <= 0x20) id.pop_back();
    }
    const uint8 none[16] = {};        // (the lists also know some discs by a number made from their first sectors: not used yet)
    unsigned region = 0, cache = CPUCACHE_EMUMODE_DATA;
    int cartridge = CART_BACKUP_MEM;
    DB_Lookup(nullptr, id.c_str(), disc.title.c_str(), disc.areas.c_str(), none, &region, &cartridge, &cache);
    GameNeeds out;
    out.quirks = DB_LookupHH(id.c_str(), none);
    out.cache = cache == CPUCACHE_EMUMODE_FULL ? Config::Cache::Full : cache == CPUCACHE_EMUMODE_DATA_CB ? Config::Cache::Bypass : Config::Cache::Data;
    switch (cartridge)
    {
    case CART_EXTRAM_1M: out.cartridge_mb = 1; break;
    case CART_EXTRAM_4M: out.cartridge_mb = 4; break;
    case CART_KOF95: out.other_cartridge = "the cartridge that came with The King of Fighters '95"; break;
    case CART_ULTRAMAN: out.other_cartridge = "the cartridge that came with Ultraman"; break;
    default: break;
    }
    return out;
}

void RemoveDisc() { s_drive.reset(); }
uint32_t UnreadableSectors() { return s_drive ? s_drive->unreadable : 0; }
bool DriveSector(int32_t sector, uint8_t out[2352 + 96]) { return s_drive && s_drive->ReadRawSector(out, sector); }

} // namespace saturn
