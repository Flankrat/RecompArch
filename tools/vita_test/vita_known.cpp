// SPDX-License-Identifier: GPL-3.0-or-later
// Our versions of vita2d's and SDL's shaders (runtime/vita/gpu/known_shaders.glsl), each drawn with as its library does it: test_vita_picture.py runs this.
// No finished shader file is needed: made-up ones of 128 bytes stand in for them (KnownForTest). Prints the list of known files, a line for each thing that is
// wrong, and "all right". Exit code 4: no graphics card
#include <cmath>
#include <cstdio>
#include <cstring>

#include "vita/gpu/vita_card.h"
#include "vita/gpu/vita_known.h"
#include "vita/kernel/vita_memory.h"

using vita::VitaGraphics;

namespace
{
constexpr uint32_t kSize = 64, kPicture = 0x60000000, kFiles = 0x81000000, kData = 0x81010000, kTexture = 0x81018000;
constexpr float kLeft = 16, kTop = 8, kRight = 48, kBottom = 40;       // the rectangle
int s_wrong = 0;

const vita::KnownShader* StandIn(std::span<const uint8_t> file) { return file[0] == 0xEE ? &vita::KnownShaders()[file[1]] : nullptr; }

struct Color { float v[4]; };
Color Texel(int x, int y) { return {{(float)(x * 32) / 255, (float)(y * 32) / 255, (float)((x ^ y) * 16) / 255, 1}}; }

struct Case { const char* name; uint32_t clear[2], shape[2]; int position; bool texture, color, tint; };
constexpr Case kCases[] = {
    {"vita2d's first clear, color", {0, 2}, {4, 5}, 3, false, true, false},
    {"vita2d's clear, texture", {1, 3}, {6, 7}, 3, true, false, false},
    {"vita2d's clear, texture with a tint", {1, 3}, {6, 8}, 3, true, false, true},
    {"SDL's clear, color", {9, 10}, {11, 12}, 2, false, true, false},
    {"SDL's clear, texture with a color", {9, 10}, {13, 14}, 2, true, true, false},
};

void Run(vita::VitaCard& card, vita::VitaMemory& memory, const Case& test)
{
    const Color back = test.clear[1] == 2 ? Color{{0, 0, 0, 0}} : Color{{0.2f, 0.4f, 0.6f, 1}}, tint{{1, 0.5f, 0.25f, 1}};
    const Color corner[4] = {{{0, 0, 1, 1}}, {{1, 0, 1, 1}}, {{0, 1, 1, 1}}, {{1, 1, 1, 1}}};      // across: red, down: green
    VitaGraphics g;
    VitaGraphics::Scene scene;
    const auto program = [&](uint32_t handle, uint32_t which, std::vector<uint32_t> attributes, uint32_t stride)
    {
        VitaGraphics::Program p;
        p.fragment = vita::KnownShaders()[which].fragment;
        p.code = kFiles + 0x100 * which;
        p.attributes = std::move(attributes);
        if (!p.fragment) p.streams = {stride};
        g.patchers[1].programs[handle] = p;
    };
    constexpr uint32_t kFloat = 9;                       // SCE_GXM_ATTRIBUTE_FORMAT_F32
    const auto attribute = [](std::vector<uint32_t>& to, uint32_t offset, uint32_t place, uint32_t count) { to.push_back(offset << 16), to.push_back(place << 16 | count << 8 | kFloat); };
    const auto add = [&](uint32_t vertex, uint32_t fragment, const std::vector<float>& vertices, const std::vector<uint16_t>& indices, uint32_t at) -> VitaGraphics::Draw&
    {
        std::memcpy(memory.At(at, 0x1000), vertices.data(), 4 * vertices.size());
        std::memcpy(memory.At(at + 0x1000, 0x100), indices.data(), 2 * indices.size());
        VitaGraphics::Draw& d = scene.draws.emplace_back();
        d.state.program[0] = vertex, d.state.program[1] = fragment, d.state.streams[0] = at;
        const float viewport[6] = {kSize / 2, kSize / 2, kSize / 2, -(float)kSize / 2, 0.5f, 0.5f};
        std::memcpy(d.state.viewport, viewport, sizeof viewport);
        d.indices = at + 0x1000, d.count = (uint32_t)indices.size();
        return d;
    };
    const auto words = [](const float* f, size_t n) { std::vector<uint32_t> w(n); std::memcpy(w.data(), f, 4 * n); return w; };

    // The whole picture in one color: a triangle twice as large
    std::vector<uint32_t> list;
    attribute(list, 0, 0, 2);
    program(1, test.clear[0], list, 8), program(2, test.clear[1], {}, 0);
    add(1, 2, {-1, -1, 3, -1, -1, 3}, {0, 1, 2}, kData).uniforms[1] = words(back.v, 4);
    // The rectangle, its corners in pixels, through the library's own matrix. The attributes are named in another order than their places
    list.clear();
    const uint32_t place = 4 * (uint32_t)test.position, color = place + (test.texture ? 8 : 0), stride = color + (test.color ? 16 : 0);
    if (test.color) attribute(list, color, test.texture ? 8 : 4, 4);
    attribute(list, 0, 0, (uint32_t)test.position);
    if (test.texture) attribute(list, place, 4, 2);
    program(3, test.shape[0], list, stride), program(4, test.shape[1], {}, 0);
    std::vector<float> vertices;
    for (int k = 0; k < 4; k++)
    {
        vertices.insert(vertices.end(), {k & 1 ? kRight : kLeft, k & 2 ? kBottom : kTop});
        if (test.position == 3) vertices.push_back(0.5f);
        if (test.texture) vertices.insert(vertices.end(), {(float)(k & 1), (float)(k >> 1)});
        if (test.color) vertices.insert(vertices.end(), corner[k].v, corner[k].v + 4);
    }
    VitaGraphics::Draw& d = add(3, 4, vertices, {0, 1, 2, 2, 1, 3}, kData + 0x2000);
    const float matrix[16] = {2.0f / kSize, 0, 0, 0, 0, -2.0f / kSize, 0, 0, 0, 0, -2, 0, -1, 1, 1, 1};
    d.uniforms[0] = words(matrix, 16), d.uniforms[1] = words(tint.v, 4);
    if (test.texture)       // 8 x 8 texels in lines, of eight bits, held at the edges, the nearest one
    {
        const uint32_t t[4] = {2u << 6 | 2u << 3, 3u << 29 | 0x0Cu << 24 | 7u << 12 | 7, kTexture, 1u << 31};
        std::memcpy(d.state.textures[1][0], t, sizeof t);
        for (int n = 0; n < 64; n++)
        {
            const Color c = Texel(n % 8, n / 8);
            uint32_t word = 0;
            for (int k = 0; k < 4; k++) word |= (uint32_t)std::lround(c.v[k] * 255) << (8 * k);
            memory.Write(kTexture + 4 * (uint32_t)n, word);
        }
    }
    scene.color = true;
    scene.colorSurface[0] = kPicture, scene.colorSurface[2] = 1u << 31, scene.colorSurface[3] = kSize << 16 | kSize, scene.colorSurface[4] = kSize;
    std::memset(memory.At(kPicture, 4 * kSize * kSize), 0xFF, 4 * kSize * kSize);
    card.Draw(memory, g, scene);

    int wrong = 0;
    for (uint32_t y = 0; y < kSize; y++)
        for (uint32_t x = 0; x < kSize; x++)
        {
            const float px = (float)x + 0.5f, py = (float)y + 0.5f, u = (px - kLeft) / (kRight - kLeft), v = (py - kTop) / (kBottom - kTop);
            Color want = back;
            if (u > 0 && u < 1 && v > 0 && v < 1)
            {
                want = test.texture ? Texel((int)(u * 8), (int)(v * 8)) : Color{{1, 1, 1, 1}};
                const Color across{{u, v, 1, 1}};
                for (int k = 0; k < 4; k++) want.v[k] *= (test.color ? across.v[k] : 1) * (test.tint ? tint.v[k] : 1);
            }
            const uint32_t is = memory.Read<uint32_t>(kPicture + 4 * (kSize * y + x));
            for (int k = 0; k < 4; k++)
                if (std::fabs((float)(is >> (8 * k) & 255) - want.v[k] * 255) > 1.6f && ++wrong == 1)
                    std::printf("wrong: %s: %08x at %u, %u, wanted %.0f as part %d\n", test.name, is, x, y, want.v[k] * 255, k);
        }
    s_wrong += wrong;
}
}   // namespace

int main()
{
    for (const vita::KnownShader& k : vita::KnownShaders()) std::printf("%u %016llx\n", k.length, (unsigned long long)k.sum);
    vita::VitaMemory memory;
    if (!memory.Give(kPicture, 0x10000) || !memory.Give(kFiles, 0x20000)) return 2;
    for (uint32_t n = 0; n < vita::KnownShaders().size(); n++)
    {
        uint8_t* const file = (uint8_t*)memory.At(kFiles + 0x100 * n, 0x100);
        file[0] = 0xEE, file[1] = (uint8_t)n, file[8] = 128;          // (its length, where a finished file says it)
    }
    vita::KnownForTest = StandIn;
    vita::VitaCard card;
    card.missing = [](const std::string& what) { std::printf("wrong: %s\n", what.c_str()), s_wrong++; };
    std::string what;
    if (!card.Start(what)) return std::fprintf(stderr, "no graphics card: %s\n", what.c_str()), 4;
    for (const Case& test : kCases) Run(card, memory, test);
    if (!s_wrong) std::printf("all right\n");
    return s_wrong != 0;
}
