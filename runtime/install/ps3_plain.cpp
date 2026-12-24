// SPDX-License-Identifier: GPL-3.0-or-later
// The PS3's locked files at install (ps3_plain.h). Layouts as libsce (LittleBigRefresh, MIT; src/certified_file.zig,
// Self.zig, sce.zig, npdrm_keyset.zig, unself.zig) reads them; written anew in C++, see CREDITS.md. AES from FIPS-197,
// inflate from RFC 1950/1951. Every value comes from the player's key file by name; none is written here.
#include "ps3_plain.h"
#include "player_key.h"
#include "ps3_package.h"
#include "unbuffered.h"
#include "../platform/utf8_path.h"
#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <new>

namespace
{
// ---- reading the big-endian headers, with bounds ----
struct In
{
    const Ps3Bytes& b;
    bool has(uint64_t at, uint64_t n) const { return at <= b.size() && n <= b.size() - at; }
    uint64_t be(uint64_t at, int n) const
    {
        uint64_t v = 0;
        for (int i = 0; i < n; i++) v = v << 8 | b[(size_t)at + i];
        return v;
    }
    uint16_t u16(uint64_t at) const { return has(at, 2) ? (uint16_t)be(at, 2) : 0; }
    uint32_t u32(uint64_t at) const { return has(at, 4) ? (uint32_t)be(at, 4) : 0; }
    uint64_t u64(uint64_t at) const { return has(at, 8) ? be(at, 8) : 0; }
};

// What the open part of a SELF says (header, extended header, program kind, ELF header, NPDRM header)
struct SelfInfo
{
    bool ok = false;
    uint16_t keyRevision = 0;
    uint32_t metaOffset = 0;      // the encrypted part starts at 0x20 + this
    uint64_t headerLen = 0;       // where the data (segments) start; the encrypted header part ends here
    uint64_t elfOff = 0, phdrOff = 0, shdrOff = 0, segExtOff = 0;
    uint32_t programType = 0;     // 4 application, 8 NPDRM application, ...
    uint16_t phnum = 0, shnum = 0;
    uint64_t phoff = 0, shoff = 0;
    bool npdrm = false;
    uint32_t drmType = 0;         // 2 local (needs a licence), 3 free
    std::string contentId;
};

constexpr uint32_t kTypeApplication = 4, kTypeNpdrm = 8;
constexpr uint16_t kFakeRevision = 0x8000;
// The most a program may grow to when it is put back together. The headers say where each part goes; a damaged or hostile
// file could ask for gigabytes with a few bytes. So the limit follows the file: 1032 times its size (the most deflate can
// pack into a byte) plus 16 MB for gaps between the parts, and never more than the PS3's 256 MB of main memory.
// Checked before every resize of the output.
inline uint64_t MaxElf(const Ps3Bytes& file) { return std::min<uint64_t>(256ull << 20, (16ull << 20) + 1032 * (uint64_t)file.size()); }
inline bool FitsElf(const Ps3Bytes& file, uint64_t at, uint64_t n) { return at <= MaxElf(file) && n <= MaxElf(file) - at; }

SelfInfo ReadSelf(const Ps3Bytes& f)
{
    SelfInfo s;
    In in{f};
    if (!in.has(0, 0x70) || std::memcmp(f.data(), "SCE\0", 4) != 0) return s;
    if (in.u32(4) != 2 || in.u16(0x0A) != 1) return s;   // PS3 version, category 1 = a signed ELF
    s.keyRevision = in.u16(0x08);
    s.metaOffset = in.u32(0x0C);
    s.headerLen = in.u64(0x10);
    if (in.u64(0x20) != 3) return s;                     // extended header, PS3 version
    const uint64_t progOff = in.u64(0x28);
    s.elfOff = in.u64(0x30);
    s.phdrOff = in.u64(0x38);
    s.shdrOff = in.u64(0x40);
    s.segExtOff = in.u64(0x48);
    const uint64_t suppOff = in.u64(0x58), suppSize = in.u64(0x60);
    if (!in.has(progOff, 0x20) || !in.has(s.elfOff, 0x40)) return s;
    s.programType = in.u32(progOff + 0x0C);
    // the ELF header in the clear: 64-bit, big-endian, PowerPC 64
    const uint8_t* e = f.data() + s.elfOff;
    if (std::memcmp(e, "\x7f" "ELF", 4) != 0 || e[4] != 2 || e[5] != 2 || in.u16(s.elfOff + 0x12) != 21) return s;
    s.phoff = in.u64(s.elfOff + 0x20);
    s.shoff = in.u64(s.elfOff + 0x28);
    s.phnum = in.u16(s.elfOff + 0x38);
    s.shnum = in.u16(s.elfOff + 0x3C);
    if (!in.has(s.phdrOff, (uint64_t)s.phnum * 0x38)) return s;
    if (s.shdrOff && !in.has(s.shdrOff, (uint64_t)s.shnum * 0x40)) return s;
    // supplemental headers: type, size, "another follows", then the body (NPDRM: type 3, "NPD\0")
    if (suppSize && in.has(suppOff, suppSize))
    {
        uint64_t at = suppOff, end = suppOff + suppSize;
        while (at + 0x10 <= end)
        {
            const uint32_t type = in.u32(at), size = in.u32(at + 4);
            const bool next = in.u64(at + 8) != 0;
            if (size < 0x10 || at + size > end) break;
            if (type == 3 && size >= 0x10 + 0x40 && std::memcmp(f.data() + at + 0x10, "NPD\0", 4) == 0)
            {
                s.npdrm = true;
                s.drmType = in.u32(at + 0x18);
                const char* id = (const char*)f.data() + at + 0x20;
                s.contentId.assign(id, strnlen(id, 0x30));
            }
            at += size;
            if (!next) break;
        }
    }
    s.ok = true;
    return s;
}

// ---- inflate (RFC 1951) behind a zlib header (RFC 1950), for compressed segments; written from the RFCs ----
struct Inflate
{
    const uint8_t* p;
    size_t n, pos = 0;
    uint32_t bitbuf = 0;
    int bitcnt = 0;
    Ps3Bytes& out;
    size_t limit;
    bool bad = false;
    int bits(int need)
    {
        while (bitcnt < need)
        {
            if (pos >= n) { bad = true; return 0; }
            bitbuf |= (uint32_t)p[pos++] << bitcnt;
            bitcnt += 8;
        }
        int v = (int)(bitbuf & ((1u << need) - 1));
        bitbuf >>= need;
        bitcnt -= need;
        return v;
    }
    struct Huff { uint16_t count[16]{}, symbol[320]{}; };
    static bool Build(Huff& h, const uint8_t* lengths, int num)
    {
        std::memset(h.count, 0, sizeof(h.count));
        for (int i = 0; i < num; i++) h.count[lengths[i]]++;
        h.count[0] = 0;
        int left = 1;
        for (int len = 1; len < 16; len++)
        {
            left = (left << 1) - h.count[len];
            if (left < 0) return false;   // over-subscribed
        }
        uint16_t offs[16]{};
        for (int len = 1; len < 15; len++) offs[len + 1] = offs[len] + h.count[len];
        for (int i = 0; i < num; i++)
            if (lengths[i]) h.symbol[offs[lengths[i]]++] = (uint16_t)i;
        return true;
    }
    int Decode(const Huff& h)
    {
        int code = 0, first = 0, index = 0;
        for (int len = 1; len < 16; len++)
        {
            code |= bits(1);
            if (bad) return -1;
            int count = h.count[len];
            if (code - count < first) return h.symbol[index + (code - first)];
            index += count;
            first += count;
            first <<= 1;
            code <<= 1;
        }
        return -1;
    }
    bool Codes(const Huff& lit, const Huff& dist)
    {
        static const uint16_t lbase[29] = { 3, 4, 5, 6, 7, 8, 9, 10, 11, 13, 15, 17, 19, 23, 27, 31, 35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 258 };
        static const uint8_t lext[29] = { 0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2, 2, 3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0 };
        static const uint16_t dbase[30] = { 1, 2, 3, 4, 5, 7, 9, 13, 17, 25, 33, 49, 65, 97, 129, 193, 257, 385, 513, 769, 1025, 1537, 2049, 3073, 4097, 6145, 8193, 12289, 16385, 24577 };
        static const uint8_t dext[30] = { 0, 0, 0, 0, 1, 1, 2, 2, 3, 3, 4, 4, 5, 5, 6, 6, 7, 7, 8, 8, 9, 9, 10, 10, 11, 11, 12, 12, 13, 13 };
        for (;;)
        {
            int sym = Decode(lit);
            if (sym < 0) return false;
            if (sym < 256)
            {
                if (out.size() >= limit) return false;
                out.push_back((uint8_t)sym);
            }
            else if (sym == 256) return true;
            else
            {
                sym -= 257;
                if (sym >= 29) return false;
                size_t len = lbase[sym] + bits(lext[sym]);
                int d = Decode(dist);
                if (d < 0 || d >= 30) return false;
                size_t back = dbase[d] + bits(dext[d]);
                if (bad || back > out.size() || out.size() + len > limit) return false;
                for (size_t i = 0; i < len; i++) out.push_back(out[out.size() - back]);
            }
        }
    }
    bool Run()
    {
        if (n < 6 || (p[0] & 0x0F) != 8 || ((p[0] << 8) | p[1]) % 31 != 0 || (p[1] & 0x20)) return false;
        pos = 2;
        int last;
        do
        {
            last = bits(1);
            int type = bits(2);
            if (bad) return false;
            if (type == 0)
            {
                bitbuf = 0;
                bitcnt = 0;
                if (pos + 4 > n) return false;
                size_t len = p[pos] | p[pos + 1] << 8, nlen = p[pos + 2] | p[pos + 3] << 8;
                pos += 4;
                if (len != (~nlen & 0xFFFF) || pos + len > n || out.size() + len > limit) return false;
                out.insert(out.end(), p + pos, p + pos + len);
                pos += len;
            }
            else if (type == 1)
            {
                uint8_t l[288 + 30];
                int i = 0;
                for (; i < 144; i++) l[i] = 8;
                for (; i < 256; i++) l[i] = 9;
                for (; i < 280; i++) l[i] = 7;
                for (; i < 288; i++) l[i] = 8;
                Huff lit, dist;
                Build(lit, l, 288);
                for (i = 0; i < 30; i++) l[i] = 5;
                Build(dist, l, 30);
                if (!Codes(lit, dist)) return false;
            }
            else if (type == 2)
            {
                static const uint8_t order[19] = { 16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15 };
                int nlen = bits(5) + 257, ndist = bits(5) + 1, ncode = bits(4) + 4;
                if (bad || nlen > 286 || ndist > 30) return false;
                uint8_t l[320]{};
                for (int i = 0; i < ncode; i++) l[order[i]] = (uint8_t)bits(3);
                Huff lencode;
                if (bad || !Build(lencode, l, 19)) return false;
                int idx = 0;
                std::memset(l, 0, sizeof(l));
                while (idx < nlen + ndist)
                {
                    int sym = Decode(lencode);
                    if (sym < 0) return false;
                    if (sym < 16) l[idx++] = (uint8_t)sym;
                    else
                    {
                        int len = 0, rep;
                        if (sym == 16) { if (idx == 0) return false; len = l[idx - 1]; rep = 3 + bits(2); }
                        else if (sym == 17) rep = 3 + bits(3);
                        else rep = 11 + bits(7);
                        if (bad || idx + rep > nlen + ndist) return false;
                        while (rep--) l[idx++] = (uint8_t)len;
                    }
                }
                Huff lit, dist;
                if (!Build(lit, l, nlen) || !Build(dist, l + nlen, ndist)) return false;
                if (!Codes(lit, dist)) return false;
            }
            else return false;
        } while (!last);
        // Adler-32 of what came out
        bitbuf = 0;
        bitcnt = 0;
        if (pos + 4 > n) return false;
        uint32_t a = 1, b = 0;
        for (uint8_t c : out) { a = (a + c) % 65521; b = (b + a) % 65521; }
        uint32_t want = (uint32_t)p[pos] << 24 | p[pos + 1] << 16 | p[pos + 2] << 8 | p[pos + 3];
        return (b << 16 | a) == want;
    }
};
bool ZlibInflate(const uint8_t* p, size_t n, Ps3Bytes& out, size_t limit)
{
    out.clear();
    Inflate z{p, n, 0, 0, 0, out, limit};
    return z.Run();
}

// Puts a segment where the ELF wants it; data of exactly filesz bytes (compressed: after inflating)
bool PlaceSegment(Ps3Bytes& elf, const Ps3Bytes& file, const SelfInfo& s, uint32_t index, const uint8_t* data, size_t size, bool zlib)
{
    In in{file};
    if (index >= s.phnum) return false;
    const uint64_t ph = s.phdrOff + (uint64_t)index * 0x38;
    const uint64_t off = in.u64(ph + 0x08), filesz = in.u64(ph + 0x20);
    if (!FitsElf(file, off, filesz)) return false;   // also bounds the inflate below (its limit is filesz)
    Ps3Bytes inflated;
    if (zlib)
    {
        if (!ZlibInflate(data, size, inflated, (size_t)filesz)) return false;
        data = inflated.data();
        size = inflated.size();
    }
    if (size != filesz) return false;   // the length the program header states: also the check of the values
    if (elf.size() < off + size) elf.resize((size_t)(off + size));
    if (size) std::memcpy(elf.data() + off, data, size);
    return true;
}

// The ELF's own headers (in the clear in every SELF): ELF header, program headers, section headers
bool StartElf(Ps3Bytes& elf, const Ps3Bytes& file, const SelfInfo& s)
{
    elf.assign(0x40, 0);
    std::memcpy(elf.data(), file.data() + s.elfOff, 0x40);
    if (!FitsElf(file, s.phoff, (uint64_t)s.phnum * 0x38)) return false;
    const uint64_t phEnd = s.phoff + (uint64_t)s.phnum * 0x38;
    if (elf.size() < phEnd) elf.resize((size_t)phEnd);
    std::memcpy(elf.data() + s.phoff, file.data() + s.phdrOff, (size_t)s.phnum * 0x38);
    return true;
}
bool EndElf(Ps3Bytes& elf, const Ps3Bytes& file, const SelfInfo& s)
{
    if (!s.shdrOff || !s.shnum) return true;
    if (!FitsElf(file, s.shoff, (uint64_t)s.shnum * 0x40)) return false;
    const uint64_t shEnd = s.shoff + (uint64_t)s.shnum * 0x40;
    if (elf.size() < shEnd) elf.resize((size_t)shEnd);
    std::memcpy(elf.data() + s.shoff, file.data() + s.shdrOff, (size_t)s.shnum * 0x40);
    return true;
}

// A fake SELF: the segments lie in the clear, described by the segment extended headers (one per program header)
bool UnwrapFake(const Ps3Bytes& f, const SelfInfo& s, Ps3Bytes& elf)
{
    In in{f};
    if (!in.has(s.segExtOff, (uint64_t)s.phnum * 0x20) || !StartElf(elf, f, s)) return false;
    for (uint32_t i = 0; i < s.phnum; i++)
    {
        const uint64_t at = s.segExtOff + (uint64_t)i * 0x20;
        const uint64_t off = in.u64(at), size = in.u64(at + 8);
        const uint32_t comp = in.u32(at + 0x10);
        if (!in.has(off, size) || (comp != 1 && comp != 2)) return false;
        if (!PlaceSegment(elf, f, s, i, f.data() + off, (size_t)size, comp == 2)) return false;
    }
    return EndElf(elf, f, s);
}

bool IsHexContentId(const std::string& id)
{
    // "XX0000-XXXX00000_00-" + 16 characters: 36 in all, letters, digits, '-' and '_'
    if (id.size() != 36 || id[6] != '-' || id[19] != '-' || id[16] != '_') return false;
    for (char c : id)
        if (!std::isalnum((unsigned char)c) && c != '-' && c != '_') return false;
    return true;
}

void WipeBytes(void* p, size_t n)
{
    volatile uint8_t* b = (volatile uint8_t*)p;
    for (size_t i = 0; i < n; i++) b[i] = 0;
}
} // namespace

