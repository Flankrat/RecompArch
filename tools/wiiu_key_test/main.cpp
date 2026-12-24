// SPDX-License-Identifier: GPL-3.0-or-later
// recomparch_wiiu_key_test: the Wii U's install step (runtime/install/wiiu_plain.h) on made-up titles only. Every key,
// title and disc image here is made up at run time (MadeUp: FNV-1a of a name); nothing comes from a console or a game.
// It builds NUS titles (one plain content, one hashed content with its H3 list) and disc images (.wud, split .wud,
// .wux) with the test's own encrypter, installs them, and checks the files byte for byte, then every refusal: wrong
// values, missing values, missing or wrong disc keys, damaged contents, hash trees and tables, unsafe names, limits,
// a foreign "<out>.part". Built with RECOMP_PLAYER_KEYS=0 it is the _off twin: only what works without keys.
//   recomparch_wiiu_key_test [scratch folder]   (default: a folder in the system's temp folder, removed at the end)
#include "wiiu_plain.h"
#include "player_key.h"

#include <array>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <functional>
#include <map>
#include <random>
#include <string>
#include <vector>

namespace fs = std::filesystem;
using Bytes = std::vector<uint8_t>;

static int g_failed = 0, g_checks = 0;
#define CHECK(x)                                                                         \
    do                                                                                   \
    {                                                                                    \
        g_checks++;                                                                      \
        if (!(x)) { g_failed++; std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #x); } \
    } while (0)

static fs::path g_root;

// Made-up bytes: FNV-1a of the name, then xorshift (no real value can come out of this except by chance)
static Bytes MadeUp(const std::string& name, size_t n)
{
    uint64_t h = 1469598103934665603ull;
    for (char c : name) h = (h ^ (uint8_t)c) * 1099511628211ull;
    Bytes b(n);
    for (size_t i = 0; i < n; i++)
    {
        h ^= h << 13; h ^= h >> 7; h ^= h << 17;
        b[i] = (uint8_t)(h >> 24);
    }
    return b;
}

static void Put32(Bytes& b, size_t at, uint32_t v) { for (int i = 0; i < 4; i++) b[at + i] = (uint8_t)(v >> (24 - 8 * i)); }
[[maybe_unused]] static void Put16(Bytes& b, size_t at, uint16_t v) { b[at] = (uint8_t)(v >> 8); b[at + 1] = (uint8_t)v; }
[[maybe_unused]] static void Put64(Bytes& b, size_t at, uint64_t v) { Put32(b, at, (uint32_t)(v >> 32)); Put32(b, at + 4, (uint32_t)v); }
static void PutLe32(Bytes& b, size_t at, uint32_t v) { for (int i = 0; i < 4; i++) b[at + i] = (uint8_t)(v >> (8 * i)); }

static void WriteFile(const fs::path& p, const Bytes& b)
{
    fs::create_directories(p.parent_path());
    std::ofstream(p, std::ios::binary).write((const char*)b.data(), (std::streamsize)b.size());
}
[[maybe_unused]] static Bytes ReadFile(const fs::path& p)
{
    std::ifstream in(p, std::ios::binary);
    return Bytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
}
static NamedKeys Keys(const Bytes& common) { return { { "wiiu_common", common } }; }

// A plain folder (as a decrypted dump has it): Plain without any key, in both builds
static void TestPlainAndDetect()
{
    const fs::path game = g_root / "plain";
    WriteFile(game / "code" / "made_up.rpx", MadeUp("rpx", 100));
    WriteFile(game / "meta" / "meta.xml", MadeUp("meta", 10));
    CHECK(WiiuPlain_Detect(game) == WiiuSource::Plain);
    WiiuOpenResult r = WiiuPlain_Install(game, g_root / "plain-out", nullptr);
    CHECK(r.what == WiiuOpen::Plain && r.folder == game && !fs::exists(g_root / "plain-out"));
    // detection from names and open headers only
    Bytes wux(64, 0);
    std::memcpy(wux.data(), "WUX0", 4);
    PutLe32(wux, 4, 0x1099D02E);
    WriteFile(g_root / "detect" / "a.wux", wux);
    CHECK(WiiuPlain_Detect(g_root / "detect" / "a.wux") == WiiuSource::Wux);
    Bytes wud(0x10010, 0);
    Put32(wud, 0x10000, 0xCC549EB9);
    WriteFile(g_root / "detect" / "a.wud", wud);
    CHECK(WiiuPlain_Detect(g_root / "detect" / "a.wud") == WiiuSource::Wud);
    WriteFile(g_root / "detect" / "nus" / "TITLE.TMD", MadeUp("tmd", 0xB04));
    CHECK(WiiuPlain_Detect(g_root / "detect" / "nus") == WiiuSource::Nus);
    WriteFile(g_root / "detect" / "x.bin", MadeUp("x", 0x10010));
    CHECK(WiiuPlain_Detect(g_root / "detect" / "x.bin") == WiiuSource::Unknown);
    r = WiiuPlain_Install(g_root / "detect" / "x.bin", g_root / "x-out", nullptr);
    CHECK(r.what == WiiuOpen::Refused && !r.message.empty());
    // an encrypted title: asked for (or, without player keys, refused politely)
    r = WiiuPlain_Install(g_root / "detect" / "nus", g_root / "nus-out", nullptr);
#if RECOMP_PLAYER_KEYS
    CHECK(r.what == WiiuOpen::AskKeyFile && r.message == "This Wii U game is encrypted: the Wii U key file is needed.");
    CHECK(WiiuPlain_KeyNames().size() == 1 && WiiuPlain_KeyNames()[0].first == "wiiu_common" && WiiuPlain_KeyNames()[0].second == 16);
#else
    CHECK(r.what == WiiuOpen::NotSupported && r.message == "This Wii U game is encrypted, which this version of the program doesn't read.");
    CHECK(WiiuPlain_KeyNames().empty());
    const Bytes any = MadeUp("common", 16);
    const NamedKeys k = Keys(any);
    r = WiiuPlain_Install(g_root / "detect" / "a.wud", g_root / "wud-out", &k);
    CHECK(r.what == WiiuOpen::NotSupported && !fs::exists(g_root / "wud-out") && !fs::exists(g_root / "wud-out.part"));
#endif
    CHECK(!fs::exists(g_root / "nus-out") && !fs::exists(g_root / "nus-out.part"));
}

// Disc key files: 16 bytes, or lines of 32 hex digits (comments and other lines ignored)
static void TestDiscKeyFiles()
{
    std::vector<std::array<uint8_t, 16>> keys;
    const Bytes raw = MadeUp("disc key file", 16);
    WriteFile(g_root / "dk" / "raw.key", raw);
    CHECK(WiiuPlain_ReadDiscKeys(g_root / "dk" / "raw.key", keys) && keys.size() == 1 && std::memcmp(keys[0].data(), raw.data(), 16) == 0);
    const std::string text = "# made up\n00112233445566778899aabbccddeeff # one\n  0f0e0d0c 0b0a0908 07060504 03020100\nnot a key\n"
                             "0011223344556677889900112233445566\n";
    WriteFile(g_root / "dk" / "keys.txt", Bytes(text.begin(), text.end()));
    CHECK(WiiuPlain_ReadDiscKeys(g_root / "dk" / "keys.txt", keys) && keys.size() == 2 && keys[0][0] == 0x00 && keys[0][15] == 0xFF &&
          keys[1][0] == 0x0F && keys[1][15] == 0x00);
    WriteFile(g_root / "dk" / "none.txt", Bytes(1000, 'x'));
    CHECK(!WiiuPlain_ReadDiscKeys(g_root / "dk" / "none.txt", keys) && keys.empty());
    WriteFile(g_root / "dk" / "big.txt", Bytes(70000, '0'));
    CHECK(!WiiuPlain_ReadDiscKeys(g_root / "dk" / "big.txt", keys));
    CHECK(!WiiuPlain_ReadDiscKeys(g_root / "dk" / "missing.key", keys));
    // a list that was in use is emptied first; a long list keeps to its limit
    std::string many;
    for (int i = 0; i < 1900; i++) many += "00112233445566778899aabbccddeeff\n";
    WriteFile(g_root / "dk" / "many.txt", Bytes(many.begin(), many.end()));
    CHECK(WiiuPlain_ReadDiscKeys(g_root / "dk" / "many.txt", keys) && keys.size() == 1900 && keys[1899][15] == 0xFF);
    // the key file as recomparch_wiiu_install reads it: the form and the words of the program's key files
    auto keyFile = [](const std::string& lines, NamedKeys& values, std::string& why) {
        const fs::path f = g_root / "dk" / "named.key";
        WriteFile(f, Bytes(lines.begin(), lines.end()));
        why.clear();
        const bool ok = WiiuPlain_ReadKeyFile(f, values, why);
        NamedKeys other;   // PlayerKey_ParseNamed must judge every one of these the same way
        std::string otherError;
        const bool otherOk = PlayerKey_ParseNamed(lines, other, otherError) && WiiuPlain_CheckValues(other, otherError);
        CHECK(ok == otherOk && why == otherError && (!ok || values == other));
        return ok;
    };
    NamedKeys v;
    std::string error;
    CHECK(keyFile("\xEF\xBB\xBF; made up\r\n wiiu_common = 00 11-22:33 44556677 8899aabb CCDDEEFF \r\n# ab = cd\n\nwiiu_ab=0f0e", v, error));
    CHECK(v.size() == 2 && v["wiiu_common"].size() == 16 && v["wiiu_common"][1] == 0x11 && v["wiiu_common"][15] == 0xFF &&
          v["wiiu_ab"] == (Bytes{ 0x0F, 0x0E }));
    CHECK(keyFile("wiiu_a = 0102\nwiiu_a = 01 02\n", v, error));
    for (const char* bad : { "wiiu_a = 0102\nwiiu_a = 0103\n", "wiiu_a = 0102\nwiiu_a = 010203\n", "abcdef\n", "wiiu_a = 012\n", "wiiu_a = 01xx\n",
                             "wiiu_a =\n", " = 01\n", "# only a comment\n", "", "wiiu_a = 01 # 02\n" })
    {
        CHECK(!keyFile(bad, v, error) && v.empty() && !error.empty());
        for (const char* digits : { "0102", "0103", "abcdef", "012" }) CHECK(error.find(digits) == std::string::npos);
    }
    CHECK(!WiiuPlain_ReadKeyFile(g_root / "dk" / "missing.key", v, error) && !error.empty());
    v.clear();
#if RECOMP_PLAYER_KEYS
    CHECK(!keyFile("wiiu_common = 0011\n", v, error) && error.find("needs 32") != std::string::npos);
    v = { { "wiiu_common", Bytes(15) } };
    CHECK(!WiiuPlain_CheckValues(v, error) && error.find("wiiu_common") != std::string::npos);
    v = { { "wiiu_common", Bytes(16) }, { "wiiu_later", Bytes(3) } };
    CHECK(WiiuPlain_CheckValues(v, error));
#endif
}

#if RECOMP_PLAYER_KEYS
// ---- the test's own made-up titles ----
struct FstEntry
{
    std::string path;   // "code/a.rpx"; folders are made from the paths
    uint16_t section;
    uint64_t offset;    // bytes, a multiple of 0x20
    uint32_t size;
};
// A file table as wiiu_plain.cpp reads it: header, sections (address in volume blocks), entries in folder order, names
static Bytes BuildFst(const std::vector<FstEntry>& files, const std::vector<uint32_t>& sections, uint8_t extraType = 0)
{
    // the tree: each folder's children, folders first by name, then files
    struct Node
    {
        std::map<std::string, Node> dirs;
        std::vector<const FstEntry*> files;
        std::vector<std::string> fileNames;
    };
    Node root;
    for (const FstEntry& f : files)
    {
        Node* n = &root;
        size_t at = 0;
        for (size_t slash; (slash = f.path.find('/', at)) != std::string::npos; at = slash + 1) n = &n->dirs[f.path.substr(at, slash - at)];
        n->files.push_back(&f);
        n->fileNames.push_back(f.path.substr(at));
    }
    Bytes names(1, 0), entries;
    auto entry = [&](uint8_t type, const std::string& name, uint32_t a, uint32_t b, uint16_t section) {
        const size_t e = entries.size();
        entries.resize(e + 16);
        uint32_t nameAt = 0;
        if (!name.empty())
        {
            nameAt = (uint32_t)names.size();
            names.insert(names.end(), name.begin(), name.end());
            names.push_back(0);
        }
        Put32(entries, e, (uint32_t)type << 24 | nameAt);
        Put32(entries, e + 4, a);
        Put32(entries, e + 8, b);
        Put16(entries, e + 14, section);
        return e;
    };
    struct Walk
    {
        static void Go(const Node& n, uint32_t parent, decltype(entry)& add, Bytes& entries, uint8_t extraType)
        {
            for (auto& [name, child] : n.dirs)
            {
                const size_t e = add(1, name, parent, 0, 0);
                const uint32_t me = (uint32_t)(e / 16);
                Go(child, me, add, entries, extraType);
                Put32(entries, e + 8, (uint32_t)(entries.size() / 16));   // the first entry after this folder
            }
            for (size_t i = 0; i < n.files.size(); i++)
                add(extraType, n.fileNames[i], (uint32_t)(n.files[i]->offset / 0x20), n.files[i]->size, n.files[i]->section);
        }
    };
    const size_t r = entry(1, "", 0, 0, 0);
    Walk::Go(root, 0, entry, entries, extraType);
    Put32(entries, r + 8, (uint32_t)(entries.size() / 16));
    Bytes fst(0x20 + sections.size() * 0x20, 0);
    std::memcpy(fst.data(), "FST", 3);
    Put32(fst, 4, 0x20);
    Put32(fst, 8, (uint32_t)sections.size());
    for (size_t i = 0; i < sections.size(); i++) Put32(fst, 0x20 + i * 0x20, sections[i]);
    fst.insert(fst.end(), entries.begin(), entries.end());
    fst.insert(fst.end(), names.begin(), names.end());
    return fst;
}

struct TitleFile
{
    std::string path;
    uint16_t content;   // 1, 2, ...
    Bytes data;
};
struct Title
{
    uint64_t titleId = 0x0005000010ABCDEFull;   // (a made-up game's ID)
    Bytes common, titleKey;
    std::vector<TitleFile> files;
    std::vector<bool> hashed;   // per content index; 0 (the file table) is never hashed here
    uint8_t fileType = 0;       // the entries' type byte (0x80: listed without data)
    std::function<void(Bytes&)> h3Hook;    // changes a hashed content's H3 list; the TMD gets the hash of what it leaves
    std::function<void(Bytes&)> fstHook;   // changes the file table before it is encrypted (damaged-table cases)
    // made by Build:
    Bytes fst, tmd, tik;
    std::vector<Bytes> raw, h3;
    std::vector<uint32_t> section;   // where each content lies in a game partition, in 0x8000-byte blocks
    uint64_t gmBlocks = 0;           // the game partition's size in blocks
};

static uint32_t ContentId(size_t c) { return 0x00000010 + (uint32_t)c; }

// Encrypts one content: plain = one CBC stream (IV = index); hashed = blocks with the H0-H3 tree
static void EncryptContent(const Bytes& key, uint16_t index, bool hashed, const Bytes& data, Bytes& raw, Bytes& h3, uint8_t hash[20])
{
    if (!hashed)
    {
        raw = data;
        raw.resize((data.size() + 15) / 16 * 16, 0);
        uint8_t iv[16] = { (uint8_t)(index >> 8), (uint8_t)index };
        wiiu_test::CbcEncrypt(key.data(), iv, raw.data(), raw.size());
        wiiu_test::Sha1(data.data(), data.size(), hash);
        h3.clear();
        return;
    }
    const size_t blocks = std::max<size_t>(1, (data.size() + 0xFBFF) / 0xFC00);
    Bytes plain = data;
    plain.resize(blocks * 0xFC00, 0);
    auto level = [](const Bytes& below, size_t count) {   // SHA-1 of each group of 16 entries (20 bytes each)
        Bytes out(((count + 15) / 16) * 20);
        for (size_t g = 0; g * 16 < count; g++)
        {
            uint8_t group[0x140] = {};
            std::memcpy(group, below.data() + g * 0x140, std::min<size_t>(0x140, below.size() - g * 0x140));
            wiiu_test::Sha1(group, 0x140, out.data() + g * 20);
        }
        return out;
    };
    Bytes h0(blocks * 20);
    for (size_t b = 0; b < blocks; b++) wiiu_test::Sha1(plain.data() + b * 0xFC00, 0xFC00, h0.data() + b * 20);
    const Bytes h1 = level(h0, blocks), h2 = level(h1, (blocks + 15) / 16);
    h3 = level(h2, (blocks + 255) / 256);
    raw.assign(blocks * 0x10000, 0);
    for (size_t b = 0; b < blocks; b++)
    {
        uint8_t* blk = raw.data() + b * 0x10000;
        auto copy = [](uint8_t* to, const Bytes& from, size_t group) {
            std::memcpy(to, from.data() + group * 0x140, std::min<size_t>(0x140, from.size() - group * 0x140));
        };
        copy(blk, h0, b / 16);
        copy(blk + 0x140, h1, b / 256);
        copy(blk + 0x280, h2, b / 4096);
        std::memcpy(blk + 0x400, plain.data() + b * 0xFC00, 0xFC00);
        uint8_t iv[16] = {};
        std::memcpy(iv, blk + (b % 16) * 20, 16);   // (before the hashes are encrypted)
        wiiu_test::CbcEncrypt(key.data(), iv, blk + 0x400, 0xFC00);
        uint8_t zero[16] = {};
        wiiu_test::CbcEncrypt(key.data(), zero, blk, 0x400);
    }
    wiiu_test::Sha1(h3.data(), h3.size(), hash);
}

static void Build(Title& t)
{
    size_t contents = 1;
    for (const TitleFile& f : t.files) contents = std::max<size_t>(contents, f.content + 1);
    t.hashed.resize(contents, false);
    // each content's data: its files one after another, every one at a multiple of 0x20
    std::vector<Bytes> data(contents);
    std::vector<FstEntry> entries;
    for (const TitleFile& f : t.files)
    {
        Bytes& d = data[f.content];
        d.resize((d.size() + 0x1F) / 0x20 * 0x20, 0);
        entries.push_back({ f.path, f.content, d.size(), (uint32_t)f.data.size() });
        d.insert(d.end(), f.data.begin(), f.data.end());
    }
    for (size_t c = 1; c < contents; c++)
        if (data[c].empty()) data[c].resize(16, 0);
    // where the contents lie in a game partition: the file table at block 1, then each content in turn
    auto rawSize = [&](size_t c, size_t plain) { return t.hashed[c] ? std::max<size_t>(1, (plain + 0xFBFF) / 0xFC00) * 0x10000 : (plain + 15) / 16 * 16; };
    t.section.assign(contents, 0);
    Bytes fst = BuildFst(entries, t.section, t.fileType);
    uint64_t block = 1 + (rawSize(0, fst.size()) + 0x7FFF) / 0x8000;
    for (size_t c = 1; c < contents; c++)
    {
        t.section[c] = (uint32_t)block;
        block += (rawSize(c, data[c].size()) + 0x7FFF) / 0x8000;
    }
    t.gmBlocks = block;
    t.fst = BuildFst(entries, t.section, t.fileType);
    if (t.fstHook) t.fstHook(t.fst);
    data[0] = t.fst;
    // TMD, contents, ticket
    t.tmd.assign(0xB04 + contents * 0x30, 0);
    Put64(t.tmd, 0x18C, t.titleId);
    Put16(t.tmd, 0x1DE, (uint16_t)contents);
    t.raw.resize(contents);
    t.h3.resize(contents);
    for (size_t c = 0; c < contents; c++)
    {
        uint8_t hash[20];
        EncryptContent(t.titleKey, (uint16_t)c, t.hashed[c], data[c], t.raw[c], t.h3[c], hash);
        if (t.h3Hook && t.hashed[c])
        {
            t.h3Hook(t.h3[c]);
            wiiu_test::Sha1(t.h3[c].data(), t.h3[c].size(), hash);
        }
        const size_t e = 0xB04 + c * 0x30;
        Put32(t.tmd, e, ContentId(c));
        Put16(t.tmd, e + 4, (uint16_t)c);
        Put16(t.tmd, e + 6, t.hashed[c] ? 0x2003 : 0x2001);
        Put64(t.tmd, e + 8, t.hashed[c] ? t.raw[c].size() : data[c].size());
        std::memcpy(t.tmd.data() + e + 0x10, hash, 20);
    }
    t.tik = MadeUp("ticket filler", 0x350);
    Put64(t.tik, 0x1DC, t.titleId);
    std::memcpy(t.tik.data() + 0x1BF, t.titleKey.data(), 16);
    uint8_t iv[16] = {};
    for (int i = 0; i < 8; i++) iv[i] = (uint8_t)(t.titleId >> (56 - 8 * i));
    wiiu_test::CbcEncrypt(t.common.data(), iv, t.tik.data() + 0x1BF, 16);
}

static char HexDigit(int v) { return "0123456789ABCDEF"[v & 15]; }
static std::string Id8(uint32_t v)
{
    std::string s;
    for (int i = 7; i >= 0; i--) s += HexDigit((int)(v >> (4 * i)));
    return s;
}

static void WriteNus(const Title& t, const fs::path& folder)
{
    WriteFile(folder / "title.tmd", t.tmd);
    WriteFile(folder / "title.tik", t.tik);
    for (size_t c = 0; c < t.raw.size(); c++)
    {
        WriteFile(folder / (Id8(ContentId(c)) + ".app"), t.raw[c]);
        if (t.hashed[c]) WriteFile(folder / (Id8(ContentId(c)) + ".h3"), t.h3[c]);
    }
}

// A made-up disc image as wiiu_plain.cpp reads it (WIIU-KEYS-DESIGN.md "Disc image"): disc ID at 0x10000, the table
// of contents under the disc key at 0x18000, an SI partition (its file table and the title's ticket and TMD under the
// disc key) and the game partition (contents under the title key, as in a NUS title)
struct DiscOptions
{
    // where a title's ticket and TMD lie in its part of the SI files. The TMD runs from the second 0x10000 chunk into
    // the third, whose first block (the TMD's bytes 0xB00-0xB0F: content 0's record) needs the chunk's own IV
    size_t tikAt = 0, tmdAt = 0x1F500;
    bool chained = false;      // the SI files in one chain, as the other known reader takes them (wiiu_plain.cpp Reading)
    bool chainedTable = false; // the SI file table in the middle of a chunk, with an IV of its own
    bool ownSection = false;   // the SI files in section 1, so the two readings differ in each file's first 16 bytes
    size_t emptyTitles = 0;    // folders in the SI partition that all name the first title's ticket and TMD
    uint32_t tmdSize = 0;      // the TMD's size as the SI file table states it (0: the right one)
    enum { AsWudd, SameIndex, Backwards, Padded } h3 = AsWudd;   // the order of the H3 lists in a game partition
};
static Bytes BuildDisc(const std::vector<const Title*>& titles, const Bytes& discKey, const DiscOptions& o = {})
{
    const uint64_t siVol = 0x20000, siData = 0x40000;
    const Bytes cert = MadeUp("cert", 0x100);
    Bytes siFiles;
    std::vector<FstEntry> siEntries;
    for (size_t i = 0; i < titles.size(); i++)
    {
        const Title& t = *titles[i];
        const size_t at = siFiles.size();
        siFiles.resize(at + (std::max(o.tikAt + t.tik.size(), o.tmdAt + t.tmd.size()) + 0xFFFF) / 0x10000 * 0x10000, 0);
        std::memcpy(siFiles.data() + at + 0x400, cert.data(), cert.size());
        std::memcpy(siFiles.data() + at + o.tikAt, t.tik.data(), t.tik.size());
        std::memcpy(siFiles.data() + at + o.tmdAt, t.tmd.data(), t.tmd.size());
        const std::string folder = "0" + std::to_string(i + 1) + "/";
        siEntries.push_back({ folder + "title.tik", 0, at + o.tikAt, (uint32_t)t.tik.size() });
        siEntries.push_back({ folder + "title.cert", 0, at + 0x400, (uint32_t)cert.size() });
        siEntries.push_back({ folder + "title.tmd", 0, at + o.tmdAt, o.tmdSize ? o.tmdSize : (uint32_t)t.tmd.size() });
    }
    for (size_t i = 0; i < o.emptyTitles; i++)
    {
        siEntries.push_back({ "x" + std::to_string(i) + "/title.tik", 0, o.tikAt, (uint32_t)titles[0]->tik.size() });
        siEntries.push_back({ "x" + std::to_string(i) + "/title.tmd", 0, o.tmdAt, (uint32_t)titles[0]->tmd.size() });
    }
    const uint32_t siBlock = (uint32_t)((siData - siVol) / 0x8000);
    if (o.ownSection)
        for (FstEntry& e : siEntries) e.section = 1;
    const Bytes siFst = o.ownSection ? BuildFst(siEntries, { 0, siBlock }) : BuildFst(siEntries, { siBlock });
    std::vector<uint64_t> gmVols;
    uint64_t end = siData + siFiles.size();
    for (const Title* t : titles)
    {
        gmVols.push_back(end);
        end += t->gmBlocks * 0x8000;
    }
    Bytes img((end + 0xFFFF) / 0x10000 * 0x10000, 0);
    std::memcpy(img.data(), "WUP-P-TEST", 10);
    Put32(img, 0x10000, 0xCC549EB9);
    // table of contents (CBC from 0x18000, IV = the raw block before it: zeros here)
    Bytes toc(0x8000, 0);
    Put32(toc, 0, 0xCCA6E67B);
    Put32(toc, 4, 0x8000);
    Put32(toc, 0x1C, (uint32_t)(1 + titles.size()));
    std::memcpy(toc.data() + 0x800, "SI", 2);
    toc[0x800 + 31] = 1;
    Put32(toc, 0x800 + 32, (uint32_t)(siVol / 0x8000));
    for (size_t i = 0; i < titles.size(); i++)
    {
        const size_t e = 0x880 + i * 0x80;
        char gm[24];
        std::snprintf(gm, sizeof gm, "GM%016llX", (unsigned long long)titles[i]->titleId);
        std::memcpy(toc.data() + e, gm, 18);
        toc[e + 31] = 1;
        Put32(toc, e + 32, (uint32_t)(gmVols[i] / 0x8000));
    }
    uint8_t iv[16] = {};
    std::memcpy(iv, img.data() + 0x18000 - 16, 16);
    wiiu_test::CbcEncrypt(discKey.data(), iv, toc.data(), toc.size());
    std::memcpy(img.data() + 0x18000, toc.data(), toc.size());
    // SI volume header (plain), its file table at block 2 (0x30000, a chunk start: IV zero), or at block 3 with an IV of
    // its own and something in front of it
    const uint32_t fstBlock = o.chainedTable ? 3 : 2;
    if (o.chainedTable) std::memset(img.data() + siVol + 3 * 0x8000 - 16, 0x55, 16);
    Put32(img, siVol, 0xCC93A4F5);
    Put32(img, siVol + 4, 0x8000);
    Put32(img, siVol + 20, (uint32_t)siFst.size());
    Put32(img, siVol + 24, fstBlock);
    Bytes fst = siFst;
    fst.resize((fst.size() + 15) / 16 * 16, 0);
    std::memset(iv, 0, 16);
    wiiu_test::CbcEncrypt(discKey.data(), iv, fst.data(), fst.size());
    std::memcpy(img.data() + siVol + fstBlock * 0x8000, fst.data(), fst.size());
    // SI files: each 0x10000 chunk on its own, IV = (its offset in the section >> 16) in the last 8 bytes
    // (chained: one chain over all of them, IV = the section's number, 0)
    std::memset(iv, 0, 16);
    if (o.chained) wiiu_test::CbcEncrypt(discKey.data(), iv, siFiles.data(), siFiles.size());
    else for (size_t j = 0; j * 0x10000 < siFiles.size(); j++)
    {
        std::memset(iv, 0, 16);
        for (int i = 0; i < 8; i++) iv[8 + i] = (uint8_t)((uint64_t)j >> (56 - 8 * i));
        wiiu_test::CbcEncrypt(discKey.data(), iv, siFiles.data() + j * 0x10000, 0x10000);
    }
    std::memcpy(img.data() + siData, siFiles.data(), siFiles.size());
    // each game partition: volume header with the H3 lists (an offset per list, list i+1 for content i), contents
    for (size_t i = 0; i < titles.size(); i++)
    {
        const Title& t = *titles[i];
        const uint64_t gmVol = gmVols[i];
        const size_t n = t.raw.size(), lists = n + 1;
        Bytes h3(lists * 4, 0);
        Put32(h3, 0, (uint32_t)h3.size());
        for (size_t k = 0; k < n; k++)
        {
            const size_t place = o.h3 == DiscOptions::SameIndex ? k : k + 1;
            Put32(h3, 4 * place, (uint32_t)h3.size());
            const Bytes& list = t.h3[o.h3 == DiscOptions::Backwards ? n - 1 - k : k];
            h3.insert(h3.end(), list.begin(), list.end());
            if (o.h3 == DiscOptions::Padded) h3.insert(h3.end(), 12, 0);
        }
        if (o.h3 == DiscOptions::SameIndex) Put32(h3, 4 * n, (uint32_t)h3.size());
        Put32(img, gmVol, 0xCC93A4F5);
        Put32(img, gmVol + 4, 0x8000);
        Put32(img, gmVol + 12, (uint32_t)h3.size());
        Put32(img, gmVol + 16, (uint32_t)lists);
        Put32(img, gmVol + 20, (uint32_t)t.raw[0].size());
        Put32(img, gmVol + 24, 1);
        std::memcpy(img.data() + gmVol + 64, h3.data(), h3.size());
        std::memcpy(img.data() + gmVol + 0x8000, t.raw[0].data(), t.raw[0].size());
        for (size_t c = 1; c < n; c++) std::memcpy(img.data() + gmVol + (uint64_t)t.section[c] * 0x8000, t.raw[c].data(), t.raw[c].size());
    }
    return img;
}
static Bytes BuildDisc(const Title& t, const Bytes& discKey) { return BuildDisc({ &t }, discKey); }

// .wux: sectors of 0x8000, equal sectors stored once
static Bytes BuildWux(const Bytes& img)
{
    const size_t sector = 0x8000, count = img.size() / sector;
    Bytes out(0x20, 0);
    std::memcpy(out.data(), "WUX0", 4);
    PutLe32(out, 4, 0x1099D02E);
    PutLe32(out, 8, (uint32_t)sector);
    PutLe32(out, 0x10, (uint32_t)img.size());
    PutLe32(out, 0x14, (uint32_t)((uint64_t)img.size() >> 32));
    std::map<Bytes, uint32_t> stored;
    std::vector<uint32_t> table;
    Bytes data;
    for (size_t s = 0; s < count; s++)
    {
        Bytes one(img.begin() + s * sector, img.begin() + (s + 1) * sector);
        auto it = stored.find(one);
        if (it == stored.end())
        {
            it = stored.emplace(one, (uint32_t)stored.size()).first;
            data.insert(data.end(), one.begin(), one.end());
        }
        table.push_back(it->second);
    }
    for (uint32_t v : table)
    {
        out.resize(out.size() + 4);
        PutLe32(out, out.size() - 4, v);
    }
    out.resize((out.size() + sector - 1) / sector * sector, 0);
    out.insert(out.end(), data.begin(), data.end());
    return out;
}
#endif

#if RECOMP_PLAYER_KEYS
// Known answers: AES-128 (FIPS-197 C.1), SHA-1 (FIPS 180-4 "abc"), and a made-up ticket key and content block whose
// answers were computed with Python's cryptography package (not with this program's code)
static void TestKnownAnswers()
{
    Bytes key(16), block(16);
    for (int i = 0; i < 16; i++) { key[i] = (uint8_t)i; block[i] = (uint8_t)(i * 0x11); }
    uint8_t iv[16] = {};
    wiiu_test::CbcEncrypt(key.data(), iv, block.data(), 16);
    const uint8_t c1[16] = { 0x69, 0xc4, 0xe0, 0xd8, 0x6a, 0x7b, 0x04, 0x30, 0xd8, 0xcd, 0xb7, 0x80, 0x70, 0xb4, 0xc5, 0x5a };
    CHECK(std::memcmp(block.data(), c1, 16) == 0);
    uint8_t h[20];
    wiiu_test::Sha1("abc", 3, h);
    const uint8_t abc[20] = { 0xa9, 0x99, 0x3e, 0x36, 0x47, 0x06, 0x81, 0x6a, 0xba, 0x3e, 0x25, 0x71, 0x78, 0x50, 0xc2, 0x6c, 0x9c, 0xd0, 0xd8, 0x9d };
    CHECK(std::memcmp(h, abc, 20) == 0);
    // a made-up title key, encrypted with a made-up common key (0xA0..0xAF) for title 0005000010ABCDEF: the ticket's
    // bytes 0x10..0x1F must give this key (Python: AES-CBC decrypt, IV = title ID + 8 zero bytes)
    Bytes common(16);
    for (int i = 0; i < 16; i++) common[i] = (uint8_t)(0xA0 + i);
    const uint8_t plainKey[16] = { 0x78, 0x8f, 0x22, 0x3f, 0x22, 0x00, 0x0e, 0xcc, 0x50, 0x50, 0x6b, 0x96, 0x60, 0x65, 0x59, 0xea };
    Bytes enc(plainKey, plainKey + 16);
    uint8_t tiv[16] = { 0x00, 0x05, 0x00, 0x00, 0x10, 0xAB, 0xCD, 0xEF };
    wiiu_test::CbcEncrypt(common.data(), tiv, enc.data(), 16);
    for (int i = 0; i < 16; i++) CHECK(enc[i] == 0x10 + i);
    // content index 1's IV (00 01, zeros), made-up key 0xA0..0xAF, the plain bytes 0..31
    Bytes two(32);
    for (int i = 0; i < 32; i++) two[i] = (uint8_t)i;
    uint8_t civ[16] = { 0x00, 0x01 };
    wiiu_test::CbcEncrypt(common.data(), civ, two.data(), 32);
    const uint8_t want[32] = { 0xf9, 0xcc, 0x87, 0xca, 0x13, 0xf5, 0x07, 0x81, 0xee, 0x9a, 0xd9, 0xc9, 0xaf, 0x25, 0xe8, 0x87,
                               0xd5, 0x75, 0x42, 0x3f, 0x2c, 0x25, 0x21, 0xd1, 0x13, 0x40, 0x4d, 0x26, 0x75, 0x17, 0xc7, 0xf3 };
    CHECK(std::memcmp(two.data(), want, 32) == 0);
}

static Title MakeTitle(const std::string& seed)
{
    Title t;
    t.common = MadeUp(seed + " common", 16);
    t.titleKey = MadeUp(seed + " title key", 16);
    t.files = { { "code/app.xml", 1, MadeUp("app.xml", 300) },
                { "code/cos.xml", 1, MadeUp("cos.xml", 77) },
                { "code/made_up.rpx", 1, MadeUp("rpx", 70000) },
                { "code/empty.bin", 1, {} },
                { "content/data/level1.bin", 2, MadeUp("level1", 0xFC00 * 18 + 123) },   // 19 blocks: two H0 groups
                { "content/data/level2.bin", 2, MadeUp("level2", 5000) },
                { "meta/meta.xml", 1, MadeUp("meta.xml", 1000) },
                { "other/not_installed.bin", 1, MadeUp("other", 64) } };
    t.hashed = { false, false, true };
    Build(t);
    return t;
}

// Every code/, content/, meta/ file of t, byte for byte, and nothing else
static bool SameFiles(const Title& t, const fs::path& out)
{
    size_t want = 0;
    for (const TitleFile& f : t.files)
    {
        if (f.path.rfind("other/", 0) == 0)
        {
            if (fs::exists(out / f.path)) return false;
            continue;
        }
        want++;
        if (ReadFile(out / f.path) != f.data) { std::printf("  differs: %s\n", f.path.c_str()); return false; }
    }
    size_t have = 0;
    for (auto& e : fs::recursive_directory_iterator(out))
        if (e.is_regular_file()) have++;
    return have == want;
}

static bool NothingLeft(const fs::path& out)
{
    fs::path part = out;
    part += ".part";
    return !fs::exists(out) && !fs::exists(part);
}

static void TestNus()
{
    const Title t = MakeTitle("nus");
    const fs::path nus = g_root / "nus";
    WriteNus(t, nus);
    const NamedKeys keys = Keys(t.common);
    // (a key file for recomparch_wiiu_install's own try in the scratch folder, when one is given)
    std::string keyText = "# made up\nwiiu_common = ";
    for (uint8_t b : t.common) { keyText += HexDigit(b >> 4); keyText += HexDigit(b); }
    keyText += "\n";
    WriteFile(g_root / "made-up-wiiu.key", Bytes(keyText.begin(), keyText.end()));
    CHECK(WiiuPlain_Detect(nus) == WiiuSource::Nus);
    WiiuOpenResult r = WiiuPlain_Install(nus, g_root / "nus-game", &keys);
    CHECK(r.what == WiiuOpen::Plain && r.folder == g_root / "nus-game" && r.files == 7);
    CHECK(SameFiles(t, g_root / "nus-game"));
    fs::path part = g_root / "nus-game";
    part += ".part";
    CHECK(!fs::exists(part));
    // already there: refused, nothing changed
    r = WiiuPlain_Install(nus, g_root / "nus-game", &keys);
    CHECK(r.what == WiiuOpen::Refused && SameFiles(t, g_root / "nus-game"));
    // an output folder written with a slash at its end is the same folder
    r = WiiuPlain_Install(nus, g_root / "nus-slash" / "", &keys);
    CHECK(r.what == WiiuOpen::Plain && r.folder == g_root / "nus-slash" && SameFiles(t, g_root / "nus-slash"));
    CHECK(!fs::exists(g_root / "nus-slash" / ".part") && !fs::exists(g_root / "nus-slash.part"));
    r = WiiuPlain_Install(nus, fs::path(), &keys);
    CHECK(r.what == WiiuOpen::Refused);
    // the last step fails (something else took the name): nothing of ours stays, and the next try works
    wiiu_test::g_step = [](const char* step, const fs::path&) {
        if (std::string(step) == "rename") WriteFile(g_root / "nus-late" / "theirs.txt", Bytes(1, 'x'));
    };
    r = WiiuPlain_Install(nus, g_root / "nus-late", &keys);
    CHECK(r.what == WiiuOpen::Refused && !fs::exists(g_root / "nus-late.part") && ReadFile(g_root / "nus-late" / "theirs.txt").size() == 1);
    wiiu_test::g_step = nullptr;
    fs::remove_all(g_root / "nus-late");
    r = WiiuPlain_Install(nus, g_root / "nus-late", &keys);
    CHECK(r.what == WiiuOpen::Plain && SameFiles(t, g_root / "nus-late"));
    // a file system error on the way: the same
    wiiu_test::g_step = [](const char* step, const fs::path& p) {
        if (std::string(step) == "write") throw fs::filesystem_error("made up", p, std::make_error_code(std::errc::io_error));
    };
    r = WiiuPlain_Install(nus, g_root / "nus-error", &keys);
    CHECK(r.what == WiiuOpen::Refused && NothingLeft(g_root / "nus-error"));
    // a file that is there already is never written over (two names can be one for the system): full and empty ones
    wiiu_test::g_step = [](const char* step, const fs::path& p) {
        if (std::string(step) == "write") WriteFile(p / "code" / "cos.xml", Bytes(1, 'x'));
    };
    r = WiiuPlain_Install(nus, g_root / "nus-twice", &keys);
    CHECK(r.what == WiiuOpen::Damaged && r.message.find("cos.xml is there twice") != std::string::npos && NothingLeft(g_root / "nus-twice"));
    wiiu_test::g_step = [](const char* step, const fs::path& p) {
        if (std::string(step) == "write") WriteFile(p / "code" / "empty.bin", Bytes(1, 'x'));
    };
    r = WiiuPlain_Install(nus, g_root / "nus-twice", &keys);
    CHECK(r.what == WiiuOpen::Damaged && r.message.find("empty.bin is there twice") != std::string::npos && NothingLeft(g_root / "nus-twice"));
    wiiu_test::g_step = nullptr;
    // not enough free space
    WiiuLimits full;
    full.spareSpace = 1ull << 62;
    r = WiiuPlain_Install(nus, g_root / "nus-full", &keys, nullptr, full);
    CHECK(r.what == WiiuOpen::TooBig && r.message == "There isn't enough free space for this Wii U game." && NothingLeft(g_root / "nus-full"));
    // no key file / no value / a wrong value
    r = WiiuPlain_Install(nus, g_root / "n1", nullptr);
    CHECK(r.what == WiiuOpen::AskKeyFile && NothingLeft(g_root / "n1"));
    const NamedKeys none = { { "wiiu_other", MadeUp("x", 16) } };
    r = WiiuPlain_Install(nus, g_root / "n2", &none);
    CHECK(r.what == WiiuOpen::AskKeyFile && r.missing == std::vector<std::string>{ "wiiu_common" } && NothingLeft(g_root / "n2"));
    const NamedKeys wrong = Keys(MadeUp("not the common key", 16));
    r = WiiuPlain_Install(nus, g_root / "n3", &wrong);
    CHECK(r.what == WiiuOpen::AskKeyFile && r.message == "The values in your Wii U key file don't open this game." && NothingLeft(g_root / "n3"));
    const NamedKeys shortValue = Keys(MadeUp("short", 15));
    r = WiiuPlain_Install(nus, g_root / "n4", &shortValue);
    CHECK(r.what == WiiuOpen::AskKeyFile && NothingLeft(g_root / "n4"));
    // the NUS server's names (tmd, cetk) and upper-case content names
    const fs::path nus2 = g_root / "nus2";
    fs::create_directories(nus2);
    for (auto& e : fs::directory_iterator(nus))
    {
        std::string n = e.path().filename().string();
        if (n == "title.tmd") n = "tmd";
        else if (n == "title.tik") n = "cetk";
        else for (char& ch : n) ch = (char)std::toupper((unsigned char)ch);
        fs::copy_file(e.path(), nus2 / n);
    }
    r = WiiuPlain_Install(nus2, g_root / "nus2-game", &keys);
    CHECK(r.what == WiiuOpen::Plain && SameFiles(t, g_root / "nus2-game"));
}

// Damaged and missing parts: every one refused, nothing left behind
static void TestNusDamage()
{
    const Title t = MakeTitle("damage");
    const NamedKeys keys = Keys(t.common);
    int n = 0;
    auto attempt = [&](const std::function<void(const fs::path&)>& spoil, WiiuOpen expect, const char* what) {
        const fs::path dir = g_root / ("dmg" + std::to_string(++n));
        WriteNus(t, dir);
        spoil(dir);
        const WiiuOpenResult r = WiiuPlain_Install(dir, g_root / ("dmg-out" + std::to_string(n)), &keys);
        if (r.what != expect) std::printf("  %s: got %d (%s)\n", what, (int)r.what, r.message.c_str());
        CHECK(r.what == expect);
        CHECK(NothingLeft(g_root / ("dmg-out" + std::to_string(n))));
    };
    auto flip = [](const fs::path& f, size_t at) {
        Bytes b = ReadFile(f);
        b[at % b.size()] ^= 0x40;
        WriteFile(f, b);
    };
    const std::string c1 = Id8(ContentId(1)), c2 = Id8(ContentId(2)), c0 = Id8(ContentId(0));
    attempt([&](const fs::path& d) { flip(d / (c1 + ".app"), 5000); }, WiiuOpen::Damaged, "plain content byte");
    attempt([&](const fs::path& d) { flip(d / (c2 + ".app"), 0x10000 * 17 + 0x500); }, WiiuOpen::Damaged, "hashed data byte");
    attempt([&](const fs::path& d) { flip(d / (c2 + ".app"), 0x10000 * 3 + 0x10); }, WiiuOpen::Damaged, "hashed H0 byte");
    attempt([&](const fs::path& d) { flip(d / (c2 + ".app"), 0x10000 * 3 + 0x150); }, WiiuOpen::Damaged, "hashed H1 byte");
    attempt([&](const fs::path& d) { flip(d / (c2 + ".app"), 0x10000 * 3 + 0x290); }, WiiuOpen::Damaged, "hashed H2 byte");
    // (CBC: a flipped ciphertext byte spoils its own 16 plain bytes and one bit of the next 16. These two spoil only H1
    // entries 14-15 (no H0 check sees them, only H1 -> H2) and only H2 entry 15 (only H2 -> H3), each check alone)
    attempt([&](const fs::path& d) { flip(d / (c2 + ".app"), 0x10000 * 3 + 0x260); }, WiiuOpen::Damaged, "unused H1 entries");
    attempt([&](const fs::path& d) { flip(d / (c2 + ".app"), 0x10000 * 3 + 0x3B0); }, WiiuOpen::Damaged, "unused H2 entry");
    attempt([&](const fs::path& d) { flip(d / (c2 + ".h3"), 3); }, WiiuOpen::Damaged, "H3 list");
    attempt([&](const fs::path& d) { flip(d / (c0 + ".app"), 40); }, WiiuOpen::Damaged, "file table (past its magic)");
    attempt([&](const fs::path& d) { flip(d / "title.tmd", 0xB04 + 0x30 + 0x12); }, WiiuOpen::Damaged, "content hash in the TMD");
    attempt([&](const fs::path& d) { fs::remove(d / (c2 + ".app")); }, WiiuOpen::PartMissing, "missing .app");
    attempt([&](const fs::path& d) { fs::remove(d / (c2 + ".h3")); }, WiiuOpen::PartMissing, "missing .h3");
    attempt([&](const fs::path& d) { fs::remove(d / "title.tik"); }, WiiuOpen::PartMissing, "missing ticket");
    attempt([&](const fs::path& d) { fs::resize_file(d / (c1 + ".app"), 1000); }, WiiuOpen::Damaged, "short .app");
    attempt([&](const fs::path& d) { fs::resize_file(d / "title.tmd", 0x400); }, WiiuOpen::Damaged, "short TMD");
    attempt([&](const fs::path& d) { fs::resize_file(d / "title.tik", 0x100); }, WiiuOpen::Damaged, "short ticket");
    attempt([&](const fs::path& d) {   // the ticket of another title
        Bytes b = ReadFile(d / "title.tik");
        b[0x1E3] ^= 1;
        WriteFile(d / "title.tik", b);
    }, WiiuOpen::Refused, "ticket of another title");
    attempt([&](const fs::path& d) {   // a TMD listing content 1 twice
        Bytes b = ReadFile(d / "title.tmd");
        Put16(b, 0xB04 + 2 * 0x30 + 4, 1);
        WriteFile(d / "title.tmd", b);
    }, WiiuOpen::Damaged, "content listed twice");
    attempt([&](const fs::path& d) {   // content 1 with another kind of hash (no SHA-1 flag): said so, not "damaged"
        Bytes b = ReadFile(d / "title.tmd");
        Put16(b, 0xB04 + 0x30 + 6, 0x0001);
        b[0xB04 + 0x30 + 0x10] ^= 1;
        WriteFile(d / "title.tmd", b);
    }, WiiuOpen::Refused, "SHA-256 content");
    attempt([&](const fs::path& d) {   // a TMD with 0 contents
        Bytes b = ReadFile(d / "title.tmd");
        Put16(b, 0x1DE, 0);
        WriteFile(d / "title.tmd", b);
    }, WiiuOpen::Damaged, "no contents");
    attempt([&](const fs::path& d) {   // a hashed content whose size isn't whole blocks
        Bytes b = ReadFile(d / "title.tmd");
        Put64(b, 0xB04 + 2 * 0x30 + 8, 0x10000 * 19 - 16);
        WriteFile(d / "title.tmd", b);
    }, WiiuOpen::Damaged, "hashed size");
    // links aren't followed: a content, a ticket or an H3 list that is one is missing (where the system lets us make one)
    for (const std::string& name : { c1 + ".app", c2 + ".h3", std::string("title.tik") })
    {
        std::error_code ec;
        fs::create_symlink(g_root / "nowhere", g_root / "link-try", ec);
        const bool links = !ec;
        fs::remove(g_root / "link-try", ec);
        if (!links) break;
        attempt([&](const fs::path& d) {
            const fs::path real = g_root / ("real-" + name);
            fs::remove(real);
            fs::rename(d / name, real);
            fs::create_symlink(real, d / name);
        }, WiiuOpen::PartMissing, "a link");
    }
    // the TMD states far more than there is, or than an install may read: at once, not after hours
    attempt([&](const fs::path& d) {
        Bytes b = ReadFile(d / "title.tmd");
        Put64(b, 0xB04 + 0x30 + 8, 60ull << 30);
        WriteFile(d / "title.tmd", b);
    }, WiiuOpen::Damaged, "content bigger than its file");
    attempt([&](const fs::path& d) {
        Bytes b = ReadFile(d / "title.tmd");
        Put64(b, 0xB04 + 0x30 + 8, 1ull << 40);
        WriteFile(d / "title.tmd", b);
    }, WiiuOpen::TooBig, "content bigger than any install");
    // the original still installs
    WriteNus(t, g_root / "dmg-ok");
    CHECK(WiiuPlain_Install(g_root / "dmg-ok", g_root / "dmg-ok-out", &keys).what == WiiuOpen::Plain);
    // an H3 list whose hash is right: too short for the content is damaged, one entry more is fine
    for (const bool longer : { false, true })
    {
        Title h;
        h.common = t.common;
        h.titleKey = t.titleKey;
        h.files = { { "code/a.rpx", 1, MadeUp("a", 100) }, { "content/b.bin", 2, MadeUp("b", 100) } };
        h.hashed = { false, false, true };
        h.h3Hook = [longer](Bytes& list) { list.resize(longer ? list.size() + 20 : 0); };
        Build(h);
        const std::string name = longer ? "h3-longer" : "h3-shorter";
        WriteNus(h, g_root / name);
        const WiiuOpenResult r = WiiuPlain_Install(g_root / name, g_root / (name + "-out"), &keys);
        CHECK(longer ? r.what == WiiuOpen::Plain && SameFiles(h, g_root / (name + "-out")) : r.what == WiiuOpen::Damaged && NothingLeft(g_root / (name + "-out")));
    }
}
#endif

#if RECOMP_PLAYER_KEYS
// Unsafe names and the limits: refused before anything is written
static void TestNamesAndLimits()
{
    int n = 0;
    auto tryTitle = [&](std::vector<TitleFile> files, WiiuOpen expect, const char* what, const WiiuLimits& lim = {}, uint8_t type = 0) {
        Title t;
        t.common = MadeUp("names common", 16);
        t.titleKey = MadeUp("names title key", 16);
        t.files = std::move(files);
        t.hashed = { false, false };
        t.fileType = type;
        Build(t);
        const fs::path dir = g_root / ("name" + std::to_string(++n)), out = g_root / ("name-out" + std::to_string(n));
        WriteNus(t, dir);
        const NamedKeys keys = Keys(t.common);
        const WiiuOpenResult r = WiiuPlain_Install(dir, out, &keys, nullptr, lim);
        if (r.what != expect) std::printf("  %s: got %d (%s)\n", what, (int)r.what, r.message.c_str());
        CHECK(r.what == expect);
        if (expect != WiiuOpen::Plain) CHECK(NothingLeft(out));
        return out;
    };
    const Bytes small = MadeUp("small", 10);
    for (const char* bad : { "code/../x.bin", "code/./x.bin", "code/a\\b.bin", "code/c:d.bin", "code/con", "code/NUL.txt", "code/COM1.dat",
                             "code/trail.", "code/trail ", "code/\x01name", "code/\xff\xfe.bin", "code/\xc3.bin",
                             "code/LPT1", "code/lpt9.txt", "code/COM\xC2\xB9", "code/lpt\xC2\xB3.x", "code/con .txt", "code/CONIN$", "code/conout$.a",
                             "code/\xC0\xAF.b", "code/\xE0\x80\xAF.b", "code/\xED\xA0\x80.b", "code/\xF0\x80\x80\xAF.b", "code/\xF4\x90\x80\x80.b",
                             "code/\xF5\x80\x80\x80.b" })
        tryTitle({ { "code/ok.bin", 1, small }, { bad, 1, small } }, WiiuOpen::Damaged, bad);
    tryTitle({ { "code/Same.bin", 1, small }, { "code/same.bin", 1, small } }, WiiuOpen::Damaged, "same name in another case");
    for (const char* good : { "code/caf\xc3\xa9.bin", "code/com.bin", "code/COM10", "code/lptx.txt", "code/console.txt", "code/\xE3\x82\xB2.b", "code/\xF0\x9F\x8E\xAE.b" })
        tryTitle({ { good, 1, small } }, WiiuOpen::Plain, good);
    // two names that differ in the case of a letter past Z: two files where the system keeps them apart, else refused
    WriteFile(g_root / fs::path(u8"case-\u00e9"), small);
    const bool apart = !fs::exists(g_root / fs::path(u8"case-\u00c9"));
    tryTitle({ { "code/\xc3\xa9.bin", 1, small }, { "code/\xc3\x89.bin", 1, small } }, apart ? WiiuOpen::Plain : WiiuOpen::Damaged, "accented case");
    tryTitle({ { "other/only.bin", 1, small } }, WiiuOpen::Damaged, "no code, content or meta");
    const fs::path listed = tryTitle({ { "code/a.bin", 1, small }, { "code/b.bin", 1, small } }, WiiuOpen::Damaged, "entries without data only", {}, 0x80);
    (void)listed;
    WiiuLimits lim;
    lim.total = 15;
    tryTitle({ { "code/a.bin", 1, small }, { "code/b.bin", 1, small } }, WiiuOpen::TooBig, "total limit", lim);
    lim = {};
    lim.file = 9;
    tryTitle({ { "code/a.bin", 1, small } }, WiiuOpen::TooBig, "file limit", lim);
    lim = {};
    lim.files = 3;
    tryTitle({ { "code/a.bin", 1, small }, { "code/b.bin", 1, small }, { "code/c.bin", 1, small } }, WiiuOpen::Damaged, "entry limit (table)", lim);
    lim = {};
    lim.contents = 1;   // (each title here has two: the file table and one more)
    tryTitle({ { "code/a.bin", 1, small } }, WiiuOpen::Damaged, "content limit", lim);
    lim = {};
    lim.depth = 2;
    tryTitle({ { "code/a/b/c/d.bin", 1, small } }, WiiuOpen::TooBig, "depth limit", lim);
    lim = {};
    lim.path = 12;
    tryTitle({ { "code/abcdefg.b", 1, small } }, WiiuOpen::TooBig, "path limit", lim);
    tryTitle({ { "code/abcde.b", 1, small } }, WiiuOpen::Plain, "path at the limit", lim);
    lim = {};
    lim.paths = 20;   // "code" + 2 x 10
    tryTitle({ { "code/a.bin", 1, small }, { "code/b.bin", 1, small } }, WiiuOpen::TooBig, "all paths' limit", lim);
    lim = {};
    lim.fst = 0x20;
    tryTitle({ { "code/a.bin", 1, small } }, WiiuOpen::TooBig, "file table limit", lim);
    // damaged file tables (content 0 re-made with the change, so its hash in the TMD is right and only the table is
    // wrong). Layout of the two-file table: header 0x20, 2 sections, root at 0x60, then "code", a.bin, b.bin.
    auto tableCase = [&](const char* what, const std::function<void(Bytes&)>& hook, WiiuOpen expect) {
        Title t;
        t.common = MadeUp("table common", 16);
        t.titleKey = MadeUp("table title key", 16);
        t.files = { { "code/a.bin", 1, small }, { "code/b.bin", 1, small } };
        t.hashed = { false, false };
        t.fstHook = hook;
        Build(t);
        const fs::path dir = g_root / ("table" + std::to_string(++n)), out = g_root / ("table-out" + std::to_string(n));
        WriteNus(t, dir);
        const NamedKeys keys = Keys(t.common);
        const WiiuOpenResult r = WiiuPlain_Install(dir, out, &keys);
        if (r.what != expect) std::printf("  %s: got %d (%s)\n", what, (int)r.what, r.message.c_str());
        CHECK(r.what == expect && (expect == WiiuOpen::Plain || NothingLeft(out)));
    };
    tableCase("unchanged", [](Bytes&) {}, WiiuOpen::Plain);
    tableCase("folder ends past its parent", [](Bytes& f) { Put32(f, 0x60 + 16 + 8, 9); }, WiiuOpen::Damaged);
    tableCase("folder ends before itself", [](Bytes& f) { Put32(f, 0x60 + 16 + 8, 1); }, WiiuOpen::Damaged);
    tableCase("section past the list", [](Bytes& f) { Put16(f, 0x60 + 32 + 14, 5); }, WiiuOpen::Damaged);
    tableCase("name past the names", [](Bytes& f) { Put32(f, 0x60 + 32, 0x00FFFFF0); }, WiiuOpen::Damaged);
    tableCase("name without an end", [](Bytes& f) { f.pop_back(); }, WiiuOpen::Damaged);
    tableCase("entry count past the table", [](Bytes& f) { Put32(f, 0x60 + 8, 0x10000); }, WiiuOpen::Damaged);
    tableCase("block size 0", [](Bytes& f) { Put32(f, 4, 0); }, WiiuOpen::Damaged);
    tableCase("section count past the table", [](Bytes& f) { Put32(f, 8, 0x20000); }, WiiuOpen::Damaged);
    tableCase("no FST magic", [](Bytes& f) { f[2] = 'X'; }, WiiuOpen::AskKeyFile);   // (looks like a wrong key)
    tableCase("file bigger than its content", [](Bytes& f) { Put32(f, 0x60 + 32 + 8, 0x100000); }, WiiuOpen::Damaged);
    // (the last file: no other file follows that it could overlap; just past the end, and one byte)
    tableCase("last file bigger than its content", [](Bytes& f) { Put32(f, 0x60 + 48 + 8, 200); }, WiiuOpen::Damaged);
    tableCase("last file one byte too long", [](Bytes& f) { Put32(f, 0x60 + 48 + 8, 11); }, WiiuOpen::Damaged);
    tableCase("files overlap", [](Bytes& f) { Put32(f, 0x60 + 48 + 4, 0); }, WiiuOpen::Damaged);
    tableCase("root not a folder", [](Bytes& f) { f[0x60] = 0; }, WiiuOpen::Damaged);
    // a "<out>.part" that isn't ours is left alone
    Title t = MakeTitle("part");
    WriteNus(t, g_root / "part-src");
    fs::path part = g_root / "part-out";
    part += ".part";
    WriteFile(part / "theirs.txt", small);
    const NamedKeys keys = Keys(t.common);
    WiiuOpenResult r = WiiuPlain_Install(g_root / "part-src", g_root / "part-out", &keys);
    CHECK(r.what == WiiuOpen::Refused && ReadFile(part / "theirs.txt") == small && !fs::exists(g_root / "part-out"));
    // one of ours from a broken earlier try is replaced
    fs::remove_all(part);
    WriteFile(part / ".recomparch-wiiu-install", Bytes(1, '\n'));
    WriteFile(part / "code" / "old.bin", small);
    r = WiiuPlain_Install(g_root / "part-src", g_root / "part-out", &keys);
    CHECK(r.what == WiiuOpen::Plain && SameFiles(t, g_root / "part-out") && !fs::exists(part));
}

// where BuildDisc puts the game partition for these titles (SI files end at 0x30000 past 0x40000)
static constexpr uint64_t kGmVolume = 0x70000;

static void TestDisc()
{
    const Title t = MakeTitle("disc");
    const Bytes discKey = MadeUp("disc key", 16);
    const Bytes img = BuildDisc(t, discKey);
    const NamedKeys keys = Keys(t.common);
    // .wud with game.key beside it
    const fs::path d1 = g_root / "wud1";
    WriteFile(d1 / "game.wud", img);
    WriteFile(d1 / "game.key", discKey);
    CHECK(WiiuPlain_Detect(d1 / "game.wud") == WiiuSource::Wud);
    WiiuOpenResult r = WiiuPlain_Install(d1 / "game.wud", g_root / "wud1-game", &keys);
    if (r.what != WiiuOpen::Plain) std::printf("  wud: %d %s\n", (int)r.what, r.message.c_str());
    CHECK(r.what == WiiuOpen::Plain && SameFiles(t, g_root / "wud1-game"));
    // no disc key beside it: asked for; the right one given; a wrong one given
    const fs::path d2 = g_root / "wud2";
    WriteFile(d2 / "Mario.wud", img);
    r = WiiuPlain_Install(d2 / "Mario.wud", g_root / "wud2-game", &keys);
    CHECK(r.what == WiiuOpen::AskDiscKey && NothingLeft(g_root / "wud2-game"));
    const Bytes other = MadeUp("other disc key", 16);
    r = WiiuPlain_Install(d2 / "Mario.wud", g_root / "wud2-game", &keys, other.data());
    CHECK(r.what == WiiuOpen::AskDiscKey && r.message == "That disc key doesn't open this disc image." && NothingLeft(g_root / "wud2-game"));
    r = WiiuPlain_Install(d2 / "Mario.wud", g_root / "wud2-game", &keys, discKey.data());
    CHECK(r.what == WiiuOpen::Plain && SameFiles(t, g_root / "wud2-game"));
    // a keys.txt with other keys and the right one (as text); <name>.key as hex text
    const fs::path d3 = g_root / "wud3";
    WriteFile(d3 / "x.wud", img);
    std::string txt = "# made up\n";
    for (int i = 0; i < 5; i++)
    {
        const Bytes k = MadeUp("decoy " + std::to_string(i), 16);
        for (uint8_t b : k) { txt += HexDigit(b >> 4); txt += HexDigit(b); }
        txt += "\n";
    }
    for (uint8_t b : discKey) { txt += HexDigit(b >> 4); txt += HexDigit(b); }
    txt += " # this one\n";
    WriteFile(d3 / "keys.txt", Bytes(txt.begin(), txt.end()));
    r = WiiuPlain_Install(d3 / "x.wud", g_root / "wud3-game", &keys);
    CHECK(r.what == WiiuOpen::Plain && SameFiles(t, g_root / "wud3-game"));
    // the disc key is fine but the common key isn't
    const NamedKeys wrong = Keys(MadeUp("not it", 16));
    r = WiiuPlain_Install(d1 / "game.wud", g_root / "wud4-game", &wrong);
    CHECK(r.what == WiiuOpen::AskKeyFile && NothingLeft(g_root / "wud4-game"));
    // an image over the limit (a whole disc's size, unless told otherwise)
    WiiuLimits lim;
    lim.image = img.size() - 1;
    r = WiiuPlain_Install(d1 / "game.wud", g_root / "wud-big", &keys, nullptr, lim);
    CHECK(r.what == WiiuOpen::Damaged && r.message.find("bigger than a Wii U disc") != std::string::npos && NothingLeft(g_root / "wud-big"));
    lim.image = img.size();
    r = WiiuPlain_Install(d1 / "game.wud", g_root / "wud-big", &keys, nullptr, lim);
    CHECK(r.what == WiiuOpen::Plain);
    // a name no Windows code page holds as a whole, its disc key beside it, and an unrelated file with such a name
    const fs::path d4 = g_root / "wud-utf8";
    WriteFile(d4 / fs::path(u8"\u30b2\u30fc\u30e0 \u00e9\u0416.wud"), img);
    WriteFile(d4 / fs::path(u8"\u30b2\u30fc\u30e0 \u00e9\u0416.key"), discKey);
    WriteFile(d4 / fs::path(u8"\u0e01\u30b2.txt"), Bytes(3, 'x'));
    r = WiiuPlain_Install(d4 / fs::path(u8"\u30b2\u30fc\u30e0 \u00e9\u0416.wud"), g_root / "wud-utf8-game", &keys);
    CHECK(r.what == WiiuOpen::Plain && SameFiles(t, g_root / "wud-utf8-game"));
    // split dump
    const fs::path d5 = g_root / "wud5";
    const size_t half = img.size() / 2 / 0x8000 * 0x8000 + 0x1234;
    WriteFile(d5 / "game_part1.wud", Bytes(img.begin(), img.begin() + half));
    WriteFile(d5 / "game_part2.wud", Bytes(img.begin() + half, img.end()));
    WriteFile(d5 / "game.key", discKey);
    r = WiiuPlain_Install(d5 / "game_part1.wud", g_root / "wud5-game", &keys);
    CHECK(r.what == WiiuOpen::Plain && SameFiles(t, g_root / "wud5-game"));
    fs::remove(d5 / "game_part2.wud");   // a part missing: the image is cut short
    r = WiiuPlain_Install(d5 / "game_part1.wud", g_root / "wud6-game", &keys);
    CHECK(r.what == WiiuOpen::Damaged && NothingLeft(g_root / "wud6-game"));
    // .wux
    const Bytes wux = BuildWux(img);
    CHECK(wux.size() < img.size());
    const fs::path d7 = g_root / "wux";
    WriteFile(d7 / "game.wux", wux);
    WriteFile(d7 / "game.key", discKey);
    CHECK(WiiuPlain_Detect(d7 / "game.wux") == WiiuSource::Wux);
    r = WiiuPlain_Install(d7 / "game.wux", g_root / "wux-game", &keys);
    CHECK(r.what == WiiuOpen::Plain && SameFiles(t, g_root / "wux-game"));
    // .wux damaged: a table entry past the stored sectors, a cut file, a bad sector size
    auto wuxCase = [&](const char* name, const std::function<void(Bytes&)>& spoil) {
        Bytes w = wux;
        spoil(w);
        const fs::path dir = g_root / name;
        WriteFile(dir / "game.wux", w);
        WriteFile(dir / "game.key", discKey);
        const WiiuOpenResult rr = WiiuPlain_Install(dir / "game.wux", g_root / (std::string(name) + "-game"), &keys);
        if (rr.what != WiiuOpen::Damaged) std::printf("  %s: %d %s\n", name, (int)rr.what, rr.message.c_str());
        CHECK(rr.what == WiiuOpen::Damaged && NothingLeft(g_root / (std::string(name) + "-game")));
        return rr.message;
    };
    wuxCase("wux-index", [](Bytes& w) { PutLe32(w, 0x20 + 4 * 3, 0x7FFFFFFF); });
    wuxCase("wux-cut", [](Bytes& w) { w.resize(w.size() - 0x8000); });
    wuxCase("wux-sector", [](Bytes& w) { PutLe32(w, 8, 0x8001); });
    wuxCase("wux-size", [](Bytes& w) { PutLe32(w, 0x14, 0x7); });
    // (one sector over a disc; the reason too: the sector table would be found wrong next)
    CHECK(wuxCase("wux-big", [](Bytes& w) { PutLe32(w, 0x14, 0x5); PutLe32(w, 0x10, 0xD3A08000); }).find("disc size") != std::string::npos);
    wuxCase("wux-header", [](Bytes& w) { w.resize(0x18); });
    // damaged disc tables (re-encrypted with the disc key, so only the table is wrong)
    auto discCase = [&](const char* name, const std::function<void(Bytes&)>& spoil, WiiuOpen expect) {
        Bytes im = img;
        spoil(im);
        const fs::path dir = g_root / name;
        WriteFile(dir / "game.wud", im);
        WriteFile(dir / "game.key", discKey);
        const WiiuOpenResult rr = WiiuPlain_Install(dir / "game.wud", g_root / (std::string(name) + "-game"), &keys);
        if (rr.what != expect) std::printf("  %s: %d %s\n", name, (int)rr.what, rr.message.c_str());
        const fs::path out = g_root / (std::string(name) + "-game");
        CHECK(rr.what == expect && (expect == WiiuOpen::Plain ? SameFiles(t, out) : NothingLeft(out)));
    };
    auto retoc = [&](Bytes& im, const std::function<void(Bytes&)>& change) {
        // (the test rebuilds the table it knows, changes it and encrypts it again)
        Bytes plain(0x8000, 0);
        Put32(plain, 0, 0xCCA6E67B);
        Put32(plain, 4, 0x8000);
        Put32(plain, 0x1C, 2);
        std::memcpy(plain.data() + 0x800, "SI", 2);
        plain[0x800 + 31] = 1;
        Put32(plain, 0x800 + 32, 4);
        char gm[24];
        std::snprintf(gm, sizeof gm, "GM%016llX", (unsigned long long)t.titleId);
        std::memcpy(plain.data() + 0x880, gm, 18);
        plain[0x880 + 31] = 1;
        Put32(plain, 0x880 + 32, (uint32_t)(kGmVolume / 0x8000));
        change(plain);
        uint8_t iv[16] = {};
        wiiu_test::CbcEncrypt(discKey.data(), iv, plain.data(), plain.size());
        std::memcpy(im.data() + 0x18000, plain.data(), plain.size());
    };
    discCase("disc-same", [&](Bytes& im) { retoc(im, [](Bytes&) {}); }, WiiuOpen::Plain);   // (the rebuilt table is the same)
    discCase("disc-count", [&](Bytes& im) { retoc(im, [](Bytes& p) { Put32(p, 0x1C, 241); }); }, WiiuOpen::Damaged);
    discCase("disc-block", [&](Bytes& im) { retoc(im, [](Bytes& p) { Put32(p, 4, 0x8001); }); }, WiiuOpen::Damaged);
    discCase("disc-place", [&](Bytes& im) { retoc(im, [](Bytes& p) { Put32(p, 0x880 + 32, 0xFFFFFFFF); }); }, WiiuOpen::Damaged);
    discCase("disc-nosi", [&](Bytes& im) { retoc(im, [](Bytes& p) { p[0x800] = 'X'; }); }, WiiuOpen::Damaged);
    discCase("disc-nogm", [&](Bytes& im) { retoc(im, [](Bytes& p) { p[0x880 + 5] ^= 1; }); }, WiiuOpen::Refused);
    discCase("disc-vols", [&](Bytes& im) { retoc(im, [](Bytes& p) { p[0x800 + 31] = 9; }); }, WiiuOpen::Damaged);
    discCase("disc-vh", [&](Bytes& im) { Put32(im, 0x20000, 0); }, WiiuOpen::Damaged);
    discCase("disc-vh-fst", [&](Bytes& im) { Put32(im, 0x20000 + 20, 0x7FFFFFFF); }, WiiuOpen::Damaged);
    discCase("disc-si-fst", [&](Bytes& im) { Put32(im, 0x20000 + 20, (1u << 20) + 1); }, WiiuOpen::Damaged);   // over the SI cap
    discCase("disc-vh-h3", [&](Bytes& im) { Put32(im, kGmVolume + 16, 0x100000); }, WiiuOpen::Damaged);
    discCase("disc-content", [&](Bytes& im) { im[kGmVolume + 0x8000 * 4 + 100] ^= 1; }, WiiuOpen::Damaged);
    // the H3 lists' size and offsets: past the header's own end, backwards, past the image
    discCase("disc-h3-size", [&](Bytes& im) { Put32(im, kGmVolume + 12, 16u << 20); }, WiiuOpen::Damaged);
    for (const uint32_t bad : { 0xFFFFFFFFu, 0x7FFFFFFFu, 0x1000u, 0u })
        discCase(("disc-h3-end" + std::to_string(bad)).c_str(), [&](Bytes& im) { Put32(im, kGmVolume + 64 + 12, bad); }, WiiuOpen::Damaged);

    // discs built another way: installed, or the expected answer
    auto built = [&](const std::string& name, const std::vector<const Title*>& titles, const DiscOptions& o, WiiuOpen expect,
                     const Title* same = nullptr, const NamedKeys* with = nullptr, uint64_t id = 0) {
        const fs::path dir = g_root / name, out = g_root / (name + "-game");
        WriteFile(dir / "game.wud", BuildDisc(titles, discKey, o));
        WriteFile(dir / "game.key", discKey);
        const WiiuOpenResult rr = WiiuPlain_Install(dir / "game.wud", out, with ? with : &keys, nullptr, {}, id);
        if (rr.what != expect) std::printf("  %s: %d %s\n", name.c_str(), (int)rr.what, rr.message.c_str());
        CHECK(rr.what == expect && (expect == WiiuOpen::Plain ? SameFiles(same ? *same : t, out) : NothingLeft(out)));
        fs::remove_all(dir);
        return rr;
    };
    // the H3 lists in any order: the TMD's hash finds the right one
    DiscOptions o;
    for (auto order : { DiscOptions::SameIndex, DiscOptions::Backwards, DiscOptions::Padded })
    {
        o.h3 = order;
        built("disc-h3-order" + std::to_string(order), { &t }, o, WiiuOpen::Plain);
    }
    // both readings of what follows a 0x10000 edge: in the TMD, in the ticket's key, in its title ID, in the table
    int k = 0;
    for (const size_t tikAt : { (size_t)0, (size_t)0x10000 - 0x1C0, (size_t)0x10000 - 0x1E0 })
        for (const bool chained : { false, true })
        {
            o = {};
            o.tikAt = tikAt;
            o.chained = chained;
            const std::string name = "disc-edge" + std::to_string(++k);
            built(name, { &t }, o, WiiuOpen::Plain);
            built(name + "-wrong", { &t }, o, WiiuOpen::AskKeyFile, nullptr, &wrong);   // (still told apart from a wrong value)
        }
    o = {};
    o.chainedTable = true;
    built("disc-table", { &t }, o, WiiuOpen::Plain);
    // a TMD over its limit in the SI partition, though the image holds that many bytes; too many titles
    o = {};
    o.tmdSize = (1u << 20) + 1;
    built("disc-si-tmd", { &t }, o, WiiuOpen::Damaged);
    o = {};
    o.emptyTitles = 239;
    built("disc-si-many", { &t }, o, WiiuOpen::Plain);
    o.emptyTitles = 240;
    built("disc-si-toomany", { &t }, o, WiiuOpen::Damaged);

    // The two readings differ in a signature only (the ticket's first bytes) or in a hash too (the TMD's 0xB00-0xB0F, as
    // above): a damaged game is written once, not once per reading of the signature
    static int s_writes;
    wiiu_test::g_step = [](const char* step, const fs::path&) { s_writes += std::string(step) == "write"; };
    o = {};
    o.ownSection = true;
    s_writes = 0;
    built("disc-own-section", { &t }, o, WiiuOpen::Plain);
    CHECK(s_writes == 1);
    Title hurt = t;
    hurt.raw[2][0x10000 * 17 + 0x500] ^= 1;   // (in the second H0 group)
    s_writes = 0;
    built("disc-own-section-hurt", { &hurt }, o, WiiuOpen::Damaged);
    CHECK(s_writes == 1);
    // the edge inside the last content's hash in the TMD, in one chain: the first reading writes the other content and
    // fails at this one, the second starts from an empty folder and is right
    o = {};
    o.chained = true;
    o.tmdAt = 0x20000 - 0xB80;
    s_writes = 0;
    built("disc-second-reading", { &t }, o, WiiuOpen::Plain);
    CHECK(s_writes == 2);
    wiiu_test::g_step = nullptr;
    // a TMD that belongs to another title than the ticket
    Title mixed = t;
    Put64(mixed.tmd, 0x18C, t.titleId + 1);
    built("disc-mixed", { &mixed }, {}, WiiuOpen::Refused);

    // several titles on one disc: never a silent choice, never an update as the game
    auto named = [&](const char* seed, uint64_t id, const std::string& xml) {
        Title n = MakeTitle(seed);
        n.common = t.common;
        n.titleId = id;
        for (TitleFile& f : n.files)
            if (f.path == "meta/meta.xml") f.data = Bytes(xml.begin(), xml.end());
        Build(n);
        return n;
    };
    const Title first = named("first", 0x0005000010ABCD01ull, "<menu><longname_ja type=\"string\">\xE3\x82\xB2</longname_ja><longname_en type=\"string\">Made\xC2\x85Up\nOne &amp; &lt;Only&gt;</longname_en></menu>");
    const Title second = named("second", 0x0005000010ABCD02ull, "no names here");
    const Title update = named("update", 0x0005000E10ABCD01ull, "<longname_en>Update</longname_en>");
    const Title addOn = named("add-on", 0x0005000C10ABCD01ull, "<longname_en>Add-on</longname_en>");
    const Title demo = named("demo", 0x0005000210ABCD01ull, "<longname_en>Demo</longname_en>");
    o = {};
    r = built("discs-two", { &first, &second, &update }, o, WiiuOpen::AskTitle);
    CHECK(r.titles.size() == 2 && r.titles[0].id == first.titleId && r.titles[0].name == "Made Up One & <Only>" &&
          r.titles[1].id == second.titleId && r.titles[1].name.empty() && r.message == "This disc image holds more than one game. Choose one.");
    built("discs-two-1", { &first, &second, &update }, o, WiiuOpen::Plain, &first, nullptr, first.titleId);
    built("discs-two-2", { &first, &second, &update }, o, WiiuOpen::Plain, &second, nullptr, second.titleId);
    r = built("discs-two-other", { &first, &second, &update }, o, WiiuOpen::AskTitle, nullptr, nullptr, update.titleId);
    CHECK(r.titles.size() == 2 && r.message.find("isn't on this disc") != std::string::npos);
    built("discs-two-wrong", { &first, &second }, o, WiiuOpen::AskKeyFile, nullptr, &wrong);
    built("discs-update-first", { &update, &addOn, &second }, o, WiiuOpen::Plain, &second);
    built("discs-update-only", { &update, &addOn }, o, WiiuOpen::Refused);
    built("discs-update-chosen", { &update }, o, WiiuOpen::Refused, nullptr, nullptr, update.titleId);
    built("discs-demo", { &demo }, o, WiiuOpen::Plain, &demo);
    r = built("discs-one-other", { &first }, o, WiiuOpen::AskTitle, nullptr, nullptr, second.titleId);
    CHECK(r.titles.size() == 1);
}
#endif

// The stored key file (wiiu_plain_key.cpp): the row, the check at saving, and the prompt the hub knows
static void TestStoredKeyFile()
{
    const PlayerKeyInfo& info = PlayerKey_Info(PlayerKey::WiiU);
    CHECK((int)PlayerKey::WiiU == 6 && std::string(info.file) == "wiiu.key" && std::string(info.console) == "Wii U" && !info.copy);
    CHECK(PlayerKey_Named(PlayerKey::WiiU) && PlayerKey_FileOnly(PlayerKey::WiiU));
    PlayerKey_SetFolder(g_root / "stored");
    const fs::path out = g_root / "stored-game";
    // a decrypted game: no key file, in every build
    WiiuOpenResult r = WiiuPlain_InstallWithKeyFile(g_root / "plain", out);
    CHECK(r.what == WiiuOpen::Plain && r.folder == g_root / "plain" && !fs::exists(out));
    PlayerKey which = PlayerKey::Wii;
#if RECOMP_PLAYER_KEYS
    const Title t = MakeTitle("stored");
    WriteNus(t, g_root / "stored-nus");
    r = WiiuPlain_InstallWithKeyFile(g_root / "stored-nus", out);
    CHECK(r.what == WiiuOpen::AskKeyFile && r.message == "This Wii U game is encrypted: the Wii U key file is needed." && NothingLeft(out));
    CHECK(PlayerKey_IsMissingError(r.message, &which) && which == PlayerKey::WiiU);
    KeyBytes kb;
    std::string error;
    CHECK(PlayerKey_Parse(PlayerKey::WiiU, "wiiu_common = 0011\n", kb) && !PlayerKey_Save(PlayerKey::WiiU, kb, error));
    CHECK(error == "The value wiiu_common has 4 hex digits; it needs 32." && !PlayerKey_Have(PlayerKey::WiiU));
    const auto stored = [&](const Bytes& common) {
        std::string text = "psp_other = 00\nwiiu_common = ";
        for (uint8_t b : common) { text += HexDigit(b >> 4); text += HexDigit(b); }
        return PlayerKey_Parse(PlayerKey::WiiU, text, kb) && PlayerKey_Save(PlayerKey::WiiU, kb, error);
    };
    CHECK(stored(MadeUp("another common", 16)));
    r = WiiuPlain_InstallWithKeyFile(g_root / "stored-nus", out);
    CHECK(r.what == WiiuOpen::AskKeyFile && !PlayerKey_IsMissingError(r.message) && NothingLeft(out));
    CHECK(stored(t.common));
    const Bytes file = ReadFile(PlayerKey_Path(PlayerKey::WiiU));
    CHECK(std::string(file.begin(), file.end()).rfind("wiiu_common = ", 0) == 0 && file.size() == 14 + 32 + 1);   // (only its own line)
    r = WiiuPlain_InstallWithKeyFile(g_root / "stored-nus", out);
    CHECK(r.what == WiiuOpen::Plain && SameFiles(t, out));
#else
    r = WiiuPlain_InstallWithKeyFile(g_root / "detect" / "nus", out);
    CHECK(r.what == WiiuOpen::NotSupported && r.message == PlayerKey_NeededError(PlayerKey::WiiU, "This Wii U game"));
    CHECK(!PlayerKey_IsMissingError(r.message, &which) && !fs::exists(out) && !fs::exists(g_root / "stored-game.part"));
#endif
}

int main(int argc, char** argv)
{
    const bool own = argc < 2;
    g_root = own ? fs::temp_directory_path() / ("recomparch_wiiu_key_test_" + std::to_string(std::random_device{}())) : fs::path(argv[1]);
    std::error_code ec;
    fs::remove_all(g_root, ec);
    fs::create_directories(g_root);
    TestPlainAndDetect();
    TestDiscKeyFiles();
#if RECOMP_PLAYER_KEYS
    TestKnownAnswers();
    TestNus();
    TestNusDamage();
    TestNamesAndLimits();
    TestDisc();
#endif
    TestStoredKeyFile();   // (after TestPlainAndDetect: it uses its folders)
    if (own) fs::remove_all(g_root, ec);
    if (g_failed) std::printf("%d of %d checks FAILED\n", g_failed, g_checks);
    else std::printf("OK (wiiu key test%s, %d checks)\n", RECOMP_PLAYER_KEYS ? "" : ", without player keys", g_checks);
    return g_failed ? 1 : 0;
}
