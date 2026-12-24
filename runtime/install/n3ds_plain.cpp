// SPDX-License-Identifier: GPL-3.0-or-later
// The 3DS key module (n3ds_plain.h, N3DS-KEYS-DESIGN.md). Written by us from public descriptions of the file formats
// (NCCH, NCSD, CIA, ticket, TMD, seeddb.bin) and of the console's key slots; no code or value from an emulator. The
// player's file gives every value; nothing here is a key.
#include "n3ds_plain.h"
#include "../n3ds/loader/sha256.h"
#if RECOMP_PLAYER_KEYS
#include "n3ds_crypto.h"
#endif

#include <algorithm>
#include <cstring>
#include <fstream>
#include <functional>
#include <memory>

namespace fs = std::filesystem;

namespace
{
// The names of the player's key file (the names 3DS key files already use; no value). Each is 16 bytes.
constexpr const char* kGenerator = "generator";      // the key scrambler's constant
constexpr const char* kSlot2C = "slot0x2CKeyX";      // every encrypted game: extended header, ExeFS header (and all of
                                                     // an original-method game)
constexpr const char* kSlot25 = "slot0x25KeyX";      // games of the 7.x method: code and RomFS
constexpr const char* kSlot18 = "slot0x18KeyX";      // New 3DS games of the 9.3 method
constexpr const char* kSlot1B = "slot0x1BKeyX";      // New 3DS games of the 9.6 method
constexpr const char* kSlot3D = "slot0x3DKeyX";      // packages (.cia): the ticket's title key ...
constexpr const char* kCommon[6] = { "common0", "common1", "common2", "common3", "common4", "common5" };   // ... with this
                                                     // key Y, chosen by the ticket's common key index

[[maybe_unused]] uint16_t U16(const uint8_t* p) { return (uint16_t)(p[0] | p[1] << 8); }
uint32_t U32(const uint8_t* p) { return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; }
uint64_t U64(const uint8_t* p) { return (uint64_t)U32(p) | (uint64_t)U32(p + 4) << 32; }
[[maybe_unused]] uint16_t BE16(const uint8_t* p) { return (uint16_t)(p[0] << 8 | p[1]); }
[[maybe_unused]] uint32_t BE32(const uint8_t* p) { return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3]; }
[[maybe_unused]] uint64_t BE64(const uint8_t* p) { return (uint64_t)BE32(p) << 32 | BE32(p + 4); }

// A window [at, at + size) of another source
class [[maybe_unused]] SubSource final : public n3ds::ByteSource
{
public:
    SubSource(n3ds::ByteSource& in, uint64_t at, uint64_t size) : m_in(in), m_at(at), m_size(size) {}
    uint64_t Size() const override { return m_size; }
    bool Read(uint64_t offset, void* to, size_t size) override
    {
        if (offset > m_size || size > m_size - offset) return false;
        return m_in.Read(m_at + offset, to, size);
    }

private:
    n3ds::ByteSource& m_in;
    uint64_t m_at, m_size;
};

[[maybe_unused]] constexpr size_t kChunk = 1 << 20;   // read and written in pieces of this size

// The key file's check before it is saved (player_key.h PlayerKey_SetValueCheck): every value it holds is 16 bytes
bool CheckValues(const NamedKeys& values, std::string& error)
{
    for (const auto& [name, size] : N3dsPlain_KeyNames())
        if (!PlayerKey_CheckNamedSize(values, name, size, error)) return false;
    return true;
}
[[maybe_unused]] const bool s_checkSet = (PlayerKey_SetValueCheck(PlayerKey::N3ds, CheckValues), true);
}   // namespace

std::vector<std::pair<std::string, size_t>> N3dsPlain_KeyNames()
{
    std::vector<std::pair<std::string, size_t>> v;
    for (const char* n : { kGenerator, kSlot2C, kSlot25, kSlot18, kSlot1B, kSlot3D }) v.emplace_back(n, 16);
    for (const char* n : kCommon) v.emplace_back(n, 16);
    return v;
}

bool N3dsPlain_ParseSeedDb(const std::vector<uint8_t>& b, N3dsSeeds& seeds)
{
    if (b.size() < 16 || b.size() > (1u << 20)) return false;
    const uint32_t count = U32(b.data());
    if (count > (b.size() - 16) / 32) return false;   // (the entries must fit the file)
    for (uint32_t i = 0; i < count; i++)
    {
        const uint8_t* e = b.data() + 16 + 32 * (size_t)i;
        std::array<uint8_t, 16> seed;
        std::memcpy(seed.data(), e + 8, 16);
        seeds.emplace(U64(e), seed);   // (an entry already there is kept)
        PlayerKey_Wipe(seed.data(), 16);
    }
    return true;
}

