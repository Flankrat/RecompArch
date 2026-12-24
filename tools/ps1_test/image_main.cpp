// SPDX-License-Identifier: GPL-3.0-or-later
// recomparch_ps1_disc_test: PlayStation discs from the player's image file to a running game (runtime/ps1/ps1_image.h,
// ps1_play_open_disc), with small discs made here around our own game (tools/tests/ps1/game.c): every kind of image,
// what a disc says about itself, discs of other consoles, damaged ones, and changing the disc.
// Usage: recomparch_ps1_disc_test [--play IMAGE [PICTURES [PICTURE.ppm [PROGRAM]]]]
//   --play: says what a disc is and runs it, interpreted (for homebrew discs), or PROGRAM with that disc in the drive; then how loud
//   it was on the left and right, for every half second
#include "ps1/ps1_boot.h"
#include "ps1/ps1_image.h"

extern "C"
{
#include "ps1/ps1_play.h"
}

#include "../test_harness/run_folder.h"
#include "make_ps1_disc.h"

#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <iterator>
#include <random>

namespace fs = std::filesystem;
using namespace make_ps1_disc;

namespace
{
int s_checks = 0, s_failed = 0;
fs::path s_dir;
void Check(bool ok, const std::string& what)
{
    s_checks++;
    if (!ok) s_failed++, std::printf("FAILED: %s\n", what.c_str());
}
fs::path Put(const std::string& name, const Data& d)
{
    const fs::path p = s_dir / name;
    std::ofstream(p, std::ios::binary | std::ios::trunc).write((const char*)d.data(), (std::streamsize)d.size());
    return p;
}
fs::path Put(const std::string& name, const std::string& text) { return Put(name, Data(text.begin(), text.end())); }
// a sector of compressed sound (XA: Mode 2 Form 2, 2324 bytes of it), so many sectors before the data track's end
constexpr size_t kSoundFromEnd = 5;
Data Sound(uint64_t n)
{
    Data d = Raw(n, 2);
    const uint8_t sub[8] = { 1, 3, 0x64, 1, 1, 3, 0x64, 1 };   // file 1, channel 3, sound, Form 2, real time
    std::copy(sub, sub + 8, d.begin() + 16);
    for (size_t i = 24; i < 2348; i++) d[i] = (uint8_t)(i * 11 + n);
    return d;
}

// One disc as every kind of image; two seconds' gap and ten sectors of music behind the data where the kind can hold music
std::vector<fs::path> Images(const std::vector<Data>& s, const std::string& name)
{
    Data iso, bin, most;
    for (size_t n = 0; n < s.size(); n++)
    {
        const Data w = n + kSoundFromEnd == s.size() ? Sound(n) : Whole(s[n], n);
        Add(iso, s[n]);
        Add(bin, w);
        most.insert(most.end(), w.begin() + 16, w.end());
    }
    Data music, frames;
    for (uint64_t n = 0; n < 10; n++) Add(music, Music(n));
    for (size_t n = 0; n < s.size(); n++) Add(frames, Frame(n + kSoundFromEnd == s.size() ? Sound(n) : Whole(s[n], n), false));
    frames.resize((frames.size() / 2448 + 3) / 4 * 4 * 2448);
    for (uint64_t n = 0; n < 10; n++) Add(frames, Frame(Music(n), true));
    frames.resize((frames.size() / 2448 + 3) / 4 * 4 * 2448);
    const std::vector<ChdText> texts = {
        { Tag("CHT2"), "TRACK:1 TYPE:MODE2_RAW SUBTYPE:NONE FRAMES:" + std::to_string(s.size()) + " PREGAP:0 PGTYPE:MODE1 PGSUB:RW POSTGAP:0" },
        { Tag("CHT2"), "TRACK:2 TYPE:AUDIO SUBTYPE:NONE FRAMES:10 PREGAP:150 PGTYPE:MODE1 PGSUB:RW POSTGAP:0" } };
    const std::string tail = "FILE \"" + name + ".m.bin\" BINARY\n  TRACK 02 AUDIO\n    PREGAP 00:02:00\n    INDEX 01 00:00:00\n";
    Put(name + ".m.bin", music);
    Put(name + ".bin", bin);
    Put(name + ".2336.bin", most);
    return { Put(name + ".iso", iso), Put(name + ".cue", "FILE \"" + name + ".bin\" BINARY\n  TRACK 01 MODE2/2352\n    INDEX 01 00:00:00\n" + tail),
             Put(name + ".2336.cue", "FILE \"" + name + ".2336.bin\" BINARY\n  TRACK 01 MODE2/2336\n    INDEX 01 00:00:00\n" + tail),
             Put(name + ".chd", Chd(frames, 2448, 2448 * 8, texts, false)), Put(name + ".packed.chd", Chd(frames, 2448, 2448 * 8, texts, true)) };
}

struct Run { uint32_t picture = 0; int32_t width = 0, height = 0; bool stopped = true; const char* why = nullptr; std::vector<int> loud; };
Run Play(const Ps1Image& d, int pictures, const char* shot = nullptr)
{
    Run r;
    ps1_machine_card_slot(0, true);
    ps1_machine_card_slot(1, false);
    r.why = ps1_play_open_disc(&d.reader, d.Region(), d.stack, d.program.data(), (uint32_t)d.program.size(), nullptr, d.european, nullptr);
    if (r.why) return r;
    Ps1Frame f = {};
    for (int i = 0; i < pictures; i++)
    {
        ps1_machine_pad(0, (uint16_t)(i / 60 % 2 ? 0x20 : 0x80));   // (right, left)
        ps1_machine_frame(&f);
        if (i % 30 == 0) r.loud.resize(r.loud.size() + 2);
        for (uint32_t n = 0; n < f.sound_frames * 2; n++) r.loud[r.loud.size() - 2 + n % 2] = std::max(r.loud[r.loud.size() - 2 + n % 2], std::abs((int)f.sound[n]));
    }
    r.width = f.width, r.height = f.height, r.picture = 2166136261u;
    std::ofstream out;
    if (shot) out.open(shot, std::ios::binary), out << "P6 " << f.width << " " << f.height << " 255\n";
    for (int32_t y = 0; y < f.height; y++)
        for (int32_t x = 0; x < f.width; x++)
        {
            const uint32_t v = f.pixels[(f.y + y) * f.pitch + f.x + x];
            r.picture = (r.picture ^ (v & 0xFFFFFF)) * 16777619u;
            if (shot) out.put((char)(v >> 16)).put((char)(v >> 8)).put((char)v);
        }
    uint32_t pc = 0;
    r.stopped = ps1_play_stopped(&pc) != 0;
    return r;
}

const std::string kCnf = "BOOT = cdrom:\\GAME\\SLUS_987.65;1\r\nTCB = 4\r\nEVENT = 16\r\nSTACK = 801FFFF0\r\n";
const std::string kLicence = "          Licensed  by          nobody at all, Amer  ica ";   // (made up: the word is what counts)

void Test(const Data& program)
{
    std::string error;
    // ---- every kind of image: the same disc, the same pictures
    const std::vector<Data> disc = Volume({ { "SYSTEM.CNF", Text(kCnf) }, { "GAME/SLUS_987.65", program }, { "GAME/OTHER.DAT", User(3) } }, kLicence);
    uint32_t first = 0;
    for (const fs::path& p : Images(disc, "own"))
    {
        const std::string name = p.filename().string();
        const auto d = Ps1Image_Open(p, error);
        Check(d != nullptr, name + " opens: " + error);
        if (!d) continue;
        Check(Ps1Image_Recognise(*d->source), name + " is known as a PlayStation disc");
        Check(d->id == "SLUS-98765" && d->start == "GAME/SLUS_987.65" && d->volume == "OWN DISC" && d->region == "SCEA" && !d->european && d->stack == 0x801FFFF0,
              name + ": what the disc says");
        Check(d->program == program, name + ": the program, whole");
        Check(d->tracks.size() == (name == "own.iso" ? 1u : 2u) && !d->tracks[0].music && d->reader.sectors == disc.size() + (name == "own.iso" ? 0 : 160), name + ": its tracks");
        // sound: a sector of XA whole or without its header, and the music's bytes, left sample first (a .chd has them the other way round)
        const uint32_t at = (uint32_t)(disc.size() - kSoundFromEnd);
        Data got(2352), want = Sound(at);
        if (name == "own.2336.cue") Check(!d->reader.raw(d->reader.disc, at, got.data()) && d->reader.mode2(d->reader.disc, at, got.data()) && std::equal(want.begin() + 16, want.end(), got.begin()), name + ": XA sound without its header");
        else if (name != "own.iso") Check(d->reader.raw(d->reader.disc, at, got.data()) && got == want, name + ": XA sound");
        for (uint32_t n = 0; n < 10 && name != "own.iso"; n++)
            Check(d->tracks[1].music && d->tracks[1].start == disc.size() + 150 && d->reader.raw(d->reader.disc, d->tracks[1].start + n, got.data()) && got == Music(n), name + ": music");
        const Run r = Play(*d, 400);
        Check(!r.why && !r.stopped && r.width == 350 && r.height == 240, name + " plays");
        if (!first) first = r.picture;
        Check(first && r.picture == first, name + ": the same picture as from the first image");
        // the console's own system reads the disc in the drive; another one is put in, then none
        uint8_t sector[2048];
        Check(ps1_machine_disc_sector(16, sector) && Data(sector, sector + 2048) == disc[16], name + ": the drive reads it");
        std::vector<Data> other = disc;
        other[16][40] = '2';
        Data flat;
        for (const Data& s : other) Add(flat, s);
        const auto second = Ps1Image_Open(Put("second.iso", flat), error);
        Check(second && ps1_machine_disc_put(nullptr, nullptr) && !ps1_machine_disc_sector(16, sector), name + ": taken out, nothing is read");
        Ps1Frame f = {};
        for (int i = 0; i < 30; i++) ps1_machine_frame(&f);
        Check(second && ps1_machine_disc_put(&second->reader, second->Region()) && ps1_machine_disc_sector(16, sector) && Data(sector, sector + 2048) == other[16], name + ": the next disc is in");
        Check(!ps1_machine_disc_ready(), name + ": the drive has to come up to speed again");
        for (int i = 0; i < 120; i++) ps1_machine_frame(&f);
        uint32_t pc = 0;
        Check(ps1_machine_disc_ready() && !ps1_play_stopped(&pc), name + ": and the game goes on");
        ps1_play_close();
    }

    // ---- what discs say, or don't
    const auto open = [&](const std::vector<File>& files, const std::string& licence = "") {
        Data flat;
        for (const Data& s : Volume(files, licence)) Add(flat, s);
        error.clear();
        return Ps1Image_Open(Put("one.iso", flat), error);
    };
    {
        const auto d = open({ { "PSX.EXE", program } });
        Check(d && d->start == "PSX.EXE" && d->id.empty() && d->region.empty() && !d->Region() && !d->stack && !d->european, "homebrew without SYSTEM.CNF and licence");
        const Run r = d ? Play(*d, 200) : Run();
        Check(d && !r.why && !r.stopped && r.width == 350, "it plays");
        if (d && !r.why) ps1_play_close();
    }
    for (const std::string line : { "BOOT=cdrom:game\\main.exe\n", "boot = cdrom0:\\GAME\\MAIN.EXE;1 more words\n", "X\n\nBOOT = cdrom:/GAME/MAIN.EXE;1" })
    {
        const auto d = open({ { "SYSTEM.CNF", Text(line) }, { "GAME/MAIN.EXE", program } });
        Check(d && d->program == program && d->id.empty(), "the program's name written as " + line);
    }
    Data europe = program;
    std::memcpy(&europe[0x4C], "for Europe", 10);
    struct { const char* name; bool marked; const char* licence; bool european; const char* region; } const places[] = {
        { "SLES_987.65", false, "", true, "" }, { "SLUS_987.65", true, "", true, "" }, { "SLPS_987.65", false, "", false, "" },
        { "SLUS_987.65", false, "Licensed by  x Euro pe", true, "SCEE" }, { "SLES_987.65", true, "Licensed by  x Inc.", false, "SCEI" }, { "SLES_987.65", false, "Amer ica", true, "" } };
    for (const auto& p : places)
    {
        const auto d = open({ { "SYSTEM.CNF", Text(std::string("BOOT = cdrom:\\") + p.name + ";1") }, { p.name, p.marked ? europe : program } }, p.licence);
        Check(d && d->european == p.european && d->region == p.region, std::string("the console's place: ") + p.name + " " + p.licence);
    }

    // ---- what isn't one: a sentence each
    // (Row: as the hub's installer has it, install/rom_disc.h. ours: a PlayStation disc, though it can't be played)
    struct Row { std::string title, set; int number = 1, count = 1; std::vector<uint8_t> program; std::string refuse; };
    const auto refused = [&](const std::vector<File>& files, const char* says, bool ours) {
        const auto d = open(files);
        Check(!d && error.find(says) != std::string::npos, std::string("refused with \"") + says + "\": " + error);
        std::string why;
        const auto image = DiscImage_Open(s_dir / "one.iso", &why);
        Row row;
        Check(image && Ps1Disc(*image, row) == ours && row.program.empty() && (row.refuse.find(says) != std::string::npos) == ours, std::string("and by the row: ") + says);
    };
    for (const char* name : { "own.iso", "own.cue", "own.chd" })
    {
        const auto image = DiscImage_Open(s_dir / name, &error);
        Row row;
        Check(image && Ps1Disc(*image, row) && row.title == "OWN DISC" && row.program == program && row.refuse.empty() && row.count == 1, std::string("the row knows ") + name);
    }
    refused({ { "SYSTEM.CNF", Text("BOOT2 = cdrom0:\\SLUS_987.65;1\r\nVER = 1.00\r\n") }, { "SLUS_987.65", program } }, "PlayStation 2 disc", false);
    refused({ { "README.TXT", Text("hello") } }, "isn't a PlayStation disc", false);
    refused({ { "SYSTEM.CNF", Text("TCB = 4\r\n") } }, "say which program to start", true);
    refused({ { "SYSTEM.CNF", Text("BOOT = cdrom:\\GONE.EXE;1") } }, "isn't on it", true);
    refused({ { "SYSTEM.CNF", Text("BOOT = cdrom:\\GAME") } }, "isn't on it", true);
    refused({ { "SYSTEM.CNF", Text("BOOT = cdrom:\\A.EXE;1") }, { "A.EXE", User(1) } }, "can't be read", true);
    Check(!Ps1Image_Open(s_dir / "not there.cue", error) && !error.empty(), "a file that isn't there");
    Check(!Ps1Image_Open(Put("music.cue", "FILE \"own.m.bin\" BINARY\n  TRACK 01 AUDIO\n    INDEX 01 00:00:00\n"), error) && !error.empty(), "a music disc");

    // one of several, when the disc's name says so
    const struct { const char *name, *title; int number; } names[] = { { "MY_GAME_DISC2", "MY_GAME", 2 }, { "MY GAME DISK 1", "MY GAME", 1 }, { "GAME-CD3", "GAME", 3 },
        { "OWN DISC", "OWN DISC", 0 }, { "DISC1", "DISC1", 0 }, { "RACECD1", "RACECD1", 0 }, { "GAME_DISC10", "GAME_DISC10", 0 }, { "GAME 2", "GAME 2", 0 }, { "", "", 0 } };
    for (const auto& n : names)
    {
        std::string title = n.name;
        Check(ps1_boot::NumberIn(title) == n.number && title == n.title, std::string("a disc called ") + n.name);
    }

    // ---- damaged and cut-off images: refused or opened, never a crash
    {
        Data flat;
        for (const Data& s : disc) Add(flat, s);
        std::mt19937 random(7);
        int opened = 0;
        for (int i = 0; i < 600; i++)
        {
            Data bad = flat;
            if (i % 6 == 5) bad.resize(random() % bad.size());
            else
                for (unsigned k = 0; k < 1 + random() % 12; k++)
                {
                    const size_t where[] = { 16 * 2048 + 156, kRoot * 2048, kFolder * 2048, 20 * 2048 };   // (the root's record, both folders, SYSTEM.CNF)
                    bad[where[random() % 4] + random() % 200] = (uint8_t)random();
                }
            error.clear();
            const auto d = Ps1Image_Open(Put("bad.iso", bad), error);
            Check(d ? d->program.size() > 0x800 : !error.empty(), "a damaged disc has a program or a reason");
            if (!d) continue;
            Ps1Image_Recognise(*d->source);
            if (++opened > 40) continue;
            const Run r = Play(*d, 5);
            if (!r.why) ps1_play_close();
        }
        Check(opened > 20 && opened < 580, "some of them open");
    }
    // a table of contents that no CD has
    ps1_machine_card_slot(0, true);
    if (const auto d = Ps1Image_Open(s_dir / "own.cue", error); d && !Play(*d, 1).why)
    {
        uint8_t sector[2048];
        for (int i = 0; i < 5; i++)
        {
            std::vector<Ps1DiscTrack> t = d->tracks;
            Ps1DiscReader r = d->reader;
            if (i == 0) r.count = 0;
            if (i == 1) t[1].number = 3;
            if (i == 2) t[1].start = 0;
            if (i == 3) r.sectors = 100;
            if (i == 4) r.sectors = 500000;
            r.tracks = t.data();
            Check(!ps1_machine_disc_put(&r, nullptr) && !ps1_machine_disc_sector(16, sector), "a table of contents that can't be is refused");
        }
        ps1_play_close();
    }
}
}   // namespace

