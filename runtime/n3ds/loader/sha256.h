// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// SHA-256 (FIPS 180-4), fed in pieces: the 3DS's game files carry these hashes of their own parts,
// which tell a whole, readable file from a damaged or encrypted one (n3ds_program.cpp).
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>

namespace n3ds
{
class Sha256
{
public:
    using Digest = std::array<uint8_t, 32>;

    void Add(const void* data, size_t size)
    {
        const uint8_t* from = (const uint8_t*)data;
        m_total += size;
        while (size)
        {
            const size_t take = size < 64 - m_used ? size : 64 - m_used;
            std::memcpy(m_block + m_used, from, take);
            m_used += take;
            from += take;
            size -= take;
            if (m_used == 64)
            {
                Block();
                m_used = 0;
            }
        }
    }
    Digest Finish()
    {
        const uint64_t bits = m_total * 8;
        const uint8_t one = 0x80, zero = 0;
        Add(&one, 1);
        while (m_used != 56) Add(&zero, 1);
        uint8_t length[8];
        for (int i = 0; i < 8; i++) length[i] = (uint8_t)(bits >> (56 - 8 * i));
        Add(length, 8);
        Digest out;
        for (int i = 0; i < 32; i++) out[i] = (uint8_t)(m_h[i / 4] >> (24 - 8 * (i % 4)));
        return out;
    }
    static Digest Of(const void* data, size_t size)
    {
        Sha256 hash;
        hash.Add(data, size);
        return hash.Finish();
    }

private:
    static uint32_t Turn(uint32_t x, int n) { return x >> n | x << (32 - n); }
    void Block()
    {
        static constexpr uint32_t K[64] = {
            0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5,
            0xd807aa98, 0x12835b01, 0x243185be, 0x550c7dc3, 0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174,
            0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc, 0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da,
            0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147, 0x06ca6351, 0x14292967,
            0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13, 0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85,
            0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3, 0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070,
            0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f, 0x682e6ff3,
            0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208, 0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2,
        };
        uint32_t w[64], s[8];
        for (int i = 0; i < 16; i++)
            w[i] = (uint32_t)m_block[4 * i] << 24 | (uint32_t)m_block[4 * i + 1] << 16 | (uint32_t)m_block[4 * i + 2] << 8 |
                   m_block[4 * i + 3];
        for (int i = 16; i < 64; i++)
            w[i] = w[i - 16] + w[i - 7] + (Turn(w[i - 15], 7) ^ Turn(w[i - 15], 18) ^ w[i - 15] >> 3) +
                   (Turn(w[i - 2], 17) ^ Turn(w[i - 2], 19) ^ w[i - 2] >> 10);
        std::memcpy(s, m_h, sizeof s);
        for (int i = 0; i < 64; i++)
        {
            const uint32_t first = s[7] + (Turn(s[4], 6) ^ Turn(s[4], 11) ^ Turn(s[4], 25)) + ((s[4] & s[5]) ^ (~s[4] & s[6])) + K[i] + w[i];
            const uint32_t second = (Turn(s[0], 2) ^ Turn(s[0], 13) ^ Turn(s[0], 22)) + ((s[0] & s[1]) ^ (s[0] & s[2]) ^ (s[1] & s[2]));
            for (int j = 7; j > 0; j--) s[j] = s[j - 1];
            s[4] += first;
            s[0] = first + second;
        }
        for (int i = 0; i < 8; i++) m_h[i] += s[i];
    }

    uint32_t m_h[8] = { 0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a, 0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19 };
    uint8_t m_block[64] = {};
    size_t m_used = 0;
    uint64_t m_total = 0;
};
}   // namespace n3ds