bool N3dsPlain_ReadSeedDb(const fs::path& file, N3dsSeeds& seeds)
{
    std::error_code ec;
    if (!fs::is_regular_file(file, ec) || fs::is_symlink(file, ec)) return false;
    const uintmax_t size = fs::file_size(file, ec);
    if (ec || size < 16 || size > (1u << 20)) return false;
    std::ifstream f;
    f.rdbuf()->pubsetbuf(nullptr, 0);   // (no buffer of its own, where a copy of the seeds would stay)
    f.open(file, std::ios::binary);
    std::vector<uint8_t> b((size_t)size);
    if (!f.read((char*)b.data(), (std::streamsize)b.size())) return false;
    const bool ok = N3dsPlain_ParseSeedDb(b, seeds);
    PlayerKey_Wipe(b.data(), b.size());
    return ok;
}

void N3dsPlain_WipeSeeds(N3dsSeeds& seeds)
{
    for (auto& [id, seed] : seeds) PlayerKey_Wipe(seed.data(), seed.size());
    seeds.clear();
}

// (a decrypted game file, or a package of one, never needs the key file)
static constexpr const char* kDecryptedCopy = " A decrypted copy of the game works too.";

std::string N3dsPlain_DecryptMessage(N3dsDecrypt result, const std::vector<std::string>& missing)
{
    std::string names;
    for (const std::string& n : missing) names += (names.empty() ? "" : ", ") + n;
    switch (result)
    {
    case N3dsDecrypt::MissingValues:
        return (missing.size() == 1 ? "Your 3DS key file lacks a value this game needs: "
                                    : "Your 3DS key file lacks values this game needs: ") + names + "." + kDecryptedCopy;
    case N3dsDecrypt::WrongValues:
        return "These values don't open this game: " + names + ". One of them is wrong, or the game's file is damaged.";
    case N3dsDecrypt::NeedsSeed:
        return "This 3DS game also needs its seed: a seeddb.bin that holds it, in the keys folder or beside the game.";
    case N3dsDecrypt::Damaged: return "This 3DS game file is damaged.";
    case N3dsDecrypt::NotSupported: return "This 3DS file is encrypted, which this version of the program doesn't read.";
    case N3dsDecrypt::NotAGame: return "This 3DS file holds no game that can be run, only data (a manual or an add-on).";
    case N3dsDecrypt::ReadFailed: return "The game's file couldn't be read to its end.";
    case N3dsDecrypt::WriteFailed: return "The readable copy of the game couldn't be written.";
    default: return "";
    }
}

