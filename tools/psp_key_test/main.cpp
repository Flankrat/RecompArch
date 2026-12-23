// SPDX-License-Identifier: GPL-3.0-or-later
// Tests for psp_plain and the adapted PPSSPP decryption. Every key here is MADE UP (bytes from a counter); no real value.
#include "psp_plain.h"
#include <cstdio>
#include <cstring>
#include <set>
#if RECOMP_PLAYER_KEYS
#include "psp_decrypt/psp_key_slots.h"
#include "psp_decrypt/psp_prx_decrypt.h"
#include "psp_decrypt/ext/libkirk/kirk_engine.h"
#include "platform/sha1.h"
#include <algorithm>
#endif
static int fails = 0;
#define CHECK(c) do { if (!(c)) { std::printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #c); fails++; } } while (0)

static PspBytes Header(uint32_t tag, const char* name, uint32_t plain_size, size_t total)
{
    PspBytes f(total, 0x5A);
    std::memcpy(f.data(), "~PSP", 4);
    std::memset(f.data() + 0x0A, 0, 28);
    std::memcpy(f.data() + 0x0A, name, std::strlen(name));
    std::memcpy(f.data() + 0x28, &plain_size, 4);
    std::memcpy(f.data() + 0xB0, &plain_size, 4);
    std::memcpy(f.data() + 0xD0, &tag, 4);
    return f;
}
#if RECOMP_PLAYER_KEYS
static NamedKeys MadeUp()
{
    NamedKeys k; uint32_t x = 12345;
    for (auto& [name, size] : PspPlain_KeyNames()) { std::vector<uint8_t> v(size); for (auto& b : v) { x = x * 1103515245u + 12345u; b = (uint8_t)(x >> 16); } k[name] = v; }
    return k;
}

// A key slot's buffer by name (both tables)
static PspKeySlot* Slot(const char* name)
{
    size_t n; PspKeySlot* s = psp_kirk_slots(&n);
    for (size_t i = 0; i < n; i++) if (!std::strcmp(s[i].name, name)) return &s[i];
    s = psp_prx_slots(&n);
    for (size_t i = 0; i < n; i++) if (!std::strcmp(s[i].name, name)) return &s[i];
    return nullptr;
}

// The three values a file with tag 0xE92410F0 needs: the KIRK 1 key, the KIRK key row its code names (0x40), its tag's value
static const char* const kRoundTripNeeds[] = {"psp_kirk_kirk1_key", "psp_kirk_vault_40", "psp_prx_drmkeys_6XX_1"};

