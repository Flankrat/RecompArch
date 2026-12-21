// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// Pictures for the UI: mod browser thumbnails fetched from the web, and pictures on this PC
// given as "file:<path>". Each is read and decoded on a background thread, then turned into a
// texture of the UI's D3D11 device on the UI thread the next time it is asked for.
// UiImage_SetDevice(nullptr) lets go of every texture; call it before the device is released.
#include <imgui.h>
#include <string>

struct ID3D11Device;

// The device textures are made on (UI thread). A different device (or none) drops every
// texture made so far; those pictures load again when next asked for.
void UiImage_SetDevice(ID3D11Device* device);
// That device (null before the first SetDevice): the camera preview makes its texture on it too
ID3D11Device* UiImage_Device();
// The picture at url as an ImGui texture, or a null id while it is still loading (or failed).
// size, when given, gets the picture's size in pixels once it is ready.
ImTextureID UiImage_Get(const std::string& url, ImVec2* size = nullptr);
