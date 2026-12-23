// SPDX-License-Identifier: GPL-3.0-or-later
// Tests for vita_plain (the Vita's encrypted programs at install), game_licence (finding a game's licence) and the
// adapted Vita3K steps. Every value, licence and program here is MADE UP at run time (bytes from a counter); no real
// value is in this file. Built twice by CMake: with RECOMP_PLAYER_KEYS (decrypts) and without (refuses politely).
#include "vita_plain.h"
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <algorithm>
#include <random>
#include <string>
#if RECOMP_PLAYER_KEYS
#include "vita_decrypt/vita_self_decrypt.h"
#endif

namespace fs = std::filesystem;
static int fails = 0;
#define CHECK(c) do { if (!(c)) { std::printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #c); fails++; } } while (0)

static const char* kId = "XX0000-TEST00001_00-0000000000000001";       // made-up content IDs
static const char* kOtherId = "XX0000-TEST00002_00-0000000000000002";

template <typename T> static void Put(VitaBytes& f, size_t at, T v) { std::memcpy(f.data() + at, &v, sizeof(T)); }

// A made-up value for a name: bytes from a counter mixed with the name, never a real one
static std::vector<uint8_t> MadeUp(const std::string& name, size_t size, int seed = 1)
{
    std::vector<uint8_t> v(size);
    unsigned h = 2166136261u * (unsigned)seed;
    for (char c : name) h = (h ^ (uint8_t)c) * 16777619u;
    for (size_t i = 0; i < size; i++) v[i] = (uint8_t)(h >> ((i % 4) * 8)) ^ (uint8_t)(i * 37 + seed);
    return v;
}
static NamedKeys AllValues(int seed = 1)
{
    NamedKeys k;
    for (auto& [name, size] : VitaPlain_KeyNames()) k[name] = MadeUp(name, size, seed);
    return k;
}
[[maybe_unused]] static std::string KeyFileText(const NamedKeys& k)
{
    std::string t = "# made-up values for the test\n";
    for (auto& [name, v] : k)
    {
        t += name + " = ";
        for (uint8_t b : v) { char h[3]; std::snprintf(h, sizeof(h), "%02X", b); t += h; }
        t += "\n";
    }
    return t;
}
static VitaBytes Licence(const char* id, int seed = 5)
{
    VitaBytes l(512, 0);
    std::memcpy(l.data() + 0x10, id, std::strlen(id));
    std::vector<uint8_t> klic = MadeUp("klicensee", 16, seed);
    std::memcpy(l.data() + 0x50, klic.data(), 16);
    return l;
}

