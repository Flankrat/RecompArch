// SPDX-License-Identifier: GPL-3.0-or-later
// dc_image.h: a disc image of the player's (runtime/disc) as the disc in the console's drive (DcDisc, dc_machine.h). Both count sectors
// from 0 behind the lead-in, and both put a GD-ROM's high density area at 45000, so the numbers pass through unchanged; only an image
// of one track alone is moved to where it was on the disc (dc_disc.h). It hands out what is in the player's file and nothing else.
#pragma once
#include <memory>
#include <string>

#include "disc/disc_image.h"
#include "dreamcast/dc_disc.h"
#include "dreamcast/dc_machine.h"

struct DcImage final : DcDisc
{
    std::unique_ptr<DiscSource> file;
    std::unique_ptr<DcMovedDisc> source;
    DcGameArea area;                        // where the game is; only if `game`
    bool game = false;
    bool whole = true;

    bool Open(const std::filesystem::path& path, std::string* error)
    {
        file = DiscImage_Open(path, error);
        if (!file) return false;
        uint8_t header[2048];
        game = DcDisc_Area(*file, area, header);
        source = std::make_unique<DcMovedDisc>(*file, game ? area.moved : 0);
        const bool gd = source->medium() == DiscMedium::GdRom;
        bool xa = false;
        for (const DiscTrack& t : source->tracks())
        {
            if (t.start > 0xFFFFFFFFu || t.sectors > 0xFFFFFFFFu) return *error = "The image is larger than any disc.", false;
            // the high density area is the second session of a GD-ROM (disc_image.h)
            tracks.push_back({t.number, t.session, t.kind == DiscTrackKind::Audio, uint32_t(t.start), uint32_t(t.sectors), gd && t.session == 2});
            whole = whole && t.whole;
            xa = xa || t.kind == DiscTrackKind::Mode2;
        }
        kind = gd ? DC_DISC_GDROM : xa ? DC_DISC_CD_XA : DC_DISC_CD;
        return true;
    }
    bool Read(uint32_t sector, uint32_t count, uint8_t* out) override { return source->read_data(sector, count, out); }
    bool HasWhole() const override { return whole; }
    bool ReadWhole(uint32_t sector, uint32_t count, uint8_t* out) override
    {
        for (uint32_t i = 0; i < count; i++)
            if (!source->read_raw(uint64_t(sector) + i, out + size_t(i) * 2352)) return false;
        return true;
    }
};
