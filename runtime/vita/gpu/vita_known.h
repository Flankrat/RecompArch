// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// Finished shader files that are known by their sum, with our own version of each (vita_known.cpp)
#include <cstdint>
#include <span>

namespace vita
{
struct KnownShader
{
    uint32_t length;            // of the file, and its FNV-1a sum of 64 bits
    uint64_t sum;
    bool fragment;
    uint32_t inputs;            // a vertex program's attributes: number i begins at register 4 * i and is what our version has at location i
    uint32_t textures;          // a bit for each texture it samples
    uint32_t gives, takes;      // what goes from the vertex to the fragment program: 1 a color, 2 a place in a texture
    std::span<const uint32_t> spirv;
};
// Null: not one of them
const KnownShader* FindKnownShader(std::span<const uint8_t> file);
// vita2d's pair that puts a texture on the screen as it is: the renderer lays out a picture with it, too
const KnownShader& PlainTexture(bool fragment);
// For tests (tools/vita_test/vita_known.cpp): all of them, and who is asked first, so that a made-up file can stand for one of them
std::span<const KnownShader> KnownShaders();
extern const KnownShader* (*KnownForTest)(std::span<const uint8_t> file);
}   // namespace vita
