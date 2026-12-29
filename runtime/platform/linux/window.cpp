// SPDX-License-Identifier: GPL-3.0-or-later
// The game's window on Linux: a single SDL3 window. SDL wants a window to be created and its
// events pumped on the main thread, so the main thread owns it; any other thread that needs
// something done to the window asks for it with SDL_RunOnMainThread. The window's size, focus
// and mouse state are kept in atomics that the main thread updates and other threads read.
#include "sdl.h"
#include <SDL3/SDL_vulkan.h>
#include "../window.h"
#include "../../game.h"
#include "../../config.h"
#include "../../family/family_host.h"
#include "../../log.h"
#include "app_info.h"

#include <atomic>
#include <string>
#include <vector>
#include <cstring>

extern std::atomic<bool> g_pauseRequested;         // cpu/cpu.cpp: the game waits while it is set
extern uint32_t g_captureFrame;                    // the frame to capture (Ctrl+F9, --capture)
extern uint32_t g_framesPresented;                 // frames shown so far

static SDL_Window* s_playWindow = nullptr;   // the game window (main thread)

namespace
{
// Written by the main thread while renderer and input threads may be reading.
std::atomic<bool> s_resized{false};
std::atomic<bool> s_hasKeyboardFocus{false};
std::atomic<bool> s_pointerOverWindow{false};
std::atomic<int> s_pointerVertical{-1};
std::atomic<int> s_pointerHorizontal{-1};
std::atomic<int> s_drawableHeight{0};
std::atomic<int> s_drawableWidth{0};

// Only ever touched on the main thread.
uint64_t s_lastMouseMove{0};
int s_logicalHeight{1};
int s_logicalWidth{1};

// Chosen before the window exists: OpenGL when true, Vulkan otherwise.
bool s_openGL{false};
}

// Re-reads both sizes of the game window from SDL and republishes them.
static void RefreshWindowMeasurements()
{
    int pixelsAcross = 0, pixelsDown = 0;
    SDL_GetWindowSizeInPixels(s_playWindow, &pixelsAcross, &pixelsDown);
    s_drawableWidth.store(pixelsAcross);
    s_drawableHeight.store(pixelsDown);

    int coordinatesAcross = s_logicalWidth, coordinatesDown = s_logicalHeight;
    SDL_GetWindowSize(s_playWindow, &coordinatesAcross, &coordinatesDown);
    s_logicalWidth = coordinatesAcross;
    s_logicalHeight = coordinatesDown;
}

// What Window_Create asks for, and whether the main thread managed it.
namespace
{
struct WindowRequest
{
    int width;
    int height;
    bool fullscreen;
    bool created;   // stays false unless the main-thread function runs to its end
};
}

static void CreateWindowOnMainThread(void* userData)
{
    WindowRequest* p = static_cast<WindowRequest*>(userData);
    const bool videoRunning = SDL_WasInit(SDL_INIT_VIDEO) != 0;
    if (!videoRunning && !SDL_InitSubSystem(SDL_INIT_VIDEO))
    {
        LOG_ERROR("window: SDL's video could not start ({})", SDL_GetError());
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
    s_playWindow = SDL_CreateWindow(title.c_str(), p->width, p->height,
                                SDL_WINDOW_RESIZABLE | (s_openGL ? SDL_WINDOW_OPENGL : SDL_WINDOW_VULKAN) |
                                    SDL_WINDOW_HIGH_PIXEL_DENSITY | (p->fullscreen ? SDL_WINDOW_FULLSCREEN : 0) |
                                    // (a hidden run, config.h g_hiddenRun: never shown)
                                    (g_hiddenRun ? SDL_WINDOW_HIDDEN : 0));
    if (!s_playWindow)
    {
        LOG_ERROR("window: could not be created ({})", SDL_GetError());
        return;
    }
    Sdl_SetAppIcon(s_playWindow);
    if (g_config.keepOnTop) SDL_SetWindowAlwaysOnTop(s_playWindow, true);
    RefreshWindowMeasurements();
    p->created = true;
    const SDL_WindowFlags windowFlags = SDL_GetWindowFlags(s_playWindow);
    s_hasKeyboardFocus.store((windowFlags & SDL_WINDOW_INPUT_FOCUS) != 0);
}

bool Window_Create(int width, int height, bool fullscreen)
{
    WindowRequest request;
    request.created = false;
    request.fullscreen = fullscreen;
    request.height = height;
    request.width = width;

    const bool asked = SDL_RunOnMainThread(CreateWindowOnMainThread, &request, true);
    if (asked)
        return request.created;

    LOG_ERROR("window: the main thread could not be asked to create it ({})", SDL_GetError());
    return false;
}

void* Window_Handle() { return s_playWindow; }

// SDL hands out the Vulkan entry point; creating the window with SDL_WINDOW_VULKAN already
// loaded the Vulkan library, so it is available here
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
    if (!SDL_Vulkan_CreateSurface(s_playWindow, (VkInstance)instance, nullptr, &s))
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
    SDL_GLContext c = SDL_GL_CreateContext(s_playWindow);
    if (!c) LOG_ERROR("OpenGL: cannot make a 4.5 core context ({})", SDL_GetError());
    return c;
}

