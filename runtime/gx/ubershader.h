// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// Ubershaders, as Dolphin's (VideoCommon/UberShaderVertex.cpp, UberShaderPixel.cpp): one vertex
// and one pixel shader that read the whole GX state from constants and work out at run time
// what shadergen.cpp's shaders have built in for one state (the TEV stages, texgens, lighting,
// indirect texturing, alpha test, fog, depth). They are made once, so they are ready from the
// start; a draw whose own (specialized) shaders are still compiling is drawn with them instead
// of being skipped (Dolphin's "Hybrid Ubershaders"), or every draw is ("Exclusive"). Slower on
// the GPU than specialized shaders, so only until those are there.
//
// Their constants are the specialized shaders' (VSConstants / PSConstants, b0) followed by the
// state those have built in (UberVSParams / UberPSParams), so the backends bind them as usual.
#include "shadergen.h"

struct alignas(16) UberVSParams
{
    uint32_t misc[4];          // components, numTexGens, dualTex, numColorChans
    uint32_t texMtxInfo[8];
    uint32_t postMtxInfo[8];
    uint32_t chan[4];          // color0, color1, alpha0, alpha1 control registers
};

struct alignas(16) UberPSParams
{
    uint32_t misc0[4];         // numTevStages, numTexGens, numIndStages, indOrder
    uint32_t misc1[4];         // alphaFunc, zTexType, fogType, pixelFormat
    uint32_t misc2[4];         // dstAlphaEnable, perPixelDepth, flags (dither, z freeze, logic-op help), unused
    uint32_t colorComb[16];
    uint32_t alphaComb[16];
    uint32_t tevInd[16];
    uint32_t tevOrder[8];
    uint32_t ksel[8];
};

// The constant blocks the ubershaders read: the usual constants, then the state
struct alignas(16) UberVSConstants
{
    VSConstants base;
    UberVSParams u;
};
struct alignas(16) UberPSConstants
{
    PSConstants base;
    UberPSParams u;
};

void Uber_FillVS(UberVSParams& u, const VSKey& k);
void Uber_FillPS(UberPSParams& u, const PSKey& k);

std::string GenerateUberVertexShader();
std::string GenerateUberPixelShader();