Ps3FileKind Ps3Plain_Kind(const Ps3Bytes& f)
{
    if (f.size() >= 0x40 && std::memcmp(f.data(), "\x7f" "ELF", 4) == 0 && f[4] == 2 && f[5] == 2 && f[0x12] == 0 && f[0x13] == 21)
        return Ps3FileKind::PlainElf;
    const SelfInfo s = ReadSelf(f);
    if (!s.ok) return Ps3FileKind::Other;
    if (s.keyRevision == kFakeRevision) return Ps3FileKind::FakeSelf;
    if (s.programType == kTypeApplication) return Ps3FileKind::Self;
    if (s.programType == kTypeNpdrm && s.npdrm) return Ps3FileKind::NpdrmSelf;
    return Ps3FileKind::Other;
}

std::string Ps3Plain_ContentId(const Ps3Bytes& f)
{
    const SelfInfo s = ReadSelf(f);
    return s.ok && s.npdrm ? s.contentId : std::string();
}

bool Ps3Plain_NeedsLicence(const Ps3Bytes& f)
{
    const SelfInfo s = ReadSelf(f);
    return s.ok && s.npdrm && s.programType == kTypeNpdrm && s.drmType != 3;
}

std::string Ps3Plain_RifContentId(const Ps3Bytes& rif)
{
    if (rif.size() < 0x98) return {};
    const char* id = (const char*)rif.data() + 0x10;
    std::string s(id, strnlen(id, 0x30));
    return IsHexContentId(s) ? s : std::string();
}