// A plain made-up SELF: two segments (code-like counter bytes; a zlib stream with one stored block), the table's
// own layout, a digest block and a licence block with the content ID, and room for the metadata.
struct Made { VitaBytes plain; size_t meta_at, header_length; };
static Made MakeSelf(uint8_t key_revision, uint64_t sys_version, const char* id, bool encrypt_marks = true)
{
    const size_t meta_off = 0x400, header_length = 0x600, seg0 = 0x1000, seg0_size = 0x123, seg1 = 0x1200;
    // segment 1: zlib header 78 01, one stored block (final) of 40 bytes, Adler-32
    VitaBytes z = { 0x78, 0x01, 0x01, 40, 0, (uint8_t)~40, 0xFF };
    uint32_t a = 1, b = 0;
    for (int i = 0; i < 40; i++) { uint8_t c = (uint8_t)(i * 3 + 1); z.push_back(c); a = (a + c) % 65521; b = (b + a) % 65521; }
    const uint32_t adler = b << 16 | a;
    for (int i = 3; i >= 0; i--) z.push_back((uint8_t)(adler >> (i * 8)));
    VitaBytes f(seg1 + z.size(), 0);
    Put<uint32_t>(f, 0, 0x00454353); Put<uint32_t>(f, 4, 3); f[8] = 0x40; f[9] = key_revision; Put<uint16_t>(f, 10, 1);
    Put<uint32_t>(f, 12, (uint32_t)meta_off); Put<uint64_t>(f, 16, header_length); Put<uint64_t>(f, 24, f.size() - header_length);
    Put<uint64_t>(f, 32 + 24, 0x80); Put<uint64_t>(f, 32 + 32, 0xA0); Put<uint64_t>(f, 32 + 40, 0xE0);
    Put<uint64_t>(f, 32 + 56, 0x140); Put<uint64_t>(f, 32 + 72, 0x1A0);
    Put<uint32_t>(f, 0x80 + 12, 8); Put<uint64_t>(f, 0x80 + 16, sys_version);   // a game's program (self type APP)
    // ELF header and its two segments
    std::memcpy(f.data() + 0xA0, "\x7f" "ELF\x01\x01\x01", 7);
    Put<uint16_t>(f, 0xA0 + 16, 0xFE04); Put<uint16_t>(f, 0xA0 + 18, 40); Put<uint32_t>(f, 0xA0 + 20, 1);
    Put<uint32_t>(f, 0xA0 + 28, 52); Put<uint16_t>(f, 0xA0 + 42, 32); Put<uint16_t>(f, 0xA0 + 44, 2);
    Put<uint32_t>(f, 0xE0 + 0, 1); Put<uint32_t>(f, 0xE0 + 16, (uint32_t)seg0_size); Put<uint32_t>(f, 0xE0 + 20, (uint32_t)seg0_size);
    Put<uint32_t>(f, 0xE0 + 24, 5);
    Put<uint32_t>(f, 0x100 + 0, 1); Put<uint32_t>(f, 0x100 + 8, 0x81000000); Put<uint32_t>(f, 0x100 + 16, 40); Put<uint32_t>(f, 0x100 + 20, 64);
    Put<uint32_t>(f, 0x100 + 24, 6);
    for (size_t i = 0; i < seg0_size; i++) f[seg0 + i] = (uint8_t)(i * 7 + 3);
    std::memcpy(f.data() + seg1, z.data(), z.size());
    // segment table: offset, size, packing (1 plain / 2 zlib), plain-or-not (1 encrypted, 2 plain)
    const uint32_t mark = encrypt_marks ? 1 : 2;
    Put<uint64_t>(f, 0x140, seg0); Put<uint64_t>(f, 0x148, seg0_size); Put<uint32_t>(f, 0x150, 1); Put<uint32_t>(f, 0x158, mark);
    Put<uint64_t>(f, 0x160, seg1); Put<uint64_t>(f, 0x168, z.size()); Put<uint32_t>(f, 0x170, 2); Put<uint32_t>(f, 0x178, mark);
    // control blocks: a digest (type 4, 0x50 bytes), then the licence block (type 5) with the content ID at 0x10 of its body
    Put<uint32_t>(f, 0x1A0, 4); Put<uint32_t>(f, 0x1A4, 0x50); Put<uint64_t>(f, 0x1A8, 1);
    Put<uint32_t>(f, 0x1F0, 5); Put<uint32_t>(f, 0x1F4, 0x110); Put<uint64_t>(f, 0x1F8, 0);
    if (id) std::memcpy(f.data() + 0x1F0 + 16 + 0x10, id, std::strlen(id));
    // the metadata as it is before encryption: key block (filled by the encrypter), head, two sections, a pool of two
    const size_t m = meta_off + 48 + 64;
    Put<uint32_t>(f, m + 12, 2); Put<uint32_t>(f, m + 16, 2);
    for (int s = 0; s < 2; s++)
    {
        const size_t at = m + 32 + 48 * s;
        Put<uint64_t>(f, at, s ? seg1 : seg0); Put<uint64_t>(f, at + 8, s ? z.size() : seg0_size); Put<uint32_t>(f, at + 16, 2);
        Put<int32_t>(f, at + 20, s); Put<uint32_t>(f, at + 24, 1); Put<int32_t>(f, at + 28, -1); Put<uint32_t>(f, at + 32, 3);
        Put<int32_t>(f, at + 36, 0); Put<int32_t>(f, at + 40, 1); Put<uint32_t>(f, at + 44, s ? 2 : 1);
    }
    return { f, meta_off + 48, header_length };
}

#if RECOMP_PLAYER_KEYS
static bool TestGet(void* ctx, const char* name, size_t size, uint8_t* out)
{
    auto* k = (const NamedKeys*)ctx;
    auto it = k->find(name);
    if (it == k->end() || it->second.size() != size) return false;
    std::memcpy(out, it->second.data(), size);
    return true;
}
// The made-up SELF encrypted with these values and this licence; plain_expected: what decrypting must give back
static VitaBytes Encrypted(uint8_t rev, uint64_t sys, const NamedKeys& keys, const VitaBytes& licence, VitaBytes* plain_expected = nullptr,
                           const char* id = kId)
{
    Made m = MakeSelf(rev, sys, id);
    const std::vector<uint8_t> sk = MadeUp("segment key", 16), si = MadeUp("segment iv", 16), mk = MadeUp("meta key", 16), mi = MadeUp("meta iv", 16);
    // the pool: segment key at 0, segment IV at 1
    const size_t pool = m.meta_at + 64 + 32 + 2 * 48;
    std::memcpy(m.plain.data() + pool, sk.data(), 16);
    std::memcpy(m.plain.data() + pool + 16, si.data(), 16);
    if (plain_expected)
    {
        *plain_expected = m.plain;
        Put<uint32_t>(*plain_expected, 0x158, 2);   // the segments marked plain; the metadata stays as the file has it
        Put<uint32_t>(*plain_expected, 0x178, 2);
    }
    VitaBytes f = m.plain;
    CHECK(VitaSelf_TestEncrypt(f, licence.data() + 0x50, VitaKeyGet{ TestGet, (void*)&keys }, sk.data(), si.data(), mk.data(), mi.data()));
    if (plain_expected) std::memcpy(plain_expected->data() + m.meta_at, f.data() + m.meta_at, m.header_length - m.meta_at);
    return f;
}

