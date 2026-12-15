// SPDX-License-Identifier: GPL-2.0-only
#pragma once
// MD5, to check mod downloads against GameBanana's checksums and to make the keys of the
// emulated USB figures (Windows: CNG; Linux and Android: L. Peter Deutsch's md5.c from rcheevos).
#include <cstddef>
#include <cstdint>
#include <filesystem>

// The MD5 of a whole file; false if it can't be opened or read.
bool Md5_File(const std::filesystem::path& file, uint8_t out[16]);
// The MD5 of a block of memory; false if the hash can't be made.
bool Md5_Hash(const void* data, size_t len, uint8_t out[16]);
