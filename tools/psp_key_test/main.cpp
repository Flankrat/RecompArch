// SPDX-License-Identifier: GPL-3.0-or-later
// Tests for psp_plain and the adapted PPSSPP decryption. Every key here is MADE UP (bytes from a counter); no real value.
#include "psp_plain.h"
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <set>
#if RECOMP_PLAYER_KEYS
#include "psp_decrypt/psp_key_slots.h"
#include "psp_decrypt/psp_prx_decrypt.h"
#include "psp_decrypt/ext/libkirk/kirk_engine.h"
#include "platform/sha1.h"
#include <algorithm>
#endif
static int fails = 0;
void PspSaveTests(int& fails);   // save_test.cpp
void PspSaveKeysTests(int& fails);   // save_keys_test.cpp
void PspNpdrmTests(int& fails);   // npdrm_test.cpp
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

// Puts every value of keys (of its slot's size) into its slot; WipeSlots empties all slots again
static void LoadSlots(const NamedKeys& keys)
{
    for (auto& [name, v] : keys) { PspKeySlot* s = Slot(name.c_str()); if (s && v.size() == s->size) { std::memcpy(s->buf, v.data(), s->size); s->loaded = 1; } }
}
static void WipeSlots()
{
    size_t n; PspKeySlot* s = psp_kirk_slots(&n);
    for (size_t i = 0; i < n; i++) { std::memset(s[i].buf, 0, s[i].size); s[i].loaded = 0; }
    s = psp_prx_slots(&n);
    for (size_t i = 0; i < n; i++) { std::memset(s[i].buf, 0, s[i].size); s[i].loaded = 0; }
}

// The three values a file with tag 0xE92410F0 needs: the KIRK 1 key, the KIRK key row its code names (0x40), its tag's value
static const char* const kRoundTripNeeds[] = {"psp_kirk_kirk1_key", "psp_kirk_vault_40", "psp_prx_drmkeys_6XX_1"};

// Our own encrypter, TEST ONLY and with MADE-UP values: makes a type-2 encrypted program from a plain one by running
// pspDecryptType2 (PrxDecrypter.cpp) backwards. n = elf.size(); the body is padded to a multiple of 16 (KIRK encrypts
// whole 16-byte blocks), the program's own length n stands in the headers.
// tag/code/seed_name: the table-2 row it encrypts for (default: tag 0xE92410F0, KIRK row 0x40, drmkeys_6XX_1).
// Every value in keys is put in its slot for the encryption and wiped afterwards.
static PspBytes EncryptType2(const PspBytes& elf, const NamedKeys& keys, const char* module, uint32_t stated_size = 0,
                             uint32_t tag = 0xE92410F0, int code = 0x40, const char* seed_name = "psp_prx_drmkeys_6XX_1")
{
    LoadSlots(keys);
    const u8* seed = (const u8*)Slot(seed_name)->buf;
    const size_t n = elf.size(), padded = (n + 15) & ~(size_t)15;
    // The open header the file starts with: marker, module name, plain length
    PspBytes f(0x150 + padded, 0);
    std::memcpy(f.data(), "~PSP", 4);
    std::memcpy(f.data() + 0x0A, module, std::strlen(module));
    uint32_t n32 = (uint32_t)n, stated = stated_size ? stated_size : n32;
    std::memcpy(f.data() + 0x28, &stated, 4);   // the plain length the open header states (a test may state a wrong one)
    // 1. A KIRK 1 block: header with this file's own AES and CMAC keys (made up), the open header, the program
    std::vector<u8> blk(0x90 + 0x80 + padded, 0), enc(blk.size());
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
    std::memcpy(f.data() + 0x150, enc.data() + 0x110, padded);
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
    // pspDecryptPRX itself refuses an output buffer smaller than the file and a file smaller than its header. The
    // slots are filled with the made-up values first (LoadSlots), so every type's tag lookup succeeds and the call
    // really reaches the size checks: with empty slots it returned at the lookup and the guard went untested.
    {
        LoadSlots(keys);
        PspBytes in = f, out(f.size() - 1);
        CHECK(pspDecryptPRX(in.data(), out.data(), (u32)in.size(), (u32)out.size()) < 0);
        PspBytes small(0x100), out2(0x200);
        CHECK(pspDecryptPRX(small.data(), out2.data(), (u32)small.size(), (u32)out2.size()) < 0);
        // the same call with room enough opens it: the refusal above was the size check, not a missing value
        PspBytes in2 = f, out3(f.size() + 0x10);
        CHECK(pspDecryptPRX(in2.data(), out3.data(), (u32)f.size(), (u32)out3.size()) == (int)elf.size());
        CHECK(std::equal(elf.begin(), elf.end(), out3.begin()));
        WipeSlots();
    }
}

