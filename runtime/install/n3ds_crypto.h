// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// The building blocks of the 3DS key module (n3ds_plain.h), holding no value:
//   AES-128 (libkirk's public-domain Rijndael, shared with the PSP and the Vita), its CTR and CBC modes (NIST SP 800-38A),
//   the 3DS's key scrambler: normal key = ((key X <<< 2) ^ key Y) + C, then <<< 87, all three 128-bit big-endian
//   numbers (the formula as public pages describe the console's key slots; X, Y and C come from the player's file).
// Only built with RECOMP_PLAYER_KEYS (CMake leaves the file out otherwise).
#include <cstddef>
#include <cstdint>

namespace n3ds_crypto
{
// Overwrites memory that held a key (volatile: the compiler may not drop it)
void Wipe(void* p, size_t size);

class Aes128
{
public:
    static constexpr size_t kContextSize = 512;
    explicit Aes128(const uint8_t key[16]);
    ~Aes128();   // wipes the round keys
    Aes128(const Aes128&) = delete;
    Aes128& operator=(const Aes128&) = delete;
    void Encrypt(const uint8_t in[16], uint8_t out[16]) const;
    void Decrypt(const uint8_t in[16], uint8_t out[16]) const;

private:
    alignas(8) mutable unsigned char m_context[kContextSize];   // a rijndael_ctx (that header stays in the .cpp; it only reads it)
};

// CTR: XORs data with the key stream that starts at byte `offset` of the stream whose first counter is ctr (a 128-bit
// big-endian number, one more per 16 bytes, wrapping at 2^128). The same call encrypts and decrypts.
void CtrXor(const Aes128& aes, const uint8_t ctr[16], uint64_t offset, uint8_t* data, size_t size);
// CBC in place, size a multiple of 16 (false and nothing changed otherwise). iv: the block before the data; afterwards
// the last cipher block, so that a long run can be done in pieces.
bool CbcDecrypt(const Aes128& aes, uint8_t iv[16], uint8_t* data, size_t size);
bool CbcEncrypt(const Aes128& aes, uint8_t iv[16], uint8_t* data, size_t size);   // (the tests make files with it)

// The key scrambler (see the top of the file)
void Scramble(const uint8_t x[16], const uint8_t y[16], const uint8_t c[16], uint8_t out[16]);
}   // namespace n3ds_crypto