// Our own encrypter, TEST ONLY and with MADE-UP values: makes a type-2 encrypted program from a plain one by running
// pspDecryptType2 (PrxDecrypter.cpp) backwards. n = elf.size() must be a multiple of 16.
// tag/code/seed_name: the table-2 row it encrypts for (default: tag 0xE92410F0, KIRK row 0x40, drmkeys_6XX_1).
// Every value in keys is put in its slot for the encryption and wiped afterwards.
static PspBytes EncryptType2(const PspBytes& elf, const NamedKeys& keys, const char* module, uint32_t stated_size = 0,
                             uint32_t tag = 0xE92410F0, int code = 0x40, const char* seed_name = "psp_prx_drmkeys_6XX_1")
{
    for (auto& [name, v] : keys) { PspKeySlot* s = Slot(name.c_str()); if (s && v.size() == s->size) { std::memcpy(s->buf, v.data(), s->size); s->loaded = 1; } }
    const u8* seed = (const u8*)Slot(seed_name)->buf;
    const size_t n = elf.size();
    // The open header the file starts with: marker, module name, plain length
    PspBytes f(0x150 + n, 0);
    std::memcpy(f.data(), "~PSP", 4);
    std::memcpy(f.data() + 0x0A, module, std::strlen(module));
    uint32_t n32 = (uint32_t)n, stated = stated_size ? stated_size : n32;
    std::memcpy(f.data() + 0x28, &stated, 4);   // the plain length the open header states (a test may state a wrong one)
    // 1. A KIRK 1 block: header with this file's own AES and CMAC keys (made up), the open header, the program
    std::vector<u8> blk(0x90 + 0x80 + n, 0), enc(blk.size());
    for (int i = 0; i < 32; i++) blk[i] = (u8)(0xA0 + i);
    KIRK_CMD1_HEADER* h = (KIRK_CMD1_HEADER*)blk.data();
    h->mode = KIRK_MODE_CMD1; h->data_size = n32; h->data_offset = 0x80;
    std::memcpy(blk.data() + 0x90, f.data(), 0x80);
    std::memcpy(blk.data() + 0x110, elf.data(), n);
    KirkState ks{}; kirk_init(&ks);
    CHECK(kirk_CMD0(&ks, enc.data(), blk.data(), (int)blk.size(), 0) == KIRK_OPERATION_SUCCESS);
    // 2. The xor stream made from the tag's value (expandSeed)
    u8 x[0x90];
    for (int i = 0; i < 0x90; i += 0x10) { std::memcpy(x + i, seed, 16); x[i] = (u8)(i / 0x10); }
    kirk7(x, x, 0x90, code);
    // 3. The KIRK header's first 0x40 bytes backwards through decryptKirkHeader: kh = kirk4(H ^ x[0x50..]) ^ x[0x10..]
    u8 kh[0x40];
    for (int i = 0; i < 0x40; i++) kh[i] = enc[i] ^ x[0x50 + i];
    kirk4(kh, kh, 0x40, code);
    for (int i = 0; i < 0x40; i++) kh[i] ^= x[0x10 + i];
    // 4. The check value pspDecryptType2 computes over its rearranged header, with a made-up id
    u8 id[0x10], zero[0x58] = {}, tagb[4], sha[0x14];
    for (int i = 0; i < 0x10; i++) id[i] = (u8)(0x30 + i);
    std::memcpy(tagb, &tag, 4);
    SHA_CTX c; SHAInit(&c);
    SHAUpdate(&c, tagb, 4); SHAUpdate(&c, x, 0x10); SHAUpdate(&c, zero, 0x58); SHAUpdate(&c, id, 0x10);
    SHAUpdate(&c, kh, 0x40); SHAUpdate(&c, enc.data() + 0x70, 0x10); SHAUpdate(&c, f.data(), 0x80);
    SHAFinal(sha, &c);
    // 5. id, check value and kh[0..0x3C] are stored encrypted (the decrypter undoes it with kirk7)
    u8 d[0x60];
    std::memcpy(d, id, 0x10); std::memcpy(d + 0x10, sha, 0x14); std::memcpy(d + 0x24, kh, 0x3C);
    kirk4(d, d, 0x60, code);
    // 6. Everything where PRXType2 reads it; 0xD4..0x12C stay zero
    std::memcpy(f.data() + 0x140, d, 0x10);
    std::memcpy(f.data() + 0x12C, d + 0x10, 0x14);
    std::memcpy(f.data() + 0x80, d + 0x24, 0x30);
    std::memcpy(f.data() + 0xC0, d + 0x54, 0x0C);
    std::memcpy(f.data() + 0xCC, kh + 0x3C, 4);
    std::memcpy(f.data() + 0xB0, enc.data() + 0x70, 0x10);
    std::memcpy(f.data() + 0xD0, &tag, 4);
    std::memcpy(f.data() + 0x150, enc.data() + 0x110, n);
    for (auto& [name, v] : keys) { PspKeySlot* s = Slot(name.c_str()); if (s) { std::memset(s->buf, 0, s->size); s->loaded = 0; } }
    return f;
}

