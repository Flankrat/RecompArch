// SPDX-License-Identifier: GPL-3.0-or-later
// recomparch_patch_test: checks runtime/mods/patch_apply.cpp (BPS, UPS, IPS, xdelta) on
// made-up data. The BPS and IPS cases are the same as tools/tests/test_patches.py's.
#include "mods/file_map.h"
#include "mods/patch_apply.h"
#include "../test_harness/run_folder.h"

#include <filesystem>

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

static int s_failed = 0;
#define CHECK(c)                                                    \
    do                                                              \
    {                                                               \
        if (c) printf("PASS %s\n", #c);                             \
        else { printf("FAIL %s (line %d)\n", #c, __LINE__); s_failed++; } \
    } while (0)

using Bytes = std::vector<uint8_t>;
namespace fs = std::filesystem;

static Bytes B(const std::string& s) { return Bytes(s.begin(), s.end()); }

// a BPS/UPS number (the inverse of the reader)
static void Enc(Bytes& p, uint64_t n)
{
    for (;;)
    {
        uint8_t x = n & 0x7F;
        n >>= 7;
        if (!n)
        {
            p.push_back(0x80 | x);
            return;
        }
        p.push_back(x);
        n--;
    }
}

static void Le32(Bytes& p, uint32_t v)
{
    for (int i = 0; i < 4; i++) p.push_back((uint8_t)(v >> (8 * i)));
}

// The three CRC32s that end a BPS/UPS patch
static void Footer(Bytes& p, const Bytes& src, const Bytes& dst)
{
    Le32(p, Patch_Crc32(src.data(), src.size()));
    Le32(p, Patch_Crc32(dst.data(), dst.size()));
    Le32(p, Patch_Crc32(p.data(), p.size()));
}

struct Action { int action; uint32_t length; Bytes data; int64_t rel; };

static Bytes Bps(const Bytes& src, const Bytes& dst, const std::vector<Action>& acts, const std::string& meta = "")
{
    Bytes p = B("BPS1");
    Enc(p, src.size());
    Enc(p, dst.size());
    Enc(p, meta.size());
    p.insert(p.end(), meta.begin(), meta.end());
    for (auto& a : acts)
    {
        Enc(p, ((uint64_t)(a.length - 1) << 2) | a.action);
        if (a.action == 1) p.insert(p.end(), a.data.begin(), a.data.end());
        if (a.action >= 2) Enc(p, ((uint64_t)(a.rel < 0 ? -a.rel : a.rel) << 1) | (a.rel < 0));
    }
    Footer(p, src, dst);
    return p;
}

// A UPS patch from source to target: XOR runs separated by unchanged bytes
static Bytes Ups(const Bytes& src, const Bytes& dst)
{
    Bytes p = B("UPS1");
    Enc(p, src.size());
    Enc(p, dst.size());
    size_t i = 0, last = 0;
    auto at = [](const Bytes& b, size_t k) -> uint8_t { return k < b.size() ? b[k] : 0; };
    while (i < dst.size())
    {
        if (at(src, i) == dst[i])
        {
            i++;
            continue;
        }
        Enc(p, i - last);
        // i moves on after the byte is read: in one expression the order is unspecified
        for (; i < dst.size() && at(src, i) != dst[i]; i++) p.push_back(at(src, i) ^ dst[i]);
        p.push_back(0);   // the end of the run: one unchanged byte
        last = ++i;
    }
    Footer(p, src, dst);
    return p;
}

// Applies the patch in memory, and again into a mapped temporary file (how a whole disc
// image is patched on a PC with little RAM): both ways must give the same answer.
static bool Apply(PatchFormat f, const Bytes& patch, const Bytes& src, Bytes& out, std::string& err)
{
    err.clear();
    bool ok = Patch_Apply(f, patch, src, out, err);
    FileMap file;
    std::string err2, createErr;
    static const fs::path folder = NewRunFolder("recomparch_patch_test");
    const fs::path tmp = folder / "image.tmp";
    CHECK(file.Create(tmp, 0, createErr));
    bool ok2 = Patch_Apply(f, patch, src.data(), src.size(), file, err2);
    CHECK(ok2 == ok && err2 == err);
    if (ok && ok2) CHECK(Bytes(file.Data(), file.Data() + file.Size()) == out);
    // closed, the temporary file is gone, also where it had to keep its name while open (WSL's
    // drvfs: run with TMPDIR on /mnt/c to take that path)
    file.Close();
    CHECK(!fs::exists(tmp));
    return ok;
}

// A memory output whose Resize refuses to go smaller unless canShrink is set
struct FailingShrinkOutput : PatchOutput
{
    Bytes v;
    bool canShrink = false;
    uint8_t* Resize(uint64_t n) override
    {
        if (n < v.size() && !canShrink) return nullptr;
        v.resize((size_t)n);
        return v.data();
    }
    uint8_t* Data() override { return v.data(); }
    uint64_t Size() const override { return v.size(); }
};

int main()
{
    const Bytes src = B("ABCDEFGHIJ"), dst = B("ABCxyzABCABCABC");
    Bytes out;
    std::string err;

    // BPS: every action (SourceRead, TargetRead, SourceCopy, overlapping TargetCopy)
    Bytes bps = Bps(src, dst, { { 0, 3, {}, 0 }, { 1, 3, B("xyz"), 0 }, { 2, 3, {}, 0 }, { 3, 6, {}, 6 } }, "note");
    CHECK(Apply(PatchFormat::Bps, bps, src, out, err) && out == dst);
    CHECK(!Apply(PatchFormat::Bps, bps, B("ABCDEFGHIX"), out, err) && err.find("another file") != std::string::npos);
    Bytes damaged = bps;
    damaged[10] ^= 1;
    CHECK(!Apply(PatchFormat::Bps, damaged, src, out, err));
    Bytes jij = Bps(src, B("JIJ"), { { 2, 1, {}, 9 }, { 2, 1, {}, -2 }, { 2, 1, {}, 0 } });
    CHECK(Apply(PatchFormat::Bps, jij, src, out, err) && out == B("JIJ"));

    // IPS: a record, a run past the end, the truncation extension, a cut-off patch
    Bytes ips = B("PATCH");
    for (uint8_t c : { 0, 0, 1, 0, 2 }) ips.push_back(c);
    ips.push_back('x'); ips.push_back('y');
    for (uint8_t c : { 0, 0, 8, 0, 0, 0, 4 }) ips.push_back(c);
    ips.push_back('Z');
    for (char c : std::string("EOF")) ips.push_back((uint8_t)c);
    CHECK(Apply(PatchFormat::Ips, ips, src, out, err) && out == B("AxyDEFGHZZZZ"));
    Bytes cut = B("PATCHEOF");
    for (uint8_t c : { 0, 0, 4 }) cut.push_back(c);
    CHECK(Apply(PatchFormat::Ips, cut, src, out, err) && out == B("ABCD"));
    CHECK(!Apply(PatchFormat::Ips, B("PATCH\x00\x00"), src, out, err));
    // a record cut off inside its data (5 bytes said, 2 there): an error, not "applied"
    Bytes torn = B("PATCH");
    for (uint8_t c : { 0, 0, 1, 0, 5 }) torn.push_back(c);
    torn.push_back('x'); torn.push_back('y');
    CHECK(!Apply(PatchFormat::Ips, torn, src, out, err) && err.find("inside a record") != std::string::npos);

    // BPS with a target size no file can have (2^62 bytes): refused as damaged, not an exception
    // (std::length_error ended the game at every start while such a mod was on)
    Bytes huge = B("BPS1");
    Enc(huge, src.size());
    Enc(huge, 1ull << 62);
    Enc(huge, 0);
    Footer(huge, src, B(""));
    CHECK(!Apply(PatchFormat::Bps, huge, src, out, err) && err.find("damaged") != std::string::npos);

    // An output that cannot shrink (a mapped file whose disk is full, say): Resize to a smaller
    // size returns null. The IPS truncation record and the end of an xdelta decode both shrink
    // the output, and used to ignore that failing: the patch then counted as applied with the
    // file left at its longer size.
    {
        FailingShrinkOutput stuck;
        CHECK(!Patch_Apply(PatchFormat::Ips, cut, src.data(), src.size(), stuck, err) && err == kPatchNoRoom);
        FailingShrinkOutput fine;
        fine.canShrink = true;
        CHECK(Patch_Apply(PatchFormat::Ips, cut, src.data(), src.size(), fine, err) && fine.v == B("ABCD"));

        Bytes vsrc, vdst;
        for (int i = 0; i < 5000; i++) vsrc.push_back((uint8_t)((i * 7) ^ (i >> 3)));
        vdst = vsrc;
        vdst[100] = 0xEE;
        Bytes vcd;
        CHECK(Patch_MakeVcdiff(vsrc, vdst, "none", vcd, err));
        FailingShrinkOutput stuck2;
        CHECK(!Patch_Apply(PatchFormat::Vcdiff, vcd, vsrc.data(), vsrc.size(), stuck2, err) && err == kPatchNoRoom);
        FailingShrinkOutput fine2;
        fine2.canShrink = true;
        CHECK(Patch_Apply(PatchFormat::Vcdiff, vcd, vsrc.data(), vsrc.size(), fine2, err) && fine2.v == vdst);
    }

    // UPS: growing and shrinking files, and the checks
    Bytes ups = Ups(src, dst);
    CHECK(Apply(PatchFormat::Ups, ups, src, out, err) && out == dst);
    Bytes shorter = B("ABQDE");
    CHECK(Apply(PatchFormat::Ups, Ups(src, shorter), src, out, err) && out == shorter);
    CHECK(!Apply(PatchFormat::Ups, ups, B("ABCDEFGHIX"), out, err) && err.find("another file") != std::string::npos);

    // xdelta (VCDIFF): made by xdelta3 itself with each secondary compressor, applied back;
    // a bigger file so the compressors have something to do
    Bytes big, bigDst;
    for (int i = 0; i < 200000; i++) big.push_back((uint8_t)((i * 7) ^ (i >> 5)));
    bigDst = big;
    for (int i = 1000; i < 1100; i++) bigDst[i] = 0xEE;
    // new data the source doesn't have: letters from a small alphabet in no repeating order,
    // so the patch carries ~20 KB of data the secondary compressors (Huffman, LZMA) shrink
    Bytes text;
    uint32_t lcg = 12345;
    for (int i = 0; i < 20000; i++)
    {
        lcg = lcg * 1103515245u + 12345u;
        text.push_back("etaoinshrdlu \n"[(lcg >> 16) % 14]);
    }
    bigDst.insert(bigDst.begin() + 50000, text.begin(), text.end());
    bigDst.resize(bigDst.size() - 777);
    size_t plain = 0;
    for (const char* sec : { "none", "djw", "fgk", "lzma" })
    {
        Bytes vcd;
        bool made = Patch_MakeVcdiff(big, bigDst, sec, vcd, err);
        printf("  %s: %zu-byte patch\n", sec, vcd.size());
        CHECK(made && vcd.size() > 20000 / 2);
        // with a secondary compressor the patch is smaller than without: it was really used
        if (plain) CHECK(vcd.size() < plain * 9 / 10);
        else plain = vcd.size();
        CHECK(Apply(PatchFormat::Vcdiff, vcd, big, out, err) && out == bigDst);
        // another source: the per-window checksum catches it
        Bytes other = big;
        other[60000] ^= 0xFF;
        CHECK(!Apply(PatchFormat::Vcdiff, vcd, other, out, err));
    }
    CHECK(!Apply(PatchFormat::Vcdiff, B("not a patch"), src, out, err));

    // damaged patches that ask for more than any file: refused before that much memory or disk is
    // taken (CountingOutput gives none and says what was asked)
    struct CountingOutput : PatchOutput
    {
        uint64_t most = 0;
        uint8_t* Resize(uint64_t n) override { most = std::max(most, n); return nullptr; }
        uint8_t* Data() override { return nullptr; }
        uint64_t Size() const override { return 0; }
    };
    for (const char* magic : { "BPS1", "UPS1" })
        for (uint64_t size : { (uint64_t)1 << 34, (uint64_t)1 << 62 })
        {
            Bytes p = B(magic);
            Enc(p, src.size());
            Enc(p, size);
            Enc(p, 0);
            Footer(p, src, {});
            CountingOutput none;
            const PatchFormat f = magic[0] == 'B' ? PatchFormat::Bps : PatchFormat::Ups;
            CHECK(!Patch_Apply(f, p, src.data(), src.size(), none, err) && none.most == 0);
        }
    // an xdelta patch whose result is bigger than it may be
    {
        Bytes vcd, zeros(3 << 20);
        CHECK(Patch_MakeVcdiff({}, zeros, "none", vcd, err));
        PatchVectorOutput small(out);
        CHECK(!Patch_Apply(PatchFormat::Vcdiff, vcd, nullptr, 0, small, err, 2 << 20) && out.empty());
        CHECK(Patch_Apply(PatchFormat::Vcdiff, vcd, nullptr, 0, small, err, 3 << 20) && out == zeros);
    }
    // one that says a compressed part unpacks to 300 GB: refused without asking for that much
    // (runtime/mods/xdelta3_lib.c; a sanitizer build stops at such a request)
    {
        auto number = [](Bytes& b, uint64_t v) {   // 7 bits a byte, the high ones first
            Bytes digits{ (uint8_t)(v & 0x7F) };
            while (v >>= 7) digits.push_back((uint8_t)(0x80 | (v & 0x7F)));
            b.insert(b.end(), digits.rbegin(), digits.rend());
        };
        Bytes part, window, vcd = { 0xD6, 0xC3, 0xC4, 0, 1, 2 };   // LZMA for parts
        number(part, 300ull << 30);
        part.push_back(0);
        number(window, 16);             // the window's result
        window.push_back(1);            // its data part is compressed
        number(window, part.size());
        number(window, 0);
        number(window, 0);
        window.insert(window.end(), part.begin(), part.end());
        vcd.push_back(0);
        number(vcd, window.size());
        vcd.insert(vcd.end(), window.begin(), window.end());
        CHECK(!Apply(PatchFormat::Vcdiff, vcd, src, out, err) && err.find("memory") != std::string::npos);
    }
    // copy steps past either end, as big as a number can be
    for (int action : { 2, 3 })
        for (int64_t rel : { INT64_MAX, -INT64_MAX, (int64_t)1 << 40, (int64_t)-9 })
            CHECK(!Apply(PatchFormat::Bps, Bps(src, src, { { action, 1, {}, 1 }, { action, 1, {}, rel }, { action, 1, {}, rel } }), src, out, err));

    // names
    CHECK(Patch_FormatOf("rel/AAA.REL.BPS") == PatchFormat::Bps && Patch_FormatOf("x.xdelta") == PatchFormat::Vcdiff);
    CHECK(Patch_FormatOf("game.ppf") == PatchFormat::None && Patch_TargetName("rel/aaa.rel.ups") == "rel/aaa.rel");
    CHECK(Patch_TargetName("main.dol") == "");

    printf(s_failed ? "%d FAILED\n" : "ALL PASSED (0 failed)\n", s_failed);
    return s_failed ? 1 : 0;
}