static VitaBytes Hex(const char* h)
{
    VitaBytes b;
    for (size_t i = 0; h[i] && h[i + 1]; i += 2) b.push_back((uint8_t)std::stoi(std::string(h + i, 2), nullptr, 16));
    return b;
}
// The ciphers against NIST SP 800-38A's published examples (F.2.1, F.2.5, F.5.1: the standard's own test key and
// data, not a console's), so both directions are AES as the console has it and not merely each other's inverse
static void TestCiphers()
{
    const VitaBytes plain = Hex("6bc1bee22e409f96e93d7e117393172aae2d8a571e03ac9c9eb76fac45af8e5130c81c46a35ce411e5fbc1191a0a52eff69f2445df4f9b17ad2b417be66c3710");
    const VitaBytes k128 = Hex("2b7e151628aed2a6abf7158809cf4f3c"), k256 = Hex("603deb1015ca71be2b73aef0857d77811f352c073b6108d72d9810a30914dff4");
    const VitaBytes iv = Hex("000102030405060708090a0b0c0d0e0f"), counter = Hex("f0f1f2f3f4f5f6f7f8f9fafbfcfdfeff");
    VitaBytes d = plain;
    VitaSelf_TestCipher('c', k128.data(), 128, counter.data(), d.data(), d.size());   // (the counter carries into byte 14)
    CHECK(d == Hex("874d6191b620e3261bef6864990db6ce9806f66b7970fdff8617187bb9fffdff5ae4df3edbd5d35e5b4f09020db03eab1e031dda2fbe03d1792170a0f3009cee"));
    d = plain;
    d.resize(32);
    VitaSelf_TestCipher('e', k128.data(), 128, iv.data(), d.data(), d.size());
    CHECK(d == Hex("7649abac8119b246cee98e9b12e9197d5086cb9b507219ee95db113a917678b2"));
    VitaSelf_TestCipher('d', k128.data(), 128, iv.data(), d.data(), d.size());
    CHECK(std::equal(d.begin(), d.end(), plain.begin()));
    d.assign(plain.begin(), plain.begin() + 32);
    VitaSelf_TestCipher('e', k256.data(), 256, iv.data(), d.data(), d.size());
    CHECK(d == Hex("f58c4c04d6e5f1ba779eabfb5f7bfbd69cfc4e967edb808d679f777bc6702c7d"));
    VitaSelf_TestCipher('d', k256.data(), 256, iv.data(), d.data(), d.size());
    CHECK(std::equal(d.begin(), d.end(), plain.begin()));
}

// Which values each key revision needs (named by role: NPDRM type 1 from revision 2 on; revision 0 by system version)
static void TestNamesNeeded()
{
    const NamedKeys keys = AllValues();
    const VitaBytes lic = Licence(kId);
    struct { uint8_t rev; uint64_t sys; const char* npdrm; const char* app; } cases[] = {
        { 0, 0x01000000000ull, "vita_npdrm_key_0", "vita_app_key_0_early" }, { 0, 0x18000000000ull, "vita_npdrm_key_0", "vita_app_key_0" },
        { 1, 0x03600000000ull, "vita_npdrm_key_0", "vita_app_key_1" }, { 2, 0x03600000000ull, "vita_npdrm_key_1", "vita_app_key_2" },
        { 5, 0x03600000000ull, "vita_npdrm_key_1", "vita_app_key_5" } };
    for (auto& c : cases)
    {
        const VitaBytes enc = Encrypted(c.rev, c.sys, keys, lic);
        NamedKeys none;
        VitaBytes plain;
        std::vector<std::string> missing;
        CHECK(VitaPlain_Decrypt(enc, lic, none, plain, missing) == VitaDecrypt::MissingValues);
        CHECK(missing.size() == 4 && missing[0] == c.npdrm && missing[2] == c.app);
    }
}

