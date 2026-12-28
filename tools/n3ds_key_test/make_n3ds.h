// SPDX-License-Identifier: GPL-3.0-or-later
// Made-up 3DS games, card images and packages, and the encrypter for them (made-up values only)
// Used by this folder's test and by tools/locked_test. The including file defines CHECK.
#pragma once
#include "n3ds_plain.h"
#include "n3ds/loader/sha256.h"
#if RECOMP_PLAYER_KEYS
#include "n3ds_crypto.h"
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
using Bytes = std::vector<uint8_t>;

namespace
{

// 16 made-up bytes from a name (FNV-1a, then a counter): never a real value
std::array<uint8_t, 16> MadeUp(const std::string& name)
{
    uint32_t h = 2166136261u;
    for (char c : name) h = (h ^ (uint8_t)c) * 16777619u;
    std::array<uint8_t, 16> v;
    for (int i = 0; i < 16; i++)
    {
        h = (h ^ (uint32_t)i) * 16777619u;
        v[i] = (uint8_t)(h >> 13);
    }
    return v;
}
std::string Hex(const uint8_t* b, size_t n)
{
    static const char* d = "0123456789ABCDEF";
    std::string s;
    for (size_t i = 0; i < n; i++) s += d[b[i] >> 4], s += d[b[i] & 15];
    return s;
}

void Put16(Bytes& b, size_t at, uint32_t v) { b[at] = (uint8_t)v, b[at + 1] = (uint8_t)(v >> 8); }
void Put32(Bytes& b, size_t at, uint32_t v) { Put16(b, at, v), Put16(b, at + 2, v >> 16); }
void Put64(Bytes& b, size_t at, uint64_t v) { Put32(b, at, (uint32_t)v), Put32(b, at + 4, (uint32_t)(v >> 32)); }
void PutBE16(Bytes& b, size_t at, uint32_t v) { b[at] = (uint8_t)(v >> 8), b[at + 1] = (uint8_t)v; }
void PutBE32(Bytes& b, size_t at, uint32_t v) { PutBE16(b, at, v >> 16), PutBE16(b, at + 2, v); }
[[maybe_unused]] void PutBE64(Bytes& b, size_t at, uint64_t v) { PutBE32(b, at, (uint32_t)(v >> 32)), PutBE32(b, at + 4, (uint32_t)v); }
void PutText(Bytes& b, size_t at, const std::string& t) { std::copy(t.begin(), t.end(), b.begin() + (ptrdiff_t)at); }
void PutBytes(Bytes& b, size_t at, const Bytes& what)
{
    if (b.size() < at + what.size()) b.resize(at + what.size());
    std::copy(what.begin(), what.end(), b.begin() + (ptrdiff_t)at);
}
void PutHash(Bytes& b, size_t at, const uint8_t* data, size_t size)
{
    const n3ds::Sha256::Digest d = n3ds::Sha256::Of(data, size);
    std::copy(d.begin(), d.end(), b.begin() + (ptrdiff_t)at);
}

constexpr uint64_t kProgramId = 0x000400000FF3FF00ull;   // a made-up title ID (category 0: a game)

struct How
{
    uint8_t method = 0;     // crypto method: 0, 1, 0x0A, 0x0B
    uint16_t version = 2;   // 0/2: counters by part, 1: by offset
    bool seeded = false, fixed = false, romFs = true;
    uint64_t programId = kProgramId;
};

// A plain NCCH the 3DS loader takes (the layout of tools/n3ds_test/loader_test.cpp's MakeProgram, made smaller), marked
// plain; its header holds what an encrypted copy keeps (version, seed check, a made-up signature as key Y)
Bytes MakePlain(const How& how)
{
    Bytes code(0x3020);
    for (size_t i = 0; i < code.size(); i++) code[i] = (uint8_t)(i % 23 * (i / 700) + 1);
    Put32(code, 0, 0xE3A00001);   // mov r0,#1
    Put32(code, 4, 0xE12FFF1E);   // bx lr
    Bytes icon(0x36C0);
    PutText(icon, 0, "SMDH");
    Bytes logo(0x80, 0x5A);

    Bytes exheader(0x800);
    PutText(exheader, 0, "TEST");
    const uint32_t layout[3][3] = { { 0x00100000, 2, 0x1800 }, { 0x00102000, 1, 0x800 }, { 0x00103000, 1, 0x20 } };
    for (int i = 0; i < 3; i++)
        for (int j = 0; j < 3; j++) Put32(exheader, (size_t)(0x10 + 0x10 * i + 4 * j), layout[i][j]);
    Put32(exheader, 0x1C, 0x8000);
    Put32(exheader, 0x3C, 0x1234);
    exheader[0x20C] = 3, exheader[0x20D] = 2, exheader[0x20E] = 0x21, exheader[0x20F] = 0x30;
    PutText(exheader, 0x250, "APT:U");
    for (size_t i = 0x400; i < 0x800; i++) exheader[i] = (uint8_t)(i * 7);   // the access descriptor: made up

    Bytes exefs(0x200);
    const auto add = [&](size_t index, const char* name, const Bytes& contents) {
        const size_t at = (exefs.size() + 0x1FF) & ~(size_t)0x1FF;
        PutText(exefs, 0x10 * index, name);
        Put32(exefs, 0x10 * index + 8, (uint32_t)(at - 0x200));
        Put32(exefs, 0x10 * index + 12, (uint32_t)contents.size());
        PutHash(exefs, 0x1E0 - 0x20 * index, contents.data(), contents.size());
        PutBytes(exefs, at, contents);
    };
    add(0, "icon", icon);    // (not first, so the code's stretch lies between two of the first key's)
    add(1, ".code", code);
    add(2, "logo", logo);
    exefs.resize((exefs.size() + 0x1FF) & ~(size_t)0x1FF);

    Bytes romfs(0x1000);
    PutText(romfs, 0, "IVFC");
    for (size_t i = 4; i < romfs.size(); i++) romfs[i] = (uint8_t)(i * 13 + 5);
    romfs.resize(0x3000, 0x77);

    Bytes out(0x200);
    const std::array<uint8_t, 16> sig = MadeUp("signature");
    for (int i = 0; i < 0x100; i++) out[i] = (uint8_t)(sig[i % 16] + i / 16);
    PutText(out, 0x100, "NCCH");
    Put64(out, 0x108, how.programId ^ 0x1122);   // partition ID (made up)
    Put16(out, 0x112, how.version);
    Put64(out, 0x118, how.programId);
    PutText(out, 0x150, "CTR-P-TEST");
    PutHash(out, 0x160, exheader.data(), 0x400);
    Put32(out, 0x180, 0x400);
    out[0x188 + 4] = 1;
    out[0x188 + 5] = 3;
    out[0x188 + 7] = (uint8_t)(4 | (how.romFs ? 0 : 2));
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
    if (how.seeded)
    {
        // the seed's check value: the first 4 bytes of SHA-256(seed, title ID little-endian)
        Bytes in(24);
        const std::array<uint8_t, 16> seed = MadeUp("seed");
        std::copy(seed.begin(), seed.end(), in.begin());
        Put64(in, 16, how.programId);
        const n3ds::Sha256::Digest d = n3ds::Sha256::Of(in.data(), in.size());
        std::copy(d.begin(), d.begin() + 4, out.begin() + 0x114);
    }
    Put32(out, 0x104, (uint32_t)(out.size() / 0x200));
    return out;
}

// The made-up key file, "name = hex" lines, every name the module knows
NamedKeys MadeUpKeys()
{
    NamedKeys k;
    for (const auto& [name, size] : N3dsPlain_KeyNames())
    {
        const std::array<uint8_t, 16> v = MadeUp(name);
        k[name] = Bytes(v.begin(), v.end());
    }
    return k;
}
[[maybe_unused]] std::string KeyText(const NamedKeys& k, bool spaced = true)
{
    std::string s = "# made up for the test\n";
    for (const auto& [name, value] : k) s += name + (spaced ? " = " : "=") + Hex(value.data(), value.size()) + "\n";
    return s;
}

#if RECOMP_PLAYER_KEYS
// --- the test's own encrypter ---
#ifdef __SIZEOF_INT128__
using U128 = unsigned __int128;
U128 Big(const uint8_t* b)
{
    U128 v = 0;
    for (int i = 0; i < 16; i++) v = v << 8 | b[i];
    return v;
}
void Small(U128 v, uint8_t* b)
{
    for (int i = 15; i >= 0; i--) { b[i] = (uint8_t)v; v >>= 8; }
}
U128 Rol(U128 v, int n) { return v << n | v >> (128 - n); }
#endif
// The key scrambler, apart from the module's (with the compiler's 128-bit numbers where there are any)
void TestScramble(const uint8_t* x, const uint8_t* y, const uint8_t* c, uint8_t* out)
{
#ifdef __SIZEOF_INT128__
    Small(Rol((Rol(Big(x), 2) ^ Big(y)) + Big(c), 87), out);
#else
    n3ds_crypto::Scramble(x, y, c, out);   // (no other way there: the known answer below still checks it)
#endif
}
// CTR one block at a time, the counter added byte by byte
void TestCtr(const uint8_t key[16], const uint8_t ctr0[16], uint64_t streamAt, uint8_t* d, size_t n)
{
    n3ds_crypto::Aes128 aes(key);
    uint64_t lastBlock = UINT64_MAX;
    uint8_t ks[16];
    for (size_t i = 0; i < n; i++)
    {
        const uint64_t block = (streamAt + i) / 16;
        if (block != lastBlock)
        {
            uint8_t c[16];
            std::memcpy(c, ctr0, 16);
            uint64_t add = block;
            for (int j = 15; j >= 0 && add; j--)
            {
                const uint64_t s = c[j] + (add & 0xFF);
                c[j] = (uint8_t)s;
                add = (add >> 8) + (s >> 8);
            }
            aes.Encrypt(c, ks);
            lastBlock = block;
        }
        d[i] ^= ks[(streamAt + i) % 16];
    }
}
void Counter(const Bytes& h, uint8_t type, uint32_t offset, uint8_t c[16])
{
    std::memset(c, 0, 16);
    if (h[0x112] == 1)
    {
        for (int i = 0; i < 8; i++) c[i] = h[0x108 + i];
        c[12] = (uint8_t)(offset >> 24), c[13] = (uint8_t)(offset >> 16), c[14] = (uint8_t)(offset >> 8), c[15] = (uint8_t)offset;
    }
    else
    {
        for (int i = 0; i < 8; i++) c[i] = h[0x10F - i];
        c[8] = type;
    }
}
const char* SecondSlot(uint8_t method)
{
    return method == 1 ? "slot0x25KeyX" : method == 0x0A ? "slot0x18KeyX" : method == 0x0B ? "slot0x1BKeyX" : "slot0x2CKeyX";
}
// The encrypted copy of a plain NCCH made by MakePlain(how)
Bytes EncryptNcch(const Bytes& plain, const How& how, const NamedKeys& k)
{
    Bytes e = plain;
    e[0x188 + 3] = how.method;
    e[0x188 + 7] = (uint8_t)((e[0x188 + 7] & ~4) | (how.fixed ? 1 : 0) | (how.seeded ? 0x20 : 0));
    uint8_t k1[16] = {}, k2[16] = {}, y2[16];
    std::memcpy(y2, e.data(), 16);
    if (how.seeded)
    {
        Bytes both(e.begin(), e.begin() + 16);
        const std::array<uint8_t, 16> seed = MadeUp("seed");
        both.insert(both.end(), seed.begin(), seed.end());
        const n3ds::Sha256::Digest d = n3ds::Sha256::Of(both.data(), both.size());
        std::memcpy(y2, d.data(), 16);
    }
    if (!how.fixed)
    {
        TestScramble(k.at("slot0x2CKeyX").data(), e.data(), k.at("generator").data(), k1);
        TestScramble(k.at(SecondSlot(how.method)).data(), y2, k.at("generator").data(), k2);
    }
    const uint32_t exefsAt = 0xA00, exefsSize = (uint32_t)(e[0x1A4] | e[0x1A5] << 8) * 0x200;
    uint8_t c[16];
    Counter(e, 1, 0x200, c);
    TestCtr(k1, c, 0, e.data() + 0x200, 0x800);
    Counter(e, 2, exefsAt, c);
    // icon and banner with the first key, every other file with the second
    TestCtr(k1, c, 0, e.data() + exefsAt, exefsSize);
    for (int i = 0; i < 10; i++)
    {
        const uint8_t* entry = plain.data() + exefsAt + 0x10 * i;
        if (!entry[0] || std::strcmp((const char*)entry, "icon") == 0 || std::strcmp((const char*)entry, "banner") == 0) continue;
        const uint32_t at = 0x200 + (uint32_t)(entry[8] | entry[9] << 8), size = (uint32_t)(entry[12] | entry[13] << 8);
        TestCtr(k1, c, at, e.data() + exefsAt + at, size);   // (the first key taken off again)
        TestCtr(k2, c, at, e.data() + exefsAt + at, size);
    }
    if (how.romFs)
    {
        const uint32_t at = (uint32_t)(e[0x1B0] | e[0x1B1] << 8) * 0x200, size = (uint32_t)(e[0x1B4] | e[0x1B5] << 8) * 0x200;
        Counter(e, 3, at, c);
        TestCtr(k2, c, 0, e.data() + at, size);
    }
    return e;
}
#endif   // RECOMP_PLAYER_KEYS

Bytes MakeCard(const Bytes& program)
{
    Bytes out(0x4000);
    PutText(out, 0x100, "NCSD");
    Put32(out, 0x120, 0x4000 / 0x200);
    Put32(out, 0x124, (uint32_t)program.size() / 0x200);
    Put32(out, 0x138, 0x8000 / 0x200);    // a "system update" partition: never opened (it is cut short on purpose)
    Put32(out, 0x13C, 0x100000 / 0x200);
    PutBytes(out, 0x4000, program);
    return out;
}

// A package: certificates (made-up bytes), a ticket and a TMD with RSA-2048 signature parts, content 0 (the NCCH) and a
// content 1 (made-up bytes), the title key encrypted with the common key of `commonIndex`
// (without player keys only a package that isn't encrypted)
Bytes MakeCia(const Bytes& ncch, [[maybe_unused]] const NamedKeys& k, unsigned commonIndex, bool encrypted, bool contentOnePresent = true)
{
    const auto align = [](size_t x) { return (x + 63) & ~(size_t)63; };
    const size_t sig = 4 + 0x100 + 0x3C;
    Bytes certs(0xA00, 0xC3);
    Bytes ticket(sig + 0x164);
    PutBE32(ticket, 0, 0x10004);
    PutBE64(ticket, sig + 0x9C, kProgramId);
#if RECOMP_PLAYER_KEYS
    const std::array<uint8_t, 16> titleKey = MadeUp("title key");
    uint8_t enc[16];
    std::memcpy(enc, titleKey.data(), 16);
    uint8_t common[16], iv[16] = {};
    TestScramble(k.at("slot0x3DKeyX").data(), k.at("common" + std::to_string(commonIndex)).data(), k.at("generator").data(), common);
    std::memcpy(iv, ticket.data() + sig + 0x9C, 8);
    {
        n3ds_crypto::Aes128 aes(common);
        n3ds_crypto::CbcEncrypt(aes, iv, enc, 16);
    }
    std::memcpy(ticket.data() + sig + 0x7F, enc, 16);
#endif
    ticket[sig + 0xB1] = (uint8_t)commonIndex;

    Bytes content1(0x400);
    for (size_t i = 0; i < content1.size(); i++) content1[i] = (uint8_t)(i ^ 0x3C);
    const Bytes* contents[2] = { &ncch, &content1 };
    Bytes tmd(sig + 0xC4 + 0x900 + 2 * 0x30);
    PutBE32(tmd, 0, 0x10004);
    PutBE64(tmd, sig + 0x4C, kProgramId);
    PutBE16(tmd, sig + 0x9E, 2);
    Bytes data;
    for (int i = 0; i < 2; i++)
    {
        const size_t r = sig + 0xC4 + 0x900 + 0x30 * (size_t)i;
        PutBE32(tmd, r, (uint32_t)(0x100 + i));
        PutBE16(tmd, r + 4, (uint32_t)i);
        PutBE16(tmd, r + 6, encrypted ? 1 : 0);
        PutBE64(tmd, r + 8, contents[i]->size());
        PutHash(tmd, r + 0x10, contents[i]->data(), contents[i]->size());
        if (i == 1 && !contentOnePresent) continue;
        Bytes c = *contents[i];
#if RECOMP_PLAYER_KEYS
        if (encrypted)
        {
            uint8_t civ[16] = {};
            civ[1] = (uint8_t)i;   // the content's index, big-endian
            n3ds_crypto::Aes128 aes(titleKey.data());
            n3ds_crypto::CbcEncrypt(aes, civ, c.data(), c.size());
        }
#endif
        data.insert(data.end(), c.begin(), c.end());
    }
    Bytes out(0x2020);
    Put32(out, 0, 0x2020);
    Put32(out, 8, (uint32_t)certs.size());
    Put32(out, 0xC, (uint32_t)ticket.size());
    Put32(out, 0x10, (uint32_t)tmd.size());
    Put64(out, 0x18, data.size());
    out[0x20] = contentOnePresent ? 0xC0 : 0x80;   // contents 0 and 1 are in it
    out.resize(align(out.size()));
    PutBytes(out, out.size(), certs);
    out.resize(align(out.size()));
    PutBytes(out, out.size(), ticket);
    out.resize(align(out.size()));
    PutBytes(out, out.size(), tmd);
    out.resize(align(out.size()));
    PutBytes(out, out.size(), data);
    return out;
}
}   // namespace
