// SPDX-License-Identifier: GPL-3.0-or-later
// recomparch_saturn_disc_test: the console's drive with discs made here (runtime/saturn/disc.h): what the drive gets for each
// sector, and a program that gives the drive its commands: table of contents, data sectors, music, position, another disc.
// No game, no console file; the discs don't call themselves Saturn discs, and none of them is started.
#include "saturn/disc.h"
#include "saturn/saturn.h"
#include "saturn/sh2_asm.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <exception>
#include <string>

namespace {

int g_checks, g_failed;
void Check(bool ok, const std::string& what)
{
    g_checks++;
    if (!ok) { g_failed++; std::printf("FAILED: %s\n", what.c_str()); }
}
void Same(uint32_t have, uint32_t want, const std::string& what)
{
    char text[64];
    std::snprintf(text, sizeof text, ": 0x%X instead of 0x%X", have, want);
    Check(have == want, what + (have == want ? "" : text));
}

uint8_t DataByte(int disc, uint32_t sector, uint32_t i) { return uint8_t(sector * 7 + i * 13 + (i >> 8) + uint32_t(disc)); }

struct TestDisc final : saturn::DiscImage
{
    std::vector<saturn::DiscTrack> list;
    uint32_t count;
    int number;
    bool raw = true, broken = false; // raw: false = an image of only the 2048 bytes; broken: sectors 20 to 29 are missing
    TestDisc(int n, std::vector<saturn::DiscTrack> t, uint32_t sectors) : list(std::move(t)), count(sectors), number(n) {}
    const std::vector<saturn::DiscTrack>& tracks() const override { return list; }
    uint32_t sectors() const override { return count; }
    bool Data(uint32_t s) const
    {
        bool data = list[0].data;
        for (const auto& t : list) if (int32_t(s) >= t.start - int32_t(t.pregap)) data = t.data;
        return data;
    }
    bool read_raw(uint32_t s, uint8_t out[2352]) override
    {
        if (!raw || (broken && s >= 20 && s < 30)) { std::memset(out, 0xEE, 500); return false; } // (what a cut-off file may leave)
        std::memset(out, 0, 2352);
        if (Data(s)) { std::memset(out + 1, 0xFF, 10); out[15] = 1; return read_data(s, out + 16); }
        for (int i = 0; i < 588; i++) // a loud square wave on the left, 441 Hz
        {
            const int v = ((s * 588 + uint32_t(i)) / 50) & 1 ? 12000 : -12000;
            out[i * 4] = uint8_t(v); out[i * 4 + 1] = uint8_t(v >> 8);
        }
        return true;
    }
    bool read_data(uint32_t s, uint8_t out[2048]) override
    {
        if (!Data(s) || (broken && s >= 20 && s < 30)) { std::memset(out, 0xEE, 500); return false; }
        for (uint32_t i = 0; i < 2048; i++) out[i] = DataByte(number, s, i);
        return true;
    }
};

// ---- the drive's side, without a console ---------------------------------------------------------
struct Q { int control, track, index, relative, absolute; bool right, pause; };
int Bcd(uint8_t v) { return (v >> 4) * 10 + (v & 15); }
Q ReadQ(const uint8_t* pw)
{
    uint8_t q[12] = {};
    for (int i = 0; i < 96; i++) q[i / 8] |= uint8_t((pw[i] >> 6 & 1) << (7 - i % 8));
    uint32_t crc = 0;
    for (int i = 0; i < 80; i++) // CRC-16 of the first ten bytes, stored upside down
    {
        crc = crc << 1 ^ ((((crc >> 15) ^ (q[i / 8] >> (7 - i % 8))) & 1) ? 0x1021 : 0);
        crc &= 0xFFFF;
    }
    return { q[0], q[1] == 0xAA ? 170 : Bcd(q[1]), Bcd(q[2]), (Bcd(q[3]) * 60 + Bcd(q[4])) * 75 + Bcd(q[5]), (Bcd(q[7]) * 60 + Bcd(q[8])) * 75 + Bcd(q[9]),
             (crc ^ 0xFFFF) == uint32_t(q[10] << 8 | q[11]), (pw[0] & 0x80) != 0 };
}

std::shared_ptr<TestDisc> Mixed(int number) // data, music with a pause of 150 sectors before it, music right behind that
{
    return std::make_shared<TestDisc>(number, std::vector<saturn::DiscTrack>{ { true, 0, 0 }, { false, 1000, 150 }, { false, 2000, 0 } }, 6000);
}

void TestSectors()
{
    uint8_t s[2352 + 96];
    auto disc = Mixed(1);
    saturn::InsertDisc(disc);
    const struct { int32_t sector; Q want; } cases[] = {
        { -150, { 0x41, 1, 0, 149, 0, true, true } }, { -1, { 0x41, 1, 0, 0, 149, true, true } }, { 0, { 0x41, 1, 1, 0, 150, true, false } },
        { 849, { 0x41, 1, 1, 849, 999, true, false } }, { 850, { 0x01, 2, 0, 149, 1000, true, true } }, { 999, { 0x01, 2, 0, 0, 1149, true, true } },
        { 1000, { 0x01, 2, 1, 0, 1150, true, false } }, { 1999, { 0x01, 2, 1, 999, 2149, true, false } }, { 2000, { 0x01, 3, 1, 0, 2150, true, false } },
        { 5999, { 0x01, 3, 1, 3999, 6149, true, false } }, { 6000, { 0x01, 170, 1, 0, 6150, true, false } }, { 6100, { 0x01, 170, 1, 100, 6250, true, false } } };
    for (const auto& c : cases)
    {
        Check(saturn::DriveSector(c.sector, s), "sector " + std::to_string(c.sector) + " can be read");
        const Q q = ReadQ(s + 2352);
        const std::string at = "sector " + std::to_string(c.sector) + ", Q channel: ";
        Check(q.right, at + "checksum");
        Same(q.control, c.want.control, at + "kind"); Same(q.track, c.want.track, at + "track"); Same(q.index, c.want.index, at + "index");
        Same(q.relative, c.want.relative, at + "time in the track"); Same(q.absolute, c.want.absolute, at + "time on the disc");
        Check(q.pause == c.want.pause, at + "pause bit");
    }
    disc->raw = false; // only the 2048 bytes: the rest is put around them
    Check(saturn::DriveSector(33, s), "a sector of an image with 2048 bytes each");
    Check(!s[0] && s[1] == 0xFF && s[10] == 0xFF && !s[11] && s[12] == 0 && s[13] == 0x02 && s[14] == 0x33 && s[15] == 1, "its head: the sector's time and mode 1");
    bool same = true;
    for (uint32_t i = 0; i < 2048; i++) same &= s[16 + i] == DataByte(1, 33, i);
    Check(same, "its bytes");
    uint32_t crc = 0; // (the CD's own CRC-32, low bit first)
    for (int i = 0; i < 2064; i++) { crc ^= s[i]; for (int k = 0; k < 8; k++) crc = crc >> 1 ^ (crc & 1 ? 0xD8018001u : 0); }
    Same(s[2064] | s[2065] << 8 | s[2066] << 16 | uint32_t(s[2067]) << 24, crc, "its checksum");
    Same(saturn::UnreadableSectors(), 0, "nothing missing yet");
    Check(!saturn::DriveSector(1500, s) && saturn::UnreadableSectors() == 1, "music isn't in such an image: said, and counted");
    disc->raw = true; disc->broken = true;
    Check(!saturn::DriveSector(20, s) && !s[16] && !s[2000] && saturn::UnreadableSectors() == 2, "a missing sector: zeros, counted");
    Check(ReadQ(s + 2352).right && ReadQ(s + 2352).absolute == 170, "its Q channel is right all the same");

    const auto refused = [](std::vector<saturn::DiscTrack> t, uint32_t sectors) {
        try { saturn::InsertDisc(std::make_shared<TestDisc>(9, std::move(t), sectors)); return false; } catch (const std::exception&) { return true; }
    };
    Check(refused({}, 100), "refused: no tracks");
    Check(refused(std::vector<saturn::DiscTrack>(100, { false, 0, 0 }), 1000), "refused: 100 tracks");
    Check(refused({ { true, -1, 0 } }, 1000), "refused: a track before the disc");
    Check(refused({ { true, 1000, 0 } }, 1000), "refused: a track behind the disc's end");
    Check(refused({ { true, 0, 0 }, { false, 500, 0 }, { false, 400, 0 } }, 1000), "refused: tracks in the wrong order");
    Check(refused({ { true, 0, 0 }, { false, 500, 500 } }, 1000), "refused: a pause longer than the track before it");
    Check(refused({ { true, 0, 0 }, { false, 500, 0xFFFFFFFF } }, 1000), "refused: an endless pause");
    Check(refused({ { true, 0, 0 } }, 0), "refused: an empty disc");
    Check(refused({ { true, 0, 0 } }, 0xFFFFFFFF), "refused: a disc without end");
    Check(saturn::DriveSector(0, s) && s[16] == DataByte(1, 0, 0), "a refused disc leaves the old one in");
    Check(!refused({ { true, 0, 0 }, { false, 500, 499 } }, 501), "the longest pause and the shortest track are fine");
    saturn::RemoveDisc();
    Check(!saturn::DriveSector(0, s), "no disc, no sector");
}

// ---- a console with a program that hands our commands to the drive -------------------------------
constexpr uint32_t kCode = 0x06004000, kBox = 0x06021000, kUncached = 0x20000000, kBuffer = 0x06030000;

saturn::Program Messenger()
{
    std::vector<uint16_t> memory(0x400);
    saturn::Asm a(memory.data(), kCode, kCode);
    a.Const(8, 0x25890008); a.Const(9, kUncached | kBox); a.Const(10, 0x25818000);
    a.Const(1, 0x25B00400); a.Const(0, 0x020F); a.StoreW(1, 0);         // the sound chip's volume; the drive's music: left to the
    a.Const(1, 0x25B00216); a.Const(0, 0x00FF); a.StoreW(1, 0);         // left, right to the right
    a.Const(1, 0x25B00236); a.Const(0, 0x00EF); a.StoreW(1, 0);
    a.PoolHere();
    const uint32_t top = a.pc;
    a.Load(0, 9); a.Test(0, 0); a.BranchBack(true, top);
    a.Set(0, -8); a.Op(0x8180);                                         // mov.w r0,@(0,r8): takes the old answers' signs away
    for (int k = 0; k < 4; k++) { a.LoadAt(0, 9, 4 + k * 4); a.Op(uint16_t(0x8188 + k * 2)); } // the command's four words
    const uint32_t wait = a.pc;
    a.Op(0x8580); a.Op(0xC801); a.BranchBack(true, wait);               // until it is taken (bit 0)
    for (int k = 0; k < 4; k++) { a.Op(uint16_t(0x8588 + k * 2)); a.Op(uint16_t(0x1908 + k)); } // the answer: @(0x20...,r9)
    a.LoadAt(1, 9, 0x14); a.Test(1, 1);
    const uint32_t none = a.BranchLater(true);
    a.LoadAt(2, 9, 0x18);
    const uint32_t ready = a.pc;
    a.Op(0x8580); a.Op(0xC802); a.BranchBack(true, ready);              // data to fetch (bit 1)
    const uint32_t more = a.pc;
    a.Load(0, 10); a.Store(2, 0); a.Add(2, 4); a.Op(0x4110); a.BranchBack(false, more); // dt r1
    a.Land(none);
    a.Op(0x8580); a.Op(0x190C);
    a.Set(0, 0); a.Store(9, 0);
    a.Bra(top); a.Nop();
    a.Pool();
    saturn::Program p;
    p.entry = kCode;
    std::vector<uint8_t> bytes;
    for (uint32_t at = kCode; at < a.pc; at += 2) { bytes.push_back(uint8_t(a.Word(at) >> 8)); bytes.push_back(uint8_t(a.Word(at))); }
    p.parts.push_back({ kCode, bytes });
    return p;
}

std::string g_messages;
int g_left, g_right; // the loudest since it was put to 0
void Frames(int n)
{
    saturn::Frame f;
    while (n--)
    {
        saturn::RunFrame(f);
        for (uint32_t i = 0; i < f.sound_frames; i++) { g_left = std::max(g_left, std::abs(int(f.sound[i * 2]))); g_right = std::max(g_right, std::abs(int(f.sound[i * 2 + 1]))); }
    }
}
void Put32(uint32_t a, uint32_t v) { for (int i = 0; i < 4; i++) saturn::Poke(a + uint32_t(i), uint8_t(v >> (24 - i * 8))); }

struct Answer { uint32_t word[4]; int status() const { return int(word[0] >> 8 & 0x0F); } };
Answer Command(uint32_t a, uint32_t b, uint32_t c, uint32_t d, uint32_t longs = 0)
{
    const uint32_t box[] = { 1, a, b, c, d, longs, kUncached | kBuffer };
    for (int i = 6; i >= 0; i--) Put32(kBox + uint32_t(i) * 4, box[i]);
    for (int i = 0; i < 60 && saturn::Peek32(kBox); i++) Frames(1);
    Check(!saturn::Peek32(kBox), "the drive answers command " + std::to_string(a >> 8));
    Put32(kBox, 0);
    Answer r;
    for (uint32_t i = 0; i < 4; i++) r.word[i] = saturn::Peek32(kBox + 0x20 + i * 4) & 0xFFFF;
    return r;
}
enum { kPause = 1, kPlay = 3, kOpen = 6 };
bool Until(int status, int frames)
{
    for (int i = 0; i < frames; i += 5) { if (Command(0, 0, 0, 0).status() == status) return true; Frames(5); }
    return false;
}

void Contents(const TestDisc& disc, const std::string& where)
{
    const Answer a = Command(0x0200, 0, 0, 0, 102);
    Same(a.word[1], 204, where + "table of contents: its size in words");
    Command(0x0600, 0, 0, 0);
    for (size_t i = 0; i < 99; i++)
    {
        const uint32_t want = i < disc.list.size() ? (disc.list[i].data ? 0x41000000u : 0x01000000u) | uint32_t(disc.list[i].start + 150) : 0xFFFFFFFFu;
        const uint32_t have = saturn::Peek32(kBuffer + uint32_t(i) * 4);
        if (have != want || i < disc.list.size()) Same(have, want, where + "table of contents: track " + std::to_string(i + 1));
    }
    Same(saturn::Peek32(kBuffer + 101 * 4) & 0xFFFFFF, disc.count + 150, where + "table of contents: the disc's end");
}

// `count` sectors from `sector` through a buffer partition, as programs do it
void ReadData(const TestDisc& disc, uint32_t sector, uint32_t count, const std::string& where)
{
    Command(0x4800, 0, 0, 0);                                   // partition 0 empty
    Command(0x4400, 0, 0, 0);                                   // filter 0 lets everything through...
    Command(0x4603, 0x00FF, 0, 0);                              // ...into partition 0
    Command(0x3000, 0, 0, 0);                                   // the drive's sectors to filter 0
    Command(0x6000, 0x0000, 0, 0);                              // 2048 bytes of each
    Command(0x1080, sector + 150, 0x0080, count);               // play so many from there
    Answer a{};
    for (int i = 0; i < 100; i++) { a = Command(0x5100, 0, 0, 0); if (a.word[3] >= count) break; Frames(3); }
    Same(a.word[3], count, where + "sectors that arrived");
    Command(0x6300, 0, 0, count, count * 512);
    Command(0x0600, 0, 0, 0);
    for (uint32_t s = 0; s < count; s++)
    {
        const bool missing = disc.broken && sector + s >= 20 && sector + s < 30;
        uint32_t wrong = 0;
        for (uint32_t i = 0; i < 2048; i++) wrong += saturn::Peek(kBuffer + s * 2048 + i) != (missing ? 0 : DataByte(disc.number, sector + s, i));
        Same(wrong, 0, where + "wrong bytes in sector " + std::to_string(sector + s));
    }
}

void TestConsole(bool pal)
{
    const std::string where = pal ? "50 Hz: " : "60 Hz: ";
    saturn::Config config;
    config.pal = pal;
    config.memory_cartridge = false;
    saturn::Callbacks c{};
    c.log = [](void*, bool, const char* text) { g_messages += std::string(text) + "\n"; };
    c.load = [](void*, saturn::SaveKind, void*, size_t) { return false; };
    c.save = [](void*, saturn::SaveKind, const void*, size_t) {};
    saturn::Open(config, c);
    auto first = Mixed(1);
    saturn::InsertDisc(first);
    saturn::Start(Messenger());
    Check(Until(kPause, 400), where + "the drive finds the disc");
    Contents(*first, where);

    Command(0xE000, 0, 0, 0);                                   // what kind of disc: one with data, not a Saturn's
    Answer kind{};
    for (int i = 0; i < 60; i++) { Frames(5); kind = Command(0xE100, 0, 0, 0); if (kind.status() != 0x0F && kind.word[1]) break; }
    Same(kind.word[1], 2, where + "kind of disc");
    ReadData(*first, 0, 4, where);
    ReadData(*first, 833, 8, where + "further in: ");
    first->broken = true;
    ReadData(*first, 18, 4, where + "damaged: ");
    Check(saturn::UnreadableSectors() >= 2, where + "damaged: counted");
    first->broken = false;
    first->raw = false;
    ReadData(*first, 40, 3, where + "2048 bytes a sector: ");
    first->raw = true;

    g_left = g_right = 0;
    Command(0x1080, 1200 + 150, 0x0080, 2000);                  // music
    Check(Until(kPlay, 100), where + "music plays");
    Frames(30);
    Check(g_left > 1000, where + "music on the left (" + std::to_string(g_left) + ")");
    Check(g_right < g_left / 20, where + "nothing on the right (" + std::to_string(g_right) + ")");
    const Answer q = Command(0x2000, 0, 0, 0, 3);               // the Q channel: kind, track, index, time in the track, on the disc
    Same(q.word[1], 5, where + "Q channel: its size in words");
    Command(0x0600, 0, 0, 0);
    Same(saturn::Peek32(kBuffer) >> 8, 0x010201, where + "Q channel: kind, track and index");
    const uint32_t relative = (saturn::Peek32(kBuffer) & 0xFF) << 16 | saturn::Peek32(kBuffer + 4) >> 16;
    const uint32_t absolute = (saturn::Peek32(kBuffer + 4) << 16 & 0xFF0000) | saturn::Peek32(kBuffer + 8) >> 16;
    Check(relative > 200 && relative < 600, where + "Q channel: time in the track (" + std::to_string(relative) + ")");
    Same(absolute, relative + 1000 + 150, where + "Q channel: time on the disc");

    saturn::InsertDisc(nullptr);
    Check(Until(kOpen, 60), where + "the lid is open");
    auto second = std::make_shared<TestDisc>(2, std::vector<saturn::DiscTrack>{ { true, 0, 0 }, { false, 700, 0 } }, 900);
    saturn::InsertDisc(second);
    Check(Until(kPause, 400), where + "the second disc is found");
    Contents(*second, where + "second disc: ");
    Command(0xE000, 0, 0, 0);
    Frames(120);
    ReadData(*second, 5, 2, where + "second disc: ");
    Check(g_messages.empty(), where + "messages: " + g_messages);
    saturn::Close();
    saturn::RemoveDisc();
}

} // namespace

int main()
{
    try
    {
        TestSectors();
        TestConsole(false);
        TestConsole(true);
    }
    catch (const std::exception& e)
    {
        std::printf("FAILED: %s\n", e.what());
        return 1;
    }
    std::printf("%d checks, %d failed\n", g_checks, g_failed);
    return g_failed ? 1 : 0;
}
