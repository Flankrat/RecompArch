// SPDX-License-Identifier: GPL-3.0-or-later
// Tests for ps3_plain (the PS3's locked programs, downloads and disc images at install). Every key, licence, console ID and
// disc key here is MADE UP at run time (bytes from a counter); no real value is in this file. The test makes its own locked
// files with those values (an encrypter that exists only here) and checks that the module opens them, names what is missing,
// and refuses wrong values, other games' licences and damaged files. The AES checks use FIPS-197's own example vectors.
#include "ps3_plain.h"
#include "player_key.h"
#include "platform/utf8_path.h"
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>
#if RECOMP_PLAYER_KEYS
#include "ps3_aes.h"
#endif

static int g_failed = 0, g_checks = 0;
#define CHECK(x) do { g_checks++; if (!(x)) { g_failed++; std::printf("FAILED line %d: %s\n", __LINE__, #x); } } while (0)

using Bytes = std::vector<uint8_t>;

// zlib streams made by Python's zlib (level 9) of the texts below: a dynamic-Huffman block and a fixed-Huffman block
static const uint8_t kDynamic[] = { 0x78, 0xda, 0xbd, 0xd4, 0xc1, 0x0d, 0x82, 0x50, 0x14, 0x44, 0xd1, 0x56, 0x5e, 0x03, 0x24, 0xce, 0x3c, 0x11, 0x8c, 0x4d, 0x98, 0x58, 0xc1, 0x4f, 0xf8, 0xb2, 0xfa, 0x40, 0x40, 0xfb, 0x77, 0x63, 0x01, 0x77, 0xc5, 0xfe, 0xae, 0x4e, 0x26, 0x73, 0xd4, 0xb9, 0xd5, 0xe5, 0x13, 0x97, 0x58, 0xdf, 0x51, 0xa2, 0x95, 0xa9, 0x76, 0xdf, 0x2d, 0x9e, 0xaf, 0x8c, 0x6d, 0x5f, 0xe7, 0xbd, 0xb4, 0x47, 0x1c, 0xff, 0x46, 0xa0, 0x31, 0x68, 0x12, 0x34, 0x57, 0xd0, 0xf4, 0xa0, 0xb9, 0x81, 0x66, 0x00, 0xcd, 0x08, 0x9a, 0x3b, 0x31, 0x44, 0xd0, 0x44, 0x5a, 0x84, 0x5a, 0xc4, 0x5a, 0x04, 0x5b, 0x44, 0x5b, 0x84, 0x5b, 0xc4, 0x5b, 0x04, 0x5c, 0x44, 0xdc, 0x44, 0xdc, 0x68, 0xdb, 0x44, 0xdc, 0x44, 0xdc, 0x44, 0xdc, 0x44, 0xdc, 0x44, 0xdc, 0x44, 0xdc, 0x44, 0xdc, 0x44, 0x3c, 0x89, 0x78, 0x12, 0xf1, 0x44, 0x77, 0x42, 0xc4, 0x93, 0x88, 0x27, 0x11, 0x4f, 0x22, 0x7e, 0xc6, 0x9d, 0xfe, 0x00, 0x68, 0xc2, 0xe2, 0xaa };
static const uint8_t kFixed[] = { 0x78, 0xda, 0x0b, 0x08, 0x36, 0x56, 0x28, 0x49, 0x2d, 0x2e, 0x51, 0x28, 0x4e, 0x4d, 0xcf, 0x4d, 0xcd, 0x2b, 0xd1, 0x51, 0x48, 0xcb, 0xac, 0x48, 0x4d, 0x51, 0x48, 0xce, 0x4f, 0x49, 0x2d, 0xd6, 0x53, 0x08, 0xa0, 0x48, 0x1a, 0x00, 0xdd, 0xad, 0x1f, 0xe4 };
static Bytes DynamicText()
{
    std::string s;
    char buf[64];
    for (int i = 0; i < 40; i++) { std::snprintf(buf, sizeof(buf), "segment %d of a made-up PS3 program; ", i % 37); s += buf; }
    return Bytes(s.begin(), s.end());
}
static Bytes FixedText()
{
    std::string s;
    for (int i = 0; i < 3; i++) s += "PS3 test segment, fixed codes. ";
    return Bytes(s.begin(), s.end());
}

// ---- made-up bytes ----
static uint32_t g_seed = 0x1234567u;
[[maybe_unused]] static Bytes MadeUp(size_t n)
{
    Bytes v(n);
    for (auto& b : v) { g_seed = g_seed * 1103515245u + 12345u; b = (uint8_t)(g_seed >> 16); }
    return v;
}

static void Put(Bytes& b, size_t at, uint64_t v, int n)
{
    if (b.size() < at + n) b.resize(at + n);
    for (int i = 0; i < n; i++) b[at + i] = (uint8_t)(v >> (8 * (n - 1 - i)));
}

// ---- a small PS3 program: ELF header, two program segments, one section header ----
struct Elf { Bytes file; Bytes seg[2]; };
static Elf MakeElf(const Bytes& seg0, const Bytes& seg1)
{
    Elf e;
    e.seg[0] = seg0;
    e.seg[1] = seg1;
    Bytes& f = e.file;
    f.assign(0x40, 0);
    std::memcpy(f.data(), "\x7f" "ELF", 4);
    f[4] = 2; f[5] = 2; f[6] = 1;            // 64-bit, big-endian
    Put(f, 0x10, 2, 2);                      // executable
    Put(f, 0x12, 21, 2);                     // PowerPC 64
    Put(f, 0x14, 1, 4);
    Put(f, 0x20, 0x40, 8);                   // program headers right after
    const uint64_t off0 = 0x100, off1 = (off0 + seg0.size() + 15) & ~15ull, shoff = (off1 + seg1.size() + 15) & ~15ull;
    Put(f, 0x28, shoff, 8);
    Put(f, 0x34, 0x40, 2); Put(f, 0x36, 0x38, 2); Put(f, 0x38, 2, 2); Put(f, 0x3A, 0x40, 2); Put(f, 0x3C, 1, 2);
    const uint64_t offs[2] = { off0, off1 };
    for (int i = 0; i < 2; i++)
    {
        const size_t ph = 0x40 + i * 0x38;
        Put(f, ph, 1, 4); Put(f, ph + 4, 5, 4); Put(f, ph + 8, offs[i], 8); Put(f, ph + 0x10, 0x10000 * (i + 1), 8);
        Put(f, ph + 0x20, e.seg[i].size(), 8); Put(f, ph + 0x28, e.seg[i].size() + 0x20, 8); Put(f, ph + 0x30, 0x10, 8);
    }
    f.resize(shoff + 0x40, 0);
    for (int i = 0; i < 2; i++) std::memcpy(f.data() + offs[i], e.seg[i].data(), e.seg[i].size());
    Put(f, shoff + 4, 1, 4);                 // one section header (contents don't matter here)
    Put(f, shoff + 0x18, off0, 8);
    return e;
}