std::string Ps3Plain_RapContentId(const std::string& name)
{
    std::string stem = name;
    const size_t slash = stem.find_last_of("/\\");
    if (slash != std::string::npos) stem = stem.substr(slash + 1);
    if (stem.size() < 5) return {};
    std::string ext = stem.substr(stem.size() - 4);
    for (char& c : ext) c = (char)std::tolower((unsigned char)c);
    if (ext != ".rap") return {};
    stem.resize(stem.size() - 4);
    return IsHexContentId(stem) ? stem : std::string();
}

void Ps3Plain_WipeLicence(Ps3Licence& l)
{
    for (auto* v : { &l.rap, &l.rif, &l.actdat })
    {
        WipeBytes(v->data(), v->size());
        v->clear();
    }
    l.contentId.clear();
    l.kind = Ps3Licence::Kind::None;
}

std::vector<std::pair<std::string, size_t>> Ps3Plain_KeyNames()
{
    static const std::pair<const char*, size_t> kNames[] = {
#include "ps3_key_names.inc"
        { kPs3PackageKey, 16 },   // packages (ps3_package.h)
    };
    std::vector<std::pair<std::string, size_t>> v;
    for (auto& [n, s] : kNames) v.emplace_back(n, s);
    return v;
}

bool Ps3Plain_CheckValues(const NamedKeys& values, std::string& error)
{
    for (auto& [name, size] : Ps3Plain_KeyNames())
        if (values.count(name) && !PlayerKey_CheckNamedSize(values, name, size, error)) return false;
    return true;
}

