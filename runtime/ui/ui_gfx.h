// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// What draws the hub's window. Windows and Linux: Direct3D 11 (Linux through dxvk-native),
// straight in launcher.cpp. macOS has no Direct3D, and dxvk needs Vulkan features Apple's GPUs
// don't offer (geometry shaders), so there SDL's 2D renderer draws it, on Metal, with ImGui's
// backend for it (RECOMP_UI_SDL, ui_gfx_sdl.cpp). The rest of the hub only sees UiDevice and
// UiTexture: pointers it hands around and frees through UiTexture_Free.
#include <cstdint>

#ifdef RECOMP_UI_SDL

struct SDL_Renderer;
struct SDL_Texture;
using UiDevice = SDL_Renderer;
using UiTexture = SDL_Texture;

// The renderer for the hub's window (made with UiWindow_Create); nullptr when it can't be made.
UiDevice* UiGfx_Start(void* window);
void UiGfx_Stop(UiDevice* device);
// ImGui's side of it: between ImGui::CreateContext and DestroyContext
void UiGfx_StartImGui(UiDevice* device);
void UiGfx_StopImGui();
void UiGfx_NewFrame();
// Clears the window's picture (red, green, blue, alpha, 0..1) and draws ImGui's finished frame on it
void UiGfx_Draw(UiDevice* device, const float clear[4]);
// The picture drawn so far as a .bmp file (before UiGfx_Present; test aid)
bool UiGfx_Save(UiDevice* device, const char* path);
void UiGfx_Present(UiDevice* device);
// Whether any of the window can be seen: not minimized, hidden or wholly behind other windows
bool UiGfx_Seen(UiDevice* device);
// A picture of 8 bits per channel, rows packed: red first, or blue first when bgra
UiTexture* UiGfx_MakeTexture(UiDevice* device, uint32_t width, uint32_t height, const uint8_t* pixels, bool bgra);
void UiGfx_UpdateTexture(UiTexture* texture, const uint8_t* pixels, uint32_t width);
void UiTexture_Free(UiTexture* texture);

#else

struct ID3D11Device;
struct ID3D11ShaderResourceView;
using UiDevice = ID3D11Device;
using UiTexture = ID3D11ShaderResourceView;

#endif