// ---- the test's own encrypter: what a locked SELF looks like, made with made-up values ----
struct SelfSpec
{
    uint32_t programType = 4;   // 4 application, 8 NPDRM
    uint16_t revision = 0x0A;
    bool npdrm = false;
    uint32_t drmType = 2;
    std::string contentId;
    bool compress0 = false;     // segment 0 as the dynamic zlib stream (its text must be segment 0)
    const uint8_t* erk = nullptr;
    const uint8_t* riv = nullptr;
    const uint8_t* klic = nullptr;   // NPDRM: the klicensee (before the klic_key step)
    const uint8_t* klicKey = nullptr;
    size_t padSeg1 = 0;         // extra bytes in segment 1's data: not the length its program header states
    size_t cutSeg1 = 0;         // bytes missing from segment 1's data: shorter than its program header states
    uint32_t keyCount = 4;      // how many keys and IVs the header says its list has (segment 1 uses number 2 and IV number 3)
    bool versionEntry = true;   // a third entry of another type (a version entry), which isn't a program segment
};
static Bytes MakeSelf(const Elf& e, const SelfSpec& sp, uint16_t fakeRevision = 0)
{
    Bytes f(0x20, 0);
    std::memcpy(f.data(), "SCE\0", 4);
    Put(f, 4, 2, 4);
    Put(f, 8, fakeRevision ? fakeRevision : sp.revision, 2);
    Put(f, 0x0A, 1, 2);
    const uint64_t ext = 0x20, prog = 0x70, elf = 0x90, phdr = 0xD0, segext = phdr + 2 * 0x38, supp = segext + 2 * 0x20;
    const uint64_t suppSize = sp.npdrm ? 0x90 : 0;
    const uint64_t shdr = supp + suppSize;
    uint64_t meta = (shdr + 0x40 + 15) & ~15ull;
    Put(f, ext, 3, 8); Put(f, ext + 8, prog, 8); Put(f, ext + 0x10, elf, 8); Put(f, ext + 0x18, phdr, 8); Put(f, ext + 0x20, shdr, 8);
    Put(f, ext + 0x28, segext, 8); Put(f, ext + 0x30, 0, 8); Put(f, ext + 0x38, supp, 8); Put(f, ext + 0x40, suppSize, 8);
    Put(f, prog, 0x1010000001000003ull, 8); Put(f, prog + 8, 0x01000002, 4); Put(f, prog + 0x0C, sp.programType, 4);
    f.resize(elf + 0x40);
    std::memcpy(f.data() + elf, e.file.data(), 0x40);
    f.resize(phdr + 2 * 0x38);
    std::memcpy(f.data() + phdr, e.file.data() + 0x40, 2 * 0x38);
    if (sp.npdrm)
    {
        Put(f, supp, 3, 4); Put(f, supp + 4, 0x90, 4); Put(f, supp + 8, 0, 8);
        f.resize(supp + 0x90, 0);
        std::memcpy(f.data() + supp + 0x10, "NPD\0", 4);
        Put(f, supp + 0x14, 1, 4); Put(f, supp + 0x18, sp.drmType, 4); Put(f, supp + 0x1C, 1, 4);
        std::memcpy(f.data() + supp + 0x20, sp.contentId.data(), sp.contentId.size());
    }
    f.resize(shdr + 0x40, 0);
    uint64_t shoff = 0;
    for (int i = 0; i < 8; i++) shoff = shoff << 8 | e.file[0x28 + i];
    std::memcpy(f.data() + shdr, e.file.data() + shoff, 0x40);
    // segment data (after the header part): segment 0 maybe compressed
    Bytes data[2] = { e.seg[0], e.seg[1] };
    uint32_t comp[2] = { 1, 1 };
    if (sp.compress0) { data[0].assign(kDynamic, kDynamic + sizeof(kDynamic)); comp[0] = 2; }
    if (fakeRevision)
    {
        // a fake SELF: segment extended headers point at the data in the clear; no encrypted part
        const uint64_t at0 = meta, at1 = (at0 + data[0].size() + 15) & ~15ull;
        const uint64_t at[2] = { at0, at1 };
        for (int i = 0; i < 2; i++) { Put(f, segext + i * 0x20, at[i], 8); Put(f, segext + i * 0x20 + 8, data[i].size(), 8); Put(f, segext + i * 0x20 + 0x10, comp[i], 4); }
        Put(f, 0x0C, meta - 0x20, 4); Put(f, 0x10, meta, 8); Put(f, 0x18, e.file.size(), 8);
        f.resize(at1 + data[1].size(), 0);
        for (int i = 0; i < 2; i++) std::memcpy(f.data() + at[i], data[i].data(), data[i].size());
        return f;
    }
#if !RECOMP_PLAYER_KEYS
    return {};   // only fake SELFs without player keys
#else
    // the encrypted header part: meta info, certification header, 2 segment entries, 4 keys
    if (sp.padSeg1) data[1].resize(data[1].size() + sp.padSeg1, 0x77);
    if (sp.cutSeg1) data[1].resize(data[1].size() - sp.cutSeg1);
    const uint32_t entries = sp.versionEntry ? 3 : 2;
    const uint64_t cert = meta + 0x40, segs = cert + 0x20, keys = segs + entries * 0x30, headerLen = keys + 4 * 16;
    const uint64_t at0 = headerLen, at1 = (at0 + data[0].size() + 15) & ~15ull;
    const uint64_t at[2] = { at0, at1 };
    Put(f, 0x0C, meta - 0x20, 4); Put(f, 0x10, headerLen, 8); Put(f, 0x18, e.file.size(), 8);
    f.resize(headerLen, 0);
    Bytes metaKey = MadeUp(16), metaIv = MadeUp(16);
    std::memcpy(f.data() + meta, metaKey.data(), 16);
    std::memcpy(f.data() + meta + 0x20, metaIv.data(), 16);
    Put(f, cert, 0, 8); Put(f, cert + 8, 1, 4); Put(f, cert + 0x0C, entries, 4); Put(f, cert + 0x10, sp.keyCount, 4);
    if (sp.versionEntry)
    {
        // type 3 (version), id 0, not encrypted: 16 bytes of the header part itself; must not land in the ELF
        const uint64_t v = segs + 2 * 0x30;
        Put(f, v, 0x20, 8); Put(f, v + 8, 0x10, 8); Put(f, v + 0x10, 3, 4); Put(f, v + 0x14, 0, 4);
        Put(f, v + 0x18, 2, 4); Put(f, v + 0x20, 1, 4); Put(f, v + 0x24, 0xFFFFFFFFu, 4); Put(f, v + 0x28, 0xFFFFFFFFu, 4); Put(f, v + 0x2C, 1, 4);
    }
    Bytes segKeys = MadeUp(4 * 16);
    for (int i = 0; i < 2; i++)
    {
        const uint64_t s = segs + i * 0x30;
        Put(f, s, at[i], 8); Put(f, s + 8, data[i].size(), 8); Put(f, s + 0x10, 2, 4); Put(f, s + 0x14, i, 4);
        Put(f, s + 0x18, 2, 4); Put(f, s + 0x1C, 0, 4); Put(f, s + 0x20, 3, 4); Put(f, s + 0x24, 2 * i, 4); Put(f, s + 0x28, 2 * i + 1, 4);
        Put(f, s + 0x2C, comp[i], 4);
    }
    std::memcpy(f.data() + keys, segKeys.data(), segKeys.size());
    f.resize(at1 + data[1].size(), 0);
    for (int i = 0; i < 2; i++)
    {
        Bytes d = data[i];
        ps3aes::Ctr(segKeys.data() + 32 * i, segKeys.data() + 32 * i + 16, d.data(), d.size());
        std::memcpy(f.data() + at[i], d.data(), d.size());
    }
    // the rest of the header part in counter mode with the meta key, then the meta info itself
    ps3aes::Ctr(metaKey.data(), metaIv.data(), f.data() + cert, headerLen - cert);
    ps3aes::CbcEncrypt(sp.erk, 256, sp.riv, f.data() + meta, 0x40);
    if (sp.npdrm)
    {
        uint8_t k[16], zero[16] = {};
        std::memcpy(k, sp.klic, 16);
        ps3aes::EcbDecrypt(sp.klicKey, k);
        ps3aes::CbcEncrypt(k, 128, zero, f.data() + meta, 0x40);
    }
    return f;
#endif
}

