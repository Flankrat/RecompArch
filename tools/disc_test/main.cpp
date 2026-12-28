// SPDX-License-Identifier: GPL-3.0-or-later
// recomparch_disc_test: the disc image reader (runtime/disc) on small discs made here (make_discs.h).
//   recomparch_disc_test                    all checks
//   recomparch_disc_test --list IMAGE ...   an image's tracks, each with a checksum of all it gives out (the same disc in
//                                           two kinds of file must print the same)
#include "make_discs.h"

#include "disc/disc_image.h"
#include "disc/disc_parts.h"
#include "platform/utf8_path.h"

#include <atomic>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <random>
#include <thread>

#ifdef _WIN32
#include <process.h>
#include <windows.h>
#include <winioctl.h>
#define TEST_PID() _getpid()
#else
#include <sys/stat.h>
#include <unistd.h>
#define TEST_PID() getpid()
#endif

namespace fs = std::filesystem;
using namespace make_discs;

static fs::path s_dir;
static int s_checks, s_failed;
#define CHECK(what) Check((what), #what, __LINE__)
static bool Check(bool good, const char* what, int line)
{
    s_checks++;
    if (!good)
    {
        s_failed++;
        printf("FAILED line %d: %s\n", line, what);
    }
    return good;
}

static fs::path Put(const std::string& name, const Data& data)
{
    const fs::path path = s_dir / PathFromUtf8(name);
    std::ofstream(path, std::ios::binary | std::ios::trunc).write((const char*)data.data(), (std::streamsize)data.size());
    return path;
}
static fs::path Put(const std::string& name, const std::string& text) { return Put(name, Data(text.begin(), text.end())); }
static std::unique_ptr<DiscSource> Open(const fs::path& path, int line = 0)
{
    std::string error;
    auto disc = DiscImage_Open(path, &error);
    if (line && !Check(disc != nullptr, "the image opens", line)) printf("  %s: %s\n", PathShown(path.filename()).c_str(), error.c_str());
    return disc;
}
#define OPEN(path) Open(path, __LINE__)
// It must be refused, with this in the message
static void Refused(const fs::path& path, const std::string& says, int line)
{
    std::string error;
    const auto disc = DiscImage_Open(path, &error);
    if (!Check(!disc && error.find(says) != std::string::npos && Utf8_IsValid(error), says.c_str(), line))
        printf("  %s: %s\n", PathShown(path.filename()).c_str(), disc ? "opened" : error.c_str());
}
#define REFUSED(path, says) Refused(path, says, __LINE__)

static std::string Msf(uint64_t n)
{
    char t[32];
    snprintf(t, sizeof t, "%02u:%02u:%02u", (unsigned)(n / 4500), (unsigned)(n / 75 % 60), (unsigned)(n % 75));
    return t;
}
static bool IsData(DiscSource& d, uint64_t sector, const Data& want, uint32_t count = 1)
{
    Data got(2048 * (size_t)count, 0xCC);
    return d.read_data(sector, count, got.data()) && got == want;
}
static bool IsRaw(DiscSource& d, uint64_t sector, const Data& want)
{
    Data got(2352, 0xCC);
    return d.read_raw(sector, got.data()) && got == want;
}
static bool Zeros(const Data& d) { return std::all_of(d.begin(), d.end(), [](uint8_t b) { return !b; }); }
// Both kinds of read fail there, and leave zeros
static bool Nothing(DiscSource& d, uint64_t sector)
{
    Data a(2048, 0xCC), b(2352, 0xCC), c(12, 0xCC), e(96, 0xCC), f(8, 0xCC);
    return !d.read_data(sector, 1, a.data()) && !d.read_raw(sector, b.data()) && !d.subq(sector, c.data()) && !d.subcode(sector, e.data()) &&
           !d.subheader(sector, f.data()) && Zeros(a) && Zeros(b) && Zeros(c) && Zeros(e) && Zeros(f);
}
static bool IsTrack(const DiscTrack& t, int number, DiscTrackKind kind, uint64_t start, uint32_t pregap, uint64_t sectors, int session = 1)
{
    const bool good = t.number == number && t.kind == kind && t.start == start && t.pregap == pregap && t.sectors == sectors && t.session == session;
    if (!good)
        printf("  track %d kind %d start %llu pregap %u sectors %llu session %d\n", t.number, (int)t.kind, (unsigned long long)t.start, t.pregap,
               (unsigned long long)t.sectors, t.session);
    return good;
}
constexpr auto Audio = DiscTrackKind::Audio, Mode1 = DiscTrackKind::Mode1, Mode2 = DiscTrackKind::Mode2;

static Data Users(uint64_t from, uint64_t count)
{
    Data d;
    for (uint64_t n = 0; n < count; n++) Add(d, User(from + n));
    return d;
}
static Data Raws(uint64_t from, uint64_t count, int mode)
{
    Data d;
    for (uint64_t n = 0; n < count; n++) Add(d, Raw(from + n, mode));
    return d;
}
static Data Musics(uint64_t from, uint64_t count)
{
    Data d;
    for (uint64_t n = 0; n < count; n++) Add(d, Music(from + n));
    return d;
}

// Two images of one disc: every answer the same
static bool Same(DiscSource& a, DiscSource& b)
{
    if (a.sectors() != b.sectors() || a.tracks().size() != b.tracks().size()) return false;
    for (size_t i = 0; i < a.tracks().size(); i++)
    {
        const DiscTrack &x = a.tracks()[i], &y = b.tracks()[i];
        if (!IsTrack(x, y.number, y.kind, y.start, y.pregap, y.sectors, y.session) || x.whole != y.whole || x.control != y.control) return false;
    }
    for (uint64_t n = 0; n < a.sectors() + 3; n++)
    {
        Data x(2352), y(2352);
        if (a.read_raw(n, x.data()) != b.read_raw(n, y.data()) || x != y) return printf("  sector %u differs (raw)\n", (unsigned)n), false;
        if (a.read_data(n, 1, x.data()) != b.read_data(n, 1, y.data()) || x != y) return printf("  sector %u differs (data)\n", (unsigned)n), false;
    }
    return true;
}

static void TestSingleFiles()
{
    const uint64_t n = 40;
    if (auto d = OPEN(Put("a.iso", Users(0, n))))
    {
        CHECK(d->medium() == DiscMedium::Data && d->sectors() == n && d->tracks().size() == 1);
        CHECK(IsTrack(d->tracks()[0], 1, Mode1, 0, 0, n) && !d->tracks()[0].whole && d->tracks()[0].control == 4);
        CHECK(IsData(*d, 7, User(7)) && IsData(*d, 0, Users(0, n), n) && IsData(*d, n - 1, User(n - 1)));
        CHECK(Nothing(*d, n) && Nothing(*d, ~0ull) && Nothing(*d, 1ull << 53));
        Data x(2352, 0xCC), many(2048 * 3, 0xCC);
        CHECK(!d->read_raw(3, x.data()) && Zeros(x));                    // an ISO has only the data
        Data m2(2336, 0xCC);
        CHECK(!d->read_mode2(3, m2.data()) && Zeros(m2));
        CHECK(!d->read_data(n - 2, 3, many.data()) && Zeros(many));      // the last one of three isn't there: nothing of it
        CHECK(d->read_data(5, 0, nullptr));
        CHECK(d->sessions().size() == 1 && d->sessions()[0].lead_out == n && d->sessions()[0].last_track == 1);
    }
    for (int mode = 1; mode <= 2; mode++)
        if (auto d = OPEN(Put("b.bin", Raws(0, n, mode))))
        {
            CHECK(d->medium() == DiscMedium::Cd && IsTrack(d->tracks()[0], 1, mode == 1 ? Mode1 : Mode2, 0, 0, n) && d->tracks()[0].whole);
            CHECK(IsRaw(*d, 9, Raw(9, mode)) && IsData(*d, 9, Users(9, 4), 4));
            Data s(8, 0xCC), q(12, 0xCC);
            CHECK(d->subheader(37, s.data()) == (mode == 2) && (mode == 1 ? Zeros(s) : s == Data{ 1, 5, 8, 1, 1, 5, 8, 1 }));
            CHECK(!d->subq(9, q.data()) && Zeros(q));                    // never made up
            Data m2(2336, 0xCC);
            const Data r = Raw(37, mode);
            CHECK(d->read_mode2(37, m2.data()) == (mode == 2) && (mode == 1 ? Zeros(m2) : m2 == Data(r.begin() + 16, r.end())));
        }
}

