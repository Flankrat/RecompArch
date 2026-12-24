// SPDX-License-Identifier: GPL-3.0-or-later
// Made-up PS3 programs and the test's own encrypter for them (made-up values only)
// Used by this folder's test and by tools/locked_test. The including file defines CHECK.
#pragma once
#include "ps3_plain.h"
#include "ps3_aes.h"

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