#if RECOMP_PLAYER_KEYS

// The test's own reading of the .rap step, on whole numbers instead of ps3_plain.cpp's byte loops (to catch a slip in either):
// the 16 bytes, taken in the order the list gives, are one little-endian 128-bit number, kept as two 64-bit halves.
struct Wide { uint64_t lo = 0, hi = 0; };
static Wide Gather(const Bytes& b, const Bytes& order)
{
    Wide w;
    for (int i = 0; i < 16; i++) (i < 8 ? w.lo : w.hi) |= (uint64_t)b[order[i]] << (8 * (i % 8));
    return w;
}
static Bytes RapKlic(const Bytes& rap, const Bytes& init, const Bytes& order, const Bytes& mask, const Bytes& amount)
{
    Bytes v = rap;
    ps3aes::EcbDecrypt(init.data(), v.data());
    Wide x = Gather(v, order);
    const Wide m = Gather(mask, order), d = Gather(amount, order);
    for (int round = 0; round < 5; round++)
    {
        x = { x.lo ^ m.lo, x.hi ^ m.hi };
        x = { x.lo ^ x.lo << 8, x.hi ^ (x.hi << 8 | x.lo >> 56) };       // every byte XOR the one before it
        x = { x.lo - d.lo, x.hi - d.hi - (x.lo < d.lo ? 1u : 0u) };      // one 128-bit subtraction
    }
    for (int i = 0; i < 16; i++) v[order[i]] = (uint8_t)((i < 8 ? x.lo : x.hi) >> (8 * (i % 8)));
    return v;
}
#endif

