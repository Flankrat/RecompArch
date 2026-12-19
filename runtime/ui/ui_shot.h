// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// Test aid for UI screenshots: writes whatever render target is currently bound on a D3D11
// context to an image file, so scripts can capture the launcher without a screen grabber
// (automated checks, see RECOMP_UI_SHOT in launcher.cpp).
#include <d3d11.h>

// Copies the first bound render target of ctx to a 24-bit BMP at path. False when nothing is
// bound, the target can't be read back, or the file can't be written.
bool UI_SaveBoundTarget(ID3D11Device* device, ID3D11DeviceContext* ctx, const char* path);
