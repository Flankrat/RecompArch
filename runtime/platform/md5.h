// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
// MD5, to check mod downloads against GameBanana's checksums and to make the keys of the
// emulated USB figures (Windows: CNG; Linux and Android: L. Peter Deutsch's md5.c from rcheevos).
#include <cstddef>
#include <cstdint>
#include <filesystem>

// Digest of a block held in memory (length bytes from source); gives false if hashing is unavailable.
bool Md5_Hash(const void* source, size_t length, uint8_t fingerprint[16]);
// Digest of a whole file read from disk; gives false if it will not open or reading it fails partway.
bool Md5_File(const std::filesystem::path& location, uint8_t fingerprint[16]);
