// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
// The Wii common key, which the player supplies. RecompArch ships no console keys: Wii discs
// are encrypted with title keys that are themselves encrypted with the Wii's common key, so
// installing an encrypted Wii disc image needs it. GameCube discs need none.
//
// The player picks a key file (16 bytes) or types the key (32 hex digits) in the launcher. It
// is checked against a SHA-256 of the right key (a one-way hash: the key itself isn't in the
// program) and kept in the program's folder, keys/wii_common.key, outside any source tree.
// The disc reader (nod, a build without built-in keys) gets it before every disc is opened.
#include <cstdint>
#include <filesystem>
#include <string>

// A key from what the player gave: a file's 16 bytes, or 32 hex digits (spaces, dashes and a
// 0x prefix are ignored). False if it is neither.
bool WiiKey_Parse(const std::string& text, uint8_t out[16]);
bool WiiKey_ParseFile(const std::filesystem::path& file, uint8_t out[16]);
// Whether it is the Wii common key (its SHA-256 matches)
bool WiiKey_Check(const uint8_t key[16]);
// The stored key: keys/wii_common.key next to the program
std::filesystem::path WiiKey_Path();
bool WiiKey_Have();
// Stores a checked key and hands it to the disc reader (false: not the key, or not written)
bool WiiKey_Save(const uint8_t key[16], std::string& error);
// Hands the stored key (if any) to the disc reader; called before a disc image is opened
void WiiKey_Apply();
// Whether a disc reader error means the Wii common key is missing
bool WiiKey_IsMissingError(const std::string& error);
