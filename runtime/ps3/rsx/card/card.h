// SPDX-License-Identifier: GPL-3.0-or-later
// card.h: drawing the RSX's triangles with the PC's graphics card (Vulkan). The console's small programs are translated:
// first to GLSL text (card_glsl.cpp), then by glslang to SPIR-V, which is what Vulkan takes (card_vulkan.cpp).
//
// What comes out is measured against the drawing on the processor (rsx_draw.cpp), which stays, for tests, for PCs without
// Vulkan, and for what isn't translated: a translator that meets something it doesn't know says so and draws nothing.
#pragma once

#include "../rsx_inside.h"

#include <string>
#include <vector>

namespace ps3::rsx::card
{
// Where things are in both programs. Vertex program: inputs at 0 to 15, block 0. Pixel program: block 1, textures from 2 on.
// Between them the 15 outputs behind the position, output n at n - 1.
struct VertexBlock // as GLSL's std140 lays it out
{
    Four constants[512];
    Four stretch, move; // to Vulkan's screen, from -1 to 1 (0 to 1 for the depth)
    float near_, far_;
    uint32_t booleans;
    float point_size;
};
struct PixelBlock // its constants follow, four floats each
{
    Four scale[16];     // x, y: what a texture's coordinates are multiplied with
    Four most[16];      // for textures that are held inside or mirrored: just before the end of the picture, and the middle of its first pixel, for x and y
    uint32_t remap[16]; // where each part of a texture's answer comes from, as the register has it
    uint32_t alpha_order, alpha_limit, unused[2];
};
// Both: false if something in the program isn't translated
enum class Points { None, OneSize, OwnSizes };
bool VertexText(const VertexUnit& unit, uint32_t planes, bool cut_depth, Points points, std::string& text);
struct PixelText
{
    std::string text;
    std::vector<Four> constants; // the program's own numbers. Games write new ones into them all the time, so they aren't in the text
    uint64_t work = 0;           // instructions a pixel runs at most
};
bool Translate(const CardDrawing& drawing, PixelText& to);

uint32_t MostNumbers(); // so many of its own (PixelText::constants) a small program may have on this card
bool Start(std::string& what); // false: no Vulkan here. "what": the card's name, or why not
void Stop();
// The card has failed, or doesn't answer: called once. From then on it does nothing any more, and the processor draws
extern void (*g_lost)();
extern int g_fail_after; // for tests: so many lists go to the card, then it "fails"; 0: it doesn't
bool Draw(CardDrawing& drawing); // for g_card
const CardKeep* Keep();          // for g_keep
} // namespace ps3::rsx::card