// A program whose length isn't a multiple of 16. KIRK encrypts and reads its data rounded up to 16 bytes, and its check
// value covers that padding: a padded file opens to exactly the program, also with extra bytes after it; a file cut to
// the program's own length is refused and never read past (kirk_cmd1_fits checks the block against the file's own bytes).
static void OddLengths()
{
    NamedKeys keys = MadeUp();
    std::vector<std::string> missing; PspBytes plain;
    for (size_t n : {0x3F5u, 0x401u, 0x40Fu})
    {
        PspBytes elf(n, 0);
        for (size_t i = 0; i < n; i++) elf[i] = (u8)(i * 11 + 1);
        std::memcpy(elf.data(), "\x7f" "ELF", 4); std::memcpy(elf.data() + 0x100, "OddLengthModule", 15);
        PspBytes f = EncryptType2(elf, keys, "OddLengthModule");      // body padded to 16, as KIRK writes it
        CHECK(f.size() == 0x150 + ((n + 15) & ~(size_t)15));
        CHECK(PspPlain_Decrypt(f, keys, plain, missing) == PspDecrypt::Ok && plain == elf);
        // a file whose own length isn't a multiple of 16 either (bytes after the body): opens the same
        PspBytes tail = f; tail.insert(tail.end(), 7, 0xEE);
        CHECK(tail.size() % 16 != 0);
        CHECK(PspPlain_Decrypt(tail, keys, plain, missing) == PspDecrypt::Ok && plain == elf);
        // the body cut to the program's own length (its last block's padding gone): refused, nothing read past the
        // file (ASan), never a program with a wrong end
        PspBytes cut(f.begin(), f.begin() + 0x150 + n);
        CHECK(cut.size() % 16 != 0);
        PspDecrypt r = PspPlain_Decrypt(cut, keys, plain, missing);
        CHECK(r == PspDecrypt::WrongValues && plain.empty());
    }
}

// A MADE-UP curve for signed (type 6) files: the published SEC 2 curve secp160r1 stands in for the key file's curve
// values (it is a public standard curve, not the console's), with our own private key below. Order 161 bits, like the
// 21-byte value it fills, so libkirk's 20-byte random nonce is always below it.
static const u8 kCurveP[20]  = {0xFF,0xFF,0xFF,0xFF,0xFF,0xFF,0xFF,0xFF,0xFF,0xFF,0xFF,0xFF,0xFF,0xFF,0xFF,0xFF,0x7F,0xFF,0xFF,0xFF};
static const u8 kCurveA[20]  = {0xFF,0xFF,0xFF,0xFF,0xFF,0xFF,0xFF,0xFF,0xFF,0xFF,0xFF,0xFF,0xFF,0xFF,0xFF,0xFF,0x7F,0xFF,0xFF,0xFC};
static const u8 kCurveB[20]  = {0x1C,0x97,0xBE,0xFC,0x54,0xBD,0x7A,0x8B,0x65,0xAC,0xF8,0x9F,0x81,0xD4,0xD4,0xAD,0xC5,0x65,0xFA,0x45};
static const u8 kCurveN[21]  = {0x01,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x01,0xF4,0xC8,0xF9,0x27,0xAE,0xD3,0xCA,0x75,0x22,0x57};
static const u8 kCurveGx[20] = {0x4A,0x96,0xB5,0x68,0x8E,0xF5,0x73,0x28,0x46,0x64,0x69,0x89,0x68,0xC3,0x8B,0xB9,0x13,0xCB,0xFC,0x82};
static const u8 kCurveGy[20] = {0x23,0xA6,0x28,0x55,0x31,0x68,0x94,0x7D,0x59,0xDC,0xC9,0x12,0x04,0x23,0x51,0x37,0x7A,0xC5,0xFB,0x32};

// The made-up key file with that curve and the public point of our own private key (0x11, 0x12, ... ; below the order)
static NamedKeys MadeUpSigned()
{
    NamedKeys k = MadeUp();
    auto put = [&](const char* name, const u8* v, size_t n) { k[name].assign(v, v + n); };
    put("psp_kirk_ec_p", kCurveP, 20); put("psp_kirk_ec_a", kCurveA, 20); put("psp_kirk_ec_b1", kCurveB, 20);
    put("psp_kirk_ec_N1", kCurveN, 21); put("psp_kirk_Gx1", kCurveGx, 20); put("psp_kirk_Gy1", kCurveGy, 20);
    // public point = priv * G: G set as the "public" point, then ec_pub_mult multiplies it by the plain scalar
    u8 priv[21] = {0}, g[40], q[40];
    for (int i = 1; i < 21; i++) priv[i] = (u8)(0x10 + i);
    ecdsa_set_curve(kCurveP, kCurveA, kCurveB, kCurveN, kCurveGx, kCurveGy);
    std::memcpy(g, kCurveGx, 20); std::memcpy(g + 20, kCurveGy, 20);
    ecdsa_set_pub(g);
    ec_pub_mult(priv, q);
    put("psp_kirk_Px1", q, 20); put("psp_kirk_Py1", q + 20, 20);
    return k;
}

