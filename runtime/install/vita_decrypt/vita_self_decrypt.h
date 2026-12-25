// SPDX-License-Identifier: GPL-3.0-or-later
// The PlayStation Vita's encrypted programs (SELF files of games) made plain with the player's own values
// (VITA-DESIGN.md 11a). The steps are Vita3K's (vita_self_decrypt.cpp says what was taken and changed); no value
// is in the program: every key comes by name from the player's key file (keys/vita.key) through a VitaKeyGet,
// and the per-game key ("klicensee") from that game's own licence file. Built only with RECOMP_PLAYER_KEYS.
#pragma once
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

// Gives the value of this name and size into out (false: the player's file lacks it, or it has another size;
// the getter notes the name as missing)
struct VitaKeyGet
{
    bool (*get)(void* ctx, const char* name, size_t size, uint8_t* out);
    void* ctx;
};

enum class VitaSelfResult
{
    Ok,          // self now holds the plain program (same layout; its segments marked plain)
    Missing,     // a value the program needs isn't in the key file (noted through the getter)
    WontOpen,    // the values and the licence don't open it: the check after the first step failed
    Damaged,     // the file contradicts itself (offsets, counts, indexes outside it)
    Unsupported, // a kind of program this version doesn't open (system software, another platform)
};
// Decrypts an encrypted SELF in place. klic: the 16-byte key of the game's licence. Every value and every key
// worked out on the way is wiped before this returns; a refused file is left as it was.
VitaSelfResult VitaSelf_Decrypt(std::vector<uint8_t>& self, const uint8_t klic[16], const VitaKeyGet& keys);

// The names and sizes of every value VitaSelf_Decrypt may ask for (no values)
struct VitaKeyName { const char* name; size_t size; };
const VitaKeyName* VitaSelf_KeyNames(size_t* count);

// Test only (tools/vita_key_test): the same steps backwards, to make an encrypted SELF from a plain one with
// MADE-UP values. Not in the program.
#ifdef RECOMP_VITA_KEY_TEST
// spoil: this byte of the 64-byte key block isn't as it must be (its zeros are the check); -1: all are right
bool VitaSelf_TestEncrypt(std::vector<uint8_t>& self, const uint8_t klic[16], const VitaKeyGet& keys,
                          const uint8_t segment_key[16], const uint8_t segment_iv[16], const uint8_t meta_key[16], const uint8_t meta_iv[16],
                          int spoil = -1);
// The ciphers alone, for the standard's published test vectors: 'c' CTR, 'd' CBC decrypt, 'e' CBC encrypt
void VitaSelf_TestCipher(char mode, const uint8_t* key, int bits, const uint8_t iv[16], uint8_t* data, size_t n);
#endif