// Set wherever this file is linked in, as psp_plain.cpp does (the slot it fills is constant-initialised)
[[maybe_unused]] static const bool g_ps3ValueCheckSet = (PlayerKey_SetValueCheck(PlayerKey::Ps3, Ps3Plain_CheckValues), true);

std::string Ps3Plain_DecryptMessage(Ps3Decrypt r, const std::vector<std::string>& missing)
{
    std::string names;
    for (const std::string& n : missing) names += (names.empty() ? "" : ", ") + n;
    switch (r)
    {
    case Ps3Decrypt::Ok: return {};
    case Ps3Decrypt::MissingValues:
        return missing.size() == 1 ? "This game needs a value that isn't in your key file: " + names + "."
                                   : "This game needs values that aren't in your key file: " + names + ".";
    case Ps3Decrypt::NeedsLicence:
        return missing.empty() ? "This downloaded game needs its licence file (.rap, or .rif with act.dat)."
                               : "This downloaded game's licence needs: " + names + ".";
    case Ps3Decrypt::OtherLicence: return "That licence file belongs to another game.";
    case Ps3Decrypt::WrongValues: return "These values don't open this game. One of them is wrong, or the game's file is damaged.";
    case Ps3Decrypt::NotSupported: return "This file is encrypted, which this version of the program doesn't read.";
    case Ps3Decrypt::NotAProgram: return "This isn't a PS3 game's program file, or it is damaged.";
    }
    return {};
}