static const char* const kGameCue = "\xEF\xBB\xBFREM made here\r\nCATALOG 0000000000000\r\nFILE \"C:\\elsewhere\\game.bin\" BINARY\r\n  TRACK 01 MODE2/2352\r\n"
                                    "    INDEX 01 00:00:00\r\n  TRACK 02 AUDIO\r\n    FLAGS DCP PRE\r\n    INDEX 00 00:00:40\r\n    INDEX 01 00:00:50\r\n"
                                    "    INDEX 02 00:00:55\r\n  TRACK 03 AUDIO\r\n    PREGAP 00:02:00\r\n    INDEX 01 00:00:60\r\n    POSTGAP 00:00:05\r\n";

static void TestCue()
{
    // one file: data 0..39, music with its gap 40..59 (gap 40..49), music without 60..79
    Data game = Raws(0, 40, 2);
    Add(game, Musics(40, 40));
    Put("Game.BIN", game);   // (the sheet says game.bin)
    if (auto d = OPEN(Put("game.cue", kGameCue)))
    {
        const auto& t = d->tracks();
        CHECK(t.size() == 3 && IsTrack(t[0], 1, Mode2, 0, 0, 40) && IsTrack(t[1], 2, Audio, 50, 10, 10) && IsTrack(t[2], 3, Audio, 210, 150, 20));
        CHECK(d->sectors() == 235 && t[1].control == 3 && t[0].control == 4 && t[1].later == std::vector<uint64_t>{ 55 });
        CHECK(IsRaw(*d, 39, Raw(39, 2)) && IsRaw(*d, 40, Music(40)) && IsRaw(*d, 59, Music(59)) && IsRaw(*d, 210, Music(60)) && IsRaw(*d, 229, Music(79)));
        CHECK(IsRaw(*d, 60, Data(2352)) && IsRaw(*d, 209, Data(2352)) && IsRaw(*d, 234, Data(2352)) && Nothing(*d, 235));   // gaps: silence
        Data x(2048 * 2, 0xCC);
        CHECK(!d->read_data(50, 1, x.data()) && !d->read_data(39, 2, x.data()) && Zeros(x));   // music isn't data
        Data m2(2336, 0xCC);
        CHECK(!d->read_mode2(45, m2.data()) && Zeros(m2) && d->read_mode2(39, m2.data()));
        auto is = [&](uint64_t s, int track, int index, int64_t in)
        {
            const DiscPosition p = DiscImage_Position(*d, s);
            return p.track == track && p.index == index && p.in_track == in;
        };
        CHECK(is(0, 1, 1, 0) && is(39, 1, 1, 39) && is(40, 2, 0, -10) && is(49, 2, 0, -1) && is(50, 2, 1, 0) && is(54, 2, 1, 4) && is(55, 2, 2, 5));
        CHECK(is(60, 3, 0, -150) && is(210, 3, 1, 0) && is(229, 3, 1, 19) && is(230, DISC_LEAD_OUT, 1, 0) && is(1000, DISC_LEAD_OUT, 1, 770));
        const DiscTime at = DiscImage_Time(210);
        CHECK(at.minute == 0 && at.second == 4 && at.frame == 60);
    }

    // one file for each track
    Put("g (Track 1).bin", Raws(0, 30, 1));
    Put("g (Track 2).bin", Musics(30, 20));
    if (auto d = OPEN(Put("g.cue", "FILE \"g (Track 1).bin\" BINARY\n TRACK 01 MODE1/2352\n  INDEX 01 00:00:00\n"
                                   "FILE \"g (Track 2).bin\" BINARY\n TRACK 02 AUDIO\n  INDEX 00 00:00:00\n  INDEX 01 00:00:15\n")))
    {
        CHECK(d->tracks().size() == 2 && IsTrack(d->tracks()[1], 2, Audio, 45, 15, 5) && d->sectors() == 50);
        CHECK(IsRaw(*d, 30, Music(30)) && IsRaw(*d, 49, Music(49)) && IsData(*d, 29, User(29)));
    }

    // tracks with different sector sizes in one file, 2336 and 2048 bytes; a sheet in UTF-16
    Data mixed;
    for (uint64_t k = 0; k < 20; k++)
    {
        const Data r = Raw(k, 2);
        mixed.insert(mixed.end(), r.begin() + 16, r.end());
        if (k == 7) std::fill(mixed.end() - 4, mixed.end(), (uint8_t)0xEE);       // (a Form 2 sector's check, behind its 2324 bytes)
    }
    Data seven(mixed.begin() + 7 * 2336, mixed.begin() + 8 * 2336);
    Add(mixed, Musics(20, 10));
    Put("mixed.bin", mixed);
    const std::string sheet = "FILE mixed.bin BINARY\n TRACK 01 MODE2/2336\n  INDEX 01 00:00:00\n TRACK 02 AUDIO\n  INDEX 01 00:00:20\n";
    for (int big = 0; big < 2; big++)
    {
        Data wide = big ? Data{ 0xFE, 0xFF } : Data{ 0xFF, 0xFE };
        for (const char c : sheet) big ? Be(wide, (uint8_t)c, 2) : Le(wide, (uint8_t)c, 2);
        if (auto d = OPEN(Put("mixed.cue", wide)))
        {
            Data s(8), x(2352);
            CHECK(IsData(*d, 7, Users(7, 13), 13) && d->subheader(7, s.data()) && s[1] == 7 && !d->read_raw(7, x.data()) && IsRaw(*d, 20, Music(20)));
            Data m2(2336, 0xCC);
            CHECK(d->read_mode2(7, m2.data()) && m2 == seven && !d->read_mode2(20, m2.data()) && Zeros(m2) && !d->read_mode2(30, m2.data()));
        }
    }
    // sessions: the first one's lead-out (90 s) and the next one's lead-in (60 s) lie between them, in no file; behind a later
    // session 30 s of lead-out. Each second session's file holds its 2-second gap (INDEX 00)
    Put("s1.bin", Raws(0, 30, 1));
    Put("s2.bin", Raws(30 + 6750 + 4500, 160, 1));
    Put("s3.bin", Raws(11440 + 2250 + 4500, 160, 1));
    if (auto d = OPEN(Put("sessions.cue", "REM SESSION 01\nFILE \"s1.bin\" BINARY\n TRACK 01 MODE1/2352\n  INDEX 01 00:00:00\nREM SESSION 02\nFILE \"s2.bin\" BINARY\n"
                                          " TRACK 02 MODE1/2352\n  INDEX 00 00:00:00\n  INDEX 01 00:02:00\nREM SESSION 03\nFILE \"s3.bin\" BINARY\n"
                                          " TRACK 03 MODE1/2352\n  INDEX 00 00:00:00\n  INDEX 01 00:02:00\n")))
    {
        const auto& t = d->tracks();
        CHECK(t.size() == 3 && IsTrack(t[1], 2, Mode1, 11430, 150, 10, 2) && IsTrack(t[2], 3, Mode1, 18340, 150, 10, 3) && d->sectors() == 18350);
        CHECK(d->sessions().size() == 3 && d->sessions()[0].lead_out == 30 && d->sessions()[1].lead_out == 11440 && d->sessions()[2].first_track == 3);
        CHECK(IsRaw(*d, 11280, Raw(11280, 1)) && IsData(*d, 11430, User(11430)) && IsData(*d, 18349, User(18349)));
        CHECK(Nothing(*d, 30) && Nothing(*d, 11279) && Nothing(*d, 11440) && Nothing(*d, 18189));
        const DiscPosition lead_out = DiscImage_Position(*d, 5000), gap = DiscImage_Position(*d, 11280);
        CHECK(lead_out.track == DISC_LEAD_OUT && gap.track == 2 && gap.index == 0 && gap.in_track == -150);
    }
    Put("u.bin", Users(0, 12));
    if (auto d = OPEN(Put("u.cue", "FILE \"u.bin\" BINARY\nTRACK 01 MODE1/2048\nINDEX 01 00:00:00")))
        CHECK(IsData(*d, 0, Users(0, 12), 12) && !d->tracks()[0].whole);
    // the sector knows its mode better than the sheet
    Put("m.bin", Raws(0, 12, 2));
    if (auto d = OPEN(Put("m.cue", "FILE \"m.bin\" BINARY\n TRACK 01 MODE1/2352\n  INDEX 01 00:00:00\n"))) CHECK(IsData(*d, 5, User(5)));
}

