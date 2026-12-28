// SPDX-License-Identifier: GPL-3.0-or-later
// dc_file.h: a program file (homebrew: an ELF file, or the plain image of memory) as what the console starts.
#pragma once
#include <cstdint>
#include <string>
#include <vector>

constexpr uint32_t DC_PROGRAM_AT = 0x8C010000;      // where a console puts a disc's program, and starts it

// The plain image from DC_PROGRAM_AT on: an ELF's bytes in their places (gaps are zero), any other file as it is.
// False: `why` is a sentence for the player. tools/dreamcast/program.py's image_of does the same for the build.
bool DcFile_Image(const std::vector<uint8_t>& file, std::vector<uint8_t>& image, std::string& why);
