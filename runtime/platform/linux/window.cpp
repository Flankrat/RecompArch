// SPDX-License-Identifier: GPL-2.0-only
// The game window on Linux: an SDL3 window, created and serviced on the main thread
// (Platform_RunGame runs the game elsewhere). dxvk-native presents into it.
#include "../window.h"
#include "app_info.h"
#include "game.h"
#include "../platform.h"
#include "sdl.h"

#include <SDL3/SDL_vulkan.h>
#include "../../config.h"
#include "../../log.h"

#include <atomic>
#include <cstring>

static SDL_Window* s_window = nullptr;
static bool s_openGL = false;   // an OpenGL window (Window_UseOpenGL), else a Vulkan one
static std::atomic<bool> s_resized{ false };
static std::atomic<bool> s_focused{ false };
static std::atomic<int> s_pixelW{ 0 }, s_pixelH{ 0 };
static std::atomic<int> s_mouseX{ -1 }, s_mouseY{ -1 };
static std::atomic<bool> s_mouseInside{ false };
static int s_windowW = 1, s_windowH = 1;   // in window coordinates (mouse), main thread
static uint64_t s_lastMove = 0;            // SDL_GetTicks of the last mouse move, main thread

static void UpdateSize()
{
    int w = 0, h = 0;
    SDL_GetWindowSizeInPixels(s_window, &w, &h);
    s_pixelW = w;
    s_pixelH = h;
    SDL_GetWindowSize(s_window, &s_windowW, &s_windowH);
}

struct CreateParams { int width, height; bool fullscreen; bool ok = false; };

static void CreateOnMain(void* userdata)
{
    CreateParams* p = (CreateParams*)userdata;
    if (!SDL_WasInit(SDL_INIT_VIDEO) && !SDL_InitSubSystem(SDL_INIT_VIDEO))
    {
        LOG_ERROR("SDL video init failed ({})", SDL_GetError());
        return;
    }
    // the game's title once a release is selected (it is before the game window opens)
    const std::string title = Game_Current() ? std::string(Game_Current()->title) + " - Recompiled" : AppInfo::kTitle;
    if (s_openGL)
    {
        // (before the window: its pixel format comes from these)
        SDL_GL_SetAttribute(SDL_GL_CONTEXT_MAJOR_VERSION, 4);
        SDL_GL_SetAttribute(SDL_GL_CONTEXT_MINOR_VERSION, 5);
        SDL_GL_SetAttribute(SDL_GL_CONTEXT_PROFILE_MASK, SDL_GL_CONTEXT_PROFILE_CORE);
        SDL_GL_SetAttribute(SDL_GL_DOUBLEBUFFER, 1);
        SDL_GL_SetAttribute(SDL_GL_DEPTH_SIZE, 0);
        SDL_GL_SetAttribute(SDL_GL_STENCIL_SIZE, 0);
    }
    s_window = SDL_CreateWindow(title.c_str(), p->width, p->height,
                                SDL_WINDOW_RESIZABLE | (s_openGL ? SDL_WINDOW_OPENGL : SDL_WINDOW_VULKAN) |
                                    SDL_WINDOW_HIGH_PIXEL_DENSITY | (p->fullscreen ? SDL_WINDOW_FULLSCREEN : 0) |
                                    // (a hidden run, config.h g_hiddenRun: never shown)
                                    (g_hiddenRun ? SDL_WINDOW_HIDDEN : 0));
    if (!s_window)
    {
        LOG_ERROR("SDL_CreateWindow failed ({})", SDL_GetError());
        return;
    }
    Sdl_SetAppIcon(s_window);
    if (g_config.keepOnTop) SDL_SetWindowAlwaysOnTop(s_window, true);
    UpdateSize();
    s_focused = (SDL_GetWindowFlags(s_window) & SDL_WINDOW_INPUT_FOCUS) != 0;
    p->ok = true;
}

bool Window_Create(int width, int height, bool fullscreen)
{
    CreateParams p{ width, height, fullscreen };
    if (!SDL_RunOnMainThread(CreateOnMain, &p, true))
    {
        LOG_ERROR("cannot create the window on the main thread ({})", SDL_GetError());
        return false;
    }
    return p.ok;
}

void* Window_Handle() { return s_window; }

// Vulkan through SDL (its window was made with SDL_WINDOW_VULKAN, so the loader is loaded)
void* Window_VulkanGetInstanceProcAddr() { return (void*)SDL_Vulkan_GetVkGetInstanceProcAddr(); }

int Window_SurfaceGeneration() { return 0; }   // (one window, one surface)
std::vector<const char*> Window_VulkanInstanceExtensions()
{
    Uint32 n = 0;
    const char* const* names = SDL_Vulkan_GetInstanceExtensions(&n);
    return names ? std::vector<const char*>(names, names + n) : std::vector<const char*>();
}

