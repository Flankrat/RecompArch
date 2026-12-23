// SPDX-License-Identifier: GPL-3.0-or-later
// RecompArch. test_start.cpp: tests of unit DCB1, written from NOTE.md, ANSWERS.md and TESTS-IDEAS.md (T1 to T15).
// R and a number is a row of the second round of answers; it changes T7. F is the fourth round; it changes T3 and T13.
// Build, in the unit's folder: clang++ -std=c++20 -g -fsanitize=address,undefined -I. out/start.cpp out/tests/test_start.cpp -o test_start
#include "pretend_machine.h"

#include <algorithm>
#include <functional>

namespace
{
using Bytes = std::vector<uint8_t>;

void put32(Bytes& b, size_t at, uint32_t v) { for (int i = 0; i < 4; ++i) b[at + size_t(i)] = uint8_t(v >> (8 * i)); }

Bytes record(const std::string& name, uint32_t block, uint32_t bytes, uint8_t flags = 0, uint8_t extended = 0)
{
    Bytes r(33 + name.size() + (name.size() % 2 == 0 ? 1 : 0));
    r[0] = uint8_t(r.size());
    r[1] = extended;
    put32(r, 2, block);
    put32(r, 10, bytes);
    r[25] = flags;
    r[32] = uint8_t(name.size());
    std::copy(name.begin(), name.end(), r.begin() + 33);
    return r;
}

struct Image                                                // writes a small file system into a pretend machine
{
    PretendMachine& pc;
    uint32_t start;
    Image(PretendMachine& m, int number, uint32_t from, uint32_t sectors, const std::string& bootName) : pc(m), start(from)
    {
        pc.kind = DC_DISC_GDROM;
        pc.tracks.push_back({ number, from >= 45000 ? 2 : 1, 0, from, sectors, from >= 45000 ? 1 : 0 });
        for (uint32_t i = 0; i < 16; ++i)
        {
            Bytes s(2048);
            for (uint32_t b = 0; b < 2048; ++b) s[b] = uint8_t(0x30 + i + b % 32);
            if (i == 0) { std::string n = bootName; n.resize(16, ' '); std::copy(n.begin(), n.end(), s.begin() + 0x60); }
            pc.sectors[from + i] = s;
        }
        descriptor(16, 1);
        descriptor(17, 255);
        directory(0, {});
    }
    void descriptor(uint32_t at, uint8_t kind, uint32_t blockSize = 2048, uint32_t rootBytes = 2048)
    {
        Bytes s(2048);
        s[0] = kind;
        std::memcpy(&s[1], "CD001", 5);
        s[128] = uint8_t(blockSize); s[129] = uint8_t(blockSize >> 8);
        const Bytes root = record(std::string(1, '\0'), start + 20, rootBytes, 2);
        std::copy(root.begin(), root.end(), s.begin() + 156);
        pc.sectors[start + at] = s;
    }
    void directory(uint32_t sector, const std::vector<Bytes>& records)
    {
        Bytes s;
        for (const Bytes& r : records) s.insert(s.end(), r.begin(), r.end());
        s.resize(2048);
        pc.sectors[start + 20 + sector] = s;
    }
};

struct Try { int why; DcBiosRegs regs; };
Try run(PretendMachine& m, const DcBiosProgram* p = nullptr)
{
    Try t{ 0, {} };
    std::memset(&t.regs, 0xCC, sizeof t.regs);
    t.why = DcBiosStart_Run(&m.host, p, &t.regs);
    return t;
}

bool holdsFile(PretendMachine& m, uint32_t sector, uint32_t bytes)
{
    const uint8_t* p = m.at(0x8C010000, bytes);
    for (uint32_t i = 0; i < bytes; ++i) if (p[i] != PretendMachine::pattern(sector + i / 2048, i % 2048)) return false;
    for (uint64_t i = 0x10000 + uint64_t(bytes); i < m.memory.size(); ++i) if (m.memory[size_t(i)] != 0) return false;      // nothing behind it
    return true;
}

bool holdsBootArea(PretendMachine& m, uint32_t sector)      // all 16 sectors, the first stack's place too (F-R15)
{
    for (uint32_t i = 0; i < 16; ++i) if (std::memcmp(m.at(0x8C008000 + i * 2048, 2048), m.sectors[sector + i].data(), 2048) != 0) return false;
    return true;
}

void checkState(PretendMachine& m, const DcBiosRegs& r)
{
    const uint32_t entries[5] = { 0x8C0000B0, 0x8C0000B4, 0x8C0000B8, 0x8C0000BC, 0x8C0000E0 };        // T2
    for (int i = 0; i < 5; ++i) CHECK_EQ(m.word(entries[i]), m.host.call_address[i]);
    CHECK_EQ(m.word(0x8C0000C0), 0u);
    CHECK_EQ(r.pc, 0x8C010000u);
    CHECK_EQ(r.pr, m.host.end_address);                     // T4, as far as this unit goes
    CHECK_EQ(r.vbr, m.host.vector_base);
    CHECK_EQ(r.fpscr, 0x00040001u);
    CHECK_EQ(r.sr, 0x400000F0u);                            // T5
    CHECK_EQ(r.r[15], 0x8C00FFF0u);                         // T3, F-R15: below every program, above the disc's description
    for (int i = 0; i < 15; ++i) CHECK_EQ(r.r[i], 0u);
}

void plainPrograms()
{
    PretendMachine m;
    Bytes code(100);
    for (size_t i = 0; i < code.size(); ++i) code[i] = uint8_t(i + 1);
    const DcBiosProgram p{ code.data(), 100 };
    const Try t = run(m, &p);                               // T1
    CHECK_EQ(t.why, DC_START_OK);
    CHECK(std::memcmp(m.at(0x8C010000, 100), code.data(), 100) == 0);
    checkState(m, t.regs);
    size_t used = 0;
    for (uint8_t b : m.memory) used += b != 0;
    CHECK(used <= 100 + 20);                                // the program, the entries, nothing else

    const Bytes big(17u << 20, 1);
    for (const auto& [size, why] : std::initializer_list<std::pair<uint32_t, int>>{ { 0, DC_START_EMPTY }, { 17u << 20, DC_START_TOO_LARGE },
             { 0xFF0001, DC_START_TOO_LARGE }, { 0xFFFFFFFF, DC_START_TOO_LARGE }, { 0xFF0000, DC_START_OK }, { 0xFEFFFF, DC_START_OK }, { 0xFEF001, DC_START_OK } })
    {                                                       // F-size
        PretendMachine n;
        const Bytes before = n.memory;
        const DcBiosProgram q{ big.data(), size };
        const Try u = run(n, &q);
        CHECK_EQ(u.why, why);
        if (why == DC_START_OK)
        {
            checkState(n, u.regs);
            CHECK_EQ(uint32_t(std::count(n.memory.begin() + 0x10000, n.memory.end(), uint8_t(1))), size);
            CHECK(n.memory[0x10000 + size - 1] == 1 && std::count(n.memory.begin() + 0x8000, n.memory.begin() + 0x10000, uint8_t(0)) == 0x8000);
        }
        else CHECK(n.lines.size() == 1 && n.memory == before);
    }
    const DcBiosProgram none{ nullptr, 5 };
    CHECK_EQ(run(m, &none).why, DC_START_EMPTY);
}

void largeFiles()                                           // F-size: a disc's file has the same limit as a plain program
{
    for (const auto& [size, why] : std::initializer_list<std::pair<uint32_t, int>>{ { 0xFEFFFF, DC_START_OK }, { 0xFF0000, DC_START_OK }, { 0xFF0001, DC_START_TOO_LARGE } })
    {
        PretendMachine m;
        Image d(m, 3, 45000, 9000, "MAIN.BIN");
        d.directory(0, { record("MAIN.BIN;1", 45200, size) });
        const Bytes before = m.memory;
        const Try t = run(m);
        CHECK_EQ(t.why, why);
        if (why != DC_START_OK) { CHECK(m.memory == before && m.lines.size() == 1); continue; }
        CHECK(holdsFile(m, 45200, size));
        CHECK(holdsBootArea(m, 45000));
        checkState(m, t.regs);
    }
}

void noHighDensityData()                                    // F6: nothing to start from, however sound the ordinary part is
{
    for (const bool music : { false, true })
    {
        PretendMachine m;
        Image a(m, 1, 0, 1000, "ONE.BIN"), b(m, 2, 2000, 1000, "TWO.BIN");
        a.directory(0, { record("ONE.BIN", 100, 1) });
        b.directory(0, { record("TWO.BIN", 2100, 1) });
        if (music) m.tracks.push_back({ 3, 2, 1, 45000, 1000, 1 });
        const Bytes before = m.memory;
        CHECK_EQ(run(m).why, DC_START_NO_DATA_TRACK);
        CHECK(m.reads.empty() && m.memory == before && m.lines.size() == 1);
    }
}

void soundDiscs()
{
    {                                                       // T6, T8, T14
        PretendMachine m;
        Image d(m, 3, 45000, 1000, "MAIN.BIN");
        d.directory(0, { record(std::string(1, '\0'), 45020, 2048, 2), record("OTHER.BIN;1", 45100, 9), record("MAIN.BIN;1", 45200, 5000) });
        m.sectors[45001][5] ^= 0xFF;
        const Try t = run(m);
        CHECK_EQ(t.why, DC_START_OK);
        CHECK(holdsFile(m, 45200, 5000));
        CHECK(holdsBootArea(m, 45000));
        checkState(m, t.regs);

        PretendMachine n;                                   // T15
        n.kind = m.kind; n.tracks = m.tracks; n.sectors = m.sectors;
        const Try u = run(n);
        CHECK(n.memory == m.memory);
        CHECK(std::memcmp(&t.regs, &u.regs, sizeof t.regs) == 0);
    }
    {                                                       // T7 after R1a: the lowest number, wherever it stands in the list
        PretendMachine m;
        Image b(m, 5, 50000, 1000, "TWO.BIN"), a(m, 3, 45000, 1000, "ONE.BIN");
        a.directory(0, { record("ONE.BIN;1", 45100, 2048) });
        b.directory(0, { record("TWO.BIN;1", 50100, 4096) });
        m.tracks.push_back({ 6, 2, 1, 60000, 1000, 1 });
        m.tracks.push_back({ 1, 1, 0, 0, 400, 0 });
        m.tracks.push_back({ 9, 1, 0, 500, 400, 0 });
        CHECK_EQ(run(m).why, DC_START_OK);
        CHECK(holdsFile(m, 45100, 2048));
        CHECK(std::memcmp(m.at(0x8C008000, 2048), m.sectors[45000].data(), 2048) == 0);
    }
    {                                                       // T9, T10, T11, T12, small letters
        PretendMachine m;
        Image d(m, 3, 45000, 1000, "game.bin");
        d.descriptor(16, 0);
        d.descriptor(17, 2);
        d.descriptor(18, 1, 2048, 4096);
        d.descriptor(19, 255);
        d.directory(0, { record("AAA;1", 45100, 9) });
        d.directory(1, { record("GAME.BIN", 45300, 2048, 2), record("GAME.BIN;1", 45400, 3000, 0, 1) });
        CHECK_EQ(run(m).why, DC_START_OK);
        CHECK(holdsFile(m, 45401, 3000));
    }
}

// R1: data at 45000 with descriptor and directory, music, then data; and another data track right behind that one
void severalTracks()
{
    struct Case { int why; uint32_t block, bytes; };
    const Case cases[] = {
        { DC_START_OK, 60000, 5000 }, { DC_START_OK, 60498, 4096 },                        // to the last sector of track 5
        { DC_START_OK, 60500, 5000 }, { DC_START_OK, 45900, 5000 },
        { DC_START_OK, 60899, 1 }, { DC_START_DAMAGED, 60899, 2049 },
        { DC_START_DAMAGED, 60499, 2049 },                                                // goes over from track 5 into 6
        { DC_START_DAMAGED, 45999, 2049 },                                                // from data into music
        { DC_START_DAMAGED, 50000, 100 }, { DC_START_DAMAGED, 59999, 4096 },              // music
        { DC_START_DAMAGED, 48000, 100 }, { DC_START_DAMAGED, 100, 100 }, { DC_START_DAMAGED, 70000, 100 },       // no track; ordinary part; behind the disc
        { DC_START_DAMAGED, 0xFFFFFFF0, 100 },                                            // in a track that can't be
    };
    const auto disc = [](PretendMachine& m)
    {
        m.tracks = { { 6, 2, 0, 60500, 400, 1 }, { 1, 1, 0, 0, 450, 0 }, { 2, 1, 1, 600, 400, 0 }, { 5, 2, 0, 60000, 500, 1 }, { 4, 2, 1, 50000, 10000, 1 },
                     { 7, 2, 0, 0xFFFFFFF0, 100, 1 } };
    };
    for (const Case& c : cases)
    {
        PretendMachine m;
        disc(m);
        Image d(m, 3, 45000, 1000, "MAIN.BIN");
        d.directory(0, { record("MAIN.BIN;1", c.block, c.bytes) });
        const Bytes before = m.memory;
        const Try t = run(m);
        CHECK_EQ(t.why, c.why);
        if (t.why != c.why) std::printf("  block %u, %u bytes\n", unsigned(c.block), unsigned(c.bytes));
        if (c.why != DC_START_OK) { CHECK(m.memory == before && m.lines.size() == 1); continue; }
        CHECK(holdsFile(m, c.block, c.bytes));
        CHECK(std::memcmp(m.at(0x8C008000, 2048), m.sectors[45000].data(), 2048) == 0);  // the boot area is track 3's (R1b)
        checkState(m, t.regs);
    }
    for (const uint32_t place : { 60100u, 50000u, 60499u })                               // the directory: in the last tracks, in music, over a track's end
    {
        PretendMachine m;
        disc(m);
        Image d(m, 3, 45000, 1000, "MAIN.BIN");
        d.descriptor(16, 1, 2048, 4096);
        put32(m.sectors[45016], 156 + 2, place);
        Bytes s = record("MAIN.BIN;1", 60200, 3000);
        s.resize(2048);
        m.sectors[place] = Bytes(2048);
        m.sectors[place + 1] = s;
        CHECK_EQ(run(m).why, place == 60100 ? DC_START_OK : DC_START_DAMAGED);
        if (place == 60100) CHECK(holdsFile(m, 60200, 3000));
    }
}

void names()                                                // R3
{
    struct Case { const char *boot, *disc; bool same; };
    const Case cases[] = {
        { "MAIN", "MAIN.;1", true }, { "MAIN.", "MAIN;1", true }, { "MAIN.", "MAIN.;1", true }, { "MAIN", "MAIN.", true }, { "main.;1", "MAIN", true },
        { "MAIN.BIN", "MAIN.BIN.;1", true }, { "MAIN", "MAIN..;1", false }, { "MAIN..", "MAIN.;1", false }, { "MAIN.BIN", "MAIN.;1", false },
        { "MAINBIN", "MAIN.BIN;1", false }, { ".", "MAIN.;1", false }, { ".", ".;1", false },
    };
    for (const Case& c : cases)
    {
        PretendMachine m;
        Image d(m, 3, 45000, 1000, c.boot);
        d.directory(0, { record(c.disc, 45200, 5000) });
        CHECK_EQ(run(m).why, c.same ? DC_START_OK : DC_START_NO_SUCH_FILE);
        if (c.same) CHECK(holdsFile(m, 45200, 5000));
    }
}

void filesInPieces()                                        // R4
{
    const std::pair<size_t, uint8_t> marks[] = { { 25, 128 }, { 25, 129 }, { 26, 1 }, { 27, 1 }, { 27, 255 } };
    std::string general;
    {
        PretendMachine m;
        Image d(m, 3, 45000, 1000, "MAIN.BIN");
        d.directory(0, { record("MAIN.BIN;1", 45999, 5000) });
        CHECK_EQ(run(m).why, DC_START_DAMAGED);
        if (!m.lines.empty()) general = m.lines[0];
    }
    for (const auto& [at, value] : marks)
        for (const uint32_t bytes : { 4096u, 0u, 17u << 20 })
        {
            PretendMachine m;
            Image d(m, 3, 45000, 1000, "MAIN.BIN");
            Bytes first = record("MAIN.BIN;1", 45200, bytes), other = record("AAA.BIN;1", 45300, 4096);
            first[at] = other[at] = value;
            d.directory(0, { other, first, record("MAIN.BIN;1", 45202, 1000) });
            const Bytes before = m.memory;
            CHECK_EQ(run(m).why, DC_START_DAMAGED);
            CHECK(m.memory == before);
            CHECK(m.lines.size() == 1 && m.lines[0] != general);

            d.directory(0, { other, record("MAIN.BIN;1", 45202, 1000) });                  // another file of that kind is in nobody's way
            CHECK_EQ(run(m).why, DC_START_OK);
            CHECK(holdsFile(m, 45202, 1000));
        }
}

void refusedDiscs()                                         // T13
{
    struct Case { int why; std::function<void(PretendMachine&, Image&)> damage; };
    const auto file = [](uint32_t block, uint32_t bytes) { return std::vector<Bytes>{ record("MAIN.BIN;1", block, bytes) }; };
    const Case cases[] = {
        { DC_START_NO_DISC, [](auto& m, auto&) { m.kind = DC_DISC_NONE; } },
        { DC_START_NO_DISC, [](auto& m, auto&) { m.tracks.clear(); } },
        { DC_START_NO_DATA_TRACK, [](auto& m, auto&) { m.kind = DC_DISC_SOUND; } },
        { DC_START_NO_DATA_TRACK, [](auto& m, auto&) { m.tracks[0].audio = 1; } },
        { DC_START_ORDINARY_CD, [](auto& m, auto&) { m.kind = DC_DISC_CD; } },
        { DC_START_ORDINARY_CD, [](auto& m, auto&) { m.kind = DC_DISC_CD_XA; } },
        { DC_START_READ_FAILED, [](auto& m, auto&) { m.readsFail = true; } },
        { DC_START_READ_FAILED, [](auto& m, auto&) { m.badSector = 45016; } },
        { DC_START_READ_FAILED, [](auto& m, auto&) { m.badSector = 45020; } },
        { DC_START_READ_FAILED, [](auto& m, auto&) { m.badSector = 45200; } },
        { DC_START_READ_FAILED, [](auto& m, auto&) { m.badSector = 45202; } },
        { DC_START_DAMAGED, [](auto& m, auto&) { m.tracks[0].sectors = 10; } },
        { DC_START_DAMAGED, [](auto& m, auto&) { m.tracks[0].sectors = 0xFFFFFFFF; } },
        { DC_START_NOT_A_FILE_SYSTEM, [](auto& m, auto&) { m.tracks[0].sectors = 16; } },
        { DC_START_NOT_A_FILE_SYSTEM, [](auto&, auto& d) { d.descriptor(16, 1, 512); } },
        { DC_START_NOT_A_FILE_SYSTEM, [](auto&, auto& d) { d.descriptor(16, 255); } },
        { DC_START_NOT_A_FILE_SYSTEM, [](auto& m, auto&) { m.sectors[45016][3] = 'X'; } },
        { DC_START_NOT_A_FILE_SYSTEM, [](auto&, auto& d) { for (uint32_t i = 16; i < 900; ++i) d.descriptor(i, 2); } },
        { DC_START_NO_SUCH_FILE, [](auto&, auto& d) { d.directory(0, {}); } },
        { DC_START_NO_SUCH_FILE, [](auto&, auto& d) { d.descriptor(16, 1, 2048, 0); } },
        { DC_START_NO_SUCH_FILE, [](auto& m, auto&) { std::memset(&m.sectors[45000][0x60], ' ', 16); } },
        { DC_START_EMPTY, [=](auto&, auto& d) { d.directory(0, file(45200, 0)); } },
        { DC_START_TOO_LARGE, [=](auto&, auto& d) { d.directory(0, file(45200, 17u << 20)); } },
        { DC_START_TOO_LARGE, [=](auto&, auto& d) { d.directory(0, file(45200, 0xFFFFFFFF)); } },
        { DC_START_DAMAGED, [=](auto&, auto& d) { d.directory(0, file(200, 5000)); } },                   // counted from the track: not tried
        { DC_START_DAMAGED, [=](auto&, auto& d) { d.directory(0, file(45999, 5000)); } },
        { DC_START_DAMAGED, [=](auto&, auto& d) { d.directory(0, file(0xFFFFFFFF, 5000)); } },
        { DC_START_DAMAGED, [](auto&, auto& d) { d.descriptor(16, 1, 2048, 0xFFFFFFFF); } },
        { DC_START_DAMAGED, [](auto& m, auto&) { m.sectors[45016][156] = 5; } },
        { DC_START_DAMAGED, [](auto& m, auto&) { m.sectors[45020][0] = 5; } },
        { DC_START_DAMAGED, [](auto& m, auto&) { m.sectors[45020][32] = 200; } },
        { DC_START_DAMAGED, [](auto& m, auto&) {                                                            // past the sector's end
              Bytes& s = m.sectors[45020];
              std::fill(s.begin(), s.end(), uint8_t(0));
              for (size_t at = 0; at + 34 <= 2048; at += 34) { s[at] = 34; s[at + 32] = 1; }
              s[2006] = 200; } },
    };
    for (const Case& c : cases)
    {
        PretendMachine m;
        Image d(m, 3, 45000, 1000, "MAIN.BIN");
        d.directory(0, file(45200, 5000));
        c.damage(m, d);
        const Bytes before = m.memory;
        const int why = run(m).why;
        CHECK_EQ(why, c.why);
        if (why != c.why) std::printf("  case %d\n", int(&c - cases));
        CHECK_EQ(m.lines.size(), size_t(1));
        if (m.badSector != 45200) CHECK(m.memory == before);
    }
}

void randomDiscs()
{
    std::mt19937 dice(20261222);
    int started = 0;
    for (int round = 0; round < 3000; ++round)
    {
        static PretendMachine m;
        m.sectors.clear(); m.tracks.clear(); m.lines.clear(); m.reads.clear();
        Image d(m, 3, 45000, 1000, "MAIN.BIN");
        std::vector<Bytes> records;
        for (int i = 0; i < 40; ++i) records.push_back(record("FILE" + std::to_string(i) + ".BIN;1", 45200, 5000));
        records.push_back(record("MAIN.BIN;1", 45200, 5000));
        d.directory(0, records);
        const int hits = int(dice() % 4) + 1;
        for (int i = 0; i < hits; ++i)
        {
            const uint32_t where = uint32_t(dice() % 3);
            Bytes& s = m.sectors[where == 0 ? 45016 : 45020];
            const size_t at = where == 0 ? 156 + dice() % 34 : where == 1 ? dice() % 2048 : 40 * 44 + dice() % 60;
            s[at] = uint8_t(dice());
        }
        const int why = run(m).why;
        CHECK(why >= DC_START_OK && why <= DC_START_ORDINARY_CD);
        CHECK(m.reads.size() < 1200);
        started += why == DC_START_OK;
    }
    CHECK(started > 0 && started < 3000);
}
} // namespace

int main()
{
    plainPrograms();
    largeFiles();
    noHighDensityData();
    soundDiscs();
    severalTracks();
    names();
    filesInPieces();
    refusedDiscs();
    randomDiscs();
    return report("dcb1");
}
