// SPDX-License-Identifier: GPL-3.0-or-later
// SHA-1 for the Sha1 class and Sha1_Hash (sha1.h). Incorporates Steve Reid's public-domain
// "SHA-1 in C" (public domain code can be relicensed; this file is GPL-2.0-or-later).
//
// Source: https://github.com/clibs/sha1, sha1.c at commit d65181228274bca116b64bc740d371214abfe124
// ("Drop stdio.h include (#15)"). Original notice, kept as the source has it:
//
//     SHA-1 in C
//     By Steve Reid <steve@edmweb.com>
//     100% Public Domain
//
// Altered from that file (marked as such): the block function, init, update and final are
// Reid's, in C++ and inside this file's own namespace, with these changes:
//  - the byte-order test uses the compiler's __BYTE_ORDER__ in place of the source's
//    BYTE_ORDER/LITTLE_ENDIAN macros, and his runtime endian fallback is dropped;
//  - the variable and block wipe at the end of the transform is dropped;
//  - SHA1_CTX is defined in this file, not taken from his sha1.h;
//  - the SHA1() convenience function and the unused non-"hands off" (no copy) path are left out;
//  - SHA1Update keeps his 32-bit length; the Sha1 class feeds it in pieces.
// The Sha1 class and Sha1_Hash around it are RecompArch's and keep the interface the installer
// and mod code call.
#include "../sha1.h"

#include <algorithm>
#include <cstring>

