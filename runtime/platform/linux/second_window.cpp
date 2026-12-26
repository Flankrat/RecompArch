// SPDX-License-Identifier: GPL-3.0-or-later
// The second window on Linux (second_window.h): SDL wants its windows made, drawn and asked on the main
// thread, so everything here is handed to it (SDL_RunOnMainThread, as window.cpp does); its events come from
// window.cpp's loop (SecondWindow_HandleEvent).
#include "sdl.h"
#include "../second_window.h"
#include "../window.h"
#include "../../config.h"
#include "../../log.h"

#include <algorithm>
#include <atomic>
#include <mutex>
#include <utility>
#include <vector>

namespace
{
std::atomic<bool> s_open{ false }, s_closed{ false }, s_asked{ false };
std::atomic<uint64_t> s_press{ 0 };          // bit 63: pressed; below, x and y in 1/65536ths of the picture

std::mutex s_lock;                           // the newest picture
std::vector<uint8_t> s_newest;
uint32_t s_newestW = 0, s_newestH = 0;

// ---- the main thread only
SDL_Window* s_window = nullptr;
SDL_Renderer* s_renderer = nullptr;
SDL_Texture* s_texture = nullptr;
int s_textureW = 0, s_textureH = 0;

// Where the picture lies in the window (in w x h units): the largest place of its shape, in the middle
SDL_FRect PicturePlace(float w, float h)
{
    if (w <= 0 || h <= 0 || !s_textureW || !s_textureH) return {};
    const float scale = std::min(w / s_textureW, h / s_textureH), pw = s_textureW * scale, ph = s_textureH * scale;
    return { (w - pw) / 2, (h - ph) / 2, pw, ph };
}

void Draw()
{
    if (!s_renderer) return;
    int w = 0, h = 0;
    SDL_GetCurrentRenderOutputSize(s_renderer, &w, &h);
    SDL_SetRenderDrawColor(s_renderer, 0, 0, 0, 255);
    SDL_RenderClear(s_renderer);
    const SDL_FRect place = PicturePlace((float)w, (float)h);
    if (s_texture) SDL_RenderTexture(s_renderer, s_texture, nullptr, &place);
    SDL_RenderPresent(s_renderer);
}

void Destroy()
{
    s_open = false;
    s_press = 0;
    if (s_texture) SDL_DestroyTexture(s_texture);
    if (s_renderer) SDL_DestroyRenderer(s_renderer);
    if (s_window) SDL_DestroyWindow(s_window);
    s_texture = nullptr;
    s_renderer = nullptr;
    s_window = nullptr;
    s_textureW = s_textureH = 0;
}

struct Wanted
{
    const std::string* title;
    uint32_t width, height;
    bool cover, made;
};

void OpenOnMain(void* p)
{
    auto* wanted = (Wanted*)p;
    if (s_window) { wanted->made = true; return; }
    // a monitor the game's window isn't on
    SDL_Window* game = (SDL_Window*)Window_Handle();
    const SDL_DisplayID games = game ? SDL_GetDisplayForWindow(game) : SDL_GetPrimaryDisplay();
    SDL_DisplayID mine = games;
    int count = 0;
    if (SDL_DisplayID* displays = SDL_GetDisplays(&count))
    {
        for (int i = 0; i < count && mine == games; i++)
            if (displays[i] != games) mine = displays[i];
        SDL_free(displays);
    }
    SDL_Rect work{ 0, 0, 1280, 720 };
    SDL_GetDisplayUsableBounds(mine, &work);
    const float scale = std::min(work.w / 1.5f / wanted->width, work.h / 1.5f / wanted->height);
    s_window = SDL_CreateWindow(wanted->title->c_str(), std::max(1, (int)(wanted->width * scale)), std::max(1, (int)(wanted->height * scale)),
                                SDL_WINDOW_HIDDEN | SDL_WINDOW_RESIZABLE | SDL_WINDOW_HIGH_PIXEL_DENSITY | SDL_WINDOW_NOT_FOCUSABLE);
    s_renderer = s_window ? SDL_CreateRenderer(s_window, nullptr) : nullptr;
    if (!s_renderer)
    {
        LOG_WARN("screens: the second window can't be made ({})", SDL_GetError());
        Destroy();
        return;
    }
    SDL_SetRenderVSync(s_renderer, 0);       // (the main thread never waits for this display)
    Sdl_SetAppIcon(s_window);
    // (under Wayland the desktop places its windows itself)
    SDL_SetWindowPosition(s_window, SDL_WINDOWPOS_CENTERED_DISPLAY(mine), SDL_WINDOWPOS_CENTERED_DISPLAY(mine));
    if (wanted->cover) SDL_SetWindowFullscreen(s_window, true);
    if (!g_hiddenRun) SDL_ShowWindow(s_window);
    s_open = true;
    wanted->made = true;
}

void PictureOnMain(void*)
{
    static std::vector<uint8_t> drawn;
    uint32_t w = 0, h = 0;
    s_asked = false;
    {
        std::lock_guard g(s_lock);
        if (!s_newestW || !s_renderer) return;
        std::swap(drawn, s_newest);
        w = std::exchange(s_newestW, 0), h = s_newestH;
    }
    if (!s_texture || s_textureW != (int)w || s_textureH != (int)h)
    {
        if (s_texture) SDL_DestroyTexture(s_texture);
        s_texture = SDL_CreateTexture(s_renderer, SDL_PIXELFORMAT_XRGB8888, SDL_TEXTUREACCESS_STREAMING, (int)w, (int)h);
        if (!s_texture) return;
        SDL_SetTextureScaleMode(s_texture, SDL_SCALEMODE_LINEAR);
        s_textureW = (int)w, s_textureH = (int)h;
    }
    SDL_UpdateTexture(s_texture, nullptr, drawn.data(), (int)w * 4);
    Draw();
}

// starts: only a press on the picture begins one; what follows is held at its edge
void Press(float px, float py, bool starts)
{
    int w = 0, h = 0;
    SDL_GetWindowSize(s_window, &w, &h);     // (the mouse is told in these units, not in pixels)
    const SDL_FRect p = PicturePlace((float)w, (float)h);
    if (p.w <= 0 || p.h <= 0) return;
    const float x = (px - p.x) / p.w, y = (py - p.y) / p.h;
    if (starts && (x < 0 || y < 0 || x > 1 || y > 1)) return;
    const auto part = [](float v) { return (uint64_t)(std::clamp(v, 0.0f, 1.0f) * 65536.0f); };
    s_press = 1ull << 63 | part(x) << 32 | part(y);
}
}  // namespace