namespace
{
// The NCCH's bytes [0, size) to out, the first 0x200 from header (if given), the rest through decrypt (if given: it gets
// each piece with its place in the NCCH)
N3dsDecrypt WriteAll(n3ds::ByteSource& in, const uint8_t* header, uint64_t size, N3dsSink& out,
                     const std::function<void(uint64_t, uint8_t*, size_t)>& decrypt = {})
{
    if (!out.Begin(size)) return N3dsDecrypt::WriteFailed;
    if (header && !out.Write(header, 0x200)) return N3dsDecrypt::WriteFailed;
    std::vector<uint8_t> b;
    for (uint64_t pos = header ? 0x200 : 0; pos < size;)
    {
        const size_t take = (size_t)std::min<uint64_t>(size - pos, kChunk);
        b.resize(take);
        if (!in.Read(pos, b.data(), take)) return N3dsDecrypt::ReadFailed;
        if (decrypt) decrypt(pos, b.data(), take);
        if (!out.Write(b.data(), take)) return N3dsDecrypt::WriteFailed;
        pos += take;
    }
    return N3dsDecrypt::Ok;
}

// The size of a ticket's or TMD's signature part (type, signature, padding), 0 for an unknown type
uint64_t SignatureSize(uint32_t type)
{
    switch (type)
    {
    case 0x10000: case 0x10003: return 4 + 0x200 + 0x3C;   // RSA-4096
    case 0x10001: case 0x10004: return 4 + 0x100 + 0x3C;   // RSA-2048
    case 0x10002: case 0x10005: return 4 + 0x3C + 0x40;    // ECDSA
    default: return 0;
    }
}
uint64_t Align64(uint64_t x) { return (x + 63) & ~(uint64_t)63; }

bool ReadPart(n3ds::ByteSource& in, uint64_t at, uint64_t size, uint64_t limit, std::vector<uint8_t>& out)
{
    if (size > limit || at > in.Size() || size > in.Size() - at) return false;
    out.resize((size_t)size);
    return in.Read(at, out.data(), out.size());
}

// A package's main content (index 0), and what its ticket says about the key it is encrypted with
struct CiaContent
{
    uint64_t at = 0, size = 0;   // in the package's file
    bool encrypted = false;
    unsigned commonIndex = 0;
    uint8_t titleKey[16] = {}, titleId[8] = {};   // (the title key as the ticket holds it: encrypted)
};
bool FindCiaContent(n3ds::ByteSource& in, CiaContent& c)
{
    std::vector<uint8_t> head, ticket, tmd;
    if (!ReadPart(in, 0, 0x2020, 0x2020, head) || U32(head.data()) != 0x2020) return false;
    const uint64_t certs = Align64(0x2020), tik = certs + Align64(U32(&head[8])), tmdAt = tik + Align64(U32(&head[0xC]));
    const uint64_t contentsAt = tmdAt + Align64(U32(&head[0x10])), contents = U64(&head[0x18]);
    if (contentsAt > in.Size() || contents > in.Size() - contentsAt) return false;
    if (!ReadPart(in, tmdAt, U32(&head[0x10]), 4 << 20, tmd)) return false;

    // The TMD: the contents, in their order in the package (only those its index bitmap says are there)
    if (tmd.size() < 4) return false;
    const uint64_t ms = SignatureSize(BE32(tmd.data()));
    if (!ms || tmd.size() < ms + 0xC4 + 0x900) return false;
    const uint32_t count = BE16(tmd.data() + ms + 0x9E);
    const uint64_t records = ms + 0xC4 + 0x900;
    if (count == 0 || (tmd.size() - records) / 0x30 < count) return false;
    uint64_t pos = 0;
    bool found = false;
    uint16_t type = 0;
    for (uint32_t i = 0; i < count; i++)
    {
        const uint8_t* r = tmd.data() + records + 0x30 * (size_t)i;
        const uint16_t index = BE16(r + 4);
        const uint64_t sz = BE64(r + 8);
        if (!(head[0x20 + index / 8] & (0x80 >> (index % 8)))) continue;   // not in this package
        if (sz > contents - pos) return false;
        if (index == 0 && !found)
        {
            found = true;
            c.at = contentsAt + pos;
            c.size = sz;
            type = BE16(r + 6);
        }
        pos += sz;
    }
    if (!found) return false;   // no main content

    // A content that starts as an NCCH does is readable, whatever its record says (a decrypted copy may keep the mark)
    uint8_t magic[4];
    const bool readable = c.size >= 0x200 && in.Read(c.at + 0x100, magic, 4) && std::memcmp(magic, "NCCH", 4) == 0;
    c.encrypted = (type & 1) && !readable;
    if (!c.encrypted) return true;   // (its ticket doesn't matter)

    // The ticket: title key (encrypted), title ID, which common key
    if (!ReadPart(in, tik, U32(&head[0xC]), 1 << 20, ticket) || ticket.size() < 4) return false;
    const uint64_t ts = SignatureSize(BE32(ticket.data()));
    if (!ts || ticket.size() < ts + 0xB2) return false;
    const uint8_t* td = ticket.data() + ts;
    c.commonIndex = td[0xB1];
    if (c.commonIndex >= 6) return false;
    std::memcpy(c.titleKey, td + 0x7F, 16);
    std::memcpy(c.titleId, td + 0x9C, 8);
    return true;
}
}   // namespace

bool N3dsPlain_IsEncrypted(n3ds::ByteSource& file)
{
    n3ds::Program p, inside;
    const n3ds::LoadStatus s = n3ds::Load(file, p).status;
    if (s != n3ds::LoadStatus::Package) return s == n3ds::LoadStatus::Encrypted;
    CiaContent c;
    if (!FindCiaContent(file, c)) return false;   // (damaged)
    if (c.encrypted) return true;
    SubSource content(file, c.at, c.size);
    return n3ds::Load(content, inside).status == n3ds::LoadStatus::Encrypted;
}