namespace
{
// Reid's context: the five state words, the message length in bits (low word first) and
// the block being filled.
struct SHA1_CTX
{
    uint32_t state[5];
    uint32_t count[2];
    unsigned char buffer[64];
};

#define rol(value, bits) (((value) << (bits)) | ((value) >> (32 - (bits))))

// blk0() and blk() perform the initial expand (Reid: the idea is from SSLeay).
#define blk0_le(i) (block->l[i] = (rol(block->l[i], 24) & 0xFF00FF00) | (rol(block->l[i], 8) & 0x00FF00FF))
#define blk0_be(i) block->l[i]
#if defined(__BYTE_ORDER__) && __BYTE_ORDER__ == __ORDER_BIG_ENDIAN__
#define blk0(i) blk0_be(i)
#else
// (every platform this builds for is little-endian; MSVC defines no __BYTE_ORDER__)
#define blk0(i) blk0_le(i)
#endif

#define blk(i) (block->l[i & 15] = rol(block->l[(i + 13) & 15] ^ block->l[(i + 8) & 15] ^ block->l[(i + 2) & 15] ^ block->l[i & 15], 1))

// (R0+R1), R2, R3, R4 are the different operations used in SHA-1
#define R0(v, w, x, y, z, i) z += ((w & (x ^ y)) ^ y) + blk0(i) + 0x5A827999 + rol(v, 5); w = rol(w, 30);
#define R1(v, w, x, y, z, i) z += ((w & (x ^ y)) ^ y) + blk(i) + 0x5A827999 + rol(v, 5); w = rol(w, 30);
#define R2(v, w, x, y, z, i) z += (w ^ x ^ y) + blk(i) + 0x6ED9EBA1 + rol(v, 5); w = rol(w, 30);
#define R3(v, w, x, y, z, i) z += (((w | x) & y) | (w & x)) + blk(i) + 0x8F1BBCDC + rol(v, 5); w = rol(w, 30);
#define R4(v, w, x, y, z, i) z += (w ^ x ^ y) + blk(i) + 0xCA62C1D6 + rol(v, 5); w = rol(w, 30);

// Hash a single 512-bit block. This is the core of the algorithm (Reid's SHA1Transform).
void SHA1Transform(uint32_t state[5], const unsigned char buffer[64])
{
    uint32_t a, b, c, d, e;

    union CHAR64LONG16
    {
        unsigned char c[64];
        uint32_t l[16];
    };
    CHAR64LONG16 block[1];   // a copy of the input (Reid's SHA1HANDSOFF), as an array to act as a pointer
    memcpy(block, buffer, 64);

    // Copy state[] to working vars
    a = state[0];
    b = state[1];
    c = state[2];
    d = state[3];
    e = state[4];
    // 4 rounds of 20 operations each. Loop unrolled.
    R0(a, b, c, d, e, 0);
    R0(e, a, b, c, d, 1);
    R0(d, e, a, b, c, 2);
    R0(c, d, e, a, b, 3);
    R0(b, c, d, e, a, 4);
    R0(a, b, c, d, e, 5);
    R0(e, a, b, c, d, 6);
    R0(d, e, a, b, c, 7);
    R0(c, d, e, a, b, 8);
    R0(b, c, d, e, a, 9);
    R0(a, b, c, d, e, 10);
    R0(e, a, b, c, d, 11);
    R0(d, e, a, b, c, 12);
    R0(c, d, e, a, b, 13);
    R0(b, c, d, e, a, 14);
    R0(a, b, c, d, e, 15);
    R1(e, a, b, c, d, 16);
    R1(d, e, a, b, c, 17);
    R1(c, d, e, a, b, 18);
    R1(b, c, d, e, a, 19);
    R2(a, b, c, d, e, 20);
    R2(e, a, b, c, d, 21);
    R2(d, e, a, b, c, 22);
    R2(c, d, e, a, b, 23);
    R2(b, c, d, e, a, 24);
    R2(a, b, c, d, e, 25);
    R2(e, a, b, c, d, 26);
    R2(d, e, a, b, c, 27);
    R2(c, d, e, a, b, 28);
    R2(b, c, d, e, a, 29);
    R2(a, b, c, d, e, 30);
    R2(e, a, b, c, d, 31);
    R2(d, e, a, b, c, 32);
    R2(c, d, e, a, b, 33);
    R2(b, c, d, e, a, 34);
    R2(a, b, c, d, e, 35);
    R2(e, a, b, c, d, 36);
    R2(d, e, a, b, c, 37);
    R2(c, d, e, a, b, 38);
    R2(b, c, d, e, a, 39);
    R3(a, b, c, d, e, 40);
    R3(e, a, b, c, d, 41);
    R3(d, e, a, b, c, 42);
    R3(c, d, e, a, b, 43);
    R3(b, c, d, e, a, 44);
    R3(a, b, c, d, e, 45);
    R3(e, a, b, c, d, 46);
    R3(d, e, a, b, c, 47);
    R3(c, d, e, a, b, 48);
    R3(b, c, d, e, a, 49);
    R3(a, b, c, d, e, 50);
    R3(e, a, b, c, d, 51);
    R3(d, e, a, b, c, 52);
    R3(c, d, e, a, b, 53);
    R3(b, c, d, e, a, 54);
    R3(a, b, c, d, e, 55);
    R3(e, a, b, c, d, 56);
    R3(d, e, a, b, c, 57);
    R3(c, d, e, a, b, 58);
    R3(b, c, d, e, a, 59);
    R4(a, b, c, d, e, 60);
    R4(e, a, b, c, d, 61);
    R4(d, e, a, b, c, 62);
    R4(c, d, e, a, b, 63);
    R4(b, c, d, e, a, 64);
    R4(a, b, c, d, e, 65);
    R4(e, a, b, c, d, 66);
    R4(d, e, a, b, c, 67);
    R4(c, d, e, a, b, 68);
    R4(b, c, d, e, a, 69);
    R4(a, b, c, d, e, 70);
    R4(e, a, b, c, d, 71);
    R4(d, e, a, b, c, 72);
    R4(c, d, e, a, b, 73);
    R4(b, c, d, e, a, 74);
    R4(a, b, c, d, e, 75);
    R4(e, a, b, c, d, 76);
    R4(d, e, a, b, c, 77);
    R4(c, d, e, a, b, 78);
    R4(b, c, d, e, a, 79);
    // Add the working vars back into state[]
    state[0] += a;
    state[1] += b;
    state[2] += c;
    state[3] += d;
    state[4] += e;
}

// Start a new hash: the SHA-1 initialization constants.
void SHA1Init(SHA1_CTX* context)
{
    context->state[0] = 0x67452301;
    context->state[1] = 0xEFCDAB89;
    context->state[2] = 0x98BADCFE;
    context->state[3] = 0x10325476;
    context->state[4] = 0xC3D2E1F0;
    context->count[0] = context->count[1] = 0;
}

// Run data through the hash (Reid's SHA1Update: len is 32 bits).
void SHA1Update(SHA1_CTX* context, const unsigned char* data, uint32_t len)
{
    uint32_t i;
    uint32_t j;

    j = context->count[0];
    if ((context->count[0] += len << 3) < j) context->count[1]++;
    context->count[1] += (len >> 29);
    j = (j >> 3) & 63;
    if ((j + len) > 63)
    {
        memcpy(&context->buffer[j], data, (i = 64 - j));
        SHA1Transform(context->state, context->buffer);
        for (; i + 63 < len; i += 64) SHA1Transform(context->state, &data[i]);
        j = 0;
    }
    else
        i = 0;
    memcpy(&context->buffer[j], &data[i], len - i);
}

// Add padding and return the message digest.
void SHA1Final(unsigned char digest[20], SHA1_CTX* context)
{
    unsigned i;
    unsigned char finalcount[8];
    unsigned char c;

    for (i = 0; i < 8; i++)
        finalcount[i] = (unsigned char)((context->count[(i >= 4 ? 0 : 1)] >> ((3 - (i & 3)) * 8)) & 255);   // endian independent
    c = 0200;
    SHA1Update(context, &c, 1);
    while ((context->count[0] & 504) != 448)
    {
        c = 0000;
        SHA1Update(context, &c, 1);
    }
    SHA1Update(context, finalcount, 8);   // should cause a SHA1Transform()
    for (i = 0; i < 20; i++) digest[i] = (unsigned char)((context->state[i >> 2] >> ((3 - (i & 3)) * 8)) & 255);
    // Wipe variables
    memset(context, '\0', sizeof(*context));
    memset(&finalcount, '\0', sizeof(finalcount));
}
}   // namespace

// ======== RecompArch: the Sha1 class and Sha1_Hash, built on Reid's functions above ========

Sha1::Sha1()
{
    SHA1_CTX* context = new SHA1_CTX;
    SHA1Init(context);
    impl = context;
}

Sha1::~Sha1() { delete static_cast<SHA1_CTX*>(impl); }

void Sha1::Update(const void* source, size_t length)
{
    // SHA1Update keeps the bit count of one call in 32 bits, so no single call gets more than 2^29 bytes.
    constexpr size_t largestPiece = size_t{ 1 } << 29;
    SHA1_CTX* context = static_cast<SHA1_CTX*>(impl);
    const unsigned char* cursor = static_cast<const unsigned char*>(source);
    for (size_t remaining = length; remaining != 0;)
    {
        const size_t piece = std::min(remaining, largestPiece);
        SHA1Update(context, cursor, static_cast<uint32_t>(piece));
        cursor += piece;
        remaining -= piece;
    }
}

void Sha1::Final(uint8_t fingerprint[20]) { SHA1Final(fingerprint, static_cast<SHA1_CTX*>(impl)); }

bool Sha1_Hash(const void* source, size_t length, uint8_t fingerprint[20])
{
    Sha1 hasher;
    hasher.Update(source, length);
    hasher.Final(fingerprint);
    return true;
}
