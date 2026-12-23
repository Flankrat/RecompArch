// SPDX-License-Identifier: GPL-3.0-or-later
// rsx_inside.h: what the files of the PlayStation 3's graphics processor share. See rsx.h.
#pragma once

#include "rsx.h"

#include "../lv2/lv2.h"

#include <array>
#include <cstdint>
#include <vector>

namespace ps3::rsx
{
uint32_t Reg(uint32_t unit, uint32_t method); // a register's value
void Missing(const char* what);               // tells once that something isn't there yet
bool TooMuch(uint64_t width, uint64_t height);
struct Area
{
    uint32_t left, top, right, bottom;
};
Area Drawable(); // the target's area, cut to the scissor
uint32_t From565(uint32_t v);
uint32_t To565(uint32_t v);

// ---------------------------------------------------------------- drawing (rsx_draw.cpp)
void Draw_Reset();
void Draw_Method(uint32_t method, uint32_t value); // a register of the 3D unit got a value
// Commands and small programs may be anything: two loops in each other on every pixel of a picture would take the PC an hour.
// So each drawing has a set amount of work (g_most_work). It counts instructions, corners, and squares of 2 x 2 pixels
// looked at, not time, so that a drawing ends at the same place on every PC. False: used up, the drawing has to stop.
bool Work(uint64_t amount);

// ---------------------------------------------------------------- the two kinds of small programs (rsx_shaders.cpp)
using Four = std::array<float, 4>; // x, y, z, w or red, green, blue, alpha

// Vertex programs run once per corner: from its 16 inputs (position, colours, ...) they make up to 16 outputs.
struct VertexUnit
{
    std::array<uint32_t, 4> code[512] = {};
    Four constants[512] = {};
    uint32_t start = 0, booleans = 0;
};
// Output numbers: 0 position, 1 and 2 colours, 3 and 4 the same seen from behind, 5 fog (x) and three clip distances (y, z, w),
// 6 point size (x) and three more distances, or texture coordinate 9, 7 to 15 texture coordinates 0 to 8
bool RunVertexProgram(const VertexUnit& unit, const Four (&in)[16], Four (&out)[16]); // false: it doesn't end, the drawing has to stop

// Pixel programs run on 2 x 2 pixels at a time: differences between neighbours tell how much a texture is shrunk.
struct PixelSource
{
    enum Kind : uint8_t { Register, Input, Constant, None } kind;
    uint8_t index, swizzle[4];
    bool half, negative, absolute;
};
struct PixelInstruction
{
    uint8_t op, mask, register_, input, unit, precision, condition, condition_swizzle[4], scale;
    bool flow, last, half, twice_minus_one, no_register, saturate, sets_condition, no_perspective;
    PixelSource source[3];
    Four constant;
    uint32_t place, otherwise, after; // in words from the program's start: its own, and where the branches of "if" and loops go on
    uint32_t count;
};
struct PixelProgram
{
    std::vector<PixelInstruction> code;
    uint32_t inputs = 0, units = 0; // which it reads
    bool kills = false;
};
bool ReadPixelProgram(uint32_t address, uint32_t bytes_there, PixelProgram& program); // at most to the end of that memory
struct Quad // four pixels: this one, the next to the right, the one below, the one right of that
{
    Four in[16][4];          // place in the window, two colours, fog, ten texture coordinates, which side is seen
    float one_over_w[4];
    uint32_t registers[64][4][4]; // [register][x y z w][pixel]; as two half-precision registers each, x in the lower half
    Four condition[4];
    uint32_t killed;         // a bit per pixel
};
using Sampler = Four (*)(uint32_t unit, const Four& place, float detail); // detail: 0 full size, 1 half ...
struct Samplers
{
    Sampler sample;
    void (*size)(uint32_t unit, float& width, float& height); // what a step of 1 in the coordinates means in pixels
};
bool RunPixelProgram(const PixelProgram& program, Quad& q, const Samplers& samplers); // false: as above
Four RegisterValue(const Quad& q, uint32_t index, bool half, int pixel);

uint32_t HalfFromFloat(float v); // to the nearest, ties to even
float FloatFromHalf(uint32_t h);
} // namespace ps3::rsx