// ================= decryption: only with RECOMP_PLAYER_KEYS =================
#if RECOMP_PLAYER_KEYS
#include "ps3_aes.h"
namespace
{
using namespace ps3aes;
// The values a decryption looks up: present with the right size, else its name goes to missing
struct Lookup
{
    const NamedKeys& keys;
    std::vector<std::string>& missing;
    const uint8_t* get(const std::string& name, size_t size)
    {
        auto it = keys.find(name);
        if (it != keys.end() && it->second.size() == size) return it->second.data();
        if (std::find(missing.begin(), missing.end(), name) == missing.end()) missing.push_back(name);
        return nullptr;
    }
};

std::string RevisionName(uint32_t type, uint16_t rev)
{
    char buf[32];
    std::snprintf(buf, sizeof(buf), rev < 0x100 ? "%s_%02x" : "%s_%04x", type == kTypeNpdrm ? "ps3_npd" : "ps3_app", rev);
    return buf;
}

// The download's klicensee from the player's licence (16 bytes into klic). Missing names go to missing.
enum class Klic { Ok, Missing, NoLicence, Other, Wrong };
Klic LicenceKlic(const SelfInfo& s, const Ps3Licence& l, Lookup& k, uint8_t* klic)
{
    if (s.drmType == 3)   // free: one value for all such titles
    {
        const uint8_t* v = k.get("ps3_np_klic_free", 16);
        if (!v) return Klic::Missing;
        std::memcpy(klic, v, 16);
        return Klic::Ok;
    }
    if (s.drmType != 2) return Klic::Wrong;   // network-only or unknown kinds: not taken
    // A licence is matched to the game by the content ID both name. A download whose own content ID isn't a valid one can't
    // be matched to any licence: refused as another game's, never tried.
    if (l.kind != Ps3Licence::Kind::None && !IsHexContentId(s.contentId)) return Klic::Other;
    if (l.kind == Ps3Licence::Kind::Rap)
    {
        if (l.rap.size() != 16) return Klic::NoLicence;
        // a .rap holds no content ID: its file name is the only thing that ties it to a game, so without one it isn't taken
        if (l.contentId.empty()) return Klic::NoLicence;
        if (l.contentId != s.contentId) return Klic::Other;
        const uint8_t* init = k.get("ps3_np_rap_init", 16);
        const uint8_t* order = k.get("ps3_np_rap_pbox", 16);
        const uint8_t* mask = k.get("ps3_np_rap_e1", 16);
        const uint8_t* sub = k.get("ps3_np_rap_e2", 16);
        if (!init || !order || !mask || !sub) return Klic::Missing;
        // The order value is a permutation of the 16 byte positions; any other value (a position twice, or past 15)
        // can't be the right one.
        uint16_t usedPositions = 0;
        for (int i = 0; i < 16; i++)
        {
            if (order[i] >= 16 || (usedPositions >> order[i] & 1)) return Klic::Wrong;
            usedPositions |= (uint16_t)(1u << order[i]);
        }
        // The .rap's 16 bytes, AES-decrypted with the init value, then five rounds. In each round the bytes are visited in
        // the order the permutation gives (position order[0] first):
        //   1. every byte is XORed with the mask value's byte at the same position;
        //   2. going from the last visited position back to the second, each byte is XORed with the byte visited before it;
        //   3. the 16 bytes, read in visiting order as one number whose first byte is the lowest, have the sub value (read
        //      the same way) subtracted from them, with the borrow carried from each byte to the next.
        uint8_t v[16];
        std::memcpy(v, l.rap.data(), 16);
        EcbDecrypt(init, v);
        for (int round = 0; round < 5; round++)
        {
            for (int pos = 0; pos < 16; pos++) v[pos] ^= mask[pos];   // a permutation visits each position once
            for (int step = 15; step > 0; step--) v[order[step]] ^= v[order[step - 1]];
            int borrow = 0;
            for (int step = 0; step < 16; step++)
            {
                const int pos = order[step];
                const int diff = (int)v[pos] - (int)sub[pos] - borrow;
                v[pos] = (uint8_t)diff;   // modulo 256
                borrow = diff < 0 ? 1 : 0;
            }
        }
        std::memcpy(klic, v, 16);
        WipeBytes(v, 16);
        return Klic::Ok;
    }
    if (l.kind == Ps3Licence::Kind::Rif)
    {
        if (l.rif.size() < 0x98 || l.actdat.size() < 0x10 + 0x800) return Klic::NoLicence;
        if (Ps3Plain_RifContentId(l.rif) != s.contentId) return Klic::Other;
        const uint8_t* rifKey = k.get("ps3_np_rif_key", 16);
        const uint8_t* idpsConst = k.get("ps3_np_idps_const", 16);
        const uint8_t* idps = k.get("ps3_idps", 16);
        if (!rifKey || !idpsConst || !idps) return Klic::Missing;
        // which entry of act.dat's table: the last 4 bytes of the .rif's index block, decrypted
        uint8_t index[16], actKey[16], idpsKey[16], key[16];
        std::memcpy(index, l.rif.data() + 0x40, 16);
        EcbDecrypt(rifKey, index);
        const uint32_t entry = (uint32_t)index[12] << 24 | index[13] << 16 | index[14] << 8 | index[15];
        if (entry >= 0x80) { WipeBytes(index, 16); return Klic::Wrong; }   // past act.dat's 0x80-entry table
        std::memcpy(actKey, l.actdat.data() + 0x10 + entry * 16, 16);
        std::memcpy(idpsKey, idpsConst, 16);
        EcbEncrypt(idps, idpsKey);                  // the constant, encrypted with the console's ID
        EcbDecrypt(idpsKey, actKey);                // act.dat's entry, opened with that
        std::memcpy(key, l.rif.data() + 0x50, 16);
        EcbDecrypt(actKey, key);                    // the .rif's own value, opened with act.dat's
        std::memcpy(klic, key, 16);
        for (uint8_t* b : { index, actKey, idpsKey, key }) WipeBytes(b, 16);
        return Klic::Ok;
    }
    return Klic::NoLicence;
}
} // namespace
#endif

