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