// A full round trip: a made-up key file really opens a file encrypted with the same made-up values
static void RoundTrip()
{
    NamedKeys keys = MadeUp();
    PspBytes elf(0x400, 0);
    for (size_t i = 0; i < elf.size(); i++) elf[i] = (u8)(i * 13 + 5);
    std::memcpy(elf.data(), "\x7f" "ELF", 4); std::memcpy(elf.data() + 0x100, "RoundTripModule", 15);
    PspBytes f = EncryptType2(elf, keys, "RoundTripModule");
    std::vector<std::string> missing; PspBytes plain;
    CHECK(PspPlain_IsEncrypted(f) && std::memcmp(f.data() + 0x150, elf.data() + 0x10, 0x10) != 0);
    CHECK(PspPlain_Decrypt(f, keys, plain, missing) == PspDecrypt::Ok && missing.empty() && plain == elf);
    CHECK(PspPlain_CheckCopy(f, elf) == PspCopyCheck::Ok);
    for (const char* need : kRoundTripNeeds)                   // no value stays in memory after a decryption
    {
        PspKeySlot* s = Slot(need); bool zero = true;
        for (size_t i = 0; i < s->size; i++) zero = zero && ((const u8*)s->buf)[i] == 0;
        CHECK(zero && !s->loaded);
    }
    // A file that opens but whose open header states another plain length: the game is the check, so refused
    PspBytes other = EncryptType2(elf, keys, "RoundTripModule", (uint32_t)elf.size() + 16);
    CHECK(PspPlain_Decrypt(other, keys, plain, missing) == PspDecrypt::WrongValues && missing.empty() && plain.empty());
    // A file that opens to something that isn't a program: refused
    PspBytes notelf = elf; notelf[0] = 0;
    CHECK(PspPlain_Decrypt(EncryptType2(notelf, keys, "RoundTripModule"), keys, plain, missing) == PspDecrypt::WrongValues && plain.empty());
    for (const char* need : kRoundTripNeeds)
    {
        NamedKeys k = keys; k.erase(need);                     // left out: named in the window
        CHECK(PspPlain_Decrypt(f, k, plain, missing) == PspDecrypt::MissingValues && plain.empty());
        CHECK(std::find(missing.begin(), missing.end(), need) != missing.end());
        k = keys; k[need][3] ^= 0x10;                          // one wrong bit: doesn't open
        CHECK(PspPlain_Decrypt(f, k, plain, missing) == PspDecrypt::WrongValues && missing.empty() && plain.empty());
    }
    PspBytes damaged = f; damaged[0x150 + 0x40] ^= 1;          // a damaged program: doesn't open
    CHECK(PspPlain_Decrypt(damaged, keys, plain, missing) == PspDecrypt::WrongValues && plain.empty());
    PspBytes header = f; header[0x30] ^= 1;                    // a changed open header: its check value no longer fits
    CHECK(PspPlain_Decrypt(header, keys, plain, missing) == PspDecrypt::WrongValues && plain.empty());
    for (const char* need : kRoundTripNeeds)                   // a needed value one byte short: counts as missing, never used
    {
        NamedKeys k = keys; k[need].pop_back();
        CHECK(PspPlain_Decrypt(f, k, plain, missing) == PspDecrypt::MissingValues && plain.empty());
        CHECK(missing.size() == 1 && missing[0] == need);
    }
    // A cut-short file (header intact, body short): refused, and (under ASan) nothing read past its end. Every length
    // from below the header up to one byte short, so the 256-bytes-short case and the smallest sizes are all in.
    CHECK(f.size() > 0x150 + 256);
    for (size_t len = 0x140; len < f.size(); len++)
    {
        PspBytes cut(f.begin(), f.begin() + len);
        PspDecrypt r = PspPlain_Decrypt(cut, keys, plain, missing);
        if (r != PspDecrypt::WrongValues || !plain.empty() || !missing.empty()) { CHECK(r == PspDecrypt::WrongValues && plain.empty() && missing.empty()); std::printf("  cut to %zu bytes\n", len); break; }
    }
    // pspDecryptPRX itself refuses an output buffer smaller than the file and a file smaller than its header
    {
        PspBytes out(f.size() - 1);
        CHECK(pspDecryptPRX(f.data(), out.data(), (u32)f.size(), (u32)out.size()) < 0);
        PspBytes small(0x100), out2(0x200);
        CHECK(pspDecryptPRX(small.data(), out2.data(), (u32)small.size(), (u32)out2.size()) < 0);
    }
}

