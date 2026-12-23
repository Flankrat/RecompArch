// SPDX-License-Identifier: GPL-3.0-or-later
// The reader of PlayStation 3 program files (runtime/ps3/loader/ps3_file). Every file in here is made up in
// this test. Part of recomparch_ps3_test; ppu_cases.cpp has its main().
#include "../../runtime/ps3/loader/ps3_file.h"
#include "../../runtime/ps3/loader/sfo.h"

#include <algorithm>

#include <cstdio>
#include <ctime>
#include <random>
#include <string>
#include <vector>

using namespace ps3;

namespace
{
int s_checks = 0, s_failures = 0;
void Check(bool ok, const std::string& what)
{
    s_checks++;
    if (ok) return;
    s_failures++;
    if (s_failures <= 40) std::printf("FAIL: %s\n", what.c_str());
}

using Bytes = std::vector<uint8_t>;
void Put(Bytes& f, size_t at, uint64_t v, int bytes)
{
    if (f.size() < at + bytes) f.resize(at + bytes);
    for (int i = 0; i < bytes; i++) f[at + i] = uint8_t(v >> (8 * (bytes - 1 - i)));
}
void PutIdent(Bytes& f, int word_size, uint32_t type, uint32_t machine)
{
    f.assign(word_size == 2 ? 64 : 52, 0);
    Put(f, 0, 0x7F454C46, 4);
    f[4] = uint8_t(word_size);
    f[5] = 2; // big-endian
    f[6] = 1;
    Put(f, 16, type, 2);
    Put(f, 18, machine, 2);
}

// Code at 0x10000 (file 0x100), data at 0x20000 (file 0x180) with the start descriptor
Bytes MakePpuFile(uint32_t type = 2)
{
    Bytes f;
    PutIdent(f, 2, type, 21);
    Put(f, 24, type == 2 ? 0x20000 : 0, 8); // entry: the descriptor
    Put(f, 32, 64, 8);                      // segment table
    Put(f, 54, 56, 2);
    Put(f, 56, 2, 2);
    const uint64_t segs[2][5] = { { 5, 0x100, 0x10000, 0x40, 0x40 }, { 6, 0x180, 0x20000, 0x10, 0x1000 } };
    for (int i = 0; i < 2; i++)
    {
        const size_t p = 64 + 56 * size_t(i);
        Put(f, p, 1, 4);
        Put(f, p + 4, segs[i][0], 4);
        Put(f, p + 8, segs[i][1], 8);
        Put(f, p + 16, segs[i][2], 8);
        Put(f, p + 24, segs[i][2], 8);
        Put(f, p + 32, segs[i][3], 8);
        Put(f, p + 40, segs[i][4], 8);
        Put(f, p + 48, 0x10000, 8);
    }
    Put(f, 0x180, 0x10008, 4); // the code's address
    Put(f, 0x184, 0x28000, 4); // the table of contents
    Put(f, 0x188, 0, 8);
    return f;
}

// One segment: `code` at local-store address `at`, 16 bytes longer in memory than in the file
Bytes MakeSpuFile(const std::vector<uint32_t>& code, uint32_t at)
{
    Bytes f;
    PutIdent(f, 1, 2, 23);
    const uint32_t bytes = uint32_t(code.size()) * 4;
    Put(f, 24, at, 4);
    Put(f, 28, 52, 4);
    Put(f, 42, 32, 2);
    Put(f, 44, 1, 2);
    const uint32_t header[8] = { 1, 0x80, at, at, bytes, bytes + 16, 5, 16 };
    for (int i = 0; i < 8; i++) Put(f, 52 + 4 * size_t(i), header[i], 4);
    for (size_t i = 0; i < code.size(); i++) Put(f, 0x80 + 4 * i, code[i], 4);
    return f;
}

Refusal Read(const Bytes& f, std::string* message = nullptr)
{
    ProgramFile p;
    const ReadResult r = ReadProgram(f.data(), f.size(), p);
    if (message) *message = r.message;
    return r.refusal;
}

void TestFiles()
{
    ProgramFile p;
    const Bytes ppu = MakePpuFile();
    Check(bool(ReadProgram(ppu.data(), ppu.size(), p)), "a PPU program is read");
    Check(p.kind == FileKind::PpuProgram && p.entry_descriptor == 0x20000 && p.entry == 0x10008 && p.toc == 0x28000,
          "PPU: the start descriptor is followed");
    Check(p.segments.size() == 2 && p.segments[1].memory_size == 0x1000 && p.segments[0].flags == 5, "PPU: segments");
    Bytes wide = ppu; // the start descriptor in 64-bit numbers
    Put(wide, 0x180, 0x10008, 8);
    Put(wide, 0x188, 0x28000, 8);
    Check(bool(ReadProgram(wide.data(), wide.size(), p)) && p.entry == 0x10008 && p.toc == 0x28000, "PPU: a 64-bit start descriptor");
    const Bytes module = MakePpuFile(0xFFA4);
    Check(bool(ReadProgram(module.data(), module.size(), p)) && p.kind == FileKind::PpuModule, "a module is read");

    const Bytes spu = MakeSpuFile({ 0x11223344, 0x55667788 }, 0x80);
    Check(bool(ReadProgram(spu.data(), spu.size(), p)) && p.kind == FileKind::SpuProgram && p.entry == 0x80, "an SPU program is read");
    Bytes store(kLocalStoreSize, 0xAA);
    LoadSpuProgram(spu.data(), p, store.data());
    Check(store[0x80] == 0x11 && store[0x87] == 0x88 && store[0x88] == 0 && store[0] == 0 && store[kLocalStoreSize - 1] == 0,
          "SPU: loaded into a cleared local store");

    // protected files: refused by name, with a sentence, whatever follows
    for (const std::string& name : { std::string("SCE\0", 4), std::string("\x7FPKG", 4), std::string("NPD\0", 4), std::string("SCEUF\0\0", 7) })
    {
        Bytes f(name.begin(), name.end());
        std::string message;
        Check(Read(f, &message) == Refusal::Protected && message.find("protected") != std::string::npos, "protected file refused (short)");
        f.resize(4096);
        Check(Read(f) == Refusal::Protected, "protected file refused");
    }

    Check(Read({}) == Refusal::NotAProgram, "an empty file");
    Check(Read({ 'h', 'e', 'l', 'l', 'o' }) == Refusal::NotAProgram, "a text");
    Bytes f = ppu;
    Put(f, 18, 62, 2);
    Check(Read(f) == Refusal::WrongMachine, "a PC program");
    f = ppu;
    f[5] = 1;
    Check(Read(f) == Refusal::WrongMachine, "the wrong byte order");
    f = ppu;
    Put(f, 4, 1, 1);
    Check(Read(f) == Refusal::WrongMachine, "a 32-bit PowerPC program (GameCube, Wii, Wii U)");

    const auto broken = [](Bytes b, size_t at, uint64_t v, int n, const char* what) {
        Put(b, at, v, n);
        Check(Read(b) == Refusal::Damaged, std::string("damaged: ") + what);
    };
    broken(ppu, 32, ~0ull - 8, 8, "segment table far outside (would overflow)");
    broken(ppu, 56, 0, 2, "no segments");
    broken(ppu, 56, 0xFFFF, 2, "more segments than fit");
    broken(ppu, 54, 8, 2, "segment entries too small");
    broken(ppu, 64 + 8, ~0ull, 8, "segment data far outside (would overflow)");
    broken(ppu, 64 + 32, 0x100000, 8, "segment longer than the file");
    broken(ppu, 64 + 40, 0x10, 8, "larger in the file than in memory");
    broken(ppu, 64 + 16, 0xFFFFFFF0, 8, "past the console's memory");
    broken(ppu, 64 + 56 + 16, 0x10020, 8, "segments overlap");
    broken(ppu, 64 + 40, 0x10010, 8, "segments overlap, but only in memory");
    Bytes narrow = ppu; // one segment that would do, in a table whose entries are said to be too short for it
    Put(narrow, 56, 1, 2);
    Put(narrow, 24, 0x10000, 8);
    Put(narrow, 0x100, 0x10008, 4);
    Check(bool(ReadProgram(narrow.data(), narrow.size(), p)), "PPU: one segment is enough");
    broken(narrow, 54, 40, 2, "segment entries of a 32-bit program's size");
    broken(ppu, 24, 0x30000, 8, "start descriptor nowhere");
    broken(ppu, 24, 0x20800, 8, "start descriptor in memory that isn't in the file");
    broken(ppu, 0x180, 0x20008, 4, "start leads to data, not code");
    broken(ppu, 0x180, 0x10009, 4, "start not at a multiple of four");
    broken(spu, 24, 0x82, 4, "SPU start not at a multiple of four");
    broken(spu, 24, 0x88, 4, "SPU start behind the code");
    broken(spu, 52 + 8, 0x3FFFC, 4, "SPU segment past the local store");
    broken(spu, 52 + 20, 0xFFFFFFFF, 4, "SPU segment size that would overflow");

    // cut off anywhere, or with random bytes changed: refused or read, but never read past the end
    // (the sanitizer build of this test is what proves the second half)
    for (const Bytes& whole : { ppu, spu })
        for (size_t n = 0; n < whole.size(); n++) Read(Bytes(whole.begin(), whole.begin() + long(n)));
    Check(Read(Bytes(ppu.begin(), ppu.begin() + 0x184)) == Refusal::Damaged, "cut off inside the last segment");
    std::mt19937 rng(1);
    for (int i = 0; i < 20000; i++)
    {
        Bytes b = i & 1 ? ppu : spu;
        for (int k = 0; k < 3; k++) b[rng() % 0x100 % b.size()] = uint8_t(rng());
        ProgramFile q;
        if (ReadProgram(b.data(), b.size(), q) && q.kind == FileKind::SpuProgram) LoadSpuProgram(b.data(), q, store.data());
        FindSpuPrograms(b.data(), b.size());
    }

    // SPU programs inside another file
    Bytes big(1000, 0x55);
    const Bytes second = MakeSpuFile({ 1, 2, 3 }, 0);
    big.insert(big.end(), spu.begin(), spu.end());
    big.insert(big.end(), 20, 0x7F);
    const size_t second_at = big.size();
    big.insert(big.end(), second.begin(), second.end());
    Bytes lookalike = { 0x7F, 'E', 'L', 'F', 1, 2, 1 };
    lookalike.resize(100);
    big.insert(big.end(), lookalike.begin(), lookalike.end());
    Bytes unfinished = second; // an SPU program whose start address is nowhere
    Put(unfinished, 24, 0x1000, 4);
    big.insert(big.end(), unfinished.begin(), unfinished.end());
    const auto found = FindSpuPrograms(big.data(), big.size());
    Check(found.size() == 2 && found[0].offset == 1000 && found[0].entry == 0x80 && found[0].size == 0x88 && found[1].offset == second_at
              && found[1].size == 0x8C,
          "SPU programs found inside a file, a look-alike passed over");

    // a second part without bytes in the file that names a place far outside
    Bytes odd = MakeSpuFile({ 1, 2 }, 0);
    Put(odd, 44, 2, 2); // (its table entry goes where the padding was)
    const uint32_t far_part[8] = { 1, 0x7FFFFFF0, 0x1000, 0x1000, 0, 16, 6, 16 };
    for (int i = 0; i < 8; i++) Put(odd, 84 + 4 * size_t(i), far_part[i], 4);
    const size_t odd_size = odd.size();
    odd.insert(odd.end(), second.begin(), second.end());
    const auto both = FindSpuPrograms(odd.data(), odd.size());
    Check(both.size() == 2 && both[0].size == odd_size && both[1].offset == odd_size, "SPU programs: a part without bytes doesn't count for the size");
    // the compiler's half-finished files (kind 1) have the same head but are no programs
    Bytes half = second;
    half[17] = 1;
    half.insert(half.end(), second.begin(), second.end());
    const auto whole_ones = FindSpuPrograms(half.data(), half.size());
    Check(whole_ones.size() == 1 && whole_ones[0].offset == second.size(), "SPU programs: a file of another kind isn't one");

    // thousands of headers that all name one long, empty table: it isn't gone through for each of them
    constexpr uint32_t kHeaders = 10000, kParts = 65535;
    Bytes many(size_t(kHeaders) * 52 + size_t(kParts) * 32);
    Bytes head = second;
    head.resize(52);
    Put(head, 44, kParts, 2);
    for (uint32_t i = 0; i < kHeaders; i++)
    {
        Put(head, 28, (kHeaders - i) * 52, 4);
        std::copy(head.begin(), head.end(), many.begin() + long(i) * 52);
    }
    const std::clock_t start = std::clock();
    Check(FindSpuPrograms(many.data(), many.size()).empty(), "no program in thousands of made-up headers");
    Check(std::clock() - start < 4 * CLOCKS_PER_SEC, "thousands of made-up headers take too long"); // (0.01 s; 18 s without the limit)
}
// PARAM.SFO (runtime/ps3/loader/sfo): what we write we read back the same; every cut and every changed byte of
// a good one is either read or refused, never read outside the file (the address checker watches)
void TestSfo()
{
    Sfo s;
    s.SetText("TITLE_ID", "TEST00001", 16);
    s.SetText("TITLE", "A title");
    s.SetNumber("PARENTAL_LEVEL", 5);
    s.SetText("CATEGORY", "DG", 4);
    s.entries.push_back({ "VERSIONX", Sfo::kTextUnended, "ab", 0, 4 });
    std::sort(s.entries.begin(), s.entries.end(), [](const Sfo::Entry& a, const Sfo::Entry& b) { return a.key < b.key; });
    const Bytes good = Sfo_Write(s);
    Sfo back;
    std::string why;
    Check(Sfo_Read(good.data(), good.size(), back, &why), "PARAM.SFO: ours is read back: " + why);
    uint32_t level = 0;
    Check(back.Text("TITLE") == "A title" && back.Text("TITLE_ID") == "TEST00001" && back.Text("CATEGORY") == "DG" && back.Text("VERSIONX") == "ab",
          "PARAM.SFO: texts come back");
    Check(back.Number("PARENTAL_LEVEL", level) && level == 5 && !back.Number("TITLE", level) && back.Text("PARENTAL_LEVEL").empty(), "PARAM.SFO: numbers come back");
    Check(back.entries.size() == 5 && back.entries[0].key == "CATEGORY" && back.Find("TITLE_ID")->room == 16, "PARAM.SFO: order and room kept");
    Check(Sfo_Write(back) == good, "PARAM.SFO: written again byte for byte the same");
    back.SetText("TITLE", "A much longer title than before, longer than its room");
    Sfo again;
    const Bytes longer = Sfo_Write(back);
    Check(Sfo_Read(longer.data(), longer.size(), again) && again.Text("TITLE") == back.Text("TITLE"), "PARAM.SFO: a longer text gets more room");
    // known layout: magic, version 0x101, keys right after 5 entries, values on 4 bytes
    Check(good.size() > 20 && good[1] == 'P' && good[4] == 1 && good[5] == 1 && good[8] == 20 + 5 * 16 && good[12] % 4 == 0, "PARAM.SFO: header");
    for (size_t cut = 0; cut < good.size(); cut++)
    {
        Sfo t;
        const Bytes part(good.begin(), good.begin() + long(cut));
        // the last value's room ends where the file ends: any cut is a damaged file
        Check(!Sfo_Read(part.data(), part.size(), t, &why), "PARAM.SFO: cut at " + std::to_string(cut) + " read");
    }
    std::mt19937 random(7);
    int read = 0, refused = 0;
    for (int n = 0; n < 20000; n++)
    {
        Bytes bad = good;
        for (int k = 0; k < 1 + n % 3; k++) bad[random() % bad.size()] = uint8_t(random());
        Sfo t;
        if (Sfo_Read(bad.data(), bad.size(), t)) read++;
        else refused++;
        for (const Sfo::Entry& e : t.entries) Check(e.text.size() <= e.room && !e.key.empty(), "PARAM.SFO: a value larger than its room");
    }
    Check(read > 1000 && refused > 1000, "PARAM.SFO: both read and refused among damaged ones");
    Sfo t;
    Bytes v = good;
    v[4] = 2;
    Check(!Sfo_Read(v.data(), v.size(), t, &why) && why.find("version") != std::string::npos, "PARAM.SFO: another version");
    v = good;
    v[16] = 0xFF; // 255 entries: their list runs out of the file
    Check(!Sfo_Read(v.data(), v.size(), t), "PARAM.SFO: more entries than the file holds");
    v = good;
    v[20 + 2] = 0x99; // first entry: unknown format
    Check(!Sfo_Read(v.data(), v.size(), t, &why) && why.find("format") != std::string::npos, "PARAM.SFO: unknown format");
    v = good;
    v[20 + 16 + 0] = v[20 + 0]; // second key = first key
    Check(!Sfo_Read(v.data(), v.size(), t), "PARAM.SFO: a key twice");
    v = good;
    v[20 + 4] = 2; // CATEGORY "DG": its length counts only "DG", not the 0 that follows in its room
    Check(!Sfo_Read(v.data(), v.size(), t, &why) && why.find("its 0") != std::string::npos, "PARAM.SFO: a text whose 0 lies after its length");
    // length 0: an entry that isn't used. It reads as an empty text and keeps its room; the rest is as it was
    v = good;
    v[20 + 3 * 16 + 4] = 0; // TITLE_ID
    Check(Sfo_Read(v.data(), v.size(), t, &why) && t.entries.size() == 5 && t.Find("TITLE_ID") && t.Text("TITLE_ID").empty() && t.Find("TITLE_ID")->room == 16 &&
              t.Text("TITLE") == "A title" && t.Text("VERSIONX") == "ab",
          "PARAM.SFO: an unused entry: " + why);
    const Bytes unused = Sfo_Write(t);
    Check(Sfo_Read(unused.data(), unused.size(), again) && again.Find("TITLE_ID") && again.Text("TITLE_ID").empty() && again.Find("TITLE_ID")->room == 16 && again.Text("TITLE") == "A title",
          "PARAM.SFO: an unused entry written and read again");
    v = good;
    v[20 + 1 * 16 + 4] = 0; // PARENTAL_LEVEL: a number always has 4 bytes
    Check(!Sfo_Read(v.data(), v.size(), t, &why) && why.find("4 bytes") != std::string::npos, "PARAM.SFO: a number of length 0");
    // a room given too small is made big enough when written
    Sfo small;
    small.entries.push_back({ "TITLE", Sfo::kText, "abcdefgh", 0, 2 });
    small.entries.push_back({ "Z", Sfo::kTextUnended, "xyz", 0, 1 });
    const Bytes grown = Sfo_Write(small);
    Check(Sfo_Read(grown.data(), grown.size(), t) && t.Text("TITLE") == "abcdefgh" && t.Text("Z") == "xyz" && t.Find("TITLE")->room >= 9,
          "PARAM.SFO: a room too small grows");
    Bytes huge(kSfoMostBytes + 1, 0);
    std::copy(good.begin(), good.end(), huge.begin());
    Check(!Sfo_Read(huge.data(), huge.size(), t), "PARAM.SFO: too big");
}
} // namespace

int TestProgramFiles()
{
    TestFiles();
    TestSfo();
    std::printf("program files: %d checks, %d failed\n", s_checks, s_failures);
    return s_failures;
}
