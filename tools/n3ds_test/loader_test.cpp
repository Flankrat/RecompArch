// SPDX-License-Identifier: GPL-3.0-or-later
// 3DS game files (runtime/n3ds/loader). Every file here is put together by the test itself, from
// made-up names and a program of a few instructions: nothing comes from a game or a console.
#include <algorithm>
#include <cstring>
#include <vector>

#include "n3ds/loader/n3ds_program.h"
#include "n3ds/loader/sha256.h"
#include "n3ds_test.h"

using namespace n3ds;

namespace
{
using Bytes = std::vector<uint8_t>;
class MemorySource final : public ByteSource
{
public:
    explicit MemorySource(Bytes data) : m_data(std::move(data)) {}
    uint64_t Size() const override { return m_data.size(); }
    bool Read(uint64_t offset, void* to, size_t size) override
    {
        if (offset > m_data.size() || size > m_data.size() - offset) return false;
        if (size) std::memcpy(to, m_data.data() + offset, size);
        return true;
    }

private:
    Bytes m_data;
};

void Put16(Bytes& b, size_t at, uint32_t v) { b[at] = (uint8_t)v, b[at + 1] = (uint8_t)(v >> 8); }
void Put32(Bytes& b, size_t at, uint32_t v) { Put16(b, at, v), Put16(b, at + 2, v >> 16); }
void Put64(Bytes& b, size_t at, uint64_t v) { Put32(b, at, (uint32_t)v), Put32(b, at + 4, (uint32_t)(v >> 32)); }
void PutText(Bytes& b, size_t at, const std::string& text) { std::copy(text.begin(), text.end(), b.begin() + (ptrdiff_t)at); }
void PutWide(Bytes& b, size_t at, const std::u16string& text)
{
    for (size_t i = 0; i < text.size(); i++) Put16(b, at + 2 * i, text[i]);
}
void PutBytes(Bytes& b, size_t at, const Bytes& what)
{
    if (b.size() < at + what.size()) b.resize(at + what.size());
    std::copy(what.begin(), what.end(), b.begin() + (ptrdiff_t)at);
}
void PutHash(Bytes& b, size_t at, const uint8_t* data, size_t size)
{
    const Sha256::Digest digest = Sha256::Of(data, size);
    std::copy(digest.begin(), digest.end(), b.begin() + (ptrdiff_t)at);
}
uint32_t Get32(const Bytes& b, size_t at)
{
    return (uint32_t)b[at] | (uint32_t)b[at + 1] << 8 | (uint32_t)b[at + 2] << 16 | (uint32_t)b[at + 3] << 24;
}

// The backwards LZ77 the 3DS uses for code, the simplest way: try every distance
Bytes Compress(const Bytes& in, size_t keep)
{
    Bytes reversed;   // what is written, from the end to the start
    size_t at = in.size();
    while (at > keep)
    {
        const size_t kindsAt = reversed.size();
        reversed.push_back(0);
        for (int i = 0; i < 8 && at > keep; i++)
        {
            size_t best = 0, bestDistance = 0;
            for (size_t distance = 3; distance <= 0xFFF + 3 && at - 1 + distance < in.size() && best < 18; distance++)
            {
                size_t n = 0;
                while (n < 18 && at - n > keep && in[at - 1 - n] == in[at - 1 - n + distance]) n++;
                if (n > best) best = n, bestDistance = distance;
            }
            if (best >= 3)
            {
                const uint32_t pair = (uint32_t)(best - 3) << 12 | (uint32_t)(bestDistance - 3);
                reversed[kindsAt] |= (uint8_t)(0x80 >> i);
                reversed.push_back((uint8_t)(pair >> 8));
                reversed.push_back((uint8_t)pair);
                at -= best;
            }
            else reversed.push_back(in[--at]);
        }
    }
    Bytes out(in.begin(), in.begin() + (ptrdiff_t)keep);
    out.insert(out.end(), reversed.rbegin(), reversed.rend());
    const size_t compressed = reversed.size() + 8;
    out.resize(out.size() + 8);
    Put32(out, out.size() - 8, (uint32_t)compressed | 8u << 24);
    Put32(out, out.size() - 4, (uint32_t)(in.size() - out.size()));
    return out;
}

// A file system with three files, two of them code modules
Bytes MakeRomFs()
{
    Bytes table, data;
    const auto add = [&](const std::u16string& name, const std::string& contents) {
        const size_t at = table.size();
        table.resize(at + 0x20 + ((name.size() * 2 + 3) & ~(size_t)3));
        Put64(table, at + 8, data.size());
        Put64(table, at + 16, contents.size());
        Put32(table, at + 28, (uint32_t)name.size() * 2);
        PutWide(table, at + 0x20, name);
        data.insert(data.end(), contents.begin(), contents.end());
    };
    add(u"level.bin", "just data");
    add(u"menu.CRO", "first module");
    add(u"static.crs", "second");
    Bytes fs(0x28);
    Put32(fs, 0, 0x28);
    Put32(fs, 0x1C, 0x28);
    Put32(fs, 0x20, (uint32_t)table.size());
    Put32(fs, 0x24, (uint32_t)(0x28 + table.size()));
    PutBytes(fs, 0x28, table);
    PutBytes(fs, fs.size(), data);
    return fs;
}

struct MadeUp
{
    bool compressed = false, marked = true, romFs = true;
};
constexpr uint32_t kText = 0x00100000, kReadOnly = 0x00102000, kData = 0x00103000;

Bytes MakeCode()
{
    Bytes code(0x3000 + 0x20);   // text (2 pages), read-only (1 page), data (0x20 bytes)
    for (size_t i = 0; i < code.size(); i++) code[i] = (uint8_t)(i % 23 * (i / 700));
    Put32(code, 0, 0xE3A00001);        // mov r0,#1
    Put32(code, 4, 0xE12FFF1E);        // bx lr
    PutText(code, 0x2000, "read only");
    PutText(code, 0x3000, "data");
    return code;
}
Bytes MakeProgram(const MadeUp& how)
{
    Bytes code = MakeCode();
    if (how.compressed) code = Compress(code, 0x100);
    Bytes icon(0x36C0);
    PutText(icon, 0, "SMDH");
    PutWide(icon, 8, u"\u30C6\u30B9\u30C8");                        // Japanese
    PutWide(icon, 8 + 0x200, u"Caf\u00E9\nTest \U0001F600");        // English
    PutWide(icon, 8 + 0x200 + 0x180, u"RecompArch");

    Bytes exheader(0x800);
    PutText(exheader, 0, "TEST");
    exheader[0x0D] = how.compressed ? 1 : 0;
    const uint32_t layout[3][3] = { { kText, 2, 0x1800 }, { kReadOnly, 1, 0x800 }, { kData, 1, 0x20 } };
    for (int i = 0; i < 3; i++)
        for (int j = 0; j < 3; j++) Put32(exheader, (size_t)(0x10 + 0x10 * i + 4 * j), layout[i][j]);
    Put32(exheader, 0x1C, 0x8000);     // stack
    Put32(exheader, 0x3C, 0x1234);     // zeroed data
    Put64(exheader, 0x1C0, 0x20000);   // save data
    exheader[0x20C] = 3, exheader[0x20D] = 2, exheader[0x20E] = 0x21, exheader[0x20F] = 0x30;
    PutText(exheader, 0x250, "APT:U");
    PutText(exheader, 0x258, "gsp::Gpu");
    Put32(exheader, 0x370, 0xFC00022C);

    Bytes exefs(0x200);
    const auto add = [&](size_t index, const char* name, const Bytes& contents) {
        const size_t at = (exefs.size() + 0x1FF) & ~(size_t)0x1FF;
        PutText(exefs, 0x10 * index, name);
        Put32(exefs, 0x10 * index + 8, (uint32_t)(at - 0x200));
        Put32(exefs, 0x10 * index + 12, (uint32_t)contents.size());
        PutHash(exefs, 0x1E0 - 0x20 * index, contents.data(), contents.size());
        PutBytes(exefs, at, contents);
    };
    add(0, ".code", code);
    add(1, "icon", icon);
    exefs.resize((exefs.size() + 0x1FF) & ~(size_t)0x1FF);

    Bytes romfs(0x1000);
    PutText(romfs, 0, "IVFC");
    PutBytes(romfs, 0x1000, MakeRomFs());
    romfs.resize((romfs.size() + 0x1FF) & ~(size_t)0x1FF);

    Bytes out(0x200);
    PutText(out, 0x100, "NCCH");
    Put16(out, 0x112, 2);
    Put64(out, 0x118, 0x000400000FF3FF00ull);
    PutText(out, 0x150, "CTR-P-TEST");
    PutHash(out, 0x160, exheader.data(), 0x400);
    Put32(out, 0x180, 0x400);
    out[0x188 + 4] = 1;
    out[0x188 + 5] = 3;                                                 // data and program
    out[0x188 + 7] = (uint8_t)((how.marked ? 4 : 0) | (how.romFs ? 0 : 2));
    Put32(out, 0x1A0, 0xA00 / 0x200);
    Put32(out, 0x1A4, (uint32_t)exefs.size() / 0x200);
    Put32(out, 0x1A8, 1);
    PutHash(out, 0x1C0, exefs.data(), 0x200);
    PutBytes(out, 0x200, exheader);
    PutBytes(out, 0xA00, exefs);
    if (how.romFs)
    {
        Put32(out, 0x1B0, (uint32_t)out.size() / 0x200);
        Put32(out, 0x1B4, (uint32_t)romfs.size() / 0x200);
        Put32(out, 0x1B8, 1);
        PutHash(out, 0x1E0, romfs.data(), 0x200);
        PutBytes(out, out.size(), romfs);
    }
    return out;
}
Bytes MakeCard(const Bytes& program)
{
    Bytes out(0x4000);
    PutText(out, 0x100, "NCSD");
    Put32(out, 0x120, 0x4000 / 0x200);
    Put32(out, 0x124, (uint32_t)program.size() / 0x200);
    PutBytes(out, 0x4000, program);
    return out;
}

LoadStatus StatusOf(const Bytes& file, std::string* message = nullptr)
{
    MemorySource source(file);
    Program program;
    const LoadResult result = Load(source, program);
    if (message) *message = result.message;
    return result.status;
}
void MustBe(const Bytes& file, LoadStatus want, const std::string& what)
{
    std::string message;
    N3dsEqual((uint64_t)StatusOf(file, &message), (uint64_t)want, what);
    N3dsCheck(message.empty() == (want == LoadStatus::Ok), what + ": a refused file says why");
}

void CheckGame(const Program& p, const std::string& what)
{
    N3dsEqual(p.titleId, 0x000400000FF3FF00ull, what + " title ID");
    N3dsEqualText(p.productCode, "CTR-P-TEST", what + " product code");
    N3dsEqualText(p.name, "Caf\xC3\xA9 Test \xF0\x9F\x98\x80", what + " English name");
    N3dsEqualText(p.publisher, "RecompArch", what + " publisher");
    N3dsEqual(p.version, 2, what + " version");
    N3dsEqual(p.entry, kText, what + " entry");
    N3dsEqual(p.text.bytes.size(), 0x1800, what + " text size");
    N3dsEqual(Get32(p.text.bytes, 4), 0xE12FFF1E, what + " second instruction");
    N3dsEqual(p.readOnly.address, kReadOnly, what + " read-only address");
    N3dsEqualText(std::string((const char*)p.readOnly.bytes.data(), 9), "read only", what + " read-only contents");
    N3dsEqualText(std::string((const char*)p.data.bytes.data(), 4), "data", what + " data contents");
    N3dsEqual(p.data.memorySize, 0x3000, what + " data with its zeroed part");
    N3dsCheck(p.data.Contains(kData + 0x2FFF) && !p.data.Contains(kData + 0x3000) && !p.data.Contains(kData - 1), what + " Contains");
    N3dsEqual(p.stackSize, 0x8000, what + " stack");
    N3dsEqual(p.saveDataSize, 0x20000, what + " save size");
    N3dsCheck(p.wants804MHz && p.wantsL2Cache && !p.newModelOnly, what + " New 3DS wishes");
    N3dsEqual(p.mainCore, 1, what + " core");
    N3dsEqual(p.memoryMode, 2, what + " memory mode");
    N3dsEqual(p.newModelMemoryMode, 2, what + " New 3DS memory mode");
    N3dsEqual(p.mainPriority, 0x30, what + " priority");
    N3dsCheck(p.services == std::vector<std::string>{ "APT:U", "gsp::Gpu" }, what + " services");
    N3dsEqual(p.kernelCapabilities[0], 0xFC00022C, what + " capabilities");
}

void Games()
{
    const Bytes plain = MakeProgram({});
    for (const bool compressed : { false, true })
        for (const bool card : { false, true })
        {
            const std::string what = std::string(card ? "card image" : "program") + (compressed ? ", compressed code" : "");
            Bytes file = MakeProgram({ .compressed = compressed });
            if (card) file = MakeCard(file);
            MemorySource source(file);
            Program p;
            const LoadResult result = Load(source, p);
            N3dsCheck(result && result.warnings.empty(), what + " loads: " + result.message);
            if (!result) continue;
            N3dsCheck(p.kind == (card ? FileKind::CardImage : FileKind::Program), what + " kind");
            CheckGame(p, what);
            N3dsEqual(p.modules.size(), 2, what + " modules");
            if (p.modules.size() == 2)
            {
                N3dsEqualText(p.modules[0].name, "menu.CRO", what + " first module");
                std::string text(p.modules[0].data.size, 0);
                N3dsCheck(source.Read(p.modules[0].data.offset, text.data(), text.size()), what + " module can be read");
                N3dsEqualText(text, "first module", what + " module contents");
            }
        }
    {
        MemorySource source(MakeProgram({ .romFs = false }));
        Program p;
        N3dsCheck(Load(source, p) && p.romFs.size == 0 && p.modules.empty(), "a program without files");
    }

    // ---- encrypted files ----
    // What one looks like from outside: the mark isn't set and the contents are noise
    N3dsRandom random;
    const auto noise = [&](Bytes& b, size_t from, size_t to) {
        for (size_t i = from; i < to; i++) b[i] ^= (uint8_t)(random.Next() | 1);
    };
    const Bytes unmarked = MakeProgram({ .marked = false });
    Bytes part = unmarked;
    noise(part, 0x200, part.size());
    MustBe(part, LoadStatus::Encrypted, "an encrypted program");
    MustBe(MakeCard(part), LoadStatus::Encrypted, "an encrypted card image");
    std::string message;
    StatusOf(part, &message);
    N3dsCheck(message.find("encrypted") != std::string::npos, "the message says so");
    // only one part encrypted is still encrypted
    const size_t romfsAt = Get32(unmarked, 0x1B0) * (size_t)0x200;
    part = unmarked;
    noise(part, 0xA00 + 0x200, 0xA00 + 0x400);
    MustBe(part, LoadStatus::Encrypted, "only the code encrypted");
    part = unmarked;
    noise(part, romfsAt, part.size());
    MustBe(part, LoadStatus::Encrypted, "only the files encrypted");
    part = unmarked;
    noise(part, 0x200, 0x600);
    MustBe(part, LoadStatus::Encrypted, "only the extended header encrypted");
    // readable contents behind a missing mark: every hash matches
    {
        MemorySource source(unmarked);
        Program p;
        const LoadResult result = Load(source, p);
        N3dsCheck(result && result.warnings.size() == 1, "a readable file without the mark loads, with a warning");
        if (result) CheckGame(p, "without the mark");
    }
    // the mark set, but the contents aren't readable
    part = plain;
    noise(part, 0x200, part.size());
    N3dsCheck(StatusOf(part) != LoadStatus::Ok, "marked as decrypted, but noise");
    part = plain;
    noise(part, romfsAt, part.size());
    MustBe(part, LoadStatus::Damaged, "marked as decrypted, files are noise");

    // ---- other refusals ----
    Bytes modded = plain;
    modded[0xA00 + 0x200 + 0x40] ^= 0xFF;
    {
        MemorySource source(modded);
        Program p;
        const LoadResult result = Load(source, p);
        N3dsCheck(result && result.warnings.size() == 1, "changed code loads, with a warning");
    }
    Bytes longName = plain;   // the first file's name claims to go on past the end of the table
    Put32(longName, romfsAt + 0x1000 + 0x28 + 28, 0xFFFFFFF0);
    {
        MemorySource source(longName);
        Program p;
        const LoadResult result = Load(source, p);
        N3dsCheck(result && result.warnings.size() == 1 && p.modules.empty(), "a broken file table: loads, with a warning");
    }
    // a file that stops too early, wherever it does
    const Bytes card = MakeCard(plain);
    for (const size_t missing : { 1u, 16u, 200u, 300u, 0x200u, 0x300u })
    {
        MustBe(Bytes(plain.begin(), plain.end() - (ptrdiff_t)missing), LoadStatus::Damaged, "a program without its last " + Hex(missing) + " bytes");
        MustBe(Bytes(card.begin(), card.end() - (ptrdiff_t)missing), LoadStatus::Damaged, "a card image without its last " + Hex(missing) + " bytes");
    }
    MustBe(Bytes(plain.begin(), plain.begin() + (ptrdiff_t)romfsAt), LoadStatus::Damaged, "a program without any of its files");
    {
        const Bytes none = MakeProgram({ .romFs = false });
        MustBe(Bytes(none.begin(), none.end() - 1), LoadStatus::Damaged, "a program without files that stops too early");
    }
    Bytes outside = plain;    // the second file (a code module) lies behind the end of the file system
    const size_t secondFile = romfsAt + 0x1000 + 0x28 + 0x20 + 20;
    Put32(outside, secondFile + 8, 0x10000);
    MustBe(outside, LoadStatus::Damaged, "a module outside the file system");
    outside = plain;
    Put32(outside, secondFile + 16, 0x10000);
    MustBe(outside, LoadStatus::Damaged, "a module that goes on past the end of the file system");

    Bytes units = card;       // sizes counted in units of 0x400 bytes
    units[0x18E] = 1;
    Put32(units, 0x120, 0x4000 / 0x400);
    MustBe(units, LoadStatus::Ok, "a card image with larger units");
    Bytes reaching = plain;   // the code would go on into the game's files
    Put32(reaching, 0xA00 + 12, (uint32_t)(romfsAt - 0xA00));
    MustBe(reaching, LoadStatus::Damaged, "code that ends outside its container");
    const struct { size_t at; uint32_t address; const char* what; } places[] = {
        { 0x20, kText + 0x1000, "read-only data on top of the code" }, { 0x30, kReadOnly, "data on top of the read-only data" },
        { 0x30, kText - 0x1000, "data that reaches into the code" },    { 0x30, 0x3FFFF000, "data past a program's own memory" },
        { 0x20, 0x50000000, "read-only data past a program's own memory" },
    };
    for (const auto& place : places)
    {
        Bytes bad = plain;
        Put32(bad, 0x200 + place.at, place.address);
        MustBe(bad, LoadStatus::Damaged, place.what);
    }

    Bytes package(0x4000);
    Put32(package, 0, 0x2020), Put32(package, 8, 0xA00);
    MustBe(package, LoadStatus::Package, "an installable package");
    Bytes manual = plain;
    manual[0x188 + 5] = 1;
    MustBe(manual, LoadStatus::NoProgram, "data only");
    MustBe(Bytes(0x1000), LoadStatus::NotA3dsFile, "zeros");
    MustBe(Bytes(), LoadStatus::NotA3dsFile, "an empty file");
    for (const uint32_t at : { 0x10u, 0x14u, 0x18u, 0x20u, 0x3Cu })   // impossible layouts
    {
        Bytes bad = plain;
        Put32(bad, 0x200 + at, 0xFFFFFF01);
        MustBe(bad, LoadStatus::Damaged, "a layout with a wrong number at " + Hex(at));
    }
}

// Files cut short, and thousands with a few wrong bytes: any answer is fine, a crash or a read
// outside the file isn't
void Broken()
{
    const Bytes files[] = { MakeProgram({}), MakeProgram({ .compressed = true }), MakeCard(MakeProgram({})) };
    N3dsRandom random;
    int loaded = 0;
    for (const Bytes& file : files)
    {
        for (size_t size = 0; size < file.size(); size += 509) StatusOf(Bytes(file.begin(), file.begin() + (ptrdiff_t)size));
        for (int i = 0; i < 1000; i++)
        {
            Bytes bad = file;
            for (int n = 0; n < 4; n++)
            {
                const size_t at = random.Next() % (n < 2 ? 0x1000 : bad.size());
                bad[at] = (uint8_t)random.Next();
            }
            loaded += StatusOf(bad) == LoadStatus::Ok;
        }
    }
    N3dsCheck(loaded > 0, "some broken files are only changed ones");
}

void Compression()
{
    N3dsRandom random;
    for (int i = 0; i < 40; i++)
    {
        Bytes in(1 + random.Next() % 6000);
        const uint32_t variety = 1 + random.Next() % 200;
        for (size_t k = 0; k < in.size(); k++)
            in[k] = k > 40 && random.Next() % 4 ? in[k - 1 - random.Next() % 30] : (uint8_t)(random.Next() % variety);
        const Bytes packed = Compress(in, random.Next() % in.size());
        if (packed.size() > in.size()) continue;   // (the format can't say "this got smaller")
        Bytes out;
        N3dsCheck(DecompressCode(packed, out) && out == in, "unpacking gives back the code, case " + std::to_string(i));
    }
    Bytes out;
    N3dsCheck(!DecompressCode(Bytes(7), out) && !DecompressCode(Bytes(64), out), "no footer, no unpacking");

    // By hand, read from the end: a byte of kinds (three bytes, a repetition of 18, four bytes) = 25 bytes
    const Bytes body = { 'g', 'f', 'e', 'd', 0x00, 0xF0, 'c', 'b', 'a', 0x10 };
    const auto pack = [](Bytes bytes, uint32_t compressed, uint32_t footer, uint32_t grows) {
        bytes.resize(bytes.size() + 8);
        Put32(bytes, bytes.size() - 8, compressed | footer << 24);
        Put32(bytes, bytes.size() - 4, grows);
        return bytes;
    };
    N3dsCheck(DecompressCode(pack(body, 18, 8, 7), out), "a block packed by hand");
    N3dsEqualText(std::string(out.begin(), out.end()), "gfedcbacbacbacbacbacbacba", "and what is in it");
    Bytes tooFar = body, cutOff = { 'x', 0x80 };
    tooFar[4] = 1;
    const struct { Bytes bytes; const char* what; } wrong[] = {
        { pack(body, 18, 8, 6), "a byte too many" },          { pack(body, 18, 8, 0), "a repetition too long for the room left" },
        { pack(body, 18, 8, 8), "a byte too few" },           { pack(tooFar, 18, 8, 7), "a repetition of something not there yet" },
        { pack(cutOff, 10, 8, 1), "half a repetition" },      { pack(body, 18, 7, 7), "a footer that is too short" },
        { pack(body, 18, 19, 7), "a footer longer than all of it" }, { pack(body, 19, 8, 7), "more than there is" },
    };
    for (const auto& w : wrong) N3dsCheck(!DecompressCode(w.bytes, out), std::string("refused: ") + w.what);
    out.clear();
    N3dsCheck(!DecompressCode(pack(body, 18, 8, 100u << 20), out) && out.empty(), "an impossible size is refused before memory is taken");
}

// Homebrew: three parts, each with a pointer to another
void Homebrew()
{
    Bytes text(0x10), readOnly(8), data(8);
    Put32(text, 0, 0xE12FFF1E);
    Put32(text, 8, 0x1000);         // absolute: the read-only part's start
    Put32(text, 12, 0x2004);        // relative: 4 bytes into data
    Put32(readOnly, 4, 0x0008);     // absolute: into text
    Put32(data, 0, 0x10001000);     // relative, 31 bits: read-only
    Bytes file(0x2C);
    PutText(file, 0, "3DSX");
    Put16(file, 4, 0x2C), Put16(file, 6, 8);
    Put32(file, 0x10, 0x10), Put32(file, 0x14, 8), Put32(file, 0x18, 8 + 0x20), Put32(file, 0x1C, 0x20);
    const auto append = [&](uint32_t v) {
        file.resize(file.size() + 4);
        Put32(file, file.size() - 4, v);
    };
    for (const uint32_t entries : { 1u, 1u, 1u, 0u, 0u, 1u }) append(entries);   // absolute, relative of each part
    for (const Bytes* part : { &text, &readOnly, &data }) PutBytes(file, file.size(), *part);
    const size_t listsAt = file.size();
    for (const uint32_t skip : { 2u, 3u, 1u, 0u }) append(skip | 1u << 16);      // skip words, patch one
    Bytes icon(0x36C0);
    PutText(icon, 0, "SMDH");
    PutWide(icon, 8 + 0x200, u"Homebrew");
    Put32(file, 0x20, (uint32_t)file.size()), Put32(file, 0x24, (uint32_t)icon.size());
    PutBytes(file, file.size(), icon);
    Put32(file, 0x28, (uint32_t)file.size());
    PutBytes(file, file.size(), MakeRomFs());

    MemorySource source(file);
    Program p;
    const LoadResult result = Load(source, p);
    N3dsCheck(bool(result), "homebrew loads: " + result.message);
    if (!result) return;
    N3dsCheck(p.kind == FileKind::Homebrew, "homebrew kind");
    N3dsEqualText(p.name, "Homebrew", "homebrew name");
    N3dsEqual(p.readOnly.address, 0x00101000, "homebrew read-only address");
    N3dsEqual(p.data.address, 0x00102000, "homebrew data address");
    N3dsEqual(p.data.memorySize, 0x1000, "homebrew data size");
    N3dsEqual(p.data.bytes.size(), 8, "homebrew stored data");
    N3dsEqual(Get32(p.text.bytes, 0), 0xE12FFF1E, "homebrew code isn't touched");
    N3dsEqual(Get32(p.text.bytes, 8), 0x00101000, "homebrew absolute relocation");
    N3dsEqual(Get32(p.text.bytes, 12), 0x00102004 - 0x0010000C, "homebrew relative relocation");
    N3dsEqual(Get32(p.readOnly.bytes, 4), 0x00100008, "homebrew read-only relocation");
    N3dsEqual(Get32(p.data.bytes, 0), (0x00101000u - 0x00102000u) & 0x7FFFFFFF, "homebrew 31-bit relocation");
    N3dsEqual(p.modules.size(), 2, "homebrew files");

    Bytes bad = file;
    Put16(bad, listsAt, 200);
    MustBe(bad, LoadStatus::Damaged, "homebrew with a relocation outside the program");
    bad = file;
    Put32(bad, 0x1C, 0x1000);
    MustBe(bad, LoadStatus::Damaged, "homebrew with more zeroed data than data");
    bad = file;
    Put16(bad, listsAt, 4);
    MustBe(bad, LoadStatus::Damaged, "homebrew with a relocation right behind the code");
    const size_t textAt = listsAt - 0x20;
    bad = file;
    Put32(bad, textAt + 8, 0x3000);
    MustBe(bad, LoadStatus::Ok, "homebrew that points to the program's end");
    Put32(bad, textAt + 8, 0x3001);
    MustBe(bad, LoadStatus::Damaged, "homebrew that points past the program's end");
    const size_t filesAt = Get32(file, 0x28);
    for (size_t size = filesAt + 1; size < file.size(); size++)
        MustBe(Bytes(file.begin(), file.begin() + (ptrdiff_t)size), LoadStatus::Damaged, "homebrew cut off in its files at " + Hex(size));
    for (size_t size = 0; size < listsAt + 16; size++) StatusOf(Bytes(file.begin(), file.begin() + (ptrdiff_t)size));
    N3dsRandom random;
    for (int i = 0; i < 4000; i++)
    {
        bad = file;
        for (int n = 0; n < 3; n++) bad[random.Next() % (listsAt + 16)] = (uint8_t)random.Next();
        StatusOf(bad);
    }
}
}   // namespace

