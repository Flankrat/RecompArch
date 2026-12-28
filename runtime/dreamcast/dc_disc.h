// SPDX-License-Identifier: GPL-3.0-or-later
// dc_disc.h: what is on a Dreamcast disc: which area its game is in, what its header says, and its first program. Header only, for
// the hub (the console's row, dc_console.h) and for the console's family alike, so that both find the same program.
//
// A GD-ROM's game begins at sector 45000. A game on an ordinary CD (homebrew) is in the last session. There, 16 sectors hold a header
// and start-up code, then comes an ISO 9660 file system; the header names the file that is loaded to 8C010000 and started.
// The header (its text fields, spaces behind them): 00 "SEGA SEGAKATANA ", 20 "xxxx GD-ROM1/2" (disc 1 of 2), 40 the product number,
// 60 the program's name, 80 the title. (KallistiOS, utils/makeip, field.c and its README.)
//
// RecompArch doesn't use the start-up code: its own system calls do what a program needs, and nothing on the disc is changed.
#pragma once
#include <cstdint>
#include <cstring>
#include <string>
#include <utility>
#include <vector>

#include "disc/disc_files.h"
#include "install/rom_disc.h"

constexpr uint32_t DC_DISC_BOOT_SECTORS = 16;               // the header and the start-up code
constexpr uint32_t DC_DISC_PROGRAM_AT = 0x8C010000, DC_DISC_PROGRAM_ROOM = 0x8D000000 - DC_DISC_PROGRAM_AT;

// An image of the game's area alone (an .iso, one track's file) begins with that area's first sector, but the file system in it still
// counts from the disc's start: the usual CD with music in front has it at 11702. This is such an image with its sectors where they belong.
struct DcMovedDisc final : DiscSource
{
    DiscSource& in;
    const uint64_t by;
    std::vector<DiscTrack> list;
    std::vector<DiscSession> parts;
    DcMovedDisc(DiscSource& disc, uint64_t sectors) : in(disc), by(sectors), list(disc.tracks()), parts(disc.sessions())
    {
        for (DiscTrack& t : list)
        {
            t.start += by;
            for (uint64_t& at : t.later) at += by;
            if (by) t.session = 2;                          // (whatever was in front of it isn't in the image)
        }
        for (DiscSession& s : parts) s.lead_out += by, s.number = by ? 2 : s.number;
    }
    DiscMedium medium() const override { return by >= 45000 ? DiscMedium::GdRom : in.medium(); }
    const std::vector<DiscTrack>& tracks() const override { return list; }
    const std::vector<DiscSession>& sessions() const override { return parts; }
    uint64_t sectors() const override { return in.sectors() + by; }
    bool read_raw(uint64_t s, uint8_t out[2352]) override { return s >= by ? in.read_raw(s - by, out) : (std::memset(out, 0, 2352), false); }
    bool read_data(uint64_t s, uint32_t count, void* out) override
    {
        return s >= by ? in.read_data(s - by, count, out) : (std::memset(out, 0, size_t(count) * 2048), false);
    }
    bool read_mode2(uint64_t s, uint8_t out[2336]) override { return s >= by ? in.read_mode2(s - by, out) : (std::memset(out, 0, 2336), false); }
    bool subheader(uint64_t s, uint8_t out[8]) override { return s >= by ? in.subheader(s - by, out) : (std::memset(out, 0, 8), false); }
    bool subq(uint64_t s, uint8_t out[12]) override { return s >= by ? in.subq(s - by, out) : (std::memset(out, 0, 12), false); }
    bool subcode(uint64_t s, uint8_t out[96]) override { return s >= by ? in.subcode(s - by, out) : (std::memset(out, 0, 96), false); }
};

struct DcGameArea
{
    uint64_t first = 0;             // its first sector, counted as the disc's own file system counts
    uint64_t moved = 0;             // how far the image's sectors have to be moved for that (DcMovedDisc)
    bool gd = false;                // on a GD-ROM; else on an ordinary CD
};

