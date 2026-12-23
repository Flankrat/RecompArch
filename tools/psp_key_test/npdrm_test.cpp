// SPDX-License-Identifier: GPL-3.0-or-later
// Tests for psp_npdrm (PSP downloaded games: JPCSP's BB MAC / BB cipher, PGD blocks, the licence file and act.dat).
// Every value here is MADE UP (bytes from a counter); the licence file and act.dat are built by the test itself with
// AES the way the steps open them. What they show: the BB MAC checks its own MACs and a changed byte fails; the key a
// MAC was made with comes back out of it (GetKeyFromBBMac); BB-cipher encryption and PspPgd_Decrypt are each other's
// inverse; a made-up licence + act.dat + OpenPSID give back the licence's key; every value a step needs is named when
// it's missing; console-bound modes are refused; content IDs are read and compared. What they can't show: that a real
// PSN game opens (that needs the player's real files).
#include "psp_npdrm.h"
#include <algorithm>
#include <cstdio>
#include <cstring>
#if RECOMP_PLAYER_KEYS
extern "C" {
#include "psp_decrypt/ext/libkirk/AES.h"
}
#endif
#define CHECK(c) do { if (!(c)) { std::printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #c); fails++; } } while (0)

#if RECOMP_PLAYER_KEYS
static PspBytes Counter(size_t n, uint32_t x)
{
    PspBytes b(n);
    for (auto& v : b) { x = x * 1103515245u + 12345u; v = (uint8_t)(x >> 16); }
    return b;
}

static NamedKeys MadeUp(uint32_t x)
{
    NamedKeys k;
    for (auto& [name, size] : PspNpdrm_KeyNames()) { k[name] = Counter(size, x); x += 77; }
    return k;
}
static void AesEnc(const uint8_t key[16], const uint8_t in[16], uint8_t out[16])
{
    AES_ctx a; AES_set_key(&a, key, 128); AES_encrypt(&a, in, out);
}

// ---- Known answers. The tests further down make MACs and ciphertexts with the port itself, so a step that is wrong
// the same way in both directions (e.g. a missed shift in MacFinal, the cipher's counter in the wrong word) would
// still pass them. The values below were computed by JPCSP 00ac4d6d's OWN AMCTRL.java and DRM.java (its stripped
// copies, compiled in a small Java harness that stays outside this repository; KIRK commands 4 and 7 taken verbatim
// from its KIRK.java) with exactly these MADE-UP inputs: every value is Counter(16, seed), the data are counters too.
// So each expected byte string is the output of made-up values, not a key.
static PspBytes FromHex(const char* h)
{
    PspBytes b;
    for (; h[0] && h[1]; h += 2)
    {
        auto nib = [](char c) { return c <= '9' ? c - '0' : c - 'a' + 10; };
        b.push_back((uint8_t)(nib(h[0]) << 4 | nib(h[1])));
    }
    return b;
}
static uint64_t Fnv1a(const uint8_t* p, size_t n)
{
    uint64_t h = 0xcbf29ce484222325ull;
    while (n--) { h ^= *p++; h *= 0x100000001b3ull; }
    return h;
}

