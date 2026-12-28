// SPDX-License-Identifier: GPL-3.0-or-later
// Made-up Vita programs, licences and values, and the encrypter for them
// Used by this folder's test and by tools/locked_test. The including file defines CHECK.
#pragma once
#include "vita_plain.h"
#if RECOMP_PLAYER_KEYS
#include "vita_decrypt/vita_self_decrypt.h"
#endif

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
                           const char* id = kId, const std::function<void(VitaBytes&, size_t meta)>& change = {}, int spoil = -1)
{
    Made m = MakeSelf(rev, sys, id);
    const std::vector<uint8_t> sk = MadeUp("segment key", 16), si = MadeUp("segment iv", 16), mk = MadeUp("meta key", 16), mi = MadeUp("meta iv", 16);
    // the pool: segment key at 0, segment IV at 1
    const size_t pool = m.meta_at + 64 + 32 + 2 * 48;
    std::memcpy(m.plain.data() + pool, sk.data(), 16);
    std::memcpy(m.plain.data() + pool + 16, si.data(), 16);
    if (change) change(m.plain, m.meta_at + 64);   // (the metadata's head; its sections from +32 on, 48 bytes each)
    if (plain_expected)
    {
        *plain_expected = m.plain;
        Put<uint32_t>(*plain_expected, 0x158, 2);   // the segments marked plain; the metadata stays as the file has it
        Put<uint32_t>(*plain_expected, 0x178, 2);
    }
    VitaBytes f = m.plain;
    CHECK(VitaSelf_TestEncrypt(f, licence.data() + 0x50, VitaKeyGet{ TestGet, (void*)&keys }, sk.data(), si.data(), mk.data(), mi.data(), spoil));
    if (plain_expected) std::memcpy(plain_expected->data() + m.meta_at, f.data() + m.meta_at, m.header_length - m.meta_at);
    return f;
}
#endif