// Where the game's area is, and its first sector. False: no Dreamcast disc
inline bool DcDisc_Area(DiscSource& disc, DcGameArea& out, uint8_t header[2048])
{
    out = {};
    out.gd = disc.medium() == DiscMedium::GdRom;
    const auto ours = [&](uint64_t sector) { return disc.read_data(sector, 1, header) && std::memcmp(header, "SEGA SEGAKATANA", 15) == 0; };
    bool found = false;
    // the first data track of a session: of the last one that has our header there; on a GD-ROM only of the second
    for (size_t i = disc.sessions().size(); i-- > 0 && !found;)
    {
        const int session = disc.sessions()[i].number;
        if (out.gd && session != 2) continue;
        for (const DiscTrack& t : disc.tracks())
            if (t.session == session && t.kind != DiscTrackKind::Audio) { found = ours(out.first = t.start); break; }
    }
    if (!found) return false;
    if (disc.tracks().size() != 1) return true;
    // An image of one track: a directory's first entry is itself, and says which sector it is in
    const auto root_at = [&](uint64_t sector, uint32_t says) {
        uint8_t s[2048];
        return disc.read_data(sector, 1, s) && s[0] >= 34 && s[32] == 1 && s[33] == 0 && DiscFiles_Le32(s + 2) == says;
    };
    DiscVolume volume;
    if (!DiscFiles_Volume(disc, volume, out.first) || root_at(volume.root.sector, uint32_t(volume.root.sector))) return true;
    for (uint64_t s = out.first + 17; s < out.first + 1024 && s < volume.root.sector; s++)
        if (root_at(s, uint32_t(volume.root.sector)))
        {
            out.moved = volume.root.sector - s;
            out.first += out.moved;
            out.gd = out.gd || out.moved >= 45000;
            break;
        }
    return true;
}

// What the console does when it loads a program from an ordinary CD: the file is stored out of order there, and is put in order on its
// way to memory. In blocks of 2 MB, then of half that, and so on, as many of each as fit, each block's pieces of 32 bytes dealt out by a
// small random number generator that starts with the file's size. What is left behind the last piece is in order. There is no key: the
// order is fixed and public, and homebrew CDs are made with it (KallistiOS' utils/scramble, by Marcus Comstedt; only the facts are from
// there, the code is our own).
inline std::vector<uint8_t> DcDisc_InOrder(const std::vector<uint8_t>& file)
{
    std::vector<uint8_t> out(file);
    std::vector<uint32_t> place;
    uint32_t random = uint32_t(file.size()) & 0xFFFF;
    size_t at = 0;
    for (uint32_t block = 2u << 20; block >= 32; block /= 2)
        for (; file.size() - at >= block; at += block)
        {
            place.resize(block / 32);
            for (uint32_t i = 0; i < place.size(); i++) place[i] = i;
            const uint8_t* from = file.data() + at;
            for (uint32_t i = uint32_t(place.size()); i-- > 0; from += 32)
            {
                random = (random * 2109 + 9273) & 0x7FFF;
                std::swap(place[i], place[((random + 0xC000) & 0xFFFF) * i >> 16]);
                std::memcpy(out.data() + at + size_t(place[i]) * 32, from, 32);
            }
        }
    return out;
}

// The console's row says this of a disc (install/rom_disc.h, RomConsole::disc). False: not a Dreamcast disc
inline bool DreamcastDisc(DiscSource& image, RomDisc& out)
{
    uint8_t header[2048];
    DcGameArea area;
    if (!DcDisc_Area(image, area, header)) return false;
    DcMovedDisc disc(image, area.moved);
    out.title = DiscFiles_Text(header + 0x80, 128);
    // "GD-ROM1/2": disc 1 of 2. The discs of one game have the same product number
    const std::string device = DiscFiles_Text(header + 0x20, 16), product = DiscFiles_Text(header + 0x40, 10);
    if (const size_t of = device.rfind('/'); of != std::string::npos && of > 0 && of + 1 < device.size() && !product.empty())
    {
        const int number = device[of - 1] - '0', count = device[of + 1] - '0';
        if (number >= 1 && count >= 2 && count <= 9 && number <= count) out.number = number, out.count = count, out.set = product + "/" + out.title;
    }

    const auto no = [&](const std::string& why) { return out.refuse = why, true; };
    const std::string name = DiscFiles_Text(header + 0x60, 16);
    DiscVolume volume;
    DiscFile file;
    if (name.empty()) return no("this Dreamcast disc has no program to start");
    if (!DiscFiles_Volume(disc, volume, area.first)) return no("this Dreamcast disc's list of files can't be read: its image is damaged or cut off");
    if (!DiscFiles_Find(disc, name, file, area.first) || file.folder)
        return no("this Dreamcast disc's program (" + name + ") isn't there: its image is damaged or cut off, or it isn't a disc a console could start");
    // (such a program begins with a header of its own, and needs a part of the processor that isn't there yet)
    if (name == "0WINCEOS.BIN") return no("this Dreamcast disc's program was made with Windows CE, which RecompArch can't run yet");
    if (!file.size || file.size > DC_DISC_PROGRAM_ROOM)
        return no("this Dreamcast disc's program (" + name + ") doesn't fit into the console's memory: the disc is damaged or no game");
    std::vector<uint8_t> code;
    if (!DiscFiles_Read(disc, file, code, DC_DISC_PROGRAM_ROOM))
        return no("this Dreamcast disc's program (" + name + ") can't be read: its image is damaged or cut off");
    out.program = DiscProgram_Elf(42, false, DC_DISC_PROGRAM_AT, DC_DISC_PROGRAM_AT, area.gd ? code : DcDisc_InOrder(code));
    return true;
}