static void TestGdRom()
{
    Put("track01.bin", Raws(0, 20, 1));
    Put("track 02.raw", Musics(300, 30));
    Data third(100, 0xAB);                                               // (what is before the offset)
    Add(third, Raws(45000, 25, 1));
    Put("track03.bin", third);
    Put("track04.bin", Users(45100, 8));
    const std::string gdi = "4\n1 0 4 2352 track01.bin 0\n2 300 0 2352 \"track 02.raw\" 0\n3 45000 4 2352 track03.bin 100\n4 45100 4 2048 track04.bin 0\n";
    if (auto d = OPEN(Put("d.gdi", gdi)))
    {
        const auto& t = d->tracks();
        CHECK(d->medium() == DiscMedium::GdRom && t.size() == 4 && IsTrack(t[1], 2, Audio, 300, 0, 30) && IsTrack(t[2], 3, Mode1, 45000, 0, 25, 2));
        CHECK(IsData(*d, 45000, Users(45000, 25), 25) && IsData(*d, 45100, Users(45100, 8), 8) && IsRaw(*d, 45003, Raw(45003, 1)) && IsRaw(*d, 329, Music(329)));
        CHECK(Nothing(*d, 20) && Nothing(*d, 30000) && Nothing(*d, 45025) && Nothing(*d, 45108));
        CHECK(d->sessions().size() == 2 && d->sessions()[0].lead_out == 330 && d->sessions()[1].first_track == 3 && d->sessions()[1].lead_out == 45108);
        CHECK(DiscImage_Position(*d, 330).track == DISC_LEAD_OUT && DiscImage_Position(*d, 45000).track == 3 && DiscImage_Position(*d, 45050).track == 4);
    }
    // the same as a CUE sheet
    Put("c1.bin", Raws(0, 20, 1));
    Put("c2.bin", Raws(45000, 25, 1));
    if (auto d = OPEN(Put("gd.cue", "REM SINGLE-DENSITY AREA\nFILE \"c1.bin\" BINARY\n TRACK 01 MODE1/2352\n  INDEX 01 00:00:00\nREM HIGH-DENSITY AREA\n"
                                    "FILE \"c2.bin\" BINARY\n TRACK 02 MODE1/2352\n  INDEX 01 00:00:00\n")))
        CHECK(d->medium() == DiscMedium::GdRom && IsTrack(d->tracks()[1], 2, Mode1, 45000, 0, 25, 2) && IsData(*d, 45000, User(45000)) && Nothing(*d, 44999));
    for (const char* bad : { "", "2\n1 0 4 2352 track01.bin 0\n", "1\n1 0 9 2352 track01.bin 0\n", "1\n1 0 4 2336 track01.bin 0\n", "1\n2 0 4 2352 track01.bin 0\n",
                             "1\n1 0 0 2048 track01.bin 0\n", "1\n1 0 4 2352 track01.bin 47040\n", "1\n1 0 4 2352 gone.bin 0\n", "1\n1 0 4 2352 track01.bin -5\n",
                             "2\n1 0 4 2352 track01.bin 0\n2 19 0 2352 \"track 02.raw\" 0\n", "\xC2\xB2\n", "1\n1 1111111111111 4 2352 track01.bin 0\n" })
        REFUSED(Put("bad.gdi", bad), "");
}

static Data Join(const Data& a, const Data& b) { Data d = a; Add(d, b); return d; }
static Data Forms(uint64_t from, uint64_t count)            // Mode 2 without sync and header
{
    Data d;
    for (uint64_t n = 0; n < count; n++) { const Data s = Raw(from + n, 2); d.insert(d.end(), s.begin() + 16, s.end()); }
    return d;
}
static void TestCdi()
{
    // a homebrew disc: music, then in a second session, at the disc's sector 11702, the program
    const std::vector<CdiTrack> usual = { { 1, 0, 2, 150, 0, Join(Data(150 * 2352), Musics(0, 302)) }, { 2, 2, 1, 150, 11702, Join(Data(150 * 2336), Forms(11702, 9)) } };
    for (const uint32_t version : { 0x80000004u, 0x80000005u, 0x80000006u })
        for (const bool extra : { false, true })
            if (auto d = OPEN(Put("a.cdi", Cdi(usual, version, extra))))
            {
                const auto& t = d->tracks();
                CHECK(d->medium() == DiscMedium::Cd && t.size() == 2 && IsTrack(t[0], 1, Audio, 0, 0, 302) && IsTrack(t[1], 2, Mode2, 11702, 150, 9, 2));
                CHECK(t[0].whole && !t[1].whole && d->sectors() == 11711 && d->sessions().size() == 2 && d->sessions()[0].lead_out == 302);
                CHECK(IsRaw(*d, 0, Music(0)) && IsRaw(*d, 301, Music(301)) && IsData(*d, 11702, Users(11702, 9), 9));
                CHECK(Nothing(*d, 302) && Nothing(*d, 11551) && Nothing(*d, 11711));
                Data gap(2048, 0xCC);
                CHECK(d->read_data(11552, 1, gap.data()) && Zeros(gap));
            }
    // several tracks in a session, one of 2048 bytes and one of whole sectors, a gap that is longer than the usual one, and a third session
    if (auto d = OPEN(Put("b.cdi", Cdi({ { 1, 1, 2, 150, 0, Join(Data(150 * 2352), Raws(0, 20, 1)) }, { 1, 0, 2, 0, 20, Musics(20, 10) }, { 1, 0, 2, 160, 30, Join(Data(160 * 2352), Musics(190, 5)) },
                                         { 2, 1, 0, 150, 0, Join(Data(150 * 2048), Users(11595, 6)) }, { 3, 2, 2, 150, 20000, Join(Data(150 * 2352), Raws(20000, 3, 2)) } }, 0x80000005))))
    {
        const auto& t = d->tracks();
        CHECK(t.size() == 5 && IsTrack(t[0], 1, Mode1, 0, 0, 20) && IsTrack(t[1], 2, Audio, 20, 0, 10) && IsTrack(t[2], 3, Audio, 190, 160, 5));
        CHECK(IsTrack(t[3], 4, Mode1, 195 + 6750 + 4500 + 150, 150, 6, 2) && IsTrack(t[4], 5, Mode2, 20000, 150, 3, 3));
        CHECK(IsRaw(*d, 5, Raw(5, 1)) && IsRaw(*d, 29, Music(29)) && IsRaw(*d, 194, Music(194)) && IsData(*d, 11595, Users(11595, 6), 6) && IsRaw(*d, 20002, Raw(20002, 2)));
    }
    // a track that begins with the disc, without the usual gap in front; sectors behind a track's end that aren't its own
    CdiTrack bare = { 1, 1, 0, 0, 0, Users(0, 8) };
    if (auto d = OPEN(Put("c.cdi", Cdi({ bare }, 0x80000006)))) CHECK(IsTrack(d->tracks()[0], 1, Mode1, 0, 0, 8) && IsData(*d, 0, Users(0, 8), 8) && Nothing(*d, 8));
    // damaged: every cut and every changed byte of the list is refused, or gives a disc whose tracks lie in the file
    const Data good = Cdi({ bare, { 1, 0, 2, 2, 8, Musics(8, 6) } }, 0x80000005, true);
    const size_t list = 8 * 2048 + 6 * 2352;
    for (size_t n = list; n < good.size(); n++) REFUSED(Put("x.cdi", Data(good.begin(), good.begin() + (ptrdiff_t)n)), "x.cdi is damaged or cut off");
    Data tail(good.begin() + 2048, good.end());             // sectors are missing in front: the list isn't where it should be
    REFUSED(Put("x.cdi", tail), "is damaged");
    REFUSED(Put("x.cdi", ""), "is damaged");
    REFUSED(s_dir / "gone.cdi", "can't be opened");
    int opened = 0, refused = 0;
    for (size_t n = list; n < good.size(); n++)
        for (const uint8_t change : { 0x01, 0x80, 0xFF })
        {
            Data d = good;
            d[n] ^= change;
            const auto disc = Open(Put("y.cdi", d));
            if (!disc) { refused++; continue; }
            opened++;
            uint64_t end = 0;
            for (const DiscTrack& t : disc->tracks())
            {
                if (!t.sectors || t.start < end || t.pregap > t.start - end) CHECK(!"the tracks fit together");
                end = t.start + t.sectors;
                Data out(2048);
                if (t.kind != Audio && !disc->read_data(end - 1, 1, out.data())) CHECK(!"the last sector is there");
            }
        }
    CHECK(opened > 100 && refused > 100);
}

