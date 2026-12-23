// SPDX-License-Identifier: GPL-3.0-or-later
// AES-128 and SHA-1 (wiiu_crypto.h), written from FIPS-197 and FIPS 180-4.
// Empty without RECOMP_PLAYER_KEYS, so that a source list can't bring AES into such a build.
#ifndef RECOMP_PLAYER_KEYS
#define RECOMP_PLAYER_KEYS 1   // CMake sets it; on by default as in player_key.h
#endif
#if RECOMP_PLAYER_KEYS
#include "wiiu_crypto.h"

#include <cstring>

namespace wiiu_crypto
{
namespace
{
// GF(2^8) with the AES polynomial x^8 + x^4 + x^3 + x + 1
uint8_t Mul(uint8_t a, uint8_t b)
{
    uint8_t r = 0;
    while (b)
    {
        if (b & 1) r ^= a;
        a = (uint8_t)((a << 1) ^ ((a & 0x80) ? 0x1B : 0));
        b >>= 1;
    }
    return r;
}

// The S-box and its inverse, computed once (FIPS-197 5.1.1: the inverse in GF(2^8), then the affine map)
struct Boxes
{
    uint8_t s[256], inv[256];
    uint8_t mul[6][256];   // x times 2, 3, 9, 11, 13, 14 (MixColumns and its inverse), so a game's gigabytes go fast
    Boxes()
    {
        const uint8_t by[6] = { 2, 3, 9, 11, 13, 14 };
        for (int m = 0; m < 6; m++)
            for (int x = 0; x < 256; x++) mul[m][x] = Mul((uint8_t)x, by[m]);
        for (int x = 0; x < 256; x++)
        {
            uint8_t v = 0;   // multiplicative inverse (0 for 0)
            for (int y = 1; y < 256 && x; y++)
                if (Mul((uint8_t)x, (uint8_t)y) == 1) { v = (uint8_t)y; break; }
            uint8_t b = v;
            for (int i = 1; i < 5; i++) b ^= (uint8_t)((v << i) | (v >> (8 - i)));
            b ^= 0x63;
            s[x] = b;
            inv[b] = (uint8_t)x;
        }
    }
};
const Boxes& Box()
{
    static const Boxes b;
    return b;
}

void SubBytes(uint8_t st[16], const uint8_t* box)
{
    for (int i = 0; i < 16; i++) st[i] = box[st[i]];
}
// The state is column-major as in FIPS-197: byte r + 4c is row r, column c
void ShiftRows(uint8_t st[16], bool inverse)
{
    uint8_t t[16];
    for (int r = 0; r < 4; r++)
        for (int c = 0; c < 4; c++)
        {
            const int from = inverse ? (c - r + 4) % 4 : (c + r) % 4;
            t[r + 4 * c] = st[r + 4 * from];
        }
    std::memcpy(st, t, 16);
}
// FIPS-197 5.1.3 / 5.3.3: each column times {02 03 01 01} (inverse {0e 0b 0d 09}), rotated per row
void MixColumns(uint8_t st[16], bool inverse)
{
    const auto& mul = Box().mul;
    for (int c = 0; c < 4; c++)
    {
        uint8_t* col = st + 4 * c;
        uint8_t a[4];
        std::memcpy(a, col, 4);
        for (int r = 0; r < 4; r++)
        {
            const uint8_t a0 = a[r], a1 = a[(r + 1) % 4], a2 = a[(r + 2) % 4], a3 = a[(r + 3) % 4];
            col[r] = inverse ? (uint8_t)(mul[5][a0] ^ mul[3][a1] ^ mul[4][a2] ^ mul[2][a3])
                             : (uint8_t)(mul[0][a0] ^ mul[1][a1] ^ a2 ^ a3);
        }
    }
}
void AddRoundKey(uint8_t st[16], const uint8_t k[16])
{
    for (int i = 0; i < 16; i++) st[i] ^= k[i];
}
}   // namespace

void Wipe(void* p, size_t size)
{
    volatile uint8_t* v = (volatile uint8_t*)p;
    while (size--) *v++ = 0;
}

Aes128::Aes128(const uint8_t key[16])
{
    // Key expansion (FIPS-197 5.2): 44 words
    const uint8_t* s = Box().s;
    uint8_t w[176];
    std::memcpy(w, key, 16);
    uint8_t rcon = 1;
    for (int i = 4; i < 44; i++)
    {
        uint8_t t[4];
        std::memcpy(t, w + 4 * (i - 1), 4);
        if (i % 4 == 0)
        {
            const uint8_t first = t[0];
            t[0] = (uint8_t)(s[t[1]] ^ rcon);
            t[1] = s[t[2]];
            t[2] = s[t[3]];
            t[3] = s[first];
            rcon = Mul(rcon, 2);
        }
        for (int j = 0; j < 4; j++) w[4 * i + j] = (uint8_t)(w[4 * (i - 4) + j] ^ t[j]);
    }
    std::memcpy(m_round, w, sizeof(m_round));
    Wipe(w, sizeof(w));
}

Aes128::~Aes128() { Wipe(m_round, sizeof(m_round)); }

void Aes128::EncryptBlock(const uint8_t in[16], uint8_t out[16]) const
{
    uint8_t st[16];
    std::memcpy(st, in, 16);
    AddRoundKey(st, m_round[0]);
    for (int r = 1; r <= 10; r++)
    {
        SubBytes(st, Box().s);
        ShiftRows(st, false);
        if (r != 10) MixColumns(st, false);
        AddRoundKey(st, m_round[r]);
    }
    std::memcpy(out, st, 16);
    Wipe(st, 16);
}

void Aes128::DecryptBlock(const uint8_t in[16], uint8_t out[16]) const
{
    uint8_t st[16];
    std::memcpy(st, in, 16);
    AddRoundKey(st, m_round[10]);
    for (int r = 9; r >= 0; r--)
    {
        ShiftRows(st, true);
        SubBytes(st, Box().inv);
        AddRoundKey(st, m_round[r]);
        if (r != 0) MixColumns(st, true);
    }
    std::memcpy(out, st, 16);
    Wipe(st, 16);
}

void Aes128::CbcDecrypt(uint8_t iv[16], const uint8_t* in, uint8_t* out, size_t size) const
{
    uint8_t c[16], p[16];
    for (size_t at = 0; at + 16 <= size; at += 16)
    {
        std::memcpy(c, in + at, 16);   // (in may be out)
        DecryptBlock(c, p);
        for (int i = 0; i < 16; i++) out[at + i] = (uint8_t)(p[i] ^ iv[i]);
        std::memcpy(iv, c, 16);
    }
    Wipe(p, 16);
}

void Aes128::CbcEncrypt(uint8_t iv[16], const uint8_t* in, uint8_t* out, size_t size) const
{
    uint8_t p[16];
    for (size_t at = 0; at + 16 <= size; at += 16)
    {
        for (int i = 0; i < 16; i++) p[i] = (uint8_t)(in[at + i] ^ iv[i]);
        EncryptBlock(p, out + at);
        std::memcpy(iv, out + at, 16);
    }
    Wipe(p, 16);
}

// SHA-1 (FIPS 180-4 6.1)
Sha1::Sha1() : m_h{ 0x67452301, 0xEFCDAB89, 0x98BADCFE, 0x10325476, 0xC3D2E1F0 } {}
Sha1::~Sha1() { Wipe(m_buf, sizeof(m_buf)); }

void Sha1::Block(const uint8_t* p)
{
    auto rol = [](uint32_t x, int n) { return (x << n) | (x >> (32 - n)); };
    uint32_t w[80];
    for (int i = 0; i < 16; i++)
        w[i] = (uint32_t)p[4 * i] << 24 | (uint32_t)p[4 * i + 1] << 16 | (uint32_t)p[4 * i + 2] << 8 | p[4 * i + 3];
    for (int i = 16; i < 80; i++) w[i] = rol(w[i - 3] ^ w[i - 8] ^ w[i - 14] ^ w[i - 16], 1);
    uint32_t a = m_h[0], b = m_h[1], c = m_h[2], d = m_h[3], e = m_h[4];
    for (int i = 0; i < 80; i++)
    {
        uint32_t f, k;
        if (i < 20) { f = (b & c) | (~b & d); k = 0x5A827999; }
        else if (i < 40) { f = b ^ c ^ d; k = 0x6ED9EBA1; }
        else if (i < 60) { f = (b & c) | (b & d) | (c & d); k = 0x8F1BBCDC; }
        else { f = b ^ c ^ d; k = 0xCA62C1D6; }
        const uint32_t t = rol(a, 5) + f + e + k + w[i];
        e = d; d = c; c = rol(b, 30); b = a; a = t;
    }
    m_h[0] += a; m_h[1] += b; m_h[2] += c; m_h[3] += d; m_h[4] += e;
}

void Sha1::Update(const void* data, size_t size)
{
    const uint8_t* p = (const uint8_t*)data;
    m_total += size;
    while (size)
    {
        if (m_used == 0 && size >= 64)
        {
            Block(p);
            p += 64;
            size -= 64;
            continue;
        }
        const size_t n = size < 64 - m_used ? size : 64 - m_used;
        std::memcpy(m_buf + m_used, p, n);
        m_used += n;
        p += n;
        size -= n;
        if (m_used == 64)
        {
            Block(m_buf);
            m_used = 0;
        }
    }
}

void Sha1::Final(uint8_t out[20])
{
    const uint64_t bits = m_total * 8;
    const uint8_t one = 0x80, zero = 0;
    Update(&one, 1);
    while (m_used != 56) Update(&zero, 1);
    uint8_t len[8];
    for (int i = 0; i < 8; i++) len[i] = (uint8_t)(bits >> (56 - 8 * i));
    Update(len, 8);
    for (int i = 0; i < 5; i++)
        for (int j = 0; j < 4; j++) out[4 * i + j] = (uint8_t)(m_h[i] >> (24 - 8 * j));
}

void Sha1::Of(const void* data, size_t size, uint8_t out[20])
{
    Sha1 s;
    s.Update(data, size);
    s.Final(out);
}
}   // namespace wiiu_crypto
#endif   // RECOMP_PLAYER_KEYS
