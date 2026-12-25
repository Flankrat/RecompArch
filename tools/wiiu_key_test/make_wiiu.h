// SPDX-License-Identifier: GPL-3.0-or-later
// Made-up Wii U titles and disc images, and the encrypter for them (made-up values only)
// Used by this folder's test and by tools/locked_test. The including file defines CHECK.
#pragma once
#include "wiiu_plain.h"

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iterator>
#include <map>
#include <string>
#include <vector>

namespace fs = std::filesystem;
using Bytes = std::vector<uint8_t>;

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
