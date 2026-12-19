// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// The Direct3D 11 device and swap chain (video_d3d11.cpp), for the D3D11 backend of gfx.h
// (gfx_d3d11.cpp) and the in-game overlay.
#include "video.h"

#include <d3d11.h>
#include <string>

namespace gfx_d3d11
{
bool Video_Init();
bool Probe(std::string& why);   // (gfx.h's GfxBackend::probe)
extern ID3D11Device* g_device;          // made by Video_Init
extern ID3D11DeviceContext* g_ctx;      // its immediate context
// Shows the region (u0, v0)-(u1, v1) of a texture (an XFB copy) in the window, then presents.
// scale: texture pixels per game pixel (the internal resolution; 1 for an XFB the CPU wrote)
void Video_Present(ID3D11ShaderResourceView* srv, float u0, float v0, float u1, float v1, int scale = 1);
}   // namespace gfx_d3d11