static void TestRoundTrips()
{
    const NamedKeys keys = AllValues();
    const VitaBytes lic = Licence(kId);
    struct { uint8_t rev; uint64_t sys; } cases[] = { { 0, 0x01000000000ull }, { 0, 0x16920000000ull }, { 0, 0x18000000000ull },
                                                      { 0, 0x03600000000ull }, { 1, 0x03600000000ull }, { 2, 0x03600000000ull },
                                                      { 3, 0x03600000000ull }, { 4, 0x03600000000ull }, { 5, 0x03600000000ull } };
    for (auto& c : cases)
    {
        VitaBytes expected, plain;
        std::vector<std::string> missing;
        const VitaBytes enc = Encrypted(c.rev, c.sys, keys, lic, &expected);
        CHECK(VitaPlain_IsEncrypted(enc));
        CHECK(enc != expected);   // the segments really were changed
        CHECK(VitaPlain_Decrypt(enc, lic, keys, plain, missing) == VitaDecrypt::Ok);
        CHECK(plain == expected);
        CHECK(!VitaPlain_IsEncrypted(plain));
        CHECK(missing.empty());
    }
}

static void TestRefusals()
{
    const NamedKeys keys = AllValues();
    const VitaBytes lic = Licence(kId);
    VitaBytes plain;
    std::vector<std::string> missing;
    const VitaBytes enc = Encrypted(1, 0x03600000000ull, keys, lic);
    // another licence key (a licence tied to a console or another game's): won't open, nothing given back
    CHECK(VitaPlain_Decrypt(enc, Licence(kId, 6), keys, plain, missing) == VitaDecrypt::WontOpen && plain.empty());
    CHECK(VitaPlain_DecryptMessage(VitaDecrypt::WontOpen, missing) == "This copy can't be opened here.");
    // a licence whose key is all zeros
    VitaBytes zero = Licence(kId);
    std::memset(zero.data() + 0x50, 0, 16);
    CHECK(VitaPlain_Decrypt(enc, zero, keys, plain, missing) == VitaDecrypt::WontOpen);
    // one wrong value: won't open
    NamedKeys wrong = keys;
    wrong["vita_app_key_1"][3] ^= 1;
    CHECK(VitaPlain_Decrypt(enc, lic, wrong, plain, missing) == VitaDecrypt::WontOpen);
    wrong = keys;
    wrong["vita_npdrm_iv_0"][15] ^= 0x80;
    CHECK(VitaPlain_Decrypt(enc, lic, wrong, plain, missing) == VitaDecrypt::WontOpen);
    // missing values are named, all at once; one of another size counts as missing
    NamedKeys less = keys;
    less.erase("vita_app_key_1");
    less["vita_npdrm_key_0"].pop_back();
    CHECK(VitaPlain_Decrypt(enc, lic, less, plain, missing) == VitaDecrypt::MissingValues);
    CHECK(missing.size() == 2 && missing[0] == "vita_npdrm_key_0" && missing[1] == "vita_app_key_1");
    CHECK(VitaPlain_DecryptMessage(VitaDecrypt::MissingValues, missing) ==
          "This game needs values that aren't in your Vita key file: vita_npdrm_key_0, vita_app_key_1.");
    // values the program doesn't need may be missing
    NamedKeys some = keys;
    some.erase("vita_app_key_5");
    some.erase("vita_npdrm_key_1");
    CHECK(VitaPlain_Decrypt(enc, lic, some, plain, missing) == VitaDecrypt::Ok);
    // system versions no value covers, key revisions past 5, system software: not a game's program
    Made other = MakeSelf(0, 0x17000000000ull, kId);
    CHECK(VitaPlain_Decrypt(other.plain, lic, keys, plain, missing) == VitaDecrypt::Unsupported);
    other = MakeSelf(1, 0x03600000000ull, kId);
    Put<uint32_t>(other.plain, 0x80 + 12, 7);   // a kernel module
    CHECK(VitaPlain_Decrypt(other.plain, lic, keys, plain, missing) == VitaDecrypt::Unsupported);
    other = MakeSelf(6, 0x03600000000ull, kId);
    CHECK(VitaPlain_Decrypt(other.plain, lic, keys, plain, missing) == VitaDecrypt::Unsupported);
}