int main()
{
    const Elf elf = MakeElf(DynamicText(), Bytes(0x234, 0x5A));
    std::vector<std::string> missing;
    Bytes plain;
    Ps3Licence none;

    // ---- every build: what a file is, plain ELF, fake SELF, licence names, zlib ----
    CHECK(Ps3Plain_Kind(elf.file) == Ps3FileKind::PlainElf);
    CHECK(Ps3Plain_Decrypt(elf.file, {}, none, plain, missing) == Ps3Decrypt::Ok && plain == elf.file);
    CHECK(Ps3Plain_Kind(Bytes(100, 0)) == Ps3FileKind::Other);
    // any file that isn't a PS3 program: its own result and a neutral sentence (not "encrypted"), in every build
    CHECK(Ps3Plain_Decrypt(Bytes(4096, 'A'), {}, none, plain, missing) == Ps3Decrypt::NotAProgram && plain.empty());
    CHECK(Ps3Plain_DecryptMessage(Ps3Decrypt::NotAProgram, {}).find("encrypted") == std::string::npos &&
          Ps3Plain_DecryptMessage(Ps3Decrypt::NotAProgram, {}).find("isn't a PS3") != std::string::npos);
    CHECK(Ps3Plain_RapContentId("C:/x/UP0001-BLUS12345_00-ABCDEFGHIJKLMNOP.rap") == "UP0001-BLUS12345_00-ABCDEFGHIJKLMNOP");
    CHECK(Ps3Plain_RapContentId("UP0001-BLUS12345_00-ABCDEFGHIJKLMNOP.RAP") == "UP0001-BLUS12345_00-ABCDEFGHIJKLMNOP");
    CHECK(Ps3Plain_RapContentId("game.rap").empty() && Ps3Plain_RapContentId("UP0001-BLUS12345_00-ABCDEFGHIJKLMNOP.rif").empty());
    {
        Bytes rif(0x98, 0);
        const char* id = "EP0002-BLES54321_00-ZYXWVUTSRQPONMLK";
        std::memcpy(rif.data() + 0x10, id, 36);
        CHECK(Ps3Plain_RifContentId(rif) == id);
        CHECK(Ps3Plain_RifContentId(Bytes(0x97, 0)).empty());
    }
    {
        // fake SELF with a dynamic-Huffman segment: unwrapped without any key, in every build
        SelfSpec sp;
        sp.compress0 = true;
        const Bytes fake = MakeSelf(elf, sp, 0x8000);
        CHECK(Ps3Plain_Kind(fake) == Ps3FileKind::FakeSelf);
        CHECK(Ps3Plain_Decrypt(fake, {}, none, plain, missing) == Ps3Decrypt::Ok && plain == elf.file);
        Bytes bad = fake;
        bad[bad.size() - 0x234 - 40] ^= 0x10;   // inside the compressed stream: the Adler-32 or the codes catch it
        // (nothing is locked in a fake SELF: damage is "not a program / damaged", never "wrong values")
        CHECK(Ps3Plain_Decrypt(bad, {}, none, plain, missing) == Ps3Decrypt::NotAProgram && plain.empty());
        // headers asking for a huge program (a few bytes could ask for gigabytes): refused before anything is allocated.
        // The fake SELF's copy of the ELF header is at 0x90, its program headers at 0xD0 (MakeSelf).
        // The limit follows the file: 16 MB + 1032 times its size, and never more than 256 MB.
        const uint64_t cap = (16ull << 20) + 1032 * (uint64_t)fake.size(), most = 256ull << 20;
        for (uint64_t big : std::vector<uint64_t>{ 0x7FFFF000ull, most, cap, cap - 0x10 + 1, 0xFFFFFFFFFFFFFFF0ull })
        {
            Bytes t = fake;
            Put(t, 0xD0 + 0x08, big, 8);   // program header 0: p_offset
            CHECK(Ps3Plain_Decrypt(t, {}, none, plain, missing) == Ps3Decrypt::NotAProgram && plain.empty());
            t = fake;
            Put(t, 0x90 + 0x20, big, 8);   // e_phoff (where the program headers go in the ELF)
            CHECK(Ps3Plain_Decrypt(t, {}, none, plain, missing) == Ps3Decrypt::NotAProgram && plain.empty());
            t = fake;
            Put(t, 0x90 + 0x28, big, 8);   // e_shoff (where the section headers go)
            CHECK(Ps3Plain_Decrypt(t, {}, none, plain, missing) == Ps3Decrypt::NotAProgram && plain.empty());
            t = fake;
            Put(t, 0xD0 + 0x38 + 0x20, big, 8);   // program header 1: p_filesz
            CHECK(Ps3Plain_Decrypt(t, {}, none, plain, missing) == Ps3Decrypt::NotAProgram && plain.empty());
        }
        {
            // a place well inside the limit still works (only the size of the result changes)
            Bytes t = fake;
            Put(t, 0x90 + 0x28, 0x20000, 8);
            CHECK(Ps3Plain_Decrypt(t, {}, none, plain, missing) == Ps3Decrypt::Ok && plain.size() == 0x20000 + 0x40);
            Put(t, 0x90 + 0x28, cap - 0x40, 8);   // the section header ends exactly at the limit, then one byte past it
            CHECK(Ps3Plain_Decrypt(t, {}, none, plain, missing) == Ps3Decrypt::Ok && plain.size() == cap);
            Put(t, 0x90 + 0x28, cap - 0x40 + 1, 8);
            CHECK(Ps3Plain_Decrypt(t, {}, none, plain, missing) == Ps3Decrypt::NotAProgram && plain.empty());
            t.resize(300 << 10);   // a larger file may grow to more ...
            CHECK(Ps3Plain_Decrypt(t, {}, none, plain, missing) == Ps3Decrypt::Ok && plain.size() == cap + 1);
            Put(t, 0x90 + 0x28, most - 0x40 + 1, 8);   // ... but not past 256 MB (16 MB + 1032 * 300 KB would be more)
            CHECK(Ps3Plain_Decrypt(t, {}, none, plain, missing) == Ps3Decrypt::NotAProgram && plain.empty());
        }
        // a segment shorter than its program header states (the segment extended header of segment 1 at 0x140): refused
        {
            const size_t segext = 0xD0 + 2 * 0x38;
            Bytes t = fake;
            uint64_t sz = 0;
            for (int i = 0; i < 8; i++) sz = sz << 8 | t[segext + 0x20 + 8 + i];
            Put(t, segext + 0x20 + 8, sz - 16, 8);
            CHECK(Ps3Plain_Decrypt(t, {}, none, plain, missing) == Ps3Decrypt::NotAProgram && plain.empty());
        }
        // the program-header table past the end of the file: not a readable SELF at all
        {
            Bytes t = fake;
            Put(t, 0x20 + 0x18, t.size() - 0x38, 8);   // extended header: where the program headers are (2 of 0x38 bytes)
            CHECK(Ps3Plain_Kind(t) == Ps3FileKind::Other);
            CHECK(Ps3Plain_Decrypt(t, {}, none, plain, missing) == Ps3Decrypt::NotAProgram && plain.empty());
        }
        // a locked SELF (the same file, but a real key revision instead of the fake one): without player keys it is
        // refused politely ("this version doesn't read it"); with them, these made-up bytes don't decrypt
        {
            Bytes t = fake;
            Put(t, 8, 0x0A, 2);
            CHECK(Ps3Plain_Kind(t) == Ps3FileKind::Self);
            const Ps3Decrypt r = Ps3Plain_Decrypt(t, {}, none, plain, missing);
#if RECOMP_PLAYER_KEYS
            CHECK(r == Ps3Decrypt::MissingValues && plain.empty());
#else
            CHECK(r == Ps3Decrypt::NotSupported && plain.empty() && missing.empty());
            CHECK(Ps3Plain_DecryptMessage(r, missing).find("encrypted") != std::string::npos);
#endif
        }
        for (size_t cut : std::vector<size_t>{ 0x20, 0x90, fake.size() / 2, fake.size() - 1 })
        {
            Bytes t(fake.begin(), fake.begin() + cut);
            Ps3Decrypt r = Ps3Plain_Decrypt(t, {}, none, plain, missing);
            CHECK(r != Ps3Decrypt::Ok && plain.empty());
        }
        // the fixed-Huffman stream as segment 0
        const Elf e2 = MakeElf(FixedText(), Bytes(16, 1));
        Bytes f2 = MakeSelf(e2, SelfSpec{}, 0x8000);
        // swap segment 0's data for the compressed stream by hand: segment extended header 0
        const size_t segext = 0xD0 + 2 * 0x38;
        uint64_t at0 = 0;
        for (int i = 0; i < 8; i++) at0 = at0 << 8 | f2[segext + i];
        Bytes f3(f2.begin(), f2.begin() + (size_t)at0);
        f3.insert(f3.end(), kFixed, kFixed + sizeof(kFixed));
        const size_t at1 = (f3.size() + 15) & ~(size_t)15;
        f3.resize(at1, 0);
        f3.insert(f3.end(), e2.seg[1].begin(), e2.seg[1].end());
        Put(f3, segext + 8, sizeof(kFixed), 8); Put(f3, segext + 0x10, 2, 4); Put(f3, segext + 0x20, at1, 8);
        CHECK(Ps3Plain_Decrypt(f3, {}, none, plain, missing) == Ps3Decrypt::Ok && plain == e2.file);
    }
    {
        // the key names: none twice, each with a size the decryption can use, and the file check refuses a wrong length
        auto names = Ps3Plain_KeyNames();
        CHECK(names.size() == 109);
        bool unique = true, sizes = true;
        for (size_t i = 0; i < names.size(); i++)
        {
            for (size_t j = i + 1; j < names.size(); j++) unique &= names[i].first != names[j].first;
            sizes &= names[i].second == 16 || names[i].second == 32;
            CHECK(names[i].first.compare(0, 4, "ps3_") == 0);
        }
        CHECK(unique && sizes);
        NamedKeys v;
        std::string error;
        v["ps3_app_0a_erk"] = Bytes(16, 1);
        CHECK(!Ps3Plain_CheckValues(v, error) && error.find("ps3_app_0a_erk") != std::string::npos);
        v["ps3_app_0a_erk"] = Bytes(32, 1);
        v["ps3_future_value"] = Bytes(3, 1);   // a name we don't know: kept, not checked
        error.clear();
        CHECK(Ps3Plain_CheckValues(v, error) && error.empty());
    }
    {
        // disc regions: open 0-1, locked 2-9, open 10-19
        uint8_t s0[2048] = {};
        auto be = [&](size_t at, uint32_t v) { s0[at] = (uint8_t)(v >> 24); s0[at + 1] = (uint8_t)(v >> 16); s0[at + 2] = (uint8_t)(v >> 8); s0[at + 3] = (uint8_t)v; };
        be(0, 2); be(8, 0); be(12, 1); be(16, 10); be(20, 19);
        auto r = Ps3Disc_Regions(s0, sizeof(s0));
        CHECK(r.size() == 3 && r[1].locked && r[1].first == 2 && r[1].last == 9 && !r[0].locked && !r[2].locked);
        CHECK(!Ps3Disc_IsLockedSector(r, 1) && Ps3Disc_IsLockedSector(r, 2) && Ps3Disc_IsLockedSector(r, 9) && !Ps3Disc_IsLockedSector(r, 10));
        be(16, 1);   // overlapping: not a region list
        CHECK(Ps3Disc_Regions(s0, sizeof(s0)).empty());
        std::vector<uint8_t> key;
        CHECK(Ps3Disc_ParseKey("00112233445566778899AABBCCDDEEFF\n", key) && key.size() == 16 && key[15] == 0xFF);
        CHECK(!Ps3Disc_ParseKey("0011", key) && !Ps3Disc_ParseKey("zz112233445566778899AABBCCDDEEFF", key));
        // typed text is always hex: 16 typed characters (half the digits) are refused, never taken as raw bytes
        CHECK(!Ps3Disc_ParseKey("0123456789abcdef", key) && key.empty());
        CHECK(Ps3Disc_ParseKey("00112233-44556677 8899aabb-ccddeeff", key) && key.size() == 16 && key[4] == 0x44);
        // a .dkey file: exactly 16 bytes are the raw key; otherwise its text is read as hex digits
        Bytes raw16(16);
        for (int i = 0; i < 16; i++) raw16[i] = (uint8_t)(0xF0 + i);
        CHECK(Ps3Disc_KeyFromFile(raw16, key) && key == raw16);
        const std::string text = "00112233445566778899AABBCCDDEEFF\r\n";
        CHECK(Ps3Disc_KeyFromFile(Bytes(text.begin(), text.end()), key) && key.size() == 16 && key[15] == 0xFF);
        CHECK(!Ps3Disc_KeyFromFile(Bytes(15, 1), key) && !Ps3Disc_KeyFromFile(Bytes(17, 1), key) && !Ps3Disc_KeyFromFile(Bytes(), key));
        CHECK(!Ps3Disc_KeyFromFile(Bytes(4096, '0'), key));
        // too few known bytes to tell a right disc key from a wrong one: never "it opens"
        uint8_t sec[2048] = {};
        CHECK(!Ps3Disc_KeyOpens(raw16, 0, sec, sec, 0) && !Ps3Disc_KeyOpens(raw16, 0, sec, sec, 3));
    }

#if !RECOMP_PLAYER_KEYS
    {
        // without player keys: nothing decrypts, and the key file isn't asked for
        uint8_t sector[2048] = {};
        CHECK(!Ps3Disc_DecryptSector(std::vector<uint8_t>(16, 1), 5, sector));
        CHECK(!PlayerKey_Supported());
        CHECK(Ps3Plain_DecryptMessage(Ps3Decrypt::NotSupported, {}).find("doesn't read") != std::string::npos);
    }
#else
    {
        // AES: FIPS-197 appendix C.1 (128-bit key) and C.3 (256-bit key)
        uint8_t key[32], b[16];
        for (int i = 0; i < 32; i++) key[i] = (uint8_t)i;
        for (int i = 0; i < 16; i++) b[i] = (uint8_t)(i * 0x11);
        ps3aes::EcbEncrypt(key, b);
        static const uint8_t c128[16] = { 0x69, 0xc4, 0xe0, 0xd8, 0x6a, 0x7b, 0x04, 0x30, 0xd8, 0xcd, 0xb7, 0x80, 0x70, 0xb4, 0xc5, 0x5a };
        CHECK(std::memcmp(b, c128, 16) == 0);
        ps3aes::EcbDecrypt(key, b);
        CHECK(b[0] == 0x00 && b[15] == 0xFF);
        ps3aes::Aes a256(key, 256);
        a256.Encrypt(b);
        static const uint8_t c256[16] = { 0x8e, 0xa2, 0xb7, 0xca, 0x51, 0x67, 0x45, 0xbf, 0xea, 0xfc, 0x49, 0x90, 0x4b, 0x49, 0x60, 0x89 };
        CHECK(std::memcmp(b, c256, 16) == 0);
        a256.Decrypt(b);
        CHECK(b[1] == 0x11 && b[15] == 0xFF);
        // counter mode and CBC: NIST SP 800-38A F.5.5 (two blocks: the counter's carry into the next byte) and F.2.6, with
        // its 256-bit example key (its 128-bit example key is left out on purpose: test_no_console_keys-style scans flag it)
        auto hex = [](const char* h) { Bytes v; for (size_t i = 0; h[i] && h[i + 1]; i += 2) v.push_back((uint8_t)std::stoi(std::string(h + i, 2), nullptr, 16)); return v; };
        const Bytes nk = hex("603deb1015ca71be2b73aef0857d77811f352c073b6108d72d9810a30914dff4");
        Bytes d = hex("6bc1bee22e409f96e93d7e117393172aae2d8a571e03ac9c9eb76fac45af8e51");
        {
            // (Ctr is 128-bit only, as the PS3 uses it: run the 256-bit counter by hand with the same increment)
            ps3aes::Aes a(nk.data(), 256);
            Bytes ctr = hex("f0f1f2f3f4f5f6f7f8f9fafbfcfdfeff");
            for (size_t off = 0; off < d.size(); off += 16)
            {
                Bytes ks = ctr;
                a.Encrypt(ks.data());
                for (int i = 0; i < 16; i++) d[off + i] ^= ks[i];
                for (int i = 15; i >= 0 && ++ctr[i] == 0; i--) {}
            }
        }
        CHECK(d == hex("601ec313775789a5b7a7f504bbf3d228f443e3ca4d62b59aca84e990cacaf5c5"));
        Bytes c = hex("f58c4c04d6e5f1ba779eabfb5f7bfbd6");
        ps3aes::CbcDecrypt(nk.data(), 256, hex("000102030405060708090a0b0c0d0e0f").data(), c.data(), 16);
        CHECK(c == hex("6bc1bee22e409f96e93d7e117393172a"));
        // the module's own counter mode against the same hand-made counter, 128-bit, over a carry (made-up key)
        Bytes k128 = MadeUp(16), ctr0 = hex("000102030405060708090a0b0c0dfffe"), p1 = MadeUp(64), p2 = p1;
        ps3aes::Ctr(k128.data(), ctr0.data(), p1.data(), p1.size());
        {
            ps3aes::Aes a(k128.data(), 128);
            Bytes ctr = ctr0;
            for (size_t off = 0; off < p2.size(); off += 16)
            {
                Bytes ks = ctr;
                a.Encrypt(ks.data());
                for (int i = 0; i < 16; i++) p2[off + i] ^= ks[i];
                for (int i = 15; i >= 0 && ++ctr[i] == 0; i--) {}
            }
        }
        CHECK(p1 == p2);
    }
    // the made-up key file: a value for every name
    NamedKeys keys;
    for (auto& [name, size] : Ps3Plain_KeyNames()) keys[name] = MadeUp(size);
    {
        // the .rap step's permutation: a made-up order of 0..15
        Bytes p(16);
        for (int i = 0; i < 16; i++) p[i] = (uint8_t)i;
        for (int i = 15; i > 0; i--) { Bytes r = MadeUp(1); std::swap(p[i], p[r[0] % (i + 1)]); }
        keys["ps3_np_rap_pbox"] = p;
    }
    const std::string cid = "UP0001-BLUS12345_00-ABCDEFGHIJKLMNOP";
    {
        // a disc game's program, revision 0x0A, segment 0 compressed
        SelfSpec sp;
        sp.compress0 = true;
        sp.erk = keys["ps3_app_0a_erk"].data();
        sp.riv = keys["ps3_app_0a_riv"].data();
        const Bytes self = MakeSelf(elf, sp);
        CHECK(Ps3Plain_Kind(self) == Ps3FileKind::Self && Ps3Plain_ContentId(self).empty() && !Ps3Plain_NeedsLicence(self));
        CHECK(Ps3Plain_Decrypt(self, keys, none, plain, missing) == Ps3Decrypt::Ok && plain == elf.file && missing.empty());
        // its values missing: both named, nothing else
        NamedKeys k = keys;
        k.erase("ps3_app_0a_erk");
        k.erase("ps3_app_0a_riv");
        CHECK(Ps3Plain_Decrypt(self, k, none, plain, missing) == Ps3Decrypt::MissingValues && plain.empty());
        CHECK(missing.size() == 2 && missing[0] == "ps3_app_0a_erk" && missing[1] == "ps3_app_0a_riv");
        CHECK(Ps3Plain_DecryptMessage(Ps3Decrypt::MissingValues, missing).find("ps3_app_0a_erk, ps3_app_0a_riv") != std::string::npos);
        // a wrong length counts as missing
        k = keys;
        k["ps3_app_0a_riv"] = Bytes(15, 0);
        CHECK(Ps3Plain_Decrypt(self, k, none, plain, missing) == Ps3Decrypt::MissingValues && missing.size() == 1);
        // one wrong byte in either value: refused
        for (const char* n : { "ps3_app_0a_erk", "ps3_app_0a_riv" })
        {
            k = keys;
            k[n][3] ^= 1;
            CHECK(Ps3Plain_Decrypt(self, k, none, plain, missing) == Ps3Decrypt::WrongValues && plain.empty() && missing.empty());
        }
        // another revision's values: refused
        Bytes other = self;
        Put(other, 8, 0x0B, 2);
        CHECK(Ps3Plain_Decrypt(other, keys, none, plain, missing) == Ps3Decrypt::WrongValues && plain.empty());
        // damaged: a byte of the encrypted header part, a byte of each segment
        for (size_t at : std::vector<size_t>{ 0x1F0, self.size() - 0x234 - 30, self.size() - 5 })
        {
            Bytes bad = self;
            bad[at] ^= 0x40;
            Ps3Decrypt r = Ps3Plain_Decrypt(bad, keys, none, plain, missing);
            // the uncompressed segment 1 can't tell a flipped byte (no check inside the program) - the others must
            if (at != self.size() - 5) CHECK(r == Ps3Decrypt::WrongValues && plain.empty());
            else CHECK(r == Ps3Decrypt::Ok && plain != elf.file);
        }
        // a segment whose length isn't what its program header states: refused
        SelfSpec pad = sp;
        pad.padSeg1 = 16;
        CHECK(Ps3Plain_Decrypt(MakeSelf(elf, pad), keys, none, plain, missing) == Ps3Decrypt::WrongValues && plain.empty());
        // ... also when it is shorter
        SelfSpec shortSeg = sp;
        shortSeg.cutSeg1 = 16;
        CHECK(Ps3Plain_Decrypt(MakeSelf(elf, shortSeg), keys, none, plain, missing) == Ps3Decrypt::WrongValues && plain.empty());
        // a segment whose IV number lies just past the key list (its key number is still inside): refused
        SelfSpec shortList = sp;
        shortList.keyCount = 3;
        CHECK(Ps3Plain_Decrypt(MakeSelf(elf, shortList), keys, none, plain, missing) == Ps3Decrypt::WrongValues && plain.empty());
        // cut short anywhere: never Ok, never a crash
        for (size_t cut = 0; cut < self.size(); cut += 7)
        {
            Bytes t(self.begin(), self.begin() + cut);
            CHECK(Ps3Plain_Decrypt(t, keys, none, plain, missing) != Ps3Decrypt::Ok);
        }
    }
    {
        // a free download: needs no licence, only the free value
        SelfSpec sp;
        sp.programType = 8; sp.npdrm = true; sp.drmType = 3; sp.contentId = cid; sp.revision = 0x15;
        sp.erk = keys["ps3_npd_15_erk"].data(); sp.riv = keys["ps3_npd_15_riv"].data();
        sp.klic = keys["ps3_np_klic_free"].data(); sp.klicKey = keys["ps3_np_klic_key"].data();
        const Bytes self = MakeSelf(elf, sp);
        CHECK(Ps3Plain_Kind(self) == Ps3FileKind::NpdrmSelf && Ps3Plain_ContentId(self) == cid && !Ps3Plain_NeedsLicence(self));
        CHECK(Ps3Plain_Decrypt(self, keys, none, plain, missing) == Ps3Decrypt::Ok && plain == elf.file);
        NamedKeys k = keys;
        k.erase("ps3_np_klic_free");
        CHECK(Ps3Plain_Decrypt(self, k, none, plain, missing) == Ps3Decrypt::MissingValues && missing.size() == 1 && missing[0] == "ps3_np_klic_free");
    }
    {
        // a download with its own licence: .rap
        const Bytes rap = MadeUp(16);
        const Bytes klic = RapKlic(rap, keys["ps3_np_rap_init"], keys["ps3_np_rap_pbox"], keys["ps3_np_rap_e1"], keys["ps3_np_rap_e2"]);
        SelfSpec sp;
        sp.programType = 8; sp.npdrm = true; sp.drmType = 2; sp.contentId = cid; sp.revision = 0x15;
        sp.erk = keys["ps3_npd_15_erk"].data(); sp.riv = keys["ps3_npd_15_riv"].data();
        sp.klic = klic.data(); sp.klicKey = keys["ps3_np_klic_key"].data();
        const Bytes self = MakeSelf(elf, sp);
        CHECK(Ps3Plain_NeedsLicence(self));
        CHECK(Ps3Plain_Decrypt(self, keys, none, plain, missing) == Ps3Decrypt::NeedsLicence && plain.empty());
        Ps3Licence l;
        l.kind = Ps3Licence::Kind::Rap;
        l.rap = rap;
        l.contentId = Ps3Plain_RapContentId(cid + ".rap");
        CHECK(Ps3Plain_Decrypt(self, keys, l, plain, missing) == Ps3Decrypt::Ok && plain == elf.file);
        Ps3Licence o = l;
        o.contentId = "UP0001-BLUS99999_00-ABCDEFGHIJKLMNOP";
        CHECK(Ps3Plain_Decrypt(self, keys, o, plain, missing) == Ps3Decrypt::OtherLicence && plain.empty());
        o = l;
        o.rap[0] ^= 1;   // another title's licence under this name
        CHECK(Ps3Plain_Decrypt(self, keys, o, plain, missing) == Ps3Decrypt::WrongValues && plain.empty());
        NamedKeys k = keys;
        k.erase("ps3_np_rap_e2");
        CHECK(Ps3Plain_Decrypt(self, k, l, plain, missing) == Ps3Decrypt::MissingValues && missing.size() == 1 && missing[0] == "ps3_np_rap_e2");
        k = keys;
        k["ps3_np_rap_pbox"][0] = 16;   // not a permutation
        CHECK(Ps3Plain_Decrypt(self, k, l, plain, missing) == Ps3Decrypt::WrongValues);
        k = keys;
        k["ps3_np_rap_pbox"][1] = k["ps3_np_rap_pbox"][0];   // a position twice: not a permutation either
        CHECK(Ps3Plain_Decrypt(self, k, l, plain, missing) == Ps3Decrypt::WrongValues && plain.empty());
        // a .rap holds no content ID, so its name is the only tie to the game: without one it isn't tried
        o = l;
        o.contentId.clear();
        CHECK(Ps3Plain_Decrypt(self, keys, o, plain, missing) == Ps3Decrypt::NeedsLicence && plain.empty());
        // a download whose own content ID is blank (or not a valid one) can't be matched to any licence: refused, not tried
        {
            SelfSpec blank = sp;
            blank.contentId = "";
            const Bytes noId = MakeSelf(elf, blank);
            CHECK(Ps3Plain_Kind(noId) == Ps3FileKind::NpdrmSelf && Ps3Plain_ContentId(noId).empty());
            Ps3Licence emptyRap = l;
            emptyRap.contentId.clear();
            CHECK(Ps3Plain_Decrypt(noId, keys, emptyRap, plain, missing) == Ps3Decrypt::OtherLicence && plain.empty());
            CHECK(Ps3Plain_Decrypt(noId, keys, l, plain, missing) == Ps3Decrypt::OtherLicence && plain.empty());
            Ps3Licence badRif;
            badRif.kind = Ps3Licence::Kind::Rif;
            badRif.rif.assign(0x98, 0);              // its content ID isn't valid either: "" == "" must not pass
            badRif.actdat.assign(0x810, 0);
            CHECK(Ps3Plain_Decrypt(noId, keys, badRif, plain, missing) == Ps3Decrypt::OtherLicence && plain.empty());
            blank.contentId = "UP0001-BLUS12345_00-ABCDEFGHIJKLMN!!";   // 36 characters, but not a content ID
            CHECK(Ps3Plain_Decrypt(MakeSelf(elf, blank), keys, l, plain, missing) == Ps3Decrypt::OtherLicence);
        }
        Ps3Plain_WipeLicence(l);
        CHECK(l.rap.empty() && l.kind == Ps3Licence::Kind::None && l.contentId.empty());
        // many made-up licences: the .rap step's every branch (its borrow) agrees with the test's own reading
        const Elf small = MakeElf(Bytes(32, 3), Bytes(16, 4));
        int agree = 0;
        for (int i = 0; i < 48; i++)
        {
            Ps3Licence li;
            li.kind = Ps3Licence::Kind::Rap;
            li.rap = MadeUp(16);
            li.contentId = cid;   // (a .rap without the name's content ID isn't tried at all)
            const Bytes kl = RapKlic(li.rap, keys["ps3_np_rap_init"], keys["ps3_np_rap_pbox"], keys["ps3_np_rap_e1"], keys["ps3_np_rap_e2"]);
            SelfSpec s2 = sp;
            s2.klic = kl.data();
            s2.versionEntry = false;
            agree += Ps3Plain_Decrypt(MakeSelf(small, s2), keys, li, plain, missing) == Ps3Decrypt::Ok && plain == small.file;
        }
        CHECK(agree == 48);

        // the same game with a .rif, the console's act.dat and its ID (all made up): the klicensee the .rif gives
        Bytes rif(0x98, 0), act(0x10 + 0x800 + 0x200, 0);
        std::memcpy(rif.data() + 0x10, cid.data(), 36);
        const uint32_t entry = 0x2B;
        Bytes index = MadeUp(16);
        index[12] = 0; index[13] = 0; index[14] = 0; index[15] = (uint8_t)entry;
        ps3aes::EcbEncrypt(keys["ps3_np_rif_key"].data(), index.data());
        std::memcpy(rif.data() + 0x40, index.data(), 16);
        Bytes idpsKey = keys["ps3_np_idps_const"];
        ps3aes::EcbEncrypt(keys["ps3_idps"].data(), idpsKey.data());
        Bytes actKey = MadeUp(16), actEntry = actKey;
        ps3aes::EcbEncrypt(idpsKey.data(), actEntry.data());
        std::memcpy(act.data() + 0x10 + entry * 16, actEntry.data(), 16);
        Bytes rifKey = klic;
        ps3aes::EcbEncrypt(actKey.data(), rifKey.data());
        std::memcpy(rif.data() + 0x50, rifKey.data(), 16);
        Ps3Licence r;
        r.kind = Ps3Licence::Kind::Rif;
        r.rif = rif;
        r.actdat = act;
        CHECK(Ps3Plain_Decrypt(self, keys, r, plain, missing) == Ps3Decrypt::Ok && plain == elf.file);
        k = keys;
        k.erase("ps3_idps");
        CHECK(Ps3Plain_Decrypt(self, k, r, plain, missing) == Ps3Decrypt::NeedsLicence && missing.size() == 1 && missing[0] == "ps3_idps");
        CHECK(Ps3Plain_DecryptMessage(Ps3Decrypt::NeedsLicence, missing).find("ps3_idps") != std::string::npos);
        k = keys;
        k["ps3_idps"][0] ^= 1;   // another console's act.dat
        CHECK(Ps3Plain_Decrypt(self, k, r, plain, missing) == Ps3Decrypt::WrongValues && plain.empty());
        Ps3Licence r2 = r;
        std::memcpy(r2.rif.data() + 0x10, "UP0001-BLUS99999_00-ABCDEFGHIJKLMNOP", 36);
        CHECK(Ps3Plain_Decrypt(self, keys, r2, plain, missing) == Ps3Decrypt::OtherLicence);
        r2 = r;
        r2.actdat.resize(0x100);
        CHECK(Ps3Plain_Decrypt(self, keys, r2, plain, missing) == Ps3Decrypt::NeedsLicence);
        // an index past act.dat's table (another console's or a damaged .rif): refused, nothing read past the table
        r2 = r;
        Bytes far = MadeUp(16);
        far[12] = 0; far[13] = 0; far[14] = 0x02; far[15] = 0x00;
        ps3aes::EcbEncrypt(keys["ps3_np_rif_key"].data(), far.data());
        std::memcpy(r2.rif.data() + 0x40, far.data(), 16);
        r2.actdat.resize(0x810);
        CHECK(Ps3Plain_Decrypt(self, keys, r2, plain, missing) == Ps3Decrypt::WrongValues && plain.empty());
        // the table's edge, with an act.dat of exactly 0x10 + 0x80 entries: entry 0x7F (the last) is used and opens the
        // game; entry 0x80 lies just past the end and is refused without reading it (the checkers would see that read)
        for (uint32_t edge : { 0x7Fu, 0x80u })
        {
            Ps3Licence re = r;
            re.actdat = Bytes(0x810, 0);   // a new buffer of exactly 0x810 bytes, so a read past it is seen by the checkers
            Bytes idx = MadeUp(16);
            idx[12] = 0; idx[13] = 0; idx[14] = 0; idx[15] = (uint8_t)edge;
            ps3aes::EcbEncrypt(keys["ps3_np_rif_key"].data(), idx.data());
            std::memcpy(re.rif.data() + 0x40, idx.data(), 16);
            if (edge < 0x80) std::memcpy(re.actdat.data() + 0x10 + edge * 16, actEntry.data(), 16);
            const Ps3Decrypt res = Ps3Plain_Decrypt(self, keys, re, plain, missing);
            if (edge < 0x80) CHECK(res == Ps3Decrypt::Ok && plain == elf.file);
            else CHECK(res == Ps3Decrypt::WrongValues && plain.empty());
        }
    }
    {
        // finding a download's licence where the player keeps the game: by name (.rap) or by the content ID inside (.rif)
        namespace fs = std::filesystem;
        const fs::path root = fs::temp_directory_path() / ("ps3_key_test_" + std::to_string((unsigned)g_seed));
        fs::remove_all(root);
        const fs::path game = root / "games" / "MyGame";
        fs::create_directories(game / "PS3_GAME" / "USRDIR");
        fs::create_directories(game / "exdata");
        auto write = [](const fs::path& p, const Bytes& b) { std::ofstream(p, std::ios::binary).write((const char*)b.data(), (std::streamsize)b.size()); };
        Ps3Licence l;
        CHECK(!Ps3Plain_FindLicence(PathToUtf8(game), cid, l) && l.kind == Ps3Licence::Kind::None);
        write(game / "exdata" / "UP0001-BLUS99999_00-ABCDEFGHIJKLMNOP.rap", MadeUp(16));   // another game's
        write(game / "exdata" / (cid + ".rap"), MadeUp(17));                              // wrong size
        CHECK(!Ps3Plain_FindLicence(PathToUtf8(game), cid, l));
        const Bytes rap = MadeUp(16);
        write(game / "exdata" / (cid + ".rap"), rap);
        CHECK(Ps3Plain_FindLicence(PathToUtf8(game), cid, l) && l.kind == Ps3Licence::Kind::Rap && l.rap == rap && l.contentId == cid);
        fs::remove(game / "exdata" / (cid + ".rap"));
        // beside the game folder
        write(root / "games" / (cid + ".RAP"), rap);
        CHECK(Ps3Plain_FindLicence(PathToUtf8(game), cid, l) && l.kind == Ps3Licence::Kind::Rap);
        fs::remove(root / "games" / (cid + ".RAP"));
        // a .rif needs its act.dat (same folder or above)
        Bytes rif(0x98, 0);
        std::memcpy(rif.data() + 0x10, cid.data(), 36);
        write(game / "exdata" / "license.rif", rif);
        CHECK(!Ps3Plain_FindLicence(PathToUtf8(game), cid, l));
        write(root / "act.dat", Bytes(0x1038, 7));   // above the picked folder's parent: not looked at
        CHECK(!Ps3Plain_FindLicence(PathToUtf8(game), cid, l));
        write(game / "act.dat", Bytes(0x1038, 7));
        CHECK(Ps3Plain_FindLicence(PathToUtf8(game), cid, l) && l.kind == Ps3Licence::Kind::Rif && l.rif == rif && l.actdat.size() == 0x1038);
        CHECK(!Ps3Plain_FindLicence(PathToUtf8(game), "UP0001-BLUS77777_00-ABCDEFGHIJKLMNOP", l));
        fs::remove(game / "act.dat");
        fs::remove(game / "exdata" / "license.rif");
        // how deep it looks: a .rap 2 and 3 folders down is found, 4 folders down it isn't
        fs::create_directories(game / "a" / "b" / "c" / "d");
        write(game / "a" / "b" / (cid + ".rap"), rap);
        CHECK(Ps3Plain_FindLicence(PathToUtf8(game), cid, l) && l.kind == Ps3Licence::Kind::Rap && l.rap == rap);
        fs::rename(game / "a" / "b" / (cid + ".rap"), game / "a" / "b" / "c" / (cid + ".rap"));
        CHECK(Ps3Plain_FindLicence(PathToUtf8(game), cid, l) && l.kind == Ps3Licence::Kind::Rap && l.rap == rap);
        fs::rename(game / "a" / "b" / "c" / (cid + ".rap"), game / "a" / "b" / "c" / "d" / (cid + ".rap"));
        CHECK(!Ps3Plain_FindLicence(PathToUtf8(game), cid, l) && l.kind == Ps3Licence::Kind::None);
        fs::remove_all(game / "a");
        // links are never followed: a .rif whose act.dat is only a link to a real act.dat elsewhere isn't taken
        {
            write(game / "exdata" / "license.rif", rif);
            const fs::path elsewhere = root / "elsewhere";
            fs::create_directories(elsewhere);
            write(elsewhere / "act.dat", Bytes(0x1038, 7));
            std::error_code se;
            fs::create_symlink(elsewhere / "act.dat", game / "exdata" / "act.dat", se);
            if (!se)
            {
                CHECK(!Ps3Plain_FindLicence(PathToUtf8(game), cid, l) && l.kind == Ps3Licence::Kind::None);
                fs::remove(game / "exdata" / "act.dat");
                write(game / "exdata" / "act.dat", Bytes(0x1038, 7));   // the real file next to it: taken
                CHECK(Ps3Plain_FindLicence(PathToUtf8(game), cid, l) && l.kind == Ps3Licence::Kind::Rif);
            }
            else std::printf("note: no symbolic links here (%s); the act.dat link case was skipped\n", se.message().c_str());
        }
        fs::remove_all(root);
    }
    {
        // a locked disc sector: made-up disc key, sector 5
        const Bytes discKey = MadeUp(16);
        Bytes sector = MadeUp(2048);
        std::memcpy(sector.data(), "SCE\0", 4);
        const Bytes clear = sector;
        uint8_t iv[16] = {};
        iv[15] = 5;
        ps3aes::CbcEncrypt(discKey.data(), 128, iv, sector.data(), 2048);
        CHECK(Ps3Disc_KeyOpens(discKey, 5, sector.data(), (const uint8_t*)"SCE\0", 4));
        // (another sector number changes only the first 16 bytes in this mode: compare those)
        CHECK(Ps3Disc_KeyOpens(discKey, 5, sector.data(), clear.data(), 16));
        CHECK(!Ps3Disc_KeyOpens(discKey, 6, sector.data(), clear.data(), 16));
        Bytes wrong = discKey;
        wrong[0] ^= 1;
        CHECK(!Ps3Disc_KeyOpens(wrong, 5, sector.data(), (const uint8_t*)"SCE\0", 4));
        CHECK(Ps3Disc_DecryptSector(discKey, 5, sector.data()) && sector == clear);
        CHECK(PlayerKey_Supported());
    }
#endif
    std::printf("%d checks, %d failed\n", g_checks, g_failed);
    return g_failed ? 1 : 0;
}
