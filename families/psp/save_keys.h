// SPDX-License-Identifier: GPL-3.0-or-later
// save_keys.h: the PSP family's encrypted saves with the player's own key file (PSP-KEYS-DESIGN.md, "Encrypted saves").
// A PSP game that saves "securely" gets its data file encrypted and signed and its PARAM.SFO hashed, so that a real
// PSP and PPSSPP accept the save. PPSSPP's SavedataParam calls the four functions below in place of its own
// EncryptData / DecryptData / UpdateHash (tools/psp/ppsspp_cuts.py); they hand the work to runtime/install/
// psp_save_crypt.h (PPSSPP's save cipher with every built-in value removed).
// The key file is read again at EVERY call (owner, Dec 23: "read the key file at run time, at each save/load, like
// PPSSPP"): only the save values (psp_save_*, psp_kirk_vault_*) are taken from it, filled in for that one call and
// wiped afterwards. No key file, a build without RECOMP_PLAYER_KEYS, or values missing: the functions fail as
// PPSSPP's do without keys, so saves stay plain (as before) and an encrypted save is read as it is; the player is
// told once on standard error which values are missing. No PPSSPP in here.
#pragma once
#include <cstdint>
#include <string>

namespace psp_save_keys {

// The key file to read (keys/psp.key, UTF-8), or "" for none. psp_base_start sets it from PspBaseGame::key_file
void set_file(const std::string& path);
// Whether saves are encrypted at all: a build with RECOMP_PLAYER_KEYS and a key file that exists. (PPSSPP's
// g_Config.bEncryptSave; with no key file the game's saves are written plain, as before)
bool on();

// PPSSPP's SavedataParam::EncryptData, in place: data holds *dataLen bytes and has room for *alignedLen + 16; after
// it, the 16-byte IV and the encrypted data, both lengths grown by 16, hash = the 16 bytes for PARAM.SFO's file list.
// 0: done. Not 0: nothing usable (data and hash as PPSSPP leaves them then; the caller writes the save plain)
int encrypt(unsigned mode, uint8_t* data, int* dataLen, int* alignedLen, uint8_t* hash, const uint8_t* gameKey);
// PPSSPP's SavedataParam::DecryptData, in place: data holds *dataLen bytes (padded with zeros to *alignedLen); after
// it, the plain data at the start, both lengths 16 smaller. expectedHash (may be null): PARAM.SFO's hash for the file.
// 0: done. Not 0: data untouched
int decrypt(unsigned mode, uint8_t* data, int* dataLen, int* alignedLen, const uint8_t* gameKey, const uint8_t* expectedHash);
// PPSSPP's SavedataParam::UpdateHash: PARAM.SFO's hashes of itself into the 128 bytes at paramsOffset. 0: done.
// Not 0: the file is untouched (its SAVEDATA_PARAMS stay as they were: zeros, so the save counts as plain)
int update_hash(uint8_t* sfo, int sfoSize, int paramsOffset, int mode);

// For the tests: the last sentence told to the player ("" if none)
std::string last_message();

}  // namespace psp_save_keys