// The work of Ps3Plain_Decrypt; may throw std::bad_alloc, which Ps3Plain_Decrypt catches
static Ps3Decrypt DecryptUnguarded(const Ps3Bytes& f, const NamedKeys& keys, const Ps3Licence& licence, Ps3Bytes& plain,
                                   std::vector<std::string>& missing)
{
    const Ps3FileKind kind = Ps3Plain_Kind(f);
    if (kind == Ps3FileKind::PlainElf) { plain = f; return Ps3Decrypt::Ok; }
    const SelfInfo s = ReadSelf(f);
    if (kind == Ps3FileKind::FakeSelf)
    {
        // nothing is locked in a fake SELF, so a failure here is a damaged file, never a wrong value
        if (UnwrapFake(f, s, plain)) return Ps3Decrypt::Ok;
        plain.clear();
        return Ps3Decrypt::NotAProgram;
    }
    if (kind == Ps3FileKind::Other) return Ps3Decrypt::NotAProgram;
#if !RECOMP_PLAYER_KEYS
    (void)keys;
    (void)licence;
    (void)missing;
    return Ps3Decrypt::NotSupported;
#else
    In in{f};
    Lookup k{keys, missing};
    const std::string base = RevisionName(s.programType, s.keyRevision);
    const uint8_t* erk = k.get(base + "_erk", 32);
    const uint8_t* riv = k.get(base + "_riv", 16);
    uint8_t klic[16];
    bool npdrm = kind == Ps3FileKind::NpdrmSelf;
    if (npdrm)
    {
        const uint8_t* klicKey = k.get("ps3_np_klic_key", 16);
        const Klic r = LicenceKlic(s, licence, k, klic);
        if (r == Klic::NoLicence) { missing.clear(); return Ps3Decrypt::NeedsLicence; }
        if (r == Klic::Other) { missing.clear(); return Ps3Decrypt::OtherLicence; }
        if (r == Klic::Wrong) { missing.clear(); return Ps3Decrypt::WrongValues; }
        if (r == Klic::Missing || !klicKey || !erk || !riv)
        {
            WipeBytes(klic, 16);
            // a .rif without the console's ID in the key file: that is what the licence needs
            if (licence.kind == Ps3Licence::Kind::Rif && std::find(missing.begin(), missing.end(), "ps3_idps") != missing.end())
                return Ps3Decrypt::NeedsLicence;
            return Ps3Decrypt::MissingValues;
        }
        EcbDecrypt(klicKey, klic);
    }
    else if (!erk || !riv) return Ps3Decrypt::MissingValues;

    // the encrypted header part: 0x40 bytes of key and IV (each followed by 16 zero bytes), then the rest up to headerLen
    const uint64_t meta = 0x20 + (uint64_t)s.metaOffset;
    if (!in.has(meta, 0x40) || s.headerLen < meta + 0x40 + 0x20 || !in.has(0, s.headerLen))
    {
        WipeBytes(klic, 16);
        return Ps3Decrypt::WrongValues;
    }
    Ps3Bytes head(f.begin() + (size_t)meta, f.begin() + (size_t)s.headerLen);
    // if an allocation below throws, the decrypted header part and the klicensee are still wiped on the way out
    struct WipeOnExit { Ps3Bytes& head; uint8_t* klic; ~WipeOnExit() { WipeBytes(head.data(), head.size()); WipeBytes(klic, 16); } } guard{ head, klic };
    auto fail = [&]() { WipeBytes(head.data(), head.size()); WipeBytes(klic, 16); plain.clear(); return Ps3Decrypt::WrongValues; };
    uint8_t zero[16] = {};
    if (npdrm) CbcDecrypt(klic, 128, zero, head.data(), 0x40);
    CbcDecrypt(erk, 256, riv, head.data(), 0x40);
    for (int i = 0; i < 16; i++)
        if (head[0x10 + i] || head[0x30 + i]) return fail();   // the zero padding: the first check of the values
    Ctr(head.data(), head.data() + 0x20, head.data() + 0x40, head.size() - 0x40);
    In h{head};
    const uint32_t certs = h.u32(0x40 + 0x0C), attrs = h.u32(0x40 + 0x10);
    const uint64_t segAt = 0x40 + 0x20, keyAt = segAt + (uint64_t)certs * 0x30;
    if (certs > 0x100 || attrs > 0x400 || !h.has(keyAt, (uint64_t)attrs * 16)) return fail();
    if (!StartElf(plain, f, s)) return fail();
    for (uint32_t i = 0; i < certs; i++)
    {
        const uint64_t at = segAt + (uint64_t)i * 0x30;
        const uint64_t off = h.u64(at), size = h.u64(at + 8);
        const uint32_t type = h.u32(at + 0x10), id = h.u32(at + 0x14), enc = h.u32(at + 0x20);
        const uint32_t keyIdx = h.u32(at + 0x24), ivIdx = h.u32(at + 0x28), comp = h.u32(at + 0x2C);
        if (type != 2) continue;   // only program segments go into the ELF (section and version entries don't)
        if (!in.has(off, size) || size > MaxElf(f) || (comp != 1 && comp != 2)) return fail();
        Ps3Bytes seg(f.begin() + (size_t)off, f.begin() + (size_t)(off + size));
        struct SegWipe { Ps3Bytes& b; ~SegWipe() { WipeBytes(b.data(), b.size()); } } segGuard{ seg };
        if (enc == 3)
        {
            if (keyIdx >= attrs || ivIdx >= attrs) return fail();
            Ctr(head.data() + keyAt + keyIdx * 16, head.data() + keyAt + ivIdx * 16, seg.data(), seg.size());
        }
        else if (enc != 1) return fail();   // the CBC kind: no game program is known to use it
        const bool placed = PlaceSegment(plain, f, s, id, seg.data(), seg.size(), comp == 2);
        WipeBytes(seg.data(), seg.size());
        if (!placed) return fail();
    }
    WipeBytes(head.data(), head.size());
    WipeBytes(klic, 16);
    if (!EndElf(plain, f, s)) { plain.clear(); return Ps3Decrypt::WrongValues; }
    return Ps3Decrypt::Ok;
#endif
}

