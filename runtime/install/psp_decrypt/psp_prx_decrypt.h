// SPDX-License-Identifier: GPL-3.0-or-later
// RecompArch: what the adapted Core/ELF/PrxDecrypter.cpp needs from PPSSPP, written by us (PPSSPP's own
// PrxDecrypter.h and Common/ are not used): the integer types, its logging (dropped) and the size of the
// encrypted file's header.
#pragma once
#include <stdint.h>
#include <string.h>
typedef uint8_t u8; typedef uint16_t u16; typedef uint32_t u32; typedef uint64_t u64;
typedef int8_t s8; typedef int16_t s16; typedef int32_t s32;
#if defined(__BYTE_ORDER__) && __BYTE_ORDER__ != __ORDER_LITTLE_ENDIAN__
#error "PSP decryption: little-endian machines only"
#endif
typedef uint32_t u32_le; typedef int32_t s32_le; typedef uint16_t u16_le;   // every machine RecompArch runs on is little-endian
#define INFO_LOG(...) ((void)0)
#define WARN_LOG(...) ((void)0)
#define ERROR_LOG(...) ((void)0)
#define DEBUG_LOG(...) ((void)0)
#define RECOMP_PSP_HEADER_SIZE 0x150   // the "~PSP" header in front of an encrypted program
// Decrypts an encrypted PSP program (inbuf, size bytes) into outbuf, which holds outsize bytes (at least size; the
// decryption works in outbuf and may read up to 15 bytes past size, so give it zeroed room); the plain length, or a
// negative number. Every key-file value it used is wiped from its own state before it returns.
int pspDecryptPRX(const u8 *inbuf, u8 *outbuf, u32 size, u32 outsize, const u8 *seed = nullptr);
// For the tests: the tag of entry i of table 1 or 2 (0 past the end), and the buffer of that entry's own value
u32 psp_prx_test_tag(int table, int i);
const void* psp_prx_test_tag_key(int table, int i);
int psp_prx_test_tag_code(int table, int i);
