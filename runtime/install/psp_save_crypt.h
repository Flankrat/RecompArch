// SPDX-License-Identifier: GPL-3.0-or-later
// PSP save data with the player's own key file (PSP-KEYS-DESIGN.md, "Encrypted saves"). A PSP game that saves with
// a key of its own gets its data file encrypted and signed, and its PARAM.SFO carries hashes of itself; a real PSP
// and PPSSPP refuse a save whose hashes don't match. This is PPSSPP's save cipher (sceChnnlsv.cpp, SavedataParam's
// four crypto functions) with every built-in value removed: the values come by name (psp_save_*, and the KIRK rows
// psp_kirk_vault_*) from keys/psp.key, are filled in for one call and wiped afterwards.
// Modes (the PSP's own numbers, as the game's SDK version decides them, PPSSPP's DetermineCryptMode):
//   1: no game key; 3 and 5: with the game's 16-byte key. 2, 4 and 6 need the console's own fuse key, which no
//   emulator has (PPSSPP refuses them as well): NeedsConsole.
// Only with RECOMP_PLAYER_KEYS; otherwise every call answers NotSupported.
#pragma once
#include "psp_plain.h"
#include <cstdint>
#include <string>
#include <vector>

enum class PspSaveCrypt { Ok, MissingValues, WrongValues, NeedsConsole, BadInput, NotSupported };

// The values a mode needs, by name (the KIRK rows and psp_save_* values its cipher and MAC use); empty for 2/4/6
std::vector<std::string> PspSave_NeededNames(int mode);

// Encrypts a save's data file: file = 16-byte IV + the data encrypted (same length), hash = the 16-byte hash a real
// PSP keeps for it in PARAM.SFO. gameKey: the game's 16 bytes, or null for mode 1.
PspSaveCrypt PspSave_Encrypt(int mode, const PspBytes& plain, const uint8_t* gameKey, const NamedKeys& keys,
                             PspBytes& file, uint8_t hash[16], std::vector<std::string>& missing);
// Decrypts a save's data file back. With expectedHash (from PARAM.SFO) the hash is checked: a wrong game key, a wrong
// MAC value (the MAC's KIRK row, psp_save_hash*) or a damaged file gives WrongValues and no data. The hash covers the
// encrypted data, so a wrong CIPHER value (its KIRK row, psp_save_key*) can't be caught: the data comes out wrong and
// the game finds it damaged, as on a PSP. Without expectedHash nothing can tell a wrong result.
PspSaveCrypt PspSave_Decrypt(int mode, const PspBytes& file, const uint8_t* gameKey, const uint8_t* expectedHash,
                             const NamedKeys& keys, PspBytes& plain, std::vector<std::string>& missing);
// Writes PARAM.SFO's hashes of itself (the 128 bytes at paramsOffset, inside the SAVEDATA_PARAMS entry) for a save
// written in encryptMode (1, 3 or 5). The whole file is hashed, so call it last, after every other change to the file.
PspSaveCrypt PspSave_UpdateSfoHash(PspBytes& sfo, size_t paramsOffset, int encryptMode, const NamedKeys& keys,
                                   std::vector<std::string>& missing);
// The sentence for the player (no key value, no word on where values come from)
std::string PspSave_Message(PspSaveCrypt result, const std::vector<std::string>& missing);