bool Window_GLMakeCurrent(void* context)
{
    if (SDL_GL_MakeCurrent(s_playWindow, (SDL_GLContext)context)) return true;
    LOG_ERROR("OpenGL: SDL_GL_MakeCurrent failed ({})", SDL_GetError());
    return false;
}

void* Window_GLGetProcAddress(const char* name) { return (void*)SDL_GL_GetProcAddress(name); }
void Window_GLSwap() { SDL_GL_SwapWindow(s_playWindow); }
void Window_GLSetSwapInterval(int interval) { SDL_GL_SetSwapInterval(interval); }

// A context sharing the main one's objects (SDL makes a new context current where it is made, so
// the main one is made current again). On its worker it is made current without a surface where
// SDL allows that (it does with EGL and refuses with GLX, X11's usual way), else on the game window,
// but only with GLX, which lets a window be current in two threads with two contexts. EGL forbids
// that (eglMakeCurrent: EGL_BAD_ACCESS, though Mesa takes it), so with EGL and no surfaceless
// context the worker isn't used and shaders are made on the drawing thread as before. The log
// says which way each worker went.
namespace
{
struct SharedGL
{
    SDL_GLContext context;
    bool egl;   // the main context is an EGL one (SDL_EGL_GetCurrentDisplay), not GLX
};
}   // namespace

void* Window_GLCreateSharedContext()
{
    SDL_GLContext main = SDL_GL_GetCurrentContext();
    SDL_Window* mainWindow = SDL_GL_GetCurrentWindow();
    if (!main) return nullptr;
    const bool egl = SDL_EGL_GetCurrentDisplay() != nullptr;
    SDL_GL_SetAttribute(SDL_GL_SHARE_WITH_CURRENT_CONTEXT, 1);
    SDL_GLContext c = SDL_GL_CreateContext(s_playWindow);
    SDL_GL_SetAttribute(SDL_GL_SHARE_WITH_CURRENT_CONTEXT, 0);
    if (!c)
    {
        LOG_WARN("OpenGL: no shared context for compiling shaders ({})", SDL_GetError());
        return nullptr;
    }
    SDL_GL_MakeCurrent(mainWindow, main);
    return new SharedGL{ c, egl };
}

bool Window_GLMakeSharedCurrent(void* shared)
{
    auto* s = (SharedGL*)shared;
    if (!s) return false;
    if (SDL_GL_MakeCurrent(nullptr, s->context))
    {
        LOG_INFO("OpenGL: a shader worker's context is current without a surface");
        return true;
    }
    if (s->egl)
    {
        LOG_INFO("OpenGL: EGL without surfaceless contexts: shaders are made on the drawing thread ({})", SDL_GetError());
        return false;
    }
    if (SDL_GL_MakeCurrent(s_playWindow, s->context))
    {
        LOG_INFO("OpenGL: a shader worker's context is current on the game window (GLX)");
        return true;
    }
    LOG_WARN("OpenGL: a shader worker's context can't be made current ({})", SDL_GetError());
    return false;
}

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
    width = s_drawableWidth;
    height = s_drawableHeight;
}

bool Window_TakeResized() { return s_resized.exchange(false); }

// Called on the main thread to switch fullscreen on (non-null userdata) or off.
static void SetFullscreenOnMain(void* userdata)
{
    if (s_playWindow) SDL_SetWindowFullscreen(s_playWindow, userdata != nullptr);
}

void Window_SetFullscreen(bool on)
{
    // (the wanted state travels as a non-null / null pointer, so nothing has to outlive the call)
    SDL_RunOnMainThread(SetFullscreenOnMain, on ? (void*)1 : nullptr, false);
}

// Fullscreen on/off, on SDL's main thread (Window_ToggleFullscreen, Alt+Enter); g_config follows
static void ToggleFullscreenOnMain(void*)
{
    if (!s_playWindow) return;
    bool on = (SDL_GetWindowFlags(s_playWindow) & SDL_WINDOW_FULLSCREEN) == 0;   // the new state
    SDL_SetWindowFullscreen(s_playWindow, on);
    g_config.fullscreen = on;
}

void Window_ToggleFullscreen() { SDL_RunOnMainThread(ToggleFullscreenOnMain, nullptr, false); }

// Display > Keep window on top (the mouse cursor setting is read by the event loop)
static void ApplyDisplayOnMain(void*)
{
    if (s_playWindow) SDL_SetWindowAlwaysOnTop(s_playWindow, g_config.keepOnTop);
}

void Window_ApplyDisplay() { SDL_RunOnMainThread(ApplyDisplayOnMain, nullptr, false); }
void Window_StandAlone() {}   // (no hub embedding on Linux)