static void KnownAnswers(int& fails)
{
    // the made-up values, by name (the harness's KeyVault holds the same: Counter(16, seed))
    const std::pair<const char*, uint32_t> seeds[] = {
        {"psp_npdrm_amHashKey3", 0x1003}, {"psp_npdrm_amHashKey4", 0x1004}, {"psp_npdrm_amHashKey5", 0x1005},
        {"psp_npdrm_drmRifKey", 0x1010}, {"psp_npdrm_drmActdatKey", 0x1011}, {"psp_openpsid", 0x1100},
        {"psp_kirk_vault_38", 0x1038}, {"psp_kirk_vault_39", 0x1039}, {"psp_kirk_vault_3a", 0x103A}, {"psp_kirk_vault_63", 0x1063}};
    NamedKeys k;
    for (auto& [name, seed] : seeds) k[name] = Counter(16, seed);
    const PspBytes gameKey = Counter(16, 0x2000);

    // BB MAC over Counter(len, len): MacFinal with the game key, MacFinal with no key, and GetKeyFromBBMac with the
    // MAC Counter(16, 0x3000 + len). Lengths with a full last block (16, 0x800, 0x810) and a short one (37, 0x1234)
    struct MacKat { int mode, len; const char *withKey, *noKey, *keyFromMac; };
    static const MacKat macs[] = {
        {1, 0x10, "3a2838dd9a1705250020a831223751d9", "58da7dbd3c1a51aa527ef55ee3401359", "60e29c8670698d188002013cb98d9048"},
        {1, 0x25, "6d369942e52d1f66df76f471d91318c3", "e346c934d87c676b10e6fe053e80d539", "b912a52f8079f1109265eb812bb5f16b"},
        {1, 0x800, "9a20fb9804f0e79e33cd3df587f9ff4d", "507e44b9192f08f3d7f0f34fefd0850b", "17e785d459fc0e4d8a2f7a683dc1801b"},
        {1, 0x810, "e5912797dcffcf40cc1903f4cbfae782", "70b9bdcad85312f070df8473af50cf8f", "789a11f9a78a7c2b29bbc313beaf9e39"},
        {1, 0x1234, "a4692827efa7655a3451a95be1322de7", "8be29a36c08664428a4d6bc0db4b17b6", "9ef37aad965e490d5504e0891b595c34"},
        {3, 0x10, "3a2838dd9a1705250020a831223751d9", "58da7dbd3c1a51aa527ef55ee3401359", "e6c88d20c2698bbd4274f92aa0261596"},
        {3, 0x25, "6d369942e52d1f66df76f471d91318c3", "e346c934d87c676b10e6fe053e80d539", "76295cedc20570467e81b9d72b382c95"},
        {3, 0x800, "9a20fb9804f0e79e33cd3df587f9ff4d", "507e44b9192f08f3d7f0f34fefd0850b", "2526d8295bb724417913b9316c1fea3e"},
        {3, 0x810, "e5912797dcffcf40cc1903f4cbfae782", "70b9bdcad85312f070df8473af50cf8f", "b3330811aa9d5ef2f5fe7dee701aaf00"},
        {3, 0x1234, "a4692827efa7655a3451a95be1322de7", "8be29a36c08664428a4d6bc0db4b17b6", "c6ec93c22af2d0a06faeaa3293d8cca4"},
    };
    for (const auto& t : macs)
    {
        const PspBytes data = Counter((size_t)t.len, (uint32_t)t.len);
        uint8_t h[16] = {}, got[16] = {};
        {
            PspAmctrl am(k); PspAmctrl::Mac m;
            am.MacInit(m, t.mode); am.MacUpdate(m, data.data(), t.len);
            CHECK(am.MacFinal(m, h, gameKey.data()) == 0 && PspBytes(h, h + 16) == FromHex(t.withKey));
        }
        {
            PspAmctrl am(k); PspAmctrl::Mac m;
            am.MacInit(m, t.mode); am.MacUpdate(m, data.data(), t.len);
            CHECK(am.MacFinal(m, h, nullptr) == 0 && PspBytes(h, h + 16) == FromHex(t.noKey));
        }
        {
            PspAmctrl am(k); PspAmctrl::Mac m;
            am.MacInit(m, t.mode); am.MacUpdate(m, data.data(), t.len);
            const PspBytes mac = Counter(16, 0x3000u + (uint32_t)t.len);
            CHECK(am.GetKeyFromBBMac(m, mac.data(), got) && PspBytes(got, got + 16) == FromHex(t.keyFromMac));
        }
    }

    // BB cipher, decryption (encMode 1, genMode 2): Counter(16 + len, 0x4000 + len) = header + data, opened with the
    // game key; first and last 16 bytes of the result and an FNV-1a hash of all of it. 0x830 and 0x1010 cross the
    // 0x800 blocks, so the counter is carried from block to block
    struct CipherKat { int seed, len; const char *first, *last; uint64_t fnv; };
    static const CipherKat ciphers[] = {
        {0, 0x10, "14659bef9845e262e2b5c0ab4df20874", "14659bef9845e262e2b5c0ab4df20874", 0x0a3599e97b8a7c18ull},
        {0, 0x30, "ce36e14380f3434191b6996c03057f3c", "1ebd64993d973c2d4d15f1426c257041", 0x13fb8b4c311a9bb5ull},
        {0, 0x800, "11cc38f7930ade42aa7d28ee5dc857eb", "ed06ebc97b3d969031d06ff66a7d21db", 0x546d1fd5342c0a9bull},
        {0, 0x830, "3368beb70fc5c0bb4c1a6b622d280534", "eca11da92746d1851717d8afa46d319c", 0x69858e7b2d30f659ull},
        {0, 0x1010, "71966e8dd7d53dfa27607bcade0a8268", "d9242443e84ceb34e9f927a6b5db84b4", 0x8e41d59b79b8ecccull},
        {1, 0x10, "8c229596c6702d809a561fa29e5a328a", "8c229596c6702d809a561fa29e5a328a", 0xf9c4830d17a68986ull},
        {1, 0x30, "5a1efdf6f7f44e705178d70d30957d30", "4188305ae7375aa0826e155a6c1f82a8", 0xc919320778a1799full},
        {1, 0x800, "5f23dcc68236313596815292a0d786fa", "29f310252707cb5aaeeece92c7aa38fe", 0xef0f8e3cd5db42e8ull},
        {1, 0x830, "0d3444927d96a8c0e876e1cd51651345", "86d7c7da4664f542916046cd6b2b62bc", 0x4a2ed0b03df8acd7ull},
        {1, 0x1010, "07dba34684f0a772dc3c4f6a4ad0df42", "534c2a10fdcece7814a4607084c9e414", 0xbae27d6332e29f71ull},
    };
    for (const auto& t : ciphers)
    {
        PspBytes enc = Counter(16 + (size_t)t.len, 0x4000u + (uint32_t)t.len);
        PspAmctrl am(k); PspAmctrl::Cipher c;
        CHECK(am.CipherInit(c, 1, 2, enc.data(), gameKey.data(), t.seed) == 0);
        CHECK(am.CipherUpdate(c, enc.data() + 16, t.len) == 0);
        const uint8_t* d = enc.data() + 16;
        CHECK(PspBytes(d, d + 16) == FromHex(t.first) && PspBytes(d + t.len - 16, d + t.len) == FromHex(t.last));
        CHECK(Fnv1a(d, (size_t)t.len) == t.fnv);
    }

    // Licence + act.dat: index block (byte 15 = index) encrypted with drmRifKey at 0x40, Counter(16, 0x5000) as the
    // licence's key field at 0x50, act.dat = Counter(0x1038, 0x6000). Index 0x7F is the row past act.dat's 0x7F0
    // bytes JPCSP opens (its copy is zero there)
    struct RifKat { int index; const char* key; };
    static const RifKat rifs[] = {
        {0x0, "91fdf2c949f4ce09abd6f26ba9751f5a"}, {0x5, "452e178a41330524402f5e3f659cf178"},
        {0x7e, "7f34de58ca3d9a29e6c86d47c761e25e"}, {0x7f, "7911be8bd83a9207e6052bc5bca022c0"},
    };
    for (const auto& t : rifs)
    {
        PspBytes licence(0x98, 0);
        uint8_t idx[16] = {}; idx[15] = (uint8_t)t.index;
        AesEnc(k.at("psp_npdrm_drmRifKey").data(), idx, licence.data() + 0x40);
        const PspBytes field = Counter(16, 0x5000);
        std::memcpy(licence.data() + 0x50, field.data(), 16);
        std::vector<std::string> missing;
        uint8_t got[16];
        CHECK(PspDrm_KeyFromRif(licence, Counter(0x1038, 0x6000), k, got, missing) == PspNpdrm::Ok &&
              PspBytes(got, got + 16) == FromHex(t.key));
    }
}
#endif