Ps3Decrypt Ps3Plain_Decrypt(const Ps3Bytes& f, const NamedKeys& keys, const Ps3Licence& licence, Ps3Bytes& plain,
                            std::vector<std::string>& missing)
{
    plain.clear();
    missing.clear();
    try
    {
        return DecryptUnguarded(f, keys, licence, plain, missing);
    }
    catch (const std::bad_alloc&)
    {
        // a hostile or damaged file must not end the program: report it like any unreadable file
        Ps3Bytes().swap(plain);
        missing.clear();
        return Ps3Decrypt::NotAProgram;
    }
}

bool Ps3Plain_FindLicence(const std::string& picked, const std::string& contentId, Ps3Licence& out)
{
    Ps3Plain_WipeLicence(out);
#if !RECOMP_PLAYER_KEYS
    (void)picked;
    (void)contentId;
    return false;
#else
    namespace fs = std::filesystem;
    if (contentId.empty()) return false;
    auto lower = [](std::string s) { for (char& c : s) c = (char)std::tolower((unsigned char)c); return s; };
    auto read = [](const fs::path& p, uintmax_t max, Ps3Bytes& b) {
        std::error_code ec;
        const uintmax_t n = fs::file_size(p, ec);
        if (ec || n == 0 || n > max) return false;
        std::ifstream f;
        OpenUnbuffered(f, p);
        b.resize((size_t)n);
        return (bool)f.read((char*)b.data(), (std::streamsize)n);
    };
    const fs::path top = PathFromUtf8(picked);
    std::error_code ec;
    std::vector<fs::path> places;
    if (fs::is_directory(top, ec)) places.push_back(top);
    if (top.has_parent_path()) places.push_back(top.parent_path());
    const fs::path stop = top.has_parent_path() ? top.parent_path() : top;
    for (size_t pi = 0; pi < places.size(); pi++)
    {
        const bool deep = pi == 0 && places[pi] == top;
        fs::recursive_directory_iterator it(places[pi], fs::directory_options::skip_permission_denied, ec), end;
        int seen = 0;
        for (; !ec && it != end; it.increment(ec))
        {
            if (!deep || it.depth() >= 3) it.disable_recursion_pending();
            std::error_code fe;
            if (it->is_symlink(fe) || !it->is_regular_file(fe)) continue;
            if (++seen > 5000) break;
            const std::string name = PathToUtf8(it->path().filename());
            const std::string low = lower(name);
            if (low.size() > 4 && low.compare(low.size() - 4, 4, ".rap") == 0 && Ps3Plain_RapContentId(name) == contentId)
            {
                Ps3Bytes b;
                if (read(it->path(), 16, b) && b.size() == 16)
                {
                    out.kind = Ps3Licence::Kind::Rap;
                    out.rap = std::move(b);
                    out.contentId = contentId;
                    return true;
                }
            }
            if (low.size() > 4 && low.compare(low.size() - 4, 4, ".rif") == 0)
            {
                Ps3Bytes b;
                if (!read(it->path(), 0x400, b) || Ps3Plain_RifContentId(b) != contentId) { WipeBytes(b.data(), b.size()); continue; }
                // its act.dat: in the same folder or a folder above it, no higher than the picked folder's parent
                for (fs::path dir = it->path().parent_path();; dir = dir.parent_path())
                {
                    Ps3Bytes act;
                    for (const char* n : { "act.dat", "ACT.DAT", "Act.dat" })
                    {
                        // only a real file: a link is never followed (ps3_plain.h), wherever it points
                        std::error_code se;
                        if (!fs::is_regular_file(fs::symlink_status(dir / n, se))) continue;
                        if (read(dir / n, 0x4000, act) && act.size() >= 0x810) break;
                        WipeBytes(act.data(), act.size());
                        act.clear();
                    }
                    if (!act.empty())
                    {
                        out.kind = Ps3Licence::Kind::Rif;
                        out.rif = std::move(b);
                        out.actdat = std::move(act);
                        out.contentId = contentId;
                        return true;
                    }
                    if (dir == stop || !dir.has_parent_path() || dir.parent_path() == dir) break;
                }
                WipeBytes(b.data(), b.size());
            }
        }
    }
    return false;
#endif
}

