// SPDX-License-Identifier: GPL-3.0-or-later
// Made-up PSP programs and values, and the encrypter for them
// Used by this folder's test and by tools/locked_test. The including file defines CHECK.
#pragma once
#include "psp_plain.h"
#if RECOMP_PLAYER_KEYS
#include "psp_decrypt/psp_key_slots.h"
#include "psp_decrypt/psp_prx_decrypt.h"
#include "psp_decrypt/ext/libkirk/kirk_engine.h"
#include "platform/sha1.h"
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
#endif