// Damaged files end in Damaged (or WontOpen when the damage is in the key block), never in a crash
static void TestDamaged()
{
    const NamedKeys keys = AllValues();
    const VitaBytes lic = Licence(kId);
    VitaBytes plain;
    std::vector<std::string> missing;
    const VitaBytes enc = Encrypted(1, 0x03600000000ull, keys, lic);
    VitaBytes cut(enc.begin(), enc.begin() + 0x500);   // ends inside the metadata
    CHECK(VitaPlain_Decrypt(cut, lic, keys, plain, missing) == VitaDecrypt::Damaged);
    VitaBytes shorter(enc.begin(), enc.end() - 10);     // the last segment runs past the end
    CHECK(VitaPlain_Decrypt(shorter, lic, keys, plain, missing) == VitaDecrypt::Damaged);
    VitaBytes phnum = enc;
    Put<uint16_t>(phnum, 0xA0 + 44, 3);                  // a segment without a section
    CHECK(VitaPlain_Decrypt(phnum, lic, keys, plain, missing) == VitaDecrypt::Damaged);
    VitaBytes bad_block = enc;
    bad_block[0x430] ^= 1;                               // the key block itself: the check fails
    CHECK(VitaPlain_Decrypt(bad_block, lic, keys, plain, missing) == VitaDecrypt::WontOpen);
    // the segment table moved into segment 0 with its entries still valid there: refused before anything changes,
    // because decrypting segment 0 in place would scramble the table that segment 1's offset and size come from
    VitaBytes table_in_seg = enc;
    std::memcpy(table_in_seg.data() + 0x1020, enc.data() + 0x140, 0x40);
    Put<uint64_t>(table_in_seg, 32 + 56, 0x1020);
    CHECK(VitaPlain_Decrypt(table_in_seg, lic, keys, plain, missing) == VitaDecrypt::Damaged);
    // the same for the ELF header (it gives the table's length): it must end inside the header, too
    VitaBytes elf_in_seg = enc;
    std::memcpy(elf_in_seg.data() + 0x1040, enc.data() + 0xA0, 52);
    Put<uint64_t>(elf_in_seg, 32 + 32, 0x1040);
    CHECK(VitaPlain_Decrypt(elf_in_seg, lic, keys, plain, missing) == VitaDecrypt::Damaged);
    VitaBytes elf_across = enc;                          // starts inside the header, ends past header_length
    std::memcpy(elf_across.data() + 0x600 - 40, enc.data() + 0xA0, 52);
    Put<uint64_t>(elf_across, 32 + 32, 0x600 - 40);
    CHECK(VitaPlain_Decrypt(elf_across, lic, keys, plain, missing) == VitaDecrypt::Damaged);
    // a segment that starts inside the header (below header_length): never decrypted there
    VitaBytes seg_in_header = enc;
    Put<uint64_t>(seg_in_header, 0x140, 0x200);
    Put<uint64_t>(seg_in_header, 0x148, 0x40);
    CHECK(VitaPlain_Decrypt(seg_in_header, lic, keys, plain, missing) == VitaDecrypt::Damaged);
    // places so large that adding a field's offset would wrap around: damaged, nothing read from the wrong place
    for (const uint64_t huge : { ~0ull, ~0ull - 11, ~0ull - 43 })
    {
        VitaBytes wrap = enc;
        Put<uint64_t>(wrap, 32 + 24, huge);              // the app info
        CHECK(VitaPlain_Decrypt(wrap, lic, keys, plain, missing) == VitaDecrypt::Damaged);
        wrap = enc;
        Put<uint64_t>(wrap, 32 + 32, huge);              // the ELF header
        CHECK(VitaPlain_Decrypt(wrap, lic, keys, plain, missing) == VitaDecrypt::Damaged);
        CHECK(!VitaPlain_IsEncrypted(wrap));
        wrap = enc;
        Put<uint64_t>(wrap, 32 + 72, huge);              // the control blocks: no content ID
        CHECK(VitaPlain_ContentId(wrap).empty());
    }
    // random damage anywhere: any answer but a crash, and Ok only with a file that is plain
    std::mt19937 rng(1234);
    for (int n = 0; n < 3000; n++)
    {
        VitaBytes d = enc;
        const int flips = 1 + (int)(rng() % 4);
        for (int i = 0; i < flips; i++) d[rng() % d.size()] ^= (uint8_t)(1 + rng() % 255);
        if (rng() % 8 == 0) d.resize(rng() % d.size());
        const VitaDecrypt r = VitaPlain_Decrypt(d, lic, keys, plain, missing);
        CHECK(r != VitaDecrypt::Ok || !VitaPlain_IsEncrypted(plain));
    }
}
#endif

static void Write(const fs::path& p, const VitaBytes& b)
{
    fs::create_directories(p.parent_path());
    std::ofstream(p, std::ios::binary).write((const char*)b.data(), (std::streamsize)b.size());
}

