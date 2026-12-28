/* SPDX-License-Identifier: GPL-3.0-or-later
 * The fast part of tools/check_packages.py, which builds and starts it. Reads files and compares the
 * SHA-256 of the bytes at EVERY offset with a list of known hashes: 16 bytes as they stand, with 2-, 4-
 * and 8-byte words swapped, wholly reversed, and 20, 24 and 32 bytes as they stand.
 *   scan <file of 32-byte hashes> <file>...    prints "<number of the file> <number of the hash>
 *                                              <offset> <form>" for each hit, never the bytes
 *   scan --check                               only checks its own SHA-256
 * Needs a processor with SHA instructions (-msha -msse4.1). */
#include <immintrin.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static const uint32_t K[64] = {
    0x428a2f98,0x71374491,0xb5c0fbcf,0xe9b5dba5,0x3956c25b,0x59f111f1,0x923f82a4,0xab1c5ed5,0xd807aa98,0x12835b01,0x243185be,0x550c7dc3,
    0x72be5d74,0x80deb1fe,0x9bdc06a7,0xc19bf174,0xe49b69c1,0xefbe4786,0x0fc19dc6,0x240ca1cc,0x2de92c6f,0x4a7484aa,0x5cb0a9dc,0x76f988da,
    0x983e5152,0xa831c66d,0xb00327c8,0xbf597fc7,0xc6e00bf3,0xd5a79147,0x06ca6351,0x14292967,0x27b70a85,0x2e1b2138,0x4d2c6dfc,0x53380d13,
    0x650a7354,0x766a0abb,0x81c2c92e,0x92722c85,0xa2bfe8a1,0xa81a664b,0xc24b8b70,0xc76c51a3,0xd192e819,0xd6990624,0xf40e3585,0x106aa070,
    0x19a4c116,0x1e376c08,0x2748774c,0x34b0bcb5,0x391c0cb3,0x4ed8aa4a,0x5b9cca4f,0x682e6ff3,0x748f82ee,0x78a5636f,0x84c87814,0x8cc70208,
    0x90befffa,0xa4506ceb,0xbef9a3f7,0xc67178f2 };

/* one padded block -> the digest */
static void sha256_one(const uint8_t block[64], uint8_t out[32])
{
    const __m128i swap = _mm_set_epi64x(0x0c0d0e0f08090a0bLL, 0x0405060700010203LL);
    const __m128i a0 = _mm_set_epi32(0x6a09e667, (int)0xbb67ae85, 0x510e527f, (int)0x9b05688c);   /* ABEF */
    const __m128i c0 = _mm_set_epi32(0x3c6ef372, (int)0xa54ff53a, 0x1f83d9ab, 0x5be0cd19);        /* CDGH */
    __m128i s0 = a0, s1 = c0, w[4];
    for (int i = 0; i < 4; i++) w[i] = _mm_shuffle_epi8(_mm_loadu_si128((const __m128i*)(block + 16 * i)), swap);
    for (int r = 0; r < 16; r++)
    {
        __m128i m = w[r & 3];
        if (r >= 4)
        {
            m = _mm_sha256msg1_epu32(m, w[(r + 1) & 3]);
            m = _mm_add_epi32(m, _mm_alignr_epi8(w[(r + 3) & 3], w[(r + 2) & 3], 4));
            m = w[r & 3] = _mm_sha256msg2_epu32(m, w[(r + 3) & 3]);
        }
        const __m128i k = _mm_add_epi32(m, _mm_loadu_si128((const __m128i*)(K + 4 * r)));
        s1 = _mm_sha256rnds2_epu32(s1, s0, k);
        s0 = _mm_sha256rnds2_epu32(s0, s1, _mm_shuffle_epi32(k, 0x0E));
    }
    s0 = _mm_add_epi32(s0, a0);
    s1 = _mm_add_epi32(s1, c0);
    uint32_t f[4], g[4];
    _mm_storeu_si128((__m128i*)f, s0);   /* F E B A */
    _mm_storeu_si128((__m128i*)g, s1);   /* H G D C */
    const uint32_t v[8] = { f[3], f[2], g[3], g[2], f[1], f[0], g[1], g[0] };
    for (int i = 0; i < 8; i++) { const uint32_t b = __builtin_bswap32(v[i]); memcpy(out + 4 * i, &b, 4); }
}

