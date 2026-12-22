// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// Xbox 360 executables (XEX2) as a game's install keeps them: not encrypted. A disc's default.xex
// normally is; the installer stores it decrypted, with the key the player supplies
// (player_key.h), so nothing after the install needs the key: the build kit and the game's
// library (ReXGlue, cores/x360) read only an executable that isn't encrypted. An executable
// that isn't encrypted already is kept as it is and needs no key.
#include "player_key.h"

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

// Whether an executable's first bytes (its whole header) are an XEX2's whose image is encrypted
bool Xex_IsEncrypted(const uint8_t* header, size_t size);
bool Xex_IsEncryptedFile(const std::filesystem::path& file);

// The image decrypted in place and the header marked so (its compression stays as it is).
// False, with error set and data unchanged, when it can't be read with this key.
bool Xex_Decrypt(std::vector<uint8_t>& data, const KeyBytes& key, std::string& error);

// Stores the encrypted executables of an installed Xbox 360 game (default.xex, then every other
// *.xex and *.dll) decrypted, with the given key. Each is written beside the old file and then takes
// its place, so a stopped run leaves a working file. False only when default.xex can't be: another
// module the key doesn't fit is left as it is and named in note. Nothing to do: true.
bool Xex_DecryptInstall(const std::filesystem::path& install, const KeyBytes& key, std::string& error, std::string* note = nullptr);

// Before an installed game is built or played: one installed by an older version still has its
// default.xex encrypted. True when it can be used as it is or was stored decrypted now, with the
// stored key; else error says why not (PlayerKey_IsMissingError: the player is to be asked).
// Any other install (another console's) is true. The answer depends on default.xex alone: a game
// whose program isn't encrypted never asks for a key, even if another module of it is encrypted
// (that one is stored decrypted when a key is there anyway).
bool Xex_PrepareInstall(const std::filesystem::path& install, std::string& error, std::string* note = nullptr);
// What error is then (also the installer's, for a disc)
std::string Xex_KeyNeeded();