bool Window_VulkanCreateSurface(void* instance, uint64_t* surface)
{
    VkSurfaceKHR s{};   // (SDL's Vulkan types: no VK_NULL_HANDLE)
    if (!SDL_Vulkan_CreateSurface(s_window, (VkInstance)instance, nullptr, &s))
    {
        LOG_ERROR("Vulkan: cannot make a surface for the window ({})", SDL_GetError());
        return false;
    }
    *surface = (uint64_t)s;
    return true;
}

// OpenGL through SDL (gx/gfx_opengl.cpp)
void Window_UseOpenGL() { s_openGL = true; }

void* Window_GLCreateContext()
{
    SDL_GLContext c = SDL_GL_CreateContext(s_window);
    if (!c) LOG_ERROR("OpenGL: cannot make a 4.5 core context ({})", SDL_GetError());
    return c;
}

bool Window_GLMakeCurrent(void* context)
{
    if (SDL_GL_MakeCurrent(s_window, (SDL_GLContext)context)) return true;
    LOG_ERROR("OpenGL: SDL_GL_MakeCurrent failed ({})", SDL_GetError());
    return false;
}

void* Window_GLGetProcAddress(const char* name) { return (void*)SDL_GL_GetProcAddress(name); }
void Window_GLSwap() { SDL_GL_SwapWindow(s_window); }
void Window_GLSetSwapInterval(int interval) { SDL_GL_SetSwapInterval(interval); }

static void GLProbeOnMain(void* userdata)
{
    GLProbe& r = *(GLProbe*)userdata;
    if (!SDL_WasInit(SDL_INIT_VIDEO) && !SDL_InitSubSystem(SDL_INIT_VIDEO)) return;
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_MAJOR_VERSION, 4);
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_MINOR_VERSION, 5);
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_PROFILE_MASK, SDL_GL_CONTEXT_PROFILE_CORE);
    SDL_Window* w = SDL_CreateWindow("OpenGL check", 16, 16, SDL_WINDOW_OPENGL | SDL_WINDOW_HIDDEN);
    if (!w) return;
    // (the context current on this thread before, if any, is current again after)
    SDL_Window* oldWindow = SDL_GL_GetCurrentWindow();
    SDL_GLContext oldContext = SDL_GL_GetCurrentContext();
    if (SDL_GLContext c = SDL_GL_CreateContext(w))
    {
        r.context = true;
        using GetString = const unsigned char* (*)(unsigned);
        using GetStringi = const unsigned char* (*)(unsigned, unsigned);
        using GetIntegerv = void (*)(unsigned, int*);
        auto getString = (GetString)SDL_GL_GetProcAddress("glGetString");
        auto getStringi = (GetStringi)SDL_GL_GetProcAddress("glGetStringi");
        auto getIntegerv = (GetIntegerv)SDL_GL_GetProcAddress("glGetIntegerv");
        if (getString && getIntegerv)
        {
            const unsigned GL_RENDERER_ = 0x1F01, GL_MAJOR_VERSION_ = 0x821B, GL_MINOR_VERSION_ = 0x821C,
                           GL_NUM_EXTENSIONS_ = 0x821D, GL_EXTENSIONS_ = 0x1F03;
            if (const unsigned char* name = getString(GL_RENDERER_)) r.renderer = (const char*)name;
            getIntegerv(GL_MAJOR_VERSION_, &r.major);
            getIntegerv(GL_MINOR_VERSION_, &r.minor);
            r.spirv = r.major > 4 || (r.major == 4 && r.minor >= 6);
            int n = 0;
            getIntegerv(GL_NUM_EXTENSIONS_, &n);
            for (int i = 0; i < n && !r.spirv && getStringi; i++)
                if (const unsigned char* e = getStringi(GL_EXTENSIONS_, (unsigned)i); e && !strcmp((const char*)e, "GL_ARB_gl_spirv"))
                    r.spirv = true;
        }
        SDL_GL_MakeCurrent(oldWindow, oldContext);
        SDL_GL_DestroyContext(c);
    }
    SDL_DestroyWindow(w);
}

GLProbe Window_GLProbe()
{
    GLProbe r;
    SDL_RunOnMainThread(GLProbeOnMain, &r, true);   // (SDL's windows are made on the main thread)
    return r;
}

void Window_ClientSize(int& width, int& height)
{
    width = s_pixelW;
    height = s_pixelH;
}

bool Window_TakeResized() { return s_resized.exchange(false); }

static void SetFullscreenOnMain(void* on)
{
    if (s_window) SDL_SetWindowFullscreen(s_window, on != nullptr);
}

void Window_SetFullscreen(bool on) { SDL_RunOnMainThread(SetFullscreenOnMain, on ? (void*)1 : nullptr, false); }

// Fullscreen on/off, on SDL's main thread (Window_ToggleFullscreen, Alt+Enter); g_config follows
static void ToggleFullscreenOnMain(void*)
{
    if (!s_window) return;
    bool on = !(SDL_GetWindowFlags(s_window) & SDL_WINDOW_FULLSCREEN);
    SDL_SetWindowFullscreen(s_window, on);
    g_config.fullscreen = on;
}

void Window_ToggleFullscreen() { SDL_RunOnMainThread(ToggleFullscreenOnMain, nullptr, false); }