static uint8_t* load(const char* name, size_t* size)
{
    FILE* f = fopen(name, "rb");
    if (!f) { fprintf(stderr, "cannot read %s\n", name); exit(2); }
    fseek(f, 0, SEEK_END); *size = (size_t)ftell(f); fseek(f, 0, SEEK_SET);
    uint8_t* d = malloc(*size + 1);
    if (!d || fread(d, 1, *size, f) != *size) { fprintf(stderr, "cannot read %s whole\n", name); exit(2); }
    fclose(f);
    return d;
}

static uint8_t* hashes; static size_t count;
static void look(const uint8_t* p, int n, const char* form, size_t at, int file)
{
    uint8_t b[64] = { 0 }, h[32];
    memcpy(b, p, (size_t)n);
    b[n] = 0x80; b[62] = (uint8_t)(n * 8 >> 8); b[63] = (uint8_t)(n * 8);
    sha256_one(b, h);
    for (size_t i = 0; i < count; i++)
        if (!memcmp(h, hashes + 32 * i, 32)) printf("%d %zu %zu %s\n", file, i, at, form);
}

int main(int argc, char** argv)
{
    if (argc < 2) return 2;
    /* the function itself first: "abc" */
    { uint8_t b[64] = { 'a', 'b', 'c', 0x80 }, h[32]; b[63] = 24; sha256_one(b, h);
      if (h[0] != 0xba || h[1] != 0x78 || h[31] != 0xad) { fprintf(stderr, "SHA-256 is wrong\n"); return 2; } }
    if (!strcmp(argv[1], "--check")) return 0;
    size_t n; hashes = load(argv[1], &n); count = n / 32;
    const __m128i s2 = _mm_setr_epi8(1,0,3,2,5,4,7,6,9,8,11,10,13,12,15,14), s4 = _mm_setr_epi8(3,2,1,0,7,6,5,4,11,10,9,8,15,14,13,12),
                  s8 = _mm_setr_epi8(7,6,5,4,3,2,1,0,15,14,13,12,11,10,9,8), all = _mm_setr_epi8(15,14,13,12,11,10,9,8,7,6,5,4,3,2,1,0);
    for (int a = 2; a < argc; a++)
    {
        size_t size; uint8_t* d = load(argv[a], &size);
        for (size_t i = 0; i + 16 <= size; i++)
        {
            const __m128i v = _mm_loadu_si128((const __m128i*)(d + i));
            /* (sixteen times the same byte is no key: padding, most of it) */
            if (_mm_movemask_epi8(_mm_cmpeq_epi8(v, _mm_set1_epi8((char)d[i]))) == 0xFFFF) continue;
            uint8_t t[16];
            look(d + i, 16, "bytes", i, a - 2);
            _mm_storeu_si128((__m128i*)t, _mm_shuffle_epi8(v, s4)); look(t, 16, "4-byte words swapped", i, a - 2);
            _mm_storeu_si128((__m128i*)t, _mm_shuffle_epi8(v, s8)); look(t, 16, "8-byte words swapped", i, a - 2);
            _mm_storeu_si128((__m128i*)t, _mm_shuffle_epi8(v, s2)); look(t, 16, "2-byte words swapped", i, a - 2);
            _mm_storeu_si128((__m128i*)t, _mm_shuffle_epi8(v, all)); look(t, 16, "reversed", i, a - 2);
            if (i + 20 <= size) look(d + i, 20, "20 bytes", i, a - 2);
            if (i + 24 <= size) look(d + i, 24, "24 bytes", i, a - 2);
            if (i + 32 <= size) look(d + i, 32, "32 bytes", i, a - 2);
        }
        free(d);
    }
    return 0;
}