void PspNpdrmTests(int& fails)
{
    std::vector<std::string> missing;
    PspBytes plain;
    // Content IDs (every build)
    const char* cid = "UP9999-RECOMP001_00-MADEUPTESTGAMEAB";
    PspBytes rif(0x98, 0), pbp(0x400, 0);
    std::memcpy(rif.data() + 0x10, cid, std::strlen(cid));
    std::memcpy(pbp.data(), "\0PBP", 4); pbp[0x24] = 0x00; pbp[0x25] = 0x01;     // DATA.PSAR at 0x100
    std::memcpy(pbp.data() + 0x100, "NPUMDIMG", 8);
    std::memcpy(pbp.data() + 0x110, cid, std::strlen(cid));
    CHECK(PspDrm_RifContentId(rif) == cid && PspDrm_PbpContentId(pbp) == cid && PspDrm_RifMatchesGame(rif, pbp));
    PspBytes other = pbp; other[0x110 + 10] ^= 1;
    CHECK(!PspDrm_RifMatchesGame(rif, other));
    CHECK(PspDrm_RifContentId(PspBytes(0x97, 0)).empty() && !PspDrm_RifMatchesGame(PspBytes(0x98, 0), PspBytes(0x98, 0)));
    PspBytes badPbp = pbp; badPbp[0x24] = 0xFF; badPbp[0x25] = 0xFF; badPbp[0x26] = 0xFF;   // PSAR offset past the end
    CHECK(PspDrm_PbpContentId(badPbp).empty());
    CHECK(!PspNpdrm_Message(PspNpdrm::NotSupported, {}).empty());
#if RECOMP_PLAYER_KEYS
    const NamedKeys all = MadeUp(31337);
    uint8_t gameKey[16]; for (int i = 0; i < 16; i++) gameKey[i] = (uint8_t)(0x40 + i * 9);
    CHECK(PspNpdrm_KeyNames().size() == 10);
    KnownAnswers(fails);   // the port against JPCSP's own code, made-up values

    // BB MAC: made with a key, checked with the same key; a changed byte or key fails
    for (int len : {16, 37, 0x800, 0x800 + 0x10, 0x1234})
    {
        PspBytes data = Counter((size_t)len, (uint32_t)len);
        uint8_t mac[16] = {}, back[16] = {};
        {
            PspAmctrl am(all); PspAmctrl::Mac m;
            am.MacInit(m, 1);
            CHECK(am.MacUpdate(m, data.data(), 5) == 0 && am.MacUpdate(m, data.data() + 5, len - 5) == 0);   // in two pieces
            CHECK(am.MacFinal(m, mac, gameKey) == 0 && am.missing().empty());
        }
        {
            PspAmctrl am(all); PspAmctrl::Mac m;
            am.MacInit(m, 1); am.MacUpdate(m, data.data(), len);
            CHECK(am.MacFinal2(m, mac, gameKey) == 0);
            data[len / 2] ^= 1;
            am.MacInit(m, 1); am.MacUpdate(m, data.data(), len);
            CHECK(am.MacFinal2(m, mac, gameKey) == -1);
            data[len / 2] ^= 1;
            uint8_t otherKey[16]; std::memcpy(otherKey, gameKey, 16); otherKey[3] ^= 0x20;
            am.MacInit(m, 1); am.MacUpdate(m, data.data(), len);
            CHECK(am.MacFinal2(m, mac, otherKey) == -1);
            // the key the MAC was made with comes back out of it
            am.MacInit(m, 1); am.MacUpdate(m, data.data(), len);
            CHECK(am.GetKeyFromBBMac(m, mac, back) && std::memcmp(back, gameKey, 16) == 0);
        }
    }

    // BB cipher: encrypted (genMode 1, a fresh random header) and opened by PspPgd_Decrypt (genMode 2, seed 0)
    for (int len : {16, 48, 0x800, 0x1000 + 0x30})
    {
        PspBytes data = Counter((size_t)len, 99), enc(16 + (size_t)len, 0);
        std::memcpy(enc.data() + 16, data.data(), data.size());
        {
            PspAmctrl am(all); PspAmctrl::Cipher c;
            CHECK(am.CipherInit(c, 1, 1, enc.data(), gameKey, 0) == 0);
            CHECK(am.CipherUpdate(c, enc.data() + 16, len) == 0 && am.missing().empty());
            am.CipherFinal(c);
        }
        CHECK(std::memcmp(enc.data() + 16, data.data(), std::min<size_t>(16, data.size())) != 0);
        CHECK(PspPgd_Decrypt(enc, gameKey, 0, 1, all, plain, missing) == PspNpdrm::Ok && missing.empty() && plain == data);
        // another game key gives other bytes (the cipher has no check of its own: the game finds them damaged)
        uint8_t otherKey[16]; std::memcpy(otherKey, gameKey, 16); otherKey[0] ^= 1;
        CHECK(PspPgd_Decrypt(enc, otherKey, 0, 1, all, plain, missing) == PspNpdrm::Ok && plain != data);
        // two encryptions of the same data differ (the header is random)
        PspBytes enc2(16 + (size_t)len, 0);
        std::memcpy(enc2.data() + 16, data.data(), data.size());
        { PspAmctrl am(all); PspAmctrl::Cipher c; am.CipherInit(c, 1, 1, enc2.data(), gameKey, 0); am.CipherUpdate(c, enc2.data() + 16, len); }
        CHECK(enc2 != enc);
    }
    // A PGD block whose length isn't a multiple of 16 is padded with zeros (as JPCSP's DecryptPGD)
    {
        PspBytes enc(16 + 32, 0);
        PspBytes data = Counter(32, 5); std::memcpy(enc.data() + 16, data.data(), 32);
        { PspAmctrl am(all); PspAmctrl::Cipher c; am.CipherInit(c, 1, 1, enc.data(), gameKey, 0); am.CipherUpdate(c, enc.data() + 16, 32); }
        PspBytes cut(enc.begin(), enc.end() - 7);
        CHECK(PspPgd_Decrypt(cut, gameKey, 0, 1, all, plain, missing) == PspNpdrm::Ok && plain.size() == 32);
        CHECK(std::memcmp(plain.data(), data.data(), 16) == 0);       // the whole first block is still the data
    }
    // Every value the PGD path needs is named when it's missing
    {
        PspBytes enc(16 + 64, 0);
        { PspAmctrl am(all); PspAmctrl::Cipher c; am.CipherInit(c, 1, 1, enc.data(), gameKey, 0); am.CipherUpdate(c, enc.data() + 16, 64); }
        for (const char* name : {"psp_npdrm_amHashKey4", "psp_npdrm_amHashKey5", "psp_kirk_vault_38", "psp_kirk_vault_39", "psp_kirk_vault_63"})
        {
            NamedKeys less = all; less.erase(name);
            CHECK(PspPgd_Decrypt(enc, gameKey, 0, 1, less, plain, missing) == PspNpdrm::MissingValues && plain.empty());
            CHECK(std::find(missing.begin(), missing.end(), name) != missing.end());
        }
        NamedKeys shortv = all; shortv["psp_npdrm_amHashKey5"].pop_back();          // wrong size counts as missing
        CHECK(PspPgd_Decrypt(enc, gameKey, 0, 1, shortv, plain, missing) == PspNpdrm::MissingValues);
        CHECK(PspPgd_Decrypt(enc, gameKey, 0, 2, all, plain, missing) == PspNpdrm::NeedsConsole);   // header mode 2
        CHECK(PspPgd_Decrypt(PspBytes(16, 0), gameKey, 0, 1, all, plain, missing) == PspNpdrm::BadInput);
        PspAmctrl am(all); PspAmctrl::Mac m; uint8_t h[16];
        am.MacInit(m, 1); am.MacUpdate(m, enc.data(), 64);
        NamedKeys no3 = all; no3.erase("psp_npdrm_amHashKey3");
        PspAmctrl am3(no3); PspAmctrl::Mac m3; am3.MacInit(m3, 1); am3.MacUpdate(m3, enc.data(), 64);
        CHECK(am3.MacFinal(m3, h, nullptr) != 0 && am3.missing().size() == 1 && am3.missing()[0] == "psp_npdrm_amHashKey3");
        PspAmctrl am2(all); PspAmctrl::Mac m2; am2.MacInit(m2, 2); am2.MacUpdate(m2, enc.data(), 64);
        CHECK(am2.MacFinal(m2, h, nullptr) != 0 && am2.needsConsole());          // mode 2: the fuse key
    }

    // The licence file and act.dat, made up the way the steps open them
    for (int index : {0, 5, 0x7E})
    {
        PspBytes licence(0x98, 0), act(0x1038, 0);
        std::memcpy(licence.data() + 0x10, cid, std::strlen(cid));
        uint8_t idx[16] = {}; idx[15] = (uint8_t)index;
        const PspBytes datKey = Counter(16, 1000 + (uint32_t)index), licKey = Counter(16, 2000), fill = Counter(0x1038, 3);
        std::memcpy(act.data(), fill.data(), fill.size());
        AesEnc(all.at("psp_npdrm_drmRifKey").data(), idx, licence.data() + 0x40);
        uint8_t consoleKey[16];
        AesEnc(all.at("psp_npdrm_drmActdatKey").data(), all.at("psp_openpsid").data(), consoleKey);
        AesEnc(consoleKey, datKey.data(), act.data() + 0x10 + index * 16);
        AesEnc(datKey.data(), licKey.data(), licence.data() + 0x50);
        uint8_t got[16];
        CHECK(PspDrm_KeyFromRif(licence, act, all, got, missing) == PspNpdrm::Ok && std::memcmp(got, licKey.data(), 16) == 0);
        // another console's OpenPSID gives another key (act.dat is tied to the console)
        NamedKeys otherConsole = all; otherConsole["psp_openpsid"][0] ^= 1;
        CHECK(PspDrm_KeyFromRif(licence, act, otherConsole, got, missing) == PspNpdrm::Ok && std::memcmp(got, licKey.data(), 16) != 0);
        if (index == 5)
        {
            for (const char* name : {"psp_npdrm_drmRifKey", "psp_npdrm_drmActdatKey", "psp_openpsid"})
            {
                NamedKeys less = all; less.erase(name);
                uint8_t zero[16] = {};
                CHECK(PspDrm_KeyFromRif(licence, act, less, got, missing) == PspNpdrm::MissingValues && missing.size() == 1 && missing[0] == name);
                CHECK(std::memcmp(got, zero, 16) == 0);
            }
            CHECK(PspDrm_KeyFromRif(PspBytes(licence.begin(), licence.end() - 1), act, all, got, missing) == PspNpdrm::BadInput);
            CHECK(PspDrm_KeyFromRif(licence, PspBytes(0x800, 0), all, got, missing) == PspNpdrm::BadInput);
        }
    }
    // An index the licence can't have (top bit set: JPCSP gives no key)
    {
        PspBytes licence(0x98, 0), act(0x1038, 0);
        uint8_t idx[16] = {}; idx[15] = 0x90;
        AesEnc(all.at("psp_npdrm_drmRifKey").data(), idx, licence.data() + 0x40);
        uint8_t got[16];
        CHECK(PspDrm_KeyFromRif(licence, act, all, got, missing) == PspNpdrm::BadInput);
    }
    CHECK(PspNpdrm_Message(PspNpdrm::MissingValues, {"psp_openpsid"}).find("psp_openpsid") != std::string::npos);
#else
    uint8_t key[16] = {}, got[16];
    CHECK(PspNpdrm_KeyNames().empty());
    CHECK(PspPgd_Decrypt(PspBytes(64, 1), key, 0, 1, NamedKeys{}, plain, missing) == PspNpdrm::NotSupported && plain.empty());
    CHECK(PspDrm_KeyFromRif(rif, PspBytes(0x1038, 0), NamedKeys{}, got, missing) == PspNpdrm::NotSupported);
#endif
}
