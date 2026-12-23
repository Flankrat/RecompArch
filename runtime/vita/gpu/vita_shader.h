// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// The console's small programs (GXP files) as SPIR-V, the form Vulkan takes. First step: it knows only what the tests' own programs are made of,
// moves of floating-point registers and "nothing", and refuses everything else by name. A bigger translator can take its place; the
// renderer only sees TranslateShader.
#include <cstdint>
#include <span>
#include <string>
#include <vector>

namespace vita
{
// What the renderer and the translated programs agree on:
//   vertex inputs   location n: attribute n as four floats, of which `count` go into the registers from `place` on
//   set 0           binding 0 the vertex program's default uniform buffer, binding 1 the fragment program's
//   push constants  eight floats: how the console's screen place becomes Vulkan's, x y z factors, one unused, x y z to add, one unused
//   outputs         the position; location 0 the color
//   set 1           binding n: texture n of the fragment program (sceGxmSetFragmentTexture's index), an image with its sampler
struct ShaderAttribute { uint32_t place = 0, count = 0; };

// OUR OWN stand-in layout for samplers (VITA-DESIGN.md 12g), for the hand-made test shaders only, to be replaced when the clean-room answer
// (cleanroom-inputs\ORDER.md, question 8) says where the console puts a texture's words: a fragment program names each texture it samples by a
// sampler parameter whose resource index is the texture's number n (0 to 15); a sampling instruction finds texture n's four words in the secondary
// registers kSamplerFirst + 4n to + 4n + 3. Uniforms then must end before kSamplerFirst.
constexpr uint32_t kSamplerFirst = 64, kTextures = 16;

// program: the GXP file. False: `why` says what it can't do. textures (if given): a bit for each texture the program samples
bool TranslateShader(std::span<const uint8_t> program, std::span<const ShaderAttribute> attributes, std::vector<uint32_t>& spirv, std::string& why, uint32_t* textures = nullptr);
}   // namespace vita