static void TestLicenceSearch(const fs::path& root)
{
    // inside the game's folder (where a console keeps it); its name doesn't matter
    fs::path game = root / "s1" / "app" / "TEST00001";
    Write(game / "sce_sys" / "package" / "work.bin", Licence(kId));
    Write(game / "sce_sys" / "package" / "other.bin", Licence(kOtherId));
    VitaBytes out;
    fs::path where;
    CHECK(GameLicence_Find(kVitaLicence, game, kId, out, &where) == LicenceFind::Found);
    CHECK(VitaPlain_LicenceContentId(out) == kId && where.filename() == "work.bin");
    GameLicence_Wipe(out);
    CHECK(out.empty());
    // beside it: in the folder it lies in
    fs::path g2 = root / "s2" / "Game";
    fs::create_directories(g2);
    Write(root / "s2" / "some name.dat", Licence(kId));
    CHECK(GameLicence_Find(kVitaLicence, g2, kId, out) == LicenceFind::Found);
    // in a license folder next to the folder it lies in (license/app/<ID>/<content ID>.rif)
    fs::path g3 = root / "s3" / "app" / "TEST00001";
    fs::create_directories(g3);
    Write(root / "s3" / "license" / "app" / "TEST00001" / "x.rif", Licence(kId));
    CHECK(GameLicence_Find(kVitaLicence, g3, kId, out) == LicenceFind::Found);
    // only another game's licence, files of other sizes, a file of the right size that isn't a licence: not found
    fs::path g4 = root / "s4" / "Game";
    Write(g4 / "work.bin", Licence(kOtherId));
    Write(g4 / "big.rif", VitaBytes(513, 0x41));
    Write(g4 / "zeros.rif", VitaBytes(512, 0));
    CHECK(GameLicence_Find(kVitaLicence, g4, kId, out) == LicenceFind::NotFound && out.empty());
    // a file the player chose: only this game's
    CHECK(GameLicence_Check(kVitaLicence, g4 / "work.bin", kId, out) == LicenceFind::OtherGame);
    CHECK(GameLicence_Check(kVitaLicence, game / "sce_sys" / "package" / "work.bin", kId, out) == LicenceFind::Found);
    CHECK(GameLicence_Check(kVitaLicence, root / "nothing here", kId, out) == LicenceFind::OtherGame);
    // the file limit stops the search
    LicenceSearchLimits few;
    few.files = 0;
    CHECK(GameLicence_Find(kVitaLicence, game, kId, out, nullptr, few) == LicenceFind::NotFound);
    CHECK(GameLicence_Question(kVitaLicence, "Test Game") ==
          "This Vita game (Test Game) needs its licence file (.rif or work.bin). Choose it; it is used once, to install the game, and isn't kept.");
#ifndef _WIN32
    // a link inside the game folder is not followed
    fs::path g5 = root / "s5" / "Game";
    fs::create_directories(g5);
    Write(root / "elsewhere" / "deep" / "work.bin", Licence(kId));
    std::error_code ec;
    fs::create_directory_symlink(root / "elsewhere", g5 / "link", ec);
    CHECK(GameLicence_Find(kVitaLicence, g5, kId, out) == LicenceFind::NotFound);
    // nor a link to a licence file
    fs::path g6 = root / "s6" / "Game";
    fs::create_directories(g6);
    fs::create_symlink(root / "elsewhere" / "deep" / "work.bin", g6 / "work.bin", ec);
    CHECK(GameLicence_Find(kVitaLicence, g6, kId, out) == LicenceFind::NotFound);
    CHECK(GameLicence_Check(kVitaLicence, g6 / "work.bin", kId, out) == LicenceFind::OtherGame);
#endif
}

// The search's limits at their edges: how deep it looks, that every entry counts toward the limit, and that a
// Windows junction (a folder link std::filesystem doesn't call a symlink) is never gone into
static void TestSearchLimits(const fs::path& root)
{
    VitaBytes out;
    // inside: a licence 5 folders below the picked one is found (depth_inside 6 counts the file's own level) ...
    fs::path i1 = root / "i1" / "Game";
    Write(i1 / "1" / "2" / "3" / "4" / "5" / "x.rif", Licence(kId));
    CHECK(GameLicence_Find(kVitaLicence, i1, kId, out) == LicenceFind::Found);
    // ... one folder deeper it isn't
    fs::path i2 = root / "i2" / "Game";
    Write(i2 / "1" / "2" / "3" / "4" / "5" / "6" / "x.rif", Licence(kId));
    CHECK(GameLicence_Find(kVitaLicence, i2, kId, out) == LicenceFind::NotFound);
    // beside: 3 folders below the folder the picked one lies in is found (depth_beside 4), 4 folders isn't
    fs::path b1 = root / "b1" / "Game";
    fs::create_directories(b1);
    Write(root / "b1" / "a" / "b" / "c" / "x.rif", Licence(kId));
    CHECK(GameLicence_Find(kVitaLicence, b1, kId, out) == LicenceFind::Found);
    fs::path b2 = root / "b2" / "Game";
    fs::create_directories(b2);
    Write(root / "b2" / "a" / "b" / "c" / "d" / "x.rif", Licence(kId));
    CHECK(GameLicence_Find(kVitaLicence, b2, kId, out) == LicenceFind::NotFound);
    // every entry counts toward the limit, folders too: 30 empty folders inside use up a limit of 20, so the
    // licence beside is never reached; without the limit it is
    fs::path c1 = root / "c1" / "Game";
    for (int n = 0; n < 30; n++) fs::create_directories(c1 / ("empty" + std::to_string(n)));
    Write(root / "c1" / "x.rif", Licence(kId));
    LicenceSearchLimits twenty;
    twenty.files = 20;
    CHECK(GameLicence_Find(kVitaLicence, c1, kId, out, nullptr, twenty) == LicenceFind::NotFound);
    CHECK(GameLicence_Find(kVitaLicence, c1, kId, out) == LicenceFind::Found);
    GameLicence_Wipe(out);
#ifdef _WIN32
    // a junction inside the game folder that leads to a licence elsewhere is not followed (mklink /J needs no admin)
    fs::path j1 = root / "j1" / "Game";
    fs::create_directories(j1);
    Write(root / "jelsewhere" / "deep" / "work.bin", Licence(kId));
    const std::string cmd = "mklink /J \"" + (j1 / "junction").string() + "\" \"" + (root / "jelsewhere").string() + "\" >NUL 2>&1";
    if (std::system(cmd.c_str()) == 0 && fs::exists(j1 / "junction" / "deep" / "work.bin"))
    {
        CHECK(GameLicence_Find(kVitaLicence, j1, kId, out) == LicenceFind::NotFound);
        fs::remove(j1 / "junction");   // the junction only (removing it never touches what it leads to)
    }
    else
        std::printf("note: no junction could be made here; junction case skipped\n");
#endif
}