// ---- locked disc images ----
std::vector<Ps3DiscRegion> Ps3Disc_Regions(const uint8_t* s0, size_t size)
{
    std::vector<Ps3DiscRegion> v;
    if (!s0 || size < 2048) return v;
    auto be = [&](size_t at) { return (uint32_t)s0[at] << 24 | s0[at + 1] << 16 | s0[at + 2] << 8 | s0[at + 3]; };
    const uint32_t open = be(0);
    if (open == 0 || open > 255) return v;
    for (uint32_t i = 0; i < open; i++)
    {
        const uint32_t first = be(8 + 8 * i), last = be(12 + 8 * i);
        if (last < first || (!v.empty() && first <= v.back().last)) return {};
        if (!v.empty() && first > v.back().last + 1) v.push_back({ v.back().last + 1, first - 1, true });
        v.push_back({ first, last, false });
    }
    if (v.front().first != 0) return {};
    return v;
}

bool Ps3Disc_IsLockedSector(const std::vector<Ps3DiscRegion>& regions, uint32_t lba)
{
    for (const Ps3DiscRegion& r : regions)
        if (lba >= r.first && lba <= r.last) return r.locked;
    return false;   // past the last open region: the image ends there
}

bool Ps3Disc_KeyFromFile(const Ps3Bytes& file, std::vector<uint8_t>& key)
{
    key.clear();
    if (file.size() == 16)   // the raw 16 bytes
    {
        key = file;
        return true;
    }
    if (file.size() > 256) return false;   // no text form of 32 hex digits is that long
    std::string text(file.begin(), file.end());
    const bool good = Ps3Disc_ParseKey(text, key);
    WipeBytes(text.data(), text.size());
    return good;
}

bool Ps3Disc_ParseKey(const std::string& text, std::vector<uint8_t>& key)
{
    key.clear();
    // typed or text: always 32 hex digits (spaces and '-' between them allowed); 16 typed characters are never raw bytes
    // (the digits go straight into the key, so that no copy of them stays behind)
    uint8_t bytes[16] = {};
    size_t digits = 0;
    bool good = true;
    for (char c : text)
    {
        if (std::isxdigit((unsigned char)c))
        {
            const int v = std::isdigit((unsigned char)c) ? c - '0' : std::tolower((unsigned char)c) - 'a' + 10;
            if (digits < 32) bytes[digits / 2] = (uint8_t)(bytes[digits / 2] << 4 | v);
            digits++;
        }
        else if (!std::isspace((unsigned char)c) && c != '-') good = false;
    }
    good = good && digits == 32;
    if (good) key.assign(bytes, bytes + 16);
    WipeBytes(bytes, sizeof(bytes));
    return good;
}

bool Ps3Disc_DecryptSector(const std::vector<uint8_t>& discKey, uint32_t lba, uint8_t* sector)
{
#if RECOMP_PLAYER_KEYS
    if (discKey.size() != 16) return false;
    uint8_t iv[16] = {};
    iv[12] = (uint8_t)(lba >> 24); iv[13] = (uint8_t)(lba >> 16); iv[14] = (uint8_t)(lba >> 8); iv[15] = (uint8_t)lba;
    CbcDecrypt(discKey.data(), 128, iv, sector, 2048);
    return true;
#else
    (void)discKey; (void)lba; (void)sector;
    return false;
#endif
}

bool Ps3Disc_KeyOpens(const std::vector<uint8_t>& discKey, uint32_t lba, const uint8_t* sector, const uint8_t* expect, size_t n)
{
    if (n < 4 || n > 2048) return false;   // fewer than 4 known bytes would let almost any key through (0: every key)
    uint8_t copy[2048];
    std::memcpy(copy, sector, 2048);
    const bool ok = Ps3Disc_DecryptSector(discKey, lba, copy) && std::memcmp(copy, expect, n) == 0;
    WipeBytes(copy, sizeof(copy));
    return ok;
}