static void TestCso()
{
    Data iso = Users(0, 21);
    iso.insert(iso.end(), 2048 * 12, 0x42);                              // (blocks of one repeated byte)
    for (const Pack kind : { Pack::Cso, Pack::Cso2, Pack::Zso })
        for (const uint32_t block : { 2048u, 8192u, 16384u })
            for (const int shift : { 0, 3, 11 })
            {
                // (a packed block padded to a whole block's length would count as unpacked: nobody writes that)
                if (kind == Pack::Cso2 && block == 1u << shift) continue;
                const Data packed = Cso(iso, kind, block, shift);
                const fs::path path = Put("a.cso", packed);
                if (auto d = OPEN(path))
                {
                    CHECK(d->sectors() == 33 && IsData(*d, 0, iso, 33) && IsData(*d, 20, User(20)) && IsData(*d, 3, User(3)) && Nothing(*d, 33));
                }
                // cut off in its last block: what is before it still reads
                Data half = packed;
                half.resize(packed.size() - (shift == 11 ? 2048 : 1) - 3);
                if (auto d = OPEN(Put("half.cso", half)))
                {
                    Data x(2048, 0xCC);
                    CHECK(IsData(*d, 0, User(0)));
                    CHECK(!d->read_data(32, 1, x.data()) || kind != Pack::Cso2 || x == Data(2048, 0x42));
                }
            }
    Data bad = Cso(iso, Pack::Cso, 2048, 0);
    auto with = [&](size_t at, Data v) { Data b = bad; std::copy(v.begin(), v.end(), b.begin() + (ptrdiff_t)at); return b; };
    REFUSED(Put("bad.cso", with(8, Data(8, 0xFF))), "CSO");              // a size of 2^64 - 1
    REFUSED(Put("bad.cso", with(12, { 0, 0, 1, 0 })), "CSO");            // more blocks than the table has room for
    REFUSED(Put("bad.cso", with(16, { 0, 0, 0, 0 })), "CSO");
    REFUSED(Put("bad.cso", with(16, { 0, 0, 0, 0x80 })), "CSO");
    REFUSED(Put("bad.cso", with(20, { 9 })), "CSO");
    REFUSED(Put("bad.cso", with(21, { 200 })), "CSO");
    REFUSED(Put("bad.cso", "CISO"), "not a disc image");
    for (const Data& entry : { Data{ 0xFF, 0xFF, 0xFF, 0x7F }, Data{ 0, 0, 0, 0 }, Data{ 0, 0, 0, 0x80 } })
        if (auto d = OPEN(Put("bad.cso", with(24 + 4 * 5, entry))))      // block 5 lies elsewhere
        {
            Data x(2048, 0xCC);
            d->read_data(5, 1, x.data());
            CHECK(!d->read_data(4, 1, x.data()) || x == User(4));
            CHECK(IsData(*d, 6, User(6)));                               // the others don't mind
        }

    // a block that breaks off in the middle leaves its start in the buffer: neither it nor the one read before may be taken from there
    {
        Data broken = Cso(iso, Pack::Zso, 2048, 0);
        const size_t entry = 24 + 4 * 5;
        const size_t body = broken[entry] | (size_t)broken[entry + 1] << 8 | (size_t)broken[entry + 2] << 16;
        broken[body] = 0x40;                                             // four bytes, then a match that reaches back too far
        broken[body + 5] = broken[body + 6] = 0xFF;
        if (auto d = OPEN(Put("broken.zso", broken)))
        {
            Data x(2048, 0xCC);
            CHECK(IsData(*d, 4, User(4)));
            for (int k = 0; k < 2; k++) CHECK(!d->read_data(5, 1, x.data()) && Zeros(x));
            CHECK(IsData(*d, 4, User(4)));
        }
    }

    // the unpacked side read straight, around its end (the image keeps its own reads inside; only this shows the CSO's own limit)
    {
        const auto cso = discs::OpenCso(discs::OpenFile(Put("end.cso", Cso(iso, Pack::Cso, 2048, 0))), "end.cso");
        const uint64_t size = cso->size();
        Data x(4096, 0xCC);
        CHECK(size == 33 * 2048 && cso->read(size - 2048, 2048, x.data()) && Data(x.begin(), x.begin() + 2048) == Data(iso.end() - 2048, iso.end()));
        CHECK(!cso->read(size - 2048, 2049, x.data()) && !cso->read(size, 1, x.data()) && !cso->read(size + 1, 0, x.data()) &&
              !cso->read(size - 1, 4096, x.data()) && !cso->read(~0ull, 2, x.data()));
    }

    // LZ4 blocks by hand: an overlapping match, a match that reaches back too far, one that is cut off
    uint8_t out[64];
    const Data good = { 0x35, 'a', 'b', 'c', 3, 0, 0x10, 'z' };
    CHECK(discs::Lz4Block(good.data(), good.size(), out, sizeof out) == 13 && !memcmp(out, "abcabcabcabcz", 13));
    CHECK(discs::Lz4Block(good.data(), good.size(), out, 7) == 7 && !memcmp(out, "abcabca", 7));
    const Data too_far = { 0x10, 'a', 2, 0, 0x10, 'z' }, none = { 0x10, 'a', 0, 0, 0x10, 'z' }, cut = { 0xF0, 255, 255 }, half = { 0x10, 'a', 1 };
    for (const Data& b : { too_far, none, cut, half }) CHECK(discs::Lz4Block(b.data(), b.size(), out, sizeof out) == 0);
}