#if RECOMP_PLAYER_KEYS
namespace
{
using n3ds_crypto::Aes128;

// A value of the key file, 16 bytes (a value of another size counts as missing, and is named)
const uint8_t* Value(const NamedKeys& keys, const char* name, std::vector<std::string>& missing)
{
    auto it = keys.find(name);
    if (it != keys.end() && it->second.size() == 16) return it->second.data();
    if (std::find(missing.begin(), missing.end(), name) == missing.end()) missing.push_back(name);
    return nullptr;
}

// A package's encrypted content, read as plain (AES-CBC: each block needs only itself and the one before it)
class CbcSource final : public n3ds::ByteSource
{
public:
    CbcSource(n3ds::ByteSource& in, uint64_t at, uint64_t size, const uint8_t key[16], const uint8_t iv[16])
        : m_in(in), m_at(at), m_size(size), m_aes(key)
    {
        std::memcpy(m_iv, iv, 16);
    }
    uint64_t Size() const override { return m_size; }
    bool Read(uint64_t offset, void* to, size_t size) override
    {
        if (offset > m_size || size > m_size - offset) return false;
        if (size == 0) return true;
        const uint64_t first = offset & ~(uint64_t)15, last = (offset + size + 15) & ~(uint64_t)15;
        if (last > m_size) return false;   // (m_size is a multiple of 16: never)
        uint8_t iv[16];
        if (first == 0) std::memcpy(iv, m_iv, 16);
        else if (!m_in.Read(m_at + first - 16, iv, 16)) return false;
        std::vector<uint8_t> b((size_t)(last - first));
        if (!m_in.Read(m_at + first, b.data(), b.size())) return false;
        n3ds_crypto::CbcDecrypt(m_aes, iv, b.data(), b.size());
        std::memcpy(to, b.data() + (offset - first), size);
        n3ds_crypto::Wipe(b.data(), b.size());
        return true;
    }

private:
    n3ds::ByteSource& m_in;
    uint64_t m_at, m_size;
    Aes128 m_aes;
    uint8_t m_iv[16];
};

// One stretch of the NCCH and how it is decrypted: the key, the section's first counter and where its stream starts
struct Region
{
    uint64_t start, end;
    const Aes128* aes;
    uint8_t ctr[16];
    uint64_t base;
};
// Decrypts b, which holds the NCCH's bytes [pos, pos + size), where regions say
void Apply(const std::vector<Region>& regions, uint64_t pos, uint8_t* b, size_t size)
{
    for (const Region& r : regions)
    {
        const uint64_t from = std::max(pos, r.start), to = std::min(pos + size, r.end);
        if (from >= to) continue;
        n3ds_crypto::CtrXor(*r.aes, r.ctr, from - r.base, b + (from - pos), (size_t)(to - from));
    }
}
// Reads [pos, pos + size) of the NCCH decrypted, a piece at a time, into the hash (false: outside the file)
bool HashRange(n3ds::ByteSource& in, const std::vector<Region>& regions, uint64_t pos, uint64_t size, n3ds::Sha256& hash)
{
    std::vector<uint8_t> b;
    while (size)
    {
        const size_t take = (size_t)std::min<uint64_t>(size, kChunk);
        b.resize(take);
        if (!in.Read(pos, b.data(), take)) return false;
        Apply(regions, pos, b.data(), take);
        hash.Add(b.data(), take);
        pos += take;
        size -= take;
    }
    n3ds_crypto::Wipe(b.data(), b.size());
    return true;
}
bool RangeMatches(n3ds::ByteSource& in, const std::vector<Region>& regions, uint64_t pos, uint64_t size, const uint8_t* want)
{
    n3ds::Sha256 h;
    if (!HashRange(in, regions, pos, size, h)) return false;
    const n3ds::Sha256::Digest d = h.Finish();
    return std::memcmp(d.data(), want, 32) == 0;
}

struct Range
{
    uint64_t off, size;
    uint64_t end() const { return off + size; }
};
bool Overlap(const Range& a, const Range& b) { return a.size && b.size && a.off < b.end() && b.off < a.end(); }
}   // namespace