int main(int argc, char** argv)
{
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    if (argc > 2 && !std::strcmp(argv[1], "--play"))
    {
        std::string error;
        const auto d = Ps1Image_Open(argv[2], error);
        if (!d) return std::printf("%s\n", error.c_str()), 1;
        std::printf("\"%s\" starts %s (%s), region %s, %s, stack %08X, %zu tracks, %u sectors\n", d->volume.c_str(), d->start.c_str(), d->id.empty() ? "no number" : d->id.c_str(),
                    d->region.empty() ? "none" : d->region.c_str(), d->european ? "50 a second" : "60 a second", (unsigned)d->stack, d->tracks.size(), (unsigned)d->reader.sectors);
        if (argc > 5)
        {
            std::ifstream in(argv[5], std::ios::binary);
            d->program.assign(std::istreambuf_iterator<char>(in), {});
        }
        const Run r = Play(*d, argc > 3 ? std::atoi(argv[3]) : 600, argc > 4 ? argv[4] : nullptr);
        if (r.why) return std::printf("can't be started: %s\n", r.why), 1;
        ps1_play_close();
        for (size_t i = 0; i < r.loud.size(); i += 2) std::printf("%d/%d ", r.loud[i], r.loud[i + 1]);
        return std::printf("\n%dx%d, picture %08X%s\n", (int)r.width, (int)r.height, (unsigned)r.picture, r.stopped ? ", the program stopped" : ""), 0;
    }
    std::ifstream f(PS1_TEST_PROGRAM, std::ios::binary);
    const Data program{ std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>() };
    Check(program.size() > 0x800, "the test's program is there");
    s_dir = NewRunFolder("recomparch_ps1_disc_test");
    if (!s_failed) Test(program);
    std::printf("%d checks, %d failed\n", s_checks, s_failed);
    return s_failed ? 1 : 0;
}
