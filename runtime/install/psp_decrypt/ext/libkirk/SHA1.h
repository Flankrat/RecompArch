// SPDX-License-Identifier: GPL-3.0-or-later
// RecompArch: written by us in place of libkirk's SHA1.c and SHA1.h. Those carried no licence statement of
// their own (an old public SHA-1 by David Ireland after A.M. Kuchling), so they were left out and the three
// calls the adapted kirk_engine.c and PrxDecrypter.cpp make go to the program's own SHA-1
// (runtime/platform/sha1.h) instead: psp_sha1.cpp.
#pragma once
#ifdef __cplusplus
extern "C" {
#endif
typedef struct { void* impl; } SHA_CTX;   // the platform's hash state, made by SHAInit, freed by SHAFinal
void SHAInit(SHA_CTX* ctx);
void SHAUpdate(SHA_CTX* ctx, const unsigned char* buffer, int count);
void SHAFinal(unsigned char* output, SHA_CTX* ctx);   // 20 bytes; zeros if the hash could not be made
#ifdef __cplusplus
}
#endif