N3dsDecrypt N3dsPlain_DecryptNcch(n3ds::ByteSource& src, uint64_t offset, uint64_t size, const NamedKeys& keys,
                                  const N3dsSeeds& seeds, N3dsSink& out, std::vector<std::string>& missing)
{
    missing.clear();
    if (offset > src.Size() || size > src.Size() - offset || size < 0x200) return N3dsDecrypt::Damaged;
    SubSource in(src, offset, size);
    uint8_t h[0x200];
    if (!in.Read(0, h, sizeof h) || std::memcmp(h + 0x100, "NCCH", 4) != 0) return N3dsDecrypt::Damaged;
    uint8_t* flags = h + 0x188;
    if (flags[6] > 8) return N3dsDecrypt::Damaged;
    const uint64_t unit = 0x200ull << flags[6];
    const uint64_t ncch = U32(h + 0x104) * unit;   // (at most 2^32 * 2^17: no overflow, here or below)
    if (ncch < 0x200 || ncch > size) return N3dsDecrypt::Damaged;
    if (flags[7] & 4) return N3dsDecrypt::AlreadyPlain;

    // Its parts, each inside the NCCH, after its header, none over another
    const uint32_t exheaderSize = U32(h + 0x180);
    if (exheaderSize != 0 && exheaderSize != 0x400) return N3dsDecrypt::Damaged;
    const Range exheader = { 0x200, exheaderSize ? 0x800u : 0u };
    const Range exefs = { U32(h + 0x1A0) * unit, U32(h + 0x1A4) * unit }, romfs = { U32(h + 0x1B0) * unit, U32(h + 0x1B4) * unit };
    const uint64_t exefsHashed = U32(h + 0x1A8) * unit, romfsHashed = U32(h + 0x1B8) * unit;
    for (const Range* r : { &exheader, &exefs, &romfs })
        if (r->size && (r->off < 0x200 || r->end() > ncch)) return N3dsDecrypt::Damaged;
    if (Overlap(exheader, exefs) || Overlap(exheader, romfs) || Overlap(exefs, romfs)) return N3dsDecrypt::Damaged;
    if ((exefs.size && exefs.size < 0x200) || exefsHashed > exefs.size || romfsHashed > romfs.size) return N3dsDecrypt::Damaged;
    const uint16_t version = U16(h + 0x112);
    if (version > 2) return N3dsDecrypt::Damaged;
    const char* secondName;
    switch (flags[3])
    {
    case 0x00: secondName = kSlot2C; break;
    case 0x01: secondName = kSlot25; break;
    case 0x0A: secondName = kSlot18; break;
    case 0x0B: secondName = kSlot1B; break;
    default: return N3dsDecrypt::Damaged;
    }
    const bool fixed = flags[7] & 1, seeded = flags[7] & 0x20;
    const uint64_t programId = U64(h + 0x118);

    // The two normal keys: the first for the extended header, the ExeFS header, icon and banner, the second for the ExeFS's
    // other files (the code first of all) and the RomFS
    uint8_t key1[16] = {}, key2[16] = {};
    std::vector<std::string> names;   // what the keys were made of, to name if they don't open it
    if (fixed)
    {
        // the all-zero key; a system title's fixed key is another, which this program doesn't take
        if ((programId >> 32) & 0x10) return N3dsDecrypt::NotSupported;
    }
    else
    {
        const uint8_t* c = Value(keys, kGenerator, missing);
        const uint8_t* x1 = Value(keys, kSlot2C, missing);
        const uint8_t* x2 = Value(keys, secondName, missing);
        if (!missing.empty()) return N3dsDecrypt::MissingValues;
        uint8_t y2[16];
        std::memcpy(y2, h, 16);   // key Y: the first 16 bytes of the header's signature
        if (seeded)
        {
            // the game's seed: the one whose hash with the title ID is the header's check value
            auto it = seeds.find(programId);
            if (it == seeds.end()) return N3dsDecrypt::NeedsSeed;
            uint8_t check[24];
            std::memcpy(check, it->second.data(), 16);
            for (int i = 0; i < 8; i++) check[16 + i] = (uint8_t)(programId >> (8 * i));
            const n3ds::Sha256::Digest d = n3ds::Sha256::Of(check, sizeof check);
            n3ds_crypto::Wipe(check, sizeof check);
            if (std::memcmp(d.data(), h + 0x114, 4) != 0) return N3dsDecrypt::NeedsSeed;
            uint8_t both[32];
            std::memcpy(both, h, 16);
            std::memcpy(both + 16, it->second.data(), 16);
            n3ds::Sha256::Digest y = n3ds::Sha256::Of(both, sizeof both);
            n3ds_crypto::Wipe(both, sizeof both);
            std::memcpy(y2, y.data(), 16);
            n3ds_crypto::Wipe(y.data(), y.size());
        }
        n3ds_crypto::Scramble(x1, h, c, key1);
        n3ds_crypto::Scramble(x2, y2, c, key2);
        n3ds_crypto::Wipe(y2, sizeof y2);
        names = { kGenerator, kSlot2C };
        if (secondName != kSlot2C) names.push_back(secondName);
    }
    Aes128 aes1(key1), aes2(key2);
    n3ds_crypto::Wipe(key1, sizeof key1);
    n3ds_crypto::Wipe(key2, sizeof key2);
    // what didn't open: the first key's names, or all of them
    const std::vector<std::string> first(names.begin(), names.begin() + std::min<size_t>(names.size(), 2));
    const auto wrong = [&](const std::vector<std::string>& which) {
        if (which.empty()) return N3dsDecrypt::Damaged;   // (the all-zero key: no value of the player's to blame)
        missing = which;
        return N3dsDecrypt::WrongValues;
    };

    // The counters: partition ID backwards, then the part's number (versions 0 and 2), or the partition ID as stored and
    // the part's offset (version 1)
    const auto counter = [&](uint8_t type, uint64_t at, uint8_t ctr[16]) {
        std::memset(ctr, 0, 16);
        if (version == 1)
        {
            std::memcpy(ctr, h + 0x108, 8);
            for (int i = 0; i < 4; i++) ctr[12 + i] = (uint8_t)(at >> (24 - 8 * i));
        }
        else
        {
            for (int i = 0; i < 8; i++) ctr[i] = h[0x108 + 7 - i];
            ctr[8] = type;
        }
    };
    if (version == 1 && (exefs.off > 0xFFFFFFFFu || romfs.off > 0xFFFFFFFFu)) return N3dsDecrypt::Damaged;
    std::vector<Region> regions;
    const auto add = [&](uint64_t start, uint64_t end, const Aes128& aes, uint8_t type, uint64_t base) {
        if (start >= end) return;
        Region r = { start, end, &aes, {}, base };
        counter(type, base, r.ctr);
        regions.push_back(r);
    };
    add(exheader.off, exheader.end(), aes1, 1, exheader.off);
    if (exheader.size && !RangeMatches(in, regions, 0x200, 0x400, h + 0x160)) return wrong(first);   // (first: the cheapest check)

    // The ExeFS header first (the first key), then its files: icon and banner with the first key, the others with the second
    std::vector<uint8_t> exefsHeader(0x200);
    struct File
    {
        Range at;
        const uint8_t* hash;
        bool second;   // which key
    };
    std::vector<File> files;
    if (exefs.size)
    {
        if (!in.Read(exefs.off, exefsHeader.data(), 0x200)) return N3dsDecrypt::Damaged;
        uint8_t ctr[16];
        counter(2, exefs.off, ctr);
        n3ds_crypto::CtrXor(aes1, ctr, 0, exefsHeader.data(), 0x200);
        if (exefsHashed && exefsHashed <= 0x200)   // (the usual: the hash covers the header alone; checked before it is read)
        {
            const n3ds::Sha256::Digest d = n3ds::Sha256::Of(exefsHeader.data(), (size_t)exefsHashed);
            if (std::memcmp(d.data(), h + 0x1C0, 32) != 0) return wrong(first);
        }
        for (int i = 0; i < 10; i++)
        {
            const uint8_t* e = exefsHeader.data() + 0x10 * i;
            const uint32_t off = U32(e + 8), sz = U32(e + 12);
            if (sz == 0) continue;
            if (0x200ull + off + sz > exefs.size) return wrong(first);   // (the first key didn't open it, or it is damaged)
            const bool firstKey = std::memcmp(e, "icon\0\0\0", 8) == 0 || std::memcmp(e, "banner\0", 8) == 0;
            files.push_back({ { exefs.off + 0x200 + off, sz }, exefsHeader.data() + 0x1E0 - 0x20 * i, !firstKey });
        }
        // the stretches of the second key's files, around them the first key
        uint64_t pos = exefs.off;
        std::vector<File> second;
        for (const File& f : files)
            if (f.second) second.push_back(f);
        std::sort(second.begin(), second.end(), [](const File& a, const File& b) { return a.at.off < b.at.off; });
        for (const File& f : second)
        {
            for (const File& g : files)
                if (!g.second && Overlap(f.at, g.at)) return N3dsDecrypt::Damaged;   // a file both ways: no file is
            if (f.at.off < pos) return N3dsDecrypt::Damaged;                          // (two of them over each other)
            add(pos, f.at.off, aes1, 2, exefs.off);
            add(f.at.off, f.at.end(), aes2, 2, exefs.off);
            pos = f.at.end();
        }
        add(pos, exefs.end(), aes1, 2, exefs.off);
    }
    add(romfs.off, romfs.end(), aes2, 3, romfs.off);

    // The game is the check: every hash of the readable contents must match. First what the first key opens, then the rest.
    if (exheader.size && !RangeMatches(in, regions, 0x200, 0x400, h + 0x160)) return wrong(first);
    if (exefs.size && exefsHashed && !RangeMatches(in, regions, exefs.off, exefsHashed, h + 0x1C0)) return wrong(first);
    for (const File& f : files)
        if (!RangeMatches(in, regions, f.at.off, f.at.size, f.hash)) return wrong(f.second ? names : first);
    if (romfs.size && romfsHashed && !RangeMatches(in, regions, romfs.off, romfsHashed, h + 0x1E0)) return wrong(names);

    // Readable: marked so (no crypto method, no fixed key, no seed), then written out
    flags[3] = 0;
    flags[7] = (uint8_t)((flags[7] & ~0x21) | 0x04);
    return WriteAll(in, h, ncch, out, [&](uint64_t pos, uint8_t* b, size_t n) { Apply(regions, pos, b, n); });
}

