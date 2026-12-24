// SPDX-License-Identifier: GPL-3.0-or-later
// Tests for psp_save_crypt (PSP save data with the player's key file). Every value here is MADE UP (bytes from a
// counter); no real value. What they show: our own encrypt/decrypt round trip works for every mode and length, the
// hash catches a wrong value, a wrong game key and damage, every value a mode needs is named when it's missing, and
// no value stays in the buffers. What they can't show: that a real PSP or PPSSPP reads these saves (that needs a
// real save and the player's real key file; see PSP-KEYS-DESIGN.md).
#include "psp_save_crypt.h"
#include <algorithm>
#include <cstdio>
#include <cstring>
#include <set>
#if RECOMP_PLAYER_KEYS
#include "psp_decrypt/psp_key_slots.h"
#include "psp_decrypt/psp_save_chnnlsv.h"   // BuildHash, to make a console-like PARAM.SFO by hand
#include "psp_key_session.h"
int psp_save_test_wiped(void);   // Core/HLE/sceChnnlsv.cpp
#endif
#define CHECK(c) do { if (!(c)) { std::printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #c); fails++; } } while (0)

#if RECOMP_PLAYER_KEYS
static NamedKeys MadeUpValues(uint32_t x)
{
    NamedKeys k;
    for (auto& [name, size] : PspPlain_KeyNames()) { std::vector<uint8_t> v(size); for (auto& b : v) { x = x * 1103515245u + 12345u; b = (uint8_t)(x >> 16); } k[name] = v; }
    return k;
}
static PspBytes MadeUpData(size_t n, uint32_t x)
{
    PspBytes d(n);
    for (auto& b : d) { x = x * 1664525u + 1013904223u; b = (uint8_t)(x >> 24); }
    return d;
}
static NamedKeys Only(const NamedKeys& all, const std::vector<std::string>& names)
{
    NamedKeys k;
    for (auto& n : names) if (all.count(n)) k[n] = all.at(n);
    return k;
}
static bool AllSlotsWiped()
{
    bool ok = true;
    for (auto get : {psp_kirk_slots, psp_prx_slots, psp_save_slots})
    {
        size_t n; PspKeySlot* s = get(&n);
        for (size_t i = 0; i < n; i++)
        {
            if (s[i].loaded) ok = false;
            for (size_t j = 0; j < s[i].size; j++) if (((const uint8_t*)s[i].buf)[j]) ok = false;
        }
    }
    return ok && psp_save_test_wiped();   // and the cipher's KIRK state and work buffer
}
// A made-up PARAM.SFO-like file: the hashes go into 128 bytes at `at`; its length is not a multiple of 16
static PspBytes MadeUpSfo(size_t n, size_t at)
{
    PspBytes s = MadeUpData(n, 99);
    std::memset(s.data() + at, 0, 128);
    return s;
}
#endif

// A made-up PARAM.SFO in the PSP's layout, written by the test: entries TITLE, SAVEDATA_FILE_LIST (99 rows of 32),
// SAVEDATA_PARAMS (128 bytes). Where SAVEDATA_PARAMS' data starts is returned in paramsAt.
static PspBytes MadeUpParamSfo(const char* dataFile, const uint8_t* dataHash, size_t& paramsAt)
{
    struct E { const char* key; uint32_t len; } es[] = {{"SAVEDATA_FILE_LIST", 99 * 32}, {"SAVEDATA_PARAMS", 128}, {"TITLE", 128}};
    std::string keys; std::vector<uint32_t> koff, doff; uint32_t d = 0;
    for (auto& e : es) { koff.push_back((uint32_t)keys.size()); keys += e.key; keys += '\0'; doff.push_back(d); d += e.len; }
    while (keys.size() % 4) keys += '\0';
    uint32_t n = 3, keyStart = 20 + n * 16, dataStart = keyStart + (uint32_t)keys.size();
    PspBytes s(dataStart + d, 0);
    auto put = [&](size_t at, uint32_t v, int bytes) { for (int i = 0; i < bytes; i++) s[at + i] = (uint8_t)(v >> (8 * i)); };
    std::memcpy(s.data(), "\0PSF", 4); put(4, 0x0101, 4); put(8, keyStart, 4); put(12, dataStart, 4); put(16, n, 4);
    for (uint32_t i = 0; i < n; i++) { size_t e = 20 + i * 16; put(e, koff[i], 2); put(e + 2, 0x0004, 2); put(e + 4, es[i].len, 4); put(e + 8, es[i].len, 4); put(e + 12, doff[i], 4); }
    std::memcpy(s.data() + keyStart, keys.data(), keys.size());
    size_t list = dataStart + doff[0];
    std::memcpy(s.data() + list, "OTHER.BIN", 9);                    // row 1: another file
    std::memset(s.data() + list + 13, 0x5C, 16);
    std::memcpy(s.data() + list + 32, dataFile, std::strlen(dataFile));   // row 2: ours
    if (dataHash) std::memcpy(s.data() + list + 32 + 13, dataHash, 16);
    std::memcpy(s.data() + dataStart + doff[2], "Made-up title", 13);
    paramsAt = dataStart + doff[1];
    return s;
}

