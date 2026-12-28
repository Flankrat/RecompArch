// SPDX-License-Identifier: GPL-3.0-or-later
// AES-128 (FIPS-197) and SHA-1 (FIPS 180-4) for the Wii U's install step (wiiu_plain.h). Our own code, written from
// the two standards; the S-box is computed at start, so the file holds no table of constants that could be anything
// else. Only built with RECOMP_PLAYER_KEYS (CMakeLists.txt). Key schedules are wiped when they go out of scope.
#pragma once
#include <cstddef>
#include <cstdint>

namespace wiiu_crypto
{
// One AES-128 key, expanded. Encrypt is used only by the test program's own encrypter (its made-up titles).
class Aes128
{
public:
    explicit Aes128(const uint8_t key[16]);
    ~Aes128();
    Aes128(const Aes128&) = delete;
    Aes128& operator=(const Aes128&) = delete;
    void EncryptBlock(const uint8_t in[16], uint8_t out[16]) const;
    void DecryptBlock(const uint8_t in[16], uint8_t out[16]) const;
    // CBC over whole 16-byte blocks; iv is updated to the last ciphertext block, so calls can be chained.
    // in and out may be the same buffer. size must be a multiple of 16 (the rest is left as it is).
    void CbcDecrypt(uint8_t iv[16], const uint8_t* in, uint8_t* out, size_t size) const;
    void CbcEncrypt(uint8_t iv[16], const uint8_t* in, uint8_t* out, size_t size) const;

private:
    uint8_t m_round[11][16];
};

// SHA-1, fed in pieces
class Sha1
{
public:
    Sha1();
    ~Sha1();
    void Update(const void* data, size_t size);
    void Final(uint8_t out[20]);   // the object can't be fed after this
    static void Of(const void* data, size_t size, uint8_t out[20]);

private:
    void Block(const uint8_t* p);
    uint32_t m_h[5];
    uint8_t m_buf[64];
    size_t m_used = 0;
    uint64_t m_total = 0;
};

// Overwrites memory that held a key or a decrypted key (not optimised away)
void Wipe(void* p, size_t size);
}   // namespace wiiu_crypto
