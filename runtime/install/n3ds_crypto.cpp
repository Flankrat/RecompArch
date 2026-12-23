// SPDX-License-Identifier: GPL-3.0-or-later
// AES-128 from FIPS-197 (byte by byte, clear rather than fast), CTR/CBC from NIST SP 800-38A, and the 3DS key
// scrambler's formula (n3ds_crypto.h). Written by us; the S-box is computed from its definition, not copied.
#include "n3ds_crypto.h"

#include <cstring>

namespace n3ds_crypto
{
namespace
{
uint8_t Rotl8(uint8_t x, int n) { return (uint8_t)((x << n) | (x >> (8 - n))); }
uint8_t XTime(uint8_t x) { return (uint8_t)((x << 1) ^ ((x & 0x80) ? 0x1B : 0)); }
uint8_t Mul(uint8_t a, uint8_t b)
{
    uint8_t r = 0;
    while (b)
    {
        if (b & 1) r ^= a;
        a = XTime(a);
        b >>= 1;
    }
    return r;
}

// The S-box and its inverse, from the definition (multiplicative inverse in GF(2^8), then the affine map)
struct Boxes
{
    uint8_t s[256], inv[256];
    uint8_t m9[256], m11[256], m13[256], m14[256];   // products for InvMixColumns, worked out once
    Boxes()
    {
        for (int i = 0; i < 256; i++)
        {
            m9[i] = Mul((uint8_t)i, 9);
            m11[i] = Mul((uint8_t)i, 11);
            m13[i] = Mul((uint8_t)i, 13);
            m14[i] = Mul((uint8_t)i, 14);
        }
        uint8_t p = 1, q = 1;
        do
        {
            p = (uint8_t)(p ^ (p << 1) ^ ((p & 0x80) ? 0x1B : 0));   // p * 3
            q ^= (uint8_t)(q << 1);                                   // q / 3
            q ^= (uint8_t)(q << 2);
            q ^= (uint8_t)(q << 4);
            if (q & 0x80) q ^= 0x09;
            s[p] = (uint8_t)(q ^ Rotl8(q, 1) ^ Rotl8(q, 2) ^ Rotl8(q, 3) ^ Rotl8(q, 4) ^ 0x63);
        } while (p != 1);
        s[0] = 0x63;
        for (int i = 0; i < 256; i++) inv[s[i]] = (uint8_t)i;
    }
};
const Boxes& Box()
{
    static const Boxes b;
    return b;
}
}   // namespace

void Wipe(void* p, size_t size)
{
    volatile uint8_t* b = (volatile uint8_t*)p;
    while (size--) *b++ = 0;
}

Aes128::Aes128(const uint8_t key[16])
{
    const uint8_t* s = Box().s;
    std::memcpy(m_round, key, 16);
    uint8_t rcon = 1;
    for (int i = 16; i < 176; i += 4)
    {
        uint8_t t[4] = { m_round[i - 4], m_round[i - 3], m_round[i - 2], m_round[i - 1] };
        if (i % 16 == 0)
        {
            const uint8_t first = t[0];   // RotWord, SubWord, Rcon
            t[0] = (uint8_t)(s[t[1]] ^ rcon);
            t[1] = s[t[2]];
            t[2] = s[t[3]];
            t[3] = s[first];
            rcon = XTime(rcon);
        }
        for (int j = 0; j < 4; j++) m_round[i + j] = (uint8_t)(m_round[i - 16 + j] ^ t[j]);
    }
}

Aes128::~Aes128() { Wipe(m_round, sizeof(m_round)); }

void Aes128::Encrypt(const uint8_t in[16], uint8_t out[16]) const
{
    const uint8_t* s = Box().s;
    uint8_t st[16], t[16];
    for (int i = 0; i < 16; i++) st[i] = (uint8_t)(in[i] ^ m_round[i]);
    for (int round = 1; round <= 10; round++)
    {
        // SubBytes and ShiftRows together: row r of column c comes from column c + r (state: st[r + 4c])
        for (int c = 0; c < 4; c++)
            for (int r = 0; r < 4; r++) t[r + 4 * c] = s[st[r + 4 * ((c + r) & 3)]];
        if (round < 10)
            for (int c = 0; c < 4; c++)   // MixColumns
            {
                const uint8_t a0 = t[4 * c], a1 = t[4 * c + 1], a2 = t[4 * c + 2], a3 = t[4 * c + 3];
                st[4 * c] = (uint8_t)(XTime(a0) ^ XTime(a1) ^ a1 ^ a2 ^ a3);
                st[4 * c + 1] = (uint8_t)(a0 ^ XTime(a1) ^ XTime(a2) ^ a2 ^ a3);
                st[4 * c + 2] = (uint8_t)(a0 ^ a1 ^ XTime(a2) ^ XTime(a3) ^ a3);
                st[4 * c + 3] = (uint8_t)(XTime(a0) ^ a0 ^ a1 ^ a2 ^ XTime(a3));
            }
        else
            std::memcpy(st, t, 16);
        for (int i = 0; i < 16; i++) st[i] ^= m_round[16 * round + i];
    }
    std::memcpy(out, st, 16);
    Wipe(st, 16);
    Wipe(t, 16);
}

void Aes128::Decrypt(const uint8_t in[16], uint8_t out[16]) const
{
    const Boxes& bx = Box();
    const uint8_t* inv = bx.inv;
    uint8_t st[16], t[16];
    for (int i = 0; i < 16; i++) st[i] = (uint8_t)(in[i] ^ m_round[160 + i]);
    for (int round = 9; round >= 0; round--)
    {
        // InvShiftRows and InvSubBytes: row r of column c goes back to column c + r
        for (int c = 0; c < 4; c++)
            for (int r = 0; r < 4; r++) t[r + 4 * ((c + r) & 3)] = inv[st[r + 4 * c]];
        for (int i = 0; i < 16; i++) t[i] ^= m_round[16 * round + i];
        if (round > 0)
            for (int c = 0; c < 4; c++)   // InvMixColumns
            {
                const uint8_t a0 = t[4 * c], a1 = t[4 * c + 1], a2 = t[4 * c + 2], a3 = t[4 * c + 3];
                st[4 * c] = (uint8_t)(bx.m14[a0] ^ bx.m11[a1] ^ bx.m13[a2] ^ bx.m9[a3]);
                st[4 * c + 1] = (uint8_t)(bx.m9[a0] ^ bx.m14[a1] ^ bx.m11[a2] ^ bx.m13[a3]);
                st[4 * c + 2] = (uint8_t)(bx.m13[a0] ^ bx.m9[a1] ^ bx.m14[a2] ^ bx.m11[a3]);
                st[4 * c + 3] = (uint8_t)(bx.m11[a0] ^ bx.m13[a1] ^ bx.m9[a2] ^ bx.m14[a3]);
            }
        else
            std::memcpy(st, t, 16);
    }
    std::memcpy(out, st, 16);
    Wipe(st, 16);
    Wipe(t, 16);
}

// ctr + n as 128-bit big-endian numbers
static void AddCounter(const uint8_t ctr[16], uint64_t n, uint8_t out[16])
{
    unsigned carry = 0;
    for (int i = 15; i >= 0; i--)
    {
        const unsigned add = i >= 8 ? (unsigned)((n >> (8 * (15 - i))) & 0xFF) : 0;
        const unsigned v = ctr[i] + add + carry;
        out[i] = (uint8_t)v;
        carry = v >> 8;
    }
}

void CtrXor(const Aes128& aes, const uint8_t ctr[16], uint64_t offset, uint8_t* data, size_t size)
{
    uint8_t c[16], stream[16];
    uint64_t block = offset / 16;
    size_t skip = (size_t)(offset % 16);
    while (size)
    {
        AddCounter(ctr, block, c);
        aes.Encrypt(c, stream);
        const size_t take = size < 16 - skip ? size : 16 - skip;
        for (size_t i = 0; i < take; i++) data[i] ^= stream[skip + i];
        data += take;
        size -= take;
        skip = 0;
        block++;
    }
    Wipe(stream, 16);
}

bool CbcDecrypt(const Aes128& aes, uint8_t iv[16], uint8_t* data, size_t size)
{
    if (size % 16) return false;
    uint8_t cipher[16], plain[16];
    for (size_t at = 0; at < size; at += 16)
    {
        std::memcpy(cipher, data + at, 16);
        aes.Decrypt(cipher, plain);
        for (int i = 0; i < 16; i++) data[at + i] = (uint8_t)(plain[i] ^ iv[i]);
        std::memcpy(iv, cipher, 16);
    }
    Wipe(plain, 16);
    return true;
}

bool CbcEncrypt(const Aes128& aes, uint8_t iv[16], uint8_t* data, size_t size)
{
    if (size % 16) return false;
    for (size_t at = 0; at < size; at += 16)
    {
        for (int i = 0; i < 16; i++) data[at + i] ^= iv[i];
        aes.Encrypt(data + at, data + at);
        std::memcpy(iv, data + at, 16);
    }
    return true;
}

namespace
{
struct U128
{
    uint64_t hi, lo;
};
U128 Load(const uint8_t b[16])
{
    U128 v = { 0, 0 };
    for (int i = 0; i < 8; i++) v.hi = v.hi << 8 | b[i];
    for (int i = 8; i < 16; i++) v.lo = v.lo << 8 | b[i];
    return v;
}
void Store(U128 v, uint8_t b[16])
{
    for (int i = 7; i >= 0; i--) { b[i] = (uint8_t)v.hi; v.hi >>= 8; }
    for (int i = 15; i >= 8; i--) { b[i] = (uint8_t)v.lo; v.lo >>= 8; }
}
U128 Rol(U128 v, unsigned n)
{
    n %= 128;
    if (n >= 64) { const uint64_t t = v.hi; v.hi = v.lo; v.lo = t; n -= 64; }
    if (n == 0) return v;
    return { v.hi << n | v.lo >> (64 - n), v.lo << n | v.hi >> (64 - n) };
}
}   // namespace

void Scramble(const uint8_t x[16], const uint8_t y[16], const uint8_t c[16], uint8_t out[16])
{
    U128 a = Rol(Load(x), 2);
    const U128 b = Load(y), k = Load(c);
    a.hi ^= b.hi;
    a.lo ^= b.lo;
    const uint64_t lo = a.lo + k.lo;   // + C, mod 2^128
    a.hi = a.hi + k.hi + (lo < a.lo ? 1 : 0);
    a.lo = lo;
    Store(Rol(a, 87), out);
    Wipe(&a, sizeof(a));
}
}   // namespace n3ds_crypto