void PspSaveTests(int& fails)
{
    std::vector<std::string> missing;
    PspBytes file, back;
    uint8_t hash[16];
#if RECOMP_PLAYER_KEYS
    NamedKeys all = MadeUpValues(777);
    uint8_t gameKey[16]; for (int i = 0; i < 16; i++) gameKey[i] = (uint8_t)(0xA0 + i * 3);
    uint8_t otherKey[16]; std::memcpy(otherKey, gameKey, 16); otherKey[5] ^= 0x40;

    // The new names are known to the key file (so its form check keeps and size-checks them) and are all 16 bytes
    std::set<std::string> known; for (auto& [n, s] : PspPlain_KeyNames()) { known.insert(n); if (n.rfind("psp_save_", 0) == 0) CHECK(s == 16); }
    for (int mode : {1, 3, 5}) for (auto& n : PspSave_NeededNames(mode)) CHECK(known.count(n));
    CHECK(PspSave_NeededNames(2).empty() && PspSave_NeededNames(4).empty() && PspSave_NeededNames(6).empty());

    for (int mode : {1, 3, 5})
    {
        const uint8_t* key = mode > 1 ? gameKey : nullptr;
        NamedKeys need = Only(all, PspSave_NeededNames(mode));   // ONLY the listed values: shows the list is enough
        CHECK(need.size() == PspSave_NeededNames(mode).size());
        for (size_t n : {1u, 15u, 16u, 17u, 100u, 2031u, 2032u, 2047u, 2048u, 2049u, 4096u, 5000u, 10000u})
        {
            PspBytes plain = MadeUpData(n, (uint32_t)(n * 7 + mode));
            PspSaveCrypt er = PspSave_Encrypt(mode, plain, key, need, file, hash, missing);
            CHECK(er == PspSaveCrypt::Ok && missing.empty());
            CHECK(file.size() == n + 16);                                     // IV + data, as PPSSPP writes it
            if (file.size() != n + 16)
            {
                std::printf("  mode %d, %zu bytes: result %d, %zu missing%s%s\n", mode, n, (int)er, missing.size(), missing.empty() ? "" : ", first ", missing.empty() ? "" : missing[0].c_str());
                continue;
            }
            CHECK(std::memcmp(file.data() + 16, plain.data(), std::min<size_t>(n, 16)) != 0 || n < 4);
            uint8_t zero[16] = {}; CHECK(std::memcmp(hash, zero, 16) != 0);
            CHECK(AllSlotsWiped());
            CHECK(PspSave_Decrypt(mode, file, key, hash, need, back, missing) == PspSaveCrypt::Ok && missing.empty() && back == plain);
            CHECK(PspSave_Decrypt(mode, file, key, nullptr, need, back, missing) == PspSaveCrypt::Ok && back == plain);   // no hash given
            CHECK(AllSlotsWiped());
            if (n == 5000)
            {
                // The same data twice: a new IV each time, so the files differ, and each opens
                PspBytes file2; uint8_t hash2[16];
                CHECK(PspSave_Encrypt(mode, plain, key, need, file2, hash2, missing) == PspSaveCrypt::Ok);
                CHECK(file2 != file);
                CHECK(PspSave_Decrypt(mode, file2, key, hash2, need, back, missing) == PspSaveCrypt::Ok && back == plain);
                // Damage anywhere (IV, first, middle, last byte) is caught by the hash
                for (size_t at : {(size_t)0, (size_t)15, (size_t)16, file.size() / 2, file.size() - 1})
                {
                    PspBytes bad = file; bad[at] ^= 0x01;
                    CHECK(PspSave_Decrypt(mode, bad, key, hash, need, back, missing) == PspSaveCrypt::WrongValues && back.empty() && missing.empty());
                }
                PspBytes cut = file; cut.resize(file.size() - 16);
                CHECK(PspSave_Decrypt(mode, cut, key, hash, need, back, missing) == PspSaveCrypt::WrongValues && back.empty());
                uint8_t badHash[16]; std::memcpy(badHash, hash, 16); badHash[15] ^= 0x80;
                CHECK(PspSave_Decrypt(mode, file, key, badHash, need, back, missing) == PspSaveCrypt::WrongValues && back.empty());
                // Another game's key: refused by the hash (mode 1 has no game key, so it isn't used there)
                if (mode > 1) CHECK(PspSave_Decrypt(mode, file, otherKey, hash, need, back, missing) == PspSaveCrypt::WrongValues && back.empty());
                // One wrong value of the mode's list. The hash is taken over the ENCRYPTED data (MAC row, then the
                // final value and the game key), so a wrong MAC value is refused, but a wrong cipher value (cipher row,
                // the two values its type xors in) gives wrong data under a hash that matches. That is the PSP's own
                // design, PPSSPP's as well; the game then finds its data damaged. Both shown here.
                for (auto& name : PspSave_NeededNames(mode))
                {
                    bool mac = name == "psp_kirk_vault_03" || name == "psp_kirk_vault_0c" || name == "psp_kirk_vault_10" || name.find("_hash") != std::string::npos;
                    NamedKeys wrong = need; wrong[name][3] ^= 0x10;
                    PspSaveCrypt r = PspSave_Decrypt(mode, file, key, hash, wrong, back, missing);
                    if (mac) CHECK(r == PspSaveCrypt::WrongValues && missing.empty() && back.empty());
                    else CHECK(r == PspSaveCrypt::Ok && missing.empty() && back.size() == plain.size() && back != plain);
                }
                // Each value of the list missing: named exactly (decrypting and encrypting), and nothing done
                for (auto& name : PspSave_NeededNames(mode))
                {
                    NamedKeys less = need; less.erase(name);
                    CHECK(PspSave_Decrypt(mode, file, key, hash, less, back, missing) == PspSaveCrypt::MissingValues && back.empty());
                    CHECK(missing.size() == 1 && missing[0] == name);
                    CHECK(PspSave_Encrypt(mode, plain, key, less, file2, hash2, missing) == PspSaveCrypt::MissingValues && file2.empty());
                    CHECK(missing.size() == 1 && missing[0] == name);
                    CHECK(AllSlotsWiped());
                }
                // A value of the wrong length counts as missing. The name is in the file, so only the adapted code's
                // own checks can name it (KIRK's vault check, psp_save_need_type, psp_save_need_hash): each one exactly
                for (auto& name : PspSave_NeededNames(mode))
                {
                    NamedKeys shortv = need; shortv[name].pop_back();
                    CHECK(PspSave_Decrypt(mode, file, key, hash, shortv, back, missing) == PspSaveCrypt::MissingValues && back.empty());
                    CHECK(missing.size() == 1 && missing[0] == name);
                }
                if (mode > 1)
                {   // Both values the cipher's type xors in, both too short: both named in one go (single &, not &&)
                    NamedKeys shortv = need;
                    for (auto& name : PspSave_NeededNames(mode)) if (name.find("_key") != std::string::npos) shortv[name].pop_back();
                    CHECK(PspSave_Decrypt(mode, file, key, hash, shortv, back, missing) == PspSaveCrypt::MissingValues);
                    CHECK(missing.size() == 2);
                }
                // An empty key file: every value of the list is named at once
                CHECK(PspSave_Decrypt(mode, file, key, hash, NamedKeys{}, back, missing) == PspSaveCrypt::MissingValues);
                CHECK(missing.size() == PspSave_NeededNames(mode).size());
                // A save made in another mode doesn't open in this one
                int other = mode == 5 ? 1 : mode + 2;
                CHECK(PspSave_Decrypt(other, file, other > 1 ? gameKey : nullptr, hash, all, back, missing) == PspSaveCrypt::WrongValues && back.empty());
            }
        }
        // Modes 3 and 5 need the game's key
        CHECK(PspSave_Encrypt(mode, MadeUpData(32, 1), nullptr, all, file, hash, missing) == (mode > 1 ? PspSaveCrypt::BadInput : PspSaveCrypt::Ok));
    }
    // Modes 2, 4, 6: the console's own key, never here
    for (int mode : {2, 4, 6})
    {
        CHECK(PspSave_Encrypt(mode, MadeUpData(32, 1), gameKey, all, file, hash, missing) == PspSaveCrypt::NeedsConsole && file.empty());
        CHECK(PspSave_Decrypt(mode, PspBytes(48, 1), gameKey, nullptr, all, back, missing) == PspSaveCrypt::NeedsConsole && back.empty());
    }
    // Bad input
    CHECK(PspSave_Encrypt(1, PspBytes{}, nullptr, all, file, hash, missing) == PspSaveCrypt::BadInput);
    CHECK(PspSave_Encrypt(7, MadeUpData(32, 1), gameKey, all, file, hash, missing) == PspSaveCrypt::BadInput);
    CHECK(PspSave_Decrypt(1, PspBytes(16, 0), nullptr, nullptr, all, back, missing) == PspSaveCrypt::BadInput);   // an IV and no data
    CHECK(PspSave_Decrypt(0, PspBytes(64, 0), nullptr, nullptr, all, back, missing) == PspSaveCrypt::BadInput);

    // PARAM.SFO's hashes of itself
    for (int em : {1, 3, 5})
    {
        const size_t size = 0x1330 - 5, at = 0x3a0;                  // a length that isn't a multiple of 16
        PspBytes sfo = MadeUpSfo(size, at), orig = sfo;
        CHECK(PspSave_UpdateSfoHash(sfo, at, em, all, missing) == PspSaveCrypt::Ok && missing.empty());
        CHECK(sfo.size() == size);
        // Only the 128 bytes of SAVEDATA_PARAMS change
        bool outside = true; for (size_t i = 0; i < size; i++) if ((i < at || i >= at + 128) && sfo[i] != orig[i]) outside = false;
        CHECK(outside);
        // The flags: bit 0 always, and (mode & 6) << 4 for 3 and 5
        CHECK(sfo[at] == (uint8_t)(0x01 | ((em & 6) << 4)));
        // 0x20: the console-bound hash, 16 bytes of 0x01 as PPSSPP writes it; 0x10 always; 0x70 only for 3 and 5
        uint8_t ones[16]; std::memset(ones, 1, 16); uint8_t zero[16] = {};
        CHECK(std::memcmp(sfo.data() + at + 0x20, ones, 16) == 0);
        CHECK(std::memcmp(sfo.data() + at + 0x10, zero, 16) != 0 && std::memcmp(sfo.data() + at + 0x10, ones, 16) != 0);
        CHECK((std::memcmp(sfo.data() + at + 0x70, zero, 16) != 0) == (em != 1));
        // The same file twice gives the same hashes (no IV here); a changed byte elsewhere changes them
        PspBytes again = orig;
        CHECK(PspSave_UpdateSfoHash(again, at, em, all, missing) == PspSaveCrypt::Ok && again == sfo);
        PspBytes changed = orig; changed[7] ^= 1;
        CHECK(PspSave_UpdateSfoHash(changed, at, em, all, missing) == PspSaveCrypt::Ok);
        CHECK(std::memcmp(changed.data() + at + 0x10, sfo.data() + at + 0x10, 16) != 0);
        if (em != 1) CHECK(std::memcmp(changed.data() + at + 0x70, sfo.data() + at + 0x70, 16) != 0);
        // Hashes already there don't change the result (the 128 bytes are cleared first)
        PspBytes rerun = sfo;
        CHECK(PspSave_UpdateSfoHash(rerun, at, em, all, missing) == PspSaveCrypt::Ok && rerun == sfo);
        // Exactly the values it uses: mode 1's MAC row, and for 3 and 5 their own MAC row and final value
        std::vector<std::string> uses = {"psp_kirk_vault_03"};
        if (em == 3) { uses.push_back("psp_kirk_vault_0c"); uses.push_back("psp_save_hash198C"); }
        if (em == 5) { uses.push_back("psp_kirk_vault_10"); uses.push_back("psp_save_hash19BC"); }
        PspBytes s2 = orig;
        CHECK(PspSave_UpdateSfoHash(s2, at, em, Only(all, uses), missing) == PspSaveCrypt::Ok && s2 == sfo);
        for (auto& name : uses)
        {
            NamedKeys less = Only(all, uses); less.erase(name);
            PspBytes s3 = orig;
            CHECK(PspSave_UpdateSfoHash(s3, at, em, less, missing) == PspSaveCrypt::MissingValues && s3 == orig);   // nothing written
            CHECK(std::find(missing.begin(), missing.end(), name) != missing.end());
        }
        CHECK(AllSlotsWiped());
    }
    // A whole save as a PSP-format write does it: encrypt the data file, put its hash into SAVEDATA_FILE_LIST, then the
    // SFO's own hashes. Then the check a reader does: the SFO's hashes match, and the data file opens with its listed hash.
    for (int mode : {1, 3, 5})
    {
        const uint8_t* key = mode > 1 ? gameKey : nullptr;
        PspBytes plain = MadeUpData(3000, 5), data; uint8_t h[16], listed[16];
        CHECK(PspSave_Encrypt(mode, plain, key, all, data, h, missing) == PspSaveCrypt::Ok);
        size_t at = 0;
        PspBytes sfo = MadeUpParamSfo("DATA.BIN", h, at);
        CHECK(PspSave_SfoValueOffset(sfo, "SAVEDATA_PARAMS", 128) == (long)at);
        CHECK(PspSave_SfoMode(sfo) == 0);                                // nothing written yet: "not encrypted"
        CHECK(PspSave_CheckSfoHash(sfo, all, missing) == PspSaveCrypt::BadInput);
        CHECK(PspSave_UpdateSfoHash(sfo, at, mode, all, missing) == PspSaveCrypt::Ok);
        CHECK(PspSave_SfoMode(sfo) == mode);                             // the flags read back as PPSSPP reads them
        CHECK(PspSave_CheckSfoHash(sfo, all, missing) == PspSaveCrypt::Ok);
        // A save made on a console (rev-pss's case C1, 194-read.md FIX 1): its 11D0 hash (0x20) is the console's own,
        // not PPSSPP's 0x01s, and its 1220 and 11C0 hashes were computed over it, in PPSSPP's order (flags and 11D0 in,
        // then 1220 with 0x10/0x70 still zero, then 11C0 over the 1220). Made by hand here with BuildHash, so the check's
        // own code doesn't make its own test file. It must check as matching; a changed 11D0 byte must not.
        {
            size_t cat = 0;
            PspBytes made = MadeUpParamSfo("DATA.BIN", h, cat);
            const size_t size = made.size();
            PspBytes buf((size + 15) & ~(size_t)15, 0);
            std::memcpy(buf.data(), made.data(), size);
            uint8_t* p = buf.data() + cat;
            std::memset(p, 0, 128);
            for (int i = 0; i < 16; i++) p[0x20 + i] = (uint8_t)(0xC3 + i * 7);   // made up, not 0x01s
            p[0] = (uint8_t)(0x01 | ((mode & 6) << 4));
            std::vector<std::string> noted;
            int r1220 = 0, r11c0 = 0;
            {
                PspKeySession session(all, noted);
                psp_save_begin();
                uint8_t hh[16];
                if (mode != 1)
                {
                    r1220 = psp_savedata::BuildHash(hh, buf.data(), (unsigned)size, (unsigned)buf.size(), mode == 3 ? 3 : 5, nullptr);
                    std::memcpy(p + 0x70, hh, 16);
                }
                r11c0 = psp_savedata::BuildHash(hh, buf.data(), (unsigned)size, (unsigned)buf.size(), 1, nullptr);
                std::memcpy(p + 0x10, hh, 16);
                psp_save_end();
            }
            CHECK(r1220 == 0 && r11c0 == 0 && noted.empty());
            PspBytes console(buf.begin(), buf.begin() + size);
            CHECK(PspSave_SfoMode(console) == mode);
            CHECK(PspSave_CheckSfoHash(console, all, missing) == PspSaveCrypt::Ok && missing.empty());
            PspBytes other11D0 = console; other11D0[cat + 0x25] ^= 0x10;          // 11C0 covers the 11D0
            CHECK(PspSave_CheckSfoHash(other11D0, all, missing) == PspSaveCrypt::WrongValues);
            NamedKeys wrongMac = all; wrongMac["psp_kirk_vault_03"][3] ^= 1;
            CHECK(PspSave_CheckSfoHash(console, wrongMac, missing) == PspSaveCrypt::WrongValues);
            CHECK(AllSlotsWiped());
        }
        CHECK(PspSave_SfoFileHash(sfo, "DATA.BIN", listed) && std::memcmp(listed, h, 16) == 0);
        CHECK(!PspSave_SfoFileHash(sfo, "DATA.BI", listed) && !PspSave_SfoFileHash(sfo, "NOPE.BIN", listed));
        CHECK(PspSave_Decrypt(mode, data, key, listed, all, back, missing) == PspSaveCrypt::Ok && back == plain);
        // A changed title, or a wrong MAC value, and the SFO's hashes no longer match
        PspBytes changed = sfo; changed[changed.size() - 100] ^= 1;
        CHECK(PspSave_CheckSfoHash(changed, all, missing) == PspSaveCrypt::WrongValues);
        NamedKeys wrong = all; wrong["psp_kirk_vault_03"][0] ^= 1;
        CHECK(PspSave_CheckSfoHash(sfo, wrong, missing) == PspSaveCrypt::WrongValues);
        CHECK(PspSave_CheckSfoHash(sfo, NamedKeys{}, missing) == PspSaveCrypt::MissingValues && !missing.empty());
        CHECK(AllSlotsWiped());
    }
    PspBytes tiny(100, 0);
    CHECK(PspSave_UpdateSfoHash(tiny, 0x40, 1, all, missing) == PspSaveCrypt::BadInput);   // 128 bytes don't fit there
    CHECK(PspSave_UpdateSfoHash(tiny, 0, 2, all, missing) == PspSaveCrypt::BadInput);
    CHECK(PspSave_Message(PspSaveCrypt::MissingValues, {"psp_save_a", "psp_kirk_b"}).find("psp_save_a, psp_kirk_b") != std::string::npos);
    CHECK(PspSave_Message(PspSaveCrypt::NeedsConsole, {}).find("console") != std::string::npos);
#else
    // Without player keys: every call says "not supported" and gives nothing back
    CHECK(PspSave_Encrypt(1, PspBytes(32, 1), nullptr, NamedKeys{}, file, hash, missing) == PspSaveCrypt::NotSupported && file.empty());
    CHECK(PspSave_Decrypt(1, PspBytes(48, 1), nullptr, nullptr, NamedKeys{}, back, missing) == PspSaveCrypt::NotSupported && back.empty());
    PspBytes sfo(0x200, 0), orig = sfo;
    CHECK(PspSave_UpdateSfoHash(sfo, 0x40, 1, NamedKeys{}, missing) == PspSaveCrypt::NotSupported && sfo == orig);
    CHECK(!PspSave_Message(PspSaveCrypt::NotSupported, {}).empty());
#endif
    // The PARAM.SFO reader (every build) on damaged files: cut at every length, and each header number made huge.
    // Nothing may read outside the file (ASan watches); a cut file answers "not there" or a place inside it.
    size_t at = 0;
    uint8_t h16[16] = {1, 2, 3};
    const PspBytes good = MadeUpParamSfo("DATA.BIN", h16, at);
    CHECK(PspSave_SfoValueOffset(good, "SAVEDATA_PARAMS", 128) == (long)at && PspSave_SfoMode(good) == 0);
    for (size_t len = 0; len < good.size(); len += (len < 400 ? 1 : 97))
    {
        PspBytes cut(good.begin(), good.begin() + len);
        long o = PspSave_SfoValueOffset(cut, "SAVEDATA_PARAMS", 128);
        CHECK(o < 0 || (size_t)o + 128 <= cut.size());
        uint8_t hh[16]; (void)PspSave_SfoFileHash(cut, "DATA.BIN", hh); (void)PspSave_SfoMode(cut);
    }
    for (size_t field : {(size_t)8, (size_t)12, (size_t)16, (size_t)20, (size_t)24, (size_t)28, (size_t)32})
    {
        PspBytes bad = good; bad[field + 1] = 0xFF; bad[field + 2] = 0xFF; bad[field + 3] = 0x7F;
        long o = PspSave_SfoValueOffset(bad, "SAVEDATA_PARAMS", 128);
        CHECK(o < 0 || (size_t)o + 128 <= bad.size());
        uint8_t hh[16]; (void)PspSave_SfoFileHash(bad, "DATA.BIN", hh);
    }
    PspBytes notsfo = good; notsfo[1] = 'X';
    CHECK(PspSave_SfoValueOffset(notsfo, "SAVEDATA_PARAMS", 1) == -1 && PspSave_SfoMode(notsfo) == -1);
}
