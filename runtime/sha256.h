// SPDX-License-Identifier: GPL-3.0-or-later
// SHA-256, for the updater's file checks (ui/updater.cpp), the signed update file
// (update/manifest.cpp, tools/update_sign) and for recognising a game's functions
// (cpu/code_shape.cpp).
#pragma once
#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <string>

// SHA-256 (FIPS 180-4), fed in pieces of any size: Add() as often as needed, then Digest() or
// Hex() once
class Sha256
{
public:
    void Add(const uint8_t* p, size_t n)
    {
        m_length += n;
        while (n > 0)
        {
            // fill the 64-byte block; a full one goes through the compression function
            size_t take = std::min(n, sizeof(m_block) - m_used);
            memcpy(m_block + m_used, p, take);
            m_used += take;
            p += take;
            n -= take;
            if (m_used == sizeof(m_block))
            {
                Compress(m_block);
                m_used = 0;
            }
        }
    }

    // The 32 bytes of the hash
    std::array<uint8_t, 32> Digest()
    {
        // padding (5.1.1): a 1 bit, zeros up to 56 bytes into a block, then the message's
        // length in bits as a big-endian 64-bit number
        uint64_t bits = m_length * 8;
        uint8_t pad[72] = { 0x80 };
        size_t padLen = (m_used < 56 ? 56 : 120) - m_used;
        uint8_t len[8];
        for (int i = 0; i < 8; i++) len[i] = (uint8_t)(bits >> (56 - 8 * i));
        Add(pad, padLen);
        Add(len, 8);
        std::array<uint8_t, 32> out;
        for (size_t i = 0; i < out.size(); i++) out[i] = (uint8_t)(m_h[i / 4] >> (24 - 8 * (i % 4)));
        return out;
    }

    // The hash as 64 hexadecimal digits
    std::string Hex()
    {
        static const char* const kDigits = "0123456789abcdef";
        std::string out;
        for (uint8_t b : Digest())
        {
            out += kDigits[b >> 4];
            out += kDigits[b & 0xF];
        }
        return out;
    }

private:
    static uint32_t Rotr(uint32_t x, int n) { return (x >> n) | (x << (32 - n)); }

    // one 512-bit block (6.2.2)
    void Compress(const uint8_t* block)
    {
        // the 64 constants: the first 32 bits of the fractional parts of the cube roots of the
        // first 64 primes (4.2.2)
        static const uint32_t kK[64] = {
            0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5,
            0xd807aa98, 0x12835b01, 0x243185be, 0x550c7dc3, 0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174,
            0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc, 0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da,
            0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147, 0x06ca6351, 0x14292967,
            0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13, 0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85,
            0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3, 0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070,
            0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f, 0x682e6ff3,
            0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208, 0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2,
        };
        // the message schedule
        uint32_t w[64];
        for (int t = 0; t < 16; t++)
            w[t] = (uint32_t)block[4 * t] << 24 | (uint32_t)block[4 * t + 1] << 16 | (uint32_t)block[4 * t + 2] << 8 |
                   (uint32_t)block[4 * t + 3];
        for (int t = 16; t < 64; t++)
        {
            uint32_t s0 = Rotr(w[t - 15], 7) ^ Rotr(w[t - 15], 18) ^ (w[t - 15] >> 3);
            uint32_t s1 = Rotr(w[t - 2], 17) ^ Rotr(w[t - 2], 19) ^ (w[t - 2] >> 10);
            w[t] = s1 + w[t - 7] + s0 + w[t - 16];
        }
        uint32_t a = m_h[0], b = m_h[1], c = m_h[2], d = m_h[3], e = m_h[4], f = m_h[5], g = m_h[6], h = m_h[7];
        for (int t = 0; t < 64; t++)
        {
            uint32_t sum1 = Rotr(e, 6) ^ Rotr(e, 11) ^ Rotr(e, 25);
            uint32_t ch = (e & f) ^ (~e & g);
            uint32_t t1 = h + sum1 + ch + kK[t] + w[t];
            uint32_t sum0 = Rotr(a, 2) ^ Rotr(a, 13) ^ Rotr(a, 22);
            uint32_t maj = (a & b) ^ (a & c) ^ (b & c);
            uint32_t t2 = sum0 + maj;
            h = g;
            g = f;
            f = e;
            e = d + t1;
            d = c;
            c = b;
            b = a;
            a = t1 + t2;
        }
        m_h[0] += a;
        m_h[1] += b;
        m_h[2] += c;
        m_h[3] += d;
        m_h[4] += e;
        m_h[5] += f;
        m_h[6] += g;
        m_h[7] += h;
    }

    // the initial hash value (5.3.3)
    uint32_t m_h[8] = { 0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a, 0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19 };
    uint8_t m_block[64] = {};
    size_t m_used = 0;       // bytes waiting in m_block
    uint64_t m_length = 0;   // message bytes so far
};
