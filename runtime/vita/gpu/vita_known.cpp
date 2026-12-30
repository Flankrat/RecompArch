// SPDX-License-Identifier: GPL-3.0-or-later
// Most Vita homebrew draws with vita2d or SDL, and every program that does has the same few finished shader files in it, byte for byte: the libraries
// bring them along. Their sources are free (known_shaders.glsl names them). So such a file is recognised by its length and sum, and drawn with our
// own version of its source: nothing of the file itself is translated, and nothing of it is here but these two numbers.
//
// Where each sum comes from, all looked at on Dec 23 2026: vita2d's repository (github.com/xerpi/libvita2d at 7b59ed1), folder libvita2d/shader, where the
// finished file lies beside its source and both changed in the same commits (a4707de, 3635d60, 3927e29: every version there ever was); SDL's
// SDL_render_vita_gxm_shaders.h (github.com/libsdl-org/SDL, branches SDL2 at e6b2d02 and release-3.2.x at 402fc52: the same six) with its sources
// in shader_src beside it. The names, kinds and places each file lists of its parameters are those of the source named here.
#include "vita_known.h"

#include <algorithm>
#include <cstddef>
#include <iterator>

namespace vita
{
namespace
{
#include "known_shaders.inc"

const KnownShader kKnown[] = {
    // vita2d
    {266, 0x0b6da9c61c3b3dbf, false, 1, 0, 0, 0, kCLEAR_V},             // clear_v.cg (a4707de)
    {266, 0xbcbc77a5879d425b, false, 1, 0, 0, 0, kCLEAR_V},             // clear_v.cg (3635d60)
    {208, 0x18a5ec36f3cadd30, true, 0, 0, 0, 0, kBLACK_F},              // clear_f.cg (a4707de)
    {244, 0x936901d352922544, true, 0, 0, 0, 0, kCLEAR_F},              // clear_f.cg (3635d60)
    {341, 0x7ae2855d23e551a5, false, 2, 0, 1, 0, kCOLOR3_V},            // color_v.cg
    {216, 0xd81b81f160ce1dca, true, 0, 0, 0, 1, kCOLOR_F},              // color_f.cg
    {344, 0x6094b45c555e588f, false, 2, 0, 2, 0, kTEXTURE3_V},          // texture_v.cg
    {228, 0x6bbb983fffcc99fe, true, 0, 1, 0, 2, kTEXTURE_F},            // texture_f.cg
    {295, 0xbe9c5c3a18358864, true, 0, 1, 0, 2, kTINT_F},               // texture_tint_f.cg (3927e29)
    // SDL 2 and 3
    {250, 0x0a1276757eb50054, false, 1, 0, 0, 0, kCLEAR_V},             // clear_v.cg
    {232, 0xa98ac36fad28bddf, true, 0, 0, 0, 0, kCLEAR_F},              // clear_f.cg
    {365, 0x7d01255bb74d77b8, false, 2, 0, 1, 0, kCOLOR2_V},            // color_v.cg
    {212, 0xa2c2455f555d1e15, true, 0, 0, 0, 1, kCOLOR_F},              // color_f.cg
    {399, 0xc517dce9dc10ee91, false, 3, 0, 3, 0, kTEXTURE2_V},          // texture_v.cg
    {288, 0xd86c531a91f8b8d2, true, 0, 1, 0, 3, kTEXTURE_COLOR_F},      // texture_f.cg
};
}   // namespace

std::span<const KnownShader> KnownShaders() { return kKnown; }
const KnownShader& PlainTexture(bool fragment)
{
    return *std::find_if(std::begin(kKnown), std::end(kKnown), [&](const KnownShader& k) { return k.spirv.data() == (fragment ? kTEXTURE_F : kTEXTURE3_V); });
}
const KnownShader* (*KnownForTest)(std::span<const uint8_t> file) = nullptr;

const KnownShader* FindKnownShader(std::span<const uint8_t> file)
{
    if (KnownForTest)
        if (const KnownShader* const k = KnownForTest(file)) return k;
    uint64_t sum = 0;
    for (const KnownShader& k : kKnown)
    {
        if (k.length != file.size()) continue;
        if (!sum)
        {
            sum = 0xCBF29CE484222325;
            for (const uint8_t b : file) sum = (sum ^ b) * 0x100000001B3;
        }
        if (k.sum == sum) return &k;
    }
    return nullptr;
}
}   // namespace vita
