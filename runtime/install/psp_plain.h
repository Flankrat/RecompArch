// SPDX-License-Identifier: GPL-3.0-or-later
// The PSP's encrypted programs at install (PSP-KEYS-DESIGN.md): three ways to a plain program, tried in this order:
//   1. a plain BOOT.BIN on the disc (owner, Dec 23: used when it is there; it unlocks nothing)
//   2. the player's own decrypted copy (P9a), checked against the disc's header: no key, no decryption
//   3. the player's key file (P9b): PPSSPP's decryption with every built-in key removed (runtime/install/psp_decrypt/);
//      the values come from the player's file by name, and the game itself is the check
// 1, 2 and "is it encrypted" work in every build; 3 only with RECOMP_PLAYER_KEYS.
#pragma once
#ifndef RECOMP_PLAYER_KEYS
#define RECOMP_PLAYER_KEYS 1   // CMake sets it; on by default as in player_key.h
#endif
#include "player_key_named.h"
#include <cstdint>
#include <string>
#include <vector>

using PspBytes = std::vector<uint8_t>;

// "~PSP" at the start: an encrypted program (from the header alone)
bool PspPlain_IsEncrypted(const PspBytes& file);
// A plain PSP program: an ELF file
bool PspPlain_IsPlainElf(const PspBytes& file);
// The module name (offset 0x0A, 28 bytes) and the plain length (0x28) the encrypted file's open header states
std::string PspPlain_HeaderModuleName(const PspBytes& encrypted);
uint32_t PspPlain_HeaderPlainSize(const PspBytes& encrypted);

// 1. A disc's BOOT.BIN, if it is a plain program (on many discs it is only zeros)
bool PspPlain_UsableBootBin(const PspBytes& bootbin);

// 2. The player's decrypted copy against the disc's encrypted program
enum class PspCopyCheck { Ok, OtherSize, StillEncrypted, NotAProgram, OtherGame };
PspCopyCheck PspPlain_CheckCopy(const PspBytes& encrypted, const PspBytes& copy);
// The sentence for the window (PSP-KEYS-DESIGN.md section 3)
std::string PspPlain_CopyMessage(PspCopyCheck result, const PspBytes& encrypted);

// 3. Decrypts with the player's values. Ok: plain holds the program, checked (an ELF of the length the header states).
enum class PspDecrypt { Ok, MissingValues, WrongValues, NotSupported };
PspDecrypt PspPlain_Decrypt(const PspBytes& encrypted, const NamedKeys& keys, PspBytes& plain, std::vector<std::string>& missing);
// "This game needs values that aren't in your key file: a, b." / "These values don't open this game: ..."
std::string PspPlain_DecryptMessage(PspDecrypt result, const std::vector<std::string>& missing);
// Every name the decryption knows, for the setup screen and the tests (no values)
std::vector<std::pair<std::string, size_t>> PspPlain_KeyNames();
