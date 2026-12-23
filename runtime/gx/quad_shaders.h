// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// The renderer's utility quad (renderer.cpp DrawQuad): the text of its shaders, in the language the
// backend takes (shader_language.h).
#include <cstdint>
#include <string>

// entry: vsmain (the quad), psclear, pspokecolor, pspokedepth, psblit, psreinterp, pscopy; with
// samples > 1, for the multisampled EFB: psreinterpms, psresolvedepth. HLSL's text has `entry` as its
// entry point, GLSL's has main.
std::string QuadShaderText(const char* entry, uint32_t samples = 1);
