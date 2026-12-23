// SPDX-License-Identifier: GPL-3.0-or-later
// The hub's window drawn with SDL's 2D renderer (ui_gfx.h): macOS, where it runs on Metal.
#include "ui_gfx.h"

#ifdef RECOMP_UI_SDL
#include "../log.h"

#include "imgui.h"
#include "imgui_impl_sdlrenderer3.h"

#include <SDL3/SDL.h>

UiDevice* UiGfx_Start(void* window)
{
    SDL_Renderer* renderer = SDL_CreateRenderer((SDL_Window*)window, nullptr);
    if (!renderer)
    {
        LOG_WARN("launcher: no renderer for its window ({})", SDL_GetError());
        return nullptr;
    }
    // each frame waits for the screen's refresh, so the hub doesn't draw faster than it is shown
    SDL_SetRenderVSync(renderer, 1);
    const char* name = SDL_GetRendererName(renderer);
    LOG_INFO("launcher: drawn with SDL's {} renderer", name ? name : "?");
    return renderer;
}

void UiGfx_Stop(UiDevice* device) { SDL_DestroyRenderer(device); }
void UiGfx_StartImGui(UiDevice* device) { ImGui_ImplSDLRenderer3_Init(device); }
void UiGfx_StopImGui() { ImGui_ImplSDLRenderer3_Shutdown(); }

void UiGfx_NewFrame() { ImGui_ImplSDLRenderer3_NewFrame(); }

void UiGfx_Draw(UiDevice* device, const float clear[4])
{
    // ImGui works in points; a Retina screen has two pixels to each
    const ImGuiIO& io = ImGui::GetIO();
    SDL_SetRenderScale(device, io.DisplayFramebufferScale.x, io.DisplayFramebufferScale.y);
    SDL_SetRenderDrawColorFloat(device, clear[0], clear[1], clear[2], clear[3]);
    SDL_RenderClear(device);
    ImGui_ImplSDLRenderer3_RenderDrawData(ImGui::GetDrawData(), device);
}

bool UiGfx_Save(UiDevice* device, const char* path)
{
    SDL_Surface* picture = SDL_RenderReadPixels(device, nullptr);
    const bool saved = picture && SDL_SaveBMP(picture, path);
    if (!saved) LOG_WARN("launcher: the window's picture could not be saved ({})", SDL_GetError());
    SDL_DestroySurface(picture);
    return saved;
}

void UiGfx_Present(UiDevice* device) { SDL_RenderPresent(device); }

// SDL itself draws nothing in a minimized or hidden window, but it does in one that is covered
// (SDL_WINDOW_OCCLUDED). macOS shows no frames of such a window, so it may give no picture back to
// draw the next one in, and asking for one then waits up to a second (CAMetalLayer nextDrawable).
bool UiGfx_Seen(UiDevice* device)
{
    SDL_Window* window = SDL_GetRenderWindow(device);
    return !window || !(SDL_GetWindowFlags(window) & (SDL_WINDOW_HIDDEN | SDL_WINDOW_MINIMIZED | SDL_WINDOW_OCCLUDED));
}

UiTexture* UiGfx_MakeTexture(UiDevice* device, uint32_t width, uint32_t height, const uint8_t* pixels, bool bgra)
{
    // (SDL's names with "32" at the end name the bytes in memory order)
    SDL_Texture* t = SDL_CreateTexture(device, bgra ? SDL_PIXELFORMAT_BGRA32 : SDL_PIXELFORMAT_RGBA32,
                                       SDL_TEXTUREACCESS_STATIC, (int)width, (int)height);
    if (!t) return nullptr;
    SDL_SetTextureBlendMode(t, SDL_BLENDMODE_BLEND);
    if (pixels) UiGfx_UpdateTexture(t, pixels, width);
    return t;
}

void UiGfx_UpdateTexture(UiTexture* texture, const uint8_t* pixels, uint32_t width)
{
    SDL_UpdateTexture(texture, nullptr, pixels, (int)width * 4);
}

void UiTexture_Free(UiTexture* texture) { SDL_DestroyTexture(texture); }
#endif