static void TestOpen(const fs::path& root)
{
    PlayerKey_SetFolder(root / "player");
    const NamedKeys keys = AllValues();
    std::string error;
    // a game whose programs are plain needs nothing, in every build
    {
        Made m = MakeSelf(1, 0x03600000000ull, nullptr, false);
        std::vector<VitaProgramFile> p = { { "eboot.bin", m.plain } };
        CHECK(!VitaPlain_IsEncrypted(m.plain));
        const VitaOpenResult r = VitaPlain_Open(p, "Homebrew", root, nullptr);
        CHECK(r.what == VitaOpen::Plain && p[0].bytes == m.plain);
    }
    // content IDs: of the program, and of a licence
    {
        Made m = MakeSelf(1, 0x03600000000ull, kId);
        CHECK(VitaPlain_ContentId(m.plain) == kId);
        CHECK(VitaPlain_ContentId(MakeSelf(1, 0, nullptr).plain).empty());
        CHECK(VitaPlain_LicenceContentId(Licence(kId)) == kId);
        CHECK(VitaPlain_LicenceContentId(VitaBytes(511, 0x41)).empty());
    }
#if RECOMP_PLAYER_KEYS
    const VitaBytes lic = Licence(kId);
    fs::path game = root / "o1" / "app" / "TEST00001";
    VitaBytes expected;
    const VitaBytes enc = Encrypted(3, 0x03600000000ull, keys, lic, &expected);
    std::vector<VitaProgramFile> p = { { "eboot.bin", enc }, { "sce_module/libtest.suprx", enc } };
    // 1. no key file: ask for it (the shared prompt knows the words)
    fs::remove_all(root / "player");
    VitaOpenResult r = VitaPlain_Open(p, "Test Game", game, nullptr);
    PlayerKey which = PlayerKey::Wii;
    CHECK(r.what == VitaOpen::AskKeyFile && PlayerKey_IsMissingError(r.message, &which) && which == PlayerKey::Vita);
    CHECK(r.message == "This Vita game is encrypted: the Vita key file is needed.");
    // the key file is saved after its form check; a known value of the wrong size is refused when it is added
    KeyBytes text;
    NamedKeys shortv = keys;
    shortv["vita_app_key_2"].pop_back();
    CHECK(PlayerKey_Parse(PlayerKey::Vita, KeyFileText(shortv), text));
    CHECK(!PlayerKey_Save(PlayerKey::Vita, text, error) && error == "The value vita_app_key_2 has 62 hex digits; it needs 64.");
    CHECK(PlayerKey_Parse(PlayerKey::Vita, KeyFileText(keys) + "vita_later_part = 0102\npsp_other = 03\n", text));
    CHECK(PlayerKey_Save(PlayerKey::Vita, text, error));
    CHECK(PlayerKey_Have(PlayerKey::Vita));
    // 2. no licence anywhere: the question, once
    r = VitaPlain_Open(p, "Test Game", game, nullptr);
    CHECK(r.what == VitaOpen::AskLicence && r.message.find("Vita game (Test Game) needs its licence file") != std::string::npos);
    CHECK(p[0].bytes == enc);   // nothing changed
    // 3. the player chose another game's licence: refused, no reason
    Write(root / "o1" / "chosen" / "a.rif", Licence(kOtherId));
    fs::path chosen = root / "o1" / "chosen" / "a.rif";
    r = VitaPlain_Open(p, "Test Game", game, &chosen);
    CHECK(r.what == VitaOpen::Refused && r.message == "This copy can't be opened here.");
    // 4. a licence of this game that doesn't open it (tied to a console: its key is another)
    Write(game / "sce_sys" / "package" / "work.bin", Licence(kId, 9));
    r = VitaPlain_Open(p, "Test Game", game, nullptr);
    CHECK(r.what == VitaOpen::Refused && r.message == "This copy can't be opened here." && p[0].bytes == enc);
    // 5. the right licence inside the game's folder: every program made plain
    Write(game / "sce_sys" / "package" / "work.bin", lic);
    r = VitaPlain_Open(p, "Test Game", game, nullptr);
    CHECK(r.what == VitaOpen::Plain && p[0].bytes == expected && p[1].bytes == expected);
    // 6. the key file lacks a value this game needs: ask again, naming it
    std::vector<VitaProgramFile> q = { { "eboot.bin", enc } };
    NamedKeys less = keys;
    less.erase("vita_app_iv_3");
    CHECK(PlayerKey_Parse(PlayerKey::Vita, KeyFileText(less), text) && PlayerKey_Save(PlayerKey::Vita, text, error));
    r = VitaPlain_Open(q, "Test Game", game, nullptr);
    CHECK(r.what == VitaOpen::AskKeyFile && r.missing.size() == 1 && r.missing[0] == "vita_app_iv_3");
    CHECK(!PlayerKey_IsMissingError(r.message));   // (a named value, not "the key file is needed")
    // 7. a damaged program among good ones: named, and nothing changed
    CHECK(PlayerKey_Parse(PlayerKey::Vita, KeyFileText(keys), text) && PlayerKey_Save(PlayerKey::Vita, text, error));
    VitaBytes cut(enc.begin(), enc.end() - 10);
    std::vector<VitaProgramFile> d = { { "eboot.bin", enc }, { "sce_module/cut.suprx", cut } };
    r = VitaPlain_Open(d, "Test Game", game, nullptr);
    CHECK(r.what == VitaOpen::Damaged && r.message == "Damaged or incomplete: sce_module/cut.suprx." && d[0].bytes == enc);
    // 8. an encrypted program with no content ID can't be matched to a licence
    Made noid = MakeSelf(1, 0x03600000000ull, nullptr);
    std::vector<VitaProgramFile> n = { { "eboot.bin", noid.plain } };
    r = VitaPlain_Open(n, "X", game, nullptr);
    CHECK(r.what == VitaOpen::Refused && r.message == "This copy can't be opened here.");
    PlayerKey_Wipe(text.data(), text.size());
#else
    // without player keys: nothing is asked for, the game is refused politely, a key file is ignored
    Made m = MakeSelf(1, 0x03600000000ull, kId);
    std::vector<VitaProgramFile> p = { { "eboot.bin", m.plain } };
    const VitaOpenResult r = VitaPlain_Open(p, "Test Game", root, nullptr);
    CHECK(r.what == VitaOpen::Refused && r.message == "This Vita game is encrypted, which this version of the program doesn't read.");
    CHECK(!PlayerKey_IsMissingError(r.message));
    VitaBytes plain;
    std::vector<std::string> missing;
    CHECK(VitaPlain_Decrypt(m.plain, Licence(kId), keys, plain, missing) == VitaDecrypt::NotSupported);
    CHECK(VitaPlain_KeyNames().empty());
    KeyBytes text;
    CHECK(!PlayerKey_Save(PlayerKey::Vita, text, error));
#endif
}