void LoaderSuite()
{
    // The standard's own examples (FIPS 180-4), and every length up to two blocks and a bit: the
    // digests of those, hashed together, as Python's hashlib has it
    const auto hex = [](const Sha256::Digest& d) {
        std::string text;
        for (const uint8_t b : d) text += "0123456789abcdef"[b >> 4], text += "0123456789abcdef"[b & 15];
        return text;
    };
    const std::string two = "abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq", million(1000000, 'a');
    N3dsEqualText(hex(Sha256::Of("", 0)), "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855", "SHA-256 of nothing");
    N3dsEqualText(hex(Sha256::Of("abc", 3)), "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad", "SHA-256 of abc");
    N3dsEqualText(hex(Sha256::Of(two.data(), two.size())), "248d6a61d20638b8e5c026930c3e6039a33ce45964ff2167f6ecedd419db06c1", "SHA-256 of two blocks");
    N3dsEqualText(hex(Sha256::Of(million.data(), million.size())), "cdc76e5c9914fb9281a1c7e284d73e67f1809a48a497200e046d39ccc7112cd0", "SHA-256 of a million");
    Sha256 all;
    for (size_t n = 0; n < 130; n++)
    {
        Bytes bytes(n);
        for (size_t i = 0; i < n; i++) bytes[i] = (uint8_t)(i * 7 + n);
        Sha256 pieces;        // (fed in two pieces, so that both ways into a block are used)
        pieces.Add(bytes.data(), n / 3);
        pieces.Add(bytes.data() + n / 3, n - n / 3);
        const Sha256::Digest digest = pieces.Finish();
        all.Add(digest.data(), digest.size());
    }
    N3dsEqualText(hex(all.Finish()), "f0a356ea9e6f1782f5f990ba58676d20f035df61db3b6545e977112d486331c9", "SHA-256 of every length");
    Compression();
    Games();
    Broken();
    Homebrew();
}