static std::vector<ChdText> GameTexts(const char* tail1 = "", const char* tail2 = "")
{
    return { { Tag("CHT2"), std::string("TRACK:1 TYPE:MODE2_RAW SUBTYPE:NONE FRAMES:37 PREGAP:0 PGTYPE:MODE1 PGSUB:RW POSTGAP:0") + tail1 },
             { Tag("CHT2"), std::string("TRACK:2 TYPE:AUDIO SUBTYPE:NONE FRAMES:21 PREGAP:9 PGTYPE:VAUDIO PGSUB:RW POSTGAP:0") + tail2 },
             { Tag("CHT2"), "TRACK:3 TYPE:AUDIO SUBTYPE:NONE FRAMES:10 PREGAP:12 PGTYPE:MODE1 PGSUB:RW POSTGAP:6" } };
}
static Data GameFrames()
{
    Data f;
    for (uint64_t n = 0; n < 37; n++) Add(f, Frame(Raw(n, 2), false));
    f.resize(2448 * 40);                                                 // (each track to a multiple of four)
    for (uint64_t n = 37; n < 58; n++) Add(f, Frame(Music(n), true));
    f.resize(2448 * 64);
    for (uint64_t n = 58; n < 68; n++) Add(f, Frame(Music(n), true));
    f.resize(2448 * 76);
    return f;
}

static void TestChd()
{
    // the same disc as CUE and as CHD
    Data game = Raws(0, 37, 2);
    Add(game, Musics(37, 31));
    Put("s.bin", game);
    auto sheet = OPEN(Put("s.cue", "FILE \"s.bin\" BINARY\n TRACK 01 MODE2/2352\n  INDEX 01 00:00:00\n TRACK 02 AUDIO\n  INDEX 00 " + Msf(37) + "\n  INDEX 01 " +
                                       Msf(46) + "\n TRACK 03 AUDIO\n  PREGAP " + Msf(12) + "\n  INDEX 01 " + Msf(58) + "\n  POSTGAP " + Msf(6) + "\n"));
    for (const bool packed : { false, true })
        if (auto d = OPEN(Put("s.chd", Chd(GameFrames(), 2448, 2448 * 8, GameTexts(), packed))))
            CHECK(d->medium() == DiscMedium::Cd && sheet && Same(*sheet, *d) && IsRaw(*d, 45, Music(45)));

    // subchannels: both orders of storing them, one checksum wrong on purpose
    for (const bool separate : { false, true })
    {
        Data f;
        for (uint64_t n = 0; n < 48; n++) Add(f, Frame(Raw(n, 2), false, Sub(Q(n, n == 21), separate)));
        if (auto d = OPEN(Put("q.chd", Chd(f, 2448, 2448 * 8, { { Tag("CHTR"), "TRACK:1 TYPE:MODE2_RAW SUBTYPE:RW_RAW FRAMES:48" } }, separate))))
        {
            Data q(12), s(96);
            for (const uint64_t n : { 0, 20, 21, 47 })
                CHECK(d->subq(n, q.data()) && q == Q(n, n == 21) && d->subcode(n, s.data()) && s == Sub(Q(n, n == 21), false));
            CHECK(!discs::QChecksumRight(Q(21, true).data()) && discs::QChecksumRight(Q(21).data()) && !d->subq(48, q.data()) && Zeros(q));
            CHECK(IsRaw(*d, 21, Raw(21, 2)));
        }
    }
    // frames whose 96 bytes hold no Q channel at all: none is made up
    if (auto d = OPEN(Put("q0.chd", Chd(GameFrames(), 2448, 2448 * 8, { { Tag("CHTR"), "TRACK:1 TYPE:MODE2_RAW SUBTYPE:RW FRAMES:37" } }, true))))
    {
        Data q(12, 0xCC), s(96, 0xCC);
        CHECK(!d->subq(3, q.data()) && Zeros(q) && d->subcode(3, s.data()) && Zeros(s));
    }

    // a GD-ROM: the padding up to sector 45000 is among the frames; the oldest kind keeps its music little-endian
    {
        Data f;
        for (uint64_t n = 0; n < 10; n++) Add(f, Frame(Raw(n, 1), false));
        f.resize(2448 * 12);
        for (uint64_t n = 10; n < 20; n++) Add(f, Frame(Music(n), true));
        f.resize(2448 * (12 + 44992));
        for (uint64_t n = 45000; n < 45009; n++) Add(f, Frame(Raw(n, 1), false));
        f.resize(2448 * (12 + 44992 + 12));
        const std::string rest = " PREGAP:0 PGTYPE:MODE1 PGSUB:NONE POSTGAP:0";
        for (const char* const tag : { "CHGD", "CHGT" })
        {
            const uint32_t t = std::string(tag) == "CHGD" ? Tag("CHGD") : Tag("CHGT");
            const std::vector<ChdText> texts = { { t, "TRACK:1 TYPE:MODE1_RAW SUBTYPE:NONE FRAMES:10 PAD:0" + rest },
                                                 { t, "TRACK:2 TYPE:AUDIO SUBTYPE:NONE FRAMES:44990 PAD:44980" + rest },
                                                 { t, "TRACK:3 TYPE:MODE1_RAW SUBTYPE:NONE FRAMES:9 PAD:0" + rest } };
            auto d = OPEN(Put("gd.chd", Chd(f, 2448, 2448 * 8, texts, false)));
            if (!d) continue;
            CHECK(d->medium() == DiscMedium::GdRom && IsTrack(d->tracks()[1], 2, Audio, 10, 0, 10) && IsTrack(d->tracks()[2], 3, Mode1, 45000, 0, 9, 2));
            CHECK(IsData(*d, 45000, Users(45000, 9), 9) && Nothing(*d, 20) && Nothing(*d, 44999) && d->sessions().size() == 2);
            Data x(2352), m = Music(12);
            if (t == Tag("CHGT")) for (size_t i = 0; i < m.size(); i += 2) std::swap(m[i], m[i + 1]);
            CHECK(d->read_raw(12, x.data()) && x == m);
        }
    }
    fs::remove(s_dir / "gd.chd");

    // DVD and UMD
    if (auto d = OPEN(Put("dvd.chd", Chd(Users(0, 33), 2048, 4096, { { Tag("DVD "), "" } }, false))))
        CHECK(d->medium() == DiscMedium::Dvd && d->sectors() == 33 && IsData(*d, 0, Users(0, 33), 33) && Nothing(*d, 33));
    if (auto d = OPEN(Put("umd.chd", Chd(Users(0, 33), 2048, 2048, {}, false)))) CHECK(d->medium() == DiscMedium::Data && IsData(*d, 32, User(32)));

    // refused
    REFUSED(Put("hd.chd", Chd(Data(512 * 64), 512, 4096, { { Tag("GDDD"), "CYLS:1,HEADS:1,SECS:64,BPS:512" } }, false)), "not of a CD");
    REFUSED(Put("child.chd", Chd(GameFrames(), 2448, 2448 * 8, GameTexts(), true, true)), "differences to another CHD");
    const Data good = Chd(GameFrames(), 2448, 2448 * 8, GameTexts(), true);
    auto with = [&](size_t at, Data v) { Data b = good; std::copy(v.begin(), v.end(), b.begin() + (ptrdiff_t)at); return b; };
    REFUSED(Put("bad.chd", with(32, Data(8, 0xFF))), "damaged CHD");     // sizes no disc has
    REFUSED(Put("bad.chd", with(56, Data(4, 0xFF))), "damaged CHD");
    REFUSED(Put("bad.chd", with(56, Data(4, 0))), "damaged CHD");
    REFUSED(Put("bad.chd", with(12, { 0, 0, 0, 99 })), "damaged CHD");
    for (const char* text : { "TRACK:1 TYPE:MODE2_RAW SUBTYPE:NONE FRAMES:77", "TRACK:1 TYPE:MODE2_RAW SUBTYPE:NONE FRAMES:0", "TRACK:2 TYPE:MODE2_RAW SUBTYPE:NONE FRAMES:9",
                              "TRACK:1 TYPE:WHAT SUBTYPE:NONE FRAMES:9", "TRACK:1 TYPE:AUDIO SUBTYPE:NONE FRAMES:-9", "", "TRACK:1 TYPE:AUDIO SUBTYPE:NONE FRAMES:99999999999",
                              "TRACK:1 TYPE:AUDIO SUBTYPE:NONE FRAMES:9 PREGAP:9 PGTYPE:VAUDIO", "TRACK:1 TYPE:AUDIO SUBTYPE:NONE FRAMES:9 PAD:10" })
        REFUSED(Put("bad.chd", Chd(GameFrames(), 2448, 2448 * 8, { { Tag("CHT2"), text } }, false)), "list of tracks");
    // a damaged hunk fails each time it is asked for, and the others go on
    {
        Data broken = good;
        broken[124 + 200] ^= 0x55;
        if (auto d = OPEN(Put("broken.chd", broken)))
        {
            Data x(2352, 0xCC);
            CHECK(IsRaw(*d, 9, Raw(9, 2)));
            for (int k = 0; k < 2; k++) CHECK(!d->read_raw(0, x.data()) && Zeros(x));
            CHECK(IsRaw(*d, 9, Raw(9, 2)));
        }
    }
    // a list of tracks that leads back to its own start
    Data loop = good;
    const std::string first = "CHT2";
    const auto at = std::search(loop.begin(), loop.end(), first.begin(), first.end());
    if (CHECK(at != loop.end()))
    {
        const uint64_t own = (uint64_t)(at - loop.begin());
        for (int i = 0; i < 8; i++) at[8 + i] = (uint8_t)(own >> 8 * (7 - i));
        REFUSED(Put("loop.chd", loop), "list of tracks");
    }
}