// The slot name of a table entry's value buffer, nullptr if none
static const char* SlotNameOf(const void* buf)
{
    size_t n; PspKeySlot* s = psp_kirk_slots(&n);
    for (size_t i = 0; i < n; i++) if (s[i].buf == buf) return s[i].name;
    s = psp_prx_slots(&n);
    for (size_t i = 0; i < n; i++) if (s[i].buf == buf) return s[i].name;
    return nullptr;
}

// Every tag of both tables, with all values except that tag's own: missing names exactly that value. This notices a
// removed need-check in GetTagInfo or GetTagInfo2 (the decryption would go on with an empty buffer instead).
static void EachTagNeedsItsOwnValue()
{
    NamedKeys all = MadeUp(); std::vector<std::string> missing; PspBytes plain;
    int checked[3] = {0, 0, 0};
    for (int table : {1, 2})
    {
        std::set<u32> seen;
        for (int i = 0; psp_prx_test_tag(table, i) || psp_prx_test_tag_key(table, i); i++)
        {
            u32 tag = psp_prx_test_tag(table, i);
            if (!seen.insert(tag).second) continue;            // a tag listed twice: only its first entry is ever used
            if (table == 2) { bool in1 = false; for (int j = 0; psp_prx_test_tag_key(1, j); j++) in1 = in1 || psp_prx_test_tag(1, j) == tag; if (in1) continue; }
            const char* own = SlotNameOf(psp_prx_test_tag_key(table, i));
            CHECK(own != nullptr);
            if (!own) continue;
            NamedKeys k = all; k.erase(own);
            PspBytes f = Header(tag, "MadeUpModule", 0x200, 0x400);
            CHECK(PspPlain_Decrypt(f, k, plain, missing) == PspDecrypt::MissingValues && plain.empty());
            CHECK(missing.size() == 1 && missing[0] == own);
            if (missing.size() != 1 || missing[0] != own) std::printf("  table %d entry %d\n", table, i);
            checked[table]++;
        }
    }
    CHECK(checked[1] >= 10 && checked[2] >= 10);
}

// A tag that stands in both tables, file encrypted for its table-2 row, key file without the table-1 row's value:
// type 0 asks for that value first, type 2 then opens the file. Opened, so nothing may be reported missing.
static void SharedTagOpensWithoutUnusedValue()
{
    NamedKeys all = MadeUp(); std::vector<std::string> missing; PspBytes plain;
    PspBytes elf(0x200, 0);
    for (size_t i = 0; i < elf.size(); i++) elf[i] = (u8)(i * 7 + 3);
    std::memcpy(elf.data(), "\x7f" "ELF", 4); std::memcpy(elf.data() + 0x80, "SharedTagModule", 15);
    int shared = 0;
    for (int i2 = 0; psp_prx_test_tag_key(2, i2); i2++)
    {
        u32 tag = psp_prx_test_tag(2, i2);
        int i1 = -1;
        for (int j = 0; psp_prx_test_tag_key(1, j); j++) if (psp_prx_test_tag(1, j) == tag) { i1 = j; break; }
        if (i1 < 0) continue;
        bool first2 = true;                                    // only the first table-2 row of a tag is ever used
        for (int j = 0; j < i2; j++) if (psp_prx_test_tag(2, j) == tag) first2 = false;
        if (!first2) continue;
        const char* own1 = SlotNameOf(psp_prx_test_tag_key(1, i1));
        const char* own2 = SlotNameOf(psp_prx_test_tag_key(2, i2));
        CHECK(own1 && own2);
        if (!own1 || !own2) continue;
        NamedKeys k = all; k.erase(own1);
        PspBytes f = EncryptType2(elf, k, "SharedTagModule", 0, tag, psp_prx_test_tag_code(2, i2), own2);
        CHECK(PspPlain_Decrypt(f, k, plain, missing) == PspDecrypt::Ok && plain == elf && missing.empty());
        // Without the table-2 value it can't open, and that value is named
        k.erase(own2);
        CHECK(PspPlain_Decrypt(f, k, plain, missing) == PspDecrypt::MissingValues && plain.empty());
        CHECK(std::find(missing.begin(), missing.end(), own2) != missing.end());
        shared++;
    }
    CHECK(shared >= 1);
}
#endif