// The last size asked for by Window_SetSize (read on the main thread).
static std::atomic<int> s_wantW{0}, s_wantH{0};

// Main-thread side of Window_SetSize: gives the window the wanted size, but leaves it alone
// while it is fullscreen.
static void SetSizeOnMain(void*)
{
    if (s_playWindow && !(SDL_GetWindowFlags(s_playWindow) & SDL_WINDOW_FULLSCREEN))
        SDL_SetWindowSize(s_playWindow, s_wantW, s_wantH);
}

void Window_SetSize(int width, int height)
{
    s_wantW = width;
    s_wantH = height;
    SDL_RunOnMainThread(SetSizeOnMain, nullptr, false);
}

bool Window_Focused() { return s_playWindow && s_hasKeyboardFocus; }

bool Window_Cursor(int& cursorX, int& cursorY)
{
    if (!s_playWindow) return false;
    cursorX = s_pointerHorizontal;
    cursorY = s_pointerVertical;
    return true;
}

bool Window_CursorInClient(int cursorX, int cursorY, float& normalizedX, float& normalizedY)
{
    // Only while the mouse is over the window and the point is inside it.
    if (!s_pointerOverWindow || cursorX < 0 || cursorY < 0 || cursorX >= s_logicalWidth || cursorY >= s_logicalHeight) return false;
    normalizedX = (float)cursorX / (float)s_logicalWidth;
    normalizedY = (float)cursorY / (float)s_logicalHeight;
    return true;
}

bool SecondWindow_HandleEvent(const SDL_Event& e);   // second_window.cpp

// One event, on the main thread.
static void HandleEvent(const SDL_Event& e)
{
    if (SecondWindow_HandleEvent(e)) return;
    // Window events of other windows (the GL probe's hidden one) are not ours.
    if (e.type >= SDL_EVENT_WINDOW_FIRST && e.type <= SDL_EVENT_WINDOW_LAST &&
        (!s_playWindow || e.window.windowID != SDL_GetWindowID(s_playWindow)))
        return;
    Input_HandleEvent(e);   // controllers being plugged in or out
    switch (e.type)
    {
    case SDL_EVENT_QUIT:
    case SDL_EVENT_WINDOW_CLOSE_REQUESTED:
        LOG_INFO("the game window was closed");
        FamilyHost_EndGame();   // (what the game saved last is written first; the events go on meanwhile)
        break;
    case SDL_EVENT_WINDOW_RESIZED:
    case SDL_EVENT_WINDOW_PIXEL_SIZE_CHANGED:
        RefreshWindowMeasurements();
        s_resized = true;
        break;
    case SDL_EVENT_WINDOW_FOCUS_GAINED:
    case SDL_EVENT_WINDOW_FOCUS_LOST:
    {
        bool focused = e.type == SDL_EVENT_WINDOW_FOCUS_GAINED;
        s_hasKeyboardFocus = focused;
        if (g_config.pauseOnFocusLoss) g_pauseRequested = !focused;
        break;
    }
    case SDL_EVENT_MOUSE_MOTION:
        s_pointerHorizontal = static_cast<int>(e.motion.x);
        s_pointerVertical = static_cast<int>(e.motion.y);
        s_pointerOverWindow = true;
        s_lastMouseMove = SDL_GetTicks();
        break;
    case SDL_EVENT_WINDOW_MOUSE_LEAVE: s_pointerOverWindow = false; break;
    case SDL_EVENT_WINDOW_MOUSE_ENTER: s_pointerOverWindow = true; break;
    case SDL_EVENT_KEY_DOWN:
        if (e.key.repeat) break;
        // Alt+Enter: fullscreen on/off, right here (this is the main thread).
        if (e.key.key == SDLK_RETURN && (e.key.mod & SDL_KMOD_ALT))
            ToggleFullscreenOnMain(nullptr);
        // Ctrl+F9: capture a frame shortly.
        else if (e.key.key == SDLK_F9 && (e.key.mod & SDL_KMOD_CTRL))
            g_captureFrame = g_framesPresented + 2;
        break;
    default: break;
    }
}

void Window_RunEventLoop()
{
    int appliedCursorState = -1;   // what was last applied: -1 nothing yet, 0 hidden, 1 shown
    for (;;)
    {
        SDL_Event e;
        if (SDL_WaitEventTimeout(&e, 50))
        {
            HandleEvent(e);
            while (SDL_PollEvent(&e)) HandleEvent(e);
        }
        if (!s_playWindow) continue;
        // Display > Mouse cursor: 1 always shown, 0 shown for 3 s after it moved, else hidden.
        bool show = g_config.mouseCursor == 1 ||
                    (g_config.mouseCursor == 0 && SDL_GetTicks() - s_lastMouseMove < 3000);
        if ((int)show != appliedCursorState)
        {
            if (show)
                SDL_ShowCursor();
            else
                SDL_HideCursor();
            appliedCursorState = show;
        }
    }
}
