// SPDX-License-Identifier: GPL-3.0-or-later
// The CD, GD-ROM and DVD image reader (runtime/disc) on damaged sheets, CDI, CSO, ZSO and CHD files.
// An input's first byte picks the kind. A sheet comes with the file it names, which is always whole:
// two bytes say how long the text is, the rest is that file.
#include "fuzz.h"
#include "../disc_test/make_discs.h"
#include "disc/disc_image.h"

#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <string>

namespace fs = std::filesystem;
using namespace make_discs;

namespace
{
enum : uint8_t { Cue, Gdi, Other, Juggler };

void Write(const fs::path& path, const uint8_t* d, size_t n)
{
    std::ofstream(path, std::ios::binary | std::ios::trunc).write((const char*)d, (std::streamsize)n);
}
void Wrong(const char* what)
{
    std::printf("image: %s\n", what);
    std::abort();
}

void Run(const uint8_t* data, size_t size)
{
    if (size < 3) return;
    const fs::path dir = FuzzDir() / "image";
    std::error_code ec;
    fs::create_directories(dir, ec);
    const uint8_t kind = data[0] % 4;
    fs::path path = dir / "x.iso";
    if (kind == Juggler) path = dir / "x.cdi";
    if (kind == Other || kind == Juggler) Write(path, data + 1, size - 1);
    else
    {
        const size_t text = std::min<size_t>(data[1] | data[2] << 8, size - 3);
        path = dir / (kind == Cue ? "x.cue" : "x.gdi");
        Write(path, data + 3, text);
        Write(dir / "a.bin", data + 3 + text, size - 3 - text);
    }
    std::string error;
    const auto disc = DiscImage_Open(path, &error);
    if (!disc)
    {
        if (error.empty()) Wrong("refused without a message");
        return;
    }
    // what it says fits together
    uint64_t end = 0;
    for (const DiscTrack& t : disc->tracks())
    {
        if (!t.sectors || t.start < end || t.pregap > t.start - end || t.start + t.sectors > disc->sectors()) Wrong("the tracks overlap");
        end = t.start + t.sectors;
    }
    if (disc->tracks().empty() || disc->sessions().empty() || disc->sessions().back().lead_out != end) Wrong("no tracks, or no end");
    // the start and end of every track, and what is behind the disc
    uint8_t out[2352 * 2];
    auto look = [&](uint64_t n)
    {
        const bool good = disc->read_raw(n, out) | disc->read_data(n, 2, out) | disc->subheader(n, out) | disc->read_mode2(n, out) | disc->subq(n, out) |
                          disc->subcode(n, out);
        if (good && n >= disc->sectors()) Wrong("a sector behind the end");
        DiscImage_Position(*disc, n);
    };
    for (const DiscTrack& t : disc->tracks())
        for (uint64_t k = 0; k < 6; k++)
        {
            look(t.start - t.pregap + k);
            look(t.start + k);
            look(t.start + t.sectors - k);
        }
    look(disc->sectors());
    look(~0ull);
}

FuzzBytes Sheet(uint8_t kind, const std::string& text, const Data& file)
{
    FuzzBytes b = { kind };
    Le(b, text.size(), 2);
    Add(b, text);
    Add(b, file);
    return b;
}
FuzzBytes File(const Data& file, uint8_t kind = Other)
{
    FuzzBytes b = { kind };
    Add(b, file);
    return b;
}

std::vector<FuzzBytes> Seeds()
{
    Data iso, raw, frames;
    for (uint64_t n = 0; n < 8; n++) Add(iso, User(n));
    for (uint64_t n = 0; n < 8; n++) Add(raw, Raw(n, 2));
    for (uint64_t n = 0; n < 16; n++) Add(frames, Frame(n < 8 ? Raw(n, 2) : Music(n), n >= 8, Sub(Q(n), false)));
    const std::vector<ChdText> texts = { { Tag("CHT2"), "TRACK:1 TYPE:MODE2_RAW SUBTYPE:RW FRAMES:8 PREGAP:0 PGTYPE:MODE1 PGSUB:RW POSTGAP:0" },
                                         { Tag("CHT2"), "TRACK:2 TYPE:AUDIO SUBTYPE:RW FRAMES:8 PREGAP:2 PGTYPE:VAUDIO PGSUB:RW POSTGAP:3" } };
    return { Sheet(Cue, "FILE \"a.bin\" BINARY\n TRACK 01 MODE2/2352\n  INDEX 01 00:00:00\n TRACK 02 AUDIO\n  FLAGS DCP\n  PREGAP 00:02:00\n  INDEX 00 00:00:03\n"
                        "  INDEX 01 00:00:04\n  INDEX 02 00:00:06\nREM SESSION 02\n TRACK 03 MODE1/2048\n  INDEX 01 00:00:07\n", raw),
             Sheet(Cue, "REM SINGLE-DENSITY AREA\nFILE a.bin BINARY\n TRACK 01 MODE1/2352\n  INDEX 01 00:00:00\nREM HIGH-DENSITY AREA\nFILE \"C:\\d\\A.BIN\" BINARY\n"
                        " TRACK 02 MODE2/2336\n  INDEX 00 00:00:00\n  INDEX 01 00:00:02\n  POSTGAP 00:01:00\n", raw),
             Sheet(Gdi, "3\n1 0 4 2352 a.bin 0\n2 600 0 2352 \"a.bin\" 2352\n3 45000 4 2048 a.bin 16\n", raw),
             File(Cdi({ { 1, 2, 2, 0, 0, raw }, { 2, 1, 0, 0, 0, iso } }, 0x80000005, true), Juggler), File(Cdi({ { 1, 2, 2, 0, 0, raw } }, 0x80000006), Juggler),
             File(iso), File(raw), File(Cso(iso, Pack::Cso, 2048, 0)), File(Cso(iso, Pack::Cso2, 4096, 2)), File(Cso(iso, Pack::Zso, 2048, 0)),
             File(Chd(frames, 2448, 2448 * 8, texts, true)), File(Chd(frames, 2448, 2448 * 4, texts, false)),
             File(Chd(iso, 2048, 4096, { { Tag("DVD "), "" } }, false)),
             File(Chd(frames, 2448, 2448 * 8, { { Tag("CHGD"), "TRACK:1 TYPE:MODE1_RAW SUBTYPE:NONE FRAMES:16 PAD:2 PREGAP:0 PGTYPE:MODE1 PGSUB:NONE POSTGAP:0" } }, true)) };
}
}   // namespace

const FuzzTarget kImageTarget = { "image", Run, Seeds };