// window.cpp's loop asks this first. True: the event was this window's
bool SecondWindow_HandleEvent(const SDL_Event& e)
{
    if (!s_window) return false;
    const SDL_WindowID me = SDL_GetWindowID(s_window);
    if (e.type >= SDL_EVENT_WINDOW_FIRST && e.type <= SDL_EVENT_WINDOW_LAST)
    {
        if (e.window.windowID != me) return false;
        if (e.type == SDL_EVENT_WINDOW_CLOSE_REQUESTED)
        {
            LOG_INFO("screens: the second window was closed: both screens go into the game's own");
            s_closed = true;
            Destroy();
        }
        else if (e.type == SDL_EVENT_WINDOW_EXPOSED || e.type == SDL_EVENT_WINDOW_PIXEL_SIZE_CHANGED) Draw();
        return true;
    }
    switch (e.type)
    {
    case SDL_EVENT_MOUSE_MOTION:
        if (e.motion.windowID != me) return false;
        if (s_press) Press(e.motion.x, e.motion.y, false);
        return true;
    case SDL_EVENT_MOUSE_BUTTON_DOWN:
        if (e.button.windowID != me) return false;
        if (e.button.button == SDL_BUTTON_LEFT)
        {
            Press(e.button.x, e.button.y, true);
            if (s_press) SDL_CaptureMouse(true);
        }
        return true;
    case SDL_EVENT_MOUSE_BUTTON_UP:
        if (e.button.windowID != me) return false;
        if (e.button.button == SDL_BUTTON_LEFT)
        {
            SDL_CaptureMouse(false);
            s_press = 0;
        }
        else if (e.button.button == SDL_BUTTON_RIGHT)
            SDL_SetWindowFullscreen(s_window, !(SDL_GetWindowFlags(s_window) & SDL_WINDOW_FULLSCREEN));
        return true;
    default: return false;
    }
}

int SecondWindow_Monitors()
{
    int count = 0;
    SDL_RunOnMainThread([](void* out) {
        if (!SDL_WasInit(SDL_INIT_VIDEO)) return;
        if (SDL_DisplayID* displays = SDL_GetDisplays((int*)out)) SDL_free(displays);
    }, &count, true);
    return count;
}

bool SecondWindow_Open(const std::string& title, uint32_t width, uint32_t height, bool cover)
{
    if (s_open) return true;
    if (!width || !height) return false;
    s_closed = false;
    s_asked = false;
    Wanted wanted{ &title, width, height, cover, false };
    return SDL_RunOnMainThread(OpenOnMain, &wanted, true) && wanted.made;
}

void SecondWindow_Close() { SDL_RunOnMainThread([](void*) { Destroy(); }, nullptr, true); }

bool SecondWindow_Closed() { return s_closed; }

void SecondWindow_Show(const uint8_t* bgra, uint32_t width, uint32_t height)
{
    if (!s_open || !width || !height) return;
    {
        std::lock_guard g(s_lock);
        s_newest.assign(bgra, bgra + (size_t)width * height * 4);
        s_newestW = width, s_newestH = height;
    }
    if (!s_asked.exchange(true) && !SDL_RunOnMainThread(PictureOnMain, nullptr, false)) s_asked = false;
}

bool SecondWindow_Pressed(float& x, float& y)
{
    const uint64_t press = s_press;
    if (!press) return false;
    x = (float)(press >> 32 & 0x1FFFF) / 65536.0f;
    y = (float)(press & 0x1FFFF) / 65536.0f;
    return true;
}