int main()
{
    std::error_code ec;
    const fs::path root = fs::temp_directory_path() / ("recomparch_vita_key_test_" + std::to_string(std::random_device{}()));
    fs::remove_all(root, ec);
    fs::create_directories(root);
    // the table row
    CHECK(std::string(PlayerKey_Info(PlayerKey::Vita).file) == "vita.key" && PlayerKey_Named(PlayerKey::Vita) && PlayerKey_FileOnly(PlayerKey::Vita));
    CHECK((size_t)PlayerKey::Vita == 4);   // the Android app's KEY_VITA (after #210's Ps3 = 3)
#if RECOMP_PLAYER_KEYS
    CHECK(VitaPlain_KeyNames().size() == 18);
    for (auto& [name, size] : VitaPlain_KeyNames()) CHECK(name.rfind("vita_", 0) == 0 && (size == 16 || size == 32));
    TestCiphers();
    TestNamesNeeded();
    TestRoundTrips();
    TestRefusals();
    TestDamaged();
#endif
    TestLicenceSearch(root);
    TestSearchLimits(root);
    TestOpen(root);
    fs::remove_all(root, ec);
    if (fails) std::printf("%d FAILED\n", fails);
    else std::printf("OK (vita key test%s)\n", RECOMP_PLAYER_KEYS ? "" : ", without player keys");
    return fails ? 1 : 0;
}
