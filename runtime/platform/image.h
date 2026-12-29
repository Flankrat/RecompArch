// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <vector>

// -- Pictures already in memory --
// Turns PNG or JPEG bytes (Windows may take further formats) into RGBA, 8 bits per channel. Sides above
// 4096 pixels are turned down before any pixel buffer is made; damaged bytes (Windows and macOS may
// show the part that can be read) or an absent system library give false. Safe from any thread and independent of Image_Init.
bool Image_Decode(const void* encoded, size_t encodedSize, uint32_t& columns, uint32_t& rows,
                  std::vector<uint8_t>& rgbaBytes);

// -- PNG files on disk --
// Readies the codecs; the two file calls below report failure until this has run.
void Image_Init();
// Encodes columns x rows 32-bit pixels into a PNG file (each pixel's bytes in memory: R, G, B, A).
bool Image_SavePNG(const std::filesystem::path& destinationFile, uint32_t columns, uint32_t rows,
                   const uint32_t* colorWords);
// Reads a PNG file as RGBA, 8 bits per channel, topmost row first.
bool Image_LoadPNG(const std::filesystem::path& sourceFile, uint32_t& columns, uint32_t& rows,
                   std::vector<uint8_t>& rgbaBytes);