static void TestWrongSheets()
{
    Put("x.bin", Data(2352 * 10));
    const std::string file = "FILE \"x.bin\" BINARY\n", track = " TRACK 01 MODE2/2352\n  INDEX 01 00:00:00\n";
    const std::pair<std::string, const char*> wrong[] = {
        { "", "no tracks" }, { track, "before its first FILE" }, { "FILE \"gone.bin\" BINARY\n" + track, "gone.bin, which isn't next to it" },
        { "FILE \"x.bin\" MP3\n" + track, "MP3" }, { file + " TRACK 01 MODE9/1\n", "MODE9/1" }, { file + " TRACK 01 AUDIO\n", "no INDEX 01" },
        { file + " TRACK 01 AUDIO\n INDEX 01 00:61:00\n", "not mm:ss:ff" }, { file + " TRACK 01 AUDIO\n INDEX 01 0:0:0\n", "not mm:ss:ff" },
        { file + " TRACK 01 AUDIO\n INDEX 01 00:00:10\n", "shorter than" }, { file + track + " TRACK 02 AUDIO\n  INDEX 01 01:00:00\n", "shorter than" },
        { file + track + " TRACK 04 AUDIO\n  INDEX 01 00:00:05\n", "not in order" }, { file + " TRACK 01 AUDIO\n INDEX 0\xC2\xB2 00:00:00\n", "no INDEX 01" },
        { file + " TRACK 0\xC2\xB9 AUDIO\n INDEX 01 00:00:00\n", "kind of track" }, { file + " TRACK " + std::string(5000, '1') + " AUDIO\n", "kind of track" },
        { file + " TRACK 00 AUDIO\n INDEX 01 00:00:00\n", "not in order" }, { file + " TRACK 01 AUDIO\n INDEX 00 00:00:05\n INDEX 01 00:00:04\n TRACK 02 AUDIO\n INDEX 01 00:00:03\n", "" },
        { file + " TRACK 01 AUDIO\n INDEX 01 00:00:05\n INDEX 02 00:00:04\n", "backwards" }, { file + " TRACK 01 AUDIO\n INDEX 01 00:00:05\n INDEX 02 00:00:10\n", "backwards" },
        { file + track + " TRACK 02 AUDIO\n PREGAP 00:02:00\n", "" }, { file + track + "REM SESSION 02\nREM SESSION 01\n", "sessions" } };
    for (const auto& [text, says] : wrong) REFUSED(Put("x.cue", text), says);
    std::string many;
    for (int i = 0; i < 200; i++) many += file;
    REFUSED(Put("x.cue", many + track), "more files");
    REFUSED(Put("x.cue", std::string(3 << 20, 'x')), "too long");
    REFUSED(Put("y.bin", "hello"), "not a disc image");
    REFUSED(Put("z.iso", ""), "not a disc image");
    REFUSED(s_dir / "nothing.iso", "can't be opened");
    REFUSED(s_dir, "");
    CHECK(DiscImage_HasKnownName("A.ChD") && DiscImage_HasKnownName("a.CDI") && DiscImage_HasKnownName("b.zso") && !DiscImage_HasKnownName("c.rvz") && !DiscImage_HasKnownName("iso"));
    CHECK(DiscImage_Open("nothing", nullptr) == nullptr);
}