#else   // a program without player keys: nothing is decrypted

N3dsDecrypt N3dsPlain_DecryptNcch(n3ds::ByteSource&, uint64_t, uint64_t, const NamedKeys&, const N3dsSeeds&, N3dsSink&,
                                  std::vector<std::string>& missing)
{
    missing.clear();
    return N3dsDecrypt::NotSupported;
}
#endif

namespace
{
// (in every build: a package whose game is readable already needs no key)
N3dsDecrypt DecryptCia(n3ds::ByteSource& in, const NamedKeys& keys, const N3dsSeeds& seeds, N3dsSink& out,
                       std::vector<std::string>& missing)
{
    CiaContent c;
    if (!FindCiaContent(in, c)) return N3dsDecrypt::Damaged;
    std::unique_ptr<n3ds::ByteSource> content;
    if (!c.encrypted)
        content = std::make_unique<SubSource>(in, c.at, c.size);
    else
    {
#if RECOMP_PLAYER_KEYS
        // the title key: with the common key (slot 0x3D's key X, this index's key Y), CBC with the title ID as IV
        const uint8_t* g = Value(keys, kGenerator, missing);
        const uint8_t* x = Value(keys, kSlot3D, missing);
        const uint8_t* y = Value(keys, kCommon[c.commonIndex], missing);
        if (!missing.empty()) return N3dsDecrypt::MissingValues;
        if (c.size % 16) return N3dsDecrypt::Damaged;
        uint8_t common[16], iv[16] = {};
        n3ds_crypto::Scramble(x, y, g, common);
        std::memcpy(iv, c.titleId, 8);
        {
            Aes128 aes(common);
            n3ds_crypto::CbcDecrypt(aes, iv, c.titleKey, 16);
        }
        const uint8_t civ[16] = {};   // the content's index (0) as the IV
        content = std::make_unique<CbcSource>(in, c.at, c.size, c.titleKey, civ);
        n3ds_crypto::Wipe(common, sizeof common);
        n3ds_crypto::Wipe(c.titleKey, sizeof c.titleKey);
        uint8_t magic[0x104];
        if (c.size < 0x200 || !content->Read(0, magic, sizeof magic) || std::memcmp(magic + 0x100, "NCCH", 4) != 0)
        {
            missing = { kGenerator, kSlot3D, kCommon[c.commonIndex] };
            return N3dsDecrypt::WrongValues;
        }
#else
        return N3dsDecrypt::NotSupported;
#endif
    }
    // A game the loader reads is written as it is (the loader doesn't take packages); only one it calls encrypted needs values
    n3ds::Program program;
    const n3ds::LoadResult loaded = n3ds::Load(*content, program);
    if (loaded)
    {
        uint8_t h[0x200];
        if (!content->Read(0, h, sizeof h) || h[0x188 + 6] > 8) return N3dsDecrypt::Damaged;
        const uint64_t ncch = U32(h + 0x104) * (0x200ull << h[0x188 + 6]);
        if (ncch < 0x200 || ncch > c.size) return N3dsDecrypt::Damaged;
        return WriteAll(*content, nullptr, ncch, out);
    }
    if (loaded.status == n3ds::LoadStatus::NoProgram) return N3dsDecrypt::NotAGame;
    if (loaded.status != n3ds::LoadStatus::Encrypted) return N3dsDecrypt::Damaged;
    return N3dsPlain_DecryptNcch(*content, 0, c.size, keys, seeds, out, missing);
}
}   // namespace