// Display > Keep window on top (the mouse cursor setting is read by the event loop)
static void ApplyDisplayOnMain(void*)
{
    if (s_window) SDL_SetWindowAlwaysOnTop(s_window, g_config.keepOnTop);
}

void Window_ApplyDisplay() { SDL_RunOnMainThread(ApplyDisplayOnMain, nullptr, false); }
void Window_StandAlone() {}   // (no hub embedding on Linux)

static int s_requestW, s_requestH;
static void SetSizeOnMain(void*)
{
    if (s_window && !(SDL_GetWindowFlags(s_window) & SDL_WINDOW_FULLSCREEN)) SDL_SetWindowSize(s_window, s_requestW, s_requestH);
}

void Window_SetSize(int w, int h)
{
    s_requestW = w;
    s_requestH = h;
    SDL_RunOnMainThread(SetSizeOnMain, nullptr, false);
}

bool Window_Focused() { return s_window && s_focused; }

bool Window_Cursor(int& x, int& y)
{
    if (!s_window) return false;
    x = s_mouseX;
    y = s_mouseY;
    return true;
}

bool Window_CursorInClient(int x, int y, float& u, float& v)
{
    if (!s_mouseInside || x < 0 || y < 0 || x >= s_windowW || y >= s_windowH) return false;
    u = (float)x / s_windowW;
    v = (float)y / s_windowH;
    return true;
}

// ---------------------------------------------------------------- main thread
static void HandleEvent(const SDL_Event& e)
{
    // only the game window's own window events (the OpenGL check's hidden window, Window_GLProbe,
    // sends its own: its close or size isn't the game's)
    if (e.type >= SDL_EVENT_WINDOW_FIRST && e.type <= SDL_EVENT_WINDOW_LAST && (!s_window || e.window.windowID != SDL_GetWindowID(s_window)))
        return;
    Input_HandleEvent(e);   // controllers coming and going
    switch (e.type)
    {
    case SDL_EVENT_QUIT:
    case SDL_EVENT_WINDOW_CLOSE_REQUESTED:
        // Closing the window quits. Saves are written to the host NAND as the game issues
        // them, so there is nothing to flush (as on Windows).
        LOG_INFO("window closed, exiting");
        { void Gamepad_StopRumble(); Gamepad_StopRumble(); }
        Platform_Terminate(0);
    case SDL_EVENT_WINDOW_RESIZED:
    case SDL_EVENT_WINDOW_PIXEL_SIZE_CHANGED:
        UpdateSize();
        s_resized = true;
        break;
    case SDL_EVENT_WINDOW_FOCUS_GAINED:
    case SDL_EVENT_WINDOW_FOCUS_LOST:
        s_focused = e.type == SDL_EVENT_WINDOW_FOCUS_GAINED;
        if (g_config.pauseOnFocusLoss)
        {
            extern std::atomic<bool> g_pauseRequested;
            g_pauseRequested = !s_focused;
        }
        break;
    case SDL_EVENT_MOUSE_MOTION:
        s_mouseX = (int)e.motion.x;
        s_mouseY = (int)e.motion.y;
        s_mouseInside = true;
        s_lastMove = SDL_GetTicks();
        break;
    case SDL_EVENT_WINDOW_MOUSE_LEAVE:
        s_mouseInside = false;
        break;
    case SDL_EVENT_WINDOW_MOUSE_ENTER:
        s_mouseInside = true;
        break;
    case SDL_EVENT_KEY_DOWN:
        if (e.key.repeat) break;
        // (F11 and F1, the fullscreen and settings hotkeys, are read by input/hotkeys.cpp,
        // so they can be bound to other keys or buttons; Alt+Enter stays)
        if (e.key.key == SDLK_RETURN && (e.key.mod & SDL_KMOD_ALT))
        {
            ToggleFullscreenOnMain(nullptr);
        }
        else if (e.key.key == SDLK_F9 && (e.key.mod & SDL_KMOD_CTRL))
        {
            // Ctrl+F9: log every draw and EFB copy of the next frame (capture.txt + BMPs)
            extern uint32_t g_framesPresented, g_captureFrame;
            g_captureFrame = g_framesPresented + 2;
        }
        break;
    }
}

void Window_RunEventLoop()
{
    int cursorShown = -1;   // what was last applied (-1: nothing yet)
    for (;;)
    {
        SDL_Event e;
        if (SDL_WaitEventTimeout(&e, 50))
        {
            HandleEvent(e);
            while (SDL_PollEvent(&e)) HandleEvent(e);
        }
        // Display > Mouse cursor (as Dolphin's: shown while the mouse moves and 3 s after,
        // always, or never; the game draws its own Wii Remote pointer)
        if (s_window)
        {
            int mode = g_config.mouseCursor;
            int show = mode == 1 || (mode == 0 && SDL_GetTicks() - s_lastMove < 3000);
            if (show != cursorShown)
            {
                cursorShown = show;
                if (show) SDL_ShowCursor();
                else SDL_HideCursor();
            }
        }
    }
}
