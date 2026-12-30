// SPDX-License-Identifier: GPL-3.0-or-later
// rsx_inside.h: what the files of the PlayStation 3's graphics processor share. See rsx.h.
#pragma once

#include "rsx.h"

#include "../lv2/lv2.h"

#include <array>
#include <cstdint>
#include <string>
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

// ---------------------------------------------------------------- the PC's graphics card (rsx/card)
// Everything one drawing needs, gathered from the registers and the console's memory (rsx_draw.cpp), so that whoever draws
// it needs neither. Pictures are plain lists here, line by line from the top left, whatever their order in memory.
struct CardTexture
{
    bool there = false, in_pixels = false;
    uint32_t remap = 0, wrap[2] = {}, smaller = 0, larger = 0; // as the registers have them
    float least = 0, most = 0, bias = 0;
    Four border{};
    struct Level
    {
        uint32_t width, height;
        std::vector<uint32_t> pixels; // red in the lowest byte, then green, blue, alpha
    };
    std::vector<Level> levels;
    std::string name; // the same for the same pixels (CardKeep). The levels may lie here without theirs then
};
struct CardPlace // in the console's memory
{
    uint32_t at = 0, pitch = 0;
};
struct CardDrawing
{
    const VertexUnit* vertex = nullptr;
    const PixelProgram* pixel = nullptr;
    std::vector<std::array<Four, 16>> corners; // the 16 inputs of each
    std::vector<uint32_t> triangles;           // three of them each; the last one's colour counts where colours are flat
    int shape = 3;                             // 2: lines, whose third corner is the second again; 1: points, all three the same
    float line_width = 1, point_size = 1;      // in pixels
    bool point_sizes = false;                  // the vertex program says it for each (output 6, x)
    uint32_t sprites = 0;                      // which inputs of the pixel program say where in a point it is

    uint32_t width = 0, height = 0; // of the targets
    Area area{};                    // where may be drawn
    struct Target
    {
        uint32_t index, mask; // which of the four; what may be written: 1 red, 2 green, 4 blue, 8 alpha
        bool blend;
        std::vector<uint32_t> pixels; // alpha, red, green, blue from the highest byte on, or 5, 6 and 5 bits; empty: no target
        CardPlace place;
    } colour[4] = {};
    int colours = 0;
    bool small = false, solid = false; // 5, 6 and 5 bits; no alpha of their own
    std::vector<uint32_t> depth;       // empty: none. 24 bits and 8 of stencil below them, or (deep: false) 16 bits
    CardPlace depth_place;
    bool has_depth = false;
    bool deep = false, depth_test = false, depth_write = false, stencil = false;
    uint32_t depth_order = 7; // 0 never, 1 less, 2 equal, 4 greater, any mixture
    struct Side
    {
        uint32_t write, order, reference, read, fails, behind, passes; // what is done as OpenGL's numbers
    } side[2] = {}; // front, back

    float stretch[3] = {}, move[3] = {}, near_ = 0, far_ = 1;
    bool clamp_depth = false, two_sides = false, flat = false, front_clockwise = false, cull_front = false, cull_back = false;
    uint32_t planes = 0; // the program's own, 4 bits each: 1 what is above 0 goes, 2 what is below
    bool push = false;
    float push_slope = 0, push_steps = 0;
    uint32_t blend_from = 0, blend_to = 0, blend_how = 0;
    Four blend_colour{};
    bool alpha_test = false;
    uint32_t alpha_order = 7, alpha_limit = 0;
    bool half_result = false, own_depth = false;
    CardTexture texture[16];
    bool again = false; // (CardKeep) not drawn: it has to come with all textures' pixels
};
// Draws and leaves the new pictures in "colour" and "depth". False: it can't, the processor has to
extern bool (*g_card)(CardDrawing& drawing);
// The same with targets that stay on the card ("place" says where they belong, their pixels aren't looked at)
struct CardKeep
{
    bool (*draw)(CardDrawing& drawing); // false: it can't
    bool (*clear)(const CardDrawing& targets, uint32_t colour, uint32_t depth, bool clear_depth, bool clear_stencil);
    void (*look)(uint32_t at, uint64_t size); // this memory is about to be read: it gets what the card has drawn
    void (*take)(uint32_t at, uint64_t size); // ... to be written by others: the card's pictures of it are no good then
    void (*mark)();  // all goes to memory, and the program may write into any of it from now on
    void (*doubt)(); // only the latter
    bool (*known)(const std::string& name); // a texture the card has
};
extern const CardKeep* g_keep;
extern uint64_t g_memory_changes;
extern uint64_t g_drawn; // how many drawings there were that could be seen
uint32_t Swizzled(uint32_t x, uint32_t y, uint32_t width, uint32_t height); // which pixel of a swizzled picture lies there // counts how often pictures in memory may have changed
void TakeAt(uint32_t location, uint32_t offset, uint64_t size, bool only_look = false); // CardKeep's, for memory as commands name it
// For tests: each drawing is done by both, and this gets both results. The processor's stays in memory
extern void (*g_card_check)(const CardDrawing& card, const CardDrawing& processor);
} // namespace ps3::rsx
