// SPDX-License-Identifier: GPL-2.0-only
#pragma once
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <vector>

// Prepares the image codecs. Image_LoadPNG and Image_SavePNG fail until this has run.
void Image_Init();
// Reads a PNG file into RGBA8 pixels, rows top to bottom.
bool Image_LoadPNG(const std::filesystem::path& path, uint32_t& width, uint32_t& height, std::vector<uint8_t>& rgba);
// Writes width*height RGBA8 pixels as a PNG file.
bool Image_SavePNG(const std::filesystem::path& path, uint32_t width, uint32_t height, const uint32_t* rgba);
// Decodes a PNG or JPEG held in memory (Windows may take more formats) into RGBA8. Anything larger
// than 4096 pixels in either direction is refused before pixel memory is allocated; bad data or a
// missing system library gives false. Safe to call from any thread, no Image_Init needed.
bool Image_Decode(const void* data, size_t size, uint32_t& width, uint32_t& height, std::vector<uint8_t>& rgba);
