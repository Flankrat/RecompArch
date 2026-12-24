// SPDX-License-Identifier: GPL-3.0-or-later
// The 3DS key module (runtime/install/n3ds_plain.h) with made-up values only: every value is made from its name at run
// time (MadeUp), every game file is put together here from a few made-up bytes. Nothing comes from a console or a game.
// The test's own encrypter (EncryptNcch, MakeCia) is written apart from the module (its own counters, its own 128-bit
// arithmetic for the key scrambler), so that a mistake has to be made twice to pass unseen.
// Built twice: with RECOMP_PLAYER_KEYS (everything) and without (the neutral refusal, nothing decrypted).
#include "n3ds_plain.h"
#include "n3ds/loader/sha256.h"
#if RECOMP_PLAYER_KEYS
#include "n3ds_crypto.h"
#endif

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <iterator>
#include <cstring>
#include <fstream>
#include <random>
#include <string>
#include <vector>

namespace fs = std::filesystem;
using Bytes = std::vector<uint8_t>;

static int g_failed = 0, g_checks = 0;
#define CHECK(x)                                                                    \
    do                                                                              \
    {                                                                               \
        g_checks++;                                                                 \
        if (!(x)) { g_failed++; std::printf("FAILED line %d: %s\n", __LINE__, #x); } \
    } while (0)

namespace
{
class MemSource final : public n3ds::ByteSource
{
public:
    explicit MemSource(const Bytes& b) : m_b(b) {}
    uint64_t Size() const override { return m_b.size(); }
    bool Read(uint64_t offset, void* to, size_t size) override
    {
        if (offset > m_b.size() || size > m_b.size() - offset) return false;
        if (size) std::memcpy(to, m_b.data() + offset, size);
        return true;
    }

private:
    const Bytes& m_b;
};
class VecSink final : public N3dsSink
{
public:
    Bytes b;
    size_t limit = SIZE_MAX;   // fails a write that would go past it (a full disk)
    uint64_t room = UINT64_MAX, told = 0;   // Begin: how much there is room for, and what it was told
    bool Begin(uint64_t size) override
    {
        told = size;
        return size <= room;
    }
    bool Write(const void* data, size_t size) override
    {
        if (b.size() + size > limit) return false;
        b.insert(b.end(), (const uint8_t*)data, (const uint8_t*)data + size);
        return true;
    }
};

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
// Where the TMD's record of content 0 lies in a package (from its head, as the module finds it)
size_t CiaRecord(const Bytes& cia)
{
    const auto al = [](size_t x) { return (x + 63) & ~(size_t)63; };
    const auto get32 = [&](size_t at) { return (size_t)cia[at] | (size_t)cia[at + 1] << 8 | (size_t)cia[at + 2] << 16; };
    return al(0x2020) + al(get32(8)) + al(get32(0xC)) + 4 + 0x100 + 0x3C + 0xC4 + 0x900;
}

#if RECOMP_PLAYER_KEYS
N3dsDecrypt Run(const Bytes& file, const NamedKeys& k, const N3dsSeeds& seeds, Bytes* out = nullptr,
                std::vector<std::string>* names = nullptr)
{
    MemSource in(file);
    VecSink sink;
    std::vector<std::string> missing;
    const N3dsDecrypt r = N3dsPlain_DecryptFile(in, k, seeds, sink, missing);
    if (out) *out = sink.b;
    if (names) *names = missing;
    return r;
}
bool LoaderTakes(const Bytes& file)
{
    MemSource in(file);
    n3ds::Program p;
    return (bool)n3ds::Load(in, p);
}
N3dsSeeds MadeUpSeeds()
{
    N3dsSeeds s;
    s[kProgramId] = MadeUp("seed");
    return s;
}

void TestBlocks()
{
    // AES-128, FIPS-197 appendix C.1
    uint8_t key[16], pt[16], ct[16], back[16];
    for (int i = 0; i < 16; i++) key[i] = (uint8_t)i, pt[i] = (uint8_t)(i * 0x11);
    n3ds_crypto::Aes128 aes(key);
    aes.Encrypt(pt, ct);
    CHECK(Hex(ct, 16) == "69C4E0D86A7B0430D8CDB78070B4C55A");
    aes.Decrypt(ct, back);
    CHECK(std::memcmp(back, pt, 16) == 0);
    // NIST SP 800-38A F.2.1 (CBC) and F.5.1 (CTR), the first two blocks
    const uint8_t k2[16] = { 0x2b, 0x7e, 0x15, 0x16, 0x28, 0xae, 0xd2, 0xa6, 0xab, 0xf7, 0x15, 0x88, 0x09, 0xcf, 0x4f, 0x3c };
    const uint8_t p2[32] = { 0x6b, 0xc1, 0xbe, 0xe2, 0x2e, 0x40, 0x9f, 0x96, 0xe9, 0x3d, 0x7e, 0x11, 0x73, 0x93, 0x17, 0x2a,
                             0xae, 0x2d, 0x8a, 0x57, 0x1e, 0x03, 0xac, 0x9c, 0x9e, 0xb7, 0x6f, 0xac, 0x45, 0xaf, 0x8e, 0x51 };
    n3ds_crypto::Aes128 a2(k2);
    uint8_t buf[32], iv[16];
    for (int i = 0; i < 16; i++) iv[i] = (uint8_t)i;
    std::memcpy(buf, p2, 32);
    CHECK(n3ds_crypto::CbcEncrypt(a2, iv, buf, 32));
    CHECK(Hex(buf, 32) == "7649ABAC8119B246CEE98E9B12E9197D5086CB9B507219EE95DB113A917678B2");
    for (int i = 0; i < 16; i++) iv[i] = (uint8_t)i;
    CHECK(n3ds_crypto::CbcDecrypt(a2, iv, buf, 32) && std::memcmp(buf, p2, 32) == 0);
    CHECK(!n3ds_crypto::CbcDecrypt(a2, iv, buf, 31));
    uint8_t ctr[16];
    for (int i = 0; i < 16; i++) ctr[i] = (uint8_t)(0xf0 + i);
    std::memcpy(buf, p2, 32);
    n3ds_crypto::CtrXor(a2, ctr, 0, buf, 32);
    CHECK(Hex(buf, 32) == "874D6191B620E3261BEF6864990DB6CE9806F66B7970FDFF8617187BB9FFFDFF");
    // from the middle of the stream, in odd pieces: the same bytes
    std::memcpy(buf, p2, 32);
    n3ds_crypto::CtrXor(a2, ctr, 0, buf, 7);
    n3ds_crypto::CtrXor(a2, ctr, 7, buf + 7, 20);
    n3ds_crypto::CtrXor(a2, ctr, 27, buf + 27, 5);
    CHECK(Hex(buf, 32) == "874D6191B620E3261BEF6864990DB6CE9806F66B7970FDFF8617187BB9FFFDFF");
    // the counter carries across bytes and wraps at 2^128
    uint8_t all[16], one[16] = {}, s1[16] = {}, s2[16] = {};
    std::memset(all, 0xFF, 16);
    n3ds_crypto::CtrXor(a2, all, 16, s1, 16);   // block 1 after all-ones = 0
    n3ds_crypto::CtrXor(a2, one, 0, s2, 16);
    CHECK(std::memcmp(s1, s2, 16) == 0);
    // the same inside one run, with every length of the carry: the last n bytes FF, from the first block and from the second
    for (int n = 1; n <= 16; n++)
        for (const uint64_t from : { 0, 16 })
        {
            uint8_t c0[16], got[40] = {}, want[40] = {};
            std::memcpy(c0, MadeUp("counter").data(), 16);
            std::memset(c0 + 16 - n, 0xFF, (size_t)n);
            n3ds_crypto::CtrXor(a2, c0, from, got, sizeof got);
            TestCtr(k2, c0, from, want, sizeof want);
            CHECK(std::memcmp(got, want, sizeof got) == 0);
        }
    // the key scrambler: a known answer with made-up counting inputs (worked out apart, in Python), and against the
    // test's own arithmetic for many made-up inputs
    uint8_t x[16], y[16], c[16], o[16], t[16];
    for (int i = 0; i < 16; i++) x[i] = (uint8_t)i, y[i] = (uint8_t)(0xF0 + i), c[i] = (uint8_t)(0x11 * (i % 16));
    n3ds_crypto::Scramble(x, y, c, o);
    CHECK(Hex(o, 16) == "C9CCD3DAE178838E99949BAAB1B0BBBE");
    for (int n = 0; n < 200; n++)
    {
        const auto a = MadeUp("x" + std::to_string(n)), b = MadeUp("y" + std::to_string(n)), d = MadeUp("c" + std::to_string(n));
        n3ds_crypto::Scramble(a.data(), b.data(), d.data(), o);
        TestScramble(a.data(), b.data(), d.data(), t);
        if (std::memcmp(o, t, 16) != 0) { CHECK(!"scrambler differs"); break; }
    }
}

void TestNcch()
{
    const NamedKeys k = MadeUpKeys();
    const N3dsSeeds seeds = MadeUpSeeds();
    for (uint8_t method : { 0x00, 0x01, 0x0A, 0x0B })
        for (uint16_t version : { 0, 1, 2 })
            for (bool seeded : { false, true })
                for (bool romFs : { true, false })
                {
                    How how;
                    how.method = method, how.version = version, how.seeded = seeded, how.romFs = romFs;
                    const Bytes plain = MakePlain(how);
                    CHECK(LoaderTakes(plain));
                    const Bytes enc = EncryptNcch(plain, how, k);
                    CHECK(!LoaderTakes(enc) && enc != plain);
                    Bytes out;
                    CHECK(Run(enc, k, seeds, &out) == N3dsDecrypt::Ok);
                    CHECK(out == plain);
                    CHECK(LoaderTakes(out));
                    // a card image of it: only the first partition comes out
                    CHECK(Run(MakeCard(enc), k, seeds, &out) == N3dsDecrypt::Ok && out == plain);
                    // a package: unencrypted content holding the encrypted NCCH, and encrypted with every common key
                    CHECK(Run(MakeCia(enc, k, 0, false), k, seeds, &out) == N3dsDecrypt::Ok && out == plain);
                    if (method == 1 && version == 2)
                        for (unsigned ci = 0; ci < 6; ci++)
                            CHECK(Run(MakeCia(enc, k, ci, true), k, seeds, &out) == N3dsDecrypt::Ok && out == plain);
                }
    // the fixed (all-zero) key needs no value at all; a system title's fixed key is refused
    {
        How how;
        how.fixed = true;
        const Bytes plain = MakePlain(how);
        Bytes out;
        CHECK(Run(EncryptNcch(plain, how, k), NamedKeys(), {}, &out) == N3dsDecrypt::Ok && out == plain);
        how.programId = 0x0004001000021000ull;   // (a made-up ID of the system category)
        CHECK(Run(EncryptNcch(MakePlain(how), how, k), k, {}) == N3dsDecrypt::NotSupported);
    }
    // already plain: nothing to do; a plain NCCH in a package is written out as it is
    {
        const Bytes plain = MakePlain(How());
        Bytes out;
        CHECK(Run(plain, k, {}) == N3dsDecrypt::AlreadyPlain);
        CHECK(Run(MakeCia(plain, k, 0, false), NamedKeys(), {}, &out) == N3dsDecrypt::Ok && out == plain);
        CHECK(Run(MakeCia(plain, k, 1, true), k, {}, &out) == N3dsDecrypt::Ok && out == plain);
    }
    // missing values are named, only those this file needs
    How how;
    how.method = 0x0B;
    const Bytes plain = MakePlain(how), enc = EncryptNcch(plain, how, k);
    std::vector<std::string> names;
    NamedKeys less = k;
    less.erase("slot0x1BKeyX");
    less.erase("slot0x25KeyX");   // (not needed by this file: not named)
    CHECK(Run(enc, less, {}, nullptr, &names) == N3dsDecrypt::MissingValues);
    CHECK(names == std::vector<std::string>{ "slot0x1BKeyX" });
    CHECK(N3dsPlain_DecryptMessage(N3dsDecrypt::MissingValues, names) == "Your 3DS key file lacks a value this game needs: slot0x1BKeyX. A decrypted copy of the game works too.");
    less.erase("generator");
    CHECK(Run(enc, less, {}, nullptr, &names) == N3dsDecrypt::MissingValues);
    CHECK(names == (std::vector<std::string>{ "generator", "slot0x1BKeyX" }));
    // a value of the wrong size counts as missing
    less = k;
    less["slot0x2CKeyX"].pop_back();
    CHECK(Run(enc, less, {}, nullptr, &names) == N3dsDecrypt::MissingValues && names == std::vector<std::string>{ "slot0x2CKeyX" });
    // wrong values: which part didn't open says which names
    less = k;
    less["slot0x1BKeyX"][3] ^= 1;
    CHECK(Run(enc, less, {}, nullptr, &names) == N3dsDecrypt::WrongValues);
    CHECK(names == (std::vector<std::string>{ "generator", "slot0x2CKeyX", "slot0x1BKeyX" }));
    less = k;
    less["slot0x2CKeyX"][0] ^= 0x80;
    CHECK(Run(enc, less, {}, nullptr, &names) == N3dsDecrypt::WrongValues);
    CHECK(names == (std::vector<std::string>{ "generator", "slot0x2CKeyX" }));
    CHECK(N3dsPlain_DecryptMessage(N3dsDecrypt::WrongValues, names) ==
          "These values don't open this game: generator, slot0x2CKeyX. One of them is wrong, or the game's file is damaged.");
    less = k;
    less["generator"][15] ^= 1;
    CHECK(Run(enc, less, {}, nullptr, &names) == N3dsDecrypt::WrongValues);
    // the seed: none, another title's, a wrong one
    how.seeded = true;
    const Bytes encSeed = EncryptNcch(MakePlain(how), how, k);
    CHECK(Run(encSeed, k, {}) == N3dsDecrypt::NeedsSeed);
    N3dsSeeds other;
    other[kProgramId + 1] = MadeUp("seed");
    CHECK(Run(encSeed, k, other) == N3dsDecrypt::NeedsSeed);
    other[kProgramId] = MadeUp("not the seed");
    CHECK(Run(encSeed, k, other) == N3dsDecrypt::NeedsSeed);
    CHECK(Run(encSeed, k, MadeUpSeeds()) == N3dsDecrypt::Ok);
    // a damaged part: the hash that doesn't match is named as the values that open it (the two can't be told apart)
    Bytes bad = enc;
    bad[0xA00 + 0x3A00 + 5] ^= 1;  // inside the code (icon: 0x36C0 bytes from 0x200, the code at 0x3A00 of the ExeFS)
    CHECK(Run(bad, k, {}, nullptr, &names) == N3dsDecrypt::WrongValues && names.size() == 3);
    bad = enc;
    bad[bad.size() - 1] ^= 1;      // the RomFS's last byte isn't in its hashed region: still Ok (as on the console)
    CHECK(Run(bad, k, {}) == N3dsDecrypt::Ok);
    bad = enc;
    bad[0x200 + 0x10] ^= 1;        // the extended header
    CHECK(Run(bad, k, {}, nullptr, &names) == N3dsDecrypt::WrongValues && names.size() == 2);
    bad = enc;
    {
        const size_t romfs = (size_t)(bad[0x1B0] | bad[0x1B1] << 8) * 0x200;
        bad[romfs + 0x40] ^= 1;    // inside the RomFS's hashed start
    }
    CHECK(Run(bad, k, {}, nullptr, &names) == N3dsDecrypt::WrongValues && names.size() == 3);
    // a part that reaches past the NCCH's own size (but not past the file): refused, though its hashed start fits
    bad = enc;
    bad[0x1B4]++;                  // the RomFS one unit longer
    bad.resize(bad.size() + 0x200, 0);
    CHECK(Run(bad, k, {}) == N3dsDecrypt::Damaged);
    // a part over another: the RomFS moved into the ExeFS
    bad = enc;
    Put32(bad, 0x1B0, 0xA00 / 0x200 + 1);
    CHECK(Run(bad, k, {}) == N3dsDecrypt::Damaged);
    // an ExeFS file over another one, every hash right: the icon made long enough to reach into the code
    {
        How noSeed = how;
        noSeed.seeded = false;
        Bytes over = plain;
        const uint32_t codeOff = (uint32_t)(over[0xA00 + 0x18] | over[0xA00 + 0x19] << 8);   // (.code is the second entry)
        Put32(over, 0xA00 + 0xC, codeOff + 0x10);
        PutHash(over, 0xA00 + 0x1E0, over.data() + 0xA00 + 0x200, codeOff + 0x10);
        PutHash(over, 0x1C0, over.data() + 0xA00, 0x200);
        CHECK(Run(EncryptNcch(over, noSeed, k), k, {}) == N3dsDecrypt::Damaged);
        // (one byte short of it: fine, so it is the overlap that is refused)
        Put32(over, 0xA00 + 0xC, codeOff);
        PutHash(over, 0xA00 + 0x1E0, over.data() + 0xA00 + 0x200, codeOff);
        PutHash(over, 0x1C0, over.data() + 0xA00, 0x200);
        CHECK(Run(EncryptNcch(over, noSeed, k), k, {}) == N3dsDecrypt::Ok);
    }
    // the file that gets it is told the size first, once everything was checked; no room: nothing is written
    {
        MemSource in(enc);
        VecSink sink;
        std::vector<std::string> m;
        CHECK(N3dsPlain_DecryptFile(in, k, {}, sink, m) == N3dsDecrypt::Ok && sink.told == plain.size());
        VecSink small;
        small.room = plain.size() - 1;
        CHECK(N3dsPlain_DecryptFile(in, k, {}, small, m) == N3dsDecrypt::WriteFailed && small.b.empty() && small.told == plain.size());
        VecSink unasked;
        CHECK(N3dsPlain_DecryptFile(in, NamedKeys(), {}, unasked, m) == N3dsDecrypt::MissingValues && unasked.told == 0);
    }
    // a full disk: WriteFailed, never Ok
    {
        MemSource in(enc);
        VecSink sink;
        sink.limit = 0x1000;
        std::vector<std::string> m;
        CHECK(N3dsPlain_DecryptFile(in, k, {}, sink, m) == N3dsDecrypt::WriteFailed);
    }
    // packages: missing common key Y named, a wrong one doesn't open the title key, content 0 missing
    const Bytes cia = MakeCia(enc, k, 2, true);
    less = k;
    less.erase("common2");
    CHECK(Run(cia, less, {}, nullptr, &names) == N3dsDecrypt::MissingValues && names == std::vector<std::string>{ "common2" });
    less = k;
    less["common2"][0] ^= 1;
    CHECK(Run(cia, less, {}, nullptr, &names) == N3dsDecrypt::WrongValues);
    CHECK(names == (std::vector<std::string>{ "generator", "slot0x3DKeyX", "common2" }));
    CHECK(Run(MakeCia(enc, k, 2, true, false), k, {}) == N3dsDecrypt::Ok);   // content 1 not in it: fine
    // a package's own fields at their edges (where its ticket and TMD lie: from its head, as the module finds them)
    const auto al = [](size_t x) { return (x + 63) & ~(size_t)63; };
    const auto get32 = [](const Bytes& b, size_t at) { return (uint32_t)(b[at] | b[at + 1] << 8 | b[at + 2] << 16 | (uint32_t)b[at + 3] << 24); };
    const size_t sig = 4 + 0x100 + 0x3C, tik = al(0x2020) + al(get32(cia, 8)), tmd = tik + al(get32(cia, 0xC));
    bad = cia;
    bad[tik + sig + 0xB1] = 6;     // a common key index there is no key Y for
    CHECK(Run(bad, k, {}) == N3dsDecrypt::Damaged);
    bad = cia;
    PutBE16(bad, tmd + sig + 0x9E, 3);   // three contents, records for two
    CHECK(Run(bad, k, {}) == N3dsDecrypt::Damaged);
    PutBE16(bad, tmd + sig + 0x9E, 0xFFFF);
    CHECK(Run(bad, k, {}) == N3dsDecrypt::Damaged);
    bad = MakeCia(enc, k, 0, false, false);   // content 0 says it is longer than the contents (the file goes on)
    {
        const size_t rec = tmd + sig + 0xC4 + 0x900;
        PutBE64(bad, rec + 8, enc.size() + 0x200);
        bad.resize(bad.size() + 0x400, 0);
        CHECK(Run(bad, k, {}) == N3dsDecrypt::Damaged);
    }
}

// Every header field, cut, flipped and set to edges: never outside the file (the address and UB checkers watch), never
// Ok for a file whose hashes no longer fit
void TestDamaged()
{
    const NamedKeys k = MadeUpKeys();
    const N3dsSeeds seeds = MadeUpSeeds();
    How how;
    how.method = 1;
    how.seeded = true;
    const Bytes enc = EncryptNcch(MakePlain(how), how, k);
    const Bytes files[] = { enc, MakeCard(enc), MakeCia(enc, k, 1, true), MakeCia(enc, k, 0, false) };
    // (N3DS_KEY_TEST_RUNS: more changed files per kind, and another seed, for a longer run by hand)
    const char* env = std::getenv("N3DS_KEY_TEST_RUNS");
    const int runsEach = env ? std::atoi(env) : 400;
    std::mt19937 rng(env ? (unsigned)std::atoi(env) : 1234u);
    const uint32_t edges[] = { 0, 1, 2, 0xF, 0x10, 0x1FF, 0x200, 0x7FFFFFFF, 0x80000000, 0xFFFFFFFE, 0xFFFFFFFF };
    int ok = 0, runs = 0;
    for (const Bytes& f : files)
    {
        for (size_t cut : { (size_t)0, (size_t)0x10, (size_t)0x1FF, (size_t)0x200, (size_t)0x9FF, f.size() / 2, f.size() - 1 })
            CHECK(Run(Bytes(f.begin(), f.begin() + (ptrdiff_t)std::min(cut, f.size())), k, seeds) != N3dsDecrypt::Ok || cut >= f.size());
        // the header's fields (the NCCH's, the card's, the package's head, ticket and TMD all lie in the first 0x3200)
        const size_t span = std::min<size_t>(f.size(), 0x3200);
        for (int n = 0; n < runsEach; n++)
        {
            Bytes m = f;
            const size_t at = rng() % span & ~(size_t)3;
            switch (rng() % 3)
            {
            case 0: m[at] ^= (uint8_t)(1u << (rng() % 8)); break;
            case 1: if (at + 4 <= m.size()) Put32(m, at, edges[rng() % std::size(edges)]); break;
            default: if (at + 4 <= m.size()) PutBE32(m, at, edges[rng() % std::size(edges)]); break;
            }
            Bytes out;
            const N3dsDecrypt r = Run(m, k, seeds, &out);
            runs++;
            if (r == N3dsDecrypt::Ok)
            {
                ok++;
                CHECK(out.size() <= m.size());
            }
        }
    }
    std::printf("  damaged files: %d runs, %d still opened (changes outside what is hashed)\n", runs, ok);
}

void TestSeedDb()
{
    N3dsSeeds s;
    Bytes db(16 + 2 * 32);
    Put32(db, 0, 2);
    Put64(db, 16, 0x0004000000123400ull);
    Put64(db, 48, kProgramId);
    const auto seed = MadeUp("seed");
    std::copy(seed.begin(), seed.end(), db.begin() + 56);
    CHECK(N3dsPlain_ParseSeedDb(db, s) && s.size() == 2 && s.at(kProgramId) == seed);
    Put32(db, 0, 3);   // a count that doesn't fit the file
    N3dsSeeds t;
    CHECK(!N3dsPlain_ParseSeedDb(db, t) && t.empty());
    Put32(db, 0, 0xFFFFFFFF);
    CHECK(!N3dsPlain_ParseSeedDb(db, t));
    CHECK(!N3dsPlain_ParseSeedDb(Bytes(15), t));
    Put32(db, 0, 1);
    N3dsSeeds u;
    u[0x0004000000123400ull] = MadeUp("kept");
    CHECK(N3dsPlain_ParseSeedDb(db, u) && u.at(0x0004000000123400ull) == MadeUp("kept"));   // an entry there is kept
    N3dsPlain_WipeSeeds(u);
    CHECK(u.empty());
}
#endif   // RECOMP_PLAYER_KEYS

fs::path TestFolder()
{
    static const fs::path p = fs::temp_directory_path() / ("recomp_n3ds_key_test_" + std::to_string(std::random_device()()));
    return p;
}
void WriteFile(const fs::path& p, const Bytes& b)
{
    fs::create_directories(p.parent_path());
    std::ofstream f(p, std::ios::binary | std::ios::trunc);
    f.write((const char*)b.data(), (std::streamsize)b.size());
}
void WriteText(const fs::path& p, const std::string& s) { WriteFile(p, Bytes(s.begin(), s.end())); }
[[maybe_unused]] Bytes ReadFile(const fs::path& p)
{
    std::ifstream f(p, std::ios::binary);
    return Bytes(std::istreambuf_iterator<char>(f), {});
}

// Where an install writes before it is done (n3ds_plain.cpp kPartName)
[[maybe_unused]] fs::path Part(fs::path to) { return to += ".recomparch-part"; }

// The key file's row: the names players' files already use, any letter case, nothing else kept
void TestKeyFile()
{
    const PlayerKeyInfo& info = PlayerKey_Info(PlayerKey::N3ds);
    CHECK(PlayerKey_Named(PlayerKey::N3ds) && PlayerKey_FileOnly(PlayerKey::N3ds) && PlayerKey_Size(PlayerKey::N3ds) == 0);
    CHECK(std::string(info.file) == "3ds.key" && std::string(info.console) == "3DS" && !info.copy);
    // the row's list and the module's names are the same
    size_t n = 0;
    for (const char* const* p = info.names; *p; p++, n++) CHECK(N3dsPlain_KeyNames()[n].first == *p);
    CHECK(n == N3dsPlain_KeyNames().size() && n == 12);
    PlayerKey_SetFolder(TestFolder());
    CHECK(PlayerKey_Path(PlayerKey::N3ds) == TestFolder() / "keys" / "3ds.key");
    KeyBytes kb;
    // "name=hex" without spaces, names in other letter cases, lines of other things (left out)
    CHECK(PlayerKey_Parse(PlayerKey::N3ds, "slot0x25keyx=0A0B\nGENERATOR = ff\notherKeyY=0102\npsp_a = 01\n", kb));
    CHECK(std::string(kb.begin(), kb.end()) == "generator = FF\nslot0x25KeyX = 0A0B\n");
    CHECK(PlayerKey_Check(PlayerKey::N3ds, kb));
    CHECK(!PlayerKey_Parse(PlayerKey::N3ds, "otherKeyY = 0102\n", kb));
    // other lines may be anything: a heading, a note, an empty value, a name that only starts like one on the list
    CHECK(PlayerKey_Parse(PlayerKey::N3ds, "\xEF\xBB\xBFslot0x18KeyX=01\r\n[AES]\nnote=text\nempty=\nslot0x25KeyXold=0A\nslot0x25Key=0B\n", kb));
    CHECK(std::string(kb.begin(), kb.end()) == "slot0x18KeyX = 01\n");
    // ... but a listed name's value must be one
    CHECK(!PlayerKey_Parse(PlayerKey::N3ds, "slot0x18KeyX = 01\nslot0x25KeyX = text\n", kb));
    CHECK(!PlayerKey_Parse(PlayerKey::N3ds, "slot0x2CKeyX = 01\nSLOT0X2CKEYX = 02\n", kb));   // twice, different
    CHECK(PlayerKey_Parse(PlayerKey::N3ds, "slot0x2CKeyX = 01\nSLOT0X2CKEYX = 01\n", kb));    // twice, the same
    const fs::path pick = TestFolder() / "pick" / "aes_keys.txt";
    WriteText(pick, "slot0x2CKeyX = 01\nSLOT0X2CKEYX = 02\n");
    CHECK(PlayerKey_ParseMessage(PlayerKey::N3ds, pick).find("slot0x2CKeyX is in the file twice") != std::string::npos);
    WriteText(pick, "[AES]\nnote=text\nslot0x25KeyX = text\n");
    CHECK(PlayerKey_ParseMessage(PlayerKey::N3ds, pick) == "Line 3 of the key file isn't \"name = hex digits\".");
    // (the PSP's own form stays strict)
    CHECK(!PlayerKey_Parse(PlayerKey::Psp, "[AES]\npsp_a = ff\n", kb));
    WriteText(pick, "dlpKeyY = 01\n");
    CHECK(PlayerKey_ParseMessage(PlayerKey::N3ds, pick) == "That file doesn't hold 3DS keys. It needs a line for each: name = hex digits.");
    // the PSP's row is unchanged by the list (prefix rows keep what starts with the prefix)
    CHECK(PlayerKey_Parse(PlayerKey::Psp, "psp_b = 0a0b\nslot0x25KeyX = 01\npsp_a=ff\n", kb) &&
          std::string(kb.begin(), kb.end()) == "psp_a = FF\npsp_b = 0A0B\n");
    const std::string need = PlayerKey_NeededError(PlayerKey::N3ds, "This 3DS game");
    PlayerKey which = PlayerKey::Wii;
#if RECOMP_PLAYER_KEYS
    CHECK(need == "This 3DS game is encrypted: the 3DS key file is needed.");
    CHECK(PlayerKey_IsMissingError(need, &which) && which == PlayerKey::N3ds);
    // saved: the fixed form, owner only; a value of the wrong size refused at save (the module's check)
    std::string error;
    CHECK(PlayerKey_ParseFile(PlayerKey::N3ds, pick, kb) == false);
    WriteText(pick, KeyText(MadeUpKeys(), false) + "otherKeyY=0102\n");
    CHECK(PlayerKey_ParseFile(PlayerKey::N3ds, pick, kb) && PlayerKey_Save(PlayerKey::N3ds, kb, error) && error.empty());
    CHECK(PlayerKey_Have(PlayerKey::N3ds));
    const Bytes stored = ReadFile(PlayerKey_Path(PlayerKey::N3ds));
    CHECK(std::string(stored.begin(), stored.end()).find("otherKeyY") == std::string::npos);
    CHECK(std::count(stored.begin(), stored.end(), '\n') == 12);
#ifndef _WIN32
    CHECK((fs::status(PlayerKey_Path(PlayerKey::N3ds)).permissions() & fs::perms::all) == (fs::perms::owner_read | fs::perms::owner_write));
#endif
    CHECK(PlayerKey_Parse(PlayerKey::N3ds, "slot0x25KeyX = 0011\n", kb) && !PlayerKey_Save(PlayerKey::N3ds, kb, error));
    CHECK(error == "The value slot0x25KeyX has 4 hex digits; it needs 32.");
    CHECK(ReadFile(PlayerKey_Path(PlayerKey::N3ds)) == stored);   // the old file stays
#else
    CHECK(need == "This 3DS game is encrypted, which this version of the program doesn't read.");
    CHECK(!PlayerKey_IsMissingError(need, &which));
#endif
}

// As the installer asks: the files on disk, the stored key file, seeddb.bin files
void TestInstall()
{
    How how;
    how.method = 1;
    const Bytes plain = MakePlain(how);
    const fs::path game = TestFolder() / "games" / "made-up.cxi", to = TestFolder() / "out" / "game.cxi";
    std::error_code ec;
    fs::remove(PlayerKey_Path(PlayerKey::N3ds), ec);
    // a plain game: nothing to do, in every build
    WriteFile(game, plain);
    N3dsOpenResult r = N3dsPlain_Install(game, to, {});
    CHECK(r.what == N3dsOpen::AlreadyPlain && !fs::exists(to));
    WriteFile(game, MakeCard(plain));
    CHECK(N3dsPlain_Install(game, to, {}).what == N3dsOpen::AlreadyPlain && !fs::exists(to));
    WriteText(game, "not a game");
    CHECK(N3dsPlain_Install(game, to, {}).what == N3dsOpen::Refused);
    // a package whose game is readable: unpacked without a key file, in every build, whatever its marks say
    const auto encrypted = [&] {
        n3ds::FileSource f(game);
        return N3dsPlain_IsEncrypted(f);
    };
    const auto installs = [&](const Bytes& package, const Bytes& want) {
        WriteFile(game, package);
        fs::remove(to, ec);
        const N3dsOpenResult got = N3dsPlain_Install(game, to, {});
        return !encrypted() && got.what == N3dsOpen::Plain && got.message.empty() && ReadFile(to) == want && !fs::exists(Part(to));
    };
    CHECK(!PlayerKey_Have(PlayerKey::N3ds));
    CHECK(installs(MakeCia(plain, MadeUpKeys(), 0, false), plain));
    Bytes unmarked = plain;   // (a tool that decrypted it and left the header's mark alone)
    unmarked[0x188 + 7] &= (uint8_t)~4;
    CHECK(installs(MakeCia(unmarked, MadeUpKeys(), 0, false), unmarked));
    Bytes marked = MakeCia(plain, MadeUpKeys(), 0, false);   // (... or the package's)
    PutBE16(marked, CiaRecord(marked) + 6, 1);
    CHECK(installs(marked, plain));
    Bytes data = plain;       // (only data, no program: said so, not "damaged")
    data[0x188 + 5] = 1;
    WriteFile(game, MakeCia(data, MadeUpKeys(), 0, false));
    fs::remove(to, ec);
    r = N3dsPlain_Install(game, to, {});
    CHECK(r.what == N3dsOpen::Refused && r.message == "This 3DS file holds no game that can be run, only data (a manual or an add-on).");
    CHECK(!fs::exists(to));
#if RECOMP_PLAYER_KEYS
    const NamedKeys k = MadeUpKeys();
    const Bytes enc = EncryptNcch(plain, how, k);
    WriteFile(game, enc);
    {
        n3ds::FileSource f(game);
        CHECK(N3dsPlain_IsEncrypted(f));
    }
    // no key file: the prompt, and nothing is made on the disk, not even the folder
    const fs::path fresh = TestFolder() / "fresh" / "game.cxi";
    r = N3dsPlain_Install(game, fresh, {});
    CHECK(r.what == N3dsOpen::AskKeyFile && PlayerKey_IsMissingError(r.message) && r.missing.empty() && !fs::exists(fresh.parent_path()));
    CHECK(r.message == "This 3DS game is encrypted: the 3DS key file is needed. A decrypted copy of the game works too.");
    for (bool contentEncrypted : { false, true })
    {
        WriteFile(game, MakeCia(enc, k, 0, contentEncrypted));
        CHECK(encrypted() && PlayerKey_IsMissingError(N3dsPlain_Install(game, fresh, {}).message) && !fs::exists(fresh.parent_path()));
    }
    // a game with the all-zero key needs no value, so no key file either
    {
        How zero;
        zero.fixed = true;
        const Bytes zeroPlain = MakePlain(zero);
        WriteFile(game, EncryptNcch(zeroPlain, zero, k));
        CHECK(N3dsPlain_Install(game, to, {}).what == N3dsOpen::Plain && ReadFile(to) == zeroPlain);
        fs::remove(to, ec);
    }
    // the key file as public pages describe it has no generator (names only here, the values made up): it is saved, the
    // game says by name what is missing, and a decrypted copy still installs
    {
        std::string documented;
        for (const char* name : { "slot0x0DKeyX", "slot0x0DKeyY", "slot0x0DKeyN", "slot0x18KeyX", "slot0x1BKeyX", "slot0x25KeyX", "slot0x2CKeyX", "slot0x2DKeyX",
                                  "slot0x2DKeyY", "slot0x2DKeyN", "slot0x31KeyX", "slot0x31KeyY", "slot0x31KeyN", "slot0x3DKeyX", "common0", "common1" })
            documented += std::string(name) + "=" + Hex(MadeUp(name).data(), 16) + "\n";
        std::string why;
        KeyBytes some;
        CHECK(PlayerKey_Parse(PlayerKey::N3ds, documented, some) && PlayerKey_Save(PlayerKey::N3ds, some, why));
        for (const Bytes& f : { enc, MakeCia(enc, k, 0, true) })
        {
            WriteFile(game, f);
            r = N3dsPlain_Install(game, fresh, {});
            CHECK(r.what == N3dsOpen::AskKeyFile && r.missing == std::vector<std::string>{ "generator" } && !PlayerKey_IsMissingError(r.message));
            CHECK(r.message == "Your 3DS key file lacks a value this game needs: generator. A decrypted copy of the game works too.");
            CHECK(!fs::exists(fresh.parent_path()));
        }
        CHECK(installs(MakeCia(plain, k, 0, false), plain));
        fs::remove(to, ec);
        WriteFile(game, enc);
    }
    // a key file without the value this game needs: named, not the "key file is needed" prompt
    NamedKeys less = k;
    less.erase("slot0x25KeyX");
    std::string error;
    KeyBytes kb;
    CHECK(PlayerKey_Parse(PlayerKey::N3ds, KeyText(less), kb) && PlayerKey_Save(PlayerKey::N3ds, kb, error));
    r = N3dsPlain_Install(game, to, {});
    CHECK(r.what == N3dsOpen::AskKeyFile && r.missing == std::vector<std::string>{ "slot0x25KeyX" } && !PlayerKey_IsMissingError(r.message));
    CHECK(!fs::exists(to) && !fs::exists(Part(to)));
    // the whole key file: the plain .cxi, the same bytes, nothing beside it
    CHECK(PlayerKey_Parse(PlayerKey::N3ds, KeyText(k), kb) && PlayerKey_Save(PlayerKey::N3ds, kb, error));
    // a file of the player's called game.cxi.part stays as it is, through a good install and a refused one
    const fs::path own = fs::path(to) += ".part";
    WriteText(own, "the player's own");
    CHECK(N3dsPlain_Install(game, to, {}).what == N3dsOpen::Plain && ReadFile(to) == plain && !fs::exists(Part(to)));
    fs::remove(to, ec);
    WriteFile(game, Bytes(enc.begin(), enc.begin() + (ptrdiff_t)enc.size() / 2));
    CHECK(N3dsPlain_Install(game, to, {}).what != N3dsOpen::Plain && !fs::exists(to) && !fs::exists(Part(to)));
    WriteFile(game, enc);
    CHECK(fs::file_size(own) == 16);
    fs::remove(own, ec);
    // what an install that was cut off left at our own name is replaced; a folder there is left alone
    WriteFile(Part(to), Bytes(plain.size() * 2, 0x11));
    CHECK(N3dsPlain_Install(game, to, {}).what == N3dsOpen::Plain && ReadFile(to) == plain && !fs::exists(Part(to)));
    fs::remove(to, ec);
    fs::create_directories(Part(to));
    CHECK(N3dsPlain_Install(game, to, {}).what == N3dsOpen::Refused && fs::is_directory(Part(to)));
    fs::remove(Part(to), ec);
#ifndef _WIN32
    // a link there is taken away, and what it points to stays
    const fs::path target = TestFolder() / "target.txt";
    WriteText(target, "not ours");
    fs::create_symlink(target, Part(to), ec);
    CHECK(!ec && N3dsPlain_Install(game, to, {}).what == N3dsOpen::Plain && ReadFile(to) == plain && fs::file_size(target) == 8);
    fs::remove(to, ec);
#endif
    r = N3dsPlain_Install(game, to, {});
    CHECK(r.what == N3dsOpen::Plain && r.message.empty());
    CHECK(ReadFile(to) == plain && !fs::exists(Part(to)));
    // every hash right and still no program the loader takes (an address off its page): written, read back, taken away again
    Bytes odd = plain;
    Put32(odd, 0x200 + 0x10, 0x00100001);
    PutHash(odd, 0x160, odd.data() + 0x200, 0x400);
    WriteFile(game, EncryptNcch(odd, how, k));
    fs::remove(to, ec);
    r = N3dsPlain_Install(game, to, {});
    CHECK(r.what == N3dsOpen::Damaged && !fs::exists(to) && !fs::exists(Part(to)));
    // a package and a card image the same way
    WriteFile(game, MakeCia(enc, k, 0, true));
    fs::remove(to, ec);
    CHECK(N3dsPlain_Install(game, to, {}).what == N3dsOpen::Plain && ReadFile(to) == plain);
    WriteFile(game, MakeCard(enc));
    CHECK(N3dsPlain_Install(game, to, {}).what == N3dsOpen::Plain && ReadFile(to) == plain);
    // a seed: asked for without one; found in a seeddb.bin
    how.seeded = true;
    const Bytes plainSeed = MakePlain(how);
    WriteFile(game, EncryptNcch(plainSeed, how, k));
    fs::remove(to, ec);
    const fs::path db = TestFolder() / "keys" / "seeddb.bin", none = TestFolder() / "keys" / "none.bin";
    r = N3dsPlain_Install(game, to, { db, none });
    CHECK(r.what == N3dsOpen::AskSeed && !r.message.empty() && !fs::exists(to));
    Bytes seeddb(16 + 32);
    Put32(seeddb, 0, 1);
    Put64(seeddb, 16, kProgramId);
    const auto seed = MadeUp("seed");
    std::copy(seed.begin(), seed.end(), seeddb.begin() + 24);
    WriteFile(db, seeddb);
    r = N3dsPlain_Install(game, to, { none, db });
    CHECK(r.what == N3dsOpen::Plain && ReadFile(to) == plainSeed);
    // wrong values: asked again, with the names
    NamedKeys wrong = k;
    wrong["slot0x25KeyX"][0] ^= 1;
    CHECK(PlayerKey_Parse(PlayerKey::N3ds, KeyText(wrong), kb) && PlayerKey_Save(PlayerKey::N3ds, kb, error));
    fs::remove(to, ec);
    r = N3dsPlain_Install(game, to, { db });
    CHECK(r.what == N3dsOpen::AskKeyFile && r.missing.size() == 3 && !fs::exists(to));
#else
    // without player keys: an encrypted game is refused with the neutral sentence, nothing asked for, nothing written
    fs::remove(to, ec);
    Bytes enc = plain;
    enc[0x188 + 7] &= (uint8_t)~4;
    enc[0x200 + 0x10] ^= 1;   // (a hash no longer fits: the loader calls it encrypted)
    WriteFile(game, enc);
    r = N3dsPlain_Install(game, to, {});
    CHECK(r.what == N3dsOpen::Refused && !PlayerKey_IsMissingError(r.message) && !fs::exists(to));
    CHECK(r.message == "This 3DS game is encrypted, which this version of the program doesn't read.");
    CHECK(!PlayerKey_Supported());
    WriteFile(game, MakeCia(enc, MadeUpKeys(), 0, false));   // the same in a package, and a package encrypted itself
    CHECK(encrypted());
    r = N3dsPlain_Install(game, to, {});
    CHECK(r.what == N3dsOpen::Refused && !fs::exists(to) && r.message == "This 3DS game is encrypted, which this version of the program doesn't read.");
    Bytes locked = MakeCia(plain, MadeUpKeys(), 0, false);
    PutBE16(locked, CiaRecord(locked) + 6, 1);
    for (size_t i = locked.size() - 0x400 - plain.size(); i < locked.size(); i++) locked[i] ^= 0x5C;   // (stands for the encryption)
    WriteFile(game, locked);
    CHECK(encrypted());
    r = N3dsPlain_Install(game, to, {});
    CHECK(r.what == N3dsOpen::Refused && !fs::exists(to) && r.message == "This 3DS game is encrypted, which this version of the program doesn't read.");
    MemSource in(enc);
    VecSink sink;
    std::vector<std::string> m;
    CHECK(N3dsPlain_DecryptFile(in, MadeUpKeys(), {}, sink, m) == N3dsDecrypt::NotSupported && sink.b.empty());
#endif
}
}   // namespace

int main()
{
#if RECOMP_PLAYER_KEYS
    TestBlocks();
    TestNcch();
    TestDamaged();
    TestSeedDb();
#endif
    TestKeyFile();
    TestInstall();
    std::error_code ec;
    fs::remove_all(TestFolder(), ec);
    if (g_failed)
    {
        std::printf("%d of %d checks FAILED\n", g_failed, g_checks);
        return 1;
    }
#if RECOMP_PLAYER_KEYS
    std::printf("OK (3DS key test, %d checks)\n", g_checks);
#else
    std::printf("OK (3DS key test, without player keys, %d checks)\n", g_checks);
#endif
    return 0;
}