N3dsDecrypt N3dsPlain_DecryptFile(n3ds::ByteSource& in, const NamedKeys& keys, const N3dsSeeds& seeds, N3dsSink& out,
                                  std::vector<std::string>& missing)
{
    missing.clear();
    uint8_t h[0x200];
    if (in.Size() < 0x200 || !in.Read(0, h, sizeof h)) return N3dsDecrypt::Damaged;
    if (std::memcmp(h + 0x100, "NCCH", 4) == 0) return N3dsPlain_DecryptNcch(in, 0, in.Size(), keys, seeds, out, missing);
    if (std::memcmp(h + 0x100, "NCSD", 4) == 0)
    {
        // a card image: only the first partition, the game (the others are never opened)
        if (h[0x18E] > 8) return N3dsDecrypt::Damaged;
        const uint64_t unit = 0x200ull << h[0x18E];
        return N3dsPlain_DecryptNcch(in, U32(h + 0x120) * unit, U32(h + 0x124) * unit, keys, seeds, out, missing);
    }
    if (U32(h) == 0x2020) return DecryptCia(in, keys, seeds, out, missing);
    return N3dsDecrypt::Damaged;
}

namespace
{
// The end of the half-written file's name: one only this program uses, so a player's own "game.cxi.part" is never touched
constexpr const char* kPartName = ".recomparch-part";

// The file is only made when there is something to write, and taken away again unless Keep is called (after an error too)
class FileSink final : public N3dsSink
{
public:
    FileSink(const fs::path& p, std::atomic<uint64_t>* done, const std::atomic<bool>* cancel) : m_path(p), m_done(done), m_cancel(cancel) {}
    ~FileSink() override
    {
        Close();
        std::error_code ec;
        if (m_made) fs::remove(m_path, ec);
    }
    bool Begin(uint64_t size) override
    {
        std::error_code ec;
        fs::create_directories(m_path.parent_path(), ec);
        const fs::space_info space = fs::space(m_path.parent_path(), ec);
        m_noSpace = !ec && space.available < size;
        if (m_noSpace) return false;
        // (what lies at our own name is left from an install that was cut off; a link is taken away, not followed)
        if (fs::is_directory(fs::symlink_status(m_path, ec))) return false;
        fs::remove(m_path, ec);
        m_f.open(m_path, std::ios::binary | std::ios::trunc);
        m_made = m_f.is_open();
        return m_made;
    }
    bool Write(const void* data, size_t size) override
    {
        if (m_cancel && *m_cancel) return false;
        if (m_done) *m_done += size;
        return (bool)m_f.write((const char*)data, (std::streamsize)size);
    }
    bool Close()
    {
        if (!m_f.is_open()) return true;
        m_f.close();
        return !m_f.fail();
    }
    void Keep() { m_made = false; }
    bool NoSpace() const { return m_noSpace; }

private:
    fs::path m_path;
    std::ofstream m_f;
    std::atomic<uint64_t>* m_done;
    const std::atomic<bool>* m_cancel;
    bool m_made = false, m_noSpace = false;
};

// The stored key file's values and the seeds, wiped however the install ends
struct Secrets
{
    NamedKeys keys;
    N3dsSeeds seeds;
    ~Secrets()
    {
        PlayerKey_WipeNamed(keys);
        N3dsPlain_WipeSeeds(seeds);
    }
};
bool LoadKeys(NamedKeys& keys)
{
    KeyBytes stored;
    const bool have = PlayerKey_Load(PlayerKey::N3ds, stored);
    std::string text(stored.begin(), stored.end()), error;
    PlayerKey_Wipe(stored.data(), stored.size());
    const bool parsed = have && PlayerKey_ParseNamed(text, keys, error);
    PlayerKey_Wipe(text.data(), text.size());
    return parsed;
}
}   // namespace