// Our own encrypter for SIGNED (type 6) programs, TEST ONLY and with MADE-UP values: pspDecryptType6 backwards. The KIRK
// 1 block carries two signatures (made with ec.c's signing and our private key) instead of CMACs: one over its header
// fields, one over everything from header + 0x60 to the end of the FILE. n = elf.size() must be a multiple of 16.
static PspBytes EncryptType6(const PspBytes& elf, const NamedKeys& keys, const char* module,
                             uint32_t tag = 0xE92410F0, int code = 0x40, const char* seed_name = "psp_prx_drmkeys_6XX_1")
{
    for (auto& [name, v] : keys) { PspKeySlot* s = Slot(name.c_str()); if (s && v.size() == s->size) { std::memcpy(s->buf, v.data(), s->size); s->loaded = 1; } }
    const u8* seed = (const u8*)Slot(seed_name)->buf;
    const size_t n = elf.size();
    PspBytes f(0x150 + n, 0);
    std::memcpy(f.data(), "~PSP", 4);
    std::memcpy(f.data() + 0x0A, module, std::strlen(module));
    uint32_t n32 = (uint32_t)n;
    std::memcpy(f.data() + 0x28, &n32, 4);
    // 1. The KIRK 1 block (signed mode): own AES key (made up), the open header, the program. kirk_CMD0 encrypts the
    //    data and the AES key (with the KIRK 1 key); the CMACs it also writes are replaced by the signatures below.
    std::vector<u8> blk(0x90 + 0x80 + n, 0), enc(blk.size());
    for (int i = 0; i < 32; i++) blk[i] = (u8)(0xB0 + i);
    KIRK_CMD1_ECDSA_HEADER* h = (KIRK_CMD1_ECDSA_HEADER*)blk.data();
    h->mode = KIRK_MODE_CMD1; h->ecdsa_hash = 1; h->data_size = n32; h->data_offset = 0x80;
    std::memcpy(blk.data() + 0x90, f.data(), 0x80);
    std::memcpy(blk.data() + 0x110, elf.data(), n);
    KirkState ks{}; kirk_init(&ks);
    CHECK(kirk_CMD0(&ks, enc.data(), blk.data(), (int)blk.size(), 0) == KIRK_OPERATION_SUCCESS);
    // 2. The signatures: header fields (0x60..0x90) and header + 0x60 up to the file's end (= the block's end)
    KIRK_CMD1_ECDSA_HEADER* e = (KIRK_CMD1_ECDSA_HEADER*)enc.data();
    auto key = [&](const char* name) { return keys.at(name).data(); };
    ecdsa_set_curve(key("psp_kirk_ec_p"), key("psp_kirk_ec_a"), key("psp_kirk_ec_b1"), key("psp_kirk_ec_N1"), key("psp_kirk_Gx1"), key("psp_kirk_Gy1"));
    u8 priv[20]; for (int i = 0; i < 20; i++) priv[i] = (u8)(0x11 + i);   // the same private key as MadeUpSigned
    ecdsa_set_priv(priv);
    u8 hh[20], dh[20], pub[40];
    SHA_CTX c; SHAInit(&c); SHAUpdate(&c, enc.data() + 0x60, 0x30); SHAFinal(hh, &c);
    SHAInit(&c); SHAUpdate(&c, enc.data() + 0x60, (int)enc.size() - 0x60); SHAFinal(dh, &c);
    ecdsa_sign(&ks, hh, e->header_sig_r, e->header_sig_s);
    ecdsa_sign(&ks, dh, e->data_sig_r, e->data_sig_s);
    // (the encrypter checks its own signatures against the key file's public point, so a fault here isn't the decrypter's)
    std::memcpy(pub, key("psp_kirk_Px1"), 20); std::memcpy(pub + 20, key("psp_kirk_Py1"), 20);
    ecdsa_set_pub(pub);
    CHECK(ecdsa_verify(hh, e->header_sig_r, e->header_sig_s) && ecdsa_verify(dh, e->data_sig_r, e->data_sig_s));
    // 3. The xor stream from the tag's value, and the KIRK header's first 0x40 bytes backwards through decryptKirkHeader
    u8 x[0x90];
    for (int i = 0; i < 0x90; i += 0x10) { std::memcpy(x + i, seed, 16); x[i] = (u8)(i / 0x10); }
    kirk7(x, x, 0x90, code);
    u8 kh[0x40];
    for (int i = 0; i < 0x40; i++) kh[i] = enc[i] ^ x[0x50 + i];
    kirk4(kh, kh, 0x40, code);
    for (int i = 0; i < 0x40; i++) kh[i] ^= x[0x10 + i];
    // 4. The check value pspDecryptType6 computes: like type 2's, with the signature's tail (header 0x40..0x60, stored
    //    open at 0x10C) after 0x38 zero bytes
    const u8* tail = enc.data() + 0x40;
    u8 id[0x10], zero[0x38] = {}, tagb[4], sha[0x14];
    for (int i = 0; i < 0x10; i++) id[i] = (u8)(0x50 + i);
    std::memcpy(tagb, &tag, 4);
    SHAInit(&c);
    SHAUpdate(&c, tagb, 4); SHAUpdate(&c, x, 0x10); SHAUpdate(&c, zero, 0x38); SHAUpdate(&c, tail, 0x20); SHAUpdate(&c, id, 0x10);
    SHAUpdate(&c, kh, 0x40); SHAUpdate(&c, enc.data() + 0x70, 0x10); SHAUpdate(&c, f.data(), 0x80);
    SHAFinal(sha, &c);
    // 5. id, check value and kh[0..0x3C] stored encrypted, then everything where PRXType6 reads it
    u8 d[0x60];
    std::memcpy(d, id, 0x10); std::memcpy(d + 0x10, sha, 0x14); std::memcpy(d + 0x24, kh, 0x3C);
    kirk4(d, d, 0x60, code);
    std::memcpy(f.data() + 0x140, d, 0x10);
    std::memcpy(f.data() + 0x12C, d + 0x10, 0x14);
    std::memcpy(f.data() + 0x80, d + 0x24, 0x30);
    std::memcpy(f.data() + 0xC0, d + 0x54, 0x0C);
    std::memcpy(f.data() + 0xCC, kh + 0x3C, 4);
    std::memcpy(f.data() + 0xB0, enc.data() + 0x70, 0x10);
    std::memcpy(f.data() + 0xD0, &tag, 4);
    std::memcpy(f.data() + 0x10C, tail, 0x20);
    std::memcpy(f.data() + 0x150, enc.data() + 0x110, n);
    for (auto& [name, v] : keys) { PspKeySlot* s = Slot(name.c_str()); if (s) { std::memset(s->buf, 0, s->size); s->loaded = 0; } }
    std::memset(priv, 0, sizeof(priv));
    return f;
}