int main()
{
    std::string err; NamedKeys k;
    CHECK(PlayerKey_ParseNamed("# made up\npsp_a = 00 11-22aa\n\npsp_b=FF\n", k, err) && k.size() == 2 && k["psp_a"].size() == 4);
    CHECK(!PlayerKey_ParseNamed("psp_a = 001\n", k, err) && err.find("odd") != std::string::npos);
    CHECK(!PlayerKey_ParseNamed("psp_a = 00\npsp_a = 01\n", k, err) && err.find("twice") != std::string::npos);
    CHECK(PlayerKey_ParseNamed("psp_a = 00\npsp_a = 00\n", k, err));
    CHECK(!PlayerKey_ParseNamed("hello\n", k, err));
    CHECK(!PlayerKey_ParseNamed("psp_a = zz\n", k, err));
    CHECK(!PlayerKey_ParseNamed("\n# nothing\n", k, err));
    CHECK(PlayerKey_ParseNamed("psp_a = 0011\n", k, err) && !PlayerKey_CheckNamedSize(k, "psp_a", 16, err) && err.find("4 hex digits; it needs 32") != std::string::npos);
    PlayerKey_WipeNamed(k); CHECK(k.empty());
    // A UTF-8 byte-order mark at the start is skipped, not taken into the first name
    CHECK(PlayerKey_ParseNamed("\xEF\xBB\xBFpsp_a = 00\r\npsp_b = 01\r\n", k, err) && k.size() == 2 && k.count("psp_a") == 1);

    // BOOT.BIN and the player's decrypted copy (P9a): work in every build
    PspBytes elf(4096, 0); std::memcpy(elf.data(), "\x7f" "ELF", 4); std::memcpy(elf.data() + 200, "MadeUpModule", 12);
    CHECK(PspPlain_UsableBootBin(elf)); CHECK(!PspPlain_UsableBootBin(PspBytes(4096, 0)));
    PspBytes enc = Header(0x12345678, "MadeUpModule", 4096, 0x400);
    CHECK(PspPlain_IsEncrypted(enc) && PspPlain_HeaderModuleName(enc) == "MadeUpModule" && PspPlain_HeaderPlainSize(enc) == 4096);
    CHECK(PspPlain_CheckCopy(enc, elf) == PspCopyCheck::Ok);
    CHECK(PspPlain_CheckCopy(enc, enc) == PspCopyCheck::StillEncrypted);
    CHECK(PspPlain_CheckCopy(enc, PspBytes(4096, 1)) == PspCopyCheck::NotAProgram);
    CHECK(PspPlain_CheckCopy(Header(1, "OtherModule", 4096, 0x400), elf) == PspCopyCheck::OtherGame);
    PspBytes longer = elf; longer.resize(5000); CHECK(PspPlain_CheckCopy(enc, longer) == PspCopyCheck::OtherSize);
    CHECK(PspPlain_CopyMessage(PspCopyCheck::OtherGame, enc).find("(not MadeUpModule)") != std::string::npos);
    CHECK(PspPlain_CopyMessage(PspCopyCheck::OtherGame, Header(1, "", 4096, 0x400)) == "This is the program of another game.");

    std::vector<std::string> missing; PspBytes plain;
#if RECOMP_PLAYER_KEYS
    auto names = PspPlain_KeyNames();
    std::set<std::string> uniq; for (auto& n : names) uniq.insert(n.first);
    CHECK(names.size() == 301 && uniq.size() == names.size());   // 306 tables minus the 5 of the cut KIRK commands 12-17
    for (const char* cut : {"psp_kirk_kirk16_key", "psp_kirk_ec_b2", "psp_kirk_ec_N2", "psp_kirk_Gx2", "psp_kirk_Gy2"}) CHECK(!uniq.count(cut));
    {   // libkirk's SHA-1 calls (psp_sha1.cpp) give the program's own SHA-1, also when fed in pieces
        u8 msg[200], a[20], b[20]; for (int i = 0; i < 200; i++) msg[i] = (u8)(i * 31);
        SHA_CTX c; SHAInit(&c); SHAUpdate(&c, msg, 7); SHAUpdate(&c, msg + 7, 0); SHAUpdate(&c, msg + 7, 193); SHAFinal(a, &c);
        CHECK(Sha1_Hash(msg, 200, b) && std::memcmp(a, b, 20) == 0 && c.impl == nullptr);
        u8 zero[20] = {}; CHECK(std::memcmp(a, zero, 20) != 0);
    }
    RoundTrip();
    EachTagNeedsItsOwnValue();
    SharedTagOpensWithoutUnusedValue();
    // A file with a known tag and an empty key file: the names it needs are listed
    // (table 1's first tag is 0, so the end is found by the entry's value buffer, not by the tag)
    for (int table : {1, 2}) for (int i = 0; psp_prx_test_tag(table, i) || psp_prx_test_tag_key(table, i); i += 7)
    {
        PspBytes f = Header(psp_prx_test_tag(table, i), "MadeUpModule", 0x200, 0x400);
        CHECK(PspPlain_Decrypt(f, NamedKeys{}, plain, missing) == PspDecrypt::MissingValues && !missing.empty() && plain.empty());
        for (auto& m : missing) CHECK(uniq.count(m));
        // Made-up values for everything: nothing missing, and junk doesn't open (the game is the check)
        PspDecrypt r = PspPlain_Decrypt(f, MadeUp(), plain, missing);
        CHECK(r == PspDecrypt::WrongValues && missing.empty() && plain.empty());
    }
    CHECK(PspPlain_Decrypt(Header(0x01020304, "X", 0x200, 0x400), MadeUp(), plain, missing) == PspDecrypt::WrongValues);
    CHECK(PspPlain_Decrypt(PspBytes(100, 0), MadeUp(), plain, missing) == PspDecrypt::WrongValues);
    CHECK(PspPlain_DecryptMessage(PspDecrypt::MissingValues, {"psp_prx_a", "psp_kirk_b"}).find("psp_prx_a, psp_kirk_b") != std::string::npos);
    // The KIRK vault: a made-up row encrypts and decrypts back; an unfilled row gives zeros, never a built-in key
    size_t n; PspKeySlot* s = psp_kirk_slots(&n);
    PspKeySlot* row = nullptr; for (size_t i = 0; i < n; i++) if (!std::strcmp(s[i].name, "psp_kirk_vault_03")) row = &s[i];
    CHECK(row != nullptr);
    if (row)
    {
        for (size_t i = 0; i < 16; i++) ((u8*)row->buf)[i] = (u8)(i * 7 + 1);
        row->loaded = 1;
        u8 msg[64], c[64], back[64]; for (int i = 0; i < 64; i++) msg[i] = (u8)i;
        kirk4(c, msg, 64, 3); kirk7(back, c, 64, 3);
        CHECK(std::memcmp(back, msg, 64) == 0 && std::memcmp(c, msg, 64) != 0);
        std::memset(row->buf, 0, 16); row->loaded = 0;
        kirk7(back, c, 64, 3); u8 zero[64] = {}; CHECK(std::memcmp(back, zero, 64) == 0);
    }
#else
    CHECK(PspPlain_KeyNames().empty());
    CHECK(PspPlain_Decrypt(enc, NamedKeys{}, plain, missing) == PspDecrypt::NotSupported);
#endif
    std::printf("%s (%d failed)\n", fails ? "FAILED" : "OK", fails);
    return fails ? 1 : 0;
}