N3dsOpenResult N3dsPlain_Install(const fs::path& game, const fs::path& to, const std::vector<fs::path>& seedDbs, std::atomic<uint64_t>* done,
                                 const std::atomic<bool>* cancel)
{
    N3dsOpenResult r;
    n3ds::FileSource file(game);
    if (!file.IsOpen())
    {
        r.message = "This 3DS game file couldn't be read.";
        return r;
    }
    n3ds::Program program;
    const n3ds::LoadResult loaded = n3ds::Load(file, program);
    if (loaded)
    {
        r.what = N3dsOpen::AlreadyPlain;
        return r;
    }
    if (loaded.status != n3ds::LoadStatus::Encrypted && loaded.status != n3ds::LoadStatus::Package)
    {
        r.what = loaded.status == n3ds::LoadStatus::Damaged ? N3dsOpen::Damaged : N3dsOpen::Refused;
        r.message = loaded.message;
        return r;
    }
    // Tried before anything is asked for, in every build: a package's game may be readable already, and a game with the
    // all-zero key needs no value. Only MissingValues asks.
    Secrets s;
    const bool haveKeys = LoadKeys(s.keys);
    if (haveKeys)
        for (const fs::path& p : seedDbs) N3dsPlain_ReadSeedDb(p, s.seeds);

    fs::path part = to;
    part += kPartName;   // written in full beside it first
    FileSink sink(part, done, cancel);
    std::vector<std::string> missing;
    N3dsDecrypt d = N3dsPlain_DecryptFile(file, s.keys, s.seeds, sink, missing);
    if (!sink.Close() && d == N3dsDecrypt::Ok) d = N3dsDecrypt::WriteFailed;
    if (d == N3dsDecrypt::Ok)
    {
        // the loader must take what was written (it checks every hash again)
        n3ds::FileSource back(part);
        n3ds::Program p;
        if (!back.IsOpen() || !n3ds::Load(back, p)) d = N3dsDecrypt::Damaged;
    }
    if (d == N3dsDecrypt::Ok)
    {
        std::error_code ec;
        fs::rename(part, to, ec);
        if (!ec)
        {
            sink.Keep();
            r.what = N3dsOpen::Plain;
            return r;
        }
        d = N3dsDecrypt::WriteFailed;
    }
    if (d == N3dsDecrypt::MissingValues && !haveKeys)
    {
        r.what = N3dsOpen::AskKeyFile;
        r.message = PlayerKey_NeededError(PlayerKey::N3ds, "This 3DS game") + kDecryptedCopy;
        return r;
    }
    r.message = sink.NoSpace() ? "There isn't enough free space for the readable copy of the game." : N3dsPlain_DecryptMessage(d, missing);
    r.missing = missing;
    switch (d)
    {
    case N3dsDecrypt::MissingValues:
    case N3dsDecrypt::WrongValues: r.what = N3dsOpen::AskKeyFile; break;
    case N3dsDecrypt::NeedsSeed: r.what = N3dsOpen::AskSeed; break;
    case N3dsDecrypt::Damaged: r.what = N3dsOpen::Damaged; break;
    case N3dsDecrypt::AlreadyPlain:   // (the loader said encrypted, the header says plain: contradicts itself)
        r.what = N3dsOpen::Damaged;
        r.message = N3dsPlain_DecryptMessage(N3dsDecrypt::Damaged, {});
        break;
    case N3dsDecrypt::NotSupported:
        r.what = N3dsOpen::Refused;
        r.message = PlayerKey_Supported() ? "This 3DS file is a system title, which RecompArch doesn't open."
                                          : PlayerKey_NeededError(PlayerKey::N3ds, "This 3DS game");   // (the neutral sentence)
        break;
    default: r.what = N3dsOpen::Refused; break;
    }
    return r;
}