// A signed (type 6) round trip. KIRK must be given exactly the file's bytes: the data signature covers everything from
// the block's header + 0x60 to the end of what KIRK is given, so even zeroed room past the file's end makes it fail.
static void RoundTripSigned()
{
    NamedKeys keys = MadeUpSigned();
    PspBytes elf(0x400, 0);
    for (size_t i = 0; i < elf.size(); i++) elf[i] = (u8)(i * 29 + 3);
    std::memcpy(elf.data(), "\x7f" "ELF", 4); std::memcpy(elf.data() + 0x100, "SignedModule", 12);
    PspBytes f = EncryptType6(elf, keys, "SignedModule");
    std::vector<std::string> missing; PspBytes plain;
    CHECK(PspPlain_IsEncrypted(f) && std::memcmp(f.data() + 0x150, elf.data() + 0x10, 0x10) != 0);
    CHECK(PspPlain_Decrypt(f, keys, plain, missing) == PspDecrypt::Ok && missing.empty() && plain == elf);
    // pspDecryptPRX called directly with an output LARGER than the file (as a caller may give): still opens, because
    // KIRK's input is the file (size - offset), not the output (outsize - offset)
    for (size_t extra : {(size_t)0, (size_t)0x10, (size_t)0x40})
    {
        for (auto& [name, v] : keys) { PspKeySlot* s = Slot(name.c_str()); if (s && v.size() == s->size) { std::memcpy(s->buf, v.data(), s->size); s->loaded = 1; } }
        PspBytes out(f.size() + extra, 0);
        int len = pspDecryptPRX(f.data(), out.data(), (u32)f.size(), (u32)out.size());
        for (auto& [name, v] : keys) { PspKeySlot* s = Slot(name.c_str()); if (s) { std::memset(s->buf, 0, s->size); s->loaded = 0; } }
        CHECK(len == (int)elf.size() && std::memcmp(out.data(), elf.data(), elf.size()) == 0);
        if (len != (int)elf.size()) std::printf("  signed file with %zu bytes of room: %d\n", extra, len);
    }
    // A damaged program or a changed open header breaks the data signature; a curve value left out is named
    PspBytes damaged = f; damaged[0x150 + 0x40] ^= 1;
    CHECK(PspPlain_Decrypt(damaged, keys, plain, missing) == PspDecrypt::WrongValues && plain.empty());
    PspBytes header = f; header[0x30] ^= 1;
    CHECK(PspPlain_Decrypt(header, keys, plain, missing) == PspDecrypt::WrongValues && plain.empty());
    for (const char* need : {"psp_kirk_Px1", "psp_kirk_ec_N1"})
    {
        NamedKeys k = keys; k.erase(need);
        CHECK(PspPlain_Decrypt(f, k, plain, missing) == PspDecrypt::MissingValues && plain.empty());
        CHECK(std::find(missing.begin(), missing.end(), need) != missing.end());
    }
    NamedKeys wrong = keys; wrong["psp_kirk_Py1"][5] ^= 0x01;   // another public point: the signatures don't fit
    CHECK(PspPlain_Decrypt(f, wrong, plain, missing) == PspDecrypt::WrongValues && missing.empty() && plain.empty());
    // A signed file with bytes after its program (the signature covers them, so they must be the ones it was made with)
    PspBytes longer = f; longer.push_back(0);
    CHECK(PspPlain_Decrypt(longer, keys, plain, missing) == PspDecrypt::WrongValues && plain.empty());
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

// A folder of this test's own for keys/ (removed at the end)
static std::filesystem::path TestFolder()
{
    static const std::filesystem::path p = std::filesystem::temp_directory_path() /
                                           ("recomparch_psp_key_test_" + std::to_string((unsigned long long)std::rand()) + "_" +
                                            std::to_string((unsigned long long)std::time(nullptr)));
    return p;
}
static void WriteFile(const std::filesystem::path& p, const std::string& s)
{
    std::filesystem::create_directories(p.parent_path());
    std::ofstream f(p, std::ios::binary | std::ios::trunc);
    f.write(s.data(), (std::streamsize)s.size());
}
[[maybe_unused]] static std::string ReadFile(const std::filesystem::path& p)   // (only the build with player keys)
{
    std::ifstream f(p, std::ios::binary);
    return std::string(std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>());
}

// The PSP's row in player_key.h: keys/psp.key, a named key file without a hash (made-up values only)
static void KeyFileRow()
{
    namespace fs = std::filesystem;
    const PlayerKeyInfo& info = PlayerKey_Info(PlayerKey::Psp);
    CHECK(std::string(info.file) == "psp.key" && std::string(info.console) == "PSP" && info.copy);
    CHECK(PlayerKey_Named(PlayerKey::Psp) && PlayerKey_FileOnly(PlayerKey::Psp) && PlayerKey_Size(PlayerKey::Psp) == 0);
    CHECK(!PlayerKey_Named(PlayerKey::Wii) && !PlayerKey_FileOnly(PlayerKey::Wii) && !PlayerKey_Named(PlayerKey::Xbox360));
    CHECK(!PlayerKey_Info(PlayerKey::Wii).copy && !PlayerKey_Info(PlayerKey::Xbox360).copy);
    PlayerKey_SetFolder(TestFolder());
    CHECK(PlayerKey_Path(PlayerKey::Psp) == TestFolder() / "keys" / "psp.key");
    // the fixed form: only psp_ lines, sorted, hex in capitals; other consoles' and unknown lines are not kept
    KeyBytes k;
    CHECK(PlayerKey_Parse(PlayerKey::Psp, "# made up\npsp_b = 0a 0b\nwii_common = 00112233\npsp_a=ff\n", k));
    CHECK(std::string(k.begin(), k.end()) == "psp_a = FF\npsp_b = 0A0B\n");
    CHECK(PlayerKey_Check(PlayerKey::Psp, k));
    // not the fixed form (an extra line, lower case, another prefix): not a stored key
    for (const char* bad : {"psp_a = FF\npsp_b = 0A0B\nother = 00\n", "psp_a = ff\n", "wii_common = 00\n", "", "psp_a = FF"})
    { KeyBytes b(bad, bad + std::strlen(bad)); CHECK(!PlayerKey_Check(PlayerKey::Psp, b)); }
    // refused: no psp_ line, a broken line, a value twice with different digits, an odd number of digits
    for (const char* bad : {"wii_common = 00112233\n", "psp_a = FF\nnot a line\n", "psp_a = 00\npsp_a = 01\n", "psp_a = 0\n", ""})
        CHECK(!PlayerKey_Parse(PlayerKey::Psp, bad, k));
    // files: text with a UTF-8 mark or as UTF-16 (Notepad); an empty file is never "the bytes themselves" (size 0)
    const fs::path f = TestFolder() / "pick" / "mine.txt";
    WriteFile(f, "\xEF\xBB\xBFpsp_a = 01\r\npsp_c = 0203\r\n");
    CHECK(PlayerKey_ParseFile(PlayerKey::Psp, f, k) && std::string(k.begin(), k.end()) == "psp_a = 01\npsp_c = 0203\n");
    CHECK(PlayerKey_ParseMessage(PlayerKey::Psp, f).empty());
    WriteFile(f, std::string("\xFF\xFE" "p\0s\0p\0_\0a\0=\0" "0\0" "1\0", 18));
    CHECK(PlayerKey_ParseFile(PlayerKey::Psp, f, k) && std::string(k.begin(), k.end()) == "psp_a = 01\n");
    WriteFile(f, "");
    CHECK(!PlayerKey_ParseFile(PlayerKey::Psp, f, k));
    WriteFile(f, "psp_a = 01\nthis isn't one\n");
    CHECK(!PlayerKey_ParseFile(PlayerKey::Psp, f, k) && PlayerKey_ParseMessage(PlayerKey::Psp, f).find("Line 2") != std::string::npos);
    // the line number counts every line of the file, comments and blank lines too (as an editor shows it)
    WriteFile(f, "# c\n\npsp_a = 01\nbad\n");
    CHECK(PlayerKey_ParseMessage(PlayerKey::Psp, f).find("Line 4") != std::string::npos);
    WriteFile(f, "wii_common = 00112233\n");
    CHECK(PlayerKey_ParseMessage(PlayerKey::Psp, f) == "That file doesn't hold PSP keys. It needs a line for each: name = hex digits.");
    WriteFile(f, "psp_a = 0011\npsp_a = 0012\n");
    CHECK(PlayerKey_ParseMessage(PlayerKey::Psp, f).find("psp_a is in the file twice") != std::string::npos);
    CHECK(!PlayerKey_ParseMessage(PlayerKey::Psp, TestFolder() / "pick" / "none.txt").empty());   // not there
    // the "missing" words: recognised as the PSP's, never as another key's (each key's own words)
    PlayerKey which = PlayerKey::Wii;
    const std::string need = PlayerKey_NeededError(PlayerKey::Psp, "This PSP game");
#if RECOMP_PLAYER_KEYS
    CHECK(need == "This PSP game is encrypted: the PSP key file is needed.");
    CHECK(PlayerKey_IsMissingError(need, &which) && which == PlayerKey::Psp);
    CHECK(PlayerKey_ShownError(need) == need);
    // a reader's own message with the PSP's words is shown as the PSP's (ShownError goes through every row, the PSP's too)
    CHECK(PlayerKey_ShownError(PlayerKey_NeededError(PlayerKey::Psp, "x")) == need);
    CHECK(PlayerKey_ShownError("Reading x failed: the PSP key file is needed.") == need);
    CHECK(PlayerKey_IsMissingError(PlayerKey_NeededError(PlayerKey::Wii, "x"), &which) && which == PlayerKey::Wii);
    CHECK(PlayerKey_IsMissingError(PlayerKey_NeededError(PlayerKey::Xbox360, "x"), &which) && which == PlayerKey::Xbox360);
    // saved: written beside, then put in place; nothing left beside it; read back the same; replaced whole
    CHECK(!PlayerKey_Have(PlayerKey::Psp));
    std::string error;
    CHECK(PlayerKey_Parse(PlayerKey::Psp, "psp_b = 0a0b\npsp_a = ff\n", k) && PlayerKey_Save(PlayerKey::Psp, k, error) && error.empty());
    fs::path part = PlayerKey_Path(PlayerKey::Psp); part += ".new";
    CHECK(PlayerKey_Have(PlayerKey::Psp) && !fs::exists(part) && ReadFile(PlayerKey_Path(PlayerKey::Psp)) == "psp_a = FF\npsp_b = 0A0B\n");
    KeyBytes back;
    CHECK(PlayerKey_Load(PlayerKey::Psp, back) && back == k);
    CHECK(PlayerKey_Parse(PlayerKey::Psp, "psp_z = 01\n", k) && PlayerKey_Save(PlayerKey::Psp, k, error));
    CHECK(ReadFile(PlayerKey_Path(PlayerKey::Psp)) == "psp_z = 01\n" && !fs::exists(part));
    // a file put there by hand, as text in any form, is read too
    WriteFile(PlayerKey_Path(PlayerKey::Psp), "# by hand\npsp_q = 0102\n");
    CHECK(PlayerKey_Load(PlayerKey::Psp, back) && std::string(back.begin(), back.end()) == "psp_q = 0102\n");
    // never stored: not the fixed form (a caller handing over raw text), or nothing of the PSP's in it
    KeyBytes raw{'p', 's', 'p', '_', 'a', '=', 'f', 'f'};
    CHECK(!PlayerKey_Save(PlayerKey::Psp, raw, error) && error == "That isn't the PSP key file.");
    // a key file that can't be put in place (a folder of its name): refused, the part file cleaned up
    fs::remove(PlayerKey_Path(PlayerKey::Psp));
    fs::create_directories(PlayerKey_Path(PlayerKey::Psp) / "x");
    CHECK(PlayerKey_Parse(PlayerKey::Psp, "psp_a = 01\n", k) && !PlayerKey_Save(PlayerKey::Psp, k, error));
    CHECK(error.find("couldn't be saved") != std::string::npos && !fs::exists(part));
    fs::remove_all(PlayerKey_Path(PlayerKey::Psp));
    // never written in place: with the part file's name taken (a folder), saving fails and the old key file stays byte
    // for byte (a save that wrote straight into psp.key would have replaced it)
    WriteFile(PlayerKey_Path(PlayerKey::Psp), "psp_old = 0102\n");
    fs::create_directories(part / "x");
    CHECK(PlayerKey_Parse(PlayerKey::Psp, "psp_new = 03\n", k) && !PlayerKey_Save(PlayerKey::Psp, k, error));
    CHECK(ReadFile(PlayerKey_Path(PlayerKey::Psp)) == "psp_old = 0102\n");
    fs::remove_all(part);
    CHECK(PlayerKey_Parse(PlayerKey::Psp, "psp_new = 03\n", k) && PlayerKey_Save(PlayerKey::Psp, k, error));
#ifndef _WIN32
    // a saved key file is the player's own: only the owner reads and writes it (0600)
    CHECK((fs::status(PlayerKey_Path(PlayerKey::Psp)).permissions() & fs::perms::all) == (fs::perms::owner_read | fs::perms::owner_write));
#endif
    // a value the decryption knows, of the wrong size: refused when the file is saved, naming the value (psp_plain's
    // check, PlayerKey_SetValueCheck); the old file stays. Names it doesn't know are kept.
    CHECK(PlayerKey_Parse(PlayerKey::Psp, "psp_kirk_kirk1_key = 0011\npsp_later = 01\n", k) && !PlayerKey_Save(PlayerKey::Psp, k, error));
    CHECK(error == "The value psp_kirk_kirk1_key has 4 hex digits; it needs 32." && ReadFile(PlayerKey_Path(PlayerKey::Psp)) == "psp_new = 03\n");
    {
        std::string ok16 = "psp_kirk_kirk1_key = "; for (int i = 0; i < 16; i++) ok16 += "0a"; ok16 += "\npsp_later = 01\n";
        CHECK(PlayerKey_Parse(PlayerKey::Psp, ok16, k) && PlayerKey_Save(PlayerKey::Psp, k, error));
        CHECK(ReadFile(PlayerKey_Path(PlayerKey::Psp)).find("psp_later = 01\n") != std::string::npos);
    }
    fs::remove(PlayerKey_Path(PlayerKey::Psp));
#else
    CHECK(need == "This PSP game is encrypted, which this version of the program doesn't read.");
    CHECK(!PlayerKey_IsMissingError(need, &which));
    std::string error;
    CHECK(PlayerKey_Parse(PlayerKey::Psp, "psp_a = 01\n", k) && !PlayerKey_Save(PlayerKey::Psp, k, error));
    CHECK(!fs::exists(PlayerKey_Path(PlayerKey::Psp)));
    WriteFile(PlayerKey_Path(PlayerKey::Psp), "psp_a = 01\n");   // even one put there by hand isn't read
    CHECK(!PlayerKey_Have(PlayerKey::Psp));
    fs::remove(PlayerKey_Path(PlayerKey::Psp));
#endif
    PlayerKey_Wipe(k.data(), k.size());
}

// The three ways together (PspPlain_Open): BOOT.BIN, the decrypted copy (every build), the stored key file
static void OpenWays()
{
    namespace fs = std::filesystem;
    PlayerKey_SetFolder(TestFolder());
    fs::remove(PlayerKey_Path(PlayerKey::Psp));
    PspBytes elf(0x400, 0);
    for (size_t i = 0; i < elf.size(); i++) elf[i] = (uint8_t)(i * 5 + 9);
    std::memcpy(elf.data(), "\x7f" "ELF", 4); std::memcpy(elf.data() + 0x100, "OpenWaysModule", 14);
    PspBytes plain;
    // a plain program needs nothing; junk that is neither is refused
    PspOpenResult r = PspPlain_Open(elf, nullptr, nullptr, false, plain);
    CHECK(r.what == PspOpen::Plain && plain == elf);
    r = PspPlain_Open(PspBytes(0x400, 3), nullptr, nullptr, false, plain);
    CHECK(r.what == PspOpen::Refused && plain.empty() && r.message == "This file is damaged.");
#if RECOMP_PLAYER_KEYS
    NamedKeys keys = MadeUp();
    PspBytes enc = EncryptType2(elf, keys, "OpenWaysModule");
#else
    PspBytes enc = Header(0x12345678, "OpenWaysModule", (uint32_t)elf.size(), 0x600);
#endif
    // 1. a plain BOOT.BIN is taken first; one of zeros isn't
    r = PspPlain_Open(enc, &elf, nullptr, false, plain);
    CHECK(r.what == PspOpen::Plain && plain == elf);
    PspBytes zeros(0x400, 0);
    // 3. no key file stored: the prompt, saying the key file is needed (ON) or not read (OFF), and that a copy works
    r = PspPlain_Open(enc, &zeros, nullptr, false, plain);
    CHECK(r.what == PspOpen::AskKeyOrCopy && plain.empty() && r.message.find("A decrypted copy of its program works too.") != std::string::npos);
    PlayerKey which = PlayerKey::Wii;
    CHECK(PlayerKey_IsMissingError(r.message, &which) == (bool)RECOMP_PLAYER_KEYS);
    if (RECOMP_PLAYER_KEYS) CHECK(which == PlayerKey::Psp);
    // 2. the decrypted copy, in every build: right one taken; another game's refused; another length asked first
    r = PspPlain_Open(enc, nullptr, &elf, false, plain);
    CHECK(r.what == PspOpen::Plain && plain == elf);
    PspBytes longer = elf; longer.resize(elf.size() + 16);
    r = PspPlain_Open(enc, nullptr, &longer, false, plain);
    CHECK(r.what == PspOpen::AskOtherVersion && plain.empty() && r.message.find("Use it anyway?") != std::string::npos);
    r = PspPlain_Open(enc, nullptr, &longer, true, plain);
    CHECK(r.what == PspOpen::Plain && plain == longer);
    PspBytes other = elf; std::memcpy(other.data() + 0x100, "SomethingElse!", 14);
    r = PspPlain_Open(enc, nullptr, &other, true, plain);
    CHECK(r.what == PspOpen::Refused && plain.empty() && r.message.find("another game") != std::string::npos);
    r = PspPlain_Open(enc, nullptr, &enc, true, plain);
    CHECK(r.what == PspOpen::Refused && r.message == "This copy is still encrypted.");
    // BOOT.BIN comes before the copy: with both (a copy of another length, which alone would ask first) BOOT.BIN is taken
    r = PspPlain_Open(enc, &elf, &longer, false, plain);
    CHECK(r.what == PspOpen::Plain && plain == elf);
#if RECOMP_PLAYER_KEYS
    // 3. with the made-up key file stored (as the prompt or the setup screen saves it): opens to the program
    std::string text;
    for (auto& [name, v] : keys) { text += name + " ="; for (uint8_t b : v) { char h[4]; std::snprintf(h, sizeof h, " %02x", b); text += h; } text += "\n"; }
    KeyBytes kb; std::string error;
    CHECK(PlayerKey_Parse(PlayerKey::Psp, text, kb) && PlayerKey_Save(PlayerKey::Psp, kb, error));
    r = PspPlain_Open(enc, &zeros, nullptr, false, plain);
    CHECK(r.what == PspOpen::Plain && plain == elf && r.message.empty() && r.missing.empty());
    // a stored file without a value this game needs: the prompt again, naming it
    NamedKeys less = keys; less.erase("psp_kirk_vault_40");
    text.clear();
    for (auto& [name, v] : less) { text += name + " ="; for (uint8_t b : v) { char h[4]; std::snprintf(h, sizeof h, " %02x", b); text += h; } text += "\n"; }
    CHECK(PlayerKey_Parse(PlayerKey::Psp, text, kb) && PlayerKey_Save(PlayerKey::Psp, kb, error));
    r = PspPlain_Open(enc, nullptr, nullptr, false, plain);
    CHECK(r.what == PspOpen::AskKeyOrCopy && plain.empty() && r.missing.size() == 1 && r.missing[0] == "psp_kirk_vault_40");
    CHECK(r.message == "This game needs a value that isn't in your key file: psp_kirk_vault_40.");
    // a stored file with a wrong value: the prompt, "don't open"
    NamedKeys wrong = keys; wrong["psp_kirk_vault_40"][0] ^= 1;
    text.clear();
    for (auto& [name, v] : wrong) { text += name + " ="; for (uint8_t b : v) { char h[4]; std::snprintf(h, sizeof h, " %02x", b); text += h; } text += "\n"; }
    CHECK(PlayerKey_Parse(PlayerKey::Psp, text, kb) && PlayerKey_Save(PlayerKey::Psp, kb, error));
    r = PspPlain_Open(enc, nullptr, nullptr, false, plain);
    CHECK(r.what == PspOpen::AskKeyOrCopy && plain.empty() && r.message.find("don't open this game") != std::string::npos);
    CHECK(!PlayerKey_IsMissingError(r.message));   // (AskKeyOrCopy, but not the "key file is needed" words: see psp_plain.h)
    // the stored key file comes last: with that wrong file stored, a usable BOOT.BIN and a copy each still give the program
    r = PspPlain_Open(enc, &elf, nullptr, false, plain);
    CHECK(r.what == PspOpen::Plain && plain == elf);
    r = PspPlain_Open(enc, nullptr, &elf, false, plain);
    CHECK(r.what == PspOpen::Plain && plain == elf);
    PlayerKey_Wipe(kb.data(), kb.size()); PlayerKey_Wipe(text.data(), text.size()); PlayerKey_WipeNamed(keys);
    PlayerKey_WipeNamed(less); PlayerKey_WipeNamed(wrong);
    fs::remove(PlayerKey_Path(PlayerKey::Psp));
#endif
}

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
    // 306 tables minus the 5 of the cut KIRK commands 12-17, plus the 6 of the save cipher (sceChnnlsv.cpp)
    CHECK(names.size() == 307 && uniq.size() == names.size());
    for (const char* cut : {"psp_kirk_kirk16_key", "psp_kirk_ec_b2", "psp_kirk_ec_N2", "psp_kirk_Gx2", "psp_kirk_Gy2"}) CHECK(!uniq.count(cut));
    {   // libkirk's SHA-1 calls (psp_sha1.cpp) give the program's own SHA-1, also when fed in pieces
        u8 msg[200], a[20], b[20]; for (int i = 0; i < 200; i++) msg[i] = (u8)(i * 31);
        SHA_CTX c; SHAInit(&c); SHAUpdate(&c, msg, 7); SHAUpdate(&c, msg + 7, 0); SHAUpdate(&c, msg + 7, 193); SHAFinal(a, &c);
        CHECK(Sha1_Hash(msg, 200, b) && std::memcmp(a, b, 20) == 0 && c.impl == nullptr);
        u8 zero[20] = {}; CHECK(std::memcmp(a, zero, 20) != 0);
    }
    RoundTrip();          // CMAC-checked (type 2) file
    OddLengths();
    RoundTripSigned();    // signed (type 6) file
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
    PspSaveTests(fails);   // save data (save_test.cpp), both builds
    PspSaveKeysTests(fails);   // the PSP family's glue, key file read at each call (save_keys_test.cpp), both builds
    // keys/psp.key and the three ways together (both builds)
    KeyFileRow();
    OpenWays();
    std::error_code ec;
    std::filesystem::remove_all(TestFolder(), ec);
    PspNpdrmTests(fails);   // downloaded games: BB MAC/cipher, PGD, licence + act.dat (npdrm_test.cpp), both builds
    std::printf("%s (%d failed)\n", fails ? "FAILED" : "OK", fails);
    return fails ? 1 : 0;
}
