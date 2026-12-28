// SPDX-License-Identifier: GPL-3.0-or-later
// AES (FIPS-197) for the PS3 module (ps3_plain.cpp) and its test: 128- and 256-bit keys, ECB blocks, CBC and counter mode.
// Written from the standard; the S-box is computed from its definition in FIPS-197 5.1.1 (inverse, then equation 5.1).
// Holds no key. Only built with RECOMP_PLAYER_KEYS.
#pragma once
#include <cstddef>
#include <cstdint>
#include <cstring>

namespace ps3aes
{
inline void Wipe(void* p, size_t n)
{
    volatile uint8_t* b = (volatile uint8_t*)p;
    for (size_t i = 0; i < n; i++) b[i] = 0;
}
// ---- AES (FIPS-197), 128- and 256-bit keys ----
struct Aes
{
    uint32_t rk[60];
    int rounds;
    // Multiplication in GF(2^8) modulo x^8 + x^4 + x^3 + x + 1 (FIPS-197 4.2)
    static uint8_t Mul(uint8_t a, uint8_t b)
    {
        uint8_t r = 0;
        while (b) { if (b & 1) r ^= a; a = (uint8_t)(a << 1) ^ (a & 0x80 ? 0x1B : 0); b >>= 1; }
        return r;
    }
    // [0..255] the S-box, [256..511] its inverse; computed once (a local static: safe with threads)
    static const uint8_t* Sbox()
    {
        struct Table
        {
            uint8_t t[512];
            Table()
            {
                // The S-box exactly as FIPS-197 5.1.1 defines it, byte by byte:
                for (int x = 0; x < 256; x++)
                {
                    // 1. the multiplicative inverse in GF(2^8); 0 stays 0. Every non-zero b has b^255 = 1, so the
                    //    inverse is b^254, taken here by square-and-multiply.
                    uint8_t inverse = 0;
                    if (x)
                    {
                        inverse = 1;
                        uint8_t power = (uint8_t)x;
                        for (int e = 254; e; e >>= 1)
                        {
                            if (e & 1) inverse = Mul(inverse, power);
                            power = Mul(power, power);
                        }
                    }
                    // 2. the affine transformation (equation 5.1): bit i of the result is
                    //    b(i) ^ b(i+4) ^ b(i+5) ^ b(i+6) ^ b(i+7) ^ c(i), indices mod 8, with c = 0x63
                    uint8_t result = 0;
                    for (int i = 0; i < 8; i++)
                    {
                        const int bit = (inverse >> i ^ inverse >> ((i + 4) & 7) ^ inverse >> ((i + 5) & 7) ^
                                         inverse >> ((i + 6) & 7) ^ inverse >> ((i + 7) & 7) ^ 0x63 >> i) & 1;
                        result |= (uint8_t)(bit << i);
                    }
                    t[x] = result;
                }
                for (int i = 0; i < 256; i++) t[256 + t[i]] = (uint8_t)i;
            }
        };
        static const Table table;
        return table.t;
    }
    Aes(const uint8_t* key, int bits)
    {
        const uint8_t* s = Sbox();
        const int nk = bits / 32;
        rounds = nk + 6;
        for (int i = 0; i < nk; i++) rk[i] = (uint32_t)key[4 * i] << 24 | key[4 * i + 1] << 16 | key[4 * i + 2] << 8 | key[4 * i + 3];
        uint8_t rcon = 1;
        for (int i = nk; i < 4 * (rounds + 1); i++)
        {
            uint32_t t = rk[i - 1];
            if (i % nk == 0)
            {
                t = t << 8 | t >> 24;
                t = (uint32_t)s[t >> 24] << 24 | s[t >> 16 & 255] << 16 | s[t >> 8 & 255] << 8 | s[t & 255];
                t ^= (uint32_t)rcon << 24;
                rcon = Mul(rcon, 2);
            }
            else if (nk > 6 && i % nk == 4)
                t = (uint32_t)s[t >> 24] << 24 | s[t >> 16 & 255] << 16 | s[t >> 8 & 255] << 8 | s[t & 255];
            rk[i] = rk[i - nk] ^ t;
        }
    }
    ~Aes() { Wipe(rk, sizeof(rk)); }
    void AddKey(uint8_t* st, int r) const
    {
        for (int c = 0; c < 4; c++)
            for (int i = 0; i < 4; i++) st[4 * c + i] ^= (uint8_t)(rk[4 * r + c] >> (24 - 8 * i));
    }
    void Encrypt(uint8_t* b) const
    {
        const uint8_t* s = Sbox();
        AddKey(b, 0);
        for (int r = 1; r <= rounds; r++)
        {
            uint8_t t[16];
            for (int i = 0; i < 16; i++) t[i] = s[b[(i + 4 * (i % 4)) % 16]];   // SubBytes + ShiftRows
            if (r != rounds)
                for (int c = 0; c < 4; c++)
                {
                    uint8_t* a = t + 4 * c;
                    uint8_t a0 = a[0], a1 = a[1], a2 = a[2], a3 = a[3];
                    a[0] = Mul(a0, 2) ^ Mul(a1, 3) ^ a2 ^ a3;
                    a[1] = a0 ^ Mul(a1, 2) ^ Mul(a2, 3) ^ a3;
                    a[2] = a0 ^ a1 ^ Mul(a2, 2) ^ Mul(a3, 3);
                    a[3] = Mul(a0, 3) ^ a1 ^ a2 ^ Mul(a3, 2);
                }
            std::memcpy(b, t, 16);
            AddKey(b, r);
        }
    }
    void Decrypt(uint8_t* b) const
    {
        const uint8_t* inv = Sbox() + 256;
        AddKey(b, rounds);
        for (int r = rounds - 1; r >= 0; r--)
        {
            uint8_t t[16];
            for (int i = 0; i < 16; i++) t[(i + 4 * (i % 4)) % 16] = inv[b[i]];   // InvShiftRows + InvSubBytes
            std::memcpy(b, t, 16);
            AddKey(b, r);
            if (r != 0)
                for (int c = 0; c < 4; c++)
                {
                    uint8_t* a = b + 4 * c;
                    uint8_t a0 = a[0], a1 = a[1], a2 = a[2], a3 = a[3];
                    a[0] = Mul(a0, 14) ^ Mul(a1, 11) ^ Mul(a2, 13) ^ Mul(a3, 9);
                    a[1] = Mul(a0, 9) ^ Mul(a1, 14) ^ Mul(a2, 11) ^ Mul(a3, 13);
                    a[2] = Mul(a0, 13) ^ Mul(a1, 9) ^ Mul(a2, 14) ^ Mul(a3, 11);
                    a[3] = Mul(a0, 11) ^ Mul(a1, 13) ^ Mul(a2, 9) ^ Mul(a3, 14);
                }
        }
    }
};

inline void EcbDecrypt(const uint8_t* key, uint8_t* block) { Aes(key, 128).Decrypt(block); }
inline void EcbEncrypt(const uint8_t* key, uint8_t* block) { Aes(key, 128).Encrypt(block); }
inline void CbcDecrypt(const uint8_t* key, int bits, const uint8_t* ivIn, uint8_t* data, size_t n)
{
    Aes a(key, bits);
    uint8_t iv[16], next[16];
    std::memcpy(iv, ivIn, 16);
    for (size_t off = 0; off + 16 <= n; off += 16)
    {
        std::memcpy(next, data + off, 16);
        a.Decrypt(data + off);
        for (int i = 0; i < 16; i++) data[off + i] ^= iv[i];
        std::memcpy(iv, next, 16);
    }
    Wipe(iv, 16);
    Wipe(next, 16);
}
// Counter mode: the 16-byte counter counts up as one big-endian number
inline void Ctr(const uint8_t* key, const uint8_t* ivIn, uint8_t* data, size_t n)
{
    Aes a(key, 128);
    uint8_t ctr[16], ks[16];
    std::memcpy(ctr, ivIn, 16);
    for (size_t off = 0; off < n; off += 16)
    {
        std::memcpy(ks, ctr, 16);
        a.Encrypt(ks);
        for (size_t i = 0; i < 16 && off + i < n; i++) data[off + i] ^= ks[i];
        for (int i = 15; i >= 0 && ++ctr[i] == 0; i--) {}
    }
    Wipe(ks, 16);
}

// CBC encryption (the test makes its locked files with it)
inline void CbcEncrypt(const uint8_t* key, int bits, const uint8_t* ivIn, uint8_t* data, size_t n)
{
    Aes a(key, bits);
    uint8_t iv[16];
    std::memcpy(iv, ivIn, 16);
    for (size_t off = 0; off + 16 <= n; off += 16)
    {
        for (int i = 0; i < 16; i++) data[off + i] ^= iv[i];
        a.Encrypt(data + off);
        std::memcpy(iv, data + off, 16);
    }
}
} // namespace ps3aes