static void TestNames()
{
    // never outside the sheet's folder
    std::error_code ec;
    fs::create_directories(s_dir / "in", ec);
    Put("secret.bin", Raws(0, 5, 1));
    for (const std::string& name : std::vector<std::string>{ "../secret.bin", "..\\secret.bin", "..", ".", "/etc/passwd", "C:\\Windows\\win.ini", "C:secret.bin", "in/../../secret.bin",
                              PathToUtf8(s_dir / "secret.bin"), "\\\\server\\share\\secret.bin", "NUL", "CON", "secret.bin::$DATA", "aux.bin", "" })
        REFUSED(Put("in/x.cue", "FILE \"" + name + "\" BINARY\n TRACK 01 MODE1/2352\n  INDEX 01 00:00:00\n"), "next to it");
    // (a path from another computer means the file of that name beside the sheet)
    Put("in/secret.bin", Raws(0, 6, 1));
    if (auto d = OPEN(Put("in/x.cue", "FILE \"D:\\dumps\\SECRET.BIN\" BINARY\n TRACK 01 MODE1/2352\n  INDEX 01 00:00:00\n"))) CHECK(d->sectors() == 6);
#ifndef _WIN32
    CHECK(mkfifo((s_dir / "in" / "pipe.bin").c_str(), 0600) == 0);       // it would wait for ever
    REFUSED(Put("in/x.cue", "FILE \"pipe.bin\" BINARY\n TRACK 01 MODE1/2352\n  INDEX 01 00:00:00\n"), "next to it");
    REFUSED(s_dir / "in" / "pipe.bin", "not an ordinary file");
#endif
    fs::create_directories(s_dir / "in" / "folder.bin", ec);
    REFUSED(Put("in/x.cue", "FILE \"folder.bin\" BINARY\n TRACK 01 MODE1/2352\n  INDEX 01 00:00:00\n"), "next to it");

    // names in other languages, in the folder's, the sheet's and the file's name; the sheet in UTF-8
    // and in the encoding of its time. (Japanese 'so' and 'hyou' end in a backslash's byte in Shift-JIS.)
    struct Name { const char* utf8; const char* old; };
    const Name names[] = {
        { "\xE3\x82\xBD\xE3\x83\x8B\xE3\x83\x83\xE3\x82\xAF\xE8\xA1\xA8 (Track 1).bin", "\x83\x5C\x83\x6A\x83\x62\x83\x4E\x95\x5C (Track 1).bin" },   // Shift-JIS
        { "A\xE3\x82\xBD\xEF\xBD\xB1 (Track 1).bin", "A\x83\x5C\xB1 (Track 1).bin" },                                                                 // Shift-JIS with a half-width letter, one byte
        { "Pok\xC3\xA9 \xC3\x9C (Track 1).bin", "Pok\xE9 \xDC (Track 1).bin" },                                                                       // Windows-1252
        { "\xD0\x98\xD0\xB3\xD1\x80\xD0\xB0 (Track 1).bin", "\xC8\xE3\xF0\xE0 (Track 1).bin" },                                                       // Windows-1251
        { "\xE6\xB8\xB8\xE6\x88\xB2 (Track 1).bin", "\xB9\x43\xC0\xB8 (Track 1).bin" },                                                               // Big5
        { "\xEA\xB2\x8C\xEC\x9E\x84 (Track 1).bin", "\xB0\xD4\xC0\xD3 (Track 1).bin" },                                                               // EUC-KR
        { "\xF0\x9F\x92\xBF e\xCC\x81 (Track 1).bin", nullptr } };                                                                                    // outside UTF-16's first plane; a loose accent
    int number = 0;
    for (const Name& n : names)
    {
        const std::string folder = "l" + std::to_string(number++) + "_" + std::string(n.utf8).substr(0, std::string(n.utf8).find(" ("));
        fs::create_directories(s_dir / PathFromUtf8(folder), ec);
        const uint64_t sectors = 5 + (uint64_t)number;
        Put(folder + "/" + n.utf8, Raws(0, sectors, 1));
        std::string second = n.utf8;
        second.replace(second.find("Track 1"), 7, "Track 2");
        Put(folder + "/" + second, Raws(0, 3, 1));                       // (one letter off: not that one)
        for (const char* name : { n.utf8, n.old })
        {
            if (!name) continue;
            if (auto d = OPEN(Put(folder + "/" + n.utf8 + ".cue", "FILE \"" + std::string(name) + "\" BINARY\n TRACK 01 MODE1/2352\n  INDEX 01 00:00:00\n")))
                CHECK(d->sectors() == sectors);
            if (auto d = OPEN(Put(folder + "/x.cue", "FILE \"E:\\disc\\" + std::string(name) + "\" BINARY\n TRACK 01 MODE1/2352\n  INDEX 01 00:00:00\n")))
                CHECK(d->sectors() == sectors);
        }
        Data chd = Chd(Users(0, 9), 2048, 2048, {}, false);
        if (auto d = OPEN(Put(folder + "/" + n.utf8 + ".chd", chd))) CHECK(d->sectors() == 9);
    }
    // two files the old name could mean: asked for instead of guessed. A name in UTF-8 means only itself
    Put("in/\xC3\xA9.bin", Raws(0, 5, 1));
    Put("in/\xC3\xA8.bin", Raws(0, 5, 1));
    REFUSED(Put("in/x.cue", "FILE \"\x8E\x9F.bin\" BINARY\n TRACK 01 MODE1/2352\n  INDEX 01 00:00:00\n"), "several files");
    REFUSED(Put("in/x.cue", "FILE \"\xC3\xAA.bin\" BINARY\n TRACK 01 MODE1/2352\n  INDEX 01 00:00:00\n"), "next to it");
    // Shift-JIS 'hyou' ends in a backslash's byte: the name's tail behind it is no proof, another file may be called so
    fs::create_directories(s_dir / "sj", ec);
    const std::string hyou = "FILE \"D:\\x\\\x95\x5C" "music.bin\" BINARY\n TRACK 01 MODE1/2352\n  INDEX 01 00:00:00\n";
    Put("sj/\xE8\xA1\xA8music.bin", Raws(0, 7, 1));
    if (auto d = OPEN(Put("sj/x.cue", hyou))) CHECK(d->sectors() == 7);
    Put("sj/music.bin", Raws(0, 3, 1));
    REFUSED(Put("sj/x.cue", hyou), "several files");
#ifdef __APPLE__
    // a Mac's disk takes no name that isn't UTF-8: such a name in a sheet is read as Western European, as on Windows
    std::ofstream(s_dir / "in" / PathFromUtf8("g\xC3\xA9\xC3\xBF.bin"), std::ios::binary) << std::string(2352 * 4, '\0');
    if (auto d = OPEN(Put("in/x.cue", "FILE \"g\xE9\xFF.bin\" BINARY\n TRACK 01 AUDIO\n  INDEX 01 00:00:00\n"))) CHECK(d->sectors() == 4);
#elif !defined(_WIN32)
    // names that are no text at all, on systems where a name is bytes
    const std::string bytes = "g\xE9\xFF.bin";
    std::ofstream(s_dir / "in" / fs::path(bytes), std::ios::binary) << std::string(2352 * 4, '\0');
    if (auto d = OPEN(Put("in/x.cue", "FILE \"" + bytes + "\" BINARY\n TRACK 01 AUDIO\n  INDEX 01 00:00:00\n"))) CHECK(d->sectors() == 4);
    REFUSED(s_dir / fs::path(bytes), "can't be opened");
#endif
}

static void TestLarge()
{
    // a two-layer DVD's size: sectors and places above 32 bits. The file has a hole, it takes no room
    const fs::path path = s_dir / "large.iso";
    const uint64_t last = 4200000;
    { std::ofstream(path, std::ios::binary) << "x"; }
#ifndef _WIN32
    signal(SIGXFSZ, SIG_IGN);   // under a limit on file sizes (ulimit -f) the write fails instead of ending the test; it is left out then
#endif
#ifdef _WIN32
    DWORD got = 0;
    const HANDLE h = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, 0, nullptr);
    const bool sparse = DeviceIoControl(h, FSCTL_SET_SPARSE, nullptr, 0, nullptr, 0, &got, nullptr);
    CloseHandle(h);
    if (!sparse) { printf("no large file here, left out\n"); return; }
#endif
    std::fstream f(path, std::ios::binary | std::ios::in | std::ios::out);
    f.seekp((std::streamoff)(last * 2048));
    const Data d = User(last);
    f.write((const char*)d.data(), 2048);
    f.close();
    if (f.fail()) printf("no large file here, left out\n");
    else if (auto disc = OPEN(path)) CHECK(disc->sectors() == last + 1 && IsData(*disc, last, d) && IsData(*disc, last - 1, Data(2048)) && Nothing(*disc, last + 1));
    std::error_code ec;
    fs::remove(path, ec);
}

