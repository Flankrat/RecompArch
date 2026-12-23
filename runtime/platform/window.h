// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <string>
#include <cstdint>
#include <vector>

// The game window and the graphics-API glue around it (Direct3D 11, Vulkan or OpenGL).

// Creates the window, once, from the game thread.
bool Window_Create(int width, int height, bool fullscreen);
// Native handle: HWND on Windows, the SDL_Window* for dxvk-native.
void* Window_Handle();

// Vulkan, usable after Window_Create: the loader's vkGetInstanceProcAddr (nullptr: no Vulkan),
// the instance extensions a surface for this window needs, and creation of that surface
// (a VkSurfaceKHR) for the given VkInstance.
void* Window_VulkanGetInstanceProcAddr();
std::vector<const char*> Window_VulkanInstanceExtensions();
bool Window_VulkanCreateSurface(void* instance, uint64_t* surface);

// OpenGL. Window_UseOpenGL, called before Window_Create, makes the window an OpenGL one
// (4.5 core, double-buffered, no own depth buffer) rather than a Vulkan one. Afterwards:
// create a context (nullptr: failed), make one current on this thread, look up a function,
// present the back buffer, and set the swap interval (1 = VSync).
void Window_UseOpenGL();
void* Window_GLCreateContext();
bool Window_GLMakeCurrent(void* context);
void* Window_GLGetProcAddress(const char* name);
void Window_GLSwap();
void Window_GLSetSwapInterval(int interval);
// Contexts for compiling shaders on worker threads (gx/gfx_opengl.cpp; Dolphin's
// SharedContextAsyncShaderCompiler): one that shares the main context's objects (programs).
// Made on the thread that has the main context current, which stays current there; then made
// current on its worker with Window_GLMakeSharedCurrent (false: it can't be, and that worker
// isn't used). nullptr: none could be made. Windows: a 1x1 pbuffer as
// its surface. SDL: none where SDL allows it, else the game window with GLX only (EGL forbids a
// window current in two threads, so there it is refused).
void* Window_GLCreateSharedContext();
bool Window_GLMakeSharedCurrent(void* shared);

// What a throwaway hidden window learned about OpenGL support.
struct GLProbe
{
    bool context = false;   // a 4.5 core context could be created
    int major = 0, minor = 0;   // version reported
    bool spirv = false;     // SPIR-V shaders accepted (4.6 or ARB_gl_spirv)
    std::string renderer;   // renderer name
};
GLProbe Window_GLProbe();

// Identifies the current surface: -1 while there is none (Android in the background), a new
// number whenever it was recreated (the Vulkan surface and swap chain must be rebuilt then).
// Always 0 on desktop.
int Window_SurfaceGeneration();
// Current client-area size in pixels.
void Window_ClientSize(int& width, int& height);
// True once after the window was resized.
bool Window_TakeResized();

// Fullscreen on/off from any thread.
void Window_SetFullscreen(bool on);
// Flips fullscreen from any thread. The decision is made on the window's own thread, which also
// updates g_config.fullscreen, so two quick toggles cannot be lost.
void Window_ToggleFullscreen();
// Resizes the window's client area.
void Window_SetSize(int width, int height);
// Applies the keep-on-top and mouse-cursor settings (g_config.keepOnTop / mouseCursor); when the
// game is drawn inside the hub, the hub is asked to do it for its own window.
void Window_ApplyDisplay();
// Turns a window created for hub embedding (platform/embed.h, never shown) into a normal framed
// window of the originally requested size. Windows only; no-op elsewhere.
void Window_StandAlone();
// Whether the window has input focus.
bool Window_Focused();
// Cursor position in a fixed coordinate space; false when unavailable.
bool Window_Cursor(int& cursorX, int& cursorY);
// Maps a cursor position to 0..1 coordinates in the client area; false when outside it.
bool Window_CursorInClient(int cursorX, int cursorY, float& normalizedX, float& normalizedY);
