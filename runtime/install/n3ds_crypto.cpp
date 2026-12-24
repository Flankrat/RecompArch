// SPDX-License-Identifier: GPL-3.0-or-later
// CTR and CBC (NIST SP 800-38A) and the 3DS key scrambler's formula (n3ds_crypto.h), written by us. The AES block itself is
// libkirk's public-domain Rijndael, the one copy the PSP's and the Vita's decryption use too (CMake: recomp_aes).
#include "n3ds_crypto.h"

#include <cstring>
#include <new>

extern "C" {
#include "psp_decrypt/ext/libkirk/AES.h"
}

namespace n3ds_crypto
{
void Wipe(void* p, size_t size)
{
    volatile uint8_t* b = (volatile uint8_t*)p;
    while (size--) *b++ = 0;
}

static_assert(sizeof(rijndael_ctx) <= Aes128::kContextSize && alignof(rijndael_ctx) <= 8, "room for the key schedule");
static rijndael_ctx* Context(unsigned char* at) { return std::launder(reinterpret_cast<rijndael_ctx*>(at)); }

Aes128::Aes128(const uint8_t key[16]) { rijndael_set_key(new (m_context) rijndael_ctx, key, 128); }
Aes128::~Aes128() { Wipe(m_context, sizeof(m_context)); }
void Aes128::Encrypt(const uint8_t in[16], uint8_t out[16]) const { rijndael_encrypt(Context(m_context), in, out); }
void Aes128::Decrypt(const uint8_t in[16], uint8_t out[16]) const { rijndael_decrypt(Context(m_context), in, out); }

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
    AddCounter(ctr, offset / 16, c);
    size_t skip = (size_t)(offset % 16);
    while (size)
    {
        aes.Encrypt(c, stream);
        const size_t take = size < 16 - skip ? size : 16 - skip;
        if (take == 16)   // (nearly all of a game: two 8-byte steps)
        {
            uint64_t d[2], s[2];
            std::memcpy(d, data, 16);
            std::memcpy(s, stream, 16);
            d[0] ^= s[0];
            d[1] ^= s[1];
            std::memcpy(data, d, 16);
        }
        else
            for (size_t i = 0; i < take; i++) data[i] ^= stream[skip + i];
        data += take;
        size -= take;
        skip = 0;
        for (int i = 15; i >= 0 && ++c[i] == 0; i--) {}   // the next counter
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