static void TestInUse()
{
    // files that become shorter, longer or go away while the disc is in the drive
    std::error_code ec;
    const Data iso = Users(0, 50);
    const std::pair<const char*, Data> kinds[] = { { "u1.iso", iso }, { "u2.bin", Raws(0, 50, 1) }, { "u3.cso", Cso(iso, Pack::Zso, 2048, 0) },
                                                   { "u4.chd", Chd(iso, 2048, 2048, {}, false) } };
    for (const auto& [name, data] : kinds)
    {
        const fs::path path = Put(name, data);
        auto d = OPEN(path);
        if (!d) continue;
        CHECK(IsData(*d, 49, User(49)));
        fs::resize_file(path, 4096, ec);
        if (!ec) CHECK(Nothing(*d, 40));
        else printf("%s can't be cut off while it's open here\n", name);
        Put(name, data);
        CHECK(IsData(*d, 30, User(30)));                                 // it came back
        Data more = data;
        more.resize(more.size() + 100000);
        Put(name, more);
        CHECK(IsData(*d, 49, User(49)) && Nothing(*d, 50));              // the disc stays as it was when it was put in
        fs::remove(path, ec);
        CHECK(IsData(*d, 10, User(10)));
    }

    // several threads at one image, and a disc change in the middle of it
    Data frames;
    for (uint64_t n = 0; n < 64; n++) Add(frames, Frame(n < 32 ? Raw(n, 2) : Music(n), n >= 32));
    const std::vector<ChdText> texts = { { Tag("CHT2"), "TRACK:1 TYPE:MODE2_RAW SUBTYPE:NONE FRAMES:32" }, { Tag("CHT2"), "TRACK:2 TYPE:AUDIO SUBTYPE:NONE FRAMES:32" } };
    DiscTray tray;
    uint32_t changes = 9;
    CHECK(!tray.Get(&changes) && changes == 0);
    tray.Put(OPEN(Put("t1.chd", Chd(frames, 2448, 2448 * 8, texts, true))));
    std::atomic<int> wrong{ 0 }, reads{ 0 };
    std::atomic<bool> stop{ false };
    std::vector<std::thread> threads;
    for (int k = 0; k < 4; k++)
        threads.emplace_back([&, k]
        {
            std::mt19937 rng((unsigned)k);
            while (!stop)
            {
                const auto disc = tray.Get();
                if (!disc) continue;
                const uint64_t n = rng() % 64;
                if (disc->tracks().size() == 1) wrong += n < 50 && !IsData(*disc, n, User(n));
                else if (n < 32) wrong += !IsData(*disc, n, User(n));
                else wrong += !IsRaw(*disc, n, Music(n));
                reads++;
            }
        });
    const fs::path second = Put("t2.iso", iso), first = s_dir / "t1.chd";
    for (int k = 0; k < 40; k++)
    {
        const int before = reads;
        while (reads < before + 50) std::this_thread::yield();
        tray.Put(k % 4 == 3 ? nullptr : Open(k % 2 ? first : second));
        if (k % 4 == 3) tray.Put(Open(first));
    }
    stop = true;
    for (auto& t : threads) t.join();
    tray.Get(&changes);
    CHECK(wrong == 0 && changes == 51);
}

// Random damage: it must come back, and what it says must fit together (tools/fuzz does the same for longer)
static void TestDamage()
{
    Data frames;
    for (uint64_t n = 0; n < 24; n++) Add(frames, Frame(Raw(n, 2), false, Sub(Q(n), false)));
    Data iso = Users(0, 9);
    const std::vector<std::pair<const char*, Data>> good = {
        { "r.cue", [] { const std::string s = kGameCue; return Data(s.begin(), s.end()); }() },
        { "r.cso", Cso(iso, Pack::Cso, 2048, 0) }, { "r.cso", Cso(iso, Pack::Cso2, 4096, 2) }, { "r.cso", Cso(iso, Pack::Zso, 2048, 1) },
        { "r.chd", Chd(frames, 2448, 2448 * 8, { { Tag("CHT2"), "TRACK:1 TYPE:MODE2_RAW SUBTYPE:RW FRAMES:24" } }, true) },
        { "r.chd", Chd(iso, 2048, 2048, {}, false) } };
    std::mt19937 rng(7);
    int opened = 0, refused = 0;
    for (const auto& [name, data] : good)
        for (int round = 0; round < 150; round++)
        {
            Data d = data;
            for (int k = (int)(rng() % 6); k >= 0; k--)
            {
                const size_t range = std::min<size_t>(d.size(), rng() % 2 ? 160 : d.size());
                d[rng() % range] = rng() % 3 ? (uint8_t)rng() : (uint8_t)(rng() % 2 ? 0xFF : 0);
            }
            if (rng() % 8 == 0) d.resize(rng() % d.size());
            std::string error;
            const auto disc = DiscImage_Open(Put(name, d), &error);
            if (!disc)
            {
                refused++;
                if (error.empty() || !Utf8_IsValid(error)) CHECK(!"a message for the player");
                continue;
            }
            opened++;
            uint64_t end = 0;
            bool fits = !disc->tracks().empty() && !disc->sessions().empty();
            for (const DiscTrack& t : disc->tracks())
            {
                fits = fits && t.sectors && t.start >= end && t.pregap <= t.start - end && t.start + t.sectors <= disc->sectors();
                end = t.start + t.sectors;
            }
            if (!fits) CHECK(!"the tracks fit together");
            Data out(2352 * 2);
            for (uint64_t n = 0; n < 300; n++)
            {
                disc->read_data(n, 2, out.data());
                disc->read_raw(n, out.data());
                disc->subq(n, out.data());
                DiscImage_Position(*disc, n);
            }
        }
    CHECK(opened > 100 && refused > 100);
}

static int List(const char* name)
{
    std::string error;
    const auto d = DiscImage_Open(PathFromForeign(name), &error);
    if (!d) return printf("%s\n", error.c_str()), 1;
    static const char* const kinds[] = { "audio", "mode1", "mode2" };
    printf("sectors %llu, medium %d\n", (unsigned long long)d->sectors(), (int)d->medium());
    for (const DiscTrack& t : d->tracks())
    {
        uint32_t sum = 0, subs = 0, unreadable = 0, right = 0;
        auto add = [](uint32_t& s, const uint8_t* p, size_t n) { for (size_t i = 0; i < n; i++) s = (s ^ p[i]) * 16777619u + 1; };
        uint8_t x[2352], q[12];
        for (uint64_t n = t.start - t.pregap; n < t.start + t.sectors; n++)
        {
            const bool good = t.whole ? d->read_raw(n, x) : d->read_data(n, 1, x);
            unreadable += !good;
            add(sum, x, t.whole ? 2352 : 2048);
            if (d->subq(n, q)) subs++, right += discs::QChecksumRight(q);
        }
        printf("track %d %s session %d start %llu pregap %u sectors %llu sum %08x unreadable %u q %u right %u\n", t.number, kinds[(int)t.kind], t.session,
               (unsigned long long)t.start, t.pregap, (unsigned long long)t.sectors, sum, unreadable, subs, right);
    }
    return 0;
}

int main(int argc, char** argv)
{
    if (argc > 2 && std::string(argv[1]) == "--list")
    {
        int bad = 0;
        for (int i = 2; i < argc; i++) bad |= List(argv[i]);
        return bad;
    }
    s_dir = fs::temp_directory_path() / ("recomparch_disc_test_" + std::to_string(TEST_PID()));
    fs::create_directories(s_dir);
    const std::pair<const char*, void (*)()> tests[] = { { "single files", TestSingleFiles }, { "CUE sheets", TestCue }, { "GD-ROM", TestGdRom }, { "CDI", TestCdi },
        { "CSO and ZSO", TestCso }, { "CHD", TestChd }, { "wrong sheets", TestWrongSheets }, { "names", TestNames }, { "large file", TestLarge },
        { "files in use", TestInUse }, { "damage", TestDamage } };
    for (const auto& [name, run] : tests)
    {
        const int before = s_failed;
        run();
        printf("%-14s %s\n", name, s_failed == before ? "ok" : "FAILED");
        fflush(stdout);
    }
    std::error_code ec;
    fs::remove_all(s_dir, ec);
    printf("%d checks, %d failed\n", s_checks, s_failed);
    return s_failed != 0;
}
